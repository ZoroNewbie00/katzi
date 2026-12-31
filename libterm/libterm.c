/*** includes ***/
#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h> // atoi
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "libterm.h"

/*** data ***/
static struct termios saved; // the og terminal settings
static int raw_active;
static char pending[4096];   // bytes we already read but havent used yet, these get handed out first
static int npending;

/*** raw mode ***/
void term_raw_on(int keep_opost) { // turning off canonical mode, so we get every key as its pressed
	if (raw_active) return;
	if (tcgetattr(STDIN_FILENO, &saved) == -1) return; // not a terminal, nothing to switch

	struct termios raw = saved;
	raw.c_iflag &= ~(IXON | ICRNL | BRKINT | INPCK | ISTRIP); // no Ctrl-S/Q freezing, Enter shows up as \r, no break signal
	if (!keep_opost) raw.c_oflag &= ~(OPOST); // OPOST - the "\n" -> "\r\n" translation on the way out
	raw.c_cflag |= (CS8); // 8 bits per byte
	raw.c_lflag &= ~(ECHO | ICANON | ISIG | IEXTEN); // we do the echoing, bytes not lines, Ctrl-C & Ctrl-Z arrive as plain bytes
	raw.c_cc[VMIN] = 0;  // read() can return with nothing...
	raw.c_cc[VTIME] = 1; // ...after 1/10th of a sec. thats how a lone Esc is told apart from an arrow key

	if (tcsetattr(STDIN_FILENO, TCSADRAIN, &raw) == -1) return; // TCSADRAIN not FLUSH: stuff typed while a cmd was running has to survive
	raw_active = 1;
}

void term_raw_off(void) {
	if (!raw_active) return;
	tcsetattr(STDIN_FILENO, TCSADRAIN, &saved);
	raw_active = 0;
}

/*** reading ***/
static int readByte(char *c) { // same as read() of 1 byte, but whatevers pending goes first
	if (npending) {
		*c = pending[0];
		memmove(pending, pending + 1, --npending);
		return 1;
	}
	return (int)read(STDIN_FILENO, c, 1);
}

static void unreadByte(char c) { // took one byte too many, putting it back at the front
	if (npending >= (int)sizeof(pending)) return;
	memmove(pending + 1, pending, npending++);
	pending[0] = c;
}

static int hungUp(void) { // read() gives 0 for "nothing yet" AND for "terminal got closed", poll() knows which one it is
	struct pollfd p = { STDIN_FILENO, POLLIN, 0 };
	return poll(&p, 1, 0) > 0 && (p.revents & POLLHUP);
}

int term_key_ready(int ms) {
	struct pollfd p = { STDIN_FILENO, POLLIN, 0 };
	return npending || poll(&p, 1, ms) > 0;
}

int term_read_key(void) { // low-level keypress read
	int nread;
	char c;
	while ((nread = readByte(&c)) != 1) {
		if (nread == -1 && errno != EAGAIN && errno != EINTR) return TK_EOF;
		if (nread == 0 && (!raw_active || hungUp())) return TK_EOF;
	}
	if (c != '\x1b') return (unsigned char)c;

	// arrows & friends show up as escape sequences: <esc>[A or <esc>OA or <esc>[1;5C (ctrl-right) ...
	// if nothing follows the <esc> in time, it was just the Esc key
	char seq;
	if (readByte(&seq) != 1) return TK_ESC;

	if (seq == '[') {
		char params[16]; // the "1;5" part
		int n = 0;
		char fin;        // the letter (or ~) that ends it
		while (1) {
			if (readByte(&fin) != 1) return TK_ESC;
			if (!isdigit((unsigned char)fin) && fin != ';') break;
			if (n < (int)sizeof(params) - 1) params[n++] = fin;
		}
		params[n] = '\0';

		char *semi = strchr(params, ';');
		int mod = semi ? atoi(semi + 1) : atoi(params); // 2 - shift, 3 - alt, 5 - ctrl

		switch (fin) {
			case 'A': return mod == 2 ? TK_SHIFT_UP : TK_ARROW_UP;
			case 'B': return mod == 2 ? TK_SHIFT_DOWN : TK_ARROW_DOWN;
			case 'C': return mod == 2 ? TK_SHIFT_RIGHT : mod == 5 ? TK_CTRL_RIGHT : mod == 3 ? TK_ALT_F : TK_ARROW_RIGHT;
			case 'D': return mod == 2 ? TK_SHIFT_LEFT : mod == 5 ? TK_CTRL_LEFT : mod == 3 ? TK_ALT_B : TK_ARROW_LEFT;
			case 'H': return mod == 2 ? TK_SHIFT_HOME : TK_HOME;
			case 'F': return mod == 2 ? TK_SHIFT_END : TK_END;
			case 'Z': return TK_SHIFT_TAB;
			case '~':
				switch (atoi(params)) {
					case 1: case 7: return TK_HOME;
					case 3: return TK_DELETE;
					case 4: case 8: return TK_END;
					case 5: return TK_PAGE_UP;
					case 6: return TK_PAGE_DOWN;
					case 200: return TK_PASTE_START;
					case 201: return TK_PASTE_END;
				}
		}
		return term_read_key(); // no clue what that was, its eaten whole so it doesnt turn into typed junk
	}

	if (seq == 'O') { // what some terminals send for the arrows & home/end
		if (readByte(&seq) != 1) return TK_ESC;
		switch (seq) {
			case 'A': return TK_ARROW_UP;
			case 'B': return TK_ARROW_DOWN;
			case 'C': return TK_ARROW_RIGHT;
			case 'D': return TK_ARROW_LEFT;
			case 'H': return TK_HOME;
			case 'F': return TK_END;
		}
		return term_read_key();
	}

	switch (seq) { // <esc> + a char = alt + that char
		case 'b': return TK_ALT_B;
		case 'f': return TK_ALT_F;
		case 'd': return TK_ALT_D;
		case 127: case 8: return TK_ALT_BACKSPACE;
	}
	unreadByte(seq); // not one we know, Esc stands alone & that byte is its own keypress
	return TK_ESC;
}

/*** window & cursor ***/
void term_size(int *rows, int *cols) {
	struct winsize ws; // on ioctl() success, we get the col width and row high val in this struct
	if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == -1 || ws.ws_col == 0) {
		*rows = 24; // the good ol default
		*cols = 80;
		return;
	}
	*rows = ws.ws_row;
	*cols = ws.ws_col;
}

// a cmd that printed "abc" with no newline leaves the cursor mid line, & the prompt has to know where its starting from
// n - device status report, arg 6 asks for the cursor position & the terminal types back <esc>[row;colR
// anything u typed ahead arrives before that reply, so it stays in pending & only the reply gets chopped off
int term_cursor_col(void) {
	if (write(STDOUT_FILENO, "\x1b[6n", 4) != 4) return -1;

	int start = npending;
	while (npending < (int)sizeof(pending) - 1) { // reading till we hit the R
		if (read(STDIN_FILENO, &pending[npending], 1) != 1) break; // went quiet, no reply coming
		if (pending[npending++] != 'R') continue;

		int s = npending - 1;
		while (s > start && pending[s] != '\x1b') s--; // walking back to where the reply began
		pending[npending] = '\0';

		int row, col;
		if (pending[s] == '\x1b' && pending[s + 1] == '[' && sscanf(&pending[s + 2], "%d;%d", &row, &col) == 2) {
			npending = s;
			return col > 0 ? col - 1 : 0;
		}
		// else that was just a capital R u typed, keep going
	}
	return -1;
}
