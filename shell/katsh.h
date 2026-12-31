#ifndef KATSH_H
#define KATSH_H

#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>

/*** globals ***/
extern int interactive;    // input - human typing or coming from a pipe/file
extern int show_ast;
extern int last_status;    // exit status of the last cmd, 0 = all good, anything else = smth went wrong
extern int in_subshell;    // 1 = we're a forked copy of the shell
extern int shell_pid;      // $$ - the pid of the main shell. stays the same inside subshells, thats what POSIX wants
extern int bg_pid;         // $! - pid of the last background job 
extern int cmdsub_seen;    // did the cmd being expanded contain a $(...)? (the status of `x=$(false)` comes from it)
extern int cmdsub_status;  // exit status of the last $(...)

// break, continue, return & exit dont jump anywhere. they set `flow`, & every level of the tree walk checks it on the
// way back up, so each one still gets to free its stuff & put the fds back
typedef enum { FLOW_NONE, FLOW_BREAK, FLOW_CONTINUE, FLOW_RETURN, FLOW_INTR, FLOW_EXIT } Flow;
extern Flow flow;
extern int flow_count;     // `break 2` - how many loops are still left to get out of
extern int loop_depth;     // how many loops we're inside rn
extern int func_depth;     // ...functions
extern int dot_depth;      // ...& sourced files

// set -e, -u, -x & friends
struct options { int a, b, C, e, f, h, m, n, u, v, x, pipefail; };
extern struct options opt;
extern int no_errexit;     // >0 while in an if/while condition, left of && ||, or after ! : a failure there is expected

void shell_fatal(int status); // an error bad enough that a script has to stop. a human just gets the prompt back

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
	T_DSEMI,     // ;;
	T_LESS,      // <
	T_GREAT,     // >
	T_DLESS,     // <<
	T_DLESSDASH, // <<-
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
	char *body; // here-document text, hangs off the delimiter word
	int quoted; // the delimiter had quotes, so the body stays exactly as typed
	int line;   // which line it started on, for $LINENO
} Token;

typedef struct {
	Token *v;
	size_t len, cap;
} TokenList;

typedef enum { LEX_OK, LEX_INCOMPLETE } LexStatus; // INCOMPLETE = open quote or trailing backslash, need another line

LexStatus lex(const char *src, TokenList *out);
const char *lex_heredoc_wait(void); // if lex() is INCOMPLETE cuz of a <<, the delimiter its waiting for, else ""
void toklist_free(TokenList *tl);
void lex_shift_lines(TokenList *tl, int by); // lex() counts from line 1, this moves em to where the text really came from
const char *token_name(TokenType t); // the spelling of an operator, handy for error msgs & the ast printer
size_t lex_construct_end(const char *s, size_t i); // s[i] starts a $(...), ${...} or `...`, gives the index right AFTER it (-1 = never closed)

/*** ast.c ***/
typedef struct Redir {
	TokenType op; // LESS, GREAT, DGREAT, LESSGREAT, LESSAND, GREATAND or CLOBBER
	int fd;       // the fd being redirected (the default one gets filled in by the parser)
	char *target; // a filename, or an fd number / "-" for the dup ones. still quoted & unexpanded!
	char *body;   // << only
	int quoted;   // << only, 1 = dont expand the body
	struct Redir *next;
} Redir;

typedef enum {
	N_SIMPLE, N_PIPELINE, N_AND, N_OR, N_SEQ, N_BACKGROUND,
	N_GROUP,    // { list; }          kids: list
	N_SUBSHELL, // ( list )           kids: list
	N_IF,       // if/elif/else       kids: condition, then, [else] (an elif is just an N_IF sitting in the else spot)
	N_WHILE,    //                    kids: condition, body
	N_UNTIL,    //                    kids: condition, body
	N_FOR,      // argv: name, words  kids: body
	N_CASE,     // argv: the word     kids: items
	N_ITEM,     // argv: patterns     kids: [body]
	N_FUNC      // argv: name         kids: body
} NodeKind;

typedef struct Node {
	NodeKind kind;
	char **assigns; size_t nassigns;   // N_SIMPLE: the NAME=value words in front of the command name
	char **argv; size_t argc;          // N_SIMPLE: the words (still quoted)
	Redir *redirs;                     // N_SIMPLE: in the order they were written, order matters
	int negate;                        // N_PIPELINE: it had a ! in front
	int has_in;                        // N_FOR: there was an `in`, without it the loop goes over "$@"
	int line;                          // N_SIMPLE, N_FOR, N_CASE: the line it started on
	int refs;                          // extra owners. a function body outlives the command that defined it
	struct Node **kids; size_t nkids;  // everything else: AND/OR have 2, PIPELINE & SEQ have n, BACKGROUND has 1
} Node;

Node *node_new(NodeKind kind);
void node_add_assign(Node *n, char *word); // takes ownership of word
void node_add_arg(Node *n, char *word);    // takes ownership of word
void node_add_kid(Node *n, Node *kid);
void node_add_redir(Node *n, Redir *r);
void ast_free(Node *n);
void ast_print(FILE *f, const Node *n);  // one line s-expression, the debugger for the parser
char *ast_text(const Node *n);           // the command written back as shell source (raw words, so quotes survive). it's what `jobs` shows

/*** parser.c ***/
typedef enum { PARSE_OK, PARSE_INCOMPLETE, PARSE_ERROR } ParseStatus;

ParseStatus parse(TokenList *tl, Node **out); // blank input = PARSE_OK with *out == NULL. aliases get spliced into tl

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
// where getopts is: which arg ($OPTIND) & how far into it (for bundled ones like -abc)
struct getopts_pos { int ind, off; };
extern struct getopts_pos getopts_pos;
typedef struct { char **v; size_t n; struct getopts_pos opts; } Params;
Params params_save(void);                     // a function gets its own $1 $2.., these set the old ones aside
void params_restore(Params p);
int set_option(char letter, const char *name, int on); // -e or -o errexit. -1 = dont know that one
extern int cur_line;                          // line of the command running rn, thats $LINENO

// `local`: each function call gets a list of what to put back when it returns
struct local_var;
struct local_var *locals_enter(void);         // hands back the callers list
void locals_leave(struct local_var *outer);   // restores this calls variables
int var_local(const char *name, const char *value); // value NULL = keep the current one. -1 if readonly

typedef struct Alias { char *name, *value; struct Alias *next; } Alias; // a sorted linked list, there are never many
const Alias *alias_find(const char *name);
const Alias *alias_first(void);
void alias_set(const char *name, const char *value);
int alias_unset(const char *name);            // -1 = there was no such alias
void alias_clear(void);

// where commands were found last time, so PATH doesnt get walked again & again (`hash`)
typedef struct CmdPath { char *name, *path; struct CmdPath *next; } CmdPath;
const char *cmdpath_get(const char *name);    // NULL = not remembered
const CmdPath *cmdpath_first(void);
void cmdpath_put(const char *name, const char *path);
void cmdpath_forget(void);

/*** glob.c ***/
// pq[i] != 0 means pat[i] was quoted, so its just a normal char & not a wildcard. pq = NULL: nothing quoted
int glob_match(const char *pat, const unsigned char *pq, const char *s);
int glob_expand(const char *pat, const unsigned char *pq, StrList *out); // appends the matching paths, gives back how many

/*** expand.c ***/
int expand_word(const char *w, StrList *out); // the full thing: tilde, $, `, split, glob, quote removal. -1 = error (already printed)
char *expand_assign(const char *w);           // no split & no glob, for the value in NAME=value. NULL = error
char *expand_one(const char *w, int *ambiguous); // must end up as exactly ONE field (redirection targets). NULL = error
char *expand_pattern(const char *w, unsigned char **quoted); // a case word or pattern, one string. NULL = error
char *expand_heredoc(const char *body);       // $ ` & \ work, nothing else. NULL = error

/*** arith.c ***/
int arith_eval(const char *expr, long long *out); // 0 ok, -1 error (already printed)

/*** redir.c ***/
struct rredir { TokenType op; int fd; char *target; }; // a redirection after expansion. for << the target IS the body
struct saved {
	int fd;    // which fd got redirected
	int saved; // a backup copy of what it pointed to before. -1 = it was closed
};
int expand_redirs(const Redir *list, struct rredir **out, size_t *n); // 0 ok, -1 an expansion failed, -2 ambiguous target
void free_redirs(struct rredir *r, size_t n);
int apply_redirs(const struct rredir *r, size_t n, struct saved *sv, int *nsv); // sv = NULL: no backups
void restore_redirs(struct saved *sv, int n);
int high_fd(int fd); // moves fd up to 10+ & close-on-exec, so it cant collide with the users 0-9

/*** exec.c ***/
int exec_node(Node *n);
int command_substitute(const char *cmd, char **out); // runs cmd in a subshell & grabs its stdout. 0 ok, -1 syntax error
char *find_in_path(const char *name, int mode);      // full path (free it) or NULL. mode is X_OK or R_OK
char *search_path(const char *name, int mode, const char *path); // same thing but u pick the PATH
const char *standard_path(void);                     // the one `command -p` uses
int func_exists(const char *name);
void func_unset(const char *name);

// a simple command after all the expansions are done, this is what actually gets run
struct assign { char *name; char *value; };
struct cmd {
	char **argv; size_t argc;
	struct rredir *redirs; size_t nredirs;
	struct assign *assigns; size_t nassigns;
	int std_path; // command -p
	char *path;   // where the program is, NULL = let execvp find it
};

int ksh_launch(char **argv, const struct cmd *c); // c = NULL when theres nothing to apply (redirs are already on us)

/*** input.c ***/
// where lines come from: the prompt, a script, a -c string. returns an LE_ code, `more` = this continues a command
typedef int (*LineReader)(void *ctx, int more, char **out);
enum { RC_EOF, RC_OK, RC_SYNTAX, RC_INTR };
int read_command(LineReader next, void *ctx, Node **tree); // lines till they add up to one complete command
int run_string(const char *s); // eval, -c & traps. returns the exit status
int run_file(FILE *f);         // scripts & sourced files

/*** trap.c ***/
void traps_init(void);      // notes which signals we were born ignoring
void traps_run(void);       // runs the actions of signals that came in. only ever called from normal code
void traps_exit(void);      // the EXIT trap
void traps_subshell(void);  // a forked shell starts with no caught traps
void traps_child(void);     // right before exec: ignored ones stay ignored
int traps_pending(void);    // the signal number thats waiting to be handled, 0 = none
void trap_note(int sig);    // for handlers that live elsewhere (SIGCHLD)
void interrupt_note(void);  // ctrl-c happened
void on_interrupt(int sig); // the SIGINT handler of an interactive shell
void interrupt_clear(void);
void checkpoint(void);      // a safe spot between commands to deal with whatever came in
extern int trap_status;     // $? from before the trap, a bare `exit` inside one uses it. -1 = not in a trap
int bi_trap(char **args);

/*** test.c ***/
int bi_test(char **args);   // test & [

/*** jobs.c ***/
extern int job_control;                 // 1 = this is the interactive shell that owns the terminal & gives every job its own process group
struct job;
void jobs_init(void);                   // SIGCHLD handler, & when interactive: takes over the terminal
void jobs_monitor(int on);              // set -m / +m
int jobs_have_news(void);               // smth finished or stopped that we havent said yet (set -b)
struct job *job_new(const char *text);  // a job is made before its processes are forked
void job_discard(struct job *j);        // ...and dropped again if the fork failed
void job_add_proc(struct job *j, pid_t pid); // the parent calls it after every fork
void job_child_setup(struct job *j, int fg, int async); // the child calls it right after the fork: group, terminal, signals
int job_wait_fg(struct job *j);         // runs it in the foreground, gives its exit status. a Ctrl-Z leaves it stopped in the table
void job_start_bg(struct job *j);       // lets it run, prints [1] pid
void jobs_reap(void);                   // picks up children that changed state (no waiting)
void jobs_notify(void);                 // "[1]+ Done ..." lines before a prompt
int jobs_pending(void);
int jobs_have_stopped(void);
void jobs_hup_all(void);
int bi_jobs(char **args);
int bi_fg(char **args);
int bi_bg(char **args);
int bi_wait(char **args);
int bi_kill(char **args);
int jobs_changed(void);                  // did a child signal us since the last reap
int signal_number(const char *s);        // TERM, SIGTERM or 15. -1 = no such signal
const char *signal_name(int sig);        // NULL if we dont have a name for it

/*** lineedit.c ***/
// the interactive prompt: editing, history, Ctrl-R, tab completion. only used when stdin & stdout are a real terminal
enum { LE_OK, LE_EOF, LE_INTR }; // a line / Ctrl-D on an empty line / Ctrl-C
int lineedit_enabled(void);
int lineedit_read(const char *prompt, char **out);

/*** history.c ***/
void hist_init(void);                  // loads the history file
void hist_add(const char *line);       // skips blanks & repeats, saves to the file right away
size_t hist_count(void);
const char *hist_get(size_t i);        // 0 = the oldest
int hist_find(const char *needle, size_t start, int dir, size_t *found); // substring search from start, dir -1 older / +1 newer
void hist_clear(void);
void hist_drop_last(void);             // fc takes itself back out
int bi_history(char **args);

/*** complete.c ***/
typedef struct {
	size_t start;   // where the word being completed starts in the line
	StrList repl;   // what the word turns into for each candidate (already escaped)
	StrList show;   // what to print when listing them (just the name)
	char quote;     // the quote the word is inside of, 0 = none
	int kind;       // 0 path, 1 command, 2 variable
} Completion;

int complete_line(const char *line, size_t pos, Completion *c); // number of candidates
void completion_free(Completion *c);
size_t completion_common(const Completion *c); // length of what all the replacements start with

/*** builtins.c ***/
struct builtin {
	const char *name;
	int (*fn)(char **args);
	int special; // POSIX "special" ones: functions cant override em, & `x=1 :` keeps x
};
const struct builtin *find_builtin(const char *name);
const char *builtin_name_at(size_t i); // for tab completion, NULL after the last one
int pwd_is_right(void);                // does $PWD actually point at where we are?

#endif
