/*** includes ***/
#include <assert.h>
#include <stdio.h>

#include "zalloc.h"

typedef struct Node { // a small binary tree, smth for the gc to chew on
	char x;
	struct Node *left, *right;
} Node;

static Node *keep; // global. the old collector wouldve eaten this

// build a full tree, max levels deep. letters mark the level
static Node *grow(int lvl, int max) {
	if (lvl == max) return NULL;
	Node *n = zalloc(sizeof(*n));
	assert(n);
	n->x = 'a' + lvl;
	n->left = grow(lvl + 1, max);
	n->right = grow(lvl + 1, max);
	return n;
}

// print it as a(b(..)c(..)), a dot = no child
static void show(const Node *n) {
	if (!n) { printf("."); return; }
	printf("%c(", n->x);
	show(n->left);
	show(n->right);
	printf(")");
}

// 1000 nodes & drop every pointer on the floor
__attribute__((noinline)) static void litter(void) {
	for (int i = 0; i < 1000; i++) grow(0, 1);
}

// in their own frames, so main never holds a copy for the gc to trip on
__attribute__((noinline)) static void plant(void) { keep = grow(0, 3); }
__attribute__((noinline)) static void peek(void) { show(keep); }

// keep a tree, make garbage, collect. then let go of the tree & collect again
int main(void) {
	plant();
	litter();
	peek();
	printf("\ncollected %zu\n", zcollect());
	peek(); // still here
	keep = NULL;
	printf("\ncollected %zu\n", zcollect()); // conservative, so a stray or two may hang on
	zcheck();
	zdump();
	return 0;
}
