# -D_GNU_SOURCE does the job of the #define lines (they'd have to sit above the includes in EVERY file otherwise)
CC      ?= gcc
CFLAGS  = -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Wpedantic -Werror -g -I. -I../libterm
# the pieces get built up in layers, so each unit test only links what it needs (& doesnt need stubs for the rest)
PARSE   = lexer.c parser.c ast.c vars.c mem.c
FRONT   = $(PARSE) expand.c arith.c glob.c
TERM    = ../libterm/libterm.c
SRC     = main.c input.c exec.c redir.c trap.c test.c builtins.c jobs.c lineedit.c history.c complete.c $(TERM) $(FRONT)
UNIT    = tests/test_lexer tests/test_parser tests/test_expand tests/test_glob tests/test_term tests/test_history tests/test_complete

katsh: $(SRC) katsh.h ../libterm/libterm.h
	$(CC) $(CFLAGS) $(SRC) -o $@

# same thing with the sanitizers on, catches leaks & memory bugs. undefined behaviour stops the program instead of just printing a warning
katsh-asan: $(SRC) katsh.h ../libterm/libterm.h
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=undefined $(SRC) -o $@

tests/test_lexer: tests/test_lexer.c lexer.c mem.c katsh.h
	$(CC) $(CFLAGS) tests/test_lexer.c lexer.c mem.c -o $@

tests/test_parser: tests/test_parser.c $(PARSE) katsh.h
	$(CC) $(CFLAGS) tests/test_parser.c $(PARSE) -o $@

tests/test_expand: tests/test_expand.c $(FRONT) katsh.h
	$(CC) $(CFLAGS) tests/test_expand.c $(FRONT) -o $@

tests/test_glob: tests/test_glob.c glob.c mem.c katsh.h
	$(CC) $(CFLAGS) tests/test_glob.c glob.c mem.c -o $@

tests/test_term: tests/test_term.c $(TERM) ../libterm/libterm.h
	$(CC) $(CFLAGS) tests/test_term.c $(TERM) -o $@

tests/test_history: tests/test_history.c history.c vars.c mem.c katsh.h
	$(CC) $(CFLAGS) tests/test_history.c history.c vars.c mem.c -o $@

tests/test_complete: tests/test_complete.c complete.c vars.c mem.c katsh.h
	$(CC) $(CFLAGS) tests/test_complete.c complete.c vars.c mem.c -o $@

# needs AFL++ installed. runs till u ctrl-c it, anything it breaks lands in tests/findings/default/crashes & hangs
tests/fuzz_parse: tests/fuzz_parse.c $(PARSE) katsh.h
	AFL_USE_ASAN=1 AFL_USE_UBSAN=1 afl-clang-fast $(filter-out -Werror -Wpedantic,$(CFLAGS)) tests/fuzz_parse.c $(PARSE) -o $@

fuzz: tests/fuzz_parse
	afl-fuzz -i tests/diff -o tests/findings -- tests/fuzz_parse

# the unit tests, then the scripts (tests/run.sh). test also runs the ones that need a real terminal (tests/pty_test.py, needs python3)
test-quick: katsh $(UNIT)
	for t in $(UNIT); do ./$$t || exit 1; done
	sh tests/run.sh
	sh tests/diff.sh

test: test-quick
	python3 tests/pty_test.py ./katsh

katsh katsh-asan tests/fuzz_parse $(UNIT): ../allocator/zalloc.c ../allocator/zalloc.h

# the example config, turned into C strings so the binary can write it out. removed once built
katshrc_default.h: katshrc.example
	sed 's/\\/\\\\/g; s/"/\\"/g; s/.*/"&",/' $< > $@
katsh katsh-asan: katshrc_default.h
.INTERMEDIATE: katshrc_default.h

clean:
	rm -f katsh katsh-asan $(UNIT) tests/fuzz_parse katshrc_default.h
	rm -rf tests/findings

.PHONY: test test-quick fuzz clean
