/*** includes ***/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "katsh.h"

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
	memcpy(d, s, n);
	d[n] = '\0';
	return d;
}

char *ksh_strdup(const char *s) {
	return ksh_strndup(s, strlen(s));
}
