/*** includes ***/
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "katsh.h"

/*** one complete command ***/
typedef struct { char *s; size_t len, cap; } Text;

static void text_add(Text *t, const char *s) {
	size_t n = strlen(s);
	if (t->len + n + 1 > t->cap) {
		t->cap = (t->len + n + 1) * 2;
		t->s = ksh_realloc(t->s, t->cap);
	}
	memcpy(t->s + t->len, s, n + 1);
	t->len += n;
}

static int lines_read; // how many lines of the current source we've gone thru

// grabbing lines until they add up to ONE complete command. an open quote, an `if` with no `fi` or a dangling | && || means
// "not done yet", so we ask for another line & glue it on (with the newline), then lex + parse the whole thing again
int read_command(LineReader next, void *ctx, Node **tree) {
	*tree = NULL;
	char *line;
	int rc = next(ctx, 0, &line);
	if (rc == LE_INTR) return RC_INTR;
	if (rc == LE_EOF) return RC_EOF;
	int first_line = ++lines_read;

	Text t = { NULL, 0, 0 };
	text_add(&t, line);
	ksh_free(line);

	for (;;) {
		TokenList tl;
		ParseStatus ps = PARSE_OK;
		LexStatus ls = lex(t.s, &tl);
		if (ls == LEX_OK) {
			lex_shift_lines(&tl, first_line - 1);
			ps = parse(&tl, tree);
			toklist_free(&tl);
		}

		if (ls == LEX_OK && ps == PARSE_OK) { ksh_free(t.s); return RC_OK; } // *tree is NULL for a blank line, thats fine
		if (ls == LEX_OK && ps == PARSE_ERROR) { ksh_free(t.s); return RC_SYNTAX; } // parser already printed the complaint

		// incomplete. inside a here-document we know exactly which line we're waiting for, so no point re-lexing till it shows
		char delim[256];
		snprintf(delim, sizeof(delim), "%s", ls == LEX_INCOMPLETE ? lex_heredoc_wait() : "");
		int done;
		do {
			rc = next(ctx, 1, &line);
			if (rc != LE_OK) {
				ksh_free(t.s);
				if (rc == LE_INTR) return RC_INTR; // Ctrl-C at a > prompt throws the half typed command away
				fprintf(stderr, "ksh: syntax error: unexpected end of input\n");
				return RC_SYNTAX;
			}
			lines_read++;
			text_add(&t, "\n");
			text_add(&t, line);
			done = !*delim || strcmp(line + strspn(line, "\t"), delim) == 0;
			ksh_free(line);
		} while (!done);
	}
}

/*** running a whole source ***/
// one command at a time, so line 1 runs even if line 9 is broken. `before` = the line number this source starts after
static int run_source(LineReader next, void *ctx, int before) {
	static int nesting;
	if (nesting >= 200) {
		fprintf(stderr, "ksh: eval / source nested too deep\n");
		shell_fatal(2);
		return 2;
	}
	nesting++;

	int status = 0;
	int outer_lines = lines_read;
	lines_read = before;
	while (flow == FLOW_NONE) {
		Node *tree;
		int r = read_command(next, ctx, &tree);
		if (r == RC_EOF) break;
		if (r != RC_OK) {
			status = 2; // 2 = syntax error, same as dash
			shell_fatal(2); // POSIX: a script with a syntax error stops
			break;
		}
		if (!tree) continue;
		if (show_ast) {
			ast_print(stderr, tree);
			fputc('\n', stderr);
		}
		exec_node(tree);
		status = last_status;
		ast_free(tree);
	}
	nesting--;
	lines_read = outer_lines;
	if (flow != FLOW_NONE) return last_status;
	last_status = status; // an empty eval is a success
	return status;
}

static int from_string(void *ctx, int more, char **out) {
	const char **p = ctx;
	(void)more;
	if (!**p) return LE_EOF;
	const char *nl = strchr(*p, '\n');
	size_t n = nl ? (size_t)(nl - *p) : strlen(*p);
	*out = ksh_strndup(*p, n);
	*p += n + (nl != NULL);
	return LE_OK;
}

static int from_file(void *ctx, int more, char **out) {
	FILE *f = ctx;
	(void)more;
	size_t cap = 128, len = 0;
	char *buf = ksh_malloc(cap);
	int c; // int not char, cuz EOF has to be diff from every real byte

	for (;;) {
		c = getc(f);
		if (c == EOF && ferror(f) && errno == EINTR) { // a trapped signal woke the read up, not the end of the input
			clearerr(f);
			checkpoint();
			if (flow != FLOW_NONE) break;
			continue;
		}
		if (c == EOF || c == '\n') break;
		if (c == '\0') continue;
		if (len + 1 >= cap) buf = ksh_realloc(buf, cap *= 2);
		buf[len++] = (char)c;
	}
	if (c == EOF && len == 0) {
		ksh_free(buf);
		return LE_EOF;
	}
	buf[len] = '\0'; // null terminating the string
	if (opt.v) fprintf(stderr, "%s\n", buf); // set -v: showing the line as it came in
	*out = buf;
	return LE_OK;
}

int run_string(const char *s) { // eval & traps count on from the line that ran em
	return run_source(from_string, &s, cur_line ? cur_line - 1 : 0);
}

int run_file(FILE *f) { // a file has its own line numbers
	return run_source(from_file, f, 0);
}
