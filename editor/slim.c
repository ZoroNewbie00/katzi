/*** includes ***/
#define _DEFAULT_SOURCE // making the code more portable (feature test macro)
#define _BSD_SOURCE
#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <time.h>
#include <termios.h>
#include <errno.h>
#include <fcntl.h>

/*** defines ***/
#define CTRL_KEY(k) ((k) & 0x1f) // strips upper 3 bits of char to 0 (emulating what Ctrl + wtv does)
#define SLIM_VERSION "1.0.6"
#define SLIM_TAB_STOP 8
#define SLIM_QUIT_TIMES 3
#define HL_HIGHLIGHT_NUMBERS (1<<0)
#define HL_HIGHLIGHT_STRINGS (1<<1)
#define TILDE_COLOR "\x1b[38;2;99;102;241m" 
#define COLOR_RESET "\x1b[39m"
#define MD_MAX_COLS 16

enum editorKey {
	ARROW_LEFT = 1000,
	ARROW_RIGHT,
	ARROW_UP,
	ARROW_DOWN,
	PAGE_UP, // <esc>[5~
	PAGE_DOWN, // <esc>[6~
	HOME_KEY, // <esc>[1~, <esc>[7~, <esc>[H, or <esc>OH 
	END_KEY, // <esc>[4~, <esc>[8~, <esc>[F, or <esc>OF
	DEL_KEY, // <esc>[3~
	BACKSPACE = 127 
};

enum editorHighlight {
	HL_NORMAL = 0,
	HL_STRING,
	HL_COMMENT,
	HL_MLCOMMENT,
	HL_NUMBER,
	HL_KEYWORD1,
	HL_KEYWORD2,
	HL_MATCH
};

/*** data ***/
struct editorSyntax { // syntax highlighting info for particular filetypes
	char *filetype; // displayed to user in the status bar
	char **filematch; // pattern of strings to match a filename against
	char **keywords;
	char *singleline_comment_start; // several lang have their own single-line comment pattern
	char *multiline_comment_start;
	char *multiline_comment_end;
	int flags;
};

typedef struct erow { // editor row - data type to store row of text
	int idx;
	int size;
	int rsize; // size of the tab
	char *chars;
	char *render; // using it for tabs now
	unsigned char *hl;
	int hl_open_comment;
} erow;

struct editorConfig { // global struct to contain editors' state
	int cx, cy; // cursors' x & y pos (index into the char field)
	int rx; // index into the render field
	int rowoff, coloff; // row offet - vertical scrolling, coloff - horizontal scrolling
	int screenrows, screencols; 
	int numrows; 
	erow *row; // to store multiple lines
	char *filename; // to display the filename in the status bar
	int dirty; // if it has been modified since opening or saving the file
	char statusmsg[80]; // to display messages to the user (prompting for input during a search)
	time_t statusmsg_time; // to delete in a few seconds after displaying
	struct editorSyntax *syntax;
	struct termios og_raw;
} E;

/*** filetypes ***/
char *C_HL_extensions[] = { ".c", ".h", ".cpp", NULL };
char *C_HL_keywords[] = {
	"switch", "if", "while", "for", "break", "continue", "return", "else",  "case", "typedef", "class",
	"#include|", "#define|", "struct|", "union|", "static|", "enum|", "int|", "long|", "double|", "float|", "char|", "unsigned|", "signed|", "void|", NULL
};

struct editorSyntax HLDB [] = {
	{
		"c",
		C_HL_extensions,
		C_HL_keywords,
		"//", "/*", "*/",
		HL_HIGHLIGHT_NUMBERS | HL_HIGHLIGHT_STRINGS
	},
};

#define HLDB_ENTRIES (sizeof(HLDB) / sizeof(HLDB[0]))

/*** prototypes ***/
void die(const char *s); 
void editorSetStatusMessage(const char *fmt, ...);
void editorRefreshScreen();
char *editorPrompt(char *prompt, void (*callback)(char *, int));

/*** terminal ***/
void disableRaw() { // restoring terminals og attr when program exits
	if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &E.og_raw) == -1) die("tcsetattr"); // TCSAFLUSH flushes any unread inputs 
}

void die(const char *s){ // error handler
	write(STDOUT_FILENO, "\x1b[2J", 4); // for not letting the error to be printed wherever the cursor happens to be at that point & to prevent garbage left over on the screen
        write(STDOUT_FILENO, "\x1b[H", 3); // atexit() would cause the err msg by die() to be erased after printing it
	disableRaw(); // restore OPOST before perror() prints
	perror(s); // prints out the string + descriptive error caused by any function, from the global var errno
	exit(1); 
}

void enableRawDawg() {	// turning off the canonical mode to render to user interface (typing ps after sudo works the same way)
	if (tcgetattr(STDIN_FILENO, &E.og_raw) == -1) die("tcgetattr"); // reading attributes by terminal 
	atexit(disableRaw);

	struct termios raw = E.og_raw;
	raw.c_iflag &= ~(IXON | ICRNL | BRKINT | INPCK | ISTRIP); // IXON - input flag to turn off Ctrl-S (XOFF, transmission stop) and Ctrl-Q (XON, transmission resume). ICRNL - input carriage return new line. BRKINT - break condition (sends SIGINT signal). INPCK - parity check (doesnt apply to modern terminal emulators). ISTRIP - 8th bit of each input byte sets to 0.
	raw.c_oflag &= ~(OPOST); // OPOST - output post-processing of output, to disable the "\n" -> "\r\n" default (only) output processing feature
	raw.c_cflag |= (CS8); // CS8 - sets the char size to 8 bits per byte
	raw.c_lflag &= ~(ECHO | ICANON | ISIG | IEXTEN); // modifying the local flag as ECHO - bitflag (__01000) so 4th bit becomes 0. ICANON - canonical mode flag(to read input byte-by-byte instead of line-by-line). ISIG - signal flag which we disabling, Ctrl-C (SIGINT) and Ctrl-Z (SIGTSTP) and to read it as bytes. IEXTEN to disable Ctrl-V 
	raw.c_cc[VMIN] = 0; // indexes into the c_cc field (control chars, an array of bytes controlling various terminal settings). VMIN = min no of bytes of input needed before read() can return (set to 0 so read() returns asap)
	raw.c_cc[VTIME] = 1; // max amount of time to wait before read() returns, 1/10 th of a second (1 = 100 ms)

	if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == -1) die("tcsetattr"); // writing the new terminal attributes back out
}

int editorReadKey() { // low-level keypress read
	int nread;
	char c;
	while ((nread = read(STDIN_FILENO, &c, 1)) != 1) {
		if(nread == -1 && errno != EAGAIN) die("read");
	}

	if (c == '\x1b') { // mapping wasd with arrow keys
		char seq[3];
		
		if (read(STDIN_FILENO, &seq[0], 1) != 1) return '\x1b';
		if (read(STDIN_FILENO, &seq[1], 1) != 1) return '\x1b';
		
		if (seq[0] == '[') {
			if (seq[1] >= '0' && seq[1] <= '9') {
				if(read(STDIN_FILENO, &seq[2], 1) != 1) return '\x1b';
				if (seq[2] == '~') {
					switch (seq[1]){
						case '1': return HOME_KEY;
						case '3': return DEL_KEY;
						case '4': return END_KEY;
						case '5': return PAGE_UP;
						case '6': return PAGE_DOWN;
						case '7': return HOME_KEY;
						case '8': return END_KEY;
					}
				}
			} else {
				switch (seq[1]) {
					case 'A': return ARROW_UP;
					case 'B': return ARROW_DOWN;
					case 'C': return ARROW_RIGHT;
					case 'D': return ARROW_LEFT;
					case 'F': return END_KEY;
					case 'H': return HOME_KEY;	  
				}
			}
		} else if (seq[0] == 'O') {
			switch (seq[1]) {
				case 'F': return END_KEY;
				case 'H': return HOME_KEY;
			}
		}
		return '\x1b';
  	} else return c;
}

int getCursorPosition(int *rows, int *cols) { // n - device status report, can use to query terminal for status information, arg 6 to ask for the cursor position, then reading the reply from the standard input: 27[24:80R - esc seq Cursor Position Report
	char buf[32];
	unsigned int i = 0;

	if (write(STDOUT_FILENO, "\x1b[6n", 4) != 4) return -1;

	while (i < sizeof(buf) - 1) { // reading char until we hit the R
		if (read(STDIN_FILENO, &buf[i], 1) != 1) break;
		if (buf[i] == 'R') break;
		i++;
	}
	buf[i] = '\0'; // null terminating the string

	if (buf[0] != '\x1b' || buf[1] != '[') return -1; // making sure it responded with an esc seq
	if (sscanf(&buf[2], "%d;%d", rows, cols) != 2) return -1; // parsing 2 no using sscanf

	return 0;
}

int getWindowSize(int *rows, int *cols) {
	struct winsize ws; // on ioctl() success, we get the col width and row high val in this struct

	if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == -1 || ws.ws_col == 0) { // TIOCGWINSZ = Terminal IOCtl(Input/Output trol) Get WINdow SiZe).
		if (write(STDOUT_FILENO, "\x1b[999C\x1b[999B", 12) != 12) return -1; // fallback strategy as ioctl() cant req win size on all systems. C - cursor forward, B - cursor down, 2 esc sequences are sent one after the other, they cant go past the edge of the screen hence a big no (999)
		return getCursorPosition(rows, cols);
	}
		else {
		*cols = ws.ws_col; // passing/returning multiple val back by int references from a function
		*rows = ws.ws_row;
		return 0;
	}
}

/*** syntax highlighting ***/
int is_separator(int c) {
	return isspace(c) || c == '\0' || strchr(",.()+-/*=~%<>[];", c) != NULL;
}	

void editorUpdateSyntax(erow *row) {
	row->hl = realloc(row->hl, row->rsize);
	memset(row->hl, HL_NORMAL, row->rsize);

	if (E.syntax == NULL) return;

	char **keywords = E.syntax->keywords;
        char *scs = E.syntax->singleline_comment_start;
	char *mcs = E.syntax->multiline_comment_start;
  	char *mce = E.syntax->multiline_comment_end;
	
	int scs_len = scs ? strlen(scs) : 0;
	int mcs_len = mcs ? strlen(mcs) : 0;
  	int mce_len = mce ? strlen(mce) : 0;

	int prev_sep = 1;
	int in_string = 0;
	int in_comment = (row->idx > 0 && E.row[row->idx - 1].hl_open_comment);

	int i = 0;
	while (i < row->rsize) {
		char c = row->render[i];
		unsigned char prev_hl = (i > 0) ? row->hl[i - 1] : HL_NORMAL;
		
	if (scs_len && !in_string && !in_comment) {
		if (!strncmp(&row->render[i], scs, scs_len)) {
			memset(&row->hl[i], HL_COMMENT, row->rsize - i);
			break;
		}
	}

	if (mcs_len && mce_len && !in_string) {
      		if (in_comment) {
        		row->hl[i] = HL_MLCOMMENT;
       			if (!strncmp(&row->render[i], mce, mce_len)) {
          			memset(&row->hl[i], HL_MLCOMMENT, mce_len);
        			i += mce_len;
          			in_comment = 0;
          			prev_sep = 1;
          			continue;
        		} else {
          			i++;
          			continue;
        		}
      		} else if (!strncmp(&row->render[i], mcs, mcs_len)) {
        		memset(&row->hl[i], HL_MLCOMMENT, mcs_len);
       			i += mcs_len;
        		in_comment = 1;
        		continue;
    		  }
    }

	if (E.syntax->flags & HL_HIGHLIGHT_STRINGS) {
		if (in_string) {
			row->hl[i] = HL_STRING;
			if (c == '\\' && i + 1 < row->rsize) {
				row->hl[i + 1] = HL_STRING;
				i += 2;
				continue;
			}
			if (c == in_string) in_string = 0;
			i++;
			prev_sep = 1;
			continue;
		} else {
			if (c == '"' || c == '\'') {
			  	in_string = c;
		  		row->hl[i] = HL_STRING;
		 		i++;
 				continue;
			}
		}
	}

		
		if (E.syntax->flags & HL_HIGHLIGHT_NUMBERS) {
			if ((isdigit(c) && (prev_sep || prev_hl == HL_NUMBER)) || (c == '.' && prev_hl == HL_NUMBER)) { 
				row->hl[i] = HL_NUMBER;
				i++;
				prev_sep = 0;
				continue;
			}
		}

	if (prev_sep) {
		int j;
		for (j = 0; keywords[j]; j++) {
			int klen = strlen(keywords[j]);
			int kw2 = keywords[j][klen - 1] == '|';
			if (kw2) klen--;
			if (!strncmp(&row->render[i], keywords[j], klen) && is_separator(row->render[i + klen])) {
	  			memset(&row->hl[i], kw2 ? HL_KEYWORD2 : HL_KEYWORD1, klen);
	  			i += klen;
	  			break;
			}
		}
		if (keywords[j] != NULL) {
			prev_sep = 0;
			continue;
		}
	}

		prev_sep = is_separator(c);
		i++;	
	}

	int changed = (row->hl_open_comment != in_comment);
 	row->hl_open_comment = in_comment;
  	if (changed && row->idx + 1 < E.numrows)
    		editorUpdateSyntax(&E.row[row->idx + 1]);
}

int editorSyntaxToColor(int hl) {
	switch (hl) {
		case HL_STRING: return 35; // magenta - string
		case HL_COMMENT: 
		case HL_MLCOMMENT: return 36; //cyan - comments
		case HL_NUMBER: return 31; // red - number
		case HL_MATCH: return 34; // blue - find
		case HL_KEYWORD1: return 33; // yellow
		case HL_KEYWORD2: return 32; // green
		default: return 37; // white - rest
	}
}

void editorSelectSyntaxHighlight() {
	E.syntax = NULL;
	if (E.filename == NULL) return;

	char *ext = strrchr(E.filename, '.');

	for (unsigned int j = 0; j < HLDB_ENTRIES; j++) {
		struct editorSyntax *s = &HLDB[j];
		unsigned int i = 0;
		while (s->filematch[i]) {
			int is_ext = (s->filematch[i][0] == '.');
			if ((is_ext && ext && !strcmp(ext, s->filematch[i])) || (!is_ext && strstr(E.filename, s->filematch[i]))) {
				E.syntax = s;

				int filerow;
				for (filerow = 0; filerow < E.numrows; filerow++) editorUpdateSyntax(&E.row[filerow]); // to rehighlight the entire file after setting E.syntax

				return;
			}
			i++;
		}
	}
}

/*** row operations ***/
int editorRowCxToRx(erow *row, int cx) {
	int rx = 0; // just to the left of the next tab stop
	for (int j = 0; j < cx; j++) {
		if (row->chars[j] == '\t')
			rx += (SLIM_TAB_STOP - 1) - (rx % SLIM_TAB_STOP); // rx % SLIM_TAB_STOP - to find out how many cols we are to the right of the last tab stop, SLIM_TAB_STOP - 1 - to find out how many cols we are to the left of the next tab stop 
		rx++;
	}
	return rx;
}

int editorRowRxToCx(erow *row, int rx) {
	int cur_rx = 0;
	int cx;
	for (cx = 0; cx < row->size; cx++) {
		if (row->chars[cx] == '\t')
			cur_rx += (SLIM_TAB_STOP - 1) - (cur_rx % SLIM_TAB_STOP);
		cur_rx++;

		if (cur_rx > rx) return cx;
	}
	return cx;
}

void editorUpdateRow(erow *row) {
	int j,tabs = 0;
	for (j = 0; j < row->size; j++) 
		if (row->chars[j] == '\t') tabs++;

	free(row->render);
	row->render = malloc(row->size + tabs*(SLIM_TAB_STOP - 1) + 1); //row->size counts 1 hence *7 (max char to denote a tab is 8)

	int idx = 0; // no of chars we will copy
	for (j = 0; j < row->size; j++) {
		if (row->chars[j] == '\t') {
			row->render[idx++] = ' ';
			while (idx % SLIM_TAB_STOP != 0) row->render[idx++] = ' '; // appending until getting a tab stop
		} else row->render[idx++] = row->chars[j];		
	}
	row->render[idx] = '\0';
	row->rsize = idx;

	editorUpdateSyntax(row);
}
void editorInsertRow(int at, char *s, size_t len){
	if (at < 0 || at > E.numrows) return;

	E.row = realloc(E.row, sizeof(erow) * (E.numrows + 1));
	memmove(&E.row[at + 1], &E.row[at], sizeof(erow) * (E.numrows - at));
	for (int j = at + 1; j <= E.numrows; j++) E.row[j].idx++;

	E.row[at].idx = at;

	E.row[at].size = len;
	E.row[at].chars = malloc(len + 1);
	memcpy(E.row[at].chars, s, len);
	E.row[at].chars[len] = '\0';

	E.row[at].rsize = 0;
	E.row[at].render = NULL;
	E.row[at].hl = NULL;
	E.row[at].hl_open_comment = 0;
	editorUpdateRow(&E.row[at]);

	E.numrows++;
	E.dirty++;
}

void editorFreeRow(erow *row) {
	free(row->render);
	free(row->chars);
	free(row->hl);
}

void editorDelRow(int at) {
	if (at < 0 || at >= E.numrows) return;
	editorFreeRow(&E.row[at]);
	memmove(&E.row[at], &E.row[at + 1], sizeof(erow) * (E.numrows - at - 1));
	for (int j = at; j < E.numrows - 1; j++) E.row[j].idx--;
	E.numrows--;
	E.dirty++;
}

void editorRowInsertChar(erow *row, int at, int c) { // inserting a single char into an erow
	if (at < 0 || at > row->size) at = row->size; 
	row->chars = realloc(row->chars, row->size + 2);
	memmove(&row->chars[at + 1], &row->chars[at], row->size - at + 1); // memmove safer to use than memcopy when source & destination overlaps
	row->size++;
	row->chars[at] = c;
	editorUpdateRow(row);
	E.dirty++;
}

void editorRowAppendString(erow *row, char *s, size_t len) { // backspacing at the start of a line
	row->chars = realloc(row->chars, row->size + len + 1);
	memcpy(&row->chars[row->size], s, len);
	row->size += len;
	row->chars[row->size] = '\0';
	editorUpdateRow(row);
	E.dirty++;
}

void editorRowDelChar(erow *row, int at) {
	if (at < 0 || at >= row->size) return;
	memmove(&row->chars[at], &row->chars[at + 1], row->size - at);
	row->size--;
	editorUpdateRow(row);
	E.dirty++;
}

/*** editor operations ***/
void editorInsertChar(int c) {
	if (E.cy == E.numrows) editorInsertRow(E.numrows, "", 0);
	editorRowInsertChar(&E.row[E.cy], E.cx, c);
	E.cx++;
}

void editorInsertNewline() {
	if (E.cx == 0) editorInsertRow(E.cy, "", 0);
	else {
		erow *row = &E.row[E.cy];
	        editorInsertRow(E.cy + 1, &row->chars[E.cx], row->size - E.cx);
		row = &E.row[E.cy];
		row->size = E.cx;
		row->chars[row->size] = '\0';
		editorUpdateRow(row);
  	}
	E.cy++;
	E.cx = 0;
}

void editorDelChar() {
	if (E.cy == E.numrows) return;
	if (E.cx == 0 && E.cy == 0) return;

	erow *row = &E.row[E.cy];
	if (E.cx > 0) {
		editorRowDelChar(row, E.cx - 1);
		E.cx--;
	} else {
		E.cx = E.row[E.cy - 1].size;
		editorRowAppendString(&E.row[E.cy - 1], row->chars, row->size);
		editorDelRow(E.cy);
		E.cy--;
	}
}

/*** file i/o ***/
char *editorRowsToString(int *buflen) {
	int j, totlen = 0;
	for (j = 0; j < E.numrows; j++) totlen += E.row[j].size + 1; // + 1 for newline char to each line
	*buflen = totlen;

	char *buf = malloc(totlen), *p = buf;
	for (j = 0; j < E.numrows; j++) {
		memcpy(p, E.row[j].chars, E.row[j].size);
		p += E.row[j].size;
		*p = '\n';
		p++;
	}

	return buf;
}

void editorOpen(char *filename) { // reading the whole file in as input
	free(E.filename);
	E.filename = strdup(filename); 

	editorSelectSyntaxHighlight();

	FILE *fp = fopen(filename, "r");
	if (!fp) die("fopen");

	char *line = NULL; // points to the texts' memory
	size_t linecap = 0; // know how much memory is allocated. -1 - eof
	ssize_t linelen;
	while((linelen = getline(&line, &linecap, fp)) != -1) { // getline cuz we dk how much memory to allocate for each line
		while (linelen > 0 && (line[linelen - 1] == '\n' || line[linelen - 1] == '\r')) linelen--; // stripping off cr & nl
		editorInsertRow(E.numrows, line, linelen);	
	}
	free(line);
	fclose(fp);
	E.dirty = 0;
}

void editorSave() { // adv fn for later on, writing to a new temp file then renaming it to the actual file (overwrite) then carefully check for errors throughout
	if (E.filename == NULL) {
		E.filename = editorPrompt("Save as: %s (ESC to cancel)", NULL);
		if (E.filename == NULL) {
			editorSetStatusMessage("Save aborted");
			return;
		}
		editorSelectSyntaxHighlight();
	}

	int len;
	char *buf = editorRowsToString(&len);
	
	int fd = open(E.filename, O_RDWR | O_CREAT, 0644); // O_CREAT - create a new file if doesnt exist already, O_RDWR - opening it for reading & writing, 0644 - std perms usual for text files (chmod)
	if (fd != -1) {
		if (ftruncate(fd, len) != -1) { // instead of O_TRUNC as its safer, incase we put this in open() and then write() failed then all the data would be lost
			if (write(fd, buf, len) == len) {
				close(fd);
				free(buf);
				E.dirty = 0;
				editorSetStatusMessage("%d bytes written to disk", len);
				return;
			}
		}
		close(fd);
	}
	free(buf);	
	editorSetStatusMessage("Can't Save! I/O Error: %s", strerror(errno));
}

/*** find ***/ 
void editorFindCallback(char *query, int key) {
	static int last_match = -1, direction = 1, saved_hl_line;
	static char *saved_hl = NULL;

	if (saved_hl) {
		memcpy(E.row[saved_hl_line].hl, saved_hl, E.row[saved_hl_line].rsize);
		free(saved_hl);
		saved_hl = NULL;
}

	if (key == '\r' || key == '\x1b') {
		last_match = -1;
		direction = 1;
		return;
	} else if (key == ARROW_RIGHT || key == ARROW_DOWN) direction = 1;
	else if (key == ARROW_LEFT || key == ARROW_UP) direction = -1;
	else {
		last_match = -1;
		direction = 1;
	}

	if (last_match == -1) direction = 1;
	int curr = last_match;
	for (int i = 0; i < E.numrows; i++) {
		curr += direction;
		if (curr == -1) curr = E.numrows - 1;
		else if (curr == E.numrows) curr = 0;

		erow *row = &E.row[curr];
		char *match = strstr(row->render, query);
		if (match) {
			last_match = curr;
			E.cy = curr;
			E.cx = editorRowRxToCx(row, match - row->render);
			E.rowoff = E.numrows;

			saved_hl_line = curr;
			saved_hl = malloc(row->rsize);
			memcpy(saved_hl, row->hl, row->rsize);	
			memset(&row->hl[match - row->render], HL_MATCH, strlen(query));		
			break;
		}
	}

}

void editorFind() {
	int saved_cx = E.cx, saved_cy = E.cy;
	int saved_rowoff = E.rowoff, saved_coloff = E.coloff;

	char *query = editorPrompt("Search: %s (Use ESC/Arrows/Enter)", editorFindCallback);

	if (query) free(query);
	else {
		E.cx = saved_cx;
		E.cy = saved_cy;
		E.rowoff = saved_rowoff;
		E.coloff = saved_coloff;
	}
}

/*** append buffer ***/
typedef struct abuf { // creating a dynamic string type that supports one operation: appending
	char *b;
	int len;
} abuf;

#define ABUF_INIT {NULL,0} // constructor for abuf type (empty buffer) 

void abAppend(abuf *ab, const char *s, int len) {
	char *new = realloc(ab->b, ab->len + len); // allocating enough memory to hold the new string

	if (new == NULL) return;
	memcpy(&new[ab->len], s, len); // copying string s to the end of curr data in the buffer
	ab->b = new; 
	ab->len += len;
}

void abFree(abuf *ab) {
	free(ab->b); // destructor 
}

/*** markdown preview ***/
static int md_on = 0;   // preview mode active?
static int md_off = 0;  // first visible preview line
static int md_total = 0; // no of lines the preview takes up, so we know where to stop scrolling

typedef struct { // everything the renderer has to remember while drawing
	abuf *out;          // screen buffer
	int line, col;      // current preview line / visible column
	int width, indent;  // wrap width, hanging indent for wrapped lines
	const char *base;   // style of the whole block (heading, quote...)
	int quote;          // draw a quote bar on wrapped lines
} mdctx;

int mdIsMarkdown() { // preview only makes sense for readme type files
	if (!E.filename) return 0;
	char *ext = strrchr(E.filename, '.'); // strrchr finds the LAST dot, so notes.v2.md works too
	return ext && (!strcmp(ext, ".md") || !strcmp(ext, ".markdown"));
}

static int mdVisible(mdctx *m) { // is the line we're on inside the screen window?
	return m->line >= md_off && m->line < md_off + E.screenrows;
}

static void mdPut(mdctx *m, const char *s, int len) { // only keep on-screen lines
	if (mdVisible(m)) abAppend(m->out, s, len);
}

static void mdStr(mdctx *m, const char *s) { mdPut(m, s, strlen(s)); } // shortcut so we dont count the length by hand

static void mdEndLine(mdctx *m) { // reset colors (0m), clear the rest of the line (K), go to the next one
	mdStr(m, "\x1b[0m\x1b[K\r\n");
	m->line++;
	m->col = 0;
}

static void mdWrap(mdctx *m) { // line too long, continue on the next one with the same indent
	mdEndLine(m);
	int i = 0;
	if (m->quote) { mdStr(m, "\x1b[90m│ \x1b[0m"); i = 2; }
	for (; i < m->indent && i < m->width - 1; i++) { mdStr(m, " "); m->col++; }
	if (m->quote) m->col += 2;
}

// print one character (may be multi-byte UTF-8, counted as one column)
static void mdChar(mdctx *m, const char *s, int len) {
	if (m->col >= m->width) mdWrap(m);
	if ((unsigned char)*s < 32 || *s == 127) s = " ", len = 1; // never leak control bytes
	mdPut(m, s, len);
	m->col++;
}

static int mdCharLen(const char *s) { // UTF-8 extra bytes look like 10xxxxxx, so count them as part of this char
	int n = 1;
	while (((unsigned char)s[n] & 0xC0) == 0x80) n++;
	return n;
}

static void mdText(mdctx *m, const char *s) { // plain text, no inline parsing
	for (int n; *s; s += n) {
		n = mdCharLen(s);
		mdChar(m, s, n);
	}
}

static void mdStyle(mdctx *m, int bold, int ital, int strike) { // wipe all styles then turn on only the active ones (1 bold, 3 italic, 9 strikethrough)
	mdStr(m, "\x1b[0m");
	mdStr(m, m->base);
	if (bold) mdStr(m, "\x1b[1m");
	if (ital) mdStr(m, "\x1b[3m");
	if (strike) mdStr(m, "\x1b[9m");
}

// bold, italic, strikethrough, `code`, [links](url), ![images](url)
static void mdInline(mdctx *m, const char *s) {
	int bold = 0, ital = 0, strike = 0; // each marker we meet flips one of these on/off
	const char *start = s;
	mdStyle(m, 0, 0, 0);

	while (*s) { // walking the line, markers get eaten and everything else gets printed
		if (*s == '\\' && s[1] && ispunct((unsigned char)s[1])) { // escapes
			mdChar(m, s + 1, 1);
			s += 2;
			continue;
		}
		if (*s == '`') { // inline code: nothing inside it is treated as markdown
			const char *end = strchr(s + 1, '`');
			if (end) {
				mdStr(m, "\x1b[38;5;215m\x1b[48;5;236m");
				for (s++; s < end; s += mdCharLen(s)) mdChar(m, s, mdCharLen(s));
				s++;
				mdStyle(m, bold, ital, strike);
				continue;
			}
		}
		if (!strncmp(s, "**", 2) || !strncmp(s, "__", 2) || !strncmp(s, "~~", 2)) { // two char markers have to be checked before the single * and _
			char mark[3] = { s[0], s[1], '\0' };
			int *flag = (*s == '~') ? &strike : &bold;
			if (*flag || strstr(s + 2, mark)) { // only if it has a partner
				*flag = !*flag;
				mdStyle(m, bold, ital, strike);
				s += 2;
				continue;
			}
		}
		if (*s == '*' || *s == '_') {
			// leave snake_case and "a * b" alone
			int inword = *s == '_' && s > start && isalnum((unsigned char)s[-1]) && isalnum((unsigned char)s[1]);
			int opens = !ital && s[1] && s[1] != *s && !isspace((unsigned char)s[1]) && strchr(s + 1, *s);
			int closes = ital && s > start && !isspace((unsigned char)s[-1]);
			if (!inword && (opens || closes)) {
				ital = !ital;
				mdStyle(m, bold, ital, strike);
				s++;
				continue;
			}
		}
		if (*s == '[' || (*s == '!' && s[1] == '[')) { // [text](url), a ! in front means its an image
			int img = *s == '!';
			const char *text = s + img + 1;
			const char *mid = strstr(text, "](");
			const char *end = mid ? strchr(mid + 2, ')') : NULL;
			if (end) {
				mdStr(m, "\x1b[4m\x1b[38;5;75m");
				if (img) mdText(m, "image: ");
				for (const char *p = text; p < mid; p += mdCharLen(p))
					if (!strchr("[]!", *p)) mdChar(m, p, mdCharLen(p));
				mdStyle(m, bold, ital, strike);
				if (!img && mid[2] != '(') { // show where the link goes
					mdStr(m, "\x1b[90m");
					mdText(m, " (");
					for (const char *p = mid + 2; p < end; p += mdCharLen(p)) mdChar(m, p, mdCharLen(p));
					mdText(m, ")");
					mdStyle(m, bold, ital, strike);
				}
				s = end + 1;
				continue;
			}
		}
		int n = mdCharLen(s);
		mdChar(m, s, n);
		s += n;
	}
}

static int mdIsRule(const char *s) { // --- *** ___
	char c = *s;
	int n = 0;
	if (c != '-' && c != '*' && c != '_') return 0;
	for (; *s; s++) {
		if (*s == c) n++;
		else if (*s != ' ') return 0;
	}
	return n >= 3;
}

static void mdFill(mdctx *m, const char *ch, int n) { // repeat a char across the line (for underlines and rules)
	while (n-- > 0 && m->col < m->width) mdChar(m, ch, strlen(ch));
}

static int mdIsTableRow(const char *s) {
	return *s == '|' && strchr(s + 1, '|') != NULL;
}

static int mdIsTableSep(const char *s) {
	if (!mdIsTableRow(s)) return 0;
	int dashes = 0;
	for (; *s; s++) {
		if (*s == '-') dashes++;
		else if (*s != '|' && *s != ':' && *s != ' ') return 0;
	}
	return dashes >= 3;
}

static int mdSplitCells(const char *s, char cells[MD_MAX_COLS][256]) {
	int n = 0;
	if (*s == '|') s++;
	while (*s && n < MD_MAX_COLS) {
		const char *bar = strchr(s, '|');
		if (!bar) break;
		const char *a = s, *b = bar;
		while (a < b && *a == ' ') a++;
		while (b > a && b[-1] == ' ') b--;
		int len = (int)(b - a);
		if (len > 255) len = 255;
		memcpy(cells[n], a, len);
		cells[n][len] = '\0';
		n++;
		s = bar + 1;
	}
	return n;
}

static int mdPlainLen(const char *s) { // visible width after stripping inline markers
	int len = 0;
	while (*s) {
		if (*s == '\\' && s[1] && ispunct((unsigned char)s[1])) { len++; s += 2; continue; }
		if (*s == '`' && strchr(s + 1, '`')) { s++; continue; }
		if (!strncmp(s, "**", 2) || !strncmp(s, "__", 2) || !strncmp(s, "~~", 2)) { s += 2; continue; }
		len++;
		s += mdCharLen(s);
	}
	return len;
}

static void mdTableBorder(mdctx *m, int ncols, int *colw, const char *l, const char *mid, const char *r) {
	mdStr(m, "\x1b[90m");
	mdText(m, l);
	for (int c = 0; c < ncols; c++) {
		mdFill(m, "─", colw[c] + 2);
		mdText(m, c + 1 < ncols ? mid : r);
	}
	mdEndLine(m);
}

static int mdRenderTable(mdctx *m, int start) {
	int end = start + 2;
	while (end < E.numrows) {
		char *p = E.row[end].render;
		while (*p == ' ') p++;
		if (!mdIsTableRow(p)) break;
		end++;
	}

	int colw[MD_MAX_COLS] = {0};
	int ncols = 0;
	char cells[MD_MAX_COLS][256];

	for (int r = start; r < end; r++) {
		if (r == start + 1) continue; // skip separator row
		char *p = E.row[r].render;
		while (*p == ' ') p++;
		int n = mdSplitCells(p, cells);
		if (n > ncols) ncols = n;
		for (int c = 0; c < n; c++) {
			int w = mdPlainLen(cells[c]);
			if (w > colw[c]) colw[c] = w;
		}
	}

	mdTableBorder(m, ncols, colw, "┌", "┬", "┐");
	for (int r = start; r < end; r++) {
		if (r == start + 1) {
			mdTableBorder(m, ncols, colw, "├", "┼", "┤");
			continue;
		}
		char *p = E.row[r].render;
		while (*p == ' ') p++;
		int n = mdSplitCells(p, cells);
		for (int c = 0; c < ncols; c++) {
			mdStr(m, "\x1b[0m\x1b[90m");
			mdText(m, "│ ");
			m->base = (r == start) ? "\x1b[1;38;5;75m" : "";
			int before = m->col;
			if (c < n) mdInline(m, cells[c]);
			mdStr(m, "\x1b[0m");
			while (m->col - before < colw[c]) mdChar(m, " ", 1);
			mdChar(m, " ", 1);
		}
		mdStr(m, "\x1b[90m");
		mdText(m, "│");
		mdEndLine(m);
	}
	mdTableBorder(m, ncols, colw, "└", "┴", "┘");
	return end - 1; // last row consumed
}

static void mdRender(mdctx *m) { // goes through the file line by line and picks the style from how it starts
	int code = 0; // inside a ``` block?
	for (int i = 0; i < E.numrows; i++) {
		char *s = E.row[i].render;
		int sp = 0;
		while (s[sp] == ' ') sp++; // counting leading spaces, needed for nested lists
		char *t = s + sp; // line without indentation

		m->base = ""; m->indent = 0; m->quote = 0;

		if (!strncmp(t, "```", 3) || !strncmp(t, "~~~", 3)) { // ``` opens or closes a code block
			code = !code;
			mdStr(m, "\x1b[90m");
			mdText(m, code ? "┌─ " : "└─");
			if (code) mdText(m, t + 3);
		} else if (code) { // inside a code block print it exactly as typed
			mdStr(m, "\x1b[90m");
			mdText(m, "│ ");
			m->indent = 2;
			mdStr(m, "\x1b[0m\x1b[38;5;150m");
			mdText(m, s);
		} else if (mdIsTableRow(t) && i + 1 < E.numrows &&
		           mdIsTableSep(E.row[i + 1].render + strspn(E.row[i + 1].render, " "))) {
			i = mdRenderTable(m, i);
			continue;
		
 		} else if (*t == '#') { // headings, more # = smaller heading
			int lvl = 0;
			while (t[lvl] == '#') lvl++;
			if (lvl <= 6 && (t[lvl] == ' ' || !t[lvl])) {
				const char *colors[] = { "\x1b[1;38;5;141m", "\x1b[1;38;5;75m", "\x1b[1;38;5;80m" };
				m->base = colors[lvl > 3 ? 2 : lvl - 1];
				mdInline(m, t + lvl + (t[lvl] == ' '));
				if (lvl <= 2) { // underline H1 and H2
					mdEndLine(m);
					mdStr(m, "\x1b[90m");
					mdFill(m, lvl == 1 ? "═" : "─", m->width);
				}
			} else mdInline(m, s);
		} else if (mdIsRule(t)) { // has to come before lists, or * * * looks like a bullet
			mdStr(m, "\x1b[90m");
			mdFill(m, "─", m->width);
		} else if (*t == '>') { // block quote
			t++;
			if (*t == ' ') t++;
			mdStr(m, "\x1b[90m");
			mdText(m, "│ ");
			m->quote = 1;
			m->base = "\x1b[3;38;5;250m";
			mdInline(m, t);
		} else if (strchr("-*+", *t) && *t && t[1] == ' ') { // bullet and task lists
			for (int k = 0; k < sp; k++) mdChar(m, " ", 1);
			t += 2;
			const char *bullet = "• ";
			if (!strncmp(t, "[ ] ", 4)) bullet = "☐ ", t += 4;
			else if (!strncmp(t, "[x] ", 4) || !strncmp(t, "[X] ", 4)) bullet = "☑ ", t += 4;
			mdStr(m, "\x1b[33m");
			mdText(m, bullet);
			m->indent = sp + 2;
			mdInline(m, t);
		} else { // normal text or a numbered list
			int d = 0;
			while (isdigit((unsigned char)t[d])) d++;
			if (d && t[d] == '.' && t[d + 1] == ' ') m->indent = sp + d + 2; // numbered list
			mdInline(m, s);
		}
		mdEndLine(m);
	}
}

void mdDrawRows(abuf *ab) { // the preview version of editorDrawRows()
	mdctx m = { ab, 0, 0, E.screencols, 0, "", 0 };

	// first pass draws nothing, just counts lines so scrolling can be clamped
	int want = md_off;
	md_off = 1 << 30;
	mdRender(&m);
	md_total = m.line;
	md_off = want;
	if (md_off > md_total - E.screenrows) md_off = md_total - E.screenrows;
	if (md_off < 0) md_off = 0;

	m.line = 0; m.col = 0;
	mdRender(&m);
	int used = md_total - md_off;
	for (int r = used < 0 ? 0 : used; r < E.screenrows; r++) abAppend(ab, "\x1b[K\r\n", 5); // blank out whatever is left of the screen
}

// returns 1 if the key was consumed by preview mode
int mdHandleKey(int c) {
	if (c == CTRL_KEY('p')) {
		if (!md_on && !mdIsMarkdown()) {
			editorSetStatusMessage("Preview works only on .md files");
			return 1;
		}
		md_on = !md_on;
		md_off = 0; // always start from the top
		editorSetStatusMessage(md_on ? "PREVIEW | arrows/PgUp/PgDn scroll | Ctrl-p = edit" : "");
		return 1;
	}
	if (!md_on) return 0; // not previewing, let the editor handle the key as usual
	if (c == CTRL_KEY('q') || c == CTRL_KEY('s')) return 0; // still quit / save

	if (c == ARROW_UP) md_off--;
	else if (c == ARROW_DOWN) md_off++;
	else if (c == PAGE_UP) md_off -= E.screenrows;
	else if (c == PAGE_DOWN) md_off += E.screenrows;
	else if (c == HOME_KEY) md_off = 0;
	else if (c == END_KEY) md_off = md_total;
	else if (c == '\x1b') md_on = 0;
	return 1; // swallow everything else: preview is read-only
}

/*** output ***/
void editorScroll() {
	E.rx = 0;
	if (E.cy < E.numrows) E.rx = editorRowCxToRx(&E.row[E.cy], E.cx); // setting E.rx to its proper val

	if (E.cy < E.rowoff) E.rowoff = E.cy; // checks if the cursor is above the visible window
	if (E.cy >= E.rowoff + E.screenrows) E.rowoff = E.cy - E.screenrows + 1; // checks if the cursor is past the bottom visible window
	if (E.rx < E.coloff) E.coloff = E.rx;
	if (E.rx >= E.coloff + E.screencols) E.coloff = E.rx - E.screencols + 1;
}

void editorDrawRows(abuf *ab) { // drawing a column of tildes like vim
	int row;
	/* write(STDOUT_FILENO, "~", 1);
    	   if (row < E.screenrows - 1) {
     		 write(STDOUT_FILENO, "\r\n", 2);
    	} */
	for (row = 0; row < E.screenrows; row++) {
		int filerow = row + E.rowoff;
		if (filerow >= E.numrows) {
			if (E.numrows == 0 && row == E.screenrows / 3) { // printing the welcome message (only if the text buffer is completely empty
				char welcome[80];
				int welcomelen = snprintf(welcome, sizeof(welcome),
				"Slim editor -- version %s", SLIM_VERSION);
				if (welcomelen > E.screencols) welcomelen = E.screencols; // truncating the len of the string incase terminal too tiny
																						    int padding = (E.screencols - welcomelen) / 2; // centering, tells how far from left of the string to start printing the string
				if (padding) { // if first char, print tilda (~)
					abAppend(ab, TILDE_COLOR "~" COLOR_RESET, strlen(TILDE_COLOR "~" COLOR_RESET));
					padding--;
				}
				while (padding--) abAppend(ab, " ", 1);
				abAppend(ab, welcome, welcomelen);
			} else abAppend(ab, TILDE_COLOR "~" COLOR_RESET, strlen(TILDE_COLOR "~" COLOR_RESET)); 
		} else { // displaying the chars of text buffer
			int len = E.row[filerow].rsize - E.coloff;
			if (len < 0) len = 0;
			if (len > E.screencols) len = E.screencols;
			char *c = &E.row[filerow].render[E.coloff];
			unsigned char *hl = &E.row[filerow].hl[E.coloff];
			int curr_color = -1;
			for (int j = 0; j < len; j++) {
				if (iscntrl(c[j])) {
					char sym = (c[j] <= 26) ? '@' + c[j] : '?';
					abAppend(ab, "\x1b[7m", 4);
				        abAppend(ab, &sym, 1);
					abAppend(ab, "\x1b[m", 3);
					if (curr_color != -1) {
           		                	char buf[16];
            					int clen = snprintf(buf, sizeof(buf), "\x1b[%dm", curr_color);
            				abAppend(ab, buf, clen);
          				}
				} else if (hl[j] == HL_NORMAL) {
					if (curr_color != -1) {
						abAppend(ab, "\x1b[39m", 5);
						curr_color = -1;
					}
					abAppend(ab, &c[j], 1);
				} else {
					int color = editorSyntaxToColor(hl[j]);
					if (color != curr_color) {
						curr_color = color;
						char buf[16];
						int clen = snprintf(buf, sizeof(buf), "\x1b[%dm", color);
						abAppend(ab, buf, clen);
					}
					abAppend(ab, &c[j], 1);
				}
			}
			abAppend(ab, "\x1b[39m", 5);
		}					
		abAppend(ab, "\x1b[K", 3); //  K - erase in line default 0: erases right of the cursor line, 1: erases left of the cursor line, 2: erases the whole line
		abAppend(ab, "\r\n", 2); 
	}
}	

void editorDrawStatusBar(struct abuf *ab) { // status bar at the bottom
	abAppend(ab, "\x1b[7m", 4); // switch to inverted colors. m - select graphic rendition (1 - bold, 4 - underscore, 5 - blink, 7 - inverted colors, default 0 - clears all attributes)
	
	char status[80], rstatus[80];
	int len = snprintf(status, sizeof(status), "%.20s - %d lines %s", E.filename ? E.filename : "[No Name]", E.numrows, E.dirty ? "(modified)" : " ");
	int rlen = snprintf(rstatus, sizeof(rstatus), "%s%s | %d/%d", mdIsMarkdown() ? (md_on ? "Ctrl-p = edit | " : "Ctrl-p = preview | ") : "", md_on? "preview" : E.syntax ? E.syntax->filetype : "no ft", E.cy + 1, E.numrows);
	if (len > E.screencols) len = E.screencols;
	abAppend(ab, status, len);

	while (len < E.screencols) {
		if (E.screencols - len == rlen) {
			abAppend(ab, rstatus, rlen);
			break;
		} else {
			abAppend(ab, " ", 1);
			len++;
		}
	}
	
	abAppend(ab, "\x1b[m", 3); // back to normal formatting
	abAppend(ab, "\r\n", 2); // newline after the first status bar line
}

void editorDrawBar(struct abuf *ab) {
	abAppend(ab, "\x1b[K", 3); // clearing the message bar
	int msglen = strlen(E.statusmsg);
	if (msglen > E.screencols) msglen = E.screencols;
	if (msglen && time(NULL) - E.statusmsg_time < 4) // display the message only if it is less than 4 seconds old
		abAppend(ab, E.statusmsg, msglen);
}

void editorRefreshScreen() { // clearing the screen
	/* write(STDOUT_FILENO, "\x1b[2J", 4); // writing 4 bytes out to the terminal. 1st: \x1b - escape char or 27 in decimal. other 3: [2J - J: erase in display to clear the screen, args comes before the command - 2: means clearing the entire screen. <esc>[1J clears the screen up to where the cursor is, and <esc>[0J clears the screen from the cursor up to the end of the screen (0 is default - <esc>[J).
	write(STDOUT_FILENO, "\x1b[H", 3); // repositioning to top-left corner to draw the editor interface. H - cursor position, 2 arg: row no & col no(centre for 80x24 will be <esc>[12;40H).
	write(STDOUT_FILENO, "\x1b[H", 3); 
	editorDrawRows(); */
	if (!md_on) editorScroll();

	abuf ab = ABUF_INIT;

	abAppend(&ab, "\x1b[?25l", 6); // ?25 - hiding cursor before refreshing the screen (to stop the flicker effect) 		
	// abAppend(&ab, "\x1b[2J", 4); opting to clear each line as we redraw them
        abAppend(&ab, "\x1b[H", 3);		
	
	if (md_on) mdDrawRows(&ab); // preview mode draws the formatted markdown
	else editorDrawRows(&ab);
	editorDrawStatusBar(&ab);
	editorDrawBar(&ab);

	if (!md_on) { // no cursor in preview since we cant type there
		char buf[32];
		snprintf(buf, sizeof(buf), "\x1b[%d;%dH", (E.cy - E.rowoff) + 1, (E.rx - E.coloff) + 1); // terminal uses 1-based indexing hence + 1
		abAppend(&ab, buf, strlen(buf));
		abAppend(&ab, "\x1b[?25h", 6); // h - set mode, l - reset mode
	}

	write(STDOUT_FILENO, ab.b, ab.len);
	abFree(&ab);
}

void editorSetStatusMessage(const char *fmt, ...) { // variadic function - takes a formatted string and variable no of arguments (like printf() family of functions)
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(E.statusmsg, sizeof(E.statusmsg), fmt, ap); // calls va_arg() for each argument
	va_end(ap);
	E.statusmsg_time = time(NULL);
}

/*** input ***/	
char *editorPrompt(char *prompt, void (*callback)(char *, int)) {
	size_t bufsize = 128;
	char *buf = malloc(bufsize);
	size_t buflen = 0;
	buf[0] = '\0';

	while (1) {
		editorSetStatusMessage(prompt, buf);
		editorRefreshScreen();
	
		int c = editorReadKey();
		if (c == DEL_KEY || c == CTRL_KEY('h') || c == BACKSPACE) {
			if (buflen != 0) buf[--buflen] = '\0';
		} else if (c == '\x1b') {
			editorSetStatusMessage("");
			if (callback) callback(buf, c);
			free(buf);
			return NULL;
		} else if (c == '\r') {
				if (buflen != 0) {
					editorSetStatusMessage("");
					if (callback) callback(buf, c);
					return buf;
				}
		} else if (!iscntrl(c) && c < 128) {
			if (buflen == bufsize - 1) {
				bufsize *= 2;
				buf = realloc(buf, bufsize);
			}
			buf[buflen++] = c;
			buf[buflen] = '\0';
		}

		if (callback) callback(buf,c);
	}
}


void editorMoveCursor(int key) { // alowing user to move the cursor using wasd
	erow *row = (E.cy >= E.numrows) ? NULL : &E.row[E.cy]; // check whether cursor is on an actual line
	
	switch (key) {
		case ARROW_LEFT:
			if (E.cx != 0) E.cx--;
			else if (E.cy > 0) { // allowing to move to the end of prev line if user presses <- at the beginning of a line
				E.cy--;
				E.cx = E.row[E.cy].size;
			} 
			break;
		case ARROW_RIGHT:
			if (row && E.cx < row ->size) E.cx++; // check whether we are at the left end of the line
			else if (row && E.cx == row->size) { //allowing user to go to beginning of the next line when pressed -> at the end of a line
				E.cy++;
				E.cx = 0;
			}
			break;
		case ARROW_UP:
			if (E.cy != 0) E.cy--;
			break;
		case ARROW_DOWN:
			if(E.cy < E.numrows) E.cy++;
			break;
	}

	row = (E.cy >= E.numrows) ? NULL : &E.row[E.cy]; // set row again cuz can point to a different line
	int rowlen = row ? row->size : 0; // snapping cursor to eof
	if (E.cx > rowlen) E.cx = rowlen;	
}

void editorProcessKeypress() { // mapping keypresses to editor operations
	static int quit_times = SLIM_QUIT_TIMES;

	int c = editorReadKey();
	if (mdHandleKey(c)) return;

	switch (c) {
		case '\r': // Enter key
			editorInsertNewline();
			break;
		case CTRL_KEY('q'):
			if (E.dirty && quit_times > 0) {
				editorSetStatusMessage("WARNING!!! File has unsaved changes. Press Ctrl-q %d more times to quit.", quit_times);
				quit_times--;
				return;
			}
			write(STDOUT_FILENO, "\x1b[2J", 4);
     			write(STDOUT_FILENO, "\x1b[H", 3);
			exit(0);
			break;
		case CTRL_KEY('s'):
			editorSave();
			break;
		case CTRL_KEY('f'):
			editorFind();
			break;
		case PAGE_UP:
		case PAGE_DOWN:
			{
				if (c == PAGE_UP) E.cy = E.rowoff;
				else if (c == PAGE_DOWN) {
					E.cy = E.rowoff + E.screenrows - 1;
					if (E.cy > E.numrows) E.cy = E.numrows;
				}

				int times = E.screenrows;
				while (times--) editorMoveCursor(c ==  PAGE_UP ? ARROW_UP : ARROW_DOWN);
			}
			break;
		case HOME_KEY: // brings the cursor to the beginning of the line
			E.cx = 0; 
			break;
		case END_KEY: // brings the cursor to the end of the current line
			if (E.cy < E.numrows) E.cx = E.row[E.cy].size;
			break;		
		case BACKSPACE:
		case CTRL_KEY('h'):
		case DEL_KEY:
			if (c == DEL_KEY) editorMoveCursor(ARROW_RIGHT);
			editorDelChar();
			break;
		case ARROW_UP:
		case ARROW_DOWN:
		case ARROW_LEFT:
		case ARROW_RIGHT:
			editorMoveCursor(c);
			break;
		case CTRL_KEY('l'):
		case '\x1b':
			break;
		default:
			editorInsertChar(c); // any keypress aint mapped to any editor fn will be inserted directly into the text being edited
			break;
	}

	quit_times = SLIM_QUIT_TIMES;
}

/*** init ***/
/* int main() {
	enableRawDawg(); // disabling the canonical mode -> raw mode
	
	while(1) {
	char c = '\0';
	if (read(STDIN_FILENO, &c, 1) == -1 && errno != EAGAIN) die("read"); // reading from the standard input (unistd.h) 1 byte, read () returns 0 if reached eof
	if (iscntrl(c)) printf("%d\r\n", c); // display keypresses, non printable char: ASCII 0-31, 127
	else printf("%d ('%c')\r\n", c, c); // '\r' carriage return explicit so nl doesnt keep shifting right
	if (c == CNTRL_KEY('q')) break; // q to quit
}
	return 0;
} stopped printing keypresses */

void initEditor() { // initializing all fields in E struct
	E.cx = 0;
	E.cy = 0;
	E.rx = 0;
	E.rowoff = 0;
	E.coloff = 0;
	E.numrows = 0;
	E.row = NULL;
	E.filename = NULL;
	E.dirty = 0;
	E.statusmsg[0] = '\0';
	E.statusmsg_time = 0;
	E.syntax = NULL;

	if (getWindowSize(&E.screenrows, &E.screencols) == -1) die("getWindowSize");
	E.screenrows -= 2; // to not draw a line of text at the bottom of the screen (making room for the status bar)
}

int main(int argc, char *argv[]) {
	enableRawDawg();
	initEditor();
	if (argc >= 2) editorOpen(argv[1]); // if user passed a filename as cmd line arg, we check it like this and pass it the filename. no arg - blank file
		
	editorSetStatusMessage("HELP: Ctrl-s = Save | Ctrl-q = Quit | Ctrl-f = Find%s", mdIsMarkdown() ? " | Ctrl-p = Preview" : "");

	while (1) {
		editorRefreshScreen();
		editorProcessKeypress();
	}

	return 0;
}
