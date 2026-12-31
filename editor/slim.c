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
#include <signal.h>
#include <locale.h>
#include <langinfo.h>
#include <wchar.h>
#include <limits.h>
#include <poll.h>
#include <wctype.h>
#include <sys/wait.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/xattr.h>
#endif

// our own malloc. `zalloc = off` in slimrc hands it back to glibc
#define ZALLOC_RC_VAR "SLIMRC"
#define ZALLOC_RC ".slimrc"
#define ZALLOC_RC_LOCAL
#include "../allocator/zalloc.c"

/*** defines ***/
#define CTRL_KEY(k) ((k) & 0x1f) // strips upper 3 bits of char to 0 (emulating what Ctrl + wtv does)
#define SLIM_VERSION "1.1.2"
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
	KEY_UTF8 = 3000, // a non ascii character, its bytes are in key_text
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

/*** buffer ***/
// the text of one file, as raw bytes. positions are byte offsets, lines are split on \n
typedef struct textbuf textbuf;

typedef struct bline {
	char *s;
	int len;
} bline;

struct textbuf {
	bline *line;
	int n, cap;
	size_t size;
	int open;
	size_t *off;
	int off_valid;
};

static void *bufMem(void *p, size_t n) {
	p = realloc(p, n ? n : 1);
	if (!p) {
		fprintf(stderr, "slim: out of memory\r\n");
		exit(1);
	}
	return p;
}

static void rowsReserve(textbuf *b, int n) {
	if (n <= b->cap) return;
	int cap = b->cap ? b->cap : 64;
	while (cap < n) cap += cap / 2;
	b->line = bufMem(b->line, sizeof(bline) * cap);
	b->off = bufMem(b->off, sizeof(size_t) * (cap + 1));
	b->off[0] = 0;
	b->cap = cap;
}

textbuf *buf_new(void) {
	textbuf *b = bufMem(NULL, sizeof(*b));
	memset(b, 0, sizeof(*b));
	rowsReserve(b, 64);
	b->off_valid = 1;
	return b;
}

void buf_free(textbuf *b) {
	if (!b) return;
	for (int i = 0; i < b->n; i++) free(b->line[i].s);
	free(b->line);
	free(b->off);
	free(b);
}

static bline rowsJoin(const char *a, size_t an, const char *m, size_t mn, const char *c, size_t cn) {
	bline l;
	l.len = (int)(an + mn + cn);
	l.s = bufMem(NULL, l.len + 1);
	if (an) memcpy(l.s, a, an);
	if (mn) memcpy(l.s + an, m, mn);
	if (cn) memcpy(l.s + an + mn, c, cn);
	l.s[l.len] = '\0';
	return l;
}

static void rowsSplice(textbuf *b, int at, int drop, const bline *add, int nadd) {
	for (int i = at; i < at + drop; i++) free(b->line[i].s);
	rowsReserve(b, b->n - drop + nadd);
	if (drop != nadd) memmove(&b->line[at + nadd], &b->line[at + drop], sizeof(bline) * (b->n - at - drop));
	if (nadd) memcpy(&b->line[at], add, sizeof(bline) * nadd);
	b->n += nadd - drop;
	if (b->off_valid > at + 1) b->off_valid = at + 1;
}

static void rowsTidy(textbuf *b) {
	if (b->open && b->n && b->line[b->n - 1].len == 0) {
		rowsSplice(b, b->n - 1, 1, NULL, 0);
		b->open = 0;
	}
	if (!b->n) b->open = 0;
}

size_t buf_size(textbuf *b) { return b->size; }

int buf_line_count(textbuf *b) { return b->n; }

size_t buf_line_start(textbuf *b, int line) {
	if (line >= b->n) return b->size;
	while (b->off_valid <= line) {
		b->off[b->off_valid] = b->off[b->off_valid - 1] + b->line[b->off_valid - 1].len + 1;
		b->off_valid++;
	}
	return b->off[line];
}

void buf_pos_to_line_col(textbuf *b, size_t pos, int *line, int *col) {
	if (pos >= b->size) {
		*line = b->open ? b->n - 1 : b->n;
		*col = b->open ? b->line[b->n - 1].len : 0;
		return;
	}
	while (b->off_valid < b->n && b->off[b->off_valid - 1] + b->line[b->off_valid - 1].len + 1 <= pos) buf_line_start(b, b->off_valid);
	int lo = 0, hi = b->off_valid - 1;
	while (lo < hi) {
		int mid = lo + (hi - lo + 1) / 2;
		if (b->off[mid] <= pos) lo = mid;
		else hi = mid - 1;
	}
	*line = lo;
	*col = (int)(pos - b->off[lo]);
}

const char *buf_get_line(textbuf *b, int line, int *len) {
	if (line < 0 || line >= b->n) { *len = 0; return ""; }
	*len = b->line[line].len;
	return b->line[line].s;
}

void buf_read(textbuf *b, size_t pos, size_t n, char *out) {
	if (pos >= b->size) return;
	if (n > b->size - pos) n = b->size - pos;
	int y, x;
	buf_pos_to_line_col(b, pos, &y, &x);
	while (n) {
		size_t have = (size_t)(b->line[y].len - x);
		size_t k = have < n ? have : n;
		memcpy(out, b->line[y].s + x, k);
		out += k;
		n -= k;
		if (n) { *out++ = '\n'; n--; }
		y++;
		x = 0;
	}
}

void buf_insert(textbuf *b, size_t pos, const char *s, size_t n) {
	if (!n) return;
	if (pos > b->size) pos = b->size;
	int y, x;
	buf_pos_to_line_col(b, pos, &y, &x);
	b->size += n;

	const char *nl = memchr(s, '\n', n);
	bline *old = y < b->n ? &b->line[y] : NULL;
	if (!nl && old) {
		old->s = bufMem(old->s, old->len + n + 1);
		memmove(old->s + x + n, old->s + x, old->len - x + 1);
		memcpy(old->s + x, s, n);
		old->len += (int)n;
		if (b->off_valid > y + 1) b->off_valid = y + 1;
		return;
	}

	int count = 1;
	for (const char *p = nl; p; p = memchr(p + 1, '\n', n - (p + 1 - s))) count++;
	bline *add = bufMem(NULL, sizeof(bline) * count);
	const char *p = s;
	for (int i = 0; i < count; i++) {
		const char *e = memchr(p, '\n', n - (p - s));
		size_t len = e ? (size_t)(e - p) : n - (size_t)(p - s);
		const char *head = (i == 0 && old) ? old->s : NULL;
		const char *tail = (i == count - 1 && old) ? old->s + x : NULL;
		add[i] = rowsJoin(head, head ? x : 0, p, len, tail, tail ? old->len - x : 0);
		p += len + 1;
	}
	if (!old) b->open = 1;
	rowsSplice(b, y, old ? 1 : 0, add, count);
	free(add);
	rowsTidy(b);
}

void buf_delete(textbuf *b, size_t pos, size_t n) {
	if (pos >= b->size) return;
	if (n > b->size - pos) n = b->size - pos;
	if (!n) return;
	int y1, x1, y2, x2;
	buf_pos_to_line_col(b, pos, &y1, &x1);
	buf_pos_to_line_col(b, pos + n, &y2, &x2);
	b->size -= n;

	if (y1 == y2) {
		bline *l = &b->line[y1];
		memmove(l->s + x1, l->s + x2, l->len - x2 + 1);
		l->len -= (int)n;
		if (b->off_valid > y1 + 1) b->off_valid = y1 + 1;
		rowsTidy(b);
		return;
	}
	int through = y2 >= b->n;
	bline joined = rowsJoin(b->line[y1].s, x1, through ? NULL : b->line[y2].s + x2, through ? 0 : b->line[y2].len - x2, NULL, 0);
	rowsSplice(b, y1, (through ? b->n : y2 + 1) - y1, &joined, 1);
	if (through) b->open = 1;
	rowsTidy(b);
}

int buf_load(textbuf *b, FILE *fp, int crlf) {
	char *line = NULL;
	size_t cap = 0;
	ssize_t n;
	while ((n = getline(&line, &cap, fp)) != -1) {
		if (n > 0 && line[n - 1] == '\n') {
			n--;
			if (crlf && n > 0 && line[n - 1] == '\r') n--;
		}
		bline l = rowsJoin(line, n, NULL, 0, NULL, 0);
		rowsSplice(b, b->n, 0, &l, 1);
		b->size += n + 1;
	}
	free(line);
	return ferror(fp) ? -1 : 0;
}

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

typedef struct dcell { // one thing on screen. a tab turns into several of these
	int off, len; // bytes in chars
	int col, w; // screen column & width
} dcell;

typedef struct erow { // a view of one line: built from the buffer when needed, thrown away on the next edit
	int idx;
	struct erow *next; // cache chain
	int size;
	int plain; // ascii & no tabs: column == byte offset, saves walking very long lines
	char *chars; // raw bytes, utf-8 or not
	char *render; // chars with tabs blown up into spaces, only made if the markdown preview asks
	unsigned char *hl; // one per byte of chars
	int hl_open_comment;
} erow;

typedef struct change { // one insert or delete
	int ins;
	size_t pos, len, cap;
	char *s;
} change;

typedef struct step { // what one Ctrl-u takes back
	change *c;
	int n, cap;
	int cx, cy, acx, acy; // cursor before & after
	unsigned long id;
} step;

typedef struct history {
	step *s;
	int n, cap;
} history;

struct editorConfig { // global struct to contain editors' state
	int cx, cy; // cursors' x & y pos (index into the char field)
	int rx; // index into the render field
	int rowoff, coloff; // row offet - vertical scrolling, coloff - horizontal scrolling
	int screenrows, screencols; 
	textbuf *text; // the file contents, go through buf_* for anything in there
	int numrows; // kept equal to buf_line_count(text)
	unsigned char *hl_state; // per line: does it end inside a /* */
	int hl_cap, hl_valid; // only the first hl_valid entries are up to date
	history undo, redo;
	unsigned long last_id, saved_id; // dirty = the top undo step isnt the one we saved
	char *filename; // to display the filename in the status bar
	int dirty; // if it has been modified since opening or saving the file
	int crlf, bom, no_eol; // how the file was written, save puts it back the same way. no_eol = no newline after the last line
	int readonly;
	char statusmsg[256]; // to display messages to the user (prompting for input during a search)
	time_t statusmsg_time; // to delete in a few seconds after displaying
	struct editorSyntax *syntax;
	struct termios og_raw;
} E;
static struct editorConfig *docs = NULL; // the other open files, see /*** open files ***/
static int ndocs = 1, curdoc = 0;
static volatile sig_atomic_t sig_winch = 0, sig_term = 0, sig_tstp = 0, sig_cont = 0; // see /*** signals ***/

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
static int cfg_modal = 0; // vi like normal / insert modes, see /*** vi mode ***/
enum { VI_NORMAL, VI_INSERT, VI_VISUAL, VI_VISUAL_LINE };
static int vi_mode = VI_INSERT; // without cfg_modal it just stays there
static int cfg_osc52 = 1; // also push copied text to the system clipboard through the terminal
static int cfg_color[8]; // syntax colors indexed by the HL_ values, 0 = keep the default
static int cfg_select_color = 24, cfg_linenum_color = 240, cfg_curline_color = 214; // 256 color indexes
static char cfg_err[80] = ""; // first rc file problem, shown in the status bar on startup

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
	if (!strcmp(k, "zalloc")) return cfgBool(v) < 0 ? -1 : 1; // already obeyed, way before u got here
	if (!strncmp(k, "zalloc_", 7)) return zalloc_knob_check(k + 7, v); // zalloc read it already, this is just spelling check
	if (!strcmp(k, "modal")) { n = cfgBool(v); if (n < 0) return -1; cfg_modal = n; return 1; }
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
static int writeAll(int fd, const char *p, size_t len);
char *editorPrompt(char *prompt, void (*callback)(char *, int), int empty_ok);
int editorHardWrap(const char *s, int len);
int editorGetKey();
void editorBufInsert(size_t pos, const char *s, size_t n);
void editorBufDelete(size_t pos, size_t n);
erow *editorRow(int at);
static void editorResetRows();
static const char *editorLineCopy(int y, int *len);
static void editorSnapCursor();
static void editorSuspend(int whole_group);
static void editorCheckSignals();
static const char *editorLoad(const char *filename);
static void editorOpenFile(const char *filename);
static void editorDocMenu();
static void editorShowDoc(int i);
static void editorSwapDoc(int i);
static void editorShellInsert();
static void editorCloseDoc(int force);
static void editorRemoveDoc(int then);
static void viReset();
static int editorDirtyCount();
static void editorQuit(int force);
static void editorBail(int sig);

/*** terminal ***/
void disableRaw() { // restoring terminals og attr when program exits
	if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &E.og_raw) == -1) perror("tcsetattr"); // TCSAFLUSH flushes any unread inputs. no die() here, die() calls this
}

void die(const char *s){ // error handler
	if (writeAll(STDOUT_FILENO, "\x1b[2J", 4) == -1) {} // for not letting the error to be printed wherever the cursor happens to be at that point & to prevent garbage left over on the screen
        if (writeAll(STDOUT_FILENO, "\x1b[H", 3) == -1) {} // atexit() would cause the err msg by die() to be erased after printing it
	disableRaw(); // restore OPOST before perror() prints
	if (errno) perror(s); // prints out the string + descriptive error caused by any function, from the global var errno
	else fprintf(stderr, "%s\n", s);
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

static char unread[4]; // bytes we read that turned out to belong to the next key
static int nunread = 0;

static int nextByte(char *c) {
	if (!nunread) return (int)read(STDIN_FILENO, c, 1);
	*c = unread[0];
	memmove(unread, unread + 1, --nunread);
	return 1;
}

static void putBackByte(char c) { // back to the front of the line
	if (nunread == (int)sizeof(unread)) return;
	memmove(unread + 1, unread, nunread++);
	unread[0] = c;
}

int editorReadKey() { // low-level keypress read
	int nread;
	char c;
	if (nunread) nextByte(&c);
	else while (1) {
		editorCheckSignals();
		// poll() and not just VTIME: after a stop the shell may have left the terminal in line mode, a plain read() would sit there till Enter
		struct pollfd p = { STDIN_FILENO, POLLIN, 0 };
		if (poll(&p, 1, 100) <= 0) continue; // nothing yet (or a signal came in), go look at the flags
		nread = read(STDIN_FILENO, &c, 1);
		if (nread == 1) break;
		if (nread == 0 && (p.revents & (POLLHUP | POLLERR | POLLNVAL))) editorBail(SIGHUP); // hung up
		if (nread == -1 && errno != EAGAIN && errno != EINTR) editorBail(SIGHUP);
	}

	if (c == '\x1b') { // mapping wasd with arrow keys
		char seq[3];
		
		if (nextByte(&seq[0]) != 1) return '\x1b';
		if (cfg_modal && seq[0] != '[' && seq[0] != 'O') { putBackByte(seq[0]); return '\x1b'; } // Esc then a command, typed quickly
		if (nextByte(&seq[1]) != 1) {
			if (cfg_modal) putBackByte(seq[0]);
			return '\x1b';
		}
		
		if (seq[0] == '[') {
			if (seq[1] >= '0' && seq[1] <= '9') {
				if(nextByte(&seq[2]) != 1) return '\x1b';
				if (seq[2] == ';') { // modified keys, <esc>[1;2C is shift+right and so on
					char mod, fin;
					if (nextByte(&mod) != 1) return '\x1b';
					if (nextByte(&fin) != 1) return '\x1b';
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
					if (nextByte(&d) != 1) return '\x1b';
					if (nextByte(&t) != 1) return '\x1b';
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
			if (cfg_modal && !strchr("ABCDPQRS", seq[1])) { putBackByte(seq[1]); putBackByte(seq[0]); } // Esc, O, text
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

// #include "../libterm/slim_term.h" // optional: uncomment to run on libterm instead of the functions above. has to sit right here, below em

static char key_text[8]; // the bytes of the last KEY_UTF8
static int key_len = 0;

int editorGetKey() { // editorReadKey() hands out bytes, this glues a utf-8 sequence back together
	int c = editorReadKey();
	if ((c >= 0 && c < 128) || c >= ARROW_LEFT) return c;

	unsigned char lead = c & 0xFF; // high bytes come out as negative chars
	int want = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
	key_text[0] = lead;
	key_len = 1;
	while (key_len < want) {
		char next;
		if (nextByte(&next) != 1) break;
		if (((unsigned char)next & 0xC0) != 0x80) { putBackByte(next); break; } // junk, leave it for next time
		key_text[key_len++] = next;
	}
	return KEY_UTF8;
}

/*** syntax highlighting ***/
int is_separator(int c) {
	c = (unsigned char)c;
	return isspace(c) || c == '\0' || strchr(",.()+-/*=~%<>[];:", c) != NULL;
}	

// colors one line into hl. in_comment = the line starts inside a /* */, returns whether it ends inside one. s[n] must be '\0'
int editorHighlight(const char *s, int n, unsigned char *hl, int in_comment) {
	memset(hl, HL_NORMAL, n);

	if (E.syntax == NULL) return 0;


	char **keywords = E.syntax->keywords;
        char *scs = E.syntax->singleline_comment_start;
	char *mcs = E.syntax->multiline_comment_start;
  	char *mce = E.syntax->multiline_comment_end;
	
	int scs_len = scs ? strlen(scs) : 0;
	int mcs_len = mcs ? strlen(mcs) : 0;
  	int mce_len = mce ? strlen(mce) : 0;

	int prev_sep = 1;
	int in_string = 0;

	int i = 0;
	while (i < n) {
		char c = s[i];
		unsigned char prev_hl = (i > 0) ? hl[i - 1] : HL_NORMAL;
		
	if (scs_len && !in_string && !in_comment) {
		if (!strncmp(&s[i], scs, scs_len)) {
			memset(&hl[i], HL_COMMENT, n - i);
			break;
		}
	}

	if (mcs_len && mce_len && !in_string) {
      		if (in_comment) {
        		hl[i] = HL_MLCOMMENT;
       			if (!strncmp(&s[i], mce, mce_len)) {
          			memset(&hl[i], HL_MLCOMMENT, mce_len);
        			i += mce_len;
          			in_comment = 0;
          			prev_sep = 1;
          			continue;
        		} else {
          			i++;
          			continue;
        		}
      		} else if (!strncmp(&s[i], mcs, mcs_len)) {
        		memset(&hl[i], HL_MLCOMMENT, mcs_len);
       			i += mcs_len;
        		in_comment = 1;
        		continue;
    		  }
    }

	if (E.syntax->flags & HL_HIGHLIGHT_STRINGS) {
		if (in_string) {
			hl[i] = HL_STRING;
			if (c == '\\' && i + 1 < n) {
				hl[i + 1] = HL_STRING;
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
		  		hl[i] = HL_STRING;
		 		i++;
 				continue;
			}
		}
	}

		
		if (E.syntax->flags & HL_HIGHLIGHT_NUMBERS) {
			if ((isdigit((unsigned char)c) && (prev_sep || prev_hl == HL_NUMBER)) || (c == '.' && prev_hl == HL_NUMBER)) { 
				hl[i] = HL_NUMBER;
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
			if (!strncmp(&s[i], keywords[j], klen) && is_separator(s[i + klen])) {
	  			memset(&hl[i], kw2 ? HL_KEYWORD2 : HL_KEYWORD1, klen);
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

	return mcs_len && mce_len ? in_comment : 0;
}

// the same walk as above but only following strings & comments, for lines nobody is looking at. keep the two in step
int editorCommentState(const char *s, int n, int in_comment) {
	const char *scs = E.syntax ? E.syntax->singleline_comment_start : NULL;
	const char *mcs = E.syntax ? E.syntax->multiline_comment_start : NULL;
	const char *mce = E.syntax ? E.syntax->multiline_comment_end : NULL;
	if (!mcs || !mce) return 0;
	if (!memchr(s, in_comment ? mce[0] : mcs[0], n)) return in_comment; // nothing on this line can change it
	int scs_len = scs ? strlen(scs) : 0, mcs_len = strlen(mcs), mce_len = strlen(mce);
	int in_string = 0;

	for (int i = 0; i < n; ) {
		if (scs_len && !in_string && !in_comment && !strncmp(&s[i], scs, scs_len)) break;
		if (!in_string) {
			if (in_comment) {
				if (!strncmp(&s[i], mce, mce_len)) { i += mce_len; in_comment = 0; }
				else i++;
				continue;
			}
			if (!strncmp(&s[i], mcs, mcs_len)) { i += mcs_len; in_comment = 1; continue; }
		}
		if (E.syntax->flags & HL_HIGHLIGHT_STRINGS) {
			if (in_string) {
				if (s[i] == '\\' && i + 1 < n) i++;
				else if (s[i] == in_string) in_string = 0;
			} else if (s[i] == '"' || s[i] == '\'') in_string = s[i];
		}
		i++;
	}
	return in_comment;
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

				editorResetRows(); // to rehighlight the entire file after setting E.syntax

				return;
			}
			i++;
		}
	}
}

/*** utf-8 ***/
// text stays raw bytes everywhere, these only know where one character ends & the next starts, so junk bytes survive as they are
// a "character" is a code point plus whatever zero width marks sit on it (accents and co)

static int utf8Decode(const char *s, int n, unsigned int *cp) { // bytes in the sequence at s, 0 = not valid utf-8
	const unsigned char *u = (const unsigned char *)s;
	unsigned int c, min;
	int len;
	if (n <= 0) return 0;
	if (u[0] < 0x80) { *cp = u[0]; return 1; }
	if ((u[0] & 0xE0) == 0xC0) { len = 2; c = u[0] & 0x1F; min = 0x80; }
	else if ((u[0] & 0xF0) == 0xE0) { len = 3; c = u[0] & 0x0F; min = 0x800; }
	else if ((u[0] & 0xF8) == 0xF0) { len = 4; c = u[0] & 0x07; min = 0x10000; }
	else return 0;
	if (len > n) return 0;
	for (int i = 1; i < len; i++) {
		if ((u[i] & 0xC0) != 0x80) return 0;
		c = (c << 6) | (u[i] & 0x3F);
	}
	if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) return 0; // overlong, too big, surrogate
	*cp = c;
	return len;
}

static int isCtrlCp(unsigned int cp) { return cp < 32 || (cp >= 127 && cp < 0xA0); } // never gets sent to the terminal as is

static int isMark(const char *s, int n) { // zero width code point (combining accent, zwj..) that sticks to the one before it
	unsigned int cp;
	return utf8Decode(s, n, &cp) && cp >= 0x300 && wcwidth((wchar_t)cp) == 0;
}

static int cpStep(const char *s, int n, int i) { // junk bytes count one each
	unsigned int cp;
	int len = utf8Decode(s + i, n - i, &cp);
	return len ? len : 1;
}

static int cpBack(const char *s, int n, int i) { // start of the code point that ends at i
	int j = i - 1;
	unsigned int cp;
	while (j > 0 && j > i - 4 && ((unsigned char)s[j] & 0xC0) == 0x80) j--;
	return utf8Decode(s + j, n - j, &cp) == i - j ? j : i - 1;
}

static int charBoundary(const char *s, int n, int i) { // can the cursor sit at i? (i has to be the start of a code point)
	if (i <= 0 || i >= n || !isMark(s + i, n - i)) return 1;
	unsigned int cp;
	int j = cpBack(s, n, i);
	return !utf8Decode(s + j, n - j, &cp) || isCtrlCp(cp); // nothing there for the mark to sit on
}

static int charNext(const char *s, int n, int i) {
	if (i >= n) return n;
	if (!(s[i] & 0x80) && (i + 1 >= n || !(s[i + 1] & 0x80))) return i + 1; // plain ascii, no mark can follow
	i += cpStep(s, n, i);
	while (i < n && !charBoundary(s, n, i)) i += cpStep(s, n, i);
	return i;
}

static int charPrev(const char *s, int n, int i) {
	if (i <= 0) return 0;
	if (!(s[i - 1] & 0x80)) return i - 1;
	i = cpBack(s, n, i);
	while (i > 0 && !charBoundary(s, n, i)) i = cpBack(s, n, i);
	return i;
}

static int charSnap(const char *s, int n, int i) { // i, or the start of the character i landed in the middle of
	if (i >= n) return n;
	if (i <= 0) return 0;
	if (((unsigned char)s[i] & 0xC0) == 0x80) {
		int j = i;
		unsigned int cp;
		while (j > 0 && j > i - 3 && ((unsigned char)s[j] & 0xC0) == 0x80) j--;
		if (utf8Decode(s + j, n - j, &cp) > i - j) i = j;
	}
	while (i > 0 && !charBoundary(s, n, i)) i = cpBack(s, n, i);
	return i;
}

static int charCols(const char *s, int n, int i, int col) { // screen columns the character at i takes if it starts at column col
	unsigned int cp;
	if (s[i] == '\t') return SLIM_TAB_STOP - (col % SLIM_TAB_STOP);
	if (!(s[i] & 0x80)) return 1;
	if (!utf8Decode(s + i, n - i, &cp) || isCtrlCp(cp)) return 1;
	return wcwidth((wchar_t)cp) > 1 ? 2 : 1;
}

static void editorInitLocale() { // wcwidth only knows wide chars in a utf-8 locale, and slim treats files as utf-8 whatever $LANG says
	setlocale(LC_CTYPE, "");
	if (strcmp(nl_langinfo(CODESET), "UTF-8") && !setlocale(LC_CTYPE, "C.UTF-8")) setlocale(LC_CTYPE, "en_US.UTF-8");
}

/*** row operations ***/
int editorRowCxToRx(const erow *row, int cx) {
	if (row->plain) return cx < row->size ? cx : row->size;
	int rx = 0;
	for (int j = 0; j < cx && j < row->size; j = charNext(row->chars, row->size, j))
		rx += charCols(row->chars, row->size, j, rx);
	return rx;
}

int editorRowRxToCx(const erow *row, int rx) {
	if (row->plain) return rx < row->size ? rx : row->size;
	int col = 0, cx;
	for (cx = 0; cx < row->size; cx = charNext(row->chars, row->size, cx)) {
		col += charCols(row->chars, row->size, cx, col);
		if (col > rx) return cx;
	}
	return cx;
}

// walks a line's screen cells one at a time, a tab comes out as several. start with a zeroed dcell
static int cellNext(const erow *row, dcell *d) {
	if (d->w && row->chars[d->off] == '\t' && (d->col + 1) % SLIM_TAB_STOP) { d->col++; return 1; } // more of the same tab
	int off = d->off + d->len, col = d->col + d->w;
	if (off >= row->size) return 0;
	d->len = charNext(row->chars, row->size, off) - off;
	d->w = row->chars[off] == '\t' ? 1 : charCols(row->chars, row->size, off, col);
	d->off = off;
	d->col = col;
	return 1;
}

static void editorUpdateRow(erow *row, int in_comment) { // fills in the colors
	row->plain = 1;
	for (int j = 0; j < row->size && row->plain; j++)
		if (row->chars[j] == '\t' || (row->chars[j] & 0x80)) row->plain = 0;
	row->hl = malloc(row->size + 1);
	row->hl_open_comment = editorHighlight(row->chars, row->size, row->hl, in_comment);
}

#define ROW_BUCKETS 1024
static erow *row_cache[ROW_BUCKETS];
static int row_cached = 0;

static void editorFreeRow(erow *row) {
	free(row->render);
	free(row->chars);
	free(row->hl);
	free(row);
}

static void editorDropRows() { // every erow pointer is dead after this
	for (int i = 0; row_cached && i < ROW_BUCKETS; i++) {
		while (row_cache[i]) {
			erow *next = row_cache[i]->next;
			editorFreeRow(row_cache[i]);
			row_cache[i] = next;
			row_cached--;
		}
	}
}

static void editorResetRows() { // for when the colors of everything might have changed
	editorDropRows();
	E.hl_valid = 0;
}

static const char *editorLineCopy(int y, int *len) { // line y, nul terminated. only good till the next call
	static char *copy = NULL;
	static int cap = 0;
	const char *s = buf_get_line(E.text, y, len);
	if (*len >= cap) {
		cap = *len + 128;
		copy = bufMem(copy, cap);
	}
	memcpy(copy, s, *len);
	copy[*len] = '\0';
	return copy;
}

// walks lines in order. way quicker than buf_get_line() on each one when going through the whole file, it reads big chunks
typedef struct lines {
	char *b;
	size_t pos, len, off, cap; // pos = next byte of the buffer to read, off = next unused byte in b
} lines;

static void linesFrom(lines *it, int y) {
	it->pos = buf_line_start(E.text, y);
	it->len = it->off = 0;
}

static int linesNext(lines *it, const char **s, int *n) { // the line is nul terminated. 0 = no more
	size_t size = buf_size(E.text);
	while (1) {
		char *nl = it->len > it->off ? memchr(it->b + it->off, '\n', it->len - it->off) : NULL;
		if (nl) {
			*nl = '\0';
			*s = it->b + it->off;
			*n = (int)(nl - *s);
			it->off += *n + 1;
			return 1;
		}
		size_t left = it->len - it->off; // half a line, move it to the front & read on
		if (left) memmove(it->b, it->b + it->off, left);
		it->len = left;
		it->off = 0;
		if (left + (1 << 16) + 1 > it->cap) {
			it->cap = (left + (1 << 16) + 1) * 2;
			it->b = bufMem(it->b, it->cap);
		}
		if (it->pos >= size) {
			if (!left) return 0;
			it->b[left] = '\0';
			*s = it->b;
			*n = (int)left;
			it->off = left;
			return 1;
		}
		size_t k = size - it->pos < (1 << 16) ? size - it->pos : (1 << 16);
		buf_read(E.text, it->pos, k, it->b + left);
		it->pos += k;
		it->len += k;
	}
}

static int editorCommentBefore(int at) { // does line at start inside a /* */
	if (at <= 0 || !E.syntax || !E.syntax->multiline_comment_start) return 0;
	if (at > E.hl_cap) {
		E.hl_cap = at + at / 2 + 64;
		E.hl_state = bufMem(E.hl_state, E.hl_cap);
	}
	if (E.hl_valid < at) { // only as far as needed, and only from the first line that changed
		static lines it;
		const char *s;
		int len;
		linesFrom(&it, E.hl_valid);
		while (E.hl_valid < at && linesNext(&it, &s, &len)) {
			E.hl_state[E.hl_valid] = editorCommentState(s, len, E.hl_valid ? E.hl_state[E.hl_valid - 1] : 0);
			E.hl_valid++;
		}
	}
	return E.hl_state[at - 1];
}

erow *editorRow(int at) { // NULL past the last line
	if (at < 0 || at >= E.numrows) return NULL;
	for (erow *r = row_cache[at % ROW_BUCKETS]; r; r = r->next)
		if (r->idx == at) return r;

	int in_comment = editorCommentBefore(at), len;
	const char *s = buf_get_line(E.text, at, &len);
	erow *row = calloc(1, sizeof(erow));
	row->idx = at;
	row->size = len;
	row->chars = malloc(len + 1);
	memcpy(row->chars, s, len);
	row->chars[len] = '\0';
	editorUpdateRow(row, in_comment);

	row->next = row_cache[at % ROW_BUCKETS];
	row_cache[at % ROW_BUCKETS] = row;
	row_cached++;
	return row;
}

/*** undo ***/
enum { U_OTHER, U_TYPE, U_ERASE }; // consecutive keys of the same kind share a step, U_OTHER never does

static int undo_kind = U_OTHER, undo_last = U_OTHER; // kind of the key being handled & the one before
static int undo_open = 0; // this key already has a step to add to
static int undo_fresh = 0; // dont merge with the previous one even if the kinds match
static int undo_cx = 0, undo_cy = 0; // cursor when the key came in
static int undo_off = 0; // set while undoing, so that doesnt get recorded again

static void historyClear(history *h) {
	while (h->n) {
		step *s = &h->s[--h->n];
		for (int i = 0; i < s->n; i++) free(s->c[i].s);
		free(s->c);
	}
}

static void historyPush(history *h, step s) {
	if (h->n == h->cap) {
		h->cap = h->cap ? h->cap * 2 : 64;
		h->s = bufMem(h->s, sizeof(step) * h->cap);
	}
	h->s[h->n++] = s;
}

static unsigned long editorStateId() {
	return E.undo.n ? E.undo.s[E.undo.n - 1].id : 0;
}

void editorUndoBegin(int kind, int fresh) { // called before a key does anything
	undo_kind = kind;
	undo_fresh = fresh;
	undo_open = 0;
	undo_cx = E.cx;
	undo_cy = E.cy;
}

void editorUndoEnd() {
	if (undo_open && E.undo.n) {
		step *top = &E.undo.s[E.undo.n - 1];
		top->acx = E.cx;
		top->acy = E.cy;
		E.dirty = top->id != E.saved_id;
	}
	undo_last = undo_kind;
	undo_open = 0;
}

static step *undoStep() { // the step the current change belongs in
	if (!undo_open || !E.undo.n) {
		step *top = E.undo.n ? &E.undo.s[E.undo.n - 1] : NULL;
		int merge = top && !E.redo.n && !undo_fresh && undo_kind != U_OTHER && undo_kind == undo_last
			&& top->acx == undo_cx && top->acy == undo_cy; // still where the last one left off
		historyClear(&E.redo); // a new edit, the old future is gone
		if (!merge) {
			step s = { NULL, 0, 0, undo_cx, undo_cy, undo_cx, undo_cy, 0 };
			historyPush(&E.undo, s);
		}
		E.undo.s[E.undo.n - 1].id = ++E.last_id;
		undo_open = 1;
	}
	return &E.undo.s[E.undo.n - 1];
}

static void undoRecord(int ins, size_t pos, const char *s, size_t len) { // takes over s
	step *st = undoStep();
	change *c = st->n ? &st->c[st->n - 1] : NULL;
	int after = c && c->ins == ins && pos == (ins ? c->pos + c->len : c->pos); // typing on, or Del again
	int before = c && c->ins == ins && !ins && pos + len == c->pos; // backspace again
	if (after || before) { // glue onto the last one, else holding a key makes thousands of these
		if (c->len + len > c->cap) {
			c->cap = (c->len + len) * 2;
			c->s = bufMem(c->s, c->cap);
		}
		if (before) {
			memmove(c->s + len, c->s, c->len);
			memcpy(c->s, s, len);
			c->pos = pos;
		} else memcpy(c->s + c->len, s, len);
		c->len += len;
		free((char *)s);
		return;
	}
	if (st->n == st->cap) {
		st->cap = st->cap ? st->cap * 2 : 4;
		st->c = bufMem(st->c, sizeof(change) * st->cap);
	}
	st->c[st->n++] = (change){ ins, pos, len, len, (char *)s };
}

static void undoApply(const change *c, int ins) {
	if (ins) editorBufInsert(c->pos, c->s, c->len);
	else editorBufDelete(c->pos, c->len);
}

static void editorUndoRedo(int redo) {
	history *from = redo ? &E.redo : &E.undo, *to = redo ? &E.undo : &E.redo;
	if (!from->n) {
		editorSetStatusMessage(redo ? "Nothing to redo" : "Nothing to undo");
		return;
	}
	step s = from->s[--from->n];
	undo_off = 1;
	if (redo) for (int i = 0; i < s.n; i++) undoApply(&s.c[i], s.c[i].ins);
	else for (int i = s.n - 1; i >= 0; i--) undoApply(&s.c[i], !s.c[i].ins); // backwards & inside out
	undo_off = 0;
	historyPush(to, s);
	E.cx = redo ? s.acx : s.cx;
	E.cy = redo ? s.acy : s.cy;
	editorSnapCursor();
	E.dirty = editorStateId() != E.saved_id;
}

static char *editorRender(int y) { // the line with tabs blown up into spaces, only the markdown preview wants that
	erow *row = editorRow(y);
	if (!row->render) {
		int tabs = 0, n = 0;
		for (int j = 0; j < row->size; j++) tabs += row->chars[j] == '\t';
		row->render = malloc((size_t)row->size + (size_t)tabs * (SLIM_TAB_STOP - 1) + 1); // a tab is at most SLIM_TAB_STOP wide
		for (dcell d = { 0, 0, 0, 0 }; cellNext(row, &d); ) {
			if (row->chars[d.off] == '\t') row->render[n++] = ' ';
			else {
				memcpy(row->render + n, row->chars + d.off, d.len);
				n += d.len;
			}
		}
		row->render[n] = '\0';
	}
	return row->render;
}

/*** editing ***/
// every change to the text goes through editorBufInsert() / editorBufDelete()
static size_t editorPos(int y, int x) { // byte offset of column x in line y
	return buf_line_start(E.text, y) + x;
}

static void editorTextChanged(int line) {
	E.numrows = buf_line_count(E.text);
	if (E.hl_valid > line) E.hl_valid = line;
	editorDropRows();
	E.dirty++;
}

void editorBufInsert(size_t pos, const char *s, size_t n) {
	int y, x;
	if (!n) return;
	if (!undo_off) {
		char *copy = bufMem(NULL, n);
		memcpy(copy, s, n);
		undoRecord(1, pos, copy, n);
	}
	buf_pos_to_line_col(E.text, pos, &y, &x);
	buf_insert(E.text, pos, s, n);
	editorTextChanged(y);
}

void editorBufDelete(size_t pos, size_t n) {
	int y, x;
	size_t size = buf_size(E.text);
	if (pos >= size) return;
	if (n > size - pos) n = size - pos;
	if (!n) return;
	if (!undo_off) {
		char *gone = bufMem(NULL, n);
		buf_read(E.text, pos, n, gone);
		undoRecord(0, pos, gone, n);
	}
	buf_pos_to_line_col(E.text, pos, &y, &x);
	buf_delete(E.text, pos, n);
	editorTextChanged(y);
}

static void editorInsertRow(int at, const char *s, size_t len) { // a whole new line before line at
	char *line = malloc(len + 1);
	memcpy(line, s, len);
	line[len] = '\n'; // the last line has one too, save drops it if the file didnt
	editorBufInsert(buf_line_start(E.text, at), line, len + 1);
	free(line);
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
		int len, n = 0;
		const char *r = buf_get_line(E.text, i, &len);
		while (n < len && isWs(r[n])) n++;
		if (n == len) continue; // blank
		if (r[0] == '\t') { tabs++; continue; }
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
	const erow *above = editorRow(ai);
	const char *L = above->chars;
	int llen = above->size, lead = leadLen(above), r0 = 0;
	const char *unit = indentUnit();
	char *ind = copyRowIndent(above, lead);
	*pair = NULL;

	while (r0 < rlen && isWs(R[r0])) r0++;
	int rcloser = r0 < rlen && strchr("}])", R[r0]);
	int rcmt_end = r0 + 1 < rlen && R[r0] == '*' && R[r0 + 1] == '/';
	int in_cmt = ai > 0 && editorRow(ai - 1)->hl_open_comment; // the line above started inside a /* */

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
				while (k >= 0 && blankRow(editorRow(k))) k--;
				if (k < 0) break;
				const erow *pr = editorRow(k);
				int pl = leadLen(pr), pn = codeLen(pr->chars, pr->size) - pl;
				if (pn <= 0 || !stmtHeader(pr->chars + pl, pn) || indentCols(pr) >= indentCols(editorRow(cur))) break;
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
	if (!auto_indent || E.cy == 0) return;
	int ai = E.cy - 1;
	const erow *above = editorRow(ai), *cur = editorRow(E.cy);
	int lead = leadLen(above), above_size = above->size;
	int wipe = ai == auto_ws_row && above_size == auto_ws_len && lead == above_size && cur->size == 0; // the whitespace we left there and nobody typed on
	char *ind, *pair = NULL;

	if (indent_keep_only || auto_indent == 2 || (lead == above_size && cur->size > 0)) {
		ind = copyRowIndent(above, lead); // the old behaviour: copy the exact chars so tabs stay tabs. also used when Enter lands inside the indent, the right half keeps its own whitespace
	} else {
		int rlen = cur->size, r0 = 0;
		char *R = malloc(rlen + 1);
		memcpy(R, cur->chars, rlen + 1);
		ind = smartIndent(ai, R, rlen, &pair);
		while (r0 < rlen && isWs(R[r0])) r0++;
		editorBufDelete(editorPos(E.cy, 0), pair ? rlen : r0); // the moved text starts clean, the indent comes from us. with a pair all of it moves down
		free(R);
	}

	int n = (int)strlen(ind);
	editorBufInsert(editorPos(E.cy, 0), ind, n);
	E.cx = n;
	if (wipe) editorBufDelete(editorPos(ai, 0), above_size);

	int blank = n > 0 && editorRow(E.cy)->size == n;
	for (int j = 0; j < n && blank; j++) if (!isWs(ind[j])) blank = 0;
	auto_ws_row = blank ? E.cy : -1;
	auto_ws_len = n;

	if (pair) editorInsertRow(E.cy + 1, pair, strlen(pair));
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
		int size;
		const char *chars = editorLineCopy(y, &size);
		int end = (y == cy) ? cx : size;
		char q = 0;
		for (int i = 0; i < end; i++) {
			char c = chars[i];
			if (in_block) { if (mce_len && !strncmp(chars + i, mce, mce_len)) { in_block = 0; i += mce_len - 1; } continue; }
			if (q) { if (c == '\\') i++; else if (c == q) q = 0; continue; }
			if (scs_len && !strncmp(chars + i, scs, scs_len)) break; // the rest of the row is a comment
			if (mcs_len && !strncmp(chars + i, mcs, mcs_len)) { in_block = 1; i += mcs_len - 1; continue; }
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

static void setRowIndent(const char *ind, int n) { // swaps the leading whitespace of the cursor line for the first n chars of ind, cursor follows
	int old = leadLen(editorRow(E.cy));
	size_t start = editorPos(E.cy, 0);
	editorBufDelete(start, old);
	editorBufInsert(start, ind, n);
	E.cx += n - old;
}

static void editorElectricClose(int c) { // just typed a } ) ] , if its the first thing on the line it snaps to the indent of the line that opened it
	if (auto_indent != 1) return;
	const erow *row = editorRow(E.cy);
	int pos = E.cx - 1; // where the closer sits
	for (int j = 0; j < pos; j++) if (!isWs(row->chars[j])) return;
	if (E.cy > 0 && editorRow(E.cy - 1)->hl_open_comment) return; // typing inside a block comment, leave it alone
	int orow = findOpenerRow((char)c, E.cy, pos);
	if (orow < 0 || orow >= E.cy) return;
	const erow *o = editorRow(orow);
	int tl = leadLen(o);
	if (pos == tl && !memcmp(row->chars, o->chars, tl)) return; // already lined up
	char *ind = copyRowIndent(o, tl);
	setRowIndent(ind, tl);
	free(ind);
}

static int blockOpener(const erow *r, const char **kw, int nkw) { // does the first word of r match one of kw
	int pl = leadLen(r);
	for (int i = 0; i < nkw; i++) if (wordAt(r->chars + pl, r->size - pl, 0, kw[i])) return 1;
	return 0;
}

static void editorElectricColon() { // just typed a : at the end of the line
	if (auto_indent != 1) return;
	const erow *row = editorRow(E.cy);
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
			const erow *pr = editorRow(k);
			if (blankRow(pr) || indentCols(pr) >= indentCols(row)) continue;
			if (blockOpener(pr, kw, nkw)) {
				int pl = leadLen(pr);
				char *ind = copyRowIndent(pr, pl);
				setRowIndent(ind, pl);
				free(ind);
			}
			return;
		}
		return;
	}

	if (langCase() && (wordAt(t, tn, 0, "case") || wordAt(t, tn, 0, "default"))) { // a new label goes back out to the other labels
		int k = E.cy - 1;
		while (k >= 0 && blankRow(editorRow(k))) k--;
		if (k < 0) return;
		const erow *pr = editorRow(k);
		int pl = leadLen(pr), pn = codeLen(pr->chars, pr->size) - pl;
		int prev_label = pn > 0 && (wordAt(pr->chars + pl, pn, 0, "case") || wordAt(pr->chars + pl, pn, 0, "default"));
		if (prev_label && indentCols(pr) != indentCols(row)) { // stacked labels sit at the same indent (the Enter after `case 1:` went a level deeper)
			char *ind = copyRowIndent(pr, pl);
			setRowIndent(ind, pl);
			free(ind);
		} else if (!prev_label && indentCols(pr) == indentCols(row) && !(pn > 0 && pr->chars[pl + pn - 1] == '{')) { // right after a body & not the first label in the switch: out one level
			char *ind = copyRowIndent(row, lead);
			dropUnit(ind, indentUnit());
			setRowIndent(ind, (int)strlen(ind));
			free(ind);
		}
	}
}

/*** editor operations ***/
static void editorSnapCursor() { // edits can glue bytes together, the cursor must not end up inside a character
	const erow *row = editorRow(E.cy);
	E.cx = row ? charSnap(row->chars, row->size, E.cx) : 0;
}

void editorInsertStr(const char *s, int len) { // one typed character
	if (editorHardWrap(s, len)) return; // hard wrap mode might wanna break the line first (or eat the char)
	if (E.cy == E.numrows) editorInsertRow(E.numrows, "", 0);
	editorBufInsert(editorPos(E.cy, E.cx), s, len);
	E.cx += len;
	if (len == 1 && (*s == '}' || *s == ')' || *s == ']')) editorElectricClose(*s); // these 2 re-indent the line if it makes sense (they bail out on their own otherwise)
	else if (len == 1 && *s == ':') editorElectricColon();
	editorSnapCursor();
}

void editorInsertChar(int c) {
	char ch = c;
	editorInsertStr(&ch, 1);
}

void editorInsertNewline() {
	int at_start = E.cx == 0; // Enter at column 0 just pushes the line down, nothing to indent
	editorBufInsert(editorPos(E.cy, E.cx), "\n", 1);
	E.cy++;
	E.cx = 0;
	if (!at_start) editorAutoIndent();
}

static void wrapNewline() { // hard wrap breaking a long line, that keeps the indent but shouldnt "smart" anything
	indent_keep_only = 1;
	editorInsertNewline();
	indent_keep_only = 0;
}

int editorHardWrap(const char *s, int len) { // returns 1 if it ate the char (a space that landed right on the edge)
	if (wrap_mode != WRAP_HARD || E.cy >= E.numrows) return 0;
	editorUpdateGutter(); // screencols has to be the text width, the gutter grows with the line count
	const erow *row = editorRow(E.cy);
	if (E.cx != row->size) return 0; // only wrapping when typing at the end of a line, mid-line edits are left alone

	int rx = editorRowCxToRx(row, E.cx);
	int w = isMark(s, len) ? 0 : charCols(s, len, 0, rx); // tabs & wide chars take more than 1 col
	int lim = E.screencols - 1; // last col stays free for the cursor, else the screen scrolls sideways
	int wc = getOpt(O_WRAP_COL); // rc file can pick a column instead (80 and so on)
	if (wc > 0 && wc < lim) lim = wc;
	if (rx + w <= lim) return 0; // still fits

	int lead = 0; // indent isnt a place to break
	while (lead < row->size && (row->chars[lead] == ' ' || row->chars[lead] == '\t')) lead++;
	if (E.cx <= lead) return 0; // line is just indent, nothing to wrap

	if (*s == ' ' || *s == '\t') { // space right on the edge, just start the next line, no trailing space left behind
		wrapNewline();
		return 1;
	}

	int k = E.cx - 1;
	while (k >= lead && row->chars[k] != ' ' && row->chars[k] != '\t') k--; // hunting the last space before the cursor so a word never gets cut in half
	if (k >= lead) { // found one, the word after it hops down to the next line
		E.cx = k + 1;
		wrapNewline();
		const erow *prev = editorRow(E.cy - 1); // row pointer from before is dead, grabbing the old line again
		int t = prev->size, size = prev->size;
		while (t > 0 && isWs(prev->chars[t - 1])) t--;
		editorBufDelete(editorPos(E.cy - 1, t), size - t); // trimming the dangling space
		E.cx = editorRow(E.cy)->size; // cursor back to the end of the word
	} else wrapNewline(); // one giant word with no spaces, no choice but cutting it here
	return 0;
}

void editorDelChar() {
	if (E.cy == E.numrows) return;
	if (E.cx == 0 && E.cy == 0) return;

	if (E.cx > 0) {
		const erow *row = editorRow(E.cy);
		int p = charPrev(row->chars, row->size, E.cx);
		editorBufDelete(editorPos(E.cy, p), E.cx - p);
		E.cx = p;
	} else {
		E.cx = editorRow(E.cy - 1)->size;
		editorBufDelete(editorPos(E.cy, 0) - 1, 1); // the newline between the two
		E.cy--;
	}
	editorSnapCursor();
}

void editorSoftBackspace() { // eats the extra spaces first so backspace inside an indent removes a whole tab's worth, editorDelChar() kills the last one
	if (!soft_tabs || E.cy >= E.numrows || E.cx == 0) return;
	const erow *row = editorRow(E.cy);
	for (int j = 0; j < E.cx; j++) if (row->chars[j] != ' ') return; // only when everything left of the cursor is spaces
	int extra = (E.cx - 1) % SLIM_INDENT_WIDTH; // how far past the prev indent stop we are (minus the 1 editorDelChar() takes)
	editorBufDelete(editorPos(E.cy, E.cx - extra), extra);
	E.cx -= extra;
}

void editorInsertTab() { // Tab key, spaces up to the next stop (or a real \t if soft tabs are off)
	if (!soft_tabs) {
		editorInsertChar('\t');
		return;
	}
	int rx = (E.cy < E.numrows) ? editorRowCxToRx(editorRow(E.cy), E.cx) : 0;
	int n = SLIM_INDENT_WIDTH - (rx % SLIM_INDENT_WIDTH); // so it lines up with the stops even if we're mid-line
	while (n--) editorInsertChar(' ');
}

/*** file i/o ***/
static int writeAll(int fd, const char *p, size_t len) { // write() is allowed to do only part of the job
	while (len) {
		ssize_t n = write(fd, p, len);
		if (n < 0) {
			if (errno == EINTR) continue;
			return -1;
		}
		p += n;
		len -= n;
	}
	return 0;
}

typedef struct outfile { // little write buffer so saving isnt one syscall per line
	int fd, len, err;
	size_t total;
	char b[1 << 16];
} outfile;

static void outFlush(outfile *o) {
	if (!o->err && writeAll(o->fd, o->b, o->len) == -1) o->err = errno;
	o->len = 0;
}

static void outPut(outfile *o, const char *s, size_t n) {
	o->total += n;
	while (n) {
		if (o->len == (int)sizeof(o->b)) outFlush(o);
		size_t room = sizeof(o->b) - o->len;
		if (room > n) room = n;
		memcpy(o->b + o->len, s, room);
		o->len += (int)room;
		s += room;
		n -= room;
	}
}

static void editorWriteDoc(outfile *o) { // the file exactly as it should land on disk
	if (E.bom) outPut(o, "\xef\xbb\xbf", 3);
	size_t n = buf_size(E.text), k;
	if (E.no_eol && n) n--; // the last byte is always a \n in the buffer, the file didnt have it
	char *chunk = malloc(1 << 16);
	for (size_t pos = 0; pos < n; pos += k) {
		k = n - pos < (1 << 16) ? n - pos : (1 << 16);
		buf_read(E.text, pos, k, chunk);
		if (!E.crlf) { outPut(o, chunk, k); continue; }
		for (size_t i = 0, j; i < k; i = j) { // every \n goes back to \r\n
			const char *nl = memchr(chunk + i, '\n', k - i);
			j = nl ? (size_t)(nl - chunk) : k;
			outPut(o, chunk + i, j - i);
			if (nl) { outPut(o, "\r\n", 2); j++; }
		}
	}
	free(chunk);
	outFlush(o);
}

static char *joinDir(const char *path, const char *name) { // name, as seen from the folder path sits in
	const char *slash = strrchr(path, '/');
	size_t dlen = (name[0] != '/' && slash) ? (size_t)(slash - path) + 1 : 0, n = strlen(name);
	char *s = malloc(dlen + n + 1);
	memcpy(s, path, dlen);
	memcpy(s + dlen, name, n + 1);
	return s;
}

static char *resolvePath(const char *path) { // follows symlinks by hand, so even a dangling one stays a link. NULL = a loop
	char *cur = strdup(path);
	for (int hops = 0; hops < 40; hops++) {
		char link[PATH_MAX];
		ssize_t n = readlink(cur, link, sizeof(link) - 1);
		if (n < 0) return cur; // not a link (or nothing there yet)
		link[n] = '\0';
		char *next = joinDir(cur, link);
		free(cur);
		cur = next;
	}
	free(cur);
	errno = ELOOP;
	return NULL;
}

static void copyXattrs(const char *from, int fd) { // acls live in here
#ifdef __linux__
	char names[4096], val[4096];
	ssize_t n = listxattr(from, names, sizeof(names));
	for (ssize_t i = 0; i < n; i += strlen(names + i) + 1) {
		ssize_t v = getxattr(from, names + i, val, sizeof(val));
		if (v >= 0 && fsetxattr(fd, names + i, val, v, 0) == -1) {} // best effort, some need root
	}
#else
	(void)from; (void)fd;
#endif
}

static void syncDir(const char *path) { // the rename itself has to reach the disk too
	const char *slash = strrchr(path, '/');
	char *dir = slash ? strndup(path, slash - path + 1) : strdup(".");
	int fd = open(dir, O_RDONLY);
	if (fd != -1) {
		if (fsync(fd) == -1) {} // some filesystems dont do this, nothing to be done about it
		close(fd);
	}
	free(dir);
}

// temp file next to target, fsync, rename over it. the old file is either fully there or fully replaced, never half written
// 0 = ok, -1 = failed with errno set & *step saying where
static int editorWriteTo(const char *target, mode_t mode, size_t *written, const char **note, const char **step) {
	struct stat st;
	int have = stat(target, &st) == 0;
	const char *slash = strrchr(target, '/');
	int dlen = slash ? (int)(slash - target) + 1 : 0;
	size_t cap = dlen + 220;
	char *tmp = malloc(cap);
	snprintf(tmp, cap, "%.*s.%.200s.XXXXXX", dlen, target, target + dlen);

	*step = "can't make a temp file";
	int fd = mkstemp(tmp);
	if (fd == -1) { free(tmp); return -1; }

	*step = "write failed";
	outfile *o = calloc(1, sizeof(outfile));
	o->fd = fd;
	editorWriteDoc(o);
	*written = o->total;
	if (o->err) { errno = o->err; goto fail; }

	if (have) { // the new file has to look like the old one
		if (fchown(fd, st.st_uid, st.st_gid) == -1) {
			if (fchown(fd, (uid_t)-1, st.st_gid) == -1) {} // at least the group
			if (st.st_uid != geteuid()) *note = " (owner is now you)";
		}
		copyXattrs(target, fd);
		mode = st.st_mode & 07777;
		if (st.st_nlink > 1) *note = " (other hard links keep the old text)";
	}
	if (fchmod(fd, mode) == -1) goto fail; // after fchown, that one drops setuid bits
	if (fsync(fd) == -1) goto fail;
	if (close(fd) == -1) { fd = -1; goto fail; }
	fd = -1;
	*step = "rename failed";
	if (rename(tmp, target) == -1) goto fail;
	syncDir(target);
	free(o);
	free(tmp);
	return 0;

fail:;
	int err = errno;
	if (fd != -1) close(fd);
	unlink(tmp);
	free(o);
	free(tmp);
	errno = err;
	return -1;
}

static void recoveryName(char *out, size_t cap, const char *dir, int dlen, const char *base, int n) {
	char num[16] = "";
	if (n) snprintf(num, sizeof(num), ".%d", n);
	snprintf(out, cap, "%.*s.%.200s.slim-recover%s", dlen, dir, base, num);
}

static const char *editorWriteRecovery() { // unsaved text into a new file only you can read, never over an old one. NULL = couldnt
	static char path[PATH_MAX + 256];
	const char *home = getenv("HOME");
	const char *slash = E.filename ? strrchr(E.filename, '/') : NULL;
	const char *base = !E.filename ? "noname" : slash ? slash + 1 : E.filename;
	char homedir[PATH_MAX];
	snprintf(homedir, sizeof(homedir), "%s/", home ? home : ".");

	for (int where = E.filename ? 0 : 1; where < 2; where++) { // next to the file, else in $HOME
		for (int n = 0; n < 100; n++) {
			if (where == 0) recoveryName(path, sizeof(path), E.filename, slash ? (int)(slash - E.filename) + 1 : 0, base, n);
			else recoveryName(path, sizeof(path), homedir, (int)strlen(homedir), base, n);
			int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
			if (fd == -1) {
				if (errno == EEXIST) continue;
				break;
			}
			outfile *o = calloc(1, sizeof(outfile));
			o->fd = fd;
			editorWriteDoc(o);
			int bad = o->err || fsync(fd) == -1;
			free(o);
			if (close(fd) == -1 || bad) { unlink(path); break; }
			return path;
		}
	}
	return NULL;
}

static void editorFindRecovery() { // left over from last time?
	const char *slash = strrchr(E.filename, '/');
	int dlen = slash ? (int)(slash - E.filename) + 1 : 0;
	char path[PATH_MAX + 256];
	recoveryName(path, sizeof(path), E.filename, dlen, E.filename + dlen, 0);
	if (access(path, F_OK) == 0) editorSetStatusMessage("Found unsaved changes from last time: %s", path);
}

static int editorIsReadonly(const char *path) { // exists and we're not allowed to change it
	struct stat st;
	if (stat(path, &st) != 0) return 0;
	return !(st.st_mode & 0222) || access(path, W_OK) != 0;
}

static void editorDetectFormat(FILE *fp) { // bom? crlf? only crlf if EVERY newline is one, a mixed file keeps its \r as text
	char buf[1 << 16];
	size_t n, lf = 0, crlf = 0;
	int prev = 0, first = 1;
	while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
		if (first) E.bom = n >= 3 && !memcmp(buf, "\xef\xbb\xbf", 3);
		first = 0;
		for (size_t i = 0; i < n; i++) {
			if (buf[i] == '\n') { lf++; crlf += prev == '\r'; }
			prev = buf[i];
		}
	}
	E.crlf = lf && lf == crlf;
	E.no_eol = !first && prev != '\n';
}

static const char *editorLoad(const char *filename) { // into the current, empty buffer. NULL = fine, else why not
	struct stat st;
	if (stat(filename, &st) == 0 && !S_ISREG(st.st_mode)) // fifos, devices, folders.. saving over those would be a bad time
		return S_ISDIR(st.st_mode) ? strerror(EISDIR) : "not a regular file";

	FILE *fp = fopen(filename, "r");
	if (!fp && errno != ENOENT) return strerror(errno); // smth like no permission, thats still a problem

	free(E.filename);
	E.filename = strdup(filename);
	editorSelectSyntaxHighlight();
	editorFindRecovery();
	if (!fp) return NULL; // file doesnt exist yet, so its just a blank one. editorSave() makes it
	E.readonly = editorIsReadonly(filename);

	editorDetectFormat(fp);
	if (fseek(fp, E.bom ? 3 : 0, SEEK_SET) != 0 || buf_load(E.text, fp, E.crlf) == -1) {
		int err = errno;
		fclose(fp);
		buf_free(E.text);
		E.text = buf_new();
		free(E.filename);
		E.filename = NULL;
		return strerror(err);
	}
	fclose(fp);
	E.numrows = buf_line_count(E.text);
	editorResetRows();
	E.dirty = 0;
	return NULL;
}

static const char *editorWriteFile(const char *name, size_t *len, const char **note, const char **step) { // NULL = written, else why not
	char *target = resolvePath(name); // a symlink stays a symlink, we write to what it points at
	const char *err = NULL;
	struct stat st;
	if (!target) return strerror(errno);
	if (stat(target, &st) == 0) {
		if (!S_ISREG(st.st_mode)) err = "not a regular file";
		else if (!(st.st_mode & 0222)) err = "file is read-only";
		else if (access(target, W_OK) != 0) err = errno == EACCES ? "file is read-only for you" : strerror(errno);
	}
	if (!err) {
		mode_t um = umask(0);
		umask(um);
		if (editorWriteTo(target, 0644 & ~um, len, note, step) == -1) err = strerror(errno); // 0644 - std perms usual for text files
	}
	free(target);
	return err;
}

void editorSave() { // writes a temp file then renames it over the real one, see editorWriteTo()
	int just_named = 0;
	if (E.filename == NULL) {
		E.filename = editorPrompt("Save as: %s (ESC to cancel)", NULL, 0);
		if (E.filename == NULL) {
			editorSetStatusMessage("Save aborted");
			return;
		}
		just_named = 1;
		editorSelectSyntaxHighlight();
	}

	const char *step = NULL, *note = "";
	size_t len = 0;
	const char *err = editorWriteFile(E.filename, &len, &note, &step);
	if (err) {
		editorSetStatusMessage("Can't save! %s%s%s", step ? step : "", step ? ": " : "", err);
		if (just_named) { // so the next Ctrl-s asks again instead of being stuck with a bad name
			free(E.filename);
			E.filename = NULL;
		}
		return;
	}
	E.saved_id = editorStateId();
	E.dirty = 0;
	E.readonly = 0;
	editorSetStatusMessage("%zu bytes written to disk%s", len, note);
}

/*** find ***/ 
static char *find_q = NULL; // the query while the search prompt is open, NULL otherwise
static int msg_sticky = 0; // a question is waiting for an answer, dont let it time out
static char *last_search = NULL; // for vi's n & N
static int find_qlen = 0;
static int find_cur_row = -1, find_cur_cx = -1; // the match we're sitting on, -1 = none
static char find_status[48] = ""; // "match 2/13 | " for the status bar

static int findIn(const char *s, int n, int from) { // next match at or after from that doesnt cut a character in half, -1 if none
	while (from + find_qlen <= n) {
		const char *p = memmem(s + from, n - from, find_q, find_qlen);
		if (!p) break;
		int at = (int)(p - s);
		if (charSnap(s, n, at) == at && charSnap(s, n, at + find_qlen) == at + find_qlen) return at;
		from = at + 1;
	}
	return -1;
}

static int findRowNext(int y, int lim, int incl) { // first match in a line at cx > lim (>= if incl), -1 if none. always scans from col 0 so counting & jumping agree
	int n;
	const char *s = buf_get_line(E.text, y, &n);
	for (int at = findIn(s, n, 0); at >= 0; at = findIn(s, n, at + find_qlen))
		if (incl ? at >= lim : at > lim) return at;
	return -1;
}

static int findRowPrev(int y, int lim) { // last match in a line at cx < lim, -1 if none
	int n, last = -1;
	const char *s = buf_get_line(E.text, y, &n);
	for (int at = findIn(s, n, 0); at >= 0 && at < lim; at = findIn(s, n, at + find_qlen))
		last = at;
	return last;
}

static int findStep(int dir, int row, int cx, int incl, int *orow, int *ocx) { // next / prev match from (row, cx), wraps around the file
	int r;
	if (dir > 0) {
		if ((r = findRowNext(row, cx, incl)) >= 0) { *orow = row; *ocx = r; return 1; }
		static lines it;
		const char *s;
		int n, rr = row + 1;
		linesFrom(&it, rr);
		for (int i = 1; i <= E.numrows; i++, rr++) { // last lap lands on the start row again, picks up whatever was left of it
			if (rr >= E.numrows) { rr = 0; linesFrom(&it, 0); }
			if (!linesNext(&it, &s, &n)) break;
			if ((r = findIn(s, n, 0)) >= 0) { *orow = rr; *ocx = r; return 1; }
		}
	} else {
		if ((r = findRowPrev(row, cx)) >= 0) { *orow = row; *ocx = r; return 1; }
		for (int i = 1; i <= E.numrows; i++) {
			int rr = ((row - i) % E.numrows + E.numrows) % E.numrows;
			if ((r = findRowPrev(rr, 1 << 30)) >= 0) { *orow = rr; *ocx = r; return 1; }
		}
	}
	return 0;
}

void editorFindCallback(char *query, int key) {
	static int start_row = -1, start_cx = 0; // where the cursor was when the search began, typing finds the first match from there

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
		start_cx = (E.cy < E.numrows) ? E.cx : 0;
	}

	int dir = 0;
	if (key == ARROW_RIGHT || key == ARROW_DOWN) dir = 1;
	else if (key == ARROW_LEFT || key == ARROW_UP) dir = -1;

	int row, cx, found;
	if (dir && find_cur_row >= 0) found = findStep(dir, find_cur_row, find_cur_cx, 0, &row, &cx);
	else found = findStep(1, start_row, start_cx, 1, &row, &cx); // typing / backspacing: first match from where we started

	if (found) {
		find_cur_row = row;
		find_cur_cx = cx;
		E.cy = row;
		E.cx = cx;
		E.rowoff = E.numrows; // forces the scroll to put the match on screen
		int end = editorRowCxToRx(editorRow(row), cx + find_qlen);
		if (end > E.coloff + E.screencols) E.coloff = end - E.screencols; // whole word visible, not just its first letter
	} else find_cur_row = -1;

	int total = 0, idx = 0; // every match in the file, and which one we're on
	static lines it;
	const char *s;
	int n;
	linesFrom(&it, 0);
	for (int r = 0; found && linesNext(&it, &s, &n); r++) { // found nothing = nothing to count
		for (int at = findIn(s, n, 0); at >= 0; at = findIn(s, n, at + find_qlen)) {
			total++;
			if (find_cur_row >= 0 && (r < find_cur_row || (r == find_cur_row && at <= find_cur_cx))) idx++;
		}
	}
	if (total) snprintf(find_status, sizeof(find_status), "match %d/%d | ", idx, total);
	else snprintf(find_status, sizeof(find_status), "no match | ");
}

void editorFind() {
	int saved_cx = E.cx, saved_cy = E.cy;
	int saved_rowoff = E.rowoff, saved_coloff = E.coloff;

	char *query = editorPrompt("Search: %s (Use ESC/Arrows/Enter)", editorFindCallback, 0);

	if (query) {
		free(last_search);
		last_search = query;
	} else {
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

static int abAppendClip(abuf *ab, const char *s, int max) { // as much of s as fits in max columns, control & junk bytes become ?. returns the width used
	int n = (int)strlen(s), used = 0;
	for (int i = 0; i < n; ) {
		int next = charNext(s, n, i), w = charCols(s, n, i, used);
		unsigned int cp;
		int bad = s[i] == '\t' || !utf8Decode(s + i, n - i, &cp) || isCtrlCp(cp) || isMark(s + i, n - i);
		if (bad) w = 1;
		if (used + w > max) break;
		if (bad) abAppend(ab, "?", 1);
		else abAppend(ab, s + i, next - i);
		used += w;
		i = next;
	}
	return used;
}

/*** replace & go to line ***/
// matches never span lines & the replacement is typed in a prompt, so line numbers stay put the whole time
static int replaceNext(int *y, int *x, int *wrapped, int sy, int sx) { // next match from (y, x), going once around the file from (sy, sx)
	while (1) {
		if (!*wrapped && *y >= E.numrows) { *wrapped = 1; *y = 0; *x = 0; }
		if (*wrapped && *y > sy) return 0;
		int n;
		const char *s = buf_get_line(E.text, *y, &n);
		if (*wrapped && *y == sy && sx < n) n = sx; // only what was before the start
		int at = findIn(s, n, *x);
		if (at >= 0) { *x = at; return 1; }
		(*y)++;
		*x = 0;
	}
}

static int replaceInLine(int y, int *x, int limit, const char *with) { // every match from *x on in one go, *x ends up after the last one
	int n, first = -1, last = 0, count = 0, wlen = (int)strlen(with);
	const char *s = buf_get_line(E.text, y, &n);
	if (limit >= 0 && limit < n) n = limit;
	abuf out = ABUF_INIT;
	for (int at = findIn(s, n, *x); at >= 0; at = findIn(s, n, at + find_qlen)) {
		if (first < 0) first = at;
		else if (at > last) abAppend(&out, s + last, at - last);
		if (wlen) abAppend(&out, with, wlen);
		last = at + find_qlen;
		count++;
	}
	if (count) {
		size_t pos = editorPos(y, first);
		editorBufDelete(pos, last - first);
		editorBufInsert(pos, out.b, out.len);
		*x = first + out.len;
	}
	abFree(&out);
	return count;
}

void editorReplace() { // Ctrl-r: find, ask what to put there, then y / n / a / q on each one
	int saved_cx = E.cx, saved_cy = E.cy, saved_rowoff = E.rowoff, saved_coloff = E.coloff;
	char *query = editorPrompt("Replace: %s (ESC to cancel)", editorFindCallback, 0);
	char *with = NULL;
	if (query) {
		find_q = query; // highlighting on, same as search
		find_qlen = (int)strlen(query);
		int found = 0, n;
		for (int r = 0; r < E.numrows && !found; r++) {
			const char *line = buf_get_line(E.text, r, &n);
			found = findIn(line, n, 0) >= 0;
		}
		find_q = NULL;
		if (found) with = editorPrompt("Replace with: %s (Enter on nothing deletes, ESC cancels)", NULL, 1);
		else editorSetStatusMessage("Not found: %s", query);
	}
	if (!with) {
		free(query);
		E.cx = saved_cx; E.cy = saved_cy; E.rowoff = saved_rowoff; E.coloff = saved_coloff;
		return;
	}
	find_q = query;
	int sy = E.cy < E.numrows ? E.cy : 0, sx = E.cy < E.numrows ? E.cx : 0; // the search left us on the first match to ask about

	int y = sy, x = sx, wrapped = 0, all = 0, count = 0;
	while (replaceNext(&y, &x, &wrapped, sy, sx)) {
		int limit = wrapped && y == sy ? sx : -1;
		if (all) {
			count += replaceInLine(y, &x, limit, with);
			E.cy = y;
			E.cx = x;
			y++;
			x = 0;
			if (wrapped && y > sy) break;
			continue;
		}
		E.cy = y;
		E.cx = x;
		find_cur_row = y;
		find_cur_cx = x;
		editorSetStatusMessage("Replace this one? y = yes, n = no, a = all the rest, q = stop");
		msg_sticky = 1;
		editorRefreshScreen();
		int c = editorGetKey();
		msg_sticky = 0;
		if (c == 'q' || c == '\x1b') break;
		if (c == 'a') all = 1; // this one goes with the rest
		else if (c == 'n') x += find_qlen;
		else if (c == 'y') {
			size_t pos = editorPos(y, x);
			editorBufDelete(pos, find_qlen);
			editorBufInsert(pos, with, strlen(with));
			if (wrapped && y == sy) sx += (int)strlen(with) - find_qlen; // the stopping point moved along
			x += (int)strlen(with);
			E.cx = x;
			count++;
		}
	}

	find_q = NULL;
	find_cur_row = -1;
	find_status[0] = '\0';
	free(query);
	free(with);
	editorSnapCursor();
	editorSetStatusMessage("Replaced %d occurrence%s", count, count == 1 ? "" : "s");
}

static void editorJumpTo(int line) { // 0 based, clamped, lands in the middle of the screen
	if (line >= E.numrows) line = E.numrows - 1;
	if (line < 0) line = 0;
	E.cy = line;
	E.cx = 0;
	E.rowoff = line > E.screenrows / 2 ? line - E.screenrows / 2 : 0;
	wrap_segoff = 0;
}

void editorGotoLine() {
	char *s = editorPrompt("Go to line: %s (ESC to cancel)", NULL, 0);
	if (!s) return;
	char *end;
	long n = strtol(s, &end, 10);
	if (end == s || *end) editorSetStatusMessage("Not a line number: %s", s);
	else editorJumpTo(n > E.numrows ? E.numrows : (int)(n < 1 ? 0 : n - 1));
	free(s);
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

// print one character (may be multi-byte UTF-8, 1 or 2 columns wide)
static void mdChar(mdctx *m, const char *s, int len) {
	unsigned int cp;
	int ok = utf8Decode(s, len, &cp), w = charCols(s, len, 0, m->col);
	if (*s == '\t') w = 1;
	if (m->limit && m->col + w > m->limit) return; // table cell is full, the rest gets clipped instead of wrecking the row
	if (m->col + w > m->width) mdWrap(m);
	if (ok && isCtrlCp(cp)) s = " ", len = 1; // never leak control bytes
	else if (!ok || isMark(s, len)) s = "?", len = 1;
	mdPut(m, s, len);
	m->col += w;
}

static int mdCharLen(const char *s) { // bytes in the character at s
	return charNext(s, (int)strnlen(s, 64), 0);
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
		if (len > 255) len = charSnap(a, len, 255);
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
			else { adv = mdCharLen(p); v = charCols(p, adv, 0, 0); }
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
		char *p = editorRender(end);
		while (*p == ' ') p++;
		if (!mdIsTableRow(p)) break;
		end++;
	}

	int colw[MD_MAX_COLS] = {0};
	int ncols = 0;
	char cells[MD_MAX_COLS][256];

	for (int r = start; r < end; r++) {
		if (r == start + 1) continue; // skip separator row
		char *p = editorRender(r);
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
		char *p = editorRender(r);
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
		char *s = editorRender(i);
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
		           mdIsTableSep(editorRender(i + 1) + strspn(editorRender(i + 1), " "))) {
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
static int sel_cache_row = -2, sel_r0 = 0, sel_r1 = 0; // selected bytes of one row, so drawing doesnt redo the math per char
static char *clip = NULL; // our own clipboard, osc52 copies it to the system one too
static int clip_lines = 0; // holds whole lines, vi's p puts those on their own line
static size_t cliplen = 0;

static int selRange(int *sx, int *sy, int *ex, int *ey) { // sorted + clamped ends of the selection, 0 if theres nothing selected
	if (!sel_on || E.numrows == 0) return 0;
	int ax = sel_ax, ay = sel_ay, bx = E.cx, by = E.cy;
	if (ay > by || (ay == by && ax > bx)) { int t = ax; ax = bx; bx = t; t = ay; ay = by; by = t; }
	if (vi_mode == VI_VISUAL_LINE) {
		if (ay >= E.numrows) ay = E.numrows - 1;
		if (by >= E.numrows) by = E.numrows - 1;
		*sx = 0; *sy = ay; *ex = 0; *ey = by + 1;
		return 1;
	}
	if (ay >= E.numrows) { ay = E.numrows - 1; ax = editorRow(ay)->size; } // cursor can sit on the phantom line after the last one
	if (by >= E.numrows) { by = E.numrows - 1; bx = editorRow(by)->size; }
	const erow *a = editorRow(ay), *b = editorRow(by);
	ax = charSnap(a->chars, a->size, ax); // clamps too
	bx = charSnap(b->chars, b->size, bx);
	if (vi_mode == VI_VISUAL) { // vi takes the character under the far end too
		if (bx < b->size) bx = charNext(b->chars, b->size, bx);
		else if (by + 1 < E.numrows) { by++; bx = 0; }
	}
	if (ay == by && ax == bx) return 0;
	*sx = ax; *sy = ay; *ex = bx; *ey = by;
	return 1;
}

static int selActive() {
	int a, b, c, d;
	return selRange(&a, &b, &c, &d);
}

static int selCell(int filerow, int off) { // is this byte of this row selected?
	if (!sel_on) return 0;
	if (filerow != sel_cache_row) {
		int sx, sy, ex, ey;
		sel_cache_row = filerow;
		sel_r0 = sel_r1 = 0;
		if (selRange(&sx, &sy, &ex, &ey) && filerow >= sy && filerow <= ey) {
			sel_r0 = filerow == sy ? sx : 0;
			sel_r1 = filerow == ey ? ex : editorRow(filerow)->size;
		}
	}
	return off >= sel_r0 && off < sel_r1;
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
	size_t from = editorPos(sy, sx), total = editorPos(ey, ex) - from;
	char *buf = malloc(total + 1);
	buf_read(E.text, from, total, buf);
	buf[total] = '\0';
	*len = total;
	return buf;
}

static void selDelete() { // removes the selected text, cursor lands where it started
	int sx, sy, ex, ey;
	if (!selRange(&sx, &sy, &ex, &ey)) { sel_on = sel_marking = 0; return; }
	size_t from = editorPos(sy, sx), to = editorPos(ey, ex);
	editorBufDelete(from, to - from);
	E.cx = sx;
	E.cy = sy;
	editorSnapCursor();
	sel_on = sel_marking = 0;
}

static void editorInsertText(const char *s, size_t len) { // raw insert (paste), no autoindent / hard wrap / tab conversion
	if (E.cy == E.numrows) editorInsertRow(E.numrows, "", 0);
	size_t pos = editorPos(E.cy, E.cx);
	editorBufInsert(pos, s, len);
	buf_pos_to_line_col(E.text, pos + len, &E.cy, &E.cx);
	editorSnapCursor();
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

static void setClip(char *t, size_t len) { // takes over t
	clip_lines = 0;
	free(clip);
	clip = t;
	cliplen = len;
	if (cfg_osc52) clipToTerminal();
}

static int editorCopy() { // returns 1 if something got copied
	size_t len;
	char *t = selGet(&len);
	if (!t) {
		editorSetStatusMessage("Nothing selected (Shift+arrows or Ctrl-b, then Ctrl-c)");
		return 0;
	}
	setClip(t, len);
	if (vi_mode == VI_VISUAL_LINE) clip_lines = 1;
	editorSetStatusMessage("Copied %zu bytes", len);
	return 1;
}

static void editorCutLine() { // Ctrl-k with nothing selected takes the whole line, newline & all
	if (E.cy >= E.numrows) return;
	size_t from = editorPos(E.cy, 0), len = editorPos(E.cy + 1, 0) - from;
	char *t = bufMem(NULL, len + 1);
	buf_read(E.text, from, len, t);
	t[len] = '\0';
	setClip(t, len);
	clip_lines = 1;
	editorBufDelete(from, len);
	E.cx = 0;
	editorSetStatusMessage("Cut line (Ctrl-v puts it back)");
}

/*** search highlight ***/
static unsigned char *find_mask = NULL; // per byte of one row: 0 nothing, 1 a match, 2 the match we're on
static int find_mask_cap = 0, find_mask_row = -2;

static int findCell(int filerow, int off) {
	if (!find_q) return 0;
	const erow *row = editorRow(filerow);
	if (filerow != find_mask_row) { // mark every match of this row once, drawing then just looks cells up
		if (row->size + 1 > find_mask_cap) {
			find_mask_cap = row->size + 64;
			find_mask = realloc(find_mask, find_mask_cap);
		}
		memset(find_mask, 0, find_mask_cap);
		for (int at = findIn(row->chars, row->size, 0); at >= 0; at = findIn(row->chars, row->size, at + find_qlen))
			memset(find_mask + at, (filerow == find_cur_row && at == find_cur_cx) ? 2 : 1, find_qlen);
		find_mask_row = filerow;
	}
	return off < row->size ? find_mask[off] : 0;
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

static int cellBg(int filerow, int off, int hl) { // which background this cell gets (selection beats search)
	if (selCell(filerow, off)) return BG_SEL;
	int m = findCell(filerow, off);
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
static int *seg_start = NULL; // the column each wrapped chunk of one line begins at
static int seg_cap = 0;

static int editorRowLayout(erow *row, int cur) { // fills seg_start & returns how many screen rows the line takes. cur = cursor column if its on this line, else -1
	int n = 1, cols = E.screencols;
	if (!seg_cap) seg_start = bufMem(seg_start, sizeof(int) * (seg_cap = 64));
	seg_start[0] = 0;
	for (dcell d = { 0, 0, 0, 0 }; cellNext(row, &d); ) {
		if (d.col + d.w - seg_start[n - 1] > cols && d.col > seg_start[n - 1]) { // a wide char that doesnt fit moves down whole
			if (n + 2 > seg_cap) seg_start = bufMem(seg_start, sizeof(int) * (seg_cap *= 2)); // +2: the cursor may add one
			seg_start[n++] = d.col;
		}
	}
	if (cur >= 0 && cur - seg_start[n - 1] >= cols) seg_start[n++] = cur; // cursor parked just past a full line needs its own empty row
	return n;
}

void editorScrollWrapped() { // editorScroll() but counting in screen rows, no sideways scrolling in here
	E.rx = 0;
	if (E.cy < E.numrows) E.rx = editorRowCxToRx(editorRow(E.cy), E.cx);
	E.coloff = 0;

	if (E.cy < E.rowoff) { E.rowoff = E.cy; wrap_segoff = 0; }
	if (E.cy - E.rowoff >= E.screenrows) { E.rowoff = E.cy - E.screenrows + 1; wrap_segoff = 0; } // far jump, dont lay out every line in between
	int cseg = 0, ccol = 0; // which chunk of its line the cursor sits in, and where in it
	if (E.cy < E.numrows) {
		int n = editorRowLayout(editorRow(E.cy), E.rx);
		while (cseg + 1 < n && seg_start[cseg + 1] <= E.rx) cseg++;
		ccol = E.rx - seg_start[cseg];
	}

	int vrow = cseg; // cursors screen row = all the chunks of the lines above it (from rowoff) + its own chunk
	for (int r = E.rowoff; r < E.cy && r < E.numrows; r++) vrow += editorRowLayout(editorRow(r), -1);
	vrow -= wrap_segoff; // top line might only be half shown
	while (vrow >= E.screenrows && E.rowoff < E.cy) { // cursor fell off the bottom, push the top line out
		vrow -= editorRowLayout(editorRow(E.rowoff), -1) - wrap_segoff;
		wrap_segoff = 0;
		E.rowoff++;
	}

	if (E.rowoff == E.cy) { // cursor line is the top line, a line taller than the screen has to scroll inside itself
		if (cseg < wrap_segoff) wrap_segoff = cseg;
		if (cseg >= wrap_segoff + E.screenrows) wrap_segoff = cseg - E.screenrows + 1;
		vrow = cseg - wrap_segoff;
	}

	wrap_crow = vrow;
	wrap_ccol = ccol;
}

static void editorDrawSpan(abuf *ab, erow *row, int filerow, int from, int width) { // the part of a line that lands in columns [from, from + width)
	int curr_color = -1;
	int in_sel = 0;
	dcell cell = { 0, 0, 0, 0 };
	if (row->plain) cell.off = cell.col = from; // straight to the left edge
	while (cellNext(row, &cell)) {
		const dcell *d = &cell;
		if (d->col + d->w <= from) continue;
		if (d->col >= from + width) break;
		int hl = row->hl[d->off];
		int want = cellBg(filerow, d->off, hl);
		if (want != in_sel) { bgEmit(ab, want); in_sel = want; }

		if (d->col < from || d->col + d->w > from + width) { // half a wide char hanging off the edge, blanks instead
			for (int k = d->col; k < d->col + d->w; k++) if (k >= from && k < from + width) abAppend(ab, " ", 1);
			continue;
		}

		const char *s = row->chars + d->off;
		unsigned int cp = 0;
		int ok = utf8Decode(s, row->size - d->off, &cp);
		int tab = *s == '\t';
		if (!tab && (!ok || isCtrlCp(cp) || isMark(s, row->size - d->off))) { // control chars as ^X symbols, junk bytes & stray marks as ?
			char sym = (ok && cp <= 26) ? '@' + cp : '?';
			abAppend(ab, "\x1b[7m", 4);
			abAppend(ab, &sym, 1);
			abAppend(ab, "\x1b[m", 3);
			in_sel = 0; // that reset every attribute, background included
			if (curr_color != -1) {
				char buf[16];
				int clen = snprintf(buf, sizeof(buf), "\x1b[%dm", curr_color);
				abAppend(ab, buf, clen);
			}
			continue;
		}

		if (hl == HL_NORMAL) {
			if (curr_color != -1) {
				abAppend(ab, "\x1b[39m", 5);
				curr_color = -1;
			}
		} else {
			int color = editorSyntaxToColor(hl);
			if (color != curr_color) {
				curr_color = color;
				char buf[16];
				int clen = snprintf(buf, sizeof(buf), "\x1b[%dm", color);
				abAppend(ab, buf, clen);
			}
		}
		if (tab) abAppend(ab, " ", 1);
		else abAppend(ab, s, d->len);
	}
	if (in_sel) bgEmit(ab, 0);
	abAppend(ab, "\x1b[39m", 5);
}

static const char *welcome_art[] = {
	"▄████████▄  ░░▒█▌      ▀▀▀▀ ░░▒████▄████▌      ░░▒██████ ░░▒████▄   ▀▀▀▀ ███████████ ░░▒██████▄ ░░▒██████▄",
	"████▄▄  ██  ░▒▒█▌      ░░▒█ ░▒▒██████████      ░▒▒█ ▀███ ░▒▒█▀████  ░░▒█ ███ ▒██▌███ ░▒▒██▌████ ░▒▒█  ████",
	"▐██████▄ ▀  ░▒██▌      ░▒▒█ ░▒███▀██▀████      ░▒██▄▄▄   ░▒██ ▐███▌ ░▒▒█     ▒▒█▌    ░▒███▌████ ░▒██▄████▌",
	" ▀▀▀▀ ███▄  ▒▒██▌▄▄▄▄  ░▒██ ▒▒███ ██ ████      ▒▒██▀▀▀   ▒▒██ ▐███▌ ░▒██     ░▒█▌    ▒▒███▌████ ▒▒█████▀▀",
	"░▒██ ▄████▌ ▒███▌▀███▌ ▒▒██ ▒████ ██ ████      ▒███ ▄███ ▒███▄████  ▒▒██     ░▒▒▌    ▒████▌████ ▒███▀████▄",
	"░████████▀  █████████▌ ▒███ █████ ██ ████      █████████ ███████▀   ▒███     ░░▒▌    ▀████████▀ ████  ▀███▄"
};

static int welcomeTextWidth(const char *s) {
	int len = (int)strlen(s), width = 0;
	for (int i = 0; i < len;) {
		int next = charNext(s, len, i);
		width += charCols(s, len, i, width);
		i = next;
	}
	return width;
}

static int welcomeArtWidth(void) {
	static int width = 0;
	if (!width) {
		for (size_t i = 0; i < sizeof(welcome_art) / sizeof(welcome_art[0]); i++) {
			int n = welcomeTextWidth(welcome_art[i]);
			if (n > width) width = n;
		}
	}
	return width;
}

static void editorDrawCentered(abuf *ab, const char *s, int width, int offset) {
	int available = E.screencols - offset;
	if (available <= 0 || width <= 0) return;
	int left = (available - width) / 2;
	int skip = left < 0 ? -left : 0;
	if (left < 0) left = 0;
	for (int i = 0; i < left; i++) abAppend(ab, " ", 1);
	int len = (int)strlen(s), col = 0;
	for (int i = 0; i < len;) {
		int next = charNext(s, len, i);
		int width = charCols(s, len, i, col);
		if (col >= skip && col + width <= skip + available) abAppend(ab, s + i, next - i);
		i = next;
		col += width;
	}
}

static void editorDrawWelcomeRow(abuf *ab, int screenrow) {
	abAppend(ab, TILDE_COLOR "~" COLOR_RESET, strlen(TILDE_COLOR "~" COLOR_RESET));
	int art_rows = (int)(sizeof(welcome_art) / sizeof(welcome_art[0]));
	int splash_rows = art_rows + 2;
	int top = 0, skip = 0;
	if (E.screenrows >= splash_rows) top = (E.screenrows - splash_rows) / 2;
	else skip = splash_rows - E.screenrows;
	int row = screenrow - top + skip;

	if (row >= 0 && row < art_rows) {
		editorDrawCentered(ab, welcome_art[row], welcomeArtWidth(), 1);
	} else if (row == art_rows + 1) {
		char version[64];
		snprintf(version, sizeof(version), "version %s", SLIM_VERSION);
		editorDrawCentered(ab, version, welcomeTextWidth(version), 1);
	}
}

void editorDrawRowsWrapped(abuf *ab) { // editorDrawRows() but long lines carry on to the next screen row
	int screenrow = 0;
	int filerow = E.rowoff;
	int seg = wrap_segoff; // only the top line can start midway

	while (screenrow < E.screenrows) {
		if (filerow >= E.numrows) {
			if (E.numrows == 0) editorDrawWelcomeRow(ab, screenrow);
			else abAppend(ab, TILDE_COLOR "~" COLOR_RESET, strlen(TILDE_COLOR "~" COLOR_RESET));
			abAppend(ab, "\x1b[K", 3);
			abAppend(ab, "\r\n", 2);
			screenrow++;
			continue;
		}
		erow *row = editorRow(filerow);
		int segs = editorRowLayout(row, filerow == E.cy ? E.rx : -1);
		for (; seg < segs && screenrow < E.screenrows; seg++, screenrow++) {
			int end = seg + 1 < segs ? seg_start[seg + 1] : seg_start[seg] + E.screencols;
			editorDrawSpan(ab, row, filerow, seg_start[seg], end - seg_start[seg]);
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
	if (E.cy < E.numrows) E.rx = editorRowCxToRx(editorRow(E.cy), E.cx); // setting E.rx to its proper val

	if (E.cy < E.rowoff) E.rowoff = E.cy; // checks if the cursor is above the visible window
	if (E.cy >= E.rowoff + E.screenrows) E.rowoff = E.cy - E.screenrows + 1; // checks if the cursor is past the bottom visible window
	int w = 1; // a wide char under the cursor has to be fully on screen
	const erow *cur = editorRow(E.cy);
	if (cur && E.cx < cur->size) w = charCols(cur->chars, cur->size, E.cx, E.rx);
	if (E.rx < E.coloff) E.coloff = E.rx;
	if (E.rx + w > E.coloff + E.screencols) E.coloff = E.rx + w - E.screencols;
}

void editorDrawRows(abuf *ab) { // drawing a column of tildes like vim
	if (wrap_mode == WRAP_SOFT) { editorDrawRowsWrapped(ab); return; } // soft wrap has its own drawing
	int row;
	/* write(STDOUT_FILENO, "~", 1);
    	   if (row < E.screenrows - 1) {
     		 if (writeAll(STDOUT_FILENO, "\r\n", 2) == -1) {}
    	} */
	for (row = 0; row < E.screenrows; row++) {
		int filerow = row + E.rowoff;
		if (filerow >= E.numrows) {
			if (E.numrows == 0) editorDrawWelcomeRow(ab, row);
			else abAppend(ab, TILDE_COLOR "~" COLOR_RESET, strlen(TILDE_COLOR "~" COLOR_RESET));
		} else editorDrawSpan(ab, editorRow(filerow), filerow, E.coloff, E.screencols); // displaying the chars of text buffer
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
		int filerow = E.rowoff, seg = wrap_segoff, sr = 0;
		while (sr < E.screenrows) {
			if (filerow >= E.numrows) { map[sr++] = -1; continue; }
			int segs = editorRowLayout(editorRow(filerow), filerow == E.cy ? E.rx : -1);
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
	int len = 0;
	if (cfg_modal) len = abAppendClip(ab, vi_mode == VI_INSERT ? "-- INSERT -- " : vi_mode == VI_VISUAL ? "-- VISUAL -- " : vi_mode == VI_VISUAL_LINE ? "-- VISUAL LINE -- " : "-- NORMAL -- ", E.screencols);
	len += abAppendClip(ab, E.filename ? E.filename : "[No Name]", E.screencols - len < 20 ? E.screencols - len : 20);
	char which[32] = "";
	if (ndocs > 1) snprintf(which, sizeof(which), " [%d/%d]", curdoc + 1, ndocs);
	snprintf(status, sizeof(status), " - %d lines %s%s%s%s", E.numrows, E.dirty ? "(modified)" : " ", E.readonly ? " [read-only]" : "", E.crlf ? " [crlf]" : "", which);
	int rlen = snprintf(rstatus, sizeof(rstatus), "%s%s%s | %d/%d", find_status, mdIsMarkdown() ? (md_on ? "Ctrl-p = edit | " : "Ctrl-p = preview | ") : "", md_on? "preview" : E.syntax ? E.syntax->filetype : "no ft", E.cy + 1, E.numrows);
	len += abAppendClip(ab, status, E.screencols - len);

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
	if (E.statusmsg[0] && (msg_sticky || time(NULL) - E.statusmsg_time < 4)) // display the message only if it is less than 4 seconds old
		abAppendClip(ab, E.statusmsg, E.screencols);
}

void editorRefreshScreen() { // clearing the screen
	/* write(STDOUT_FILENO, "\x1b[2J", 4); // writing 4 bytes out to the terminal. 1st: \x1b - escape char or 27 in decimal. other 3: [2J - J: erase in display to clear the screen, args comes before the command - 2: means clearing the entire screen. <esc>[1J clears the screen up to where the cursor is, and <esc>[0J clears the screen from the cursor up to the end of the screen (0 is default - <esc>[J).
	if (writeAll(STDOUT_FILENO, "\x1b[H", 3) == -1) {} // repositioning to top-left corner to draw the editor interface. H - cursor position, 2 arg: row no & col no(centre for 80x24 will be <esc>[12;40H).
	if (writeAll(STDOUT_FILENO, "\x1b[H", 3) == -1) {} 
	editorDrawRows(); */
	editorUpdateGutter(); // line number column eats into screencols
	if (row_cached > 4096 && !md_on) editorDropRows(); // lots of scrolling around, start the cache over (the preview reads every line every time)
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

	if (writeAll(STDOUT_FILENO, ab.b, ab.len) == -1) {} // nothing to do if the terminal is gone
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
char *editorPrompt(char *prompt, void (*callback)(char *, int), int empty_ok) {
	size_t bufsize = 128;
	char *buf = malloc(bufsize);
	size_t buflen = 0;
	buf[0] = '\0';

	while (1) {
		editorSetStatusMessage(prompt, buf);
		msg_sticky = 1;
		editorRefreshScreen();
	
		int c = editorGetKey();
		if (c == DEL_KEY || c == CTRL_KEY('h') || c == BACKSPACE) {
			if (buflen != 0) buf[buflen = charPrev(buf, buflen, buflen)] = '\0';
		} else if (c == '\x1b') {
			editorSetStatusMessage("");
			if (callback) callback(buf, c);
			free(buf);
			msg_sticky = 0;
			return NULL;
		} else if (c == '\r') {
				if (buflen != 0 || empty_ok) {
					editorSetStatusMessage("");
					if (callback) callback(buf, c);
					msg_sticky = 0;
				return buf;
				}
		} else if ((c >= 32 && c < 127) || c == KEY_UTF8) {
			char ch = c;
			const char *s = c == KEY_UTF8 ? key_text : &ch;
			int n = c == KEY_UTF8 ? key_len : 1;
			if (buflen + n >= bufsize) {
				bufsize *= 2;
				buf = realloc(buf, bufsize);
			}
			memcpy(buf + buflen, s, n);
			buflen += n;
			buf[buflen] = '\0';
		}

		if (callback) callback(buf,c);
	}
}


// up, down & paging keep the same character count, not the same byte offset. take it BEFORE changing E.cy
static int editorCharIndex() {
	const erow *row = editorRow(E.cy);
	int nth = 0;
	for (int j = 0; row && j < E.cx && j < row->size; j = charNext(row->chars, row->size, j)) nth++;
	return nth;
}

static void editorSetCharIndex(int nth) { // as far as the line goes
	const erow *row = editorRow(E.cy);
	E.cx = 0;
	while (row && nth-- > 0 && E.cx < row->size) E.cx = charNext(row->chars, row->size, E.cx);
}

void editorMoveCursor(int key) { // alowing user to move the cursor using wasd
	const erow *row = editorRow(E.cy); // NULL = not on an actual line
	int nth = (key == ARROW_UP || key == ARROW_DOWN) ? editorCharIndex() : 0;
	
	switch (key) {
		case ARROW_LEFT:
			if (row && E.cx != 0) E.cx = charPrev(row->chars, row->size, E.cx);
			else if (E.cy > 0) { // allowing to move to the end of prev line if user presses <- at the beginning of a line
				E.cy--;
				E.cx = editorRow(E.cy)->size;
			} 
			return;
		case ARROW_RIGHT:
			if (row && E.cx < row ->size) E.cx = charNext(row->chars, row->size, E.cx); // check whether we are at the left end of the line
			else if (row && E.cx == row->size) { //allowing user to go to beginning of the next line when pressed -> at the end of a line
				E.cy++;
				E.cx = 0;
			}
			return;
		case ARROW_UP:
			if (E.cy != 0) E.cy--;
			break;
		case ARROW_DOWN:
			if(E.cy < E.numrows) E.cy++;
			break;
	}

	editorSetCharIndex(nth); // snapping cursor to eol, the new line may be shorter
}

void editorSelectMove(int c) { // shift+arrows: anchor where the cursor was, then just move it
	if (!sel_on) { sel_on = 1; sel_ax = E.cx; sel_ay = E.cy; }
	switch (c) {
		case SEL_LEFT: editorMoveCursor(ARROW_LEFT); break;
		case SEL_RIGHT: editorMoveCursor(ARROW_RIGHT); break;
		case SEL_UP: editorMoveCursor(ARROW_UP); break;
		case SEL_DOWN: editorMoveCursor(ARROW_DOWN); break;
		case SEL_HOME: E.cx = 0; break;
		case SEL_END: if (E.cy < E.numrows) E.cx = editorRow(E.cy)->size; break;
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
	if (c == '\r' || c == '\t' || c == KEY_UTF8 || (c >= 32 && c < 127)) { // typing replaces the selection
		if (selActive()) selDelete();
		else sel_on = sel_marking = 0;
	}
	return 0;
}

/*** vi mode ***/
// only with `modal = on`. in normal mode letters are commands, the Ctrl- keys work the same in every mode.
// viKey() returns 0 for whatever it leaves to the usual handler
static int vi_count = 0; // the 3 in 3j
static int vi_op = 0, vi_opcount = 0; // a d, c or y waiting for its motion
static int vi_g = 0; // saw the first g of gg
static int vi_r = 0; // r is waiting for its character
static int vi_find_pending = 0, vi_obj_pending = 0;
static char vi_last_find[8];
static int vi_last_find_len = 0, vi_last_find_dir = 0, vi_last_find_till = 0;

enum { M_EXCL, M_INCL, M_LINE }; // does a motion take the char it lands on, or whole lines
enum { VI_REPEAT_PASTE = -1 };

typedef struct viToken {
	int key;
	size_t len;
	char *text;
} viToken;

typedef struct viTokenList {
	viToken *v;
	size_t n, cap;
} viTokenList;

typedef struct viRecipe {
	viTokenList command, input;
	int active, inserting, changed, valid;
	char find[8];
	int find_len, find_dir, find_till;
	char *clip;
	size_t cliplen;
	int clip_lines, has_clip;
} viRecipe;

static viRecipe vi_record, vi_last;
static int vi_replaying = 0;

static void viReset() { vi_count = vi_op = vi_opcount = vi_g = vi_r = vi_find_pending = vi_obj_pending = 0; }

static void viTokenClear(viTokenList *list) {
	for (size_t i = 0; i < list->n; i++) free(list->v[i].text);
	free(list->v);
	memset(list, 0, sizeof(*list));
}

static void viRecipeClear(viRecipe *r) {
	viTokenClear(&r->command);
	viTokenClear(&r->input);
	free(r->clip);
	memset(r, 0, sizeof(*r));
}

static void viTokenAdd(viTokenList *list, int key, const char *text, size_t len) {
	if (list->n == list->cap) {
		list->cap = list->cap ? list->cap * 2 : 16;
		list->v = bufMem(list->v, list->cap * sizeof(*list->v));
	}
	viToken *token = &list->v[list->n++];
	token->key = key;
	token->len = len;
	token->text = NULL;
	if (len) {
		token->text = bufMem(NULL, len);
		memcpy(token->text, text, len);
	}
}

static void viRecordKey(viTokenList *list, int c) {
	if (c == KEY_UTF8) viTokenAdd(list, c, key_text, (size_t)key_len);
	else viTokenAdd(list, c, NULL, 0);
}

static void viRecordStart(int c, int count) {
	if (vi_replaying) return;
	viRecipeClear(&vi_record);
	vi_record.active = vi_record.valid = 1;
	if (count > 1) {
		char digits[16];
		int n = snprintf(digits, sizeof(digits), "%d", count);
		for (int i = 0; i < n; i++) viRecordKey(&vi_record.command, digits[i]);
	}
	viRecordKey(&vi_record.command, c);
	if (c == 'p' || c == 'P') {
		vi_record.has_clip = clip != NULL;
		vi_record.cliplen = cliplen;
		vi_record.clip_lines = clip_lines;
		if (clip) {
			vi_record.clip = bufMem(NULL, cliplen + 1);
			memcpy(vi_record.clip, clip, cliplen);
			vi_record.clip[cliplen] = '\0';
		}
	}
}

static void viRecordFinish(void) {
	if (vi_record.active && vi_record.changed && vi_record.valid) {
		viRecipeClear(&vi_last);
		vi_last = vi_record;
		memset(&vi_record, 0, sizeof(vi_record));
		vi_last.find_len = vi_last_find_len;
		vi_last.find_dir = vi_last_find_dir;
		vi_last.find_till = vi_last_find_till;
		memcpy(vi_last.find, vi_last_find, sizeof(vi_last.find));
	} else viRecipeClear(&vi_record);
}

static void viRecordInsert(int c) {
	if (!vi_record.active || !vi_record.inserting || vi_replaying || c == '\x1b') return;
	if (c == KEY_UTF8) viRecordKey(&vi_record.input, c);
	else if (c == CTRL_KEY('v')) {
		if (clip) viTokenAdd(&vi_record.input, VI_REPEAT_PASTE, clip, cliplen);
	}
	else if (c == '\r' || c == '\t' || c == BACKSPACE || c == CTRL_KEY('h') || c == DEL_KEY
			|| (c >= 32 && c < 127)) viRecordKey(&vi_record.input, c);
	else vi_record.valid = 0;
}

static void viInsert() {
	vi_mode = VI_INSERT;
	sel_on = sel_marking = 0;
}

static int viLine(int y) { // clamped to a real line
	if (y >= E.numrows) y = E.numrows - 1;
	return y < 0 ? 0 : y;
}

static int viFirstChar(int y) {
	const erow *row = editorRow(y);
	return row ? leadLen(row) : 0;
}

static void viClamp() { // in normal mode the cursor sits on a character, never past the last one
	E.cy = viLine(E.cy);
	const erow *row = editorRow(E.cy);
	if (!row) E.cx = 0;
	else if (E.cx >= row->size) E.cx = charPrev(row->chars, row->size, row->size);
}

static int viClass(int y, int x) { // 0 = space or end of line, 1 = word, 2 = punctuation
	const erow *row = editorRow(y);
	unsigned int cp;
	if (!row || x >= row->size || row->chars[x] == ' ' || row->chars[x] == '\t') return 0;
	if (!utf8Decode(row->chars + x, row->size - x, &cp)) return 2;
	return cp == '_' || iswalnum((wint_t)cp) ? 1 : 2;
}

static int viStep(int *y, int *x, int dir) { // one character on, the end of a line counts as one. 0 = nowhere left to go
	const erow *row = editorRow(*y);
	if (!row) return 0;
	if (dir > 0) {
		if (*x < row->size) *x = charNext(row->chars, row->size, *x);
		else if (*y + 1 < E.numrows) { (*y)++; *x = 0; }
		else return 0;
	} else {
		if (*x > 0) *x = charPrev(row->chars, row->size, *x);
		else if (*y > 0) { (*y)--; *x = editorRow(*y)->size; }
		else return 0;
	}
	return 1;
}

static void viWordRun(int y, int *x, int dir) { // to the far end of the word we're in
	const erow *row = editorRow(y);
	int cls = viClass(y, *x);
	while (row) {
		int next = dir > 0 ? charNext(row->chars, row->size, *x) : charPrev(row->chars, row->size, *x);
		if (next == *x || viClass(y, next) != cls) break;
		*x = next;
	}
}

static void viWord(int *y, int *x, int key) { // one w, b or e
	if (key == 'w') {
		int cls = viClass(*y, *x);
		while (cls && viClass(*y, *x) == cls && viStep(y, x, 1)) {}
		while (!viClass(*y, *x) && viStep(y, x, 1))
			if (*x == 0 && !editorRow(*y)->size) break; // an empty line counts as a word
		return;
	}
	int dir = key == 'b' ? -1 : 1;
	if (!viStep(y, x, dir)) return;
	while (!viClass(*y, *x)) {
		if (key == 'b' && *x == 0 && editorRow(*y) && !editorRow(*y)->size) return;
		if (!viStep(y, x, dir)) return;
	}
	viWordRun(*y, x, dir);
}

static int viFindMove(int dir, int till, int n, int y, int *x) {
	const erow *row = editorRow(y);
	if (!row || !vi_last_find_len) return 0;
	int scan = *x, found = -1;
	while (n-- > 0) {
		int p = scan;
		if (dir > 0) {
			p = charNext(row->chars, row->size, p);
			while (p < row->size && (p + vi_last_find_len > row->size || memcmp(row->chars + p, vi_last_find, vi_last_find_len)))
				p = charNext(row->chars, row->size, p);
			if (p >= row->size) return 0;
		} else {
			p = charPrev(row->chars, row->size, p);
			while (p > 0 && (p + vi_last_find_len > row->size || memcmp(row->chars + p, vi_last_find, vi_last_find_len)))
				p = charPrev(row->chars, row->size, p);
			if (p + vi_last_find_len > row->size || memcmp(row->chars + p, vi_last_find, vi_last_find_len)) return 0;
		}
		found = p;
		scan = found;
	}
	*x = till ? (dir > 0 ? charPrev(row->chars, row->size, found) : charNext(row->chars, row->size, found)) : found;
	return 1;
}

static int viEscaped(const char *s, int at) {
	int n = 0;
	while (at > 0 && s[--at] == '\\') n++;
	return n & 1;
}

static void viTextOffsets(size_t from, size_t to, int *y1, int *x1, int *y2, int *x2) {
	buf_pos_to_line_col(E.text, from, y1, x1);
	buf_pos_to_line_col(E.text, to, y2, x2);
}

static int viTextObject(int prefix, int object, int count, int *y1, int *x1, int *y2, int *x2, int *kind) {
	const erow *row = editorRow(E.cy);
	int around = prefix == 'a';
	if (!row || !E.numrows) return 0;

	if (object == 'w') {
		if (!row->size) return 0;
		int at = E.cx < row->size ? E.cx : charPrev(row->chars, row->size, row->size);
		int cls = viClass(E.cy, at), start = at, end = charNext(row->chars, row->size, at);
		while (start > 0) {
			int prev = charPrev(row->chars, row->size, start);
			if (viClass(E.cy, prev) != cls) break;
			start = prev;
		}
		while (end < row->size && viClass(E.cy, end) == cls) end = charNext(row->chars, row->size, end);
		for (int n = 1; n < count; n++) {
			int next = end;
			while (next < row->size && viClass(E.cy, next) == 0) next = charNext(row->chars, row->size, next);
			if (next >= row->size) break;
			end = charNext(row->chars, row->size, next);
			while (end < row->size && viClass(E.cy, end) == viClass(E.cy, next)) end = charNext(row->chars, row->size, end);
		}
		if (around) {
			int tail = end;
			while (tail < row->size && viClass(E.cy, tail) == 0) tail = charNext(row->chars, row->size, tail);
			if (tail > end) end = tail;
			else while (start > 0) {
				int prev = charPrev(row->chars, row->size, start);
				if (viClass(E.cy, prev) != 0) break;
				start = prev;
			}
		}
		viTextOffsets(editorPos(E.cy, start), editorPos(E.cy, end), y1, x1, y2, x2);
		*kind = M_EXCL;
		return 1;
	}

	if (object == 'p') {
		int start = E.cy, end = E.cy, blank = blankRow(row);
		while (start > 0 && !!blankRow(editorRow(start - 1)) == !!blank) start--;
		while (end + 1 < E.numrows && !!blankRow(editorRow(end + 1)) == !!blank) end++;
		for (int n = 1; n < count; n++) {
			int next = end + 1;
			while (next < E.numrows && blankRow(editorRow(next))) next++;
			if (next >= E.numrows) break;
			end = next;
			while (end + 1 < E.numrows && !blankRow(editorRow(end + 1))) end++;
		}
		if (around) {
			int tail = end + 1;
			while (tail < E.numrows && blankRow(editorRow(tail))) tail++;
			if (tail > end + 1) end = tail - 1;
			else while (start > 0 && blankRow(editorRow(start - 1))) start--;
		}
		*y1 = start; *y2 = end; *x1 = *x2 = 0; *kind = M_LINE;
		return 1;
	}

	if (object == '"' || object == '\'' || object == '`') {
		int open = -1, close = -1;
		for (int p = 0; p < row->size; p = charNext(row->chars, row->size, p)) {
			if (row->chars[p] != object || viEscaped(row->chars, p)) continue;
			if (open < 0) open = p;
			else {
				close = p;
				if (E.cx >= open && E.cx <= close) break;
				open = close;
				close = -1;
			}
		}
		if (open < 0 || close < 0) return 0;
		int from = around ? open : charNext(row->chars, row->size, open);
		int to = around ? charNext(row->chars, row->size, close) : close;
		if (from == to) return 0;
		viTextOffsets(editorPos(E.cy, from), editorPos(E.cy, to), y1, x1, y2, x2);
		*kind = M_EXCL;
		return 1;
	}

	char open = object, close = object;
	if (object == '(' || object == ')') { open = '('; close = ')'; }
	else if (object == '[' || object == ']') { open = '['; close = ']'; }
	else if (object == '{' || object == '}') { open = '{'; close = '}'; }
	else return 0;

	int at_close = E.cx < row->size && row->chars[E.cx] == close;
	int depth = at_close ? 1 : 0, oy = -1, ox = -1;
	for (int y = E.cy; y >= 0 && oy < 0; y--) {
		const erow *r = editorRow(y);
		if (!r || !r->size) continue;
		if (y == E.cy && at_close && E.cx == 0) continue;
		int p = y == E.cy ? E.cx : r->size;
		if (p >= r->size) p = charPrev(r->chars, r->size, r->size);
		else if (at_close) p = charPrev(r->chars, r->size, p);
		for (;;) {
			if (r->chars[p] == close) depth++;
			else if (r->chars[p] == open) {
				if (!depth) { oy = y; ox = p; break; }
				depth--;
				if (at_close && !depth) { oy = y; ox = p; break; }
			}
			if (!p) break;
			p = charPrev(r->chars, r->size, p);
		}
	}
	if (oy < 0) return 0;
	depth = 0;
	int cy = -1, cx = -1;
	for (int y = oy; y < E.numrows && cy < 0; y++) {
		const erow *r = editorRow(y);
		int p = y == oy ? ox : 0;
		for (; r && p < r->size; p = charNext(r->chars, r->size, p)) {
			if (r->chars[p] == open) depth++;
			else if (r->chars[p] == close && !--depth) { cy = y; cx = p; break; }
		}
	}
	if (cy < 0) return 0;
	int from_y = oy, from_x = around ? ox : charNext(editorRow(oy)->chars, editorRow(oy)->size, ox);
	int to_y = cy, to_x = around ? charNext(editorRow(cy)->chars, editorRow(cy)->size, cx) : cx;
	viTextOffsets(editorPos(from_y, from_x), editorPos(to_y, to_x), y1, x1, y2, x2);
	*kind = M_EXCL;
	return 1;
}

// moves (y, x) the way motion key c would. returns M_*, or -1 if c isnt a motion
static int viMotion(int c, int n, int counted, int *y, int *x) {
	const erow *row = editorRow(*y);
	switch (c) {
		case 'h': case BACKSPACE: case CTRL_KEY('h'): case ARROW_LEFT:
			while (n-- > 0 && row && *x > 0) *x = charPrev(row->chars, row->size, *x);
			return M_EXCL;
		case 'l': case ' ': case ARROW_RIGHT:
			while (n-- > 0 && row && *x < row->size) *x = charNext(row->chars, row->size, *x);
			return M_EXCL;
		case 'j': case ARROW_DOWN: case 'k': case ARROW_UP: {
			int nth = 0; // same character count on the other line, like the arrows
			for (int j = 0; row && j < *x && j < row->size; j = charNext(row->chars, row->size, j)) nth++;
			*y = viLine(c == 'j' || c == ARROW_DOWN ? *y + n : *y - n);
			row = editorRow(*y);
			*x = 0;
			while (row && nth-- > 0 && *x < row->size) *x = charNext(row->chars, row->size, *x);
			return M_LINE;
		}
		case '0': case HOME_KEY: *x = 0; return M_EXCL;
		case '^': *x = viFirstChar(*y); return M_EXCL;
		case '$': case END_KEY:
			*y = viLine(*y + n - 1);
			row = editorRow(*y);
			*x = row ? row->size : 0;
			return M_EXCL;
		case 'w': case 'b': while (n-- > 0) viWord(y, x, c); return M_EXCL;
		case 'e': while (n-- > 0) viWord(y, x, 'e'); return M_INCL;
		case 'f': case 'F': case 't': case 'T':
			return viFindMove(c == 'f' || c == 't' ? 1 : -1, c == 't' || c == 'T', n, *y, x) ? M_INCL : -1;
		case ';': case ',':
			if (!vi_last_find_dir) return -1;
			return viFindMove(c == ';' ? vi_last_find_dir : -vi_last_find_dir, vi_last_find_till, n, *y, x) ? M_INCL : -1;
		case 'G': case 'g': case '\r':
			if (c == 'G') *y = viLine(counted ? n - 1 : E.numrows - 1);
			else if (c == 'g') *y = viLine(counted ? n - 1 : 0);
			else *y = viLine(*y + n);
			*x = viFirstChar(*y);
			return M_LINE;
	}
	return -1;
}

static void viYank(size_t from, size_t to, int lines) {
	char *t = bufMem(NULL, to - from + 1);
	buf_read(E.text, from, to - from, t);
	t[to - from] = '\0';
	setClip(t, to - from);
	clip_lines = lines;
}

static void viIndent(int op, int y1, int y2) {
	if (y1 > y2) { int t = y1; y1 = y2; y2 = t; }
	y1 = viLine(y1);
	y2 = viLine(y2);
	const char *unit = indentUnit();
	size_t unit_len = strlen(unit);

	for (int y = y1; y <= y2; y++) {
		const erow *row = editorRow(y);
		int lead = leadLen(row);
		if (op == '>') {
			editorBufInsert(editorPos(y, 0), unit, unit_len);
			continue;
		}

		char *indent = NULL, *pair = NULL;
		const char *want = NULL;
		size_t want_len = 0;
		if (op == '<') {
			indent = copyRowIndent(row, lead);
			dropUnit(indent, unit);
			want = indent;
			want_len = strlen(indent);
		} else if (!blankRow(row)) {
			if (y == 0) {
				indent = copyRowIndent(row, lead);
				want = indent;
			} else {
				indent = smartIndent(y - 1, row->chars, row->size, &pair);
				want = pair ? pair : indent;
				while (isWs(want[want_len])) want_len++;
			}
			if (y == 0) want_len = (size_t)lead;
		}

		if (lead != (int)want_len || (want_len && memcmp(row->chars, want, want_len))) {
			editorBufDelete(editorPos(y, 0), (size_t)lead);
			editorBufInsert(editorPos(y, 0), want, want_len);
		}
		free(pair);
		free(indent);
	}

	E.cy = y1;
	E.cx = viFirstChar(E.cy);
	editorSnapCursor();
}

static void viOperate(int op, int y1, int x1, int y2, int x2, int kind) { // d, c or y over what a motion covered
	if (y1 > y2 || (y1 == y2 && x1 > x2)) {
		int t = y1; y1 = y2; y2 = t;
		t = x1; x1 = x2; x2 = t;
	}
	if (!E.numrows) {
		if (op == 'c') viInsert();
		return;
	}
	if (op == '>' || op == '<' || op == '=') {
		viIndent(op, y1, y2);
		return;
	}
	if (kind == M_LINE) {
		size_t from = editorPos(y1, 0), to = editorPos(y2 + 1, 0);
		viYank(from, to, 1);
		if (op == 'y') {
			E.cy = y1;
			editorSetStatusMessage("Yanked %d line%s", y2 - y1 + 1, y2 == y1 ? "" : "s");
			return;
		}
		if (op == 'd') {
			editorBufDelete(from, to - from);
			E.cy = viLine(y1);
			E.cx = viFirstChar(E.cy);
		} else { // cc leaves one empty line behind, indented like the first one was
			const erow *row = editorRow(y1);
			int lead = leadLen(row);
			char *ind = copyRowIndent(row, lead);
			editorBufDelete(from, to - from - 1);
			editorBufInsert(from, ind, lead);
			free(ind);
			E.cy = y1;
			E.cx = lead;
			viInsert();
		}
		return;
	}
	const erow *last = editorRow(y2);
	if (kind == M_INCL && x2 < last->size) x2 = charNext(last->chars, last->size, x2);
	size_t from = editorPos(y1, x1), to = editorPos(y2, x2);
	if (to > from) viYank(from, to, 0);
	E.cy = y1;
	E.cx = x1;
	if (op == 'y') return;
	editorBufDelete(from, to - from);
	if (op == 'c') viInsert();
}

static void viPaste(int after, int n) {
	if (!clip) return;
	if (clip_lines) {
		int y = !E.numrows ? 0 : after ? E.cy + 1 : E.cy;
		while (n-- > 0) editorBufInsert(buf_line_start(E.text, y), clip, cliplen);
		E.cy = y;
		E.cx = viFirstChar(y);
		return;
	}
	const erow *row = editorRow(E.cy);
	if (after && row && row->size) E.cx = charNext(row->chars, row->size, E.cx);
	while (n-- > 0) editorInsertText(clip, cliplen);
	row = editorRow(E.cy);
	if (row) E.cx = charPrev(row->chars, row->size, E.cx); // on the last pasted char
}

static void viReplaceChar(const char *s, int len, int n) { // r
	const erow *row = editorRow(E.cy);
	if (!row) return;
	int end = E.cx, k;
	for (k = 0; k < n && end < row->size; k++) end = charNext(row->chars, row->size, end);
	if (k < n) return; // not that many left, do nothing
	size_t pos = editorPos(E.cy, E.cx);
	editorBufDelete(pos, end - E.cx);
	if (*s == '\n') {
		editorBufInsert(pos, s, 1);
		E.cy++;
		E.cx = 0;
		return;
	}
	for (k = 0; k < n; k++) editorBufInsert(pos + (size_t)k * len, s, len);
	E.cx += (n - 1) * len;
}

static void viJoin() { // J
	if (E.cy + 1 >= E.numrows) return;
	const erow *row = editorRow(E.cy);
	int size = row->size;
	int space = size && row->chars[size - 1] != ' ' && row->chars[size - 1] != '\t';
	const erow *next = editorRow(E.cy + 1);
	int lead = leadLen(next), more = next->size > lead;
	size_t end = editorPos(E.cy, size);
	editorBufDelete(end, 1 + lead);
	if (space && more) editorBufInsert(end, " ", 1);
	E.cx = size;
	editorSnapCursor();
}

static void viSearch(int dir) { // n & N
	if (!last_search || !E.numrows) {
		editorSetStatusMessage("Nothing searched for yet");
		return;
	}
	find_q = last_search;
	find_qlen = (int)strlen(last_search);
	int row, cx;
	if (findStep(dir, viLine(E.cy), E.cx, 0, &row, &cx)) {
		E.cy = row;
		E.cx = cx;
	} else editorSetStatusMessage("Not found: %s", last_search);
	find_q = NULL;
}

static void viWriteCopy(const char *name, int force) { // :w name, the buffer keeps its own name (an unnamed one takes it)
	struct stat st, own;
	int exists = stat(name, &st) == 0;
	if (exists && E.filename && stat(E.filename, &own) == 0 && own.st_dev == st.st_dev && own.st_ino == st.st_ino) {
		editorSave();
		return;
	}
	if (exists && !force) {
		editorSetStatusMessage("%s exists, :w! overwrites it", name);
		return;
	}
	const char *step = NULL, *note = "";
	size_t len = 0;
	const char *err = editorWriteFile(name, &len, &note, &step);
	if (err) {
		editorSetStatusMessage("Can't write %s: %s", name, err);
		return;
	}
	if (!E.filename) {
		E.filename = strdup(name);
		editorSelectSyntaxHighlight();
		E.saved_id = editorStateId();
		E.dirty = 0;
	}
	editorSetStatusMessage("%zu bytes written to %s%s", len, name, note);
}

static void viCommand() { // the : line
	char *line = editorPrompt(":%s", NULL, 0);
	if (!line) return;
	char *cmd = cfgTrim(line), *arg = cmd;
	while (*arg && *arg != ' ') arg++;
	if (*arg) {
		*arg++ = '\0';
		arg = cfgTrim(arg);
	}
	char *end;
	long num = strtol(cmd, &end, 10);
	int bang = *cmd && cmd[strlen(cmd) - 1] == '!';

	if (*cmd && !*end) editorJumpTo(num > E.numrows ? E.numrows : (int)(num < 1 ? 0 : num - 1));
	else if (!strcmp(cmd, "$")) editorJumpTo(E.numrows);
	else if ((!strcmp(cmd, "w") || !strcmp(cmd, "w!")) && *arg) viWriteCopy(arg, bang);
	else if (!strcmp(cmd, "w") || !strcmp(cmd, "w!")) editorSave();
	else if (!strcmp(cmd, "q") || !strcmp(cmd, "q!") || !strcmp(cmd, "qa") || !strcmp(cmd, "qa!")) editorQuit(bang);
	else if (!strcmp(cmd, "wq") || !strcmp(cmd, "x")) {
		if (E.dirty || *cmd == 'w') editorSave();
		if (!E.dirty) editorQuit(0);
	} else if (!strcmp(cmd, "e") && *arg) editorOpenFile(arg);
	else if (!strcmp(cmd, "bn")) editorShowDoc((curdoc + 1) % ndocs);
	else if (!strcmp(cmd, "bp")) editorShowDoc((curdoc + ndocs - 1) % ndocs);
	else if (!strcmp(cmd, "b") && atoi(arg) >= 1 && atoi(arg) <= ndocs) editorShowDoc(atoi(arg) - 1);
	else if (!strcmp(cmd, "bd") && E.dirty) editorSetStatusMessage("Unsaved changes, :bd! closes anyway");
	else if (!strcmp(cmd, "bd") || !strcmp(cmd, "bd!")) editorRemoveDoc(curdoc + 1);
	else editorSetStatusMessage("Not a command: %s %s", cmd, arg);
	free(line);
}

static int viKey(int c);

static void viRepeat(void) {
	if (!vi_last.command.n) return;
	vi_mode = VI_NORMAL;
	sel_on = sel_marking = 0;
	viReset();
	char *saved_clip = clip;
	size_t saved_cliplen = cliplen;
	int saved_clip_lines = clip_lines;
	if (vi_last.has_clip) {
		clip = vi_last.clip ? strdup(vi_last.clip) : NULL;
		cliplen = vi_last.cliplen;
		clip_lines = vi_last.clip_lines;
	}
	int saved_find_len = vi_last_find_len, saved_find_dir = vi_last_find_dir, saved_find_till = vi_last_find_till;
	char saved_find[sizeof(vi_last_find)];
	memcpy(saved_find, vi_last_find, sizeof(saved_find));
	memcpy(vi_last_find, vi_last.find, sizeof(vi_last_find));
	vi_last_find_len = vi_last.find_len;
	vi_last_find_dir = vi_last.find_dir;
	vi_last_find_till = vi_last.find_till;
	vi_replaying = 1;
	for (size_t i = 0; i < vi_last.command.n; i++) {
		viToken *token = &vi_last.command.v[i];
		if (token->key == KEY_UTF8) {
			memcpy(key_text, token->text, token->len);
			key_text[token->len] = '\0';
			key_len = (int)token->len;
		}
		viKey(token->key);
		if (vi_mode == VI_INSERT) break;
	}
	if (vi_mode == VI_INSERT) {
		for (size_t i = 0; i < vi_last.input.n; i++) {
			viToken *token = &vi_last.input.v[i];
			if (token->key == KEY_UTF8) editorInsertStr(token->text, (int)token->len);
			else if (token->key == VI_REPEAT_PASTE) editorInsertText(token->text, token->len);
			else if (token->key == '\r') editorInsertNewline();
			else if (token->key == '\t') editorInsertTab();
			else if (token->key == BACKSPACE || token->key == CTRL_KEY('h')) {
				editorSoftBackspace();
				editorDelChar();
			} else if (token->key == DEL_KEY) {
				editorMoveCursor(ARROW_RIGHT);
				editorDelChar();
			} else if (token->key >= 32 && token->key < 127) editorInsertChar(token->key);
		}
		viKey('\x1b');
	}
	vi_replaying = 0;
	if (vi_last.has_clip) {
		free(clip);
		clip = saved_clip;
		cliplen = saved_cliplen;
		clip_lines = saved_clip_lines;
	}
	memcpy(vi_last_find, saved_find, sizeof(vi_last_find));
	vi_last_find_len = saved_find_len;
	vi_last_find_dir = saved_find_dir;
	vi_last_find_till = saved_find_till;
}

static void viVisual(int c) { // the range is the ordinary selection, selRange() makes it include the far char
	int sx, sy, ex, ey;
	if (c == 'v' && vi_mode == VI_VISUAL_LINE) {
		vi_mode = VI_VISUAL;
		return;
	}
	if (c == 'V' && vi_mode == VI_VISUAL) {
		vi_mode = VI_VISUAL_LINE;
		return;
	}
	if (c == 'v' || c == 'V') {
		sel_on = sel_marking = 0; // editorKey() drops back to normal
		return;
	}
	if (c == 'o') { // hop to the other end
		int x = sel_ax, y = sel_ay;
		sel_ax = E.cx;
		sel_ay = E.cy;
		E.cx = x;
		E.cy = y;
		return;
	}
	if (c == 'd' || c == 'x' || c == 'y' || c == 'c' || c == 's' || c == DEL_KEY) {
		if (selRange(&sx, &sy, &ex, &ey)) {
			int linewise = vi_mode == VI_VISUAL_LINE;
			vi_mode = VI_NORMAL;
			sel_on = sel_marking = 0;
			viOperate(c == 'y' ? 'y' : c == 'c' || c == 's' ? 'c' : 'd', sy, sx, linewise ? ey - 1 : ey, ex, linewise ? M_LINE : M_EXCL);
		} else sel_on = sel_marking = 0;
		return;
	}
	if (c == '>' || c == '<' || c == '=') {
		int y1 = sel_ay < E.cy ? sel_ay : E.cy;
		int y2 = sel_ay > E.cy ? sel_ay : E.cy;
		vi_mode = VI_NORMAL;
		sel_on = sel_marking = 0;
		viOperate(c, y1, 0, y2, 0, M_LINE);
		return;
	}
	viMotion(c, vi_count ? vi_count : 1, vi_count != 0, &E.cy, &E.cx);
}

static void viNormal(int c) {
	int n = vi_count ? vi_count : 1;
	int counted = vi_count != 0;
	const erow *row = editorRow(E.cy);
	int x = E.cx, y = E.cy;

	if (c == 'd' || c == 'c' || c == 'y' || c == '>' || c == '<' || c == '=') {
		if (c != 'y') viRecordStart(c, counted ? n : 0);
		vi_op = c;
		vi_opcount = vi_count;
		vi_count = 0;
		return;
	}
	if (viMotion(c, n, vi_count != 0, &y, &x) >= 0) {
		E.cy = y;
		E.cx = x;
		viReset();
		return;
	}
	viReset();
	switch (c) {
		case 'i': viRecordStart(c, counted ? n : 0); viInsert(); break;
		case 'a':
			viRecordStart(c, counted ? n : 0);
			if (row && row->size) E.cx = charNext(row->chars, row->size, E.cx);
			viInsert();
			break;
		case 'I': viRecordStart(c, counted ? n : 0); E.cx = viFirstChar(E.cy); viInsert(); break;
		case 'A': viRecordStart(c, counted ? n : 0); E.cx = row ? row->size : 0; viInsert(); break;
		case 'o':
			viRecordStart(c, counted ? n : 0);
			viInsert();
			E.cx = row ? row->size : 0;
			editorInsertNewline();
			break;
		case 'O':
			viRecordStart(c, counted ? n : 0);
			viInsert();
			if (E.cy == 0) {
				editorBufInsert(0, "\n", 1);
				E.cx = 0;
			} else {
				E.cy--;
				E.cx = editorRow(E.cy)->size;
				editorInsertNewline();
			}
			break;
		case 'x': case DEL_KEY: case 's':
			viRecordStart(c, counted ? n : 0);
			viMotion('l', n, 0, &y, &x);
			viOperate(c == 's' ? 'c' : 'd', E.cy, E.cx, y, x, M_EXCL);
			break;
		case 'X':
			viRecordStart(c, counted ? n : 0);
			viMotion('h', n, 0, &y, &x);
			viOperate('d', y, x, E.cy, E.cx, M_EXCL);
			break;
		case 'D': case 'C':
			viRecordStart(c, counted ? n : 0);
			viMotion('$', n, 0, &y, &x);
			viOperate(c == 'C' ? 'c' : 'd', E.cy, E.cx, y, x, M_EXCL);
			break;
		case 'S': case 'Y':
			if (c == 'S') viRecordStart(c, counted ? n : 0);
			viOperate(c == 'S' ? 'c' : 'y', E.cy, 0, viLine(E.cy + n - 1), 0, M_LINE);
			break;
		case 'p': case 'P': viRecordStart(c, counted ? n : 0); viPaste(c == 'p', n); break;
		case 'u': while (n--) editorUndoRedo(0); break;
		case 'J': for (int k = n > 2 ? n - 1 : 1; k > 0; k--) viJoin(); break; // 3J = three lines into one
		case 'r': viRecordStart(c, counted ? n : 0); vi_r = n; break;
		case 'v':
			viRecordStart(c, counted ? n : 0);
			vi_mode = VI_VISUAL;
			sel_on = sel_marking = 1;
			sel_ax = E.cx;
			sel_ay = E.cy;
			break;
		case 'V':
			viRecordStart(c, counted ? n : 0);
			vi_mode = VI_VISUAL_LINE;
			sel_on = sel_marking = 1;
			sel_ax = E.cx;
			sel_ay = E.cy;
			break;
		case '/': editorFind(); break;
		case 'n': viSearch(1); break;
		case 'N': viSearch(-1); break;
		case ':': viCommand(); break;
		case '.': viRepeat(); break;
	}
}

static int viKey(int c) {
	if (vi_mode == VI_INSERT) {
		if (c != '\x1b') return 0;
		vi_mode = VI_NORMAL;
		sel_on = sel_marking = 0;
		const erow *row = editorRow(E.cy);
		if (row && E.cx > 0) E.cx = charPrev(row->chars, row->size, E.cx);
		viReset();
		return 1;
	}
	if (c == '\x1b') {
		vi_mode = VI_NORMAL;
		sel_on = sel_marking = 0;
		viReset();
		return 1;
	}
	if (vi_record.active && !vi_record.inserting && !vi_replaying) {
		if (c < 32 && c != BACKSPACE && c != CTRL_KEY('h')) vi_record.valid = 0;
		viRecordKey(&vi_record.command, c);
	}
	int text = c == '\r' || c == '\t' || (c >= 32 && c < 127) || c == KEY_UTF8;
	if (vi_r) {
		char ch = c == '\r' ? '\n' : (char)c;
		if (c == KEY_UTF8) viReplaceChar(key_text, key_len, vi_r);
		else if (text) viReplaceChar(&ch, 1, vi_r);
		viReset();
		return 1;
	}
	if (vi_obj_pending) {
		int prefix = vi_obj_pending, count = vi_count ? vi_count : 1;
		if (vi_op && vi_opcount) count *= vi_opcount;
		int y1, x1, y2, x2, kind;
		vi_obj_pending = 0;
		if (!viTextObject(prefix, c, count, &y1, &x1, &y2, &x2, &kind)) {
			viReset();
			return 1;
		}
		if (vi_op) {
			int op = vi_op;
			viReset();
			viOperate(op, y1, x1, y2, x2, kind);
		} else {
			viReset();
			sel_on = sel_marking = 1;
			sel_ax = x1;
			sel_ay = y1;
			if (kind == M_LINE) {
				vi_mode = VI_VISUAL_LINE;
				E.cy = y2;
				E.cx = 0;
			} else {
				vi_mode = VI_VISUAL;
				if (x2) {
					E.cy = y2;
					E.cx = charPrev(editorRow(E.cy)->chars, editorRow(E.cy)->size, x2);
				} else if (y2 > 0) {
					E.cy = y2 - 1;
					E.cx = editorRow(E.cy)->size;
				} else {
					E.cy = y2;
					E.cx = x2;
				}
			}
		}
		return 1;
	}
	if (vi_find_pending) {
		if (!text) { viReset(); return 1; }
		int cmd = vi_find_pending;
		if (c == KEY_UTF8) {
			vi_last_find_len = key_len;
			memcpy(vi_last_find, key_text, (size_t)key_len);
		} else {
			vi_last_find_len = 1;
			vi_last_find[0] = (char)c;
		}
		vi_last_find_dir = cmd == 'f' || cmd == 't' ? 1 : -1;
		vi_last_find_till = cmd == 't' || cmd == 'T';
		vi_find_pending = 0;
		c = cmd;
	} else if (c == 'f' || c == 'F' || c == 't' || c == 'T') {
		vi_find_pending = c;
		return 1;
	}
	if ((vi_op || vi_mode == VI_VISUAL || vi_mode == VI_VISUAL_LINE) && (c == 'i' || c == 'a')) {
		vi_obj_pending = c;
		return 1;
	}
	if (!text && c != BACKSPACE && c != CTRL_KEY('h') && c != DEL_KEY && c != HOME_KEY && c != END_KEY
			&& c != ARROW_LEFT && c != ARROW_RIGHT && c != ARROW_UP && c != ARROW_DOWN) {
		viReset();
		return 0; // Ctrl- keys, page up & down, shift selection, paste
	}
	if ((c >= '1' && c <= '9') || (c == '0' && vi_count)) {
		if (vi_count < 1000000) vi_count = vi_count * 10 + c - '0';
		return 1;
	}
	if (vi_g) {
		vi_g = 0;
		if (c != 'g') { viReset(); return 1; }
	} else if (c == 'g') {
		vi_g = 1;
		return 1;
	}

	if (vi_mode == VI_VISUAL || vi_mode == VI_VISUAL_LINE) {
		viVisual(c);
		viReset();
		return 1;
	}
	if (selActive() && (c == 'd' || c == 'x' || c == 'y' || c == 'c')) { // a shift+arrow selection
		int sx, sy, ex, ey;
		selRange(&sx, &sy, &ex, &ey);
		sel_on = sel_marking = 0;
		viOperate(c == 'x' ? 'd' : c, sy, sx, ey, ex, M_EXCL);
		viReset();
		return 1;
	}
	sel_on = sel_marking = 0;

	if (!vi_op) {
		viNormal(c);
		return 1;
	}
	// finishing an operator
	int op = vi_op;
	int counted = vi_count || vi_opcount;
	int n = (vi_count ? vi_count : 1) * (vi_opcount ? vi_opcount : 1);
	int y = E.cy, x = E.cx, kind;
	if (c == op) { // repeating an operator applies it to counted lines
		kind = M_LINE;
		y = viLine(E.cy + n - 1);
	} else if (op == 'c' && c == 'w' && viClass(y, x)) { // cw stops at the end of the word, the space stays
		viWordRun(y, &x, 1);
		while (n-- > 1) viWord(&y, &x, 'e');
		kind = M_INCL;
	} else {
		kind = viMotion(c, n, counted, &y, &x);
		if ((op == '>' || op == '<' || op == '=') && kind >= 0) kind = M_LINE;
		if (op != '>' && op != '<' && op != '=' && c == 'w' && y > E.cy && editorRow(E.cy)->size) { // dw on the last word leaves the newline alone
			y--;
			x = editorRow(y)->size;
		}
	}
	viReset();
	if (kind >= 0) viOperate(op, E.cy, E.cx, y, x, kind);
	return 1;
}

void editorHandleKey(int c) { // mapping keypresses to editor operations
	static int quit_times = -1; // real value comes from the rc file so it cant be a static initializer
	if (quit_times < 0) quit_times = SLIM_QUIT_TIMES;

	if (c == CTRL_KEY('z')) { editorSuspend(1); return; } // works in preview mode too
	if (mdHandleKey(c)) return;
	if (cfg_modal && viKey(c)) { quit_times = SLIM_QUIT_TIMES; return; }
	if (c >= SEL_LEFT && c <= SEL_END) { editorSelectMove(c); quit_times = SLIM_QUIT_TIMES; return; }
	if (editorSelectPre(c)) { quit_times = SLIM_QUIT_TIMES; return; }

	switch (c) {
		case '\r': // Enter key
			editorInsertNewline();
			break;
		case CTRL_KEY('q'): {
			int unsaved = editorDirtyCount();
			if (unsaved && quit_times > 0) {
				if (unsaved == 1 && E.dirty) editorSetStatusMessage("WARNING!!! File has unsaved changes. Press Ctrl-q %d more times to quit.", quit_times);
				else editorSetStatusMessage("WARNING!!! %d files have unsaved changes. Press Ctrl-q %d more times to quit.", unsaved, quit_times);
				quit_times--;
				return;
			}
			editorQuit(1);
			break;
		}
		case CTRL_KEY('s'):
			editorSave();
			break;
		case CTRL_KEY('f'):
			editorFind();
			break;
		case PAGE_UP:
		case PAGE_DOWN:
			{
				int nth = editorCharIndex();
				E.cy = c == PAGE_UP ? E.rowoff : E.rowoff + E.screenrows - 1;
				if (E.cy > E.numrows) E.cy = E.numrows;
				editorSetCharIndex(nth);

				int times = E.screenrows;
				while (times--) editorMoveCursor(c ==  PAGE_UP ? ARROW_UP : ARROW_DOWN);
			}
			break;
		case HOME_KEY: // brings the cursor to the beginning of the line
			E.cx = 0; 
			break;
		case END_KEY: // brings the cursor to the end of the current line
			if (E.cy < E.numrows) E.cx = editorRow(E.cy)->size;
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
			if (clip_lines && E.cy == E.numrows) { // cut the last line & put it back, without an extra blank one
				editorBufInsert(buf_size(E.text), clip, cliplen);
				E.cy = E.numrows;
				E.cx = 0;
			} else editorInsertText(clip, cliplen);
			editorSetStatusMessage("Pasted %zu bytes", cliplen);
			break;
		case CTRL_KEY('u'): // undo
		case CTRL_KEY('y'): // redo
			sel_on = sel_marking = 0;
			auto_ws_row = -1;
			editorUndoRedo(c == CTRL_KEY('y'));
			break;
		case CTRL_KEY('r'): // search & replace
			sel_on = sel_marking = 0;
			editorReplace();
			break;
		case CTRL_KEY('g'): // go to line
			sel_on = sel_marking = 0;
			editorGotoLine();
			break;
		case CTRL_KEY('k'): // cut line (or the selection)
			if (!selActive()) {
				sel_on = sel_marking = 0;
				editorCutLine();
			} else if (editorCopy()) selDelete();
			break;
		case CTRL_KEY('d'): // open / switch / close files
			sel_on = sel_marking = 0;
			editorDocMenu();
			break;
		case CTRL_KEY(']'): // next file
			editorShowDoc((curdoc + 1) % ndocs);
			break;
		case CTRL_KEY('e'): // run a shell command, insert what it prints
			editorShellInsert();
			break;
		case CTRL_KEY('a'): // select all
			if (E.numrows) {
				sel_on = 1; sel_ax = 0; sel_ay = 0;
				E.cy = E.numrows - 1;
				E.cx = editorRow(E.cy)->size;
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
		case KEY_UTF8:
			editorInsertStr(key_text, key_len);
			break;
		default:
			if (c >= 128) break; // some special key with nothing to do
			if (vi_mode != VI_INSERT) break; // no stray control bytes from normal mode
			editorInsertChar(c); // any keypress aint mapped to any editor fn will be inserted directly into the text being edited
			break;
	}

	quit_times = SLIM_QUIT_TIMES;
}

void editorKey(int c) { // one key press from start to end
	int kind = U_OTHER;
	if (c == BACKSPACE || c == CTRL_KEY('h') || c == DEL_KEY) kind = U_ERASE;
	else if (c == '\r' || c == '\t' || c == KEY_UTF8 || (c >= 32 && c < 127)) kind = U_TYPE;
	int fresh = c == '\r'; // every line typed is its own step
	int was = vi_mode;
	if (cfg_modal && was == VI_INSERT) viRecordInsert(c);
	if (cfg_modal && was == VI_INSERT) { // like vi, one visit to insert mode is one step
		if (kind != U_OTHER) kind = U_TYPE;
		fresh = 0;
	} else if (cfg_modal) kind = U_OTHER;
	editorUndoBegin(kind, fresh);
	editorHandleKey(c);
	editorSnapCursor(); // whatever the key did, the cursor ends up on a real position
	int changed = undo_open;
	editorUndoEnd();
	if (!cfg_modal) return;
	if (was != VI_INSERT && vi_mode == VI_INSERT && changed) undo_last = U_TYPE; // typing after o or cw joins that step
	if ((vi_mode == VI_VISUAL || vi_mode == VI_VISUAL_LINE) && !sel_on) vi_mode = VI_NORMAL;
	if (vi_mode == VI_NORMAL) viClamp();
	else if ((vi_mode == VI_VISUAL || vi_mode == VI_VISUAL_LINE) && E.cy >= E.numrows) { // PageDown can land below the text
		E.cy = viLine(E.cy);
		editorSnapCursor();
	}
	if (vi_record.active && changed) vi_record.changed = 1;
	if (was != VI_INSERT && vi_mode == VI_INSERT && vi_record.active) vi_record.inserting = 1;
	if (vi_record.active) {
		if (was == VI_INSERT && vi_mode != VI_INSERT) viRecordFinish();
		else if (vi_mode == VI_NORMAL && !vi_op && !vi_g && !vi_r && !vi_find_pending && !vi_obj_pending)
			viRecordFinish();
	}
}

void editorProcessKeypress() {
	editorKey(editorGetKey());
}

/*** open files ***/
// E is the file on screen, the others wait in docs[]. switching swaps the whole struct & keeps the terminal bits

static void editorInitDoc() { // every per file field of E, for an empty unnamed one
	E.cx = E.cy = E.rx = E.rowoff = E.coloff = 0;
	E.text = buf_new();
	E.numrows = 0;
	E.hl_state = NULL;
	E.hl_cap = E.hl_valid = 0;
	memset(&E.undo, 0, sizeof(E.undo));
	memset(&E.redo, 0, sizeof(E.redo));
	E.last_id = E.saved_id = 0;
	E.filename = NULL;
	E.dirty = 0;
	E.crlf = E.bom = E.no_eol = E.readonly = 0;
	E.syntax = NULL;
}

static void editorForgetView() { // state that belongs to the file that was just on screen
	editorDropRows();
	sel_on = sel_marking = 0;
	md_on = md_off = 0;
	wrap_segoff = 0;
	auto_ws_row = -1;
	if (cfg_modal) vi_mode = VI_NORMAL;
	viReset();
}

static void editorTakeDoc(int i) { // docs[i] becomes E
	struct editorConfig next = docs[i];
	next.screenrows = E.screenrows;
	next.screencols = E.screencols;
	next.og_raw = E.og_raw;
	memcpy(next.statusmsg, E.statusmsg, sizeof(E.statusmsg));
	next.statusmsg_time = E.statusmsg_time;
	E = next;
	curdoc = i;
	editorForgetView();
}

static void editorSwapDoc(int i) {
	if (i < 0 || i >= ndocs || i == curdoc) return;
	docs[curdoc] = E;
	editorTakeDoc(i);
}

static void editorAddDoc() { // a new empty one, now on screen
	docs = bufMem(docs, sizeof(*docs) * (ndocs + 1));
	docs[curdoc] = E;
	curdoc = ndocs++;
	editorForgetView();
	editorInitDoc();
}

static void editorRemoveDoc(int then) { // frees the one on screen & shows docs[then] (indexes as before removing)
	editorForgetView();
	buf_free(E.text);
	historyClear(&E.undo);
	historyClear(&E.redo);
	free(E.undo.s);
	free(E.redo.s);
	free(E.hl_state);
	free(E.filename);
	if (ndocs == 1) { // there is always one
		editorInitDoc();
		return;
	}
	memmove(&docs[curdoc], &docs[curdoc + 1], sizeof(*docs) * (ndocs - curdoc - 1));
	ndocs--;
	if (then > curdoc) then--;
	if (then >= ndocs) then = ndocs - 1;
	editorTakeDoc(then);
}

static int editorDirtyCount() {
	int n = 0;
	for (int i = 0; i < ndocs; i++) n += (i == curdoc ? E.dirty : docs[i].dirty) != 0;
	return n;
}

static int editorFindDoc(const char *filename) { // already open? by inode, so two spellings of a path dont open it twice
	struct stat want, have;
	int exists = stat(filename, &want) == 0;
	for (int i = 0; i < ndocs; i++) {
		const char *name = i == curdoc ? E.filename : docs[i].filename;
		if (!name) continue;
		if (!strcmp(name, filename)) return i;
		if (exists && stat(name, &have) == 0 && have.st_dev == want.st_dev && have.st_ino == want.st_ino) return i;
	}
	return -1;
}

static void editorOpenFile(const char *filename) { // in its own buffer, or switches to it
	int i = editorFindDoc(filename);
	if (i >= 0) { editorSwapDoc(i); return; }
	int reuse = !E.filename && !E.dirty && !E.numrows && !E.undo.n; // an untouched blank one gets used up
	int back = curdoc;
	if (!reuse) editorAddDoc();
	const char *err = editorLoad(filename);
	if (!err) return;
	if (!reuse) editorRemoveDoc(back);
	editorSetStatusMessage("Can't open %s: %s", filename, err);
}

static void editorShowDoc(int i) {
	editorSwapDoc(i);
	editorSetStatusMessage("%d/%d %s", curdoc + 1, ndocs, E.filename ? E.filename : "[No Name]");
}

static void editorCloseDoc(int force) {
	if (E.dirty && !force) {
		editorSetStatusMessage("Unsaved changes! Press c again to close anyway");
		msg_sticky = 1;
		editorRefreshScreen();
		int c = editorGetKey();
		msg_sticky = 0;
		if (c != 'c') { editorSetStatusMessage(""); return; }
	}
	editorRemoveDoc(curdoc + 1);
	editorSetStatusMessage("Closed");
}

static void editorDocMenu() { // Ctrl-d
	editorSetStatusMessage("File: o = open, n = next, p = previous, c = close, 1-9 = jump");
	msg_sticky = 1;
	editorRefreshScreen();
	int c = editorGetKey();
	msg_sticky = 0;
	editorSetStatusMessage("");
	if (c == 'o') {
		char *name = editorPrompt("Open: %s (ESC to cancel)", NULL, 0);
		if (name) editorOpenFile(name);
		free(name);
	} else if (c == 'n') editorShowDoc((curdoc + 1) % ndocs);
	else if (c == 'p') editorShowDoc((curdoc + ndocs - 1) % ndocs);
	else if (c == 'c') editorCloseDoc(0);
	else if (c >= '1' && c <= '9' && c - '1' < ndocs) editorShowDoc(c - '1');
}

static void editorQuit(int force) { // leaves slim, unless somethings unsaved
	int n = editorDirtyCount();
	if (n && !force) {
		editorSetStatusMessage("%d unsaved file%s! :q! quits anyway", n, n == 1 ? "" : "s");
		return;
	}
	if (writeAll(STDOUT_FILENO, "\x1b[2J\x1b[H", 7) == -1) {}
	exit(0); // atexit restores the terminal
}

/*** shell command ***/
#define CMD_MAX (16 << 20) // more output than this is surely a mistake (`yes`)

// runs cmd with /bin/sh, collecting stdout & stderr. 0 = it finished, 1 = stopped with Ctrl-c, 2 = too much output, -1 = couldnt start
static int editorRunCommand(const char *cmd, abuf *out, abuf *errs, int *status) {
	int o[2], e[2];
	if (pipe(o) == -1) return -1;
	if (pipe(e) == -1) { close(o[0]); close(o[1]); return -1; }
	pid_t pid = fork();
	if (pid == 0) {
		setsid(); // own session: it cant draw on our screen or read the keyboard, and Ctrl-c can take all of it down
		int null = open("/dev/null", O_RDONLY);
		dup2(null, STDIN_FILENO);
		dup2(o[1], STDOUT_FILENO);
		dup2(e[1], STDERR_FILENO);
		close(null); close(o[0]); close(o[1]); close(e[0]); close(e[1]);
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
	close(o[1]);
	close(e[1]);
	if (pid == -1) { close(o[0]); close(e[0]); return -1; }

	struct pollfd p[3] = { { o[0], POLLIN, 0 }, { e[0], POLLIN, 0 }, { STDIN_FILENO, POLLIN, 0 } };
	int result = 0, done = 0, quiet = 0;
	while (p[0].fd >= 0 || p[1].fd >= 0 || !done) {
		if (sig_term) kill(-pid, SIGKILL); // about to leave, dont leave it running
		editorCheckSignals();
		int got = 0;
		if (poll(p, 3, 50) > 0) {
			for (int i = 0; i < 2; i++) {
				if (p[i].fd < 0 || !p[i].revents) continue;
				char buf[4096];
				ssize_t n = read(p[i].fd, buf, sizeof(buf));
				if (n > 0) {
					got = 1;
					if (i == 0) abAppend(out, buf, (int)n);
					else if (errs->len < 4096) abAppend(errs, buf, (int)n);
				} else if (n == 0 || errno != EINTR) {
					close(p[i].fd);
					p[i].fd = -1;
				}
			}
			if (p[2].revents) { // only Ctrl-c means anything while its running
				char keys[64];
				ssize_t n = read(STDIN_FILENO, keys, sizeof(keys));
				if (n <= 0) p[2].fd = -1;
				else if (memchr(keys, CTRL_KEY('c'), n)) result = 1;
			}
		}
		if (out->len > CMD_MAX) result = 2;
		if (result) { kill(-pid, SIGKILL); break; }
		if (!done && waitpid(pid, status, WNOHANG) != 0) done = 1;
		quiet = got ? 0 : quiet + 1;
		if (done && quiet > 4) break; // the shell is gone but something it left behind holds the pipe open
	}
	while (!done && waitpid(pid, status, 0) == -1 && errno == EINTR) {}
	for (int i = 0; i < 2; i++) if (p[i].fd >= 0) close(p[i].fd);
	return result;
}

static void editorShellInsert() { // Ctrl-e: the output of a command lands at the cursor, one undo step
	char *cmd = editorPrompt("Run: %s (ESC to cancel)", NULL, 0);
	if (!cmd) return;
	editorSetStatusMessage("Running.. (Ctrl-c stops it)");
	msg_sticky = 1;
	editorRefreshScreen();

	abuf out = ABUF_INIT, errs = ABUF_INIT;
	int status = 0;
	int r = editorRunCommand(cmd, &out, &errs, &status);
	msg_sticky = 0;
	free(cmd);

	int n = out.len;
	if (n && out.b[n - 1] == '\n') n--; // `date` mid line shouldnt split it
	if (n && E.crlf) { // the buffer keeps crlf files without the \r
		int w = 0;
		for (int i = 0; i < n; i++)
			if (!(out.b[i] == '\r' && (i + 1 == out.len || out.b[i + 1] == '\n'))) out.b[w++] = out.b[i];
		n = w;
	}

	if (r == 1) editorSetStatusMessage("Stopped, nothing inserted");
	else if (r == 2) editorSetStatusMessage("Over %d MB of output, nothing inserted", CMD_MAX >> 20);
	else if (r < 0) editorSetStatusMessage("Can't run it: %s", strerror(errno));
	else {
		if (n) {
			if (selActive()) selDelete();
			editorInsertText(out.b, n);
		}
		int el = 0; // first line of stderr, thats usually the complaint
		while (el < errs.len && errs.b[el] != '\n') el++;
		if (!WIFEXITED(status) || WEXITSTATUS(status))
			editorSetStatusMessage("Command failed (%d): %.*s", WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status), el, errs.b ? errs.b : "");
		else if (el) editorSetStatusMessage("%.*s", el, errs.b);
		else editorSetStatusMessage("Inserted %d bytes", n);
	}
	abFree(&out);
	abFree(&errs);
}

/*** signals ***/
// handlers only raise a flag (nothing else is safe in there), the real work happens in editorCheckSignals(),
// which the key reading loop calls every time round
static struct termios raw_mode; // what to go back to after being stopped

static void onSignal(int sig) {
	if (sig == SIGWINCH) sig_winch = 1;
	else if (sig == SIGTSTP) sig_tstp = 1;
	else if (sig == SIGCONT) sig_cont = 1;
	else sig_term = sig; // SIGHUP & SIGTERM
}

static void editorCatch(int sig) {
	struct sigaction sa, old;
	if (sig != SIGWINCH && sig != SIGCONT && sigaction(sig, NULL, &old) == 0 && old.sa_handler == SIG_IGN) return; // nohup & co, leave it ignored
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = onSignal;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = SA_RESTART;
	sigaction(sig, &sa, NULL);
}

void editorInitSignals() {
	if (tcgetattr(STDIN_FILENO, &raw_mode) == -1) die("tcgetattr");
#ifndef editorReadKey // libterms reader never looks at the flags, so leave the signals alone under it
	editorCatch(SIGWINCH);
	editorCatch(SIGHUP);
	editorCatch(SIGTERM);
	editorCatch(SIGTSTP);
	editorCatch(SIGCONT);
#endif
}

static int editorInForeground() { return tcgetpgrp(STDIN_FILENO) == getpgrp(); }

static void editorBail(int sig) { // told to quit (or the terminal vanished): save what we can, tidy up, die of that signal
	sig_term = 0;
	abuf notes = ABUF_INIT;
	for (int i = -1; i < ndocs; i++) { // the one on screen first, then the rest
		if (i >= 0) {
			if (i == curdoc) continue;
			editorSwapDoc(i);
		}
		if (!E.dirty) continue;
		const char *path = editorWriteRecovery();
		char msg[PATH_MAX + 320];
		int n = path ? snprintf(msg, sizeof(msg), "slim: unsaved changes are in %s\n", path)
			: snprintf(msg, sizeof(msg), "slim: couldn't write a recovery file for %s\n", E.filename ? E.filename : "[No Name]");
		abAppend(&notes, msg, n < (int)sizeof(msg) ? n : (int)sizeof(msg) - 1);
		E.dirty = 0;
	}
	signal(SIGTTOU, SIG_IGN); // nothing below should be able to stop us
	if (editorInForeground()) { // in the background the screen is somebody elses
		if (writeAll(STDOUT_FILENO, "\x1b[2J\x1b[H", 7) == -1) {}
		disableBracketedPaste();
		disableRaw();
	}
	if (notes.len) fprintf(stderr, "%.*s", notes.len, notes.b);
	signal(sig, SIG_DFL);
	raise(sig); // so whoever started us sees what happened
	_exit(128 + sig);
}

static void editorResize() {
	int rows, cols;
	if (getWindowSize(&rows, &cols) == -1) return; // keep the old size
	E.screenrows = rows > 3 ? rows - 2 : 1;
	E.screencols = term_cols = cols;
	wrap_segoff = 0;
}

static void editorResume() { // back from being stopped: take the terminal again, but only once its ours
	while (!sig_term && !editorInForeground()) { // `bg` or a `kill` while stopped, stay off the screen
		sig_cont = 0;
		raise(SIGTTOU); // stops us till the next SIGCONT
		if (!sig_cont) break; // didnt stop at all (no job control), carry on
	}
	if (sig_term) editorBail(sig_term);
	sig_cont = sig_tstp = 0;
	if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw_mode) == -1) editorBail(SIGHUP);
	if (writeAll(STDOUT_FILENO, "\x1b[?2004h", 8) == -1) {}
	sig_winch = 0;
	editorResize(); // the window couldve been resized meanwhile
}

// Ctrl-Z (ISIG is off so the terminal wont do it for us, its just a byte to us) or a SIGTSTP from outside
static void editorSuspend(int whole_group) {
	struct sigaction dfl, ours;
	disableBracketedPaste();
	if (writeAll(STDOUT_FILENO, "\x1b[2J\x1b[H", 7) == -1) {}
	disableRaw(); // handing the terminal back the way we found it

	memset(&dfl, 0, sizeof(dfl));
	dfl.sa_handler = SIG_DFL;
	sigemptyset(&dfl.sa_mask);
	sigaction(SIGTSTP, &dfl, &ours);
	if (whole_group) kill(0, SIGTSTP); // we freeze right on this line till someone does `fg`
	else raise(SIGTSTP);
	sigaction(SIGTSTP, &ours, NULL);

	editorResume();
}

static void editorCheckSignals() {
	if (sig_term) editorBail(sig_term);
	if (sig_tstp) {
		sig_tstp = 0;
		editorSuspend(0);
		editorRefreshScreen();
	}
	if (sig_cont) { // stopped with SIGSTOP (cant be caught), whoever continued us may have changed the terminal
		editorResume();
		editorRefreshScreen();
	}
	if (sig_winch) {
		sig_winch = 0;
		editorResize();
		editorRefreshScreen();
	}
}

/*** starter config ***/
static const char *rc_default[] = {
#include "slimrc_default.h" // slimrc.example in disguise, the Makefile bakes it
};

static int rcInit() { // --init-config. never clobbers
	const char *env = getenv("SLIMRC"), *home = getenv("HOME");
	char path[PATH_MAX];
	int n;
	if (env && *env) n = snprintf(path, sizeof(path), "%s", env); // thats the one slim would read
	else if (home && *home) n = snprintf(path, sizeof(path), "%s/.slimrc", home);
	else {
		fprintf(stderr, "slim: no $HOME, where would i even put it\n");
		return 1;
	}
	if (n >= (int)sizeof(path)) {
		fprintf(stderr, "slim: config path too long\n");
		return 1;
	}

	int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644); // O_EXCL = urs stays urs
	if (fd == -1) {
		if (errno == EEXIST) fprintf(stderr, "slim: %s is already there, not touching it\n", path);
		else fprintf(stderr, "slim: %s: %s\n", path, strerror(errno));
		return 1;
	}
	int bad = 0;
	for (size_t i = 0; i < sizeof(rc_default) / sizeof(rc_default[0]) && !bad; i++)
		bad = writeAll(fd, rc_default[i], strlen(rc_default[i])) == -1 || writeAll(fd, "\n", 1) == -1;
	if (close(fd) == -1 || bad) {
		fprintf(stderr, "slim: couldnt write %s\n", path);
		unlink(path); // half a config is worse than none
		return 1;
	}
	printf("slim: wrote %s\n", path);
	return 0;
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
	editorInitDoc();
	docs = bufMem(NULL, sizeof(*docs));
	E.statusmsg[0] = '\0';
	E.statusmsg_time = 0;

	if (getWindowSize(&E.screenrows, &E.screencols) == -1) die("getWindowSize");
	E.screenrows = E.screenrows > 3 ? E.screenrows - 2 : 1; // making room for the status & message bars
}

int main(int argc, char *argv[]) {
	if (argc == 2 && !strcmp(argv[1], "--version")) {
		if (printf("slim %s\n", SLIM_VERSION) < 0) return 1;
		return 0;
	}
	if (argc == 2 && !strcmp(argv[1], "--init-config")) return rcInit();
	editorInitLocale();
	cfgLoadAll(); // rc file first, tab stop & co have to be known before the file gets read in
	enableRawDawg();
	if (write(STDOUT_FILENO, "\x1b[?2004h", 8) < 0) {} // bracketed paste on, so a terminal paste arrives as one block instead of fake keypresses
	atexit(disableBracketedPaste);
	initEditor();
	editorInitSignals();
	if (argc >= 2) { // if user passed a filename as cmd line arg, we check it like this and pass it the filename. no arg - blank file
		const char *err = editorLoad(argv[1]);
		if (err) {
			char msg[PATH_MAX + 80];
			snprintf(msg, sizeof(msg), "%s: %s", argv[1], err);
			errno = 0;
			die(msg);
		}
		for (int i = 2; i < argc; i++) editorOpenFile(argv[i]);
		editorSwapDoc(0);
	}
	if (cfg_modal) vi_mode = VI_NORMAL;
		
	if (cfg_err[0]) editorSetStatusMessage("%s", cfg_err); // rc file complained, matters more than the help line
	else if (!E.statusmsg[0]) { // unless opening the file had something to say (a recovery file)
		if (E.readonly) editorSetStatusMessage("File is read-only, Ctrl-s won't be able to save it");
		else if (cfg_modal) editorSetStatusMessage("HELP: i = insert | Esc = back to normal | :w = save | :q = quit");
		else editorSetStatusMessage("HELP: Ctrl-s = Save | Ctrl-q = Quit | Ctrl-f = Find%s", mdIsMarkdown() ? " | Ctrl-p = Preview" : "");
	}

	while (1) {
		editorRefreshScreen();
		editorProcessKeypress();
	}

	return 0;
}
