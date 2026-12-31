#ifndef REGION_H_
#define REGION_H_

#include <stddef.h>

// for stuff that lives & dies together. a command line's tokens, its AST..
// zeroed struct = ready to go
// use: region r = { 0 }; alloc all u want; region_reset(&r) between rounds
typedef struct region {
	struct rblock *head;
} region;

void *region_alloc(region *r, size_t n); // NULL = no memory
char *region_strndup(region *r, const char *s, size_t n); // strndup, but it dies w the region
void region_reset(region *r); // forget everything, keep one block warm
void region_destroy(region *r);

#endif // REGION_H_
