/*** includes ***/
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

// plain malloc on purpose. run it bare for glibc, preloaded for us
static unsigned rnd(unsigned *s) { return *s ^= *s << 13, *s ^= *s >> 17, *s ^= *s << 5; }

// 5 million random free + malloc pairs over a fixed set of slots, in ms
static double run(int slots, unsigned max) {
	static void *v[10000];
	unsigned s = 12345;
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	for (int i = 0; i < 5000000; i++) {
		int k = rnd(&s) % slots;
		free(v[k]);
		v[k] = malloc(rnd(&s) % max + 1);
		*(char *)v[k] = 1; // touch it, else the pages never really exist
	}
	for (int k = 0; k < slots; k++) { free(v[k]); v[k] = NULL; }
	clock_gettime(CLOCK_MONOTONIC, &b);
	return (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6;
}

int main(void) {
	printf("small %.0f ms\n", run(1000, 128));
	printf("mixed %.0f ms\n", run(10000, 8000));
	return 0;
}
