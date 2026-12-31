#ifndef ZALLOC_H_
#define ZALLOC_H_

// the public face of zalloc.c. same rules as malloc & co, just w a z
#include <stddef.h>

/*** the usual suspects ***/
void *zalloc(size_t n); // zalloc(0) is a real pointer, like glibc. NULL means NULL
void zfree(void *p); // NULL is fine, twice is not
void *zcalloc(size_t count, size_t size); // zeroed
void *zrealloc(void *p, size_t n); // resize, contents come along. n = 0 frees
void *zaligned_alloc(size_t align, size_t n); // align = power of 2
size_t zusable_size(void *p); // what u really got, can be more than u asked

/*** housekeeping ***/
void zcheck(void); // walks everything. quiet = good
void zdump(void); // where did it all go
void ztrim(void); // hand idle pages back to the kernel

/*** config ***/
int zalloc_knob_check(const char *name, const char *value); // "tcache_count", "32". 1 ok, 0 who?, -1 bad value

/*** garbage, taken out ***/
size_t zcollect(void); // blocks freed. needs ZALLOC_NAMES_ONLY & one thread

#endif // ZALLOC_H_
