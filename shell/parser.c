/*** includes ***/
#include <string.h>

#include "katsh.h"

/*** grammar ***/
// recursive descent = one function per grammar rule, each one calls the rules below it
// rules go from loosest to tightest binding, thats what gives the right precedence for free:
//
//   list      : and_or ( (';' | '&' | newline) and_or )*     ->  a ; b & c
//   and_or    : pipeline ( ('&&' | '||') pipeline )*         ->  a && b || c  (left to right, same precedence)
//   pipeline  : ['!'] command ( '|' command )*               ->  ! a | b | c   (the ! flips the exit status of the whole pipeline)
//   command   : ( ASSIGNMENT | WORD | redirection )+        ->  x=1 echo hi > out
//   redirect  : [IO_NUMBER] ( < > >> <> <& >& >| ) WORD
//
// after && || | the next command can sit on the next line, so those skip newlines
// if the input ends right after one of them, we report INCOMPLETE so the reader can ask for more (PS2)

typedef struct {
	const Token *t;
	size_t pos;
	ParseStatus err; // stays PARSE_OK unless something went wrong
} Parser;

static TokenType peek(Parser *p) {
	return p->t[p->pos].type;
}

static void advance(Parser *p) {
	if (p->t[p->pos].type != T_EOF) p->pos++; // never walking past the EOF token
}

static void skip_newlines(Parser *p) {
	while (peek(p) == T_NEWLINE) advance(p);
}

static void syntax_error(Parser *p) { // complaining about whatever token we're stuck on
	const Token *t = &p->t[p->pos];
	const char *what = (t->type == T_WORD || t->type == T_IO_NUMBER) ? t->text : token_name(t->type);
	fprintf(stderr, "ksh: syntax error near unexpected token `%s'\n", what);
	p->err = PARSE_ERROR;
}

static int fail(Parser *p, const char *msg) { // for errors that arent about a specific token
	fprintf(stderr, "ksh: %s\n", msg);
	p->err = PARSE_ERROR;
	return -1;
}

static int is_redir_op(TokenType t) {
	return t == T_LESS || t == T_GREAT || t == T_DGREAT || t == T_LESSGREAT ||
	       t == T_LESSAND || t == T_GREATAND || t == T_CLOBBER;
}

// NAME=value where NAME is a plain valid name (no quotes anywhere in it). only counts BEFORE the command name:
// in `x=1 echo y=2` the first is an assignment & the second is just an argument
static int is_assignment(const char *w) {
	const char *eq = strchr(w, '=');
	return eq && var_valid_name(w, (size_t)(eq - w));
}

static int parse_redir(Parser *p, Node *cmd) {
	int fd = -1;

	if (peek(p) == T_IO_NUMBER) {
		const char *txt = p->t[p->pos].text;
		if (strlen(txt) > 1) // 0-9 only, the shell parks its own saved fds from 10 up (see exec.c)
			return fail(p, "file descriptors above 9 aren't supported");
		fd = txt[0] - '0';
		advance(p);
	}

	TokenType op = peek(p);
	if (op == T_DLESS) return fail(p, "here-documents aren't supported yet");
	if (!is_redir_op(op)) { syntax_error(p); return -1; }
	advance(p);

	if (peek(p) != T_WORD) { syntax_error(p); return -1; } // `echo >` with nothing after it

	Redir *r = ksh_malloc(sizeof(*r));
	r->op = op;
	// no number in front? then its stdin (0) for the input-ish ones & stdout (1) for the rest
	r->fd = fd >= 0 ? fd : (op == T_LESS || op == T_LESSAND || op == T_LESSGREAT) ? 0 : 1;
	r->target = ksh_strdup(p->t[p->pos].text);
	r->next = NULL;
	advance(p);

	node_add_redir(cmd, r);
	return 0;
}

static Node *parse_command(Parser *p) { // words & redirections can be mixed in any order: `> f echo hi` is valid
	Node *n = node_new(N_SIMPLE);

	for (;;) {
		TokenType t = peek(p);
		if (t == T_WORD) {
			const char *w = p->t[p->pos].text;
			if (n->argc == 0 && is_assignment(w)) node_add_assign(n, ksh_strdup(w));
			else node_add_arg(n, ksh_strdup(w));
			advance(p);
		} else if (t == T_IO_NUMBER || t == T_DLESS || is_redir_op(t)) {
			if (parse_redir(p, n) < 0) { ast_free(n); return NULL; }
		} else break;
	}

	if (n->argc == 0 && n->nassigns == 0 && !n->redirs) { // nothing usable here, like the ; in `; ls` or the second | in `a | | b`
		syntax_error(p);
		ast_free(n);
		return NULL;
	}
	return n;
}

static Node *parse_pipeline(Parser *p) {
	// a lone unquoted ! as the FIRST word flips the status. it only means that here, `echo !` & `'!' a` are normal words
	int negate = 0;
	if (peek(p) == T_WORD && strcmp(p->t[p->pos].text, "!") == 0) {
		negate = 1;
		advance(p);
	}

	Node *first = parse_command(p);
	if (!first) return NULL;
	if (peek(p) != T_PIPE && !negate) return first; // just a plain command, no pipeline node needed

	Node *pipe = node_new(N_PIPELINE); // `! cmd` gets one too, thats where the negate flag lives
	pipe->negate = negate;
	node_add_kid(pipe, first);
	while (peek(p) == T_PIPE) {
		advance(p);
		skip_newlines(p);
		if (peek(p) == T_EOF) { p->err = PARSE_INCOMPLETE; ast_free(pipe); return NULL; }
		Node *next = parse_command(p);
		if (!next) { ast_free(pipe); return NULL; }
		node_add_kid(pipe, next);
	}
	return pipe;
}

static Node *parse_and_or(Parser *p) {
	Node *left = parse_pipeline(p);
	if (!left) return NULL;

	while (peek(p) == T_AND_IF || peek(p) == T_OR_IF) {
		NodeKind kind = peek(p) == T_AND_IF ? N_AND : N_OR;
		advance(p);
		skip_newlines(p);
		if (peek(p) == T_EOF) { p->err = PARSE_INCOMPLETE; ast_free(left); return NULL; }
		Node *right = parse_pipeline(p);
		if (!right) { ast_free(left); return NULL; }

		Node *n = node_new(kind); // the old tree becomes the left side, so a && b || c = (a && b) || c
		node_add_kid(n, left);
		node_add_kid(n, right);
		left = n;
	}
	return left;
}

static Node *parse_list(Parser *p) {
	Node *seq = node_new(N_SEQ);
	skip_newlines(p);

	while (peek(p) != T_EOF) {
		Node *n = parse_and_or(p);
		if (!n) { ast_free(seq); return NULL; }

		TokenType t = peek(p);
		if (t == T_AMP) { // `cmd &` wraps it in a background node
			Node *bg = node_new(N_BACKGROUND);
			node_add_kid(bg, n);
			n = bg;
			advance(p);
		} else if (t == T_SEMI || t == T_NEWLINE) advance(p);
		else if (t != T_EOF) { // smth like a stray ) or <<
			syntax_error(p);
			ast_free(n);
			ast_free(seq);
			return NULL;
		}

		node_add_kid(seq, n);
		skip_newlines(p);
	}

	if (seq->nkids == 0) { ast_free(seq); return NULL; } // blank line or just a comment
	if (seq->nkids == 1) { // one command doesnt need a seq wrapper
		Node *only = seq->kids[0];
		seq->nkids = 0;
		ast_free(seq);
		return only;
	}
	return seq;
}

ParseStatus parse(const TokenList *tl, Node **out) {
	Parser p = { tl->v, 0, PARSE_OK };
	*out = parse_list(&p);
	return p.err;
}
