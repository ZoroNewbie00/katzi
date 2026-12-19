#ifndef KSH_H
#define KSH_H

#include <stddef.h>
#include <stdio.h>

/*** globals ***/
extern int interactive;    // input - human typing or coming from a pipe/file
extern int last_status;    // exit status of the last cmd, 0 = all good, anything else = smth went wrong
extern int should_exit;    // exit builtin flips this so the loop can wrap up cleanly

/*** mem.c ***/
// every allocation in the shell goes thru these, so swapping in my own allocator later
void *ksh_malloc(size_t n);
void *ksh_realloc(void *p, size_t n);
void ksh_free(void *p);
char *ksh_strdup(const char *s);
char *ksh_strndup(const char *s, size_t n);

/*** lexer.c ***/
typedef enum {
	T_WORD,      // anything that isnt an operator. quotes are KEPT in the text, they get stripped way later (quote removal)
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

/*** ast.c ***/
typedef struct Redir {
	TokenType op; // LESS, GREAT, DGREAT, LESSGREAT, LESSAND, GREATAND or CLOBBER
	int fd;       // the fd being redirected (the default one gets filled in by the parser)
	char *target; // a filename, or an fd number / "-" for the dup ones. still quoted!
	struct Redir *next;
} Redir;

typedef enum { N_SIMPLE, N_PIPELINE, N_AND, N_OR, N_SEQ, N_BACKGROUND } NodeKind;

typedef struct Node {
	NodeKind kind;
	char **argv; size_t argc;          // N_SIMPLE: the words (still quoted)
	Redir *redirs;                     // N_SIMPLE: in the order they were written, order matters
	struct Node **kids; size_t nkids;  // everything else: AND/OR have 2, PIPELINE & SEQ have n, BACKGROUND has 1
} Node;

Node *node_new(NodeKind kind);
void node_add_arg(Node *n, char *word);   // takes ownership of word
void node_add_kid(Node *n, Node *kid);
void node_add_redir(Node *n, Redir *r);
void ast_free(Node *n);
void ast_print(FILE *f, const Node *n);  // one line s-expression, the debugger for the parser

/*** parser.c ***/
typedef enum { PARSE_OK, PARSE_INCOMPLETE, PARSE_ERROR } ParseStatus;

ParseStatus parse(const TokenList *tl, Node **out); // blank input = PARSE_OK with *out == NULL

/*** expand.c ***/
char *unquote(const char *word); // quote removal, returns a fresh string

/*** exec.c ***/
int exec_node(Node *n);
int ksh_launch(char **argv, const Redir *redirs);

/*** builtins.c ***/
struct builtin {
	const char *name;
	int (*fn)(char **args);
};
const struct builtin *find_builtin(const char *name);

#endif
