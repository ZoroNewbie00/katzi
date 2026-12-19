# -D_GNU_SOURCE does the job of the #define lines (they'd have to sit above the includes in EVERY file otherwise)
CC      ?= gcc
CFLAGS  = -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Wpedantic -Werror -g
FRONT   = lexer.c parser.c ast.c expand.c mem.c
SRC     = main.c exec.c builtins.c $(FRONT)

katsh: $(SRC) katsh.h
	$(CC) $(CFLAGS) $(SRC) -o $@

# same thing with the sanitizers on, catches leaks & memory bugs
katsh-asan: $(SRC) katsh.h
	$(CC) $(CFLAGS) -fsanitize=address,undefined $(SRC) -o $@

tests/test_lexer: tests/test_lexer.c $(FRONT) katsh.h
	$(CC) $(CFLAGS) -I. tests/test_lexer.c $(FRONT) -o $@

tests/test_parser: tests/test_parser.c $(FRONT) katsh.h
	$(CC) $(CFLAGS) -I. tests/test_parser.c $(FRONT) -o $@

test: katsh tests/test_lexer tests/test_parser
	./tests/test_lexer
	./tests/test_parser
	sh tests/run.sh

clean:
	rm -f katsh katsh-asan tests/test_lexer tests/test_parser

.PHONY: test clean
