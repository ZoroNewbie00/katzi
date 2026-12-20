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
#define SLIM_VERSION "1.1.0"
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

// same deal as the c ones, keyword1 (yellow) = flow stuff, keyword2 (green) = decls/types/literals (the | ones)
char *PY_HL_extensions[] = { ".py", NULL };
char *PY_HL_keywords[] = {
	"if", "elif", "else", "while", "for", "in", "return", "break", "continue", "try", "except", "finally", "with", "as", "pass", "raise", "yield", "import", "from", "lambda", "and", "or", "not", "is", "assert", "del",
	"def|", "class|", "global|", "None|", "True|", "False|", "self|", "int|", "str|", "float|", "list|", "dict|", "set|", "tuple|", "bool|", NULL
};

char *JS_HL_extensions[] = { ".js", ".mjs", ".ts", NULL };
char *JS_HL_keywords[] = {
	"if", "else", "for", "while", "switch", "case", "default", "break", "continue", "return", "try", "catch", "finally", "throw", "new", "await", "async", "import", "export", "from", "typeof", "of", "in",
	"function|", "class|", "const|", "let|", "var|", "null|", "undefined|", "true|", "false|", "this|", NULL
};

char *JAVA_HL_extensions[] = { ".java", NULL };
char *JAVA_HL_keywords[] = {
	"if", "else", "for", "while", "switch", "case", "default", "break", "continue", "return", "try", "catch", "finally", "throw", "throws", "new", "import", "package", "extends", "implements",
	"class|", "interface|", "enum|", "public|", "private|", "protected|", "static|", "final|", "void|", "int|", "long|", "double|", "float|", "char|", "boolean|", "byte|", "short|", "String|", "null|", "true|", "false|", "this|", NULL
};

char *GO_HL_extensions[] = { ".go", NULL };
char *GO_HL_keywords[] = {
	"if", "else", "for", "range", "switch", "case", "default", "break", "continue", "return", "go", "defer", "select", "fallthrough", "goto", "package", "import",
	"func|", "type|", "struct|", "interface|", "map|", "chan|", "var|", "const|", "int|", "int64|", "uint|", "float64|", "string|", "bool|", "byte|", "error|", "nil|", "true|", "false|", NULL
};

char *SH_HL_extensions[] = { ".sh", ".bash", NULL };
char *SH_HL_keywords[] = {
	"if", "then", "else", "elif", "fi", "for", "while", "until", "do", "done", "case", "esac", "in", "return", "break", "continue",
	"function|", "echo|", "export|", "local|", "cd|", "exit|", "source|", NULL
};

char *RS_HL_extensions[] = { ".rs", NULL };
char *RS_HL_keywords[] = {
	"if", "else", "match", "while", "for", "loop", "in", "break", "continue", "return", "where", "as", "use", "mod", "pub", "async", "await", "move", "unsafe", "dyn", "ref",
	"fn|", "let|", "mut|", "const|", "static|", "struct|", "enum|", "impl|", "trait|", "type|", "self|", "Self|", "true|", "false|", "None|", "Some|", "Ok|", "Err|",
	"i8|", "i16|", "i32|", "i64|", "isize|", "u8|", "u16|", "u32|", "u64|", "usize|", "f32|", "f64|", "bool|", "char|", "str|", "String|", "Vec|", "Option|", "Result|", "Box|", NULL
};

struct editorSyntax HLDB [] = {
	{
		"c",
		C_HL_extensions,
		C_HL_keywords,
		"//", "/*", "*/",
		HL_HIGHLIGHT_NUMBERS | HL_HIGHLIGHT_STRINGS
	},
	{
		"python",
		PY_HL_extensions,
		PY_HL_keywords,
		"#", NULL, NULL, // no block comments in python, NULLs get skipped by editorUpdateSyntax
		HL_HIGHLIGHT_NUMBERS | HL_HIGHLIGHT_STRINGS
	},
	{
		"javascript",
		JS_HL_extensions,
		JS_HL_keywords,
		"//", "/*", "*/",
		HL_HIGHLIGHT_NUMBERS | HL_HIGHLIGHT_STRINGS
	},
	{
		"java",
		JAVA_HL_extensions,
		JAVA_HL_keywords,
		"//", "/*", "*/",
		HL_HIGHLIGHT_NUMBERS | HL_HIGHLIGHT_STRINGS
	},
	{
		"go",
		GO_HL_extensions,
		GO_HL_keywords,
		"//", "/*", "*/",
		HL_HIGHLIGHT_NUMBERS | HL_HIGHLIGHT_STRINGS
	},
	{
		"shell",
		SH_HL_extensions,
		SH_HL_keywords,
		"#", NULL, NULL,
		HL_HIGHLIGHT_NUMBERS | HL_HIGHLIGHT_STRINGS
	},
	{
		"rust",
		RS_HL_extensions,
		RS_HL_keywords,
		"//", "/*", "*/", // rust nests block comments but this doesnt, good enough. also 'a lifetimes look like strings, thats on the string logic
		HL_HIGHLIGHT_NUMBERS | HL_HIGHLIGHT_STRINGS
	},
};

#define HLDB_ENTRIES (sizeof(HLDB) / sizeof(HLDB[0]))

/*** config & settings ***/
#define WRAP_OFF 0 // sideways scrolling, the og behaviour
#define WRAP_SOFT 1 // long lines continue on the next screen row, text itself untouched
#define WRAP_HARD 2 // real newlines get inserted while typing

enum { O_SOFT_TABS, O_INDENT_WIDTH, O_AUTO_INDENT, O_WRAP, O_WRAP_COL, O_COUNT }; // the options that can also be set per filetype
enum { SEL_LEFT = 2000, SEL_RIGHT, SEL_UP, SEL_DOWN, SEL_HOME, SEL_END, PASTE_START, PASTE_END }; // shift+arrows & bracketed paste markers, editorReadKey() hands these out

struct optset { int v[O_COUNT]; }; // -1 = not set, falls through to the next layer
struct ftOpts { char name[24]; struct optset o; };

static struct optset opt_global = { { 1, 4, 1, WRAP_OFF, 0 } }; // soft tabs, indent width, auto indent, wrap, wrap col (0 = screen width)
static struct optset opt_sess = { { -1, -1, -1, -1, -1 } }; // runtime toggles (Ctrl-t / Ctrl-o / Ctrl-w), beats everything else
static struct ftOpts ft_opts[16]; // the [python], [go].. sections of the rc file
static int ft_nopts = 0;

static int cfg_tab_stop = SLIM_TAB_STOP; // the og defines turn into the defaults, rc file can override them
static int cfg_quit_times = SLIM_QUIT_TIMES;
#undef SLIM_TAB_STOP
#define SLIM_TAB_STOP (cfg_tab_stop)
#undef SLIM_QUIT_TIMES
#define SLIM_QUIT_TIMES (cfg_quit_times)

static int cfg_linenums = 1; // 0 off, 1 absolute, 2 relative (Ctrl-n cycles through them)
static int cfg_osc52 = 1; // also push copied text to the system clipboard through the terminal
static int cfg_color[8]; // syntax colors indexed by the HL_ values, 0 = keep the default
static int cfg_select_color = 24, cfg_linenum_color = 240, cfg_curline_color = 214; // 256 color indexes
static char cfg_err[80] = ""; // first rc file problem, shown in the status bar on startup

static int raw_insert = 0; // paste code sets this so auto indent & hard wrap stay out of the way
static int term_cols = 0; // real terminal width, E.screencols shrinks to make room for the line numbers
static int gutter = 0; // width of the line number column (0 = off)

static int wrap_segoff = 0; // soft wrap: which chunk of the top line gets drawn first (only a line taller than the screen needs this)
static int wrap_crow = 0, wrap_ccol = 0; // soft wrap: where the cursor lands on screen, filled in by editorScrollWrapped()

static int ciEq(const char *a, const char *b) { // case insensitive ==, tiny so no strings.h needed
	for (; *a && *b; a++, b++) if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
	return *a == *b;
}

static int getOpt(int k) { // runtime toggle > [filetype] section > global part of the rc file
	if (opt_sess.v[k] >= 0) return opt_sess.v[k];
	const char *ft = E.syntax ? E.syntax->filetype : "";
	for (int i = 0; i < ft_nopts; i++)
		if (ciEq(ft_opts[i].name, ft) && ft_opts[i].o.v[k] >= 0) return ft_opts[i].o.v[k];
	return opt_global.v[k];
}

// the old statics turned into lookups, so the rest of the code reads the same as before
#define soft_tabs getOpt(O_SOFT_TABS)
#define auto_indent getOpt(O_AUTO_INDENT)
#define wrap_mode getOpt(O_WRAP)
#define SLIM_INDENT_WIDTH getOpt(O_INDENT_WIDTH)

static struct ftOpts *cfgFiletype(const char *name) { // finds the [section] slot or makes one
	for (int i = 0; i < ft_nopts; i++) if (ciEq(ft_opts[i].name, name)) return &ft_opts[i];
	if (ft_nopts == 16) return NULL;
	struct ftOpts *f = &ft_opts[ft_nopts++];
	snprintf(f->name, sizeof(f->name), "%s", name);
	for (int i = 0; i < O_COUNT; i++) f->o.v[i] = -1;
	return f;
}

static int cfgBool(const char *v) { // -1 = not a bool
	if (ciEq(v, "on") || ciEq(v, "true") || ciEq(v, "yes") || !strcmp(v, "1")) return 1;
	if (ciEq(v, "off") || ciEq(v, "false") || ciEq(v, "no") || !strcmp(v, "0")) return 0;
	return -1;
}

static int cfgInt(const char *v, int lo, int hi, int *out) {
	char *end;
	long n = strtol(v, &end, 10);
	if (end == v || *end || n < lo || n > hi) return 0;
	*out = (int)n;
	return 1;
}

static int cfgColorName(const char *v) { // name -> ansi code (30-37, bright 90-97), 0 = no such color
	static const char *names[] = { "black", "red", "green", "yellow", "blue", "magenta", "cyan", "white" };
	for (int i = 0; i < 8; i++) {
		char b[24];
		if (ciEq(v, names[i])) return 30 + i;
		snprintf(b, sizeof(b), "bright_%s", names[i]);
		if (ciEq(v, b)) return 90 + i;
	}
	return 0;
}

static int cfgParseOpt(struct optset *o, const char *k, const char *v) { // the per filetype capable ones. 1 ok, 0 unknown key, -1 bad value
	int n;
	if (!strcmp(k, "soft_tabs")) { n = cfgBool(v); if (n < 0) return -1; o->v[O_SOFT_TABS] = n; return 1; }
	if (!strcmp(k, "auto_indent")) { n = ciEq(v, "keep") ? 2 : cfgBool(v); if (n < 0) return -1; o->v[O_AUTO_INDENT] = n; return 1; } // 1 on (smart), 2 keep (only copies the indent above), 0 off
	if (!strcmp(k, "indent_width")) { if (!cfgInt(v, 1, 16, &n)) return -1; o->v[O_INDENT_WIDTH] = n; return 1; }
	if (!strcmp(k, "wrap_col")) { if (!cfgInt(v, 0, 500, &n)) return -1; o->v[O_WRAP_COL] = n; return 1; }
	if (!strcmp(k, "wrap")) {
		if (ciEq(v, "off")) o->v[O_WRAP] = WRAP_OFF;
		else if (ciEq(v, "soft")) o->v[O_WRAP] = WRAP_SOFT;
		else if (ciEq(v, "hard")) o->v[O_WRAP] = WRAP_HARD;
		else return -1;
		return 1;
	}
	return 0;
}

static int cfgParseGlobal(const char *k, const char *v) { // global only stuff. same return values
	int n;
	if (!strcmp(k, "tab_stop")) { if (!cfgInt(v, 1, 16, &n)) return -1; cfg_tab_stop = n; return 1; }
	if (!strcmp(k, "quit_times")) { if (!cfgInt(v, 0, 20, &n)) return -1; cfg_quit_times = n; return 1; }
	if (!strcmp(k, "line_numbers")) {
		if (ciEq(v, "relative")) cfg_linenums = 2;
		else if ((n = cfgBool(v)) >= 0) cfg_linenums = n;
		else return -1;
		return 1;
	}
	if (!strcmp(k, "osc52")) { n = cfgBool(v); if (n < 0) return -1; cfg_osc52 = n; return 1; }
	if (!strcmp(k, "select_color")) { if (!cfgInt(v, 0, 255, &n)) return -1; cfg_select_color = n; return 1; }
	if (!strcmp(k, "linenum_color")) { if (!cfgInt(v, 0, 255, &n)) return -1; cfg_linenum_color = n; return 1; }
	if (!strcmp(k, "curline_color")) { if (!cfgInt(v, 0, 255, &n)) return -1; cfg_curline_color = n; return 1; }
	if (!strncmp(k, "color_", 6)) { // color_string = magenta, color_comment = bright_black.. (or default)
		static const struct { const char *name; int a, b; } cm[] = {
			{ "string", HL_STRING, HL_STRING }, { "comment", HL_COMMENT, HL_MLCOMMENT }, { "number", HL_NUMBER, HL_NUMBER },
			{ "keyword1", HL_KEYWORD1, HL_KEYWORD1 }, { "keyword2", HL_KEYWORD2, HL_KEYWORD2 }
		};
		for (unsigned int i = 0; i < sizeof(cm) / sizeof(cm[0]); i++) {
			if (strcmp(k + 6, cm[i].name)) continue;
			int code = 0;
			if (!ciEq(v, "default") && !(code = cfgColorName(v))) return -1;
			cfg_color[cm[i].a] = cfg_color[cm[i].b] = code;
			return 1;
		}
	}
	return 0;
}

static char *cfgTrim(char *s) { // strips whitespace on both ends (in place)
	while (isspace((unsigned char)*s)) s++;
	char *e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
	return s;
}

static void cfgErr(int line, const char *what, const char *key) {
	if (cfg_err[0]) return; // only the first problem fits in the status bar anyway
	snprintf(cfg_err, sizeof(cfg_err), "slimrc line %d: %s '%s'", line, what, key);
}

static void cfgLoad(const char *path) { // key = value lines, # comments, [filetype] sections (python, c, go..). missing file is fine
	FILE *fp = fopen(path, "r");
	if (!fp) return;
	char *line = NULL;
	size_t cap = 0;
	ssize_t n;
	int lineno = 0;
	struct optset dummy;
	struct optset *target = &opt_global;

	while ((n = getline(&line, &cap, fp)) != -1) {
		lineno++;
		char *hash = strchr(line, '#');
		if (hash) *hash = '\0';
		char *s = cfgTrim(line);
		if (!*s) continue;

		if (*s == '[') { // section header, everything after it is for that filetype only
			char *close = strchr(s, ']');
			if (!close) { cfgErr(lineno, "bad section", s); continue; }
			*close = '\0';
			char *name = cfgTrim(s + 1);
			if (ciEq(name, "global") || !strcmp(name, "*")) target = &opt_global;
			else {
				struct ftOpts *f = cfgFiletype(name);
				target = f ? &f->o : &dummy; // too many sections, the extras get parsed & thrown away
			}
			continue;
		}

		char *eq = strchr(s, '=');
		if (!eq) { cfgErr(lineno, "missing = in", s); continue; }
		*eq = '\0';
		char *key = cfgTrim(s);
		char *val = cfgTrim(eq + 1);
		for (char *p = key; *p; p++) *p = tolower((unsigned char)*p);

		int r = cfgParseOpt(target, key, val);
		if (r == 0) r = cfgParseGlobal(key, val);
		if (r == 0) cfgErr(lineno, "unknown option", key);
		else if (r < 0) cfgErr(lineno, "bad value for", key);
	}
	free(line);
	fclose(fp);
}

static void cfgLoadAll() { // $SLIMRC wins, otherwise ~/.slimrc and then ./.slimrc on top of it
	const char *env = getenv("SLIMRC");
	if (env && *env) { cfgLoad(env); return; }
	const char *home = getenv("HOME");
	if (home) {
		char path[512];
		snprintf(path, sizeof(path), "%s/.slimrc", home);
		cfgLoad(path);
	}
	cfgLoad(".slimrc");
}

static void editorUpdateGutter() { // line number column width, shrinks screencols to match (E.screencols = text area, term_cols = whole terminal)
	if (!term_cols) term_cols = E.screencols;
	gutter = 0;
	if (cfg_linenums) {
		int digits = 1;
		for (int n = E.numrows; n >= 10; n /= 10) digits++;
		if (digits < 3) digits = 3; // so the column doesnt jump around at 10 and 100 lines
		gutter = digits + 1; // + a space between numbers and text
	}
	if (gutter > term_cols / 2) gutter = 0; // tiny terminal, text matters more
	E.screencols = term_cols - gutter;
}

static void disableBracketedPaste() { // paste mode gets turned on in main(), this puts the terminal back
	if (write(STDOUT_FILENO, "\x1b[?2004l", 8) < 0) {}
}

/*** prototypes ***/
void die(const char *s); 
void editorSetStatusMessage(const char *fmt, ...);
void editorRefreshScreen();
char *editorPrompt(char *prompt, void (*callback)(char *, int));
int editorHardWrap(int c);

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
				if (seq[2] == ';') { // modified keys, <esc>[1;2C is shift+right and so on
					char mod, fin;
					if (read(STDIN_FILENO, &mod, 1) != 1) return '\x1b';
					if (read(STDIN_FILENO, &fin, 1) != 1) return '\x1b';
					int shift = (mod == '2');
					switch (fin) {
						case 'A': return shift ? SEL_UP : ARROW_UP;
						case 'B': return shift ? SEL_DOWN : ARROW_DOWN;
						case 'C': return shift ? SEL_RIGHT : ARROW_RIGHT;
						case 'D': return shift ? SEL_LEFT : ARROW_LEFT;
						case 'H': return shift ? SEL_HOME : HOME_KEY;
						case 'F': return shift ? SEL_END : END_KEY;
					}
					return '\x1b';
				}
				if (seq[1] == '2' && seq[2] == '0') { // bracketed paste, <esc>[200~ starts it and <esc>[201~ ends it
					char d, t;
					if (read(STDIN_FILENO, &d, 1) != 1) return '\x1b';
					if (read(STDIN_FILENO, &t, 1) != 1) return '\x1b';
					if (t == '~' && d == '0') return PASTE_START;
					if (t == '~' && d == '1') return PASTE_END;
					return '\x1b';
				}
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
	return isspace(c) || c == '\0' || strchr(",.()+-/*=~%<>[];:", c) != NULL;
}	

void editorUpdateSyntax(erow *row) {
	row->hl = realloc(row->hl, row->rsize + 1); // +1 so an empty row doesnt turn into realloc(p, 0) = NULL, which memset then trips over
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
	if (hl >= 0 && hl < 8 && cfg_color[hl]) return cfg_color[hl]; // rc file override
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

/*** smart indent ***/
// auto indent used to only copy the line above, which is why a { never indented anything. this is the vscode-ish version.
// on Enter it works out what the new line should look like:
//   - copies the indent above, then +1 level after an opening { ( [ (python: a :, c style langs: case x:)
//   - Enter between a pair like {|} puts the closer on its own line and the cursor in the middle, indented
//   - a closing bracket thats left over on the new line gets pulled back out one level
//   - a braceless if / else / for / while only indents the ONE line after it, then it goes back out
//   - inside a /* comment the next line starts with a * (and a lone */ drops back under the /)
//   - python: after return / pass / break / continue / raise the next line goes back out
// while typing, a } ) ] that starts a line snaps to the indent of the line its bracket was opened on,
// python's else: elif: except: finally: snap to their if / try, and case x: / default: step back out under their switch
// the indent unit is guessed from the file itself (tabs, or the most common step between lines), the rc settings are just the fallback
// auto_indent = keep in the rc file gets the old copy-only behaviour back, off turns it all off

static int auto_ws_row = -1, auto_ws_len = 0; // the row autoindent just filled with nothing but whitespace. Enter on it again wipes that whitespace, so no trailing spaces pile up
static int indent_keep_only = 0; // hard wrap sets this, wrapping prose shouldnt add levels after a {

static int isWs(int c) { return c == ' ' || c == '\t'; }
static int isWord(int c) { return isalnum((unsigned char)c) || c == '_'; }
static int ftIs(const char *name) { return E.syntax && !strcmp(E.syntax->filetype, name); }
static int langStmt() { return ftIs("c") || ftIs("java") || ftIs("javascript"); } // braceless if (x) one-liners exist here
static int langCase() { return langStmt() || ftIs("go"); } // switch / case labels

static int leadLen(const erow *r) { // how many chars of leading whitespace
	int n = 0;
	while (n < r->size && isWs(r->chars[n])) n++;
	return n;
}

static int blankRow(const erow *r) {
	return leadLen(r) == r->size;
}

static int indentCols(const erow *r) { // same whitespace but measured in screen columns (a tab jumps to the next stop)
	int cols = 0;
	for (int j = 0; j < r->size && isWs(r->chars[j]); j++)
		cols += (r->chars[j] == '\t') ? SLIM_TAB_STOP - (cols % SLIM_TAB_STOP) : 1;
	return cols;
}

static int wordAt(const char *s, int n, int i, const char *w) { // the whole word w starts at s[i]
	int wl = (int)strlen(w);
	return i + wl <= n && !strncmp(s + i, w, wl) && (i + wl == n || !isWord(s[i + wl]));
}

static int findStr(const char *s, int n, const char *w) { // is w anywhere in s[0..n)
	int wl = (int)strlen(w);
	for (int i = 0; i + wl <= n; i++) if (!strncmp(s + i, w, wl)) return 1;
	return 0;
}

static int codeLen(const char *s, int n) { // length of s[0..n) without a trailing // comment & trailing spaces, quotes are skipped so a // inside a string doesnt count
	const char *scs = E.syntax ? E.syntax->singleline_comment_start : NULL;
	int scs_len = scs ? (int)strlen(scs) : 0, end = n;
	char q = 0;

	for (int i = 0; i < n; i++) {
		if (q) { if (s[i] == '\\') i++; else if (s[i] == q) q = 0; continue; }
		if (s[i] == '"' || (s[i] == '\'' && !ftIs("rust")) || (s[i] == '`' && ftIs("javascript"))) { q = s[i]; continue; } // rust's 'a lifetimes arent quotes
		if (scs_len && i + scs_len <= n && !strncmp(s + i, scs, scs_len)) { end = i; break; }
	}
	while (end > 0 && isWs(s[end - 1])) end--;
	return end;
}

static int parensBalanced(const char *s, int n) {
	int d = 0;
	char q = 0;
	for (int i = 0; i < n; i++) {
		if (q) { if (s[i] == '\\') i++; else if (s[i] == q) q = 0; continue; }
		if (s[i] == '"' || s[i] == '\'') q = s[i];
		else if (s[i] == '(') d++;
		else if (s[i] == ')' && --d < 0) return 0;
	}
	return d == 0;
}

static int stmtHeader(const char *s, int n) { // `if (x)` `else` `for (..)` `while (..)` `do` with no { yet, so only the NEXT line is their body
	int i = 0;
	while (i < n && (isWs(s[i]) || s[i] == '}')) i++; // `} else` counts too
	s += i;
	n -= i;
	if (wordAt(s, n, 0, "else")) {
		s += 4;
		n -= 4;
		while (n > 0 && isWs(*s)) { s++; n--; }
		if (n == 0) return 1; // a bare else
	}
	if (n == 2 && wordAt(s, n, 0, "do")) return 1;
	if (!(wordAt(s, n, 0, "if") || wordAt(s, n, 0, "for") || wordAt(s, n, 0, "while"))) return 0;
	return s[n - 1] == ')' && parensBalanced(s, n); // `if (a &&` isnt done yet, & `while (x);` already has its body
}

static int opensBlock(const char *s, int n) { // s[0..n) = the code of a line (no indent, no trailing comment). does the NEXT line go one level deeper?
	if (n <= 0) return 0;
	char last = s[n - 1];
	if (last == '{' || last == '(' || last == '[') return 1;
	if (ftIs("python")) return last == ':';
	if (langCase() && last == ':') return wordAt(s, n, 0, "case") || wordAt(s, n, 0, "default");
	if (langStmt()) return stmtHeader(s, n);
	return 0;
}

static int pyDedent(const char *s, int n) { // python statements that end a block, the next line goes back out
	return wordAt(s, n, 0, "return") || wordAt(s, n, 0, "pass") || wordAt(s, n, 0, "break") || wordAt(s, n, 0, "continue") || wordAt(s, n, 0, "raise");
}

static const char *indentUnit() { // what ONE level looks like in this file: "\t" or some spaces
	static char u[24];
	int tabs = 0, spaced = 0, prev = 0, hist[9] = { 0 };

	for (int i = 0; i < E.numrows && i < 2000; i++) { // like vscode's detectIndentation, tabs vs spaces first, then the most common step between neighbouring lines
		const erow *r = &E.row[i];
		int n = leadLen(r);
		if (n == r->size) continue; // blank
		if (r->chars[0] == '\t') { tabs++; continue; }
		if (n > 0) spaced++;
		int d = n > prev ? n - prev : prev - n;
		if (d >= 2 && d <= 8) hist[d]++;
		prev = n;
	}

	if (tabs > spaced) return "\t";
	if (spaced > tabs) {
		int best = 0, bestn = 0;
		static const int cand[] = { 4, 2, 3, 8 }; // listed in the order that wins ties
		for (int k = 0; k < 4; k++) if (hist[cand[k]] > bestn) { best = cand[k]; bestn = hist[cand[k]]; }
		if (best) { memset(u, ' ', best); u[best] = '\0'; return u; }
	}
	if (!soft_tabs) return "\t"; // nothing to learn from (empty file), so the rc file decides
	int w = SLIM_INDENT_WIDTH;
	memset(u, ' ', w);
	u[w] = '\0';
	return u;
}

static void dropUnit(char *ind, const char *unit) { // one level less, in place
	int n = (int)strlen(ind), ul = (int)strlen(unit);
	if (n >= ul && !strcmp(ind + n - ul, unit)) { ind[n - ul] = '\0'; return; }
	if (n > 0 && ind[n - 1] == '\t') { ind[n - 1] = '\0'; return; }
	int k = 0;
	while (k < ul && k < n && ind[n - 1 - k] == ' ') k++;
	ind[n - k] = '\0';
}

static char *copyRowIndent(const erow *r, int n) { // the first n chars of r, with room to grow
	char *s = malloc(n + 40);
	memcpy(s, r->chars, n);
	s[n] = '\0';
	return s;
}

// works out the whitespace (& comment star) the new line should start with. ai = the line the cursor just left, only the part
// LEFT of the cursor is still in it. R = the text that moved down to the new line. *pair gets set for the {|} case
static char *smartIndent(int ai, const char *R, int rlen, char **pair) {
	const erow *above = &E.row[ai];
	const char *L = above->chars;
	int llen = above->size, lead = leadLen(above), r0 = 0;
	const char *unit = indentUnit();
	char *ind = copyRowIndent(above, lead);
	*pair = NULL;

	while (r0 < rlen && isWs(R[r0])) r0++;
	int rcloser = r0 < rlen && strchr("}])", R[r0]);
	int rcmt_end = r0 + 1 < rlen && R[r0] == '*' && R[r0 + 1] == '/';
	int in_cmt = ai > 0 && E.row[ai - 1].hl_open_comment; // the line above started inside a /* */

	// /* comments: keep the stars going
	if (E.syntax && E.syntax->multiline_comment_start && !strcmp(E.syntax->multiline_comment_start, "/*")) {
		const char *t = L + lead;
		int tn = llen - lead;
		const char *star = NULL;
		if (in_cmt && !findStr(t, tn, "*/")) star = (tn > 0 && t[0] == '*') ? "* " : "";
		else if (tn >= 2 && t[0] == '/' && t[1] == '*' && !findStr(t + 2, tn - 2, "*/")) star = " * ";
		else if (in_cmt && tn >= 1 && t[0] == '*') { // that line closed the comment (the */ is in it), so the next one goes back out under the /
			if (lead > 0 && ind[lead - 1] == ' ') ind[lead - 1] = '\0';
			return ind;
		}
		if (star) {
			if (rcmt_end) { // /**|*/ : the closing */ drops to its own line
				int pl = lead + 4 + rlen;
				*pair = malloc(pl + 2);
				snprintf(*pair, pl + 2, "%.*s%s%s", lead, L, star[0] == ' ' ? " " : "", R + r0);
			}
			strcat(ind, star);
			return ind;
		}
	}

	// code: indent after an opener
	const char *code = L + lead;
	int cn = codeLen(L, llen) - lead;
	if (cn < 0) cn = 0;
	int opens = 0;

	if (!in_cmt) {
		if (opensBlock(code, cn)) { strcat(ind, unit); opens = 1; }
		else if (ftIs("python") && pyDedent(code, cn)) dropUnit(ind, unit);
		else if (langStmt()) { // the body of a braceless if / else / for / while was just typed, so we go back out to where the header is
			int cur = ai, k = ai - 1;
			for (;;) {
				while (k >= 0 && blankRow(&E.row[k])) k--;
				if (k < 0) break;
				const erow *pr = &E.row[k];
				int pl = leadLen(pr), pn = codeLen(pr->chars, pr->size) - pl;
				if (pn <= 0 || !stmtHeader(pr->chars + pl, pn) || indentCols(pr) >= indentCols(&E.row[cur])) break;
				free(ind);
				ind = copyRowIndent(pr, pl);
				cur = k;
				k--;
			}
		}
	}

	// a closing bracket sitting right of the cursor
	if (rcloser) {
		char last = cn > 0 ? code[cn - 1] : 0;
		int paired = opens && ((last == '{' && R[r0] == '}') || (last == '(' && R[r0] == ')') || (last == '[' && R[r0] == ']'));
		if (paired) { // {|} : the closer gets its own line at the indent we started from
			int pl = lead + rlen;
			*pair = malloc(pl + 2);
			snprintf(*pair, pl + 2, "%.*s%s", lead, L, R + r0);
		} else dropUnit(ind, unit); // `foo();|}` the } goes out one level
	}
	return ind;
}

void editorAutoIndent() { // runs right after a new line shows up at E.cy. the line above it (E.cy - 1) is the left half of the split, the new one holds the right half
	if (raw_insert || !auto_indent || E.cy == 0) return;
	int ai = E.cy - 1;
	erow *above = &E.row[ai], *cur = &E.row[E.cy];
	int lead = leadLen(above);
	int wipe = ai == auto_ws_row && above->size == auto_ws_len && lead == above->size && cur->size == 0; // the whitespace we left there and nobody typed on
	char *ind, *pair = NULL;

	if (indent_keep_only || auto_indent == 2 || (lead == above->size && cur->size > 0)) {
		ind = copyRowIndent(above, lead); // the old behaviour: copy the exact chars so tabs stay tabs. also used when Enter lands inside the indent, the right half keeps its own whitespace
	} else {
		char *R = strdup(cur->chars);
		int rlen = cur->size, r0 = 0;
		ind = smartIndent(ai, R, rlen, &pair);
		while (r0 < rlen && isWs(R[r0])) r0++;
		for (int j = 0; j < r0; j++) editorRowDelChar(cur, 0); // the moved text starts clean, the indent comes from us
		if (pair) { cur->size = 0; cur->chars[0] = '\0'; editorUpdateRow(cur); } // its whole content moves to the pair line
		free(R);
	}

	int n = (int)strlen(ind);
	for (int j = 0; j < n; j++) editorRowInsertChar(cur, j, ind[j]);
	E.cx = n;
	if (wipe) while (above->size) editorRowDelChar(above, above->size - 1);

	int blank = n > 0 && cur->size == n;
	for (int j = 0; j < n && blank; j++) if (!isWs(ind[j])) blank = 0;
	auto_ws_row = blank ? E.cy : -1;
	auto_ws_len = n;

	if (pair) editorInsertRow(E.cy + 1, pair, strlen(pair)); // can move E.row, nothing above this line may touch cur / above after it
	free(pair);
	free(ind);
}

// walks the file from the top up to (cy, cx) keeping a stack of the brackets still open, skipping strings & comments,
// & gives back the row of the opener that this closer matches (-1 = nothing to match)
static int findOpenerRow(char closer, int cy, int cx) {
	char want = closer == '}' ? '{' : closer == ')' ? '(' : '[';
	const char *scs = E.syntax ? E.syntax->singleline_comment_start : NULL;
	const char *mcs = E.syntax ? E.syntax->multiline_comment_start : NULL;
	const char *mce = E.syntax ? E.syntax->multiline_comment_end : NULL;
	int scs_len = scs ? (int)strlen(scs) : 0, mcs_len = mcs ? (int)strlen(mcs) : 0, mce_len = mce ? (int)strlen(mce) : 0;
	int in_block = 0, sp = 0, cap = 64, found = -1;
	struct { char c; int row; } *st = malloc(cap * sizeof(*st));

	for (int y = 0; y <= cy && y < E.numrows; y++) {
		const erow *r = &E.row[y];
		int end = (y == cy) ? cx : r->size;
		char q = 0;
		for (int i = 0; i < end; i++) {
			char c = r->chars[i];
			if (in_block) { if (mce_len && !strncmp(r->chars + i, mce, mce_len)) { in_block = 0; i += mce_len - 1; } continue; }
			if (q) { if (c == '\\') i++; else if (c == q) q = 0; continue; }
			if (scs_len && !strncmp(r->chars + i, scs, scs_len)) break; // the rest of the row is a comment
			if (mcs_len && !strncmp(r->chars + i, mcs, mcs_len)) { in_block = 1; i += mcs_len - 1; continue; }
			if (c == '"' || (c == '\'' && !ftIs("rust")) || (c == '`' && ftIs("javascript"))) { q = c; continue; }
			if (c == '{' || c == '(' || c == '[') {
				if (sp == cap) { cap *= 2; st = realloc(st, cap * sizeof(*st)); }
				st[sp].c = c;
				st[sp].row = y;
				sp++;
			} else if (c == '}' || c == ')' || c == ']') {
				char w = c == '}' ? '{' : c == ')' ? '(' : '[';
				for (int j = sp - 1; j >= 0; j--) if (st[j].c == w) { sp = j; break; } // pops down to the match, strays in between are ignored
			}
		}
	}
	for (int j = sp - 1; j >= 0; j--) if (st[j].c == want) { found = st[j].row; break; }
	free(st);
	return found;
}

static void setRowIndent(erow *row, const char *ind, int n) { // swaps the leading whitespace of row for the first n chars of ind, cursor follows
	int old = leadLen(row);
	for (int j = 0; j < old; j++) editorRowDelChar(row, 0);
	for (int j = 0; j < n; j++) editorRowInsertChar(row, j, ind[j]);
	E.cx += n - old;
}

static void editorElectricClose(int c) { // just typed a } ) ] , if its the first thing on the line it snaps to the indent of the line that opened it
	if (raw_insert || auto_indent != 1) return;
	erow *row = &E.row[E.cy];
	int pos = E.cx - 1; // where the closer sits
	for (int j = 0; j < pos; j++) if (!isWs(row->chars[j])) return;
	if (E.cy > 0 && E.row[E.cy - 1].hl_open_comment) return; // typing inside a block comment, leave it alone
	int orow = findOpenerRow((char)c, E.cy, pos);
	if (orow < 0 || orow >= E.cy) return;
	const erow *o = &E.row[orow];
	int tl = leadLen(o);
	if (pos == tl && !memcmp(row->chars, o->chars, tl)) return; // already lined up
	char *ind = copyRowIndent(o, tl);
	setRowIndent(row, ind, tl);
	free(ind);
}

static int blockOpener(const erow *r, const char **kw, int nkw) { // does the first word of r match one of kw
	int pl = leadLen(r);
	for (int i = 0; i < nkw; i++) if (wordAt(r->chars + pl, r->size - pl, 0, kw[i])) return 1;
	return 0;
}

static void editorElectricColon() { // just typed a : at the end of the line
	if (raw_insert || auto_indent != 1) return;
	erow *row = &E.row[E.cy];
	if (E.cx != row->size) return;
	int lead = leadLen(row);
	const char *t = row->chars + lead;
	int tn = row->size - lead;

	if (ftIs("python")) { // else: elif: except: finally: go back out to the block they belong to
		static const char *if_like[] = { "if", "elif", "for", "while", "try", "except" };
		static const char *elif_like[] = { "if", "elif" };
		static const char *try_like[] = { "try", "except", "else" };
		const char **kw = NULL;
		int nkw = 0;
		if (wordAt(t, tn, 0, "else")) { kw = if_like; nkw = 6; }
		else if (wordAt(t, tn, 0, "elif")) { kw = elif_like; nkw = 2; }
		else if (wordAt(t, tn, 0, "except") || wordAt(t, tn, 0, "finally")) { kw = try_like; nkw = 3; }
		if (!kw) return;
		for (int k = E.cy - 1; k >= 0; k--) { // the nearest line above with LESS indent is the block we're in
			const erow *pr = &E.row[k];
			if (blankRow(pr) || indentCols(pr) >= indentCols(row)) continue;
			if (blockOpener(pr, kw, nkw)) {
				int pl = leadLen(pr);
				char *ind = copyRowIndent(pr, pl);
				setRowIndent(row, ind, pl);
				free(ind);
			}
			return;
		}
		return;
	}

	if (langCase() && (wordAt(t, tn, 0, "case") || wordAt(t, tn, 0, "default"))) { // a new label goes back out to the other labels
		int k = E.cy - 1;
		while (k >= 0 && blankRow(&E.row[k])) k--;
		if (k < 0) return;
		const erow *pr = &E.row[k];
		int pl = leadLen(pr), pn = codeLen(pr->chars, pr->size) - pl;
		int prev_label = pn > 0 && (wordAt(pr->chars + pl, pn, 0, "case") || wordAt(pr->chars + pl, pn, 0, "default"));
		if (prev_label && indentCols(pr) != indentCols(row)) { // stacked labels sit at the same indent (the Enter after `case 1:` went a level deeper)
			char *ind = copyRowIndent(pr, pl);
			setRowIndent(row, ind, pl);
			free(ind);
		} else if (!prev_label && indentCols(pr) == indentCols(row) && !(pn > 0 && pr->chars[pl + pn - 1] == '{')) { // right after a body & not the first label in the switch: out one level
			char *ind = copyRowIndent(row, lead);
			dropUnit(ind, indentUnit());
			setRowIndent(row, ind, (int)strlen(ind));
			free(ind);
		}
	}
}

/*** editor operations ***/
void editorInsertChar(int c) {
	if (editorHardWrap(c)) return; // hard wrap mode might wanna break the line first (or eat the char)
	if (E.cy == E.numrows) editorInsertRow(E.numrows, "", 0);
	editorRowInsertChar(&E.row[E.cy], E.cx, c);
	E.cx++;
	if (c == '}' || c == ')' || c == ']') editorElectricClose(c); // these 2 re-indent the line if it makes sense (they bail out on their own otherwise)
	else if (c == ':') editorElectricColon();
}

void editorInsertNewline() {
	int at_start = E.cx == 0; // Enter at column 0 just pushes the line down, nothing to indent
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
	if (!at_start) editorAutoIndent();
}

static void wrapNewline() { // hard wrap breaking a long line, that keeps the indent but shouldnt "smart" anything
	indent_keep_only = 1;
	editorInsertNewline();
	indent_keep_only = 0;
}

int editorHardWrap(int c) { // returns 1 if it ate the char (a space that landed right on the edge)
	if (wrap_mode != WRAP_HARD || raw_insert || E.cy >= E.numrows) return 0;
	editorUpdateGutter(); // screencols has to be the text width, the gutter grows with the line count
	erow *row = &E.row[E.cy];
	if (E.cx != row->size) return 0; // only wrapping when typing at the end of a line, mid-line edits are left alone

	int rx = editorRowCxToRx(row, E.cx);
	int w = (c == '\t') ? SLIM_TAB_STOP - (rx % SLIM_TAB_STOP) : 1; // a real tab is wider than 1 col
	int lim = E.screencols - 1; // last col stays free for the cursor, else the screen scrolls sideways
	int wc = getOpt(O_WRAP_COL); // rc file can pick a column instead (80 and so on)
	if (wc > 0 && wc < lim) lim = wc;
	if (rx + w <= lim) return 0; // still fits

	int lead = 0; // indent isnt a place to break
	while (lead < row->size && (row->chars[lead] == ' ' || row->chars[lead] == '\t')) lead++;
	if (E.cx <= lead) return 0; // line is just indent, nothing to wrap

	if (c == ' ' || c == '\t') { // space right on the edge, just start the next line, no trailing space left behind
		wrapNewline();
		return 1;
	}

	int k = E.cx - 1;
	while (k >= lead && row->chars[k] != ' ' && row->chars[k] != '\t') k--; // hunting the last space before the cursor so a word never gets cut in half
	if (k >= lead) { // found one, the word after it hops down to the next line
		E.cx = k + 1;
		wrapNewline();
		erow *prev = &E.row[E.cy - 1]; // row pointer from before is dead (realloc), grabbing the old line again
		while (prev->size > 0 && (prev->chars[prev->size - 1] == ' ' || prev->chars[prev->size - 1] == '\t')) editorRowDelChar(prev, prev->size - 1); // trimming the dangling space
		E.cx = E.row[E.cy].size; // cursor back to the end of the word
	} else wrapNewline(); // one giant word with no spaces, no choice but cutting it here
	return 0;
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

void editorSoftBackspace() { // eats the extra spaces first so backspace inside an indent removes a whole tab's worth, editorDelChar() kills the last one
	if (!soft_tabs || E.cy >= E.numrows || E.cx == 0) return;
	erow *row = &E.row[E.cy];
	for (int j = 0; j < E.cx; j++) if (row->chars[j] != ' ') return; // only when everything left of the cursor is spaces
	int extra = (E.cx - 1) % SLIM_INDENT_WIDTH; // how far past the prev indent stop we are (minus the 1 editorDelChar() takes)
	while (extra--) {
		editorRowDelChar(row, E.cx - 1);
		E.cx--;
	}
}

void editorInsertTab() { // Tab key, spaces up to the next stop (or a real \t if soft tabs are off)
	if (!soft_tabs) {
		editorInsertChar('\t');
		return;
	}
	int rx = (E.cy < E.numrows) ? editorRowCxToRx(&E.row[E.cy], E.cx) : 0;
	int n = SLIM_INDENT_WIDTH - (rx % SLIM_INDENT_WIDTH); // so it lines up with the stops even if we're mid-line
	while (n--) editorInsertChar(' ');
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
static char *find_q = NULL; // the query while the search prompt is open, NULL otherwise
static int find_qlen = 0;
static int find_cur_row = -1, find_cur_rx = -1; // the match we're sitting on (render col), -1 = none
static char find_status[48] = ""; // "match 2/13 | " for the status bar

static int findRowNext(erow *row, int lim, int incl) { // first match in a row at rx > lim (>= if incl), -1 if none. always scans from col 0 so counting & jumping agree
	for (char *p = strstr(row->render, find_q); p; p = strstr(p + find_qlen, find_q)) {
		int rx = (int)(p - row->render);
		if (incl ? rx >= lim : rx > lim) return rx;
	}
	return -1;
}

static int findRowPrev(erow *row, int lim) { // last match in a row at rx < lim, -1 if none
	int last = -1;
	for (char *p = strstr(row->render, find_q); p; p = strstr(p + find_qlen, find_q)) {
		int rx = (int)(p - row->render);
		if (rx >= lim) break;
		last = rx;
	}
	return last;
}

static int findStep(int dir, int row, int rx, int incl, int *orow, int *orx) { // next / prev match from (row, rx), wraps around the file
	int r;
	if (dir > 0) {
		if ((r = findRowNext(&E.row[row], rx, incl)) >= 0) { *orow = row; *orx = r; return 1; }
		for (int i = 1; i <= E.numrows; i++) { // last lap lands on the start row again, picks up whatever was left of it
			int rr = (row + i) % E.numrows;
			if ((r = findRowNext(&E.row[rr], -1, 1)) >= 0) { *orow = rr; *orx = r; return 1; }
		}
	} else {
		if ((r = findRowPrev(&E.row[row], rx)) >= 0) { *orow = row; *orx = r; return 1; }
		for (int i = 1; i <= E.numrows; i++) {
			int rr = ((row - i) % E.numrows + E.numrows) % E.numrows;
			if ((r = findRowPrev(&E.row[rr], 1 << 30)) >= 0) { *orow = rr; *orx = r; return 1; }
		}
	}
	return 0;
}

void editorFindCallback(char *query, int key) {
	static int start_row = -1, start_rx = 0; // where the cursor was when the search began, typing finds the first match from there

	if (key == '\r' || key == '\x1b') { // done, highlights & the count go away
		free(find_q);
		find_q = NULL;
		find_cur_row = -1;
		find_status[0] = '\0';
		start_row = -1;
		return;
	}

	free(find_q);
	find_q = NULL;
	if (!*query || E.numrows == 0) { // nothing to look for yet
		find_cur_row = -1;
		find_status[0] = '\0';
		return;
	}
	find_q = strdup(query);
	find_qlen = (int)strlen(query);

	if (start_row < 0) {
		start_row = (E.cy < E.numrows) ? E.cy : E.numrows - 1;
		start_rx = (E.cy < E.numrows) ? editorRowCxToRx(&E.row[E.cy], E.cx) : 0;
	}

	int dir = 0;
	if (key == ARROW_RIGHT || key == ARROW_DOWN) dir = 1;
	else if (key == ARROW_LEFT || key == ARROW_UP) dir = -1;

	int row, rx, found;
	if (dir && find_cur_row >= 0) found = findStep(dir, find_cur_row, find_cur_rx, 0, &row, &rx);
	else found = findStep(1, start_row, start_rx, 1, &row, &rx); // typing / backspacing: first match from where we started

	if (found) {
		find_cur_row = row;
		find_cur_rx = rx;
		E.cy = row;
		E.cx = editorRowRxToCx(&E.row[row], rx);
		E.rowoff = E.numrows; // forces the scroll to put the match on screen
		if (rx + find_qlen > E.coloff + E.screencols) E.coloff = rx + find_qlen - E.screencols; // whole word visible, not just its first letter
	} else find_cur_row = -1;

	int total = 0, idx = 0; // every match in the file, and which one we're on
	for (int r = 0; r < E.numrows; r++) {
		for (char *p = strstr(E.row[r].render, find_q); p; p = strstr(p + find_qlen, find_q)) {
			total++;
			int prx = (int)(p - E.row[r].render);
			if (find_cur_row >= 0 && (r < find_cur_row || (r == find_cur_row && prx <= find_cur_rx))) idx++;
		}
	}
	if (total) snprintf(find_status, sizeof(find_status), "match %d/%d | ", idx, total);
	else snprintf(find_status, sizeof(find_status), "no match | ");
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
	int dry;            // measuring only, nothing gets drawn (table cell widths)
	int limit;          // drop chars past this column, 0 = no limit (keeps a table cell inside its box)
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
	if (!m->dry && mdVisible(m)) abAppend(m->out, s, len);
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
	if (m->limit && m->col >= m->limit) return; // table cell is full, the rest gets clipped instead of wrecking the row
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

static int mdMeasure(mdctx *m, const char *s) { // how many columns mdInline() takes for this text, dry run (so it can never disagree with the real drawing)
	int col = m->col, width = m->width, dry = m->dry, limit = m->limit;
	const char *base = m->base;
	m->dry = 1; m->width = 1 << 20; m->limit = 0; m->col = 0; // huge width so nothing wraps in here
	mdInline(m, s);
	int w = m->col;
	m->col = col; m->width = width; m->dry = dry; m->limit = limit; m->base = base;
	return w;
}

// k-th line of a table cell wrapped to w columns. breaks at spaces (not inside `code`), hard cuts a word thats too long. returns 0 when there is no k-th line
static int mdCellLine(const char *cell, int w, int k, int *off, int *len) {
	const char *ls = cell; // start of the current line
	if (w < 1) w = 1;
	for (int line = 0; ; line++) {
		int vis = 0, incode = 0;
		const char *p = ls, *bp = NULL; // bp = last space we could break at
		while (*p) {
			int adv, v = 1;
			if (*p == '\\' && p[1] && ispunct((unsigned char)p[1])) adv = 2;
			else if (*p == '`') {
				if (incode) { incode = 0; adv = 1; v = 0; }
				else if (strchr(p + 1, '`')) { incode = 1; adv = 1; v = 0; }
				else adv = 1;
			} else if (!incode && (!strncmp(p, "**", 2) || !strncmp(p, "__", 2) || !strncmp(p, "~~", 2))) { adv = 2; v = 0; }
			else adv = mdCharLen(p);
			if (vis + v > w) break;
			if (*p == ' ' && !incode) bp = p;
			vis += v;
			p += adv;
		}
		const char *cut = p, *next = p;
		if (*p) { // didnt fit
			if (*p == ' ' && !incode) { cut = p; next = p + 1; }
			else if (bp && bp > ls) { cut = bp; next = bp + 1; }
			else if (p == ls) { cut = next = p + mdCharLen(p); } // cant even fit one char, still has to move forward
			while (*next == ' ') next++;
		}
		if (line == k) { *off = (int)(ls - cell); *len = (int)(cut - ls); return 1; }
		if (!*p) return 0; // that was the last line
		ls = next;
		if (!*ls) return 0; // nothing but trailing spaces left
	}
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
			int w = mdMeasure(m, cells[c]);
			if (w > colw[c]) colw[c] = w;
		}
	}

	int total = 3 * ncols + 1; // each column is "│ " + text + " ", plus the last │
	for (int c = 0; c < ncols; c++) total += colw[c];
	while (total > m->width) { // table wider than the screen: the widest column gives up a column at a time, its text wraps inside the cell
		int widest = 0;
		for (int c = 1; c < ncols; c++) if (colw[c] > colw[widest]) widest = c;
		if (colw[widest] <= 3) break;
		colw[widest]--;
		total--;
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

		int height = 1; // a row is as tall as its most wrapped cell
		for (int c = 0; c < n; c++) {
			int off, len, lines = 0;
			while (mdCellLine(cells[c], colw[c], lines, &off, &len)) lines++;
			if (lines > height) height = lines;
		}

		for (int ln = 0; ln < height; ln++) {
			for (int c = 0; c < ncols; c++) {
				mdStr(m, "\x1b[0m\x1b[90m");
				mdText(m, "│ ");
				m->base = (r == start) ? "\x1b[1;38;5;75m" : "";
				int before = m->col, off, len;
				if (c < n && mdCellLine(cells[c], colw[c], ln, &off, &len)) {
					char chunk[256];
					memcpy(chunk, cells[c] + off, len);
					chunk[len] = '\0';
					m->limit = before + colw[c]; // whatever sticks out of the cell gets clipped
					mdInline(m, chunk);
					m->limit = 0;
				}
				mdStr(m, "\x1b[0m");
				for (int k = m->col - before; k < colw[c]; k++) mdChar(m, " ", 1); // padding, counted from the cell start so it always ends
				mdChar(m, " ", 1);
			}
			mdStr(m, "\x1b[90m");
			mdText(m, "│");
			mdEndLine(m);
		}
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
	mdctx m = { ab, 0, 0, E.screencols, 0, "", 0, 0, 0 };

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

/*** selection & clipboard ***/
static int sel_on = 0, sel_marking = 0; // selecting?, started with Ctrl-b (so plain arrows keep extending it instead of dropping it)
static int sel_ax = 0, sel_ay = 0; // where the selection started, the other end is always the cursor
static int sel_cache_row = -2, sel_r0 = 0, sel_r1 = 0; // selected render cols of one row, so drawing doesnt redo the math per char
static char *clip = NULL; // our own clipboard, osc52 copies it to the system one too
static size_t cliplen = 0;

static int selRange(int *sx, int *sy, int *ex, int *ey) { // sorted + clamped ends of the selection, 0 if theres nothing selected
	if (!sel_on || E.numrows == 0) return 0;
	int ax = sel_ax, ay = sel_ay, bx = E.cx, by = E.cy;
	if (ay > by || (ay == by && ax > bx)) { int t = ax; ax = bx; bx = t; t = ay; ay = by; by = t; }
	if (ay >= E.numrows) { ay = E.numrows - 1; ax = E.row[ay].size; } // cursor can sit on the phantom line after the last one
	if (by >= E.numrows) { by = E.numrows - 1; bx = E.row[by].size; }
	if (ax > E.row[ay].size) ax = E.row[ay].size;
	if (bx > E.row[by].size) bx = E.row[by].size;
	if (ay == by && ax == bx) return 0;
	*sx = ax; *sy = ay; *ex = bx; *ey = by;
	return 1;
}

static int selActive() {
	int a, b, c, d;
	return selRange(&a, &b, &c, &d);
}

static int selCell(int filerow, int rx) { // is this render column of this row selected?
	if (!sel_on) return 0;
	if (filerow != sel_cache_row) {
		int sx, sy, ex, ey;
		sel_cache_row = filerow;
		sel_r0 = sel_r1 = 0;
		if (selRange(&sx, &sy, &ex, &ey) && filerow >= sy && filerow <= ey) {
			erow *row = &E.row[filerow];
			sel_r0 = editorRowCxToRx(row, filerow == sy ? sx : 0);
			sel_r1 = editorRowCxToRx(row, filerow == ey ? ex : row->size);
		}
	}
	return rx >= sel_r0 && rx < sel_r1;
}

static void selEmit(abuf *ab, int on) { // background on/off (the fg syntax colors keep working on top)
	if (on) {
		char buf[24];
		int n = snprintf(buf, sizeof(buf), "\x1b[48;5;%dm", cfg_select_color);
		abAppend(ab, buf, n);
	} else abAppend(ab, "\x1b[49m", 5);
}

static char *selGet(size_t *len) { // selected text as one string, rows joined with \n
	int sx, sy, ex, ey;
	if (!selRange(&sx, &sy, &ex, &ey)) return NULL;
	size_t total = 0;
	for (int y = sy; y <= ey; y++) {
		int a = (y == sy) ? sx : 0, b = (y == ey) ? ex : E.row[y].size;
		total += (b - a) + (y < ey);
	}
	char *buf = malloc(total + 1), *p = buf;
	for (int y = sy; y <= ey; y++) {
		int a = (y == sy) ? sx : 0, b = (y == ey) ? ex : E.row[y].size;
		memcpy(p, &E.row[y].chars[a], b - a);
		p += b - a;
		if (y < ey) *p++ = '\n';
	}
	*p = '\0';
	*len = total;
	return buf;
}

static void selDelete() { // removes the selected text, cursor lands where it started
	int sx, sy, ex, ey;
	if (!selRange(&sx, &sy, &ex, &ey)) { sel_on = sel_marking = 0; return; }
	if (sy == ey) {
		erow *r = &E.row[sy];
		memmove(&r->chars[sx], &r->chars[ex], r->size - ex + 1);
		r->size -= ex - sx;
		editorUpdateRow(r);
		E.dirty++;
	} else { // cut the first row at sx, glue the tail of the last row on, then drop the rows in between (+ the last one)
		erow *first = &E.row[sy], *last = &E.row[ey];
		first->size = sx;
		first->chars[sx] = '\0';
		editorRowAppendString(first, last->chars + ex, last->size - ex);
		for (int k = ey - sy; k > 0; k--) editorDelRow(sy + 1);
		if (sy + 1 < E.numrows) editorUpdateSyntax(&E.row[sy + 1]); // comment state of whatever follows might have changed
	}
	E.cx = sx;
	E.cy = sy;
	sel_on = sel_marking = 0;
}

static void editorInsertText(const char *s, size_t len) { // raw insert (paste), no autoindent / hard wrap / tab conversion
	if (E.cy == E.numrows) editorInsertRow(E.numrows, "", 0);
	size_t i = 0;
	while (i < len) {
		size_t j = i;
		while (j < len && s[j] != '\n') j++;
		if (j > i) { // a run of text with no newline in it goes in as one chunk
			erow *row = &E.row[E.cy];
			size_t n = j - i;
			row->chars = realloc(row->chars, row->size + n + 1);
			memmove(&row->chars[E.cx + n], &row->chars[E.cx], row->size - E.cx + 1);
			memcpy(&row->chars[E.cx], s + i, n);
			row->size += n;
			E.cx += n;
			editorUpdateRow(row);
			E.dirty++;
		}
		if (j < len) {
			raw_insert = 1;
			editorInsertNewline();
			raw_insert = 0;
		}
		i = j + 1;
	}
}

static void clipToTerminal() { // osc 52: <esc>]52;c;base64<bel> asks the terminal to put it in the system clipboard (works over ssh too, if the terminal allows it)
	static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	char *o = malloc(4 * ((cliplen + 2) / 3) + 16), *p = o;
	p += sprintf(p, "\x1b]52;c;");
	for (size_t i = 0; i < cliplen; i += 3) {
		unsigned int v = (unsigned char)clip[i] << 16;
		if (i + 1 < cliplen) v |= (unsigned char)clip[i + 1] << 8;
		if (i + 2 < cliplen) v |= (unsigned char)clip[i + 2];
		*p++ = tbl[(v >> 18) & 63];
		*p++ = tbl[(v >> 12) & 63];
		*p++ = (i + 1 < cliplen) ? tbl[(v >> 6) & 63] : '=';
		*p++ = (i + 2 < cliplen) ? tbl[v & 63] : '=';
	}
	*p++ = '\x07';
	if (write(STDOUT_FILENO, o, p - o) < 0) {}
	free(o);
}

static int editorCopy() { // returns 1 if something got copied
	size_t len;
	char *t = selGet(&len);
	if (!t) {
		editorSetStatusMessage("Nothing selected (Shift+arrows or Ctrl-b, then Ctrl-c)");
		return 0;
	}
	free(clip);
	clip = t;
	cliplen = len;
	if (cfg_osc52) clipToTerminal();
	editorSetStatusMessage("Copied %zu bytes", len);
	return 1;
}

/*** search highlight ***/
static unsigned char *find_mask = NULL; // per render col of one row: 0 nothing, 1 a match, 2 the match we're on
static int find_mask_cap = 0, find_mask_row = -2;

static int findCell(int filerow, int rx) {
	if (!find_q) return 0;
	erow *row = &E.row[filerow];
	if (filerow != find_mask_row) { // mark every match of this row once, drawing then just looks cells up
		if (row->rsize + 1 > find_mask_cap) {
			find_mask_cap = row->rsize + 64;
			find_mask = realloc(find_mask, find_mask_cap);
		}
		memset(find_mask, 0, find_mask_cap);
		for (char *p = strstr(row->render, find_q); p; p = strstr(p + find_qlen, find_q)) {
			int at = (int)(p - row->render);
			memset(find_mask + at, (filerow == find_cur_row && at == find_cur_rx) ? 2 : 1, find_qlen);
		}
		find_mask_row = filerow;
	}
	return rx < row->rsize ? find_mask[rx] : 0;
}

// background tints, one hue per syntax class so a match inside a comment doesnt look like one on a keyword. { all matches, the one we're on }
static const unsigned char find_tint[6][2][3] = {
	{ { 68, 74, 90 }, { 82, 90, 108 } },   // plain text: slate
	{ { 62, 30, 84 }, { 104, 48, 140 } },  // strings: purple
	{ { 20, 62, 68 }, { 26, 84, 92 } },    // comments: teal
	{ { 80, 30, 34 }, { 112, 36, 44 } },   // numbers: red
	{ { 70, 60, 18 }, { 112, 94, 22 } },   // keyword1: gold
	{ { 24, 64, 34 }, { 34, 108, 52 } }    // keyword2: green
};

#define BG_SEL 1 // bg states: 0 none, 1 selection, 2.. = 2 + class * 2 + (1 if its the current match)

static int cellBg(int filerow, int rx, int hl) { // which background this cell gets (selection beats search)
	if (selCell(filerow, rx)) return BG_SEL;
	int m = findCell(filerow, rx);
	if (!m) return 0;
	int cls = 0;
	switch (hl) {
		case HL_STRING: cls = 1; break;
		case HL_COMMENT: case HL_MLCOMMENT: cls = 2; break;
		case HL_NUMBER: cls = 3; break;
		case HL_KEYWORD1: cls = 4; break;
		case HL_KEYWORD2: cls = 5; break;
	}
	return 2 + cls * 2 + (m == 2);
}

static void bgEmit(abuf *ab, int bg) {
	if (bg == 0) { abAppend(ab, "\x1b[49m", 5); return; }
	if (bg == BG_SEL) { selEmit(ab, 1); return; }
	const unsigned char *t = find_tint[(bg - 2) / 2][(bg - 2) % 2];
	char buf[32];
	int n = snprintf(buf, sizeof(buf), "\x1b[48;2;%d;%d;%dm", t[0], t[1], t[2]);
	abAppend(ab, buf, n);
}

/*** soft wrap ***/
int editorRowSegs(erow *row) { // how many screen rows a line takes when wrapped (chunks of screencols)
	int segs = (row->rsize + E.screencols - 1) / E.screencols;
	return segs ? segs : 1; // empty line still takes 1
}

void editorScrollWrapped() { // editorScroll() but counting in screen rows, no sideways scrolling in here
	int cols = E.screencols;
	E.rx = 0;
	if (E.cy < E.numrows) E.rx = editorRowCxToRx(&E.row[E.cy], E.cx);
	E.coloff = 0;

	if (E.cy < E.rowoff) { E.rowoff = E.cy; wrap_segoff = 0; }
	int cseg = E.rx / cols; // which chunk of its line the cursor sits in

	int vrow = cseg; // cursors screen row = all the chunks of the lines above it (from rowoff) + its own chunk
	for (int r = E.rowoff; r < E.cy && r < E.numrows; r++) vrow += editorRowSegs(&E.row[r]);
	vrow -= wrap_segoff; // top line might only be half shown
	while (vrow >= E.screenrows && E.rowoff < E.cy) { // cursor fell off the bottom, push the top line out
		vrow -= editorRowSegs(&E.row[E.rowoff]) - wrap_segoff;
		wrap_segoff = 0;
		E.rowoff++;
	}

	if (E.rowoff == E.cy) { // cursor line is the top line, a line taller than the screen has to scroll inside itself
		if (cseg < wrap_segoff) wrap_segoff = cseg;
		if (cseg >= wrap_segoff + E.screenrows) wrap_segoff = cseg - E.screenrows + 1;
		vrow = cseg - wrap_segoff;
	}

	wrap_crow = vrow;
	wrap_ccol = E.rx % cols;
}

void editorDrawSegment(abuf *ab, erow *row, int filerow, int start, int maxlen) { // same loop as the one in editorDrawRows() but for one chunk of a line
	int len = row->rsize - start;
	if (len < 0) len = 0;
	if (len > maxlen) len = maxlen;
	char *c = row->render + start;
	unsigned char *hl = row->hl + start;
	int curr_color = -1;
	int in_sel = 0;
	for (int j = 0; j < len; j++) {
		int want = cellBg(filerow, start + j, hl[j]);
		if (j > 0 && iscntrl(c[j - 1])) in_sel = 0; // the ^X symbols reset every attribute, so the background has to be re-asserted after them
		if (want != in_sel) { bgEmit(ab, want); in_sel = want; }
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
	if (in_sel) bgEmit(ab, 0);
	abAppend(ab, "\x1b[39m", 5);
}

void editorDrawRowsWrapped(abuf *ab) { // editorDrawRows() but long lines carry on to the next screen row
	int cols = E.screencols;
	int screenrow = 0;
	int filerow = E.rowoff;
	int seg = wrap_segoff; // only the top line can start midway

	while (screenrow < E.screenrows) {
		if (filerow >= E.numrows) { // past the file, tildes like always (no welcome msg in here tho)
			abAppend(ab, TILDE_COLOR "~" COLOR_RESET, strlen(TILDE_COLOR "~" COLOR_RESET));
			abAppend(ab, "\x1b[K", 3);
			abAppend(ab, "\r\n", 2);
			screenrow++;
			continue;
		}
		erow *row = &E.row[filerow];
		int segs = editorRowSegs(row);
		if (filerow == E.cy && E.rx / cols + 1 > segs) segs = E.rx / cols + 1; // cursor parked just past a full line needs its own empty row
		for (; seg < segs && screenrow < E.screenrows; seg++, screenrow++) {
			editorDrawSegment(ab, row, filerow, seg * cols, cols);
			abAppend(ab, "\x1b[K", 3);
			abAppend(ab, "\r\n", 2);
		}
		if (seg >= segs) { seg = 0; filerow++; } // else the screen ran out mid-line
	}
}

void editorWrapCursor(abuf *ab) { // the normal cursor pos assumes sideways scrolling, this overrides it with the wrapped spot
	char buf[32];
	snprintf(buf, sizeof(buf), "\x1b[%d;%dH", wrap_crow + 1, wrap_ccol + 1 + gutter); // + the line number column
	abAppend(ab, buf, strlen(buf));
}

/*** output ***/
void editorScroll() {
	if (wrap_mode == WRAP_SOFT) { editorScrollWrapped(); return; } // soft wrap does its own scrolling
	E.rx = 0;
	if (E.cy < E.numrows) E.rx = editorRowCxToRx(&E.row[E.cy], E.cx); // setting E.rx to its proper val

	if (E.cy < E.rowoff) E.rowoff = E.cy; // checks if the cursor is above the visible window
	if (E.cy >= E.rowoff + E.screenrows) E.rowoff = E.cy - E.screenrows + 1; // checks if the cursor is past the bottom visible window
	if (E.rx < E.coloff) E.coloff = E.rx;
	if (E.rx >= E.coloff + E.screencols) E.coloff = E.rx - E.screencols + 1;
}

void editorDrawRows(abuf *ab) { // drawing a column of tildes like vim
	if (wrap_mode == WRAP_SOFT) { editorDrawRowsWrapped(ab); return; } // soft wrap has its own drawing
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
			int in_sel = 0;
			for (int j = 0; j < len; j++) {
				int want = cellBg(filerow, E.coloff + j, hl[j]);
				if (j > 0 && iscntrl(c[j - 1])) in_sel = 0; // the ^X symbols reset every attribute, so the background has to be re-asserted after them
				if (want != in_sel) { bgEmit(ab, want); in_sel = want; }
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
			if (in_sel) bgEmit(ab, 0);
			abAppend(ab, "\x1b[39m", 5);
		}					
		abAppend(ab, "\x1b[K", 3); //  K - erase in line default 0: erases right of the cursor line, 1: erases left of the cursor line, 2: erases the whole line
		abAppend(ab, "\r\n", 2); 
	}
}	

void editorDrawRowsNumbered(abuf *ab) { // runs the normal row drawing into a scratch buffer, then glues the line number column onto each row
	if (!gutter) { editorDrawRows(ab); return; }
	abuf tmp = ABUF_INIT;
	editorDrawRows(&tmp);
	if (!tmp.b) return;

	int *map = malloc(sizeof(int) * (E.screenrows + 1)); // screen row -> the file row that STARTS there (-1 = blank gutter, tildes & wrapped continuations)
	if (wrap_mode == WRAP_SOFT) { // same walk editorDrawRowsWrapped() does
		int cols = E.screencols, filerow = E.rowoff, seg = wrap_segoff, sr = 0;
		while (sr < E.screenrows) {
			if (filerow >= E.numrows) { map[sr++] = -1; continue; }
			int segs = editorRowSegs(&E.row[filerow]);
			if (filerow == E.cy && E.rx / cols + 1 > segs) segs = E.rx / cols + 1;
			for (; seg < segs && sr < E.screenrows; seg++, sr++) map[sr] = (seg == 0) ? filerow : -1;
			if (seg >= segs) { seg = 0; filerow++; }
		}
	} else for (int r = 0; r < E.screenrows; r++) map[r] = (E.rowoff + r < E.numrows) ? E.rowoff + r : -1;

	char *p = tmp.b, *end = tmp.b + tmp.len;
	for (int r = 0; r < E.screenrows && p < end; r++) {
		char buf[64];
		int n;
		if (map[r] >= 0) {
			int iscur = (map[r] == E.cy);
			int num = (cfg_linenums == 2 && !iscur) ? abs(map[r] - E.cy) : map[r] + 1; // relative mode keeps the real number on the cursor line
			n = snprintf(buf, sizeof(buf), "\x1b[38;5;%dm%*d \x1b[0m", iscur ? cfg_curline_color : cfg_linenum_color, gutter - 1, num);
		} else n = snprintf(buf, sizeof(buf), "%*s", gutter, "");
		abAppend(ab, buf, n);
		char *nl = memchr(p, '\n', end - p); // every row ends with \r\n
		size_t chunk = nl ? (size_t)(nl - p) + 1 : (size_t)(end - p);
		abAppend(ab, p, chunk);
		p += chunk;
	}
	free(map);
	abFree(&tmp);
}

void editorDrawStatusBar(struct abuf *ab) { // status bar at the bottom
	abAppend(ab, "\x1b[7m", 4); // switch to inverted colors. m - select graphic rendition (1 - bold, 4 - underscore, 5 - blink, 7 - inverted colors, default 0 - clears all attributes)
	
	char status[80], rstatus[80];
	int len = snprintf(status, sizeof(status), "%.20s - %d lines %s", E.filename ? E.filename : "[No Name]", E.numrows, E.dirty ? "(modified)" : " ");
	int rlen = snprintf(rstatus, sizeof(rstatus), "%s%s%s | %d/%d", find_status, mdIsMarkdown() ? (md_on ? "Ctrl-p = edit | " : "Ctrl-p = preview | ") : "", md_on? "preview" : E.syntax ? E.syntax->filetype : "no ft", E.cy + 1, E.numrows);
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
	editorUpdateGutter(); // line number column eats into screencols
	sel_cache_row = -2; // selection math is cached per row, new frame = fresh cache
	find_mask_row = -2; // same for the search matches
	if (!md_on) editorScroll();

	abuf ab = ABUF_INIT;

	abAppend(&ab, "\x1b[?25l", 6); // ?25 - hiding cursor before refreshing the screen (to stop the flicker effect) 		
	// abAppend(&ab, "\x1b[2J", 4); opting to clear each line as we redraw them
        abAppend(&ab, "\x1b[H", 3);		
	
	if (md_on) { E.screencols = term_cols; mdDrawRows(&ab); } // preview mode draws the formatted markdown (full width, no gutter in there)
	else editorDrawRowsNumbered(&ab);
	E.screencols = term_cols; // status bar & message bar span the whole terminal
	editorDrawStatusBar(&ab);
	editorDrawBar(&ab);
	E.screencols = term_cols - gutter; // back to the text width for scrolling & hard wrap

	if (!md_on) { // no cursor in preview since we cant type there
		char buf[32];
		snprintf(buf, sizeof(buf), "\x1b[%d;%dH", (E.cy - E.rowoff) + 1, (E.rx - E.coloff) + 1 + gutter); // terminal uses 1-based indexing hence + 1
		abAppend(&ab, buf, strlen(buf));
		abAppend(&ab, "\x1b[?25h", 6); // h - set mode, l - reset mode
	}
	if (!md_on && wrap_mode == WRAP_SOFT) editorWrapCursor(&ab); // later pos wins, so this beats the one above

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

void editorSelectMove(int c) { // shift+arrows: anchor where the cursor was, then just move it
	if (!sel_on) { sel_on = 1; sel_ax = E.cx; sel_ay = E.cy; }
	switch (c) {
		case SEL_LEFT: editorMoveCursor(ARROW_LEFT); break;
		case SEL_RIGHT: editorMoveCursor(ARROW_RIGHT); break;
		case SEL_UP: editorMoveCursor(ARROW_UP); break;
		case SEL_DOWN: editorMoveCursor(ARROW_DOWN); break;
		case SEL_HOME: E.cx = 0; break;
		case SEL_END: if (E.cy < E.numrows) E.cx = E.row[E.cy].size; break;
	}
}

int editorSelectPre(int c) { // runs before every key, returns 1 if the key got used up here
	if (c == '\x1b') { sel_on = sel_marking = 0; return 0; }
	if (c == CTRL_KEY('f')) { sel_on = sel_marking = 0; return 0; } // search jumps the cursor around, selection would stretch with it
	if (c >= ARROW_LEFT && c <= END_KEY) { // plain movement drops the selection (unless Ctrl-b mark mode)
		if (!sel_marking) sel_on = 0;
		return 0;
	}
	if (!sel_on) return 0;
	if (c == BACKSPACE || c == CTRL_KEY('h') || c == DEL_KEY) { // nukes the selection and thats it
		if (selActive()) { selDelete(); return 1; }
		sel_on = sel_marking = 0;
		return 0;
	}
	if (c == '\r' || c == '\t' || c < 0 || (c >= 32 && c < 127)) { // typing replaces the selection
		if (selActive()) selDelete();
		else sel_on = sel_marking = 0;
	}
	return 0;
}

void editorProcessKeypress() { // mapping keypresses to editor operations
	static int quit_times = -1; // real value comes from the rc file so it cant be a static initializer
	if (quit_times < 0) quit_times = SLIM_QUIT_TIMES;

	int c = editorReadKey();
	if (mdHandleKey(c)) return;
	if (c >= SEL_LEFT && c <= SEL_END) { editorSelectMove(c); quit_times = SLIM_QUIT_TIMES; return; }
	if (editorSelectPre(c)) { quit_times = SLIM_QUIT_TIMES; return; }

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
			if (c != DEL_KEY) editorSoftBackspace(); // inside an indent this eats the extra spaces first (del key stays 1 char)
			if (c == DEL_KEY) editorMoveCursor(ARROW_RIGHT);
			editorDelChar();
			break;
		case ARROW_UP:
		case ARROW_DOWN:
		case ARROW_LEFT:
		case ARROW_RIGHT:
			editorMoveCursor(c);
			break;
		case '\t': // Tab key (same byte as Ctrl-i)
			editorInsertTab();
			break;
		case CTRL_KEY('t'): // soft tabs <-> real tabs
			opt_sess.v[O_SOFT_TABS] = !soft_tabs;
			editorSetStatusMessage("Tab key: %s", soft_tabs ? "spaces" : "real tabs");
			break;
		case CTRL_KEY('o'): // handy to turn off when pasting or you get a staircase
			opt_sess.v[O_AUTO_INDENT] = !auto_indent;
			editorSetStatusMessage("Auto indent: %s", auto_indent ? "on" : "off");
			break;
		case CTRL_KEY('w'): // off -> soft -> hard -> off
			opt_sess.v[O_WRAP] = (wrap_mode + 1) % 3;
			wrap_segoff = 0;
			editorSetStatusMessage("Wrap: %s", wrap_mode == WRAP_SOFT ? "soft" : wrap_mode == WRAP_HARD ? "hard" : "off");
			break;
		case CTRL_KEY('c'): // copy
			editorCopy();
			break;
		case CTRL_KEY('x'): // cut
			if (editorCopy()) selDelete();
			break;
		case CTRL_KEY('v'): // paste (our own clipboard, Ctrl-Shift-V from the terminal also works)
			if (!clip) { editorSetStatusMessage("Clipboard is empty"); break; }
			if (selActive()) selDelete();
			sel_on = sel_marking = 0;
			editorInsertText(clip, cliplen);
			editorSetStatusMessage("Pasted %zu bytes", cliplen);
			break;
		case CTRL_KEY('a'): // select all
			if (E.numrows) {
				sel_on = 1; sel_ax = 0; sel_ay = 0;
				E.cy = E.numrows - 1;
				E.cx = E.row[E.cy].size;
			}
			break;
		case CTRL_KEY('b'): // mark mode for terminals that eat shift+arrows
			if (sel_marking) { sel_on = sel_marking = 0; editorSetStatusMessage("Mark cleared"); }
			else {
				sel_on = sel_marking = 1; sel_ax = E.cx; sel_ay = E.cy;
				editorSetStatusMessage("Mark set | arrows extend | Ctrl-c copy | Ctrl-x cut | Esc cancels");
			}
			break;
		case CTRL_KEY('n'): // line numbers off -> on -> relative
			cfg_linenums = (cfg_linenums + 1) % 3;
			editorSetStatusMessage("Line numbers: %s", cfg_linenums == 2 ? "relative" : cfg_linenums ? "on" : "off");
			break;
		case PASTE_START: { // terminal pasted something (Ctrl-Shift-V), swallow it up to the end marker and drop it in raw
			size_t cap = 256, len = 0;
			int prev = 0;
			char *pb = malloc(cap);
			while (1) {
				int k = editorReadKey();
				if (k == PASTE_END) break;
				if (k >= 1000 || k == '\x1b' || k == 0) continue; // stray escape sequences inside the paste
				if (k == '\n' && prev == '\r') { prev = k; continue; } // crlf, only keep one newline
				prev = k;
				if (k == '\r') k = '\n';
				if (len + 1 >= cap) { cap *= 2; pb = realloc(pb, cap); }
				pb[len++] = (char)k;
			}
			if (selActive()) selDelete();
			sel_on = sel_marking = 0;
			editorInsertText(pb, len);
			free(pb);
			editorSetStatusMessage("Pasted %zu bytes", len);
			break;
		}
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
	cfgLoadAll(); // rc file first, tab stop & co have to be known before the file gets read in
	enableRawDawg();
	if (write(STDOUT_FILENO, "\x1b[?2004h", 8) < 0) {} // bracketed paste on, so a terminal paste arrives as one block instead of fake keypresses
	atexit(disableBracketedPaste);
	initEditor();
	if (argc >= 2) editorOpen(argv[1]); // if user passed a filename as cmd line arg, we check it like this and pass it the filename. no arg - blank file
		
	editorSetStatusMessage("HELP: Ctrl-s = Save | Ctrl-q = Quit | Ctrl-f = Find%s", mdIsMarkdown() ? " | Ctrl-p = Preview" : "");

	if (cfg_err[0]) editorSetStatusMessage("%s", cfg_err); // rc file complained, matters more than the help line

	while (1) {
		editorRefreshScreen();
		editorProcessKeypress();
	}

	return 0;
}
