# -D_GNU_SOURCE does the job of the #define lines (they'd have to sit above the includes in EVERY file otherwise)
CC      ?= gcc
CFLAGS  = -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Wpedantic -Werror -g
# the pieces get built up in layers, so each unit test only links what it needs (& doesnt need stubs for the rest)
PARSE   = lexer.c parser.c ast.c vars.c mem.c
FRONT   = $(PARSE) expand.c glob.c
SRC     = main.c exec.c builtins.c $(FRONT)
UNIT    = tests/test_lexer tests/test_parser tests/test_expand tests/test_glob

katsh: $(SRC) katsh.h
	$(CC) $(CFLAGS) $(SRC) -o $@

# same thing with the sanitizers on, catches leaks & memory bugs
katsh-asan: $(SRC) katsh.h
	$(CC) $(CFLAGS) -fsanitize=address,undefined $(SRC) -o $@

tests/test_lexer: tests/test_lexer.c lexer.c mem.c katsh.h
	$(CC) $(CFLAGS) -I. tests/test_lexer.c lexer.c mem.c -o $@

tests/test_parser: tests/test_parser.c $(PARSE) katsh.h
	$(CC) $(CFLAGS) -I. tests/test_parser.c $(PARSE) -o $@

tests/test_expand: tests/test_expand.c $(FRONT) katsh.h
	$(CC) $(CFLAGS) -I. tests/test_expand.c $(FRONT) -o $@

tests/test_glob: tests/test_glob.c glob.c mem.c katsh.h
	$(CC) $(CFLAGS) -I. tests/test_glob.c glob.c mem.c -o $@

test: katsh $(UNIT)
	for t in $(UNIT); do ./$$t || exit 1; done
	sh tests/run.sh

clean:
	rm -f katsh katsh-asan $(UNIT)

.PHONY: test clean
