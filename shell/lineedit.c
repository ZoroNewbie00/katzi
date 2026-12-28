/*** includes ***/
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "katsh.h"
#include "libterm.h"

/*** defines ***/
#define BACKSPACE 127
#define LINE_MORE (-1) // still typing. anything else coming out of lineProcessKeypress() means the line is over

/*** data ***/
struct lineConfig { // global struct to contain the line editors' state, same idea as slims' E
	char *buf;          // the line being typed, always NUL terminated
	size_t len, cap;
	size_t cx;          // cursors' position, a byte index into buf
	const char *prompt;
	const char *head;   // lines of the prompt above the one ur typing on
	size_t headlen;
	int col0;           // column the prompt starts in (a cmd can leave the cursor mid line)
	int cy;             // which row the cursor got left on, counting from the prompts' row
	int endrow;         // ...& the row the input ends on
	size_t hidx;        // history entry on screen, hist_count() = the line ur typing rn
	char *draft;        // what u had typed before u started scrolling thru history
	int tabbed;         // last key was a Tab that had nothing to add, so the next one lists
	int pasting;        // inside a bracketed paste. stays on across lines, a paste can have many
	int pushback;       // key that Ctrl-r didnt want, it gets handled on the next round
} L;

static char *clip; // what Ctrl-k / Ctrl-u / Ctrl-w cut, Ctrl-y pastes it back

/*** append buffer ***/
typedef struct abuf { // dynamic string that only knows how to append. one write() per redraw = no flicker
	char *b;
	size_t len;
} abuf;

#define ABUF_INIT {NULL,0} // constructor for abuf type (empty buffer)

static void abAppend(abuf *ab, const char *s, size_t len) {
	ab->b = ksh_realloc(ab->b, ab->len + len + 1);
	memcpy(&ab->b[ab->len], s, len); // copying s to the end of whats already there
	ab->len += len;
}

static void abMove(abuf *ab, int n, char dir) { // <esc>[nA - up, B - down, C - right
	if (n <= 0) return; // the terminal reads 0 as 1, so not sending it at all
	char seq[32];
	int len = snprintf(seq, sizeof(seq), "\x1b[%d%c", n, dir);
	abAppend(ab, seq, (size_t)len);
}

static void lineWrite(const char *s, size_t len) {
	while (len > 0) {
		ssize_t n = write(STDOUT_FILENO, s, len);
		if (n <= 0) return; // terminals gone, nothing to do abt it
		s += n;
		len -= (size_t)n;
	}
}

static void abFlush(abuf *ab) { // everything out in one go, then the destructor bit
	lineWrite(ab->b, ab->len);
	ksh_free(ab->b);
}

/*** utf-8 ***/
// a char like é is more than one byte, the extra ones all look like 10xxxxxx. so the cursor has to hop over em together
static int isTail(char c) { return ((unsigned char)c & 0xC0) == 0x80; }

static size_t prevChar(const char *s, size_t i) {
	if (i == 0) return 0;
	do i--; while (i > 0 && isTail(s[i]));
	return i;
}

static size_t nextChar(const char *s, size_t len, size_t i) {
	if (i >= len) return len;
	do i++; while (i < len && isTail(s[i]));
	return i;
}

static size_t textWidth(const char *s, size_t n) { // screen columns taken by n bytes (wide chars like CJK arent special cased)
	size_t w = 0;
	for (size_t i = 0; i < n; i++) if (!isTail(s[i])) w++;
	return w;
}

static size_t promptWidth(const char *p) { // the color codes in the prompt take up no room on screen
	size_t w = 0;
	for (; *p; p++) {
		if (*p == '\x1b' && p[1] == '[') { // skipping <esc>[ ... till the letter
			p += 2;
			while (*p && !isalpha((unsigned char)*p)) p++;
			if (!*p) break;
			continue;
		}
		if (!isTail(*p)) w++;
	}
	return w;
}

/*** line operations ***/
static void lineReserve(size_t n) { // making room for n bytes + the '\0'
	if (n + 1 > L.cap) {
		L.cap = (n + 1) * 2;
		L.buf = ksh_realloc(L.buf, L.cap);
	}
}

static void lineInsert(const char *s, size_t n) { // inserting at the cursor
	lineReserve(L.len + n);
	memmove(L.buf + L.cx + n, L.buf + L.cx, L.len - L.cx); // memmove safer than memcpy when source & destination overlaps
	memcpy(L.buf + L.cx, s, n);
	L.len += n;
	L.cx += n;
	L.buf[L.len] = '\0';
}

static void lineDel(size_t from, size_t to, int cut) { // removes [from, to). cut = keep a copy for Ctrl-y
	if (to <= from) return;
	if (cut) {
		ksh_free(clip);
		clip = ksh_strndup(L.buf + from, to - from);
	}
	memmove(L.buf + from, L.buf + to, L.len - to);
	L.len -= to - from;
	L.buf[L.len] = '\0';
	if (L.cx > to) L.cx -= to - from;
	else if (L.cx > from) L.cx = from;
}

static void lineSet(const char *s) { // swaps out the whole line (history, search), cursor goes to the end
	size_t n = strlen(s);
	lineReserve(n);
	memcpy(L.buf, s, n + 1);
	L.len = L.cx = n;
}

// a "word" for Alt-b / Alt-f is letters & digits (utf-8 bytes count too), for Ctrl-w its anything between spaces
static int isWordByte(char c) { return isalnum((unsigned char)c) || (unsigned char)c >= 0x80; }
static int isNotSpace(char c) { return !isspace((unsigned char)c); }

static size_t wordLeft(int (*inword)(char)) {
	size_t i = L.cx;
	while (i > 0 && !inword(L.buf[i - 1])) i--; // skipping the gap first
	while (i > 0 && inword(L.buf[i - 1])) i--;  // then the word itself
	return i;
}

static size_t wordRight(void) {
	size_t i = L.cx;
	while (i < L.len && !isWordByte(L.buf[i])) i++;
	while (i < L.len && isWordByte(L.buf[i])) i++;
	return i;
}

/*** output ***/
// a long line wraps over several rows, so redrawing = climb back up to where the prompt started, wipe everything below,
// print prompt + text again, then walk the cursor to where it belongs. all counted in screen columns, not bytes
static void lineDraw(const char *prompt, const char *s, size_t len, size_t cx) {
	int rows, cols;
	term_size(&rows, &cols);
	if (cols < 2) cols = 2;

	size_t pw = (size_t)L.col0 + promptWidth(prompt);
	size_t total = pw + textWidth(s, len);
	size_t cur = pw + textWidth(s, cx);
	int endrow = (int)(total / (size_t)cols);
	int row = (int)(cur / (size_t)cols), col = (int)(cur % (size_t)cols);

	abuf ab = ABUF_INIT;
	abMove(&ab, L.cy, 'A');
	abAppend(&ab, "\r", 1);
	abMove(&ab, L.col0, 'C'); // staying clear of whatever the last cmd left on this row
	abAppend(&ab, "\x1b[J", 3); // J - erase from here to the bottom of the screen
	abAppend(&ab, prompt, strlen(prompt));
	abAppend(&ab, s, len);
	// text ending exactly at the edge: the terminal wont wrap till the next char shows up, so forcing it
	if (total > 0 && total % (size_t)cols == 0) abAppend(&ab, "\n\r", 2);
	abMove(&ab, endrow - row, 'A');
	abAppend(&ab, "\r", 1);
	abMove(&ab, col, 'C');
	abFlush(&ab);

	L.cy = row;
	L.endrow = endrow;
}

static void lineRefresh(void) {
	lineDraw(L.prompt, L.buf, L.len, L.cx);
}

static void lineMoveToEnd(void) { // cursor down to the last row of input, so whatever prints next starts under it
	abuf ab = ABUF_INIT;
	abMove(&ab, L.endrow - L.cy, 'B');
	abFlush(&ab);
	L.cy = L.endrow;
}

static void lineBeep(void) {
	lineWrite("\a", 1);
}

/*** tab completion ***/
static void lineListMatches(const Completion *c) { // 2nd Tab: show everything it could be
	int rows, cols;
	term_size(&rows, &cols);

	size_t n = c->show.n, shown = n > 300 ? 300 : n, maxw = 0; // capped, nobody reads 3000 names
	for (size_t i = 0; i < shown; i++) {
		size_t w = textWidth(c->show.v[i], strlen(c->show.v[i]));
		if (w > maxw) maxw = w;
	}
	size_t cw = maxw + 2; // column width, + 2 for the gap
	size_t per_row = cw < (size_t)cols ? (size_t)cols / cw : 1;
	size_t nrows = (shown + per_row - 1) / per_row;

	lineMoveToEnd();
	abuf ab = ABUF_INIT;
	abAppend(&ab, "\r\n", 2);
	for (size_t r = 0; r < nrows; r++) {
		for (size_t k = 0; k < per_row; k++) {
			size_t i = k * nrows + r; // filling column by column, like ls does
			if (i >= shown) break;
			const char *s = c->show.v[i];
			abAppend(&ab, s, strlen(s));
			if (k + 1 < per_row && i + nrows < shown)
				for (size_t pad = textWidth(s, strlen(s)); pad < cw; pad++) abAppend(&ab, " ", 1);
		}
		abAppend(&ab, "\r\n", 2);
	}
	if (n > shown) {
		char more[48];
		int len = snprintf(more, sizeof(more), "... and %zu more\r\n", n - shown);
		abAppend(&ab, more, (size_t)len);
	}
	abFlush(&ab);

	L.cy = L.endrow = 0; // fresh row, the prompt gets redrawn here
	L.col0 = 0;
}

// returns 1 if there were options but nothing more to add, thats when the next Tab should list em
static int lineComplete(int list) {
	Completion c;
	int n = complete_line(L.buf, L.cx, &c);
	int stuck = 0;

	if (n == 0) {
		lineBeep();
	} else {
		size_t typed = L.cx - c.start, common = completion_common(&c);
		if (n == 1 || common > typed) { // smth to add: the full word, or as far as all the matches agree
			size_t take = n == 1 ? strlen(c.repl.v[0]) : common;
			char *text = ksh_malloc(take + 4); // + quote, space, '\0'
			memcpy(text, c.repl.v[0], take);
			size_t tl = take;
			// only one match: close the quote & add a space, unless its a directory u might keep typing into
			if (n == 1 && !(tl > 0 && text[tl - 1] == '/')) {
				if (c.quote && c.kind != 2) text[tl++] = c.quote; // kind 2 = a $variable
				if (c.kind != 2 || (tl > 0 && text[tl - 1] == '}')) text[tl++] = ' ';
			}
			lineDel(c.start, L.cx, 0);
			L.cx = c.start;
			lineInsert(text, tl);
			ksh_free(text);
		} else if (list) {
			lineListMatches(&c);
		} else {
			lineBeep();
			stuck = 1;
		}
	}
	completion_free(&c);
	return stuck;
}

/*** find ***/
static long find_at = -1; // history entry we're sitting on, -1 = none
static int find_failed;

static void lineFindCallback(char *query, int key) { // runs after every keypress in the search prompt
	size_t idx, count = hist_count();

	if (key == CTRL_KEY('r') || key == CTRL_KEY('s')) { // next match, r - older, s - newer
		int dir = key == CTRL_KEY('r') ? -1 : 1;
		long from = find_at >= 0 ? find_at + dir : (dir < 0 ? (long)count - 1 : 0);
		find_failed = !(from >= 0 && from < (long)count && hist_find(query, (size_t)from, dir, &idx));
		if (!find_failed) find_at = (long)idx; // ran out? stay on the last hit
	} else if (key == BACKSPACE || key == CTRL_KEY('h')) { // shorter query, starting over from the newest
		find_failed = 0;
		find_at = -1;
		if (*query && count && hist_find(query, count - 1, -1, &idx)) find_at = (long)idx;
	} else { // a new letter narrows it down, from where we're at
		size_t from = find_at >= 0 ? (size_t)find_at : (count ? count - 1 : 0);
		find_failed = !(count && hist_find(query, from, -1, &idx));
		if (!find_failed) find_at = (long)idx;
	}
}

// like slims' editorPrompt(): keys build up the query & the callback hears abt each one
// returns the key that ended the search
static int linePrompt(char *query, size_t size, void (*callback)(char *, int)) {
	size_t qlen = 0;
	query[0] = '\0';

	while (1) {
		char prompt[320];
		snprintf(prompt, sizeof(prompt), "(%sreverse-i-search)`%s': ", find_failed ? "failed " : "", query);
		const char *hit = find_at >= 0 ? hist_get((size_t)find_at) : "";
		const char *m = *query ? strstr(hit, query) : NULL;
		lineDraw(prompt, hit, strlen(hit), m ? (size_t)(m - hit) : 0); // cursor sits on the match

		int c = term_read_key();
		if (c == BACKSPACE || c == CTRL_KEY('h')) {
			qlen = prevChar(query, qlen); // the whole utf-8 char
			query[qlen] = '\0';
		} else if ((c >= 32 && c < 127) || (c >= 0x80 && c < 0x100)) {
			if (qlen < size - 1) query[qlen++] = (char)c;
			query[qlen] = '\0';
		} else if (c != CTRL_KEY('r') && c != CTRL_KEY('s')) {
			return c; // anything else is the end of the search
		}
		callback(query, c);
	}
}

static void lineFind(void) { // Ctrl-r, searching backwards thru history
	char *saved_buf = ksh_strdup(L.buf);
	size_t saved_cx = L.cx;
	char query[256];
	find_at = -1;
	find_failed = 0;

	int c = linePrompt(query, sizeof(query), lineFindCallback);
	int enter = c == '\r' || c == '\n';

	if (c == TK_ESC || c == CTRL_KEY('g') || c == CTRL_KEY('c') || c == TK_EOF) { // nvm, put it all back
		lineSet(saved_buf);
		L.cx = saved_cx;
	} else if (find_at >= 0) {
		const char *hit = hist_get((size_t)find_at);
		const char *m = *query ? strstr(hit, query) : NULL;
		lineSet(hit);
		if (!enter && m) L.cx = (size_t)(m - hit);
		L.pushback = c; // Enter runs it, an arrow or Ctrl-a keeps the match & then does its own thing
	} else {
		lineSet(saved_buf);
		if (!enter) L.pushback = c; // Enter on no match shouldnt run whatever was there before
	}
	ksh_free(saved_buf);
}

/*** input ***/
static void lineMoveCursor(int key) {
	switch (key) {
		case TK_ARROW_LEFT:
		case CTRL_KEY('b'): // b - back
			L.cx = prevChar(L.buf, L.cx);
			break;
		case TK_ARROW_RIGHT:
		case CTRL_KEY('f'): // f - forward
			L.cx = nextChar(L.buf, L.len, L.cx);
			break;
		case TK_HOME:
		case CTRL_KEY('a'): // start of the line
			L.cx = 0;
			break;
		case TK_END:
		case CTRL_KEY('e'): // end of the line
			L.cx = L.len;
			break;
		case TK_CTRL_LEFT:
		case TK_ALT_B: // one word back
			L.cx = wordLeft(isWordByte);
			break;
		case TK_CTRL_RIGHT:
		case TK_ALT_F: // one word ahead
			L.cx = wordRight();
			break;
	}
}

static void lineHistory(int dir) { // -1 older, +1 newer
	size_t count = hist_count();
	if (dir < 0 && L.hidx == 0) return;
	if (dir > 0 && L.hidx >= count) return;

	if (L.hidx == count) { // leaving the line ur typing, holding on to it
		ksh_free(L.draft);
		L.draft = ksh_strdup(L.buf);
	}
	L.hidx = dir < 0 ? L.hidx - 1 : L.hidx + 1;
	if (L.hidx == count) lineSet(L.draft ? L.draft : ""); // back at the bottom
	else lineSet(hist_get(L.hidx));
}

static void lineTranspose(void) { // swaps the 2 chars around the cursor (the last 2 if ur at the end)
	size_t p = L.cx == L.len ? prevChar(L.buf, L.cx) : L.cx; // p = where the right one starts
	if (L.cx == 0 || p == 0) return; // nothing on the left to swap with

	size_t a = prevChar(L.buf, p), b = nextChar(L.buf, L.len, p);
	char *tmp = ksh_malloc(b - a);
	memcpy(tmp, L.buf + p, b - p);           // right one first
	memcpy(tmp + (b - p), L.buf + a, p - a); // then the left one
	memcpy(L.buf + a, tmp, b - a);
	ksh_free(tmp);
	L.cx = b;
}

static void lineWaitKey(void) { // set -b: a job finishing gets announced rn, not at the next prompt
	while (opt.b && !term_key_ready(100)) {
		if (!jobs_changed() || !jobs_have_news()) continue;
		lineMoveToEnd();
		lineWrite("\r\n", 2);
		jobs_notify();
		lineWrite(L.head, L.headlen);
		L.cy = L.endrow = L.col0 = 0;
		lineRefresh();
	}
}

static int lineProcessKeypress(void) { // mapping keypresses to line editor operations
	if (!L.pushback) lineWaitKey();
	int c = L.pushback ? L.pushback : term_read_key();
	L.pushback = 0;
	int tabbed = L.tabbed; // was the key before this one a stuck Tab?
	L.tabbed = 0;

	switch (c) {
		case TK_EOF: // terminals gone
			return LE_EOF;

		case '\r': // Enter key
		case '\n': // ...typed ahead while a cmd was running, it shows up as \n
			return LE_OK;

		case CTRL_KEY('c'): // forget this line
			L.cx = L.len;
			lineRefresh();
			lineWrite("^C\r\n", 4);
			return LE_INTR;

		case CTRL_KEY('d'): // on an empty line its "im done", else it deletes under the cursor
			if (L.len == 0 && !L.pasting) return LE_EOF;
			lineDel(L.cx, nextChar(L.buf, L.len, L.cx), 0);
			break;

		case BACKSPACE:
		case CTRL_KEY('h'):
			lineDel(prevChar(L.buf, L.cx), L.cx, 0);
			break;

		case TK_DELETE:
			lineDel(L.cx, nextChar(L.buf, L.len, L.cx), 0);
			break;

		case TK_ARROW_LEFT:
		case TK_ARROW_RIGHT:
		case CTRL_KEY('b'):
		case CTRL_KEY('f'):
		case TK_HOME:
		case TK_END:
		case CTRL_KEY('a'):
		case CTRL_KEY('e'):
		case TK_CTRL_LEFT:
		case TK_CTRL_RIGHT:
		case TK_ALT_B:
		case TK_ALT_F:
			lineMoveCursor(c);
			break;

		case TK_ARROW_UP:
		case CTRL_KEY('p'): // p - previous cmd
			lineHistory(-1);
			break;

		case TK_ARROW_DOWN:
		case CTRL_KEY('n'): // n - next cmd
			lineHistory(1);
			break;

		case CTRL_KEY('r'): // search history
			lineFind();
			break;

		// cutting. all of these land in clip, Ctrl-y brings it back
		case CTRL_KEY('k'): // cursor to the end
			lineDel(L.cx, L.len, 1);
			break;
		case CTRL_KEY('u'): // start to the cursor
			lineDel(0, L.cx, 1);
			break;
		case CTRL_KEY('w'): // the word behind, spaces are the only thing that splits it
			lineDel(wordLeft(isNotSpace), L.cx, 1);
			break;
		case TK_ALT_BACKSPACE: // also the word behind, but it stops at / . - and such
			lineDel(wordLeft(isWordByte), L.cx, 1);
			break;
		case TK_ALT_D: // the word ahead
			lineDel(L.cx, wordRight(), 1);
			break;
		case CTRL_KEY('y'): // y - yank, readlines' word for paste
			if (clip) lineInsert(clip, strlen(clip));
			break;

		case CTRL_KEY('t'): // fixes "sl" -> "ls" typos
			lineTranspose();
			break;

		case CTRL_KEY('l'): // clear the screen, the line stays
			lineWrite("\x1b[H\x1b[2J", 7);
			lineWrite(L.head, L.headlen);
			L.cy = L.endrow = L.col0 = 0;
			break;

		case '\t': // Tab key (same byte as Ctrl-i)
			if (L.pasting) lineInsert(" ", 1); // a pasted Tab is just whitespace, not "complete this"
			else L.tabbed = lineComplete(tabbed);
			break;

		// bracketed paste: the terminal wraps pasted text in these, so we know it aint u pressing keys
		case TK_PASTE_START:
			L.pasting = 1;
			break;
		case TK_PASTE_END:
			L.pasting = 0;
			break;

		default:
			if (c >= 32 && c < 127) { // a normal char, goes straight in
				char ch = (char)c;
				lineInsert(&ch, 1);
			} else if (c >= 0xC0 && c < 0x100) { // first byte of a utf-8 char, the rest are right behind it
				char seq[4] = { (char)c };
				int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1, got = 1; // the top bits of the 1st byte say how many
				while (more-- > 0) {
					int k = term_read_key();
					if (k < 0x80 || k >= 0xC0) { L.pushback = k; break; } // broken char, that key is its own thing
					seq[got++] = (char)k;
				}
				lineInsert(seq, (size_t)got);
			}
			// anything else (Ctrl-z, page up, lone Esc...) does nothing
			break;
	}
	return LINE_MORE;
}

/*** init ***/
int lineedit_enabled(void) { // only on a real terminal that understands escape sequences
	const char *term = getenv("TERM");
	return interactive && isatty(STDOUT_FILENO) && term && *term && strcmp(term, "dumb") != 0;
}

static void initLine(const char *prompt) { // fresh line. pasting & clip carry over on purpose
	L.cap = 128;
	L.buf = ksh_malloc(L.cap);
	L.buf[0] = '\0';
	L.len = L.cx = 0;
	const char *nl = strrchr(prompt, '\n'); // the redraw only handles the last line, the rest is printed once
	L.head = prompt;
	L.headlen = nl ? (size_t)(nl + 1 - prompt) : 0;
	L.prompt = prompt + L.headlen;
	L.col0 = L.cy = L.endrow = 0;
	L.hidx = hist_count();
	L.draft = NULL;
	L.tabbed = L.pushback = 0;
}

int lineedit_read(const char *prompt, char **out) {
	initLine(prompt);
	term_raw_on(1);
	lineWrite("\x1b[?2004h", 8); // bracketed paste on
	int col = term_cursor_col();
	L.col0 = col > 0 ? col : 0;
	if (L.headlen) {
		lineWrite(L.head, L.headlen);
		L.col0 = 0;
	}

	int result;
	do {
		lineRefresh();
		result = lineProcessKeypress();
	} while (result == LINE_MORE);

	if (result == LE_OK) { // Enter: cursor to the end of the input, output starts on the next line
		L.cx = L.len;
		lineRefresh();
		lineMoveToEnd();
		lineWrite("\r\n", 2);
	}
	lineWrite("\x1b[?2004l", 8); // bracketed paste off, the cmd we're abt to run didnt ask for it
	term_raw_off();

	ksh_free(L.draft);
	if (result == LE_OK) {
		hist_add(L.buf);
		*out = L.buf; // the caller owns it now
	} else {
		ksh_free(L.buf);
		*out = NULL;
	}
	return result;
}
