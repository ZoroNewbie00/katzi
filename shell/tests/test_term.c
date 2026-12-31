#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "libterm.h"

// table of byte sequences -> the keys they should come out as. the bytes get fed in thru a pipe as if they were typed
static const struct { const char *bytes; int keys[4]; int n; } cases[] = {
	{ "a", { 'a' }, 1 },
	{ "\r", { '\r' }, 1 },
	{ "\x7f", { 127 }, 1 },
	{ "\x03", { 3 }, 1 },
	{ "\xc3\xa9", { 0xc3, 0xa9 }, 2 }, // utf-8 bytes come thru one at a time
	{ "ab", { 'a', 'b' }, 2 },
	{ "\x1b", { TK_ESC }, 1 },
	{ "\x1b[", { TK_ESC }, 1 },        // cut short
	{ "\x1bO", { TK_ESC }, 1 },
	{ "\x1b[A", { TK_ARROW_UP }, 1 },
	{ "\x1b[B", { TK_ARROW_DOWN }, 1 },
	{ "\x1b[C", { TK_ARROW_RIGHT }, 1 },
	{ "\x1b[D", { TK_ARROW_LEFT }, 1 },
	{ "\x1bOA", { TK_ARROW_UP }, 1 },
	{ "\x1bOD", { TK_ARROW_LEFT }, 1 },
	{ "\x1b[H", { TK_HOME }, 1 },
	{ "\x1b[F", { TK_END }, 1 },
	{ "\x1bOH", { TK_HOME }, 1 },
	{ "\x1bOF", { TK_END }, 1 },
	{ "\x1b[1~", { TK_HOME }, 1 },
	{ "\x1b[7~", { TK_HOME }, 1 },
	{ "\x1b[4~", { TK_END }, 1 },
	{ "\x1b[8~", { TK_END }, 1 },
	{ "\x1b[3~", { TK_DELETE }, 1 },
	{ "\x1b[5~", { TK_PAGE_UP }, 1 },
	{ "\x1b[6~", { TK_PAGE_DOWN }, 1 },
	{ "\x1b[1;5C", { TK_CTRL_RIGHT }, 1 },
	{ "\x1b[1;5D", { TK_CTRL_LEFT }, 1 },
	{ "\x1b[1;3C", { TK_ALT_F }, 1 },
	{ "\x1b[1;3D", { TK_ALT_B }, 1 },
	{ "\x1b[1;2A", { TK_SHIFT_UP }, 1 },
	{ "\x1b[1;2D", { TK_SHIFT_LEFT }, 1 },
	{ "\x1b[1;2F", { TK_SHIFT_END }, 1 },
	{ "\x1b[Z", { TK_SHIFT_TAB }, 1 },
	{ "\x1b[200~", { TK_PASTE_START }, 1 },
	{ "\x1b[201~", { TK_PASTE_END }, 1 },
	{ "\x1b[99~z", { 'z' }, 1 },       // unknown, eaten whole
	{ "\x1b" "b", { TK_ALT_B }, 1 },
	{ "\x1b" "f", { TK_ALT_F }, 1 },
	{ "\x1b" "d", { TK_ALT_D }, 1 },
	{ "\x1b\x7f", { TK_ALT_BACKSPACE }, 1 },
	{ "\x1bx", { TK_ESC, 'x' }, 2 },   // alt-x isnt bound: the Esc stands alone, x is its own key
	{ "\x1b\x1b", { TK_ESC, TK_ESC }, 2 },
	{ "\x1b[Aab", { TK_ARROW_UP, 'a', 'b' }, 3 },
};

int main(void) {
	int failed = 0, total = (int)(sizeof(cases) / sizeof(cases[0]));
	for (int i = 0; i < total; i++) {
		int fd[2];
		size_t len = strlen(cases[i].bytes);
		if (pipe(fd) == -1 || write(fd[1], cases[i].bytes, len) != (ssize_t)len) return 1;
		close(fd[1]);
		dup2(fd[0], STDIN_FILENO);
		close(fd[0]);

		int got = 0, ok = 1, k;
		while ((k = term_read_key()) != TK_EOF) {
			if (got >= cases[i].n || k != cases[i].keys[got]) ok = 0;
			got++;
		}
		if (!ok || got != cases[i].n) {
			printf("FAIL term case %d: %d keys, wanted %d\n", i, got, cases[i].n);
			failed++;
		}
	}
	printf("term: %d/%d passed\n", total - failed, total);
	return failed != 0;
}
