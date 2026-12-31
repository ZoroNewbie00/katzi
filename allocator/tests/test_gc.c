/*** includes ***/
#include <stdio.h>
#include <stdlib.h>

#include "zalloc.h"

// the gc test: what is reachable must survive, the rest must go
typedef struct link { struct link *next; int v; } link;

static link *kept; // .bss
static link *seeded = (link *)1; // .data
static char *inside; // points into the middle

// a linked list of n, values count down from n-1
__attribute__((noinline)) static link *chain(int n) {
	link *head = NULL;
	for (int i = 0; i < n; i++) {
		link *l = zalloc(sizeof(*l));
		l->next = head;
		l->v = i;
		head = l;
	}
	return head;
}

// roots in every place the gc is supposed to look
__attribute__((noinline)) static void setup(void) {
	kept = chain(100000); // deep. recursion wouldve cried
	seeded = chain(10);
	inside = (char *)zalloc(300000) + 1234;
	chain(5000); // trash
}

// -1 = the list got damaged
static int length(link *l) {
	int n = 0;
	for (; l; l = l->next, n++)
		if (l->next && l->v != l->next->v + 1) return -1;
	return n;
}

int main(void) {
	setup();
	link *local = chain(100); // only the stack/registers know
	size_t first = zcollect();
	zcheck();
	if (first < 4900 || length(kept) != 100000 || length(seeded) != 10 || length(local) != 100) {
		printf("FAIL: freed %zu, %d %d %d\n", first, length(kept), length(seeded), length(local));
		return 1;
	}
	inside[0] = 1; // still mapped
	kept = seeded = NULL;
	inside = NULL;
	size_t second = zcollect();
	zcheck();
	if (second < 99000) { printf("FAIL: only %zu let go\n", second); return 1; }
	printf("gc good (%zu, then %zu)\n", first, second);
	return 0;
}
