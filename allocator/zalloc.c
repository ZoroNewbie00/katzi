// zalloc: malloc, from scratch. katsh + zalloc = katzi
// #include this file in exactly ONE .c of ur program. thats the whole install
// by default it also takes over malloc & co, so libc's getline/strdup come along
//   -DZALLOC_NAMES_ONLY  keep libc's malloc, use z* by name (needed for zcollect)
//   -DZALLOC_DEBUG       canaries, poison, quarantine
//   off switch: ZALLOC=off in the env, or in ZALLOC_RC (see README)
// include it before other headers, or build with -D_GNU_SOURCE

// memory comes from the kernel in big slabs of address space (segments). we slice them into chunks
// a chunk = [prev_size][head][ur bytes..]. u get the pointer just past head
// head = size | flags. a free chunk also keeps fd/bk links inside, where ur bytes used to be
// free chunks wait in bins, sorted by size. the untouched tail of a segment is the "top"
// each thread has pockets (tcache) for small chunks, so most calls skip the lock
// huge requests skip all of this & get their own mmap
// 
// zalloc: pocket? -> mmap if huge -> lock arena -> bins -> top
// zfree:  vet the pointer -> pocket if small -> else merge w neighbours -> bin or top
// 
// file order: knobs, off switch, data, helpers, bins, top, arena alloc/free, threads, fork,
// init, big ones, debug, alloc, free, realloc & co, housekeeping, gc, takeover

/*** includes ***/
#ifndef ZALLOC_C_
#define ZALLOC_C_

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <ctype.h>
#include <dlfcn.h> // dlsym, for one stubborn function
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h> // mmap & friends, the only real source of memory
#include <sys/random.h> // a secret nobody can guess
#include <sys/stat.h>
#include <unistd.h>

#include "zalloc.h"

// sanitizers bring their own malloc & fight back. step aside
#ifndef ZALLOC_NAMES_ONLY
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define ZALLOC_ASIDE
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define ZALLOC_ASIDE
#endif
#endif
#endif

/*** knobs ***/
// every one works as ZALLOC_X=.. in the env or katshrc, & zalloc_x = .. in slimrc
// one index per knob. the enum & the table below must stay in the same order
// no allocating while parsing anything here: were not born yet
enum { K_ARENA_MAX, K_TCACHE, K_TCACHE_COUNT, K_TCACHE_MAX, K_MMAP_THRESHOLD, K_TRIM_THRESHOLD, K_TOP_PAD, K_COMMIT_STEP, K_QUARANTINE, K_CHECK, K_STATS, K_COUNT };
static const struct { const char *name, *env; } z_keys[K_COUNT] = {
	{ "arena_max", "ZALLOC_ARENA_MAX" }, { "tcache", "ZALLOC_TCACHE" }, { "tcache_count", "ZALLOC_TCACHE_COUNT" },
	{ "tcache_max", "ZALLOC_TCACHE_MAX" }, { "mmap_threshold", "ZALLOC_MMAP_THRESHOLD" }, { "trim_threshold", "ZALLOC_TRIM_THRESHOLD" },
	{ "top_pad", "ZALLOC_TOP_PAD" }, { "commit_step", "ZALLOC_COMMIT_STEP" }, { "quarantine", "ZALLOC_QUARANTINE" },
	{ "check", "ZALLOC_CHECK" }, { "stats", "ZALLOC_STATS" }
};
__attribute__((unused)) static size_t z_rcval[K_COUNT]; // what the rc file asked for
__attribute__((unused)) static unsigned char z_rcset[K_COUNT];

// tiny tolerant matcher. w has to be lowercase
static const char *z_word(const char *s, const char *w) { // s starts with w (any case)? then whats after it
	for (; *w; s++, w++)
		if (tolower((unsigned char)*s) != *w) return NULL;
	return s;
}

// our own strtoull: stdio & friends might call malloc, thats us
// (*t | 32) is the ascii lowercase trick
static int z_value(const char *s, size_t *out) { // 42, 64K, 2M, on, off. anything else = 0
	const char *t;
	size_t n = 0;
	if ((t = z_word(s, "on")) || (t = z_word(s, "true")) || (t = z_word(s, "yes"))) n = 1;
	else if (!(t = z_word(s, "off")) && !(t = z_word(s, "false")) && !(t = z_word(s, "no"))) {
		if (!isdigit((unsigned char)*s)) return 0;
		for (t = s; isdigit((unsigned char)*t); t++)
			if (n < ((size_t)1 << 32)) n = n * 10 + (size_t)(*t - '0'); // silly big gets clamped later anyway
		if ((*t | 32) == 'k') n <<= 10, t++;
		else if ((*t | 32) == 'm') n <<= 20, t++;
	}
	if (*t && !strchr(" \t\r#;\"'", *t)) return 0; // trailing junk like 12abc = nope
	*out = n;
	return 1;
}

int zalloc_knob_check(const char *name, const char *value) { // for config parsers. 1 ok, 0 no such knob, -1 bad value
	size_t n;
	for (int k = 0; k < K_COUNT; k++)
		if (!strcmp(name, z_keys[k].name)) return z_value(value, &n) ? 1 : -1;
	return 0;
}

#ifdef ZALLOC_ASIDE
// under a sanitizer the z* names just forward, so code compiles either way
/*** stunt doubles ***/
void *zalloc(size_t n) { return malloc(n); }
void zfree(void *p) { free(p); }
void *zcalloc(size_t c, size_t n) { return calloc(c, n); }
void *zrealloc(void *p, size_t n) { return realloc(p, n); }
size_t zusable_size(void *p) { return malloc_usable_size(p); }
void *zaligned_alloc(size_t a, size_t n) {
	void *p = NULL;
	int e = posix_memalign(&p, a < sizeof(void *) ? sizeof(void *) : a, n);
	if (e) errno = e;
	return p;
}
void zcheck(void) {}
void zdump(void) {}
void ztrim(void) {}
size_t zcollect(void) { return 0; }

#else

/*** the off switch ***/
// ZALLOC=off (env or rc file) sends everything back to glibc
// decided once, before the first byte. switching later = two heaps, one funeral
#ifndef ZALLOC_NAMES_ONLY
// glibc keeps its real allocator under these names. our way back
extern void *__libc_malloc(size_t);
extern void __libc_free(void *);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void *__libc_memalign(size_t, size_t);

static int z_offval = -1; // -1 = havent asked yet

// one line of rc file. anything that isnt about us is silently skipped
// knob == -1 means the line is the master switch
static void z_line(const char *s, int *off) { // `zalloc = off`, `ZALLOC_TCACHE=off`, export welcome
	const char *t;
	while (*s == ' ' || *s == '\t') s++;
	if ((t = z_word(s, "export "))) s = t;
	while (*s == ' ' || *s == '\t') s++;
	if (!(s = z_word(s, "zalloc"))) return;
	int knob = -1; // -1 = the on/off switch itself
	if (*s == '_') {
		for (int k = 0; k < K_COUNT && knob < 0; k++) {
			if (!(t = z_word(s + 1, z_keys[k].name))) continue;
			while (*t == ' ' || *t == '\t') t++;
			if (*t == '=') knob = k, s = t; // `tcache` mustnt eat `tcache_count`
		}
		if (knob < 0) return;
	}
	while (*s == ' ' || *s == '\t') s++;
	if (*s++ != '=') return;
	while (*s == ' ' || *s == '\t' || *s == '"' || *s == '\'') s++;
	size_t v;
	if (!z_value(s, &v)) return;
	if (knob < 0) *off = !v;
	else z_rcval[knob] = v, z_rcset[knob] = 1;
}

// reads a whole rc file in 512 byte sips & feeds z_line one line at a time
// buffers live on the stack, cuz no heap yet
__attribute__((unused)) static void z_rc(const char *dir, const char *name, int *off) { // open/read only, stdio wants memory
	char path[4096], buf[512], line[256];
	size_t d = dir ? strlen(dir) : 0, n = strlen(name), len = 0;
	if (d + n + 2 > sizeof(path)) return;
	if (d) { memcpy(path, dir, d); path[d++] = '/'; }
	memcpy(path + d, name, n + 1);
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC); // nonblock: a fifo named .slimrc shouldnt freeze u
	if (fd < 0) return;
	struct stat st;
	ssize_t got;
	if (!fstat(fd, &st) && S_ISREG(st.st_mode))
		while ((got = read(fd, buf, sizeof(buf))) > 0)
			for (ssize_t i = 0; i < got; i++) {
				if (buf[i] == '\n') { line[len] = '\0'; z_line(line, off); len = 0; }
				else if (len < sizeof(line) - 1) line[len++] = buf[i];
			}
	line[len] = '\0'; // last line, newline or not
	z_line(line, off);
	close(fd);
}

static int z_decide(void) { // env beats rc file beats the default (on)
	int off = 0, err = errno;
	const char *v = getenv("ZALLOC");
#if defined(ZALLOC_RC) && defined(ZALLOC_RC_VAR)
	{
		const char *custom = getenv(ZALLOC_RC_VAR), *home = getenv("HOME");
		if (custom && *custom) {
			if (!strncmp(custom, "$HOME/", 6)) z_rc(home, custom + 6, &off);
			else z_rc(NULL, custom, &off);
		} else {
			if (home) z_rc(home, ZALLOC_RC, &off);
#ifdef ZALLOC_RC_LOCAL
			z_rc(".", ZALLOC_RC, &off);
#endif
		}
	}
#endif
	size_t say;
	if (v && z_value(v, &say)) off = !say;
	__atomic_store_n(&z_offval, off, __ATOMIC_RELAXED);
	errno = err;
	return off;
}

// asked on every call, so the answer is cached after the first
static int z_off(void) {
	int v = __atomic_load_n(&z_offval, __ATOMIC_RELAXED);
	return v < 0 ? z_decide() : v;
}

static size_t z_libc_usable(void *p) { // glibc has no back door for this one
	static size_t (*f)(void *);
	if (!f) *(void **)&f = dlsym(RTLD_NEXT, "malloc_usable_size");
	return f ? f(p) : 0;
}
#define Z_OFF z_off()
#else
#define Z_OFF 0
#endif

/*** defines ***/
#define MINCHUNK 32 // header 16 + room for fd & bk
#define PREV_INUSE ((size_t)1) // my neighbour's business, kept on me
#define MMAPPED ((size_t)2) // lives alone
#define FLAGS ((size_t)15) // sizes are 16s, so 4 bits ride free
#define SEG_SIZE ((size_t)64 << 20) // aligned to itself. mask a pointer, find home
#define SEG_HDR ((size_t)32) // sizeof(z_seg), rounded up to 16
#define MAX_SEGS 1024 // x 64 MB = 64 GB. plenty
#define MAX_ARENAS 64 // ceiling for the arena_max knob
#define NBINS 128 // 0 unsorted, 2..63 exact, 64.. ranges
#define SMALL 1024 // below this every size gets its own bin
#define TC_BINS 64 // one pocket per size: 32, 48, 64..
#define TC_MAX 16 // default chunks per pocket
#define TC_LIMIT ((size_t)(TC_BINS + 1) * 16) // biggest chunk that gets pocketed
#define COMMIT_STEP ((size_t)128 << 10) // default bite size when the top grows
#define TOP_PAD ((size_t)64 << 10) // default slack left after trimming
#define MMAP_MIN ((size_t)128 << 10) // starting line for "huge"
#define MMAP_MAX ((size_t)32 << 20) // the line never climbs past this
#define QUARANTINE_CAP 4096 // debug waiting room, array size
// relaxed atomics: a neighbour may flip a flag in head while another thread reads it
#define LOAD(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)
#define STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELAXED)

/*** data ***/
// the unit of everything. chunks sit back to back:
//   [prev_size|head|..payload..][prev_size|head|..payload..]
// sizes let u walk forward, prev_size lets u walk back
typedef struct z_chunk {
	size_t prev_size; // real only if the guy before is free. otherwise its his data, dont touch
	size_t head; // size | flags
	struct z_chunk *fd, *bk; // only while free
} z_chunk;

// lives at the very start of each 64 MB segment
typedef struct z_seg {
	struct z_arena *ar;
	struct z_seg *next;
	char *end; // committed up to here
} z_seg;

// a whole private heap w its own lock. more arenas = less queueing
typedef struct z_arena {
	pthread_mutex_t lock;
	z_chunk *top; // the unexplored
	char *dirty; // how far we ever got
	z_chunk *last_rem; // leftovers, still warm
	z_seg *segs;
	uint64_t map[2]; // which bins might have smth
	z_chunk bins[NBINS]; // list heads dressed as chunks
} z_arena;

typedef struct z_big { // header of an mmapped block, sits right before its chunk
	struct z_big *prev, *next;
	char *map;
	size_t len;
} z_big;

// a pocketed chunk, seen as a plain linked list node
typedef struct z_tentry {
	struct z_tentry *next; // scrambled
	uintptr_t key; // "seen u before"
} z_tentry;

static struct { // everything in one box, so the gc knows what to look away from
	z_arena ar[MAX_ARENAS];
	unsigned narena, next; // how many arenas & whose turn it is
	z_seg *segs[MAX_SEGS]; // every segment ever. how we know a pointer is ours
	unsigned nsegs;
	pthread_mutex_t seg_lock, big_lock, q_lock; // for the 3 shared lists
	z_big *bigs; // all live mmapped blocks
	z_chunk *q[QUARANTINE_CAP]; // ring of recently freed (debug)
	unsigned qat;
	size_t mmap_at, trim_at, page, top_pad, step, tc_limit; // the knobs, resolved
	unsigned tc_count, qlen;
	uintptr_t secret; // random per run. cookies & tcache keys use it
	int fixed_mmap, fixed_trim, tcache, checking, threads;
	pthread_key_t key;
} z_g;

// per thread. no lock needed cuz nobody else can see it
static __thread struct {
	z_tentry *bin[TC_BINS];
	unsigned char n[TC_BINS];
	z_arena *ar;
	int state; // 0 unborn, 1 alive, 2 gone
} z_t;

static pthread_mutex_t z_init_lock = PTHREAD_MUTEX_INITIALIZER;
static int z_ready;

/*** little things ***/
static __attribute__((noreturn)) void z_die(const char *why) { // no printf, it might want memory. from us. now
	if (write(2, "zalloc: ", 8) < 0 || write(2, why, strlen(why)) < 0 || write(2, "\n", 1) < 0) {}
	abort();
}

// pointer math, one liners. c is a chunk (header), p is ur pointer (payload)
// mem() goes header -> payload, chunk_of() goes back
static size_t z_head(const z_chunk *c) { return LOAD(c->head); }
static void z_set_head(z_chunk *c, size_t v) { STORE(c->head, v); }
static size_t z_csize(const z_chunk *c) { return z_head(c) & ~FLAGS; }
static z_chunk *z_at(const z_chunk *c, ptrdiff_t off) { return (z_chunk *)((char *)c + off); }
static void *z_mem(const z_chunk *c) { return (char *)c + 16; }
static z_chunk *z_chunk_of(const void *p) { return (z_chunk *)((char *)p - 16); }
static size_t z_up(size_t n, size_t a) { return (n + a - 1) & ~(a - 1); } // round up, a must be a power of 2
static char *z_upp(char *p, size_t a) { return (char *)z_up((uintptr_t)p, a); }
static int z_inuse(const z_chunk *c) { return z_head(z_at(c, z_csize(c))) & PREV_INUSE; } // ask the next one
static void z_mark_used(z_chunk *c) { z_chunk *n = z_at(c, z_csize(c)); z_set_head(n, z_head(n) | PREV_INUSE); }

static size_t z_req2size(size_t n) { // 8 for the header, the other 8 is borrowed from next door
	size_t s = z_up(n + 8, 16);
	return s < MINCHUNK ? MINCHUNK : s;
}

static z_seg *z_seg_of(const void *p) { // never trust a pointer. look it up
	z_seg *s = (z_seg *)((uintptr_t)p & ~(SEG_SIZE - 1));
	unsigned n = __atomic_load_n(&z_g.nsegs, __ATOMIC_ACQUIRE);
	for (unsigned i = 0; i < n; i++)
		if (z_g.segs[i] == s) return s;
	return NULL;
}

/*** bins ***/
// size -> bin number. small: size/16. large: find the top bit (log2),
// then the next 2 bits pick 1 of 4 sub ranges
static int z_bin_of(size_t sz) {
	if (sz < SMALL) return (int)(sz / 16);
	int l = 63 - __builtin_clzll(sz); // 4 bins per doubling
	return 64 + (l - 10) * 4 + (int)((sz >> (l - 2)) & 3);
}

// pull a chunk out of its list. checks first that neighbours agree,
// an overflow that trashed links gets caught here (classic exploit spot)
static void z_unhook(z_chunk *c) {
	if (c->fd->bk != c || c->bk->fd != c || z_at(c, z_csize(c))->prev_size != z_csize(c)) z_die("free list got mangled");
	c->fd->bk = c->bk;
	c->bk->fd = c->fd;
}

// same, & forget it if it was the remembered leftover
static void z_unlink_chunk(z_arena *a, z_chunk *c) {
	z_unhook(c);
	if (a->last_rem == c) a->last_rem = NULL;
}

// insert into bin i. small bins: in at the head, out at the tail (fifo)
static void z_file_chunk(z_arena *a, int i, z_chunk *c) {
	z_chunk *h = &a->bins[i], *f = h->fd;
	if (i >= 64) while (f != h && z_csize(f) < z_csize(c)) f = f->fd; // ascending, so first fit = best fit
	c->fd = f;
	c->bk = f->bk;
	f->bk->fd = c;
	f->bk = c;
	a->map[i >> 6] |= (uint64_t)1 << (i & 63); // 128 bits in two words, 1 = bin maybe has smth
}

// mark free: own head, footer in the next chunk (prev_size), clear its
// "prev in use" bit. then file it
static void z_release(z_arena *a, z_chunk *c, size_t sz) { // c is officially free
	z_set_head(c, sz | PREV_INUSE); // free chunks never have free neighbours
	z_chunk *n = z_at(c, sz);
	n->prev_size = sz;
	z_set_head(n, z_head(n) & ~PREV_INUSE);
	z_file_chunk(a, sz < SMALL ? z_bin_of(sz) : 0, c); // small ones skip the waiting room
}

// first non empty bin >= i, skipping empties 64 at a time w the bitmap
static int z_next_bin(z_arena *a, int i) {
	while (i < NBINS) {
		uint64_t w = a->map[i >> 6] >> (i & 63);
		if (!w) { i = (i | 63) + 1; continue; }
		i += __builtin_ctzll(w); // ctz = how far to the next set bit
		if (a->bins[i].fd != &a->bins[i]) return i;
		a->map[i >> 6] &= ~((uint64_t)1 << (i & 63)); // the map lied, fix it now that we know
	}
	return -1;
}

/*** top & segments ***/
// a fresh segment. reserved as PROT_NONE (costs nothing), then only
// the first bite is made usable. aligned so seg_of can just mask
static z_seg *z_seg_new(z_arena *a) {
	// ask for double, keep the aligned half
	char *raw = mmap(NULL, 2 * SEG_SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (raw == MAP_FAILED) return NULL;
	char *base = z_upp(raw, SEG_SIZE);
	if (base > raw) munmap(raw, base - raw);
	munmap(base + SEG_SIZE, raw + SEG_SIZE - base);
	if (mprotect(base, z_g.step, PROT_READ | PROT_WRITE)) { munmap(base, SEG_SIZE); return NULL; }

	z_seg *s = (z_seg *)base;
	s->ar = a;
	s->end = base + z_g.step;
	pthread_mutex_lock(&z_g.seg_lock);
	if (z_g.nsegs == MAX_SEGS) {
		pthread_mutex_unlock(&z_g.seg_lock);
		munmap(base, SEG_SIZE);
		return NULL;
	}
	z_g.segs[z_g.nsegs] = s;
	__atomic_store_n(&z_g.nsegs, z_g.nsegs + 1, __ATOMIC_RELEASE);
	pthread_mutex_unlock(&z_g.seg_lock);
	s->next = a->segs; // newest first
	a->segs = s;
	return s;
}

static int z_top_grow(z_arena *a, size_t nb) { // stretch top where it stands
	if (!a->top) return 0; // brand new arena
	size_t have = z_csize(a->top);
	if (have >= nb + MINCHUNK) return 1;
	z_seg *s = z_seg_of(a->top);
	size_t room = (char *)s + SEG_SIZE - z_g.page - s->end; // last page never opens, thats the wall
	size_t more = z_up(nb + MINCHUNK - have, z_g.step);
	if (more > room) more = room;
	if (have + more < nb + MINCHUNK || mprotect(s->end, more, PROT_READ | PROT_WRITE)) return 0;
	STORE(s->end, s->end + more);
	z_set_head(a->top, (have + more) | PREV_INUSE);
	return 1;
}

// current segment is full. what was left of its top becomes a normal free chunk,
// followed by a size 0 "fence" so walkers & merging know where to stop
static void z_retire_top(z_arena *a) { // old segment gets a full stop, a chunk of size 0
	z_chunk *t = a->top;
	size_t sz = z_csize(t);
	if (sz < MINCHUNK + 16) { z_set_head(t, PREV_INUSE); return; }
	z_set_head(z_at(t, sz - 16), 0);
	z_release(a, t, sz - 16);
}

// make sure top can serve nb: grow it, or start a new segment
static int z_top_fit(z_arena *a, size_t nb) {
	if (z_top_grow(a, nb)) return 1;
	z_seg *s = z_seg_new(a);
	if (!s) return 0;
	if (a->top) z_retire_top(a);
	a->top = (z_chunk *)((char *)s + SEG_HDR);
	a->dirty = (char *)a->top;
	z_set_head(a->top, (size_t)(s->end - (char *)a->top) | PREV_INUSE);
	return z_top_grow(a, nb);
}

// carve nb off the front of the top, the rest stays top
static void z_take_top(z_arena *a, z_chunk *c, size_t nb, size_t total) { // c..c+total is ours, top starts after nb
	a->top = z_at(c, nb);
	z_set_head(a->top, (total - nb) | PREV_INUSE);
	z_set_head(c, nb | (z_head(c) & PREV_INUSE));
	if ((char *)a->top > a->dirty) a->dirty = (char *)a->top;
}

// give idle pages past the top back to the kernel. address stays ours,
// they come back zeroed when touched again
static void z_top_trim(z_arena *a) { // hoarding is bad
	char *from = z_upp((char *)a->top + MINCHUNK + z_g.top_pad, z_g.page), *to = z_upp(a->dirty, z_g.page);
	if (to <= from || (size_t)(to - from) < LOAD(z_g.trim_at)) return;
	madvise(from, to - from, MADV_DONTNEED);
	a->dirty = from;
}

/*** arena alloc & free (lock held) ***/
// the heart of free. merge w whoever is free next door (coalescing),
// so we dont end up w crumbs (fragmentation)
static void z_free_chunk(z_arena *a, z_chunk *c) {
	size_t sz = z_csize(c);
	z_chunk *n = z_at(c, sz);
	z_set_head(n, z_head(n) & ~PREV_INUSE); // even if we get swallowed. a 2nd free should notice
	if (!(z_head(c) & PREV_INUSE)) { // look back
		size_t psz = c->prev_size; // footer of the guy behind
		z_chunk *p = z_at(c, -(ptrdiff_t)psz);
		if (z_csize(p) != psz) z_die("footer lies. smth wrote past its end");
		z_unlink_chunk(a, p);
		sz += psz;
		c = p;
		n = z_at(c, sz);
	}
	if (n == a->top) { // back to the unexplored
		sz += z_csize(n);
		z_set_head(c, sz | PREV_INUSE);
		a->top = c;
		z_top_trim(a);
		return;
	}
	if (z_csize(n) && !z_inuse(n)) { // look ahead
		z_unlink_chunk(a, n);
		sz += z_csize(n);
	}
	z_release(a, c, sz);
}

// used by realloc & aligned alloc to cut off the tail
static void z_shrink(z_arena *a, z_chunk *c, size_t nb) { // keep nb, give back the change
	size_t sz = z_csize(c);
	if (sz - nb < MINCHUNK) return;
	z_chunk *r = z_at(c, nb);
	z_set_head(c, nb | (z_head(c) & PREV_INUSE));
	z_set_head(r, (sz - nb) | PREV_INUSE);
	z_free_chunk(a, r);
}

// serve nb from a bigger chunk, leftover goes back to the bins
static z_chunk *z_split(z_arena *a, z_chunk *c, size_t nb) { // c is unlinked & too big, or just right
	size_t sz = z_csize(c);
	if (sz - nb < MINCHUNK) { z_mark_used(c); return c; }
	z_set_head(c, nb | PREV_INUSE);
	z_release(a, z_at(c, nb), sz - nb);
	if (nb < SMALL) a->last_rem = z_at(c, nb);
	return c;
}

// find a chunk of size nb. tries cheapest first:
// 1 exact small bin  2 last leftover  3 sort the unsorted pile
// 4 smallest bin that fits (best fit)  5 cut from the top
static z_chunk *z_alloc_chunk(z_arena *a, size_t nb) {
	z_chunk *c, *h;
	if (nb < SMALL) {
		h = &a->bins[z_bin_of(nb)];
		if (h->bk != h) { // exact fit, oldest first
			c = h->bk;
			z_unlink_chunk(a, c);
			z_mark_used(c);
			return c;
		}
		if (a->last_rem && z_csize(a->last_rem) >= nb + MINCHUNK) { // keep neighbours together
			c = a->last_rem;
			z_unlink_chunk(a, c);
			return z_split(a, c, nb);
		}
	}
	for (h = &a->bins[0]; (c = h->bk) != h; ) { // sort the mail, unless one is exactly ours
		z_unhook(c);
		if (z_csize(c) == nb) {
			if (a->last_rem == c) a->last_rem = NULL;
			z_mark_used(c);
			return c;
		}
		z_file_chunk(a, z_bin_of(z_csize(c)), c);
	}
	for (int i = z_bin_of(nb); (i = z_next_bin(a, i)) >= 0; i++) {
		for (h = &a->bins[i], c = h->fd; c != h; c = c->fd) {
			if (z_csize(c) < nb) continue;
			z_unlink_chunk(a, c);
			return z_split(a, c, nb);
		}
	}
	if (!z_top_fit(a, nb)) return NULL;
	c = a->top;
	z_take_top(a, c, nb, z_csize(c));
	return c;
}

/*** threads ***/
// returns an arena, already locked. caller unlocks
static z_arena *z_lock_arena(void) { // busy? try the next door, then move in
	z_arena *a = z_t.ar;
	if (!pthread_mutex_trylock(&a->lock)) return a;
	for (unsigned i = 0; i < z_g.narena; i++)
		if (&z_g.ar[i] != a && !pthread_mutex_trylock(&z_g.ar[i].lock)) return z_t.ar = &z_g.ar[i];
	pthread_mutex_lock(&a->lock);
	return a;
}

// pointers in the pockets are xored w their own address >> 12, so an attacker
// who overwrites one cant aim it anywhere useful
#define SCRAMBLE(slot, p) ((z_tentry *)(((uintptr_t)(slot) >> 12) ^ (uintptr_t)(p))) // safe-linking. same spell both ways

// pockets are stacks: last freed, first reused (still warm in cpu cache)
static void z_tc_push(int i, z_chunk *c) {
	z_tentry *e = z_mem(c);
	e->key = z_g.secret;
	e->next = SCRAMBLE(&e->next, z_t.bin[i]);
	z_t.bin[i] = e;
	z_t.n[i]++;
}

static void *z_tc_pop(int i) {
	z_tentry *e = z_t.bin[i];
	if ((uintptr_t)e & 15) z_die("tcache poisoned"); // a tampered link unscrambles to garbage, usually unaligned
	z_t.bin[i] = SCRAMBLE(&e->next, e->next);
	z_t.n[i]--;
	e->key = 0;
	return e;
}

// empty pocket i down to keep, returning each chunk to its own arena
static void z_tc_drain(int i, int keep) {
	z_arena *a = NULL;
	while (z_t.n[i] > keep) {
		z_chunk *c = z_chunk_of(z_tc_pop(i));
		z_arena *own = z_seg_of(c)->ar; // might not be my arena, mail it back
		if (own != a) {
			if (a) pthread_mutex_unlock(&a->lock);
			pthread_mutex_lock(&(a = own)->lock);
		}
		z_free_chunk(a, c);
	}
	if (a) pthread_mutex_unlock(&a->lock);
}

static void z_thread_bye(void *unused) { // empty ur pockets on the way out
	(void)unused;
	for (int i = 0; i < TC_BINS; i++) z_tc_drain(i, 0);
	z_t.state = 2;
	__atomic_sub_fetch(&z_g.threads, 1, __ATOMIC_RELAXED);
}

// fork copies memory but not the other threads. a lock held by one of them
// would stay locked forever in the child, so grab all of them first
/*** fork ***/
static void z_fork_hold(void) { // nobody moves while we clone
	for (unsigned i = 0; i < z_g.narena; i++) pthread_mutex_lock(&z_g.ar[i].lock);
	pthread_mutex_lock(&z_g.seg_lock);
	pthread_mutex_lock(&z_g.big_lock);
	pthread_mutex_lock(&z_g.q_lock);
}

static void z_fork_parent(void) {
	pthread_mutex_unlock(&z_g.q_lock);
	pthread_mutex_unlock(&z_g.big_lock);
	pthread_mutex_unlock(&z_g.seg_lock);
	for (unsigned i = 0; i < z_g.narena; i++) pthread_mutex_unlock(&z_g.ar[i].lock);
}

static void z_fork_child(void) { // new world, new locks
	pthread_mutex_init(&z_g.q_lock, NULL);
	pthread_mutex_init(&z_g.big_lock, NULL);
	pthread_mutex_init(&z_g.seg_lock, NULL);
	for (unsigned i = 0; i < z_g.narena; i++) pthread_mutex_init(&z_g.ar[i].lock, NULL);
	z_g.threads = z_t.state == 1; // only child
}

/*** init ***/
// final value of a knob
static size_t z_knob(int k, size_t fallback) { // env beats rc file beats the default
	const char *e = getenv(z_keys[k].env);
	size_t v;
	if (e && z_value(e, &v)) return v;
	return z_rcset[k] ? z_rcval[k] : fallback;
}

static size_t z_clamp(size_t v, size_t lo, size_t hi) { return v < lo ? lo : v > hi ? hi : v; }

// runs once: secret, arenas, locks, knobs
static void z_setup(void) {
	z_g.page = sysconf(_SC_PAGESIZE);
	if (getrandom(&z_g.secret, sizeof(z_g.secret), GRND_NONBLOCK) != sizeof(z_g.secret))
		z_g.secret = (uintptr_t)&z_g ^ ((uintptr_t)getpid() << 17); // meh but ok
	z_g.secret |= 1;

	cpu_set_t cpus; // 8 arenas per usable cpu, like glibc
	unsigned n = !sched_getaffinity(0, sizeof(cpus), &cpus) ? 8 * CPU_COUNT(&cpus) : 8;
	n = z_knob(K_ARENA_MAX, n);
	z_g.narena = n < 1 ? 1 : n > MAX_ARENAS ? MAX_ARENAS : n;
	for (unsigned i = 0; i < z_g.narena; i++) {
		z_arena *a = &z_g.ar[i];
		pthread_mutex_init(&a->lock, NULL);
		for (int b = 0; b < NBINS; b++) a->bins[b].fd = a->bins[b].bk = &a->bins[b];
	}
	pthread_mutex_init(&z_g.seg_lock, NULL);
	pthread_mutex_init(&z_g.big_lock, NULL);
	pthread_mutex_init(&z_g.q_lock, NULL);

	size_t m = z_knob(K_MMAP_THRESHOLD, 0);
	z_g.fixed_mmap = m != 0;
	z_g.mmap_at = !m ? MMAP_MIN : z_clamp(m, 4096, MMAP_MAX);
	z_g.trim_at = z_knob(K_TRIM_THRESHOLD, (size_t)-1);
	z_g.fixed_trim = z_g.trim_at != (size_t)-1; // u picked, so it stays picked
	if (!z_g.fixed_trim) z_g.trim_at = MMAP_MIN;
	z_g.top_pad = z_clamp(z_knob(K_TOP_PAD, TOP_PAD), 0, MMAP_MAX);
	z_g.step = z_up(z_clamp(z_knob(K_COMMIT_STEP, COMMIT_STEP), z_g.page, MMAP_MAX), z_g.page);
	z_g.tc_count = z_clamp(z_knob(K_TCACHE_COUNT, TC_MAX), 0, 127);
	size_t tm = z_clamp(z_knob(K_TCACHE_MAX, TC_LIMIT - 8), 0, TC_LIMIT - 8); // in request bytes
	z_g.tc_limit = tm ? z_req2size(tm) : 0;
	z_g.tcache = z_knob(K_TCACHE, 1) && z_g.tc_count;
	z_g.qlen = z_clamp(z_knob(K_QUARANTINE, 256), 0, QUARANTINE_CAP);
	z_g.checking = z_knob(K_CHECK, 0) != 0;
	pthread_key_create(&z_g.key, z_thread_bye); // so thread_bye runs when a thread exits
}

static void z_dump_at_exit(void) { zdump(); }

// lazy init (double checked lock), then per thread sign up
// cheap after the first time: two ifs
static void z_enter(void) { // every door comes through here
	if (!__atomic_load_n(&z_ready, __ATOMIC_ACQUIRE)) {
		pthread_mutex_lock(&z_init_lock);
		int first = !z_ready;
		if (first) {
			z_setup();
			__atomic_store_n(&z_ready, 1, __ATOMIC_RELEASE);
		}
		pthread_mutex_unlock(&z_init_lock);
		if (first) { // these may allocate, which is fine now & not a sec earlier
			pthread_atfork(z_fork_hold, z_fork_parent, z_fork_child);
			if (z_knob(K_STATS, 0)) atexit(z_dump_at_exit);
		}
	}
	if (!z_t.state) {
		z_t.state = 1; // set first, setspecific might call back in
		z_t.ar = &z_g.ar[__atomic_fetch_add(&z_g.next, 1, __ATOMIC_RELAXED) % z_g.narena];
		__atomic_add_fetch(&z_g.threads, 1, __ATOMIC_RELAXED);
		pthread_setspecific(z_g.key, (void *)1);
	}
}

/*** the big ones ***/
static void z_big_link(z_big *b) {
	b->prev = NULL;
	b->next = z_g.bigs;
	if (z_g.bigs) z_g.bigs->prev = b;
	z_g.bigs = b;
}

static void z_big_unlink(z_big *b) {
	if ((b->prev ? b->prev->next : z_g.bigs) != b) z_die("big list got mangled"); // does the list still point at us?
	if (b->prev) b->prev->next = b->next;
	else z_g.bigs = b->next;
	if (b->next) b->next->prev = b->prev;
}

// write the headers of an mmapped block
static void z_big_stamp(z_chunk *c, char *map, size_t len) {
	z_big *b = (z_big *)c - 1;
	b->map = map;
	b->len = len;
	c->prev_size = z_g.secret ^ (uintptr_t)c; // the cookie
	z_set_head(c, (size_t)(map + len - z_g.page - (char *)c) | MMAPPED);
}

// cookie matches = we made this one
static int z_big_ok(const z_chunk *c) { return (z_head(c) & MMAPPED) && c->prev_size == (z_g.secret ^ (uintptr_t)c); }

// layout: [..pad..][z_big][chunk hdr][ur bytes][guard page]
static void *z_big_alloc(size_t n, size_t align) {
	size_t len = z_up(sizeof(z_big) + 16 + align + n, z_g.page) + z_g.page;
	char *map = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (map == MAP_FAILED) { errno = ENOMEM; return NULL; }
	mprotect(map + len - z_g.page, z_g.page, PROT_NONE); // guard page. run off the end, find out instantly
	z_chunk *c = z_chunk_of(z_upp(map + sizeof(z_big) + 16, align));
	z_big_stamp(c, map, len);
	pthread_mutex_lock(&z_g.big_lock);
	z_big_link((z_big *)c - 1);
	pthread_mutex_unlock(&z_g.big_lock);
	return z_mem(c);
}

// straight back to the kernel. also learns: if a program keeps allocating this
// size, raise the line so next time it comes from an arena (no syscalls)
static void z_big_free(z_chunk *c) {
	if (!z_big_ok(c)) z_die("free() of smth that was never mine");
	z_big *b = (z_big *)c - 1;
	size_t sz = z_csize(c);
	if (!z_g.fixed_mmap && sz > LOAD(z_g.mmap_at) && sz <= MMAP_MAX) { // u again? fine, next time u stay home
		STORE(z_g.mmap_at, sz);
		if (!z_g.fixed_trim) STORE(z_g.trim_at, 2 * sz);
	}
	pthread_mutex_lock(&z_g.big_lock);
	z_big_unlink(b);
	pthread_mutex_unlock(&z_g.big_lock);
	munmap(b->map, b->len);
}

__attribute__((unused)) static void *z_big_resize(z_chunk *c, size_t n) { // moves pages, not bytes. mremap rewires the page table
	z_big old = *((z_big *)c - 1);
	size_t off = (char *)z_mem(c) - old.map;
	size_t len = z_up(off + n, z_g.page) + z_g.page;
	char *to = mmap(NULL, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); // reserved, last page stays shut
	if (to == MAP_FAILED) return NULL;

	pthread_mutex_lock(&z_g.big_lock);
	z_big_unlink((z_big *)c - 1);
	if (mremap(old.map, old.len - z_g.page, len - z_g.page, MREMAP_MAYMOVE | MREMAP_FIXED, to) == MAP_FAILED) {
		z_big_link((z_big *)c - 1);
		pthread_mutex_unlock(&z_g.big_lock);
		munmap(to, len);
		return NULL;
	}
	munmap(old.map + old.len - z_g.page, z_g.page);
	c = z_chunk_of(to + off);
	z_big_stamp(c, to, len);
	z_big_link((z_big *)c - 1);
	pthread_mutex_unlock(&z_g.big_lock);
	return z_mem(c);
}

// block layout here: [ur n bytes][0xAB filler][n ^ secret]
// any write past n breaks the filler or the tail
/*** debug: trust issues ***/
// build w -DZALLOC_DEBUG = canaries behind every block, poison + waiting period after free
#ifdef ZALLOC_DEBUG
#define TAIL sizeof(size_t)
static size_t z_room(void *p) { z_chunk *c = z_chunk_of(p); return z_csize(c) - (z_head(c) & MMAPPED ? 16 : 8); } // usable bytes of a block
static size_t *z_tail_of(void *p) { return (size_t *)((char *)p + z_room(p) - TAIL); }

// paint the canary
static void *seal(void *p, size_t n) {
	if (!p) return p;
	memset((char *)p + n, 0xAB, z_room(p) - TAIL - n);
	*z_tail_of(p) = n ^ z_g.secret;
	return p;
}

// check the canary, hand back the size u asked for
static size_t z_unseal(void *p) {
	size_t v = *z_tail_of(p);
	if (v == ~z_g.secret) z_die("double free");
	size_t n = v ^ z_g.secret;
	if (n > z_room(p) - TAIL) z_die("wrote past the end (tail smashed)");
	for (size_t i = n; i < z_room(p) - TAIL; i++)
		if (((unsigned char *)p)[i] != 0xAB) z_die("wrote past the end");
	return n;
}
#else
#define TAIL 0
#define seal(p, n) (p)
#endif

/*** alloc ***/
// the fast path lives here
static void *z_raw_alloc(size_t n) { // n already includes any debug tail
	size_t nb = z_req2size(n);
	int i = (int)(nb / 16) - 2; // pocket number. 32 bytes = pocket 0
	if (nb <= z_g.tc_limit && z_t.bin[i]) return z_tc_pop(i); // no lock, no drama
	if (nb >= LOAD(z_g.mmap_at)) return z_big_alloc(n, 16);

	z_arena *a = z_lock_arena();
	z_chunk *c = z_alloc_chunk(a, nb);
	if (c && z_g.tcache && z_t.state == 1 && nb < SMALL && nb <= z_g.tc_limit) { // while we're here, stock up
		z_chunk *h = &a->bins[z_bin_of(nb)];
		while (z_t.n[i] < z_g.tc_count && h->bk != h) {
			z_chunk *x = h->bk;
			z_unlink_chunk(a, x);
			z_mark_used(x);
			z_tc_push(i, x);
		}
	}
	pthread_mutex_unlock(&a->lock);
	return c ? z_mem(c) : z_big_alloc(n, 16); // arena said no, ask the kernel directly
}

// front door. off switch, init, sanity, then the real work
void *zalloc(size_t n) {
#ifndef ZALLOC_NAMES_ONLY
	if (Z_OFF) return __libc_malloc(n);
#endif
	z_enter();
	if (n > PTRDIFF_MAX - 64) { errno = ENOMEM; return NULL; } // nice try
	void *p = z_raw_alloc(n + TAIL);
	p = seal(p, n);
	if (z_g.checking) zcheck();
	return p;
}

/*** free ***/
// is p really a live block of ours? alignment, segment, size, in use
// "next chunks prev-in-use bit is off" = already free
static z_seg *z_vet(void *p) { // NULL = a big one. anything dodgy never returns
	z_chunk *c = z_chunk_of(p);
	if ((uintptr_t)p & 15) z_die("free() of a crooked pointer");
	z_seg *s = z_seg_of(c);
	if (!s) {
		if (!z_big_ok(c)) z_die("free() of smth that was never mine");
		return NULL;
	}
	size_t sz = z_csize(c);
	if (sz < MINCHUNK || (sz & 15) || sz > (size_t)(LOAD(s->end) - (char *)c) - 16) z_die("bad pointer or trashed header");
	if (!z_inuse(c)) z_die("double free");
	return s;
}

// where a freed arena chunk goes
static void z_give_back(z_chunk *c) { // to the pocket if it fits, else home
	size_t sz = z_csize(c);
	if (sz <= z_g.tc_limit && z_g.tcache && z_t.state == 1) {
		int i = (int)(sz / 16) - 2;
		z_tentry *e = z_mem(c);
		if (e->key == z_g.secret) // smells familiar.. check properly
			for (z_tentry *x = z_t.bin[i]; x; x = SCRAMBLE(&x->next, x->next))
				if (x == e) z_die("double free");
		if (z_t.n[i] >= z_g.tc_count) z_tc_drain(i, z_g.tc_count / 2);
		z_tc_push(i, c);
		return;
	}
	z_arena *a = z_seg_of(c)->ar;
	pthread_mutex_lock(&a->lock);
	if (!z_inuse(c)) z_die("double free");
	z_free_chunk(a, c);
	pthread_mutex_unlock(&a->lock);
}

#ifdef ZALLOC_DEBUG
// debug only: leaving quarantine
static void z_parole(z_chunk *c) { // served its time. did anyone poke it meanwhile?
	unsigned char *p = z_mem(c);
	for (size_t i = 0; i < z_room(p) - TAIL; i++)
		if (p[i] != 0xDE) z_die("use after free");
	z_give_back(c);
}
#endif

void zfree(void *p) {
#ifndef ZALLOC_NAMES_ONLY
	if (Z_OFF) { __libc_free(p); return; }
#endif
	if (!p) return;
	int err = errno; // free() doesnt get to have opinions
	z_enter();
	z_seg *s = z_vet(p);
#ifdef ZALLOC_DEBUG
	z_unseal(p);
	if (s) {
		size_t len = z_room(p) - TAIL;
		*z_tail_of(p) = ~z_g.secret; // toe tag
		memset(p, 0xDE, len); // poison. reading freed memory now looks obviously wrong
		pthread_mutex_lock(&z_g.q_lock);
		z_chunk *old = z_chunk_of(p); // no waiting room = straight to parole
		if (z_g.qlen) {
			unsigned i = z_g.qat++ % z_g.qlen;
			old = z_g.q[i];
			z_g.q[i] = z_chunk_of(p);
		}
		pthread_mutex_unlock(&z_g.q_lock);
		if (old) z_parole(old);
	} else z_big_free(z_chunk_of(p));
#else
	if (s) z_give_back(z_chunk_of(p));
	else z_big_free(z_chunk_of(p));
#endif
	if (z_g.checking) zcheck();
	errno = err;
}

/*** the rest of the family ***/
// how many bytes u can actually touch at p
size_t zusable_size(void *p) {
#ifndef ZALLOC_NAMES_ONLY
	if (Z_OFF) return p ? z_libc_usable(p) : 0;
#endif
	if (!p) return 0;
	z_enter();
	z_vet(p);
#ifdef ZALLOC_DEBUG
	return z_unseal(p); // exactly what u asked for, not a byte of charity
#else
	z_chunk *c = z_chunk_of(p);
	return z_csize(c) - (z_head(c) & MMAPPED ? 16 : 8);
#endif
}

// zeroed array, w the count * size overflow check
void *zcalloc(size_t count, size_t size) {
#ifndef ZALLOC_NAMES_ONLY
	if (Z_OFF) return __libc_calloc(count, size);
#endif
	size_t n;
	if (__builtin_mul_overflow(count, size, &n)) { errno = ENOMEM; return NULL; }
	void *p = zalloc(n);
	if (p && !(z_head(z_chunk_of(p)) & MMAPPED)) memset(p, 0, n); // fresh mmap is already zeroes
	return p;
}

// tries not to move: shrink in place, grow into the top or a free neighbour,
// mremap for big ones. moving + copying is plan z
void *zrealloc(void *p, size_t n) {
#ifndef ZALLOC_NAMES_ONLY
	if (Z_OFF) return __libc_realloc(p, n);
#endif
	if (!p) return zalloc(n);
	if (!n) { zfree(p); return NULL; }
	if (n > PTRDIFF_MAX - 64) { errno = ENOMEM; return NULL; }
	size_t have = zusable_size(p);

#ifndef ZALLOC_DEBUG // debug always moves, stale pointers hate this trick
	z_chunk *c = z_chunk_of(p);
	z_seg *s = z_seg_of(c);
	size_t nb = z_req2size(n);
	if (!s) {
		if (n <= have && n > have / 2) return p;
		if (nb >= LOAD(z_g.mmap_at)) {
			void *q = z_big_resize(c, n);
			if (q) return q;
		}
	} else {
		z_arena *a = s->ar;
		pthread_mutex_lock(&a->lock);
		size_t sz = z_csize(c);
		z_chunk *nx = z_at(c, sz);
		if (sz < nb && nx == a->top && z_top_grow(a, nb - sz)) { // nothing after us but open road
			z_take_top(a, c, nb, sz + z_csize(a->top));
			sz = nb;
		} else if (sz < nb && nx != a->top && z_csize(nx) && !z_inuse(nx) && sz + z_csize(nx) >= nb) { // neighbour moved out
			z_unlink_chunk(a, nx);
			sz += z_csize(nx);
			z_set_head(c, sz | (z_head(c) & PREV_INUSE));
			z_mark_used(c);
		}
		if (sz >= nb) {
			z_shrink(a, c, nb);
			pthread_mutex_unlock(&a->lock);
			return p;
		}
		pthread_mutex_unlock(&a->lock);
	}
#endif

	void *q = zalloc(n); // fine, we move
	if (!q) return NULL;
	memcpy(q, p, have < n ? have : n);
	zfree(p);
	return q;
}

// over allocate, pick the aligned spot inside, free the bit in front
// & trim the bit behind
void *zaligned_alloc(size_t align, size_t n) {
	if (!align || (align & (align - 1))) { errno = EINVAL; return NULL; }
	if (align <= 16) return zalloc(n);
#ifndef ZALLOC_NAMES_ONLY
	if (Z_OFF) return __libc_memalign(align, n);
#endif
	z_enter();
	if (n > PTRDIFF_MAX / 4 || align > PTRDIFF_MAX / 4) { errno = ENOMEM; return NULL; }
	size_t nb = z_req2size(n + TAIL), want = nb + align + MINCHUNK; // overshoot, then carve
	void *p = NULL;
	if (want < LOAD(z_g.mmap_at)) {
		z_arena *a = z_lock_arena();
		z_chunk *c = z_alloc_chunk(a, want);
		if (c) {
			if ((uintptr_t)z_mem(c) & (align - 1)) {
				z_chunk *d = z_chunk_of(z_upp((char *)z_mem(c) + MINCHUNK, align));
				size_t lead = (char *)d - (char *)c;
				z_set_head(d, (z_csize(c) - lead) | PREV_INUSE);
				z_set_head(c, lead | (z_head(c) & PREV_INUSE));
				z_free_chunk(a, c);
				c = d;
			}
			z_shrink(a, c, nb);
			p = z_mem(c);
		}
		pthread_mutex_unlock(&a->lock);
	}
	if (!p) p = z_big_alloc(n + TAIL, align);
	return seal(p, n);
}

/*** housekeeping ***/
// pockets & quarantine back to the arenas
static void z_flush(void) { // empty every pocket this thread can reach
	z_enter();
#ifdef ZALLOC_DEBUG
	for (int i = 0; i < QUARANTINE_CAP; i++) {
		pthread_mutex_lock(&z_g.q_lock);
		z_chunk *c = z_g.q[i];
		z_g.q[i] = NULL;
		pthread_mutex_unlock(&z_g.q_lock);
		if (c) z_parole(c);
	}
#endif
	for (int i = 0; i < TC_BINS; i++) z_tc_drain(i, 0);
}

// walk every block currently handed out & call fn on it. the gc's eyes
__attribute__((unused)) static void z_each_live(void (*fn)(void *, size_t, void *), void *ctx) { // fn must not allocate from us
	z_enter();
	for (unsigned i = 0; i < z_g.narena; i++) {
		z_arena *a = &z_g.ar[i];
		pthread_mutex_lock(&a->lock);
		for (z_seg *s = a->segs; s; s = s->next)
			for (z_chunk *c = (z_chunk *)((char *)s + SEG_HDR); c != a->top && z_csize(c); c = z_at(c, z_csize(c)))
				if (z_inuse(c)) fn(z_mem(c), z_csize(c) - 8, ctx);
		pthread_mutex_unlock(&a->lock);
	}
	pthread_mutex_lock(&z_g.big_lock);
	for (z_big *b = z_g.bigs; b; b = b->next) {
		z_chunk *c = (z_chunk *)(b + 1);
		fn(z_mem(c), z_csize(c) - 16, ctx);
	}
	pthread_mutex_unlock(&z_g.big_lock);
}

// assert that survives -DNDEBUG & doesnt allocate
#define SURE(x) do { if (!(x)) z_die("zcheck: " #x); } while (0)

// the health inspector. O(everything), so only for debugging
void zcheck(void) {
#ifndef ZALLOC_NAMES_ONLY
	if (Z_OFF) return;
#endif
	z_enter();
	for (unsigned i = 0; i < z_g.narena; i++) {
		z_arena *a = &z_g.ar[i];
		size_t walked = 0, binned = 0;
		pthread_mutex_lock(&a->lock);
		for (z_seg *s = a->segs; s; s = s->next) { // pass 1: the streets
			z_chunk *c = (z_chunk *)((char *)s + SEG_HDR);
			int was_free = 0;
			for (; c != a->top && z_csize(c); c = z_at(c, z_csize(c))) {
				size_t sz = z_csize(c);
				SURE(sz >= MINCHUNK && !(sz & 15) && sz <= (size_t)(s->end - (char *)c) - 16);
				SURE((!(z_head(c) & PREV_INUSE)) == was_free);
				was_free = !z_inuse(c);
				if (was_free) {
					SURE(z_head(c) & PREV_INUSE); // no two free in a row
					SURE(z_at(c, sz)->prev_size == sz);
					walked++;
				}
			}
			SURE((!(z_head(c) & PREV_INUSE)) == was_free);
			if (c == a->top) SURE(!was_free && (char *)c + z_csize(c) == s->end);
		}
		for (int b = 0; b < NBINS; b++) { // pass 2: the address book
			z_chunk *h = &a->bins[b];
			for (z_chunk *c = h->fd; c != h; c = c->fd) {
				SURE(c->fd->bk == c && c->bk->fd == c);
				SURE(z_seg_of(c) && z_seg_of(c)->ar == a);
				SURE(!z_inuse(c));
				SURE(b == 0 || z_bin_of(z_csize(c)) == b);
				SURE(b < 64 || c->fd == h || z_csize(c->fd) >= z_csize(c));
				SURE(a->map[b >> 6] >> (b & 63) & 1);
				binned++;
			}
		}
		SURE(walked == binned); // everyone free is listed, once
		pthread_mutex_unlock(&a->lock);
	}
	pthread_mutex_lock(&z_g.big_lock);
	for (z_big *b = z_g.bigs; b; b = b->next) SURE(z_big_ok((z_chunk *)(b + 1)));
	pthread_mutex_unlock(&z_g.big_lock);
}

// numbers for ZALLOC_STATS
void zdump(void) {
#ifndef ZALLOC_NAMES_ONLY
	if (Z_OFF) return;
#endif
	z_enter();
	for (unsigned i = 0; i < z_g.narena; i++) {
		z_arena *a = &z_g.ar[i];
		size_t segs = 0, mapped = 0, nfree = 0, bytes = 0, top = 0;
		pthread_mutex_lock(&a->lock);
		for (z_seg *s = a->segs; s; s = s->next) { segs++; mapped += s->end - (char *)s; }
		for (int b = 0; b < NBINS; b++)
			for (z_chunk *c = a->bins[b].fd; c != &a->bins[b]; c = c->fd) { nfree++; bytes += z_csize(c); }
		if (a->top) top = z_csize(a->top);
		pthread_mutex_unlock(&a->lock); // print after, printing might allocate
		if (segs) dprintf(2, "arena %u: %zu seg, %zu KB committed, %zu free chunks (%zu B), top %zu B\n", i, segs, mapped >> 10, nfree, bytes, top);
	}
	size_t n = 0, bytes = 0;
	pthread_mutex_lock(&z_g.big_lock);
	for (z_big *b = z_g.bigs; b; b = b->next) { n++; bytes += b->len; }
	pthread_mutex_unlock(&z_g.big_lock);
	dprintf(2, "big: %zu maps, %zu KB | mmap from %zu KB\n", n, bytes >> 10, LOAD(z_g.mmap_at) >> 10);
}

// only whole pages can be returned, so round inwards
static void z_drop_pages(char *from, char *to) {
	from = z_upp(from, z_g.page);
	to = (char *)((uintptr_t)to & ~(z_g.page - 1));
	if (to > from) madvise(from, to - from, MADV_DONTNEED);
}

// like z_top_trim but everywhere, on demand
void ztrim(void) {
#ifndef ZALLOC_NAMES_ONLY
	if (Z_OFF) return;
#endif
	z_flush();
	for (unsigned i = 0; i < z_g.narena; i++) {
		z_arena *a = &z_g.ar[i];
		pthread_mutex_lock(&a->lock);
		for (int b = 0; b < NBINS; b++) // headers & links stay, the middle goes
			for (z_chunk *c = a->bins[b].fd; c != &a->bins[b]; c = c->fd) z_drop_pages((char *)c + MINCHUNK, (char *)c + z_csize(c));
		if (a->top) {
			z_drop_pages((char *)a->top + MINCHUNK, z_seg_of(a->top)->end);
			a->dirty = (char *)a->top;
		}
		pthread_mutex_unlock(&a->lock);
	}
}

#ifdef ZALLOC_NAMES_ONLY
/*** gc: taking out the trash ***/
// conservative mark & sweep. anything that looks like a pointer gets the benefit of the doubt
// sees: stack, registers, ur globals. blind to: TLS, libc's malloc, shared libs' globals

extern char __data_start[], _end[]; // the linker knows

// how it works: list every block, scan the roots for anything that looks like an
// address inside one, follow those blocks too (mark), free whatever nobody reached (sweep)
typedef struct z_obj {
	const char *p;
	size_t n;
	int seen;
} z_obj;

static z_obj *z_objs;
static size_t *z_todo; // our own stack, long lists dont get to blow the real one
static size_t z_nobj, z_cap, z_ntodo;

static void z_count(void *p, size_t n, void *ctx) { (void)p; (void)n; ++*(size_t *)ctx; } // pass 1: how many blocks

static void z_note(void *p, size_t n, void *ctx) { // pass 2: write them down
	(void)ctx;
	if (z_nobj < z_cap) z_objs[z_nobj++] = (z_obj){ p, n, 0 };
}

static int z_by_addr(const void *a, const void *b) {
	const char *x = ((const z_obj *)a)->p, *y = ((const z_obj *)b)->p;
	return (x > y) - (x < y);
}

// binary search: does v land inside a block? then mark it & queue it
static void z_maybe(const char *v) { // interior pointers count too
	size_t lo = 0, hi = z_nobj;
	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		if (z_objs[mid].p <= v) lo = mid + 1;
		else hi = mid;
	}
	if (!lo) return;
	z_obj *o = &z_objs[lo - 1];
	if (o->seen || v >= o->p + o->n) return;
	o->seen = 1;
	z_todo[z_ntodo++] = lo - 1;
}

// read every 8 byte word in [lo, hi) as a possible pointer
__attribute__((no_sanitize_address)) static void z_trace(const char *lo, const char *hi) {
	lo = (const char *)(((uintptr_t)lo + 7) & ~(uintptr_t)7);
	for (; lo + 8 <= hi; lo += 8) z_maybe(*(const char *const *)lo);
}

__attribute__((noinline)) static void z_trace_stack(const char *top) { // below us, so the caller's whole frame is in
	z_trace(__builtin_frame_address(0), top);
}

static void *z_pages(size_t n) {
	void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	return p == MAP_FAILED ? NULL : p;
}

// old frames leave old pointers lying around. wipe the floor before standing on it
__attribute__((noinline)) static void z_scrub(void) {
	volatile char junk[8192];
	for (size_t i = 0; i < sizeof(junk); i++) junk[i] = 0;
}

__attribute__((noinline)) static size_t z_collect(void) {
	__builtin_unwind_init(); // registers, spill ur secrets
	if (__atomic_load_n(&z_g.threads, __ATOMIC_RELAXED) > 1) return 0; // cant see everything? touch nothing

	pthread_attr_t attr;
	void *base;
	size_t len;
	if (pthread_getattr_np(pthread_self(), &attr)) return 0;
	pthread_attr_getstack(&attr, &base, &len);
	pthread_attr_destroy(&attr);

	z_flush(); // pocketed chunks look alive. they arent
	z_cap = 0;
	z_each_live(z_count, &z_cap);
	if (!z_cap) return 0; // nothing allocated, nothing to do
	size_t obytes = z_cap * sizeof(z_obj), tbytes = z_cap * sizeof(size_t);
	z_objs = z_pages(obytes);
	z_todo = z_pages(tbytes);
	size_t freed = 0;
	if (z_objs && z_todo) {
		z_nobj = z_ntodo = 0;
		z_each_live(z_note, NULL);
		qsort(z_objs, z_nobj, sizeof(z_obj), z_by_addr);

		const char *slo = (const char *)&z_g, *shi = (const char *)(&z_g + 1); // our own notes dont count as "using it"
		z_trace_stack((const char *)base + len);
		if (slo >= __data_start && shi <= _end) {
			z_trace(__data_start, slo);
			z_trace(shi, _end);
		} else z_trace(__data_start, _end);
		while (z_ntodo) { // marked blocks may point to more blocks
			z_obj *o = &z_objs[z_todo[--z_ntodo]];
			z_trace(o->p, o->p + o->n);
		}
		for (size_t i = 0; i < z_nobj; i++)
			if (!z_objs[i].seen) {
				zfree((void *)z_objs[i].p); // nobody called
				freed++;
			}
	}
	if (z_objs) munmap(z_objs, obytes);
	if (z_todo) munmap(z_todo, tbytes);
	z_objs = NULL;
	z_todo = NULL;
	return freed;
}

size_t zcollect(void) {
	z_scrub();
	return z_collect();
}
#else
size_t zcollect(void) { return 0; } // posing as malloc = libc's pointers hide where we cant look. hands off
#endif

#ifndef ZALLOC_NAMES_ONLY
/*** takeover ***/
// identity theft. link this & every malloc in the process is ours, libc's own included
// all or nothing: half a set = two heaps freeing each other's stuff

// same names as libc. the linker picks ours
void *malloc(size_t n) { return zalloc(n); }
void free(void *p) { zfree(p); }
void *calloc(size_t c, size_t n) { return zcalloc(c, n); }
void *realloc(void *p, size_t n) { return zrealloc(p, n); }
void *aligned_alloc(size_t a, size_t n) { return zaligned_alloc(a, n); }
void *memalign(size_t a, size_t n) { return zaligned_alloc(a, n); }
void *valloc(size_t n) { return zaligned_alloc(sysconf(_SC_PAGESIZE), n); }
size_t malloc_usable_size(void *p) { return zusable_size(p); }
int malloc_trim(size_t pad) { (void)pad; ztrim(); return 1; }

void *pvalloc(size_t n) {
	size_t pg = sysconf(_SC_PAGESIZE);
	if (n > SIZE_MAX - pg) { errno = ENOMEM; return NULL; }
	return zaligned_alloc(pg, (n + pg - 1) & ~(pg - 1));
}

int posix_memalign(void **out, size_t a, size_t n) { // returns the error, leaves errno be. posix is like that
	if (a < sizeof(void *) || (a & (a - 1))) return EINVAL;
	int err = errno;
	void *p = zaligned_alloc(a, n);
	errno = err;
	if (!p) return ENOMEM;
	*out = p;
	return 0;
}
#endif

#undef Z_OFF
// leave no macros behind
#undef MINCHUNK
#undef PREV_INUSE
#undef MMAPPED
#undef FLAGS
#undef SEG_SIZE
#undef SEG_HDR
#undef MAX_SEGS
#undef MAX_ARENAS
#undef NBINS
#undef SMALL
#undef TC_BINS
#undef TC_MAX
#undef TC_LIMIT
#undef COMMIT_STEP
#undef TOP_PAD
#undef MMAP_MIN
#undef MMAP_MAX
#undef QUARANTINE_CAP
#undef LOAD
#undef STORE
#undef SCRAMBLE
#undef TAIL
#undef seal
#undef SURE

#endif // ZALLOC_ASIDE
#endif // ZALLOC_C_
