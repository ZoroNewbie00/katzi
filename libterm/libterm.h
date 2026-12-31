#ifndef LIBTERM_H
#define LIBTERM_H

// raw mode, reading keys & the window size. no dependencies, the shell's line editor sits on it & slim can too (slim_term.h)

/*** defines ***/
#define CTRL_KEY(k) ((k) & 0x1f) // strips upper 3 bits of char to 0 (emulating what Ctrl + wtv does)

// plain keys come back as their own byte (0-255), the special ones start at 1000 so they never collide with a real char
enum {
	TK_EOF = -2,       // the terminal went away
	TK_ESC = 27,       // a lone Escape key press
	TK_ARROW_UP = 1000,
	TK_ARROW_DOWN,
	TK_ARROW_LEFT,
	TK_ARROW_RIGHT,
	TK_HOME,
	TK_END,
	TK_DELETE,         // <esc>[3~
	TK_PAGE_UP,        // <esc>[5~
	TK_PAGE_DOWN,      // <esc>[6~
	TK_CTRL_LEFT,      // <esc>[1;5D
	TK_CTRL_RIGHT,     // <esc>[1;5C
	TK_SHIFT_UP,       // <esc>[1;2A & friends
	TK_SHIFT_DOWN,
	TK_SHIFT_LEFT,
	TK_SHIFT_RIGHT,
	TK_SHIFT_HOME,
	TK_SHIFT_END,
	TK_SHIFT_TAB,
	TK_ALT_B,          // also alt-left
	TK_ALT_F,          // also alt-right
	TK_ALT_D,
	TK_ALT_BACKSPACE,
	TK_PASTE_START,    // bracketed paste: <esc>[200~ ... <esc>[201~
	TK_PASTE_END
};

/*** prototypes ***/
void term_raw_on(int keep_opost); // keep_opost = leave \n -> \r\n alone, the line editor wants that, a full screen editor doesnt
void term_raw_off(void);          // puts back whatever the terminal looked like at term_raw_on
int term_read_key(void);          // waits for one key. utf-8 comes thru one byte at a time
int term_key_ready(int ms);       // is there a key to read? waits this long at most
void term_size(int *rows, int *cols);
int term_cursor_col(void);        // which column (0 based) the cursor is in, asks the terminal. -1 if it doesnt answer

#endif
