slim: slim.c
	$(CC) slim.c -o slim -Wall -Wextra -Werror -pedantic -std=c99

# same thing with the sanitizers on, UB stops the program instead of just printing a warning
slim-asan: slim.c
	$(CC) slim.c -o slim-asan -g -Wall -Wextra -Werror -pedantic -std=c99 -fsanitize=address,undefined -fno-sanitize-recover=undefined

# drives the real binary in a pseudo terminal (needs python3), `make test BIN=./slim-asan` runs it on the sanitizer build
BIN ?= ./slim
test: $(BIN)
	python3 tests/indent_test.py $(BIN)

clean:
	rm -f slim slim-asan

.PHONY: test clean
