# slim & katsh dont need this file, they #include zalloc.c. this is for testing it
CC      ?= gcc
CFLAGS  = -std=gnu11 -Wall -Wextra -Werror -O2 -g -pthread
BY_NAME = -DZALLOC_NAMES_ONLY
DEPS    = zalloc.c zalloc.h region.c region.h

all: libzalloc.so

# for any program, no rebuild: LD_PRELOAD=./libzalloc.so ls
libzalloc.so: zalloc.c zalloc.h
	$(CC) $(CFLAGS) -fPIC -shared -ftls-model=initial-exec -fno-builtin zalloc.c -o $@

demo: main.c $(DEPS)
	$(CC) $(CFLAGS) $(BY_NAME) main.c zalloc.c -o $@

# the same tests under every flavour: takeover, by name, debug, ubsan, gc, preload
test: libzalloc.so tests/bench
	$(CC) $(CFLAGS) -I. tests/test.c zalloc.c region.c -o tests/test-run && ./tests/test-run
	$(CC) $(CFLAGS) -I. $(BY_NAME) tests/test.c zalloc.c region.c -o tests/test-run && ./tests/test-run
	$(CC) $(CFLAGS) -I. -DZALLOC_DEBUG tests/test.c zalloc.c region.c -o tests/test-run && ./tests/test-run
	$(CC) $(CFLAGS) -I. $(BY_NAME) -fsanitize=undefined -fno-sanitize-recover=all tests/test.c zalloc.c region.c -o tests/test-run && ./tests/test-run
	$(CC) $(CFLAGS) -I. $(BY_NAME) tests/test_gc.c zalloc.c -o tests/test-run && ./tests/test-run
	$(CC) $(CFLAGS) -I. $(BY_NAME) -O0 tests/test_gc.c zalloc.c -o tests/test-run && ./tests/test-run
	LD_PRELOAD=./libzalloc.so ./tests/bench >/dev/null && echo preload good
	rm -f tests/test-run tests/bench libzalloc.so

tests/bench: tests/bench.c
	$(CC) $(CFLAGS) -I. -fno-builtin $< -o $@

bench: tests/bench

clean:
	rm -f *.o *.so t demo bench tests/test-run tests/bench

.PHONY: all test bench clean
