// optional: make slim run on libterm instead of its own terminal code.

#include "libterm.c" // yea the .c, on purpose. that way `gcc slim.c` is still the whole compile cmd

static int slimReadKey(void) { // libterms' key names -> slims' key names
	int k = term_read_key();
	switch (k) {
		case TK_EOF: die("read"); break;
		case TK_ARROW_UP: return ARROW_UP;
		case TK_ARROW_DOWN: return ARROW_DOWN;
		case TK_ARROW_LEFT:
		case TK_CTRL_LEFT:
		case TK_ALT_B: return ARROW_LEFT;
		case TK_ARROW_RIGHT:
		case TK_CTRL_RIGHT:
		case TK_ALT_F: return ARROW_RIGHT;
		case TK_HOME: return HOME_KEY;
		case TK_END: return END_KEY;
		case TK_DELETE: return DEL_KEY;
		case TK_PAGE_UP: return PAGE_UP;
		case TK_PAGE_DOWN: return PAGE_DOWN;
		case TK_SHIFT_UP: return SEL_UP;
		case TK_SHIFT_DOWN: return SEL_DOWN;
		case TK_SHIFT_LEFT: return SEL_LEFT;
		case TK_SHIFT_RIGHT: return SEL_RIGHT;
		case TK_SHIFT_HOME: return SEL_HOME;
		case TK_SHIFT_END: return SEL_END;
		case TK_PASTE_START: return PASTE_START;
		case TK_PASTE_END: return PASTE_END;
		case TK_SHIFT_TAB:
		case TK_ALT_D:
		case TK_ALT_BACKSPACE: return '\x1b'; // slim has nothing on these
	}
	return (char)k; // plain byte, slim wants it as a char just like its own reader gives it
}

static void slimRawOn(void) {
	if (tcgetattr(STDIN_FILENO, &E.og_raw) == -1) die("tcgetattr"); // saving it here too, so die() can still restore
	atexit(disableRaw);
	term_raw_on(0); // 0 = turn OPOST off like slim does
}

static int slimWindowSize(int *rows, int *cols) {
	term_size(rows, cols);
	return 0;
}

#define enableRawDawg() slimRawOn()
#define editorReadKey() slimReadKey()
#define getWindowSize(rows, cols) slimWindowSize(rows, cols)
