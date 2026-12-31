// throws random bytes at the lexer & parser. nothing gets executed, the only goal = no crash, no hang, no leak
// with AFL++: make fuzz. without it, it just runs the files u give it (handy for replaying a crash)

/*** includes ***/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "katsh.h"

/*** one input ***/
static FILE *sink; // the printers write here

static void try_input(const char *src) {
	TokenList tl;
	if (lex(src, &tl) != LEX_OK) return;
	Node *tree = NULL;
	if (parse(&tl, &tree) == PARSE_OK && tree) { // walking the whole tree too, both printers
		ast_print(sink, tree);
		ksh_free(ast_text(tree));
		ast_free(tree);
	}
	toklist_free(&tl);
}

/*** main ***/
#define MAX_INPUT (1 << 16)

static void run_fd(int fd) {
	static char buf[MAX_INPUT + 1];
	size_t len = 0;
	ssize_t n;
	while (len < MAX_INPUT && (n = read(fd, buf + len, MAX_INPUT - len)) > 0) len += (size_t)n;
	buf[len] = '\0'; // a 0 byte in the middle just ends it early, same as the shell
	try_input(buf);
}

int main(int argc, char **argv) {
	sink = fopen("/dev/null", "w");
	if (!sink) return 1;
	// some aliases, so the token splicing gets hammered too
	alias_set("a", "a x ");
	alias_set("b", "if a; then ");
	alias_set("c", "");
	alias_set("d", "c d; ( ");
	alias_set("e", "b c d e ");
	if (argc > 1) {
		for (int i = 1; i < argc; i++) {
			FILE *f = fopen(argv[i], "r");
			if (!f) { perror(argv[i]); return 1; }
			run_fd(fileno(f));
			fclose(f);
		}
	} else {
#ifdef __AFL_LOOP
		while (__AFL_LOOP(1000)) run_fd(0); // many inputs per process, way faster
#else
		run_fd(0);
#endif
	}
	fclose(sink);
	return 0;
}
