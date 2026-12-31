// a bump allocator on top of zalloc. grab a block, hand out slices by moving a counter,
// never free one slice, drop them all together. no bookkeeping per object
/*** includes ***/
#include <stdint.h>
#include <string.h>

#include "zalloc.h"
#include "region.h"

/*** defines ***/
#define BLOCK 4096 // usual block size, one page

// blocks form a list, newest first
struct rblock {
	struct rblock *next;
	size_t cap, used, pad; // room in data, how much is taken
	char data[];
};

void *region_alloc(region *r, size_t n) { // bump pointer's redemption arc
	if (n > PTRDIFF_MAX - BLOCK) return NULL; // keeps the rounding below from overflowing
	n = ((n ? n : 1) + 15) & ~(size_t)15; // everything stays 16 aligned
	struct rblock *b = r->head;
	if (!b || b->cap - b->used < n) { // no block or it doesnt fit: get another. oversize gets its own
		size_t cap = n > BLOCK - sizeof(*b) ? n : BLOCK - sizeof(*b);
		b = zalloc(sizeof(*b) + cap);
		if (!b) return NULL;
		b->next = r->head;
		b->cap = cap;
		b->used = 0;
		r->head = b;
	}
	void *p = b->data + b->used;
	b->used += n;
	return p;
}

// copy n bytes of s into the region & terminate it
char *region_strndup(region *r, const char *s, size_t n) {
	if (n >= PTRDIFF_MAX - BLOCK) return NULL;
	char *d = region_alloc(r, n + 1);
	if (!d) return NULL;
	if (n) memcpy(d, s, n);
	d[n] = '\0';
	return d;
}

// free all blocks except the newest, rewind that one
void region_reset(region *r) {
	if (!r->head) return;
	struct rblock *b = r->head->next;
	while (b) {
		struct rblock *next = b->next;
		zfree(b);
		b = next;
	}
	r->head->next = NULL;
	r->head->used = 0;
}

// reset, then drop the last one too
void region_destroy(region *r) {
	region_reset(r);
	zfree(r->head);
	r->head = NULL;
}
