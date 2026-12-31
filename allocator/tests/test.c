/*** includes ***/
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "zalloc.h"
#include "region.h"

// like assert, but cant be compiled out
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

// what we expect to find at p: n bytes, all equal to tag
typedef struct slot {
	unsigned char *p;
	size_t n;
	unsigned char tag;
} slot;

static unsigned rnd(unsigned *s) { return *s ^= *s << 13, *s ^= *s >> 17, *s ^= *s << 5; } // xorshift. seeded, so a failure replays

static size_t some_size(unsigned *s) { // mostly small, sometimes rude
	unsigned r = rnd(s) % 1000;
	if (r < 800) return rnd(s) % 256;
	if (r < 980) return rnd(s) % 8192;
	if (r < 999) return rnd(s) % 100000;
	return 100000 + rnd(s) % 500000;
}

// anyone scribbled on my block?
static void verify(const slot *x, size_t n) {
	for (size_t i = 0; i < n; i++) CHECK(x->p[i] == x->tag);
}

// random alloc / free / resize / calloc / aligned, checking contents every time
static void churn(slot *v, int nv, int ops, unsigned seed, int checks) {
	for (int op = 0; op < ops; op++) {
		slot *x = &v[rnd(&seed) % nv];
		size_t n = some_size(&seed), align = 16;
		unsigned what = rnd(&seed) % 10;
		if (x->p) {
			verify(x, x->n);
			if (what < 4) { // resize, contents must survive
				unsigned char *q = zrealloc(x->p, n + 1);
				CHECK(q);
				x->p = q;
				verify(x, x->n < n + 1 ? x->n : n + 1);
				x->n = n + 1;
			} else {
				zfree(x->p);
				x->p = NULL;
				continue;
			}
		} else {
			if (what == 0) {
				x->p = zcalloc(n, 1);
				CHECK(x->p);
				for (size_t i = 0; i < n; i++) CHECK(!x->p[i]);
			} else if (what == 1) {
				align = (size_t)32 << rnd(&seed) % 9;
				x->p = zaligned_alloc(align, n);
			} else x->p = zalloc(n);
			CHECK(x->p && !((uintptr_t)x->p % align));
			x->n = n;
		}
		CHECK(zusable_size(x->p) >= x->n);
		x->tag = rnd(&seed);
		memset(x->p, x->tag, x->n);
		if (checks && op % checks == 0) zcheck();
	}
}

// free whatever is left
static void drain(slot *v, int nv) {
	for (int i = 0; i < nv; i++)
		if (v[i].p) { verify(&v[i], v[i].n); zfree(v[i].p); v[i].p = NULL; }
}

/*** threads ***/
static void *mail[256]; // alloc here, free over there
static volatile int stop;

// churn + swap blocks w other threads, so frees cross arenas
static void *worker(void *arg) {
	unsigned seed = (uintptr_t)arg * 2654435761u + 1;
	slot v[100] = { 0 };
	for (int i = 0; i < 100; i++) {
		churn(v, 100, 300, seed + i, 0);
		for (int j = 0; j < 50; j++) {
			size_t *p = zalloc(8 + rnd(&seed) % 2000);
			CHECK(p);
			*p = 0xC0FFEE;
			size_t *old = __atomic_exchange_n(&mail[rnd(&seed) % 256], (void *)p, __ATOMIC_ACQ_REL);
			if (old) { CHECK(*old == 0xC0FFEE); zfree(old); }
		}
	}
	drain(v, 100);
	return NULL;
}

/*** things that should die ***/
static void twice_small(void) { void *p = zalloc(40); zfree(p); zfree(p); }
static void twice_mid(void) { void *p = zalloc(5000), *q = zalloc(16); zfree(p); zfree(p); zfree(q); }
static void twice_top(void) { void *p = zalloc(5000); zfree(p); zfree(p); }
static void stack_free(void) { _Alignas(16) char b[64] = { 0 }; zfree(b + 16); }
static void crooked(void) { char *p = zalloc(64); zfree(p + 8); }
#ifdef ZALLOC_DEBUG
static void one_past(void) { char *p = zalloc(10); p[10] = 1; zfree(p); }
static void ghost(void) { char *p = zalloc(100); zfree(p); p[3] = 1; ztrim(); }
#endif

// run f in a child process. pass = it got killed by abort()
static void dies(void (*f)(void), const char *name) {
	pid_t pid = fork();
	if (!pid) {
		if (!freopen("/dev/null", "w", stderr) || dup2(fileno(stderr), 2) < 0) _exit(2);
		f();
		_exit(0);
	}
	int st;
	waitpid(pid, &st, 0);
	if (!WIFSIGNALED(st) || WTERMSIG(st) != SIGABRT) { fprintf(stderr, "FAIL: %s survived\n", name); exit(1); }
}

// edges, then stress, region, crash tests, threads + fork
int main(void) {
	// edges
	void *z = zalloc(0);
	CHECK(z);
	zfree(z);
	zfree(NULL);
	errno = 0;
	CHECK(!zalloc(SIZE_MAX) && errno == ENOMEM);
	CHECK(!zcalloc(SIZE_MAX / 2, 3));
	CHECK(!zaligned_alloc(24, 8));
	CHECK(!zrealloc(zalloc(8), 0));
	char *big = zalloc(40 << 20); // past any threshold, then stretch it
	CHECK(big);
	big[0] = 1;
	big[(40 << 20) - 1] = 2;
	big = zrealloc(big, 80 << 20);
	CHECK(big && big[0] == 1 && big[(40 << 20) - 1] == 2);
	big = zrealloc(big, 1 << 20);
	CHECK(big && big[0] == 1);
	zfree(big);
	static void *many[100000]; // the old 1024 cap says hi
	for (int i = 0; i < 100000; i++) CHECK(many[i] = zalloc(1000)); // spills into a 2nd segment
	for (int i = 0; i < 100000; i += 2) zfree(many[i]);
	zcheck();
	for (int i = 1; i < 100000; i += 2) zfree(many[i]);
	ztrim();
	zcheck();

	static slot v[2000];
	for (unsigned seed = 1; seed <= 5; seed++) {
		churn(v, 2000, 40000, seed * 7919, 2000);
		drain(v, 2000);
		zcheck();
	}

	region r = { 0 };
	for (int round = 0; round < 100; round++) {
		for (int i = 0; i < 500; i++) {
			char *s = region_strndup(&r, "katsh", 5);
			CHECK(s && !strcmp(s, "katsh") && !((uintptr_t)s % 16));
		}
		CHECK(region_alloc(&r, 10000));
		region_reset(&r);
	}
	region_destroy(&r);

	dies(twice_small, "double free (pocket)");
	dies(twice_mid, "double free (bin)");
	dies(twice_top, "double free (top)");
	dies(stack_free, "stack free");
	dies(crooked, "crooked free");
#ifdef ZALLOC_DEBUG
	dies(one_past, "one byte overflow");
	dies(ghost, "use after free");
#endif

	pthread_t t[8];
	for (int i = 0; i < 8; i++) CHECK(!pthread_create(&t[i], NULL, worker, (void *)(uintptr_t)(i + 1)));
	for (int i = 0; i < 20; i++) { // fork in the middle of the chaos
		pid_t pid = fork();
		if (!pid) {
			for (int j = 0; j < 1000; j++) zfree(zalloc(j * 7));
			zcheck();
			_exit(0);
		}
		int st;
		waitpid(pid, &st, 0);
		CHECK(WIFEXITED(st) && !WEXITSTATUS(st));
	}
	for (int i = 0; i < 8; i++) pthread_join(t[i], NULL);
	for (int i = 0; i < 256; i++) zfree(mail[i]);
	ztrim();
	zcheck();
	puts("all good");
	return 0;
}
