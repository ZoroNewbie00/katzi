/*** includes ***/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "katsh.h"

// our own malloc. ZALLOC=off in ~/.katshrc hands it back to glibc
#define ZALLOC_RC_VAR "ENV"
#define ZALLOC_RC ".katshrc"
#include "../allocator/zalloc.c"

/*** memory ***/
void *ksh_realloc(void *p, size_t n) { // p = NULL makes it act like malloc
	void *q = realloc(p, n ? n : 1); // realloc(p, 0) is allowed to return NULL, which would look like a failure
	if (!q) { // out of memory, not much we can do
		fprintf(stderr, "ksh: allocation error\n");
		exit(EXIT_FAILURE);
	}
	return q;
}

void *ksh_malloc(size_t n) {
	return ksh_realloc(NULL, n);
}

void ksh_free(void *p) {
	free(p);
}

char *ksh_strndup(const char *s, size_t n) { // copying n chars + adding the '\0' ourselves
	char *d = ksh_malloc(n + 1);
	if (n) memcpy(d, s, n); // s can be NULL when n is 0 (an empty field), memcpy doesnt like that even for 0 bytes
	d[n] = '\0';
	return d;
}

char *ksh_strdup(const char *s) {
	return ksh_strndup(s, strlen(s));
}

/*** string lists ***/
void strlist_add(StrList *l, char *s) {
	if (l->n + 2 > l->cap) { // +2 = this one + the NULL at the end
		l->cap = l->cap ? l->cap * 2 : 8;
		l->v = ksh_realloc(l->v, l->cap * sizeof(char *));
	}
	l->v[l->n++] = s;
	l->v[l->n] = NULL;
}

char **strlist_take(StrList *l) {
	if (!l->v) { // never added anything, still need a valid array with just the NULL
		l->v = ksh_malloc(sizeof(char *));
		l->v[0] = NULL;
	}
	char **v = l->v;
	l->v = NULL;
	l->n = l->cap = 0;
	return v;
}

void strlist_free(StrList *l) {
	for (size_t i = 0; i < l->n; i++) ksh_free(l->v[i]);
	ksh_free(l->v);
	l->v = NULL;
	l->n = l->cap = 0;
}
