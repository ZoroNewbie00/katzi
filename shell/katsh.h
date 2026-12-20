#ifndef KATSH_H
#define KATSH_H

#include <stddef.h>
#include <stdio.h>

/*** globals ***/
extern int interactive;    // input - human typing or coming from a pipe/file
extern int last_status;    // exit status of the last cmd, 0 = all good, anything else = smth went wrong
extern int should_exit;    // exit builtin flips this so the loop can wrap up cleanly
extern int shell_pid;      // $$ - the pid of the main shell. stays the same inside subshells, thats what POSIX wants
extern int bg_pid;         // $! - pid of the last background job 
extern int cmdsub_seen;    // did the cmd being expanded contain a $(...)? (the status of `x=$(false)` comes from it)
extern int cmdsub_status;  // exit status of the last $(...)

/*** mem.c ***/
// every allocation in the shell goes thru these, so swapping in my own allocator later
void *ksh_malloc(size_t n);
void *ksh_realloc(void *p, size_t n);
void ksh_free(void *p);
char *ksh_strdup(const char *s);
char *ksh_strndup(const char *s, size_t n);

// a growable list of strings. v always has a NULL after the last one, so it can go straight into execvp
typedef struct {
	char **v;
	size_t n, cap;
} StrList;

void strlist_add(StrList *l, char *s); // takes ownership of s
char **strlist_take(StrList *l);       // hands over the NULL terminated array, the list is empty after
void strlist_free(StrList *l);

/*** lexer.c ***/
typedef enum {
	T_WORD,      // anything that isnt an operator. quotes are KEPT in the text, they get stripped (quote removal)
	T_IO_NUMBER, // the 2 in `2>file`, only when digits touch the < or >
	T_NEWLINE,
	T_EOF,
	T_PIPE,      // |
	T_AND_IF,    // &&
	T_OR_IF,     // ||
	T_AMP,       // &
	T_SEMI,      // ;
	T_LESS,      // <
	T_GREAT,     // >
	T_DLESS,     // <<
	T_DGREAT,    // >>
	T_LESSAND,   // <&
	T_GREATAND,  // >&
	T_LESSGREAT, // <>
	T_CLOBBER,   // >|
	T_LPAREN,    // (
	T_RPAREN     // )
} TokenType;

typedef struct {
	TokenType type;
	char *text; // only WORD & IO_NUMBER have one, operators are NULL
} Token;

typedef struct {
	Token *v;
	size_t len, cap;
} TokenList;

typedef enum { LEX_OK, LEX_INCOMPLETE } LexStatus; // INCOMPLETE = open quote or trailing backslash, need another line

LexStatus lex(const char *src, TokenList *out);
void toklist_free(TokenList *tl);
const char *token_name(TokenType t); // the spelling of an operator, handy for error msgs & the ast printer
size_t lex_construct_end(const char *s, size_t i); // s[i] starts a $(...), ${...} or `...`, gives the index right AFTER it (-1 = never closed)

/*** ast.c ***/
typedef struct Redir {
	TokenType op; // LESS, GREAT, DGREAT, LESSGREAT, LESSAND, GREATAND or CLOBBER
	int fd;       // the fd being redirected (the default one gets filled in by the parser)
	char *target; // a filename, or an fd number / "-" for the dup ones. still quoted & unexpanded!
	struct Redir *next;
} Redir;

typedef enum { N_SIMPLE, N_PIPELINE, N_AND, N_OR, N_SEQ, N_BACKGROUND } NodeKind;

typedef struct Node {
	NodeKind kind;
	char **assigns; size_t nassigns;   // N_SIMPLE: the NAME=value words in front of the command name
	char **argv; size_t argc;          // N_SIMPLE: the words (still quoted)
	Redir *redirs;                     // N_SIMPLE: in the order they were written, order matters
	int negate;                        // N_PIPELINE: it had a ! in front
	struct Node **kids; size_t nkids;  // everything else: AND/OR have 2, PIPELINE & SEQ have n, BACKGROUND has 1
} Node;

Node *node_new(NodeKind kind);
void node_add_assign(Node *n, char *word); // takes ownership of word
void node_add_arg(Node *n, char *word);    // takes ownership of word
void node_add_kid(Node *n, Node *kid);
void node_add_redir(Node *n, Redir *r);
void ast_free(Node *n);
void ast_print(FILE *f, const Node *n);  // one line s-expression, the debugger for the parser

/*** parser.c ***/
typedef enum { PARSE_OK, PARSE_INCOMPLETE, PARSE_ERROR } ParseStatus;

ParseStatus parse(const TokenList *tl, Node **out); // blank input = PARSE_OK with *out == NULL

/*** vars.c ***/
// the variable table. every var has a value (NULL = declared but not set yet) + an exported & a readonly flag
// the env we got at startup gets imported as exported vars, & the env for children is built from the table
typedef struct Var {
	char *name;
	char *value;
	int exported;
	int readonly;
	struct Var *next; // hash chain
} Var;

void vars_init(char **envp);                  // imports "NAME=value" strings, NULL = nothing
int var_valid_name(const char *s, size_t len);
const Var *var_find(const char *name);
const char *var_get(const char *name);        // NULL if unset
int var_set(const char *name, const char *value, int export_flag); // export_flag: 1 yes, 0 no, -1 leave as is. -1 returned if readonly
int var_unset(const char *name);              // -1 if readonly
void var_export(const char *name);
int var_readonly(const char *name, const char *value); // value NULL = just flag it. -1 if its already readonly & u tried to set it
char **vars_envp(void);                       // fresh "NAME=value" array of the exported ones (sorted), free with envp_free
void envp_free(char **envp);
const Var **vars_sorted(size_t *n);           // every var sorted by name, free() the array (not the vars)

void params_init(const char *arg0);           // $0
const char *param_at(size_t i);               // $1, $2.. NULL when out of range. 0 gives $0
size_t params_count(void);                    // $#
void params_set(char **args, size_t n);       // set -- ...
int params_shift(size_t n);                   // -1 if n > $#

/*** glob.c ***/
// pq[i] != 0 means pat[i] was quoted, so its just a normal char & not a wildcard. pq = NULL: nothing quoted
int glob_match(const char *pat, const unsigned char *pq, const char *s);
int glob_expand(const char *pat, const unsigned char *pq, StrList *out); // appends the matching paths, gives back how many

/*** expand.c ***/
int expand_word(const char *w, StrList *out); // the full thing: tilde, $, `, split, glob, quote removal. -1 = error (already printed)
char *expand_assign(const char *w);           // no split & no glob, for the value in NAME=value. NULL = error
char *expand_one(const char *w);              // must end up as exactly ONE field (redirection targets). NULL = error

/*** exec.c ***/
int exec_node(Node *n);
int command_substitute(const char *cmd, char **out); // runs cmd in a subshell & grabs its stdout. 0 ok, -1 syntax error

// a simple command after all the expansions are done, this is what actually gets run
struct rredir { TokenType op; int fd; char *target; }; // target is expanded
struct assign { char *name; char *value; };
struct cmd {
	char **argv; size_t argc;
	struct rredir *redirs; size_t nredirs;
	struct assign *assigns; size_t nassigns;
};

int ksh_launch(char **argv, const struct cmd *c); // c = NULL when theres nothing to apply (redirs are already on us)

/*** builtins.c ***/
struct builtin {
	const char *name;
	int (*fn)(char **args);
};
const struct builtin *find_builtin(const char *name);

#endif
