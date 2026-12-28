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
//   command   : simple | compound redirect* | name() compound
//   simple    : ( ASSIGNMENT | WORD | redirection )+         ->  x=1 echo hi > out
//   compound  : { list } | ( list ) | if | while | until | for | case
//   redirect  : [IO_NUMBER] ( < > >> <> <& >& >| << <<- ) WORD
//
// words like `if` `then` `done` `}` are only special where a command could START. `echo if then` is just 3 words
// after && || | the next command can sit on the next line, so those skip newlines
// if the input ends while we still want more (no `fi` yet), we report INCOMPLETE so the reader can ask for more (PS2)

#define MAX_DEPTH 500 // ( ( ( ( ... has to stop somewhere or the recursion eats the whole stack

#define MAX_ALIASES 32     // aliases inside aliases, this deep at most
#define MAX_TOKENS 100000  // & they cant blow the command up past this

typedef struct {
	TokenList *tl;
	const Token *t; // tl->v, re-read after every splice cuz it may have moved
	size_t pos;
	ParseStatus err; // stays PARSE_OK unless something went wrong
	int depth;
	struct { const char *name; size_t end; } active[MAX_ALIASES]; // whose replacement we're inside of, & where it stops
	int nactive;
	size_t check_next; // an alias ending in a blank means the word after it gets checked too
	size_t emptied;    // 1 + the spot where an empty alias vanished, 0 = none
} Parser;

static Node *parse_and_or(Parser *p);
static Node *parse_command(Parser *p);

static TokenType peek(Parser *p) {
	return p->t[p->pos].type;
}

static void advance(Parser *p) {
	if (p->t[p->pos].type != T_EOF) p->pos++; // never walking past the EOF token
}

static void skip_newlines(Parser *p) {
	while (peek(p) == T_NEWLINE) advance(p);
}

static int is_word(Parser *p, const char *w) { // is the current token exactly this word (quotes would make it differ)
	return peek(p) == T_WORD && strcmp(p->t[p->pos].text, w) == 0;
}

/*** aliases ***/
static int is_reserved(const char *w) {
	static const char *words[] = { "!", "{", "}", "case", "do", "done", "elif", "else", "esac", "fi", "for", "if", "in", "then", "until", "while" };
	for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++)
		if (strcmp(w, words[i]) == 0) return 1;
	return 0;
}

// an alias is pure text replacement, so we do it on the tokens: the word gets cut out & the tokens of its value go in.
// thats why `alias x='if true; then'` works, the parser never knows the difference
static void expand_alias(Parser *p) {
	while (peek(p) == T_WORD && p->tl->len < MAX_TOKENS) {
		const char *w = p->t[p->pos].text;
		const Alias *a = is_reserved(w) ? NULL : alias_find(w); // a quoted word keeps its quotes, so it never matches
		if (!a) return;

		int keep = 0; // forgetting the ones we've walked past
		for (int i = 0; i < p->nactive; i++) {
			if (p->active[i].end <= p->pos) continue;
			if (p->active[i].name == a->name) return; // `alias ls='ls -l'` - the inner ls is the real one
			p->active[keep++] = p->active[i];
		}
		p->nactive = keep;
		if (p->nactive == MAX_ALIASES) return;

		TokenList sub;
		if (lex(a->value, &sub) != LEX_OK) return; // a value with a half open quote, leaving the word as is

		size_t n = sub.len - 1; // without its EOF
		size_t len = p->tl->len - 1 + n;
		if (len > p->tl->cap) {
			p->tl->cap = len * 2;
			p->tl->v = ksh_realloc(p->tl->v, p->tl->cap * sizeof(Token));
		}
		Token *v = p->tl->v;
		int line = v[p->pos].line;
		ksh_free(v[p->pos].text);
		ksh_free(v[p->pos].body);
		memmove(v + p->pos + n, v + p->pos + 1, (p->tl->len - p->pos - 1) * sizeof(Token));
		memcpy(v + p->pos, sub.v, n * sizeof(Token));
		for (size_t i = 0; i < n; i++) v[p->pos + i].line = line;
		ksh_free(sub.v[n].text);
		ksh_free(sub.v); // the words themselves moved into the big list
		p->tl->len = len;
		p->t = v;

		for (int i = 0; i < p->nactive; i++) p->active[i].end += n - 1; // (unsigned wrap is fine when n = 0)
		if (p->check_next > p->pos) p->check_next += n - 1;
		p->active[p->nactive].name = a->name;
		p->active[p->nactive++].end = p->pos + n;

		if (!n) p->emptied = p->pos + 1;
		size_t vl = strlen(a->value);
		if (vl && (a->value[vl - 1] == ' ' || a->value[vl - 1] == '\t')) p->check_next = p->pos + n;
	}
}

static void syntax_error(Parser *p) { // complaining about whatever token we're stuck on
	if (p->err != PARSE_OK) return; // one complaint is enough
	const Token *t = &p->t[p->pos];
	const char *what = (t->type == T_WORD || t->type == T_IO_NUMBER) ? t->text : token_name(t->type);
	fprintf(stderr, "ksh: syntax error near unexpected token `%s'\n", what);
	p->err = PARSE_ERROR;
}

static Node *fail(Parser *p, const char *msg) { // for errors that arent about a specific token
	if (p->err == PARSE_OK) fprintf(stderr, "ksh: %s\n", msg);
	p->err = PARSE_ERROR;
	return NULL;
}

// we need something specific next. missing cuz the input ended = INCOMPLETE, smth else there = error
static int expect(Parser *p, int ok) {
	if (ok) { advance(p); return 1; }
	if (peek(p) == T_EOF) p->err = PARSE_INCOMPLETE;
	else syntax_error(p);
	return 0;
}

static int at_list_end(Parser *p) { // the things that close a list
	static const char *closers[] = { "then", "else", "elif", "fi", "do", "done", "esac", "}" };
	if (peek(p) == T_EOF || peek(p) == T_DSEMI || peek(p) == T_RPAREN) return 1;
	for (size_t i = 0; i < sizeof(closers) / sizeof(closers[0]); i++)
		if (is_word(p, closers[i])) return 1;
	return 0;
}

static int is_redir_op(TokenType t) {
	return t == T_LESS || t == T_GREAT || t == T_DGREAT || t == T_LESSGREAT || t == T_DLESS ||
	       t == T_DLESSDASH || t == T_LESSAND || t == T_GREATAND || t == T_CLOBBER;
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
		if (strlen(txt) > 1) { // 0-9 only, the shell parks its own saved fds from 10 up (see redir.c)
			fail(p, "file descriptors above 9 aren't supported");
			return -1;
		}
		fd = txt[0] - '0';
		advance(p);
	}

	TokenType op = peek(p);
	if (!is_redir_op(op)) { syntax_error(p); return -1; }
	advance(p);

	if (peek(p) != T_WORD) { syntax_error(p); return -1; } // `echo >` with nothing after it
	const Token *t = &p->t[p->pos];

	Redir *r = ksh_malloc(sizeof(*r));
	r->op = op == T_DLESSDASH ? T_DLESS : op; // the lexer already stripped the tabs
	// no number in front? then its stdin (0) for the input-ish ones & stdout (1) for the rest
	r->fd = fd >= 0 ? fd : (op == T_LESS || op == T_LESSAND || op == T_LESSGREAT || r->op == T_DLESS) ? 0 : 1;
	r->target = ksh_strdup(t->text);
	r->body = t->body ? ksh_strdup(t->body) : NULL;
	r->quoted = t->quoted;
	r->next = NULL;
	advance(p);

	node_add_redir(cmd, r);
	return 0;
}

/*** lists ***/
// the commands inside a compound one. there has to be at least one (`then fi` is an error), except in a case item
static Node *parse_body(Parser *p, int may_be_empty) {
	Node *seq = node_new(N_SEQ);
	skip_newlines(p);

	while (!at_list_end(p)) {
		Node *n = parse_and_or(p);
		if (!n) { ast_free(seq); return NULL; }

		TokenType t = peek(p);
		if (t == T_AMP) { // `cmd &` wraps it in a background node
			Node *bg = node_new(N_BACKGROUND);
			node_add_kid(bg, n);
			n = bg;
			advance(p);
		} else if (t == T_SEMI || t == T_NEWLINE) advance(p);
		else if (!at_list_end(p)) { // smth like `a ( b`
			syntax_error(p);
			ast_free(n);
			ast_free(seq);
			return NULL;
		}
		node_add_kid(seq, n);
		skip_newlines(p);
	}

	if (seq->nkids == 0 && !may_be_empty) {
		expect(p, 0); // either "need more input" or "what is this doing here"
		ast_free(seq);
		return NULL;
	}
	if (seq->nkids == 1) { // one command doesnt need a seq wrapper
		Node *only = seq->kids[0];
		seq->nkids = 0;
		ast_free(seq);
		return only;
	}
	return seq;
}

static int add_body(Parser *p, Node *parent) { // parses a list & hangs it under parent
	Node *body = parse_body(p, 0);
	if (!body) return 0;
	node_add_kid(parent, body);
	return 1;
}

/*** compound commands ***/
static Node *parse_if(Parser *p) { // we're just past the `if` or `elif`
	Node *n = node_new(N_IF);
	if (!add_body(p, n) || !expect(p, is_word(p, "then")) || !add_body(p, n)) goto bad;

	if (is_word(p, "elif")) { // an elif = another if living in the else branch, it eats the `fi` too
		advance(p);
		Node *sub = parse_if(p);
		if (!sub) goto bad;
		node_add_kid(n, sub);
		return n;
	}
	if (is_word(p, "else")) {
		advance(p);
		if (!add_body(p, n)) goto bad;
	}
	if (!expect(p, is_word(p, "fi"))) goto bad;
	return n;
bad:
	ast_free(n);
	return NULL;
}

static Node *parse_do_group(Parser *p, Node *loop) { // do ... done, shared by all the loops
	if (!expect(p, is_word(p, "do")) || !add_body(p, loop) || !expect(p, is_word(p, "done"))) {
		ast_free(loop);
		return NULL;
	}
	return loop;
}

static Node *parse_while(Parser *p, NodeKind kind) {
	Node *n = node_new(kind);
	if (!add_body(p, n)) { ast_free(n); return NULL; }
	return parse_do_group(p, n);
}

static Node *parse_for(Parser *p) {
	Node *n = node_new(N_FOR);
	n->line = p->t[p->pos].line;
	if (peek(p) != T_WORD || !var_valid_name(p->t[p->pos].text, strlen(p->t[p->pos].text))) {
		expect(p, 0);
		ast_free(n);
		return NULL;
	}
	node_add_arg(n, ksh_strdup(p->t[p->pos].text));
	advance(p);
	skip_newlines(p);

	if (is_word(p, "in")) {
		advance(p);
		n->has_in = 1;
		while (peek(p) == T_WORD) {
			node_add_arg(n, ksh_strdup(p->t[p->pos].text));
			advance(p);
		}
		if (!expect(p, peek(p) == T_SEMI || peek(p) == T_NEWLINE)) { ast_free(n); return NULL; }
	} else if (peek(p) == T_SEMI) advance(p);
	skip_newlines(p);
	return parse_do_group(p, n);
}

// case word in  pat|pat) list ;;  ... esac
static Node *parse_case(Parser *p) {
	Node *n = node_new(N_CASE);
	n->line = p->t[p->pos].line;
	if (peek(p) != T_WORD) { expect(p, 0); goto bad; }
	node_add_arg(n, ksh_strdup(p->t[p->pos].text));
	advance(p);
	skip_newlines(p);
	if (!expect(p, is_word(p, "in"))) goto bad;
	skip_newlines(p);

	while (!is_word(p, "esac")) {
		if (peek(p) == T_LPAREN) advance(p); // the ( in front of a pattern is optional
		Node *item = node_new(N_ITEM);
		node_add_kid(n, item); // hanging it on right away, so one ast_free cleans up everything
		for (;;) {
			if (peek(p) != T_WORD) { expect(p, 0); goto bad; }
			node_add_arg(item, ksh_strdup(p->t[p->pos].text));
			advance(p);
			if (peek(p) != T_PIPE) break;
			advance(p);
		}
		if (!expect(p, peek(p) == T_RPAREN)) goto bad;

		Node *body = parse_body(p, 1);
		if (!body) goto bad;
		if (body->kind == N_SEQ && body->nkids == 0) ast_free(body); // `x) ;;` does nothing
		else node_add_kid(item, body);

		if (peek(p) == T_DSEMI) {
			advance(p);
			skip_newlines(p);
		} else if (!is_word(p, "esac")) { // only the last one gets to skip the ;;
			expect(p, 0);
			goto bad;
		}
	}
	advance(p); // esac
	return n;
bad:
	ast_free(n);
	return NULL;
}

static int starts_compound(Parser *p) {
	return peek(p) == T_LPAREN || is_word(p, "{") || is_word(p, "if") || is_word(p, "while") ||
	       is_word(p, "until") || is_word(p, "for") || is_word(p, "case");
}

static Node *parse_compound(Parser *p) {
	Node *n;

	if (peek(p) == T_LPAREN || is_word(p, "{")) {
		int sub = peek(p) == T_LPAREN;
		advance(p);
		n = node_new(sub ? N_SUBSHELL : N_GROUP);
		if (!add_body(p, n) || !expect(p, sub ? peek(p) == T_RPAREN : is_word(p, "}"))) { ast_free(n); return NULL; }
	} else if (is_word(p, "if")) {
		advance(p);
		n = parse_if(p);
	} else if (is_word(p, "while") || is_word(p, "until")) {
		NodeKind kind = is_word(p, "while") ? N_WHILE : N_UNTIL;
		advance(p);
		n = parse_while(p, kind);
	} else if (is_word(p, "for")) {
		advance(p);
		n = parse_for(p);
	} else {
		advance(p);
		n = parse_case(p);
	}
	if (!n) return NULL;

	while (peek(p) == T_IO_NUMBER || is_redir_op(peek(p))) // `done < file` redirects the whole loop
		if (parse_redir(p, n) < 0) { ast_free(n); return NULL; }
	return n;
}

/*** commands ***/
static Node *parse_simple(Parser *p) { // words & redirections can be mixed in any order: `> f echo hi` is valid
	Node *n = node_new(N_SIMPLE);
	n->line = p->t[p->pos].line;

	for (;;) {
		// the command name can come after assignments & redirections, its still alias material
		if (peek(p) == T_WORD && ((n->argc == 0 && !is_assignment(p->t[p->pos].text)) || (p->check_next && p->pos == p->check_next)))
			expand_alias(p);
		TokenType t = peek(p);
		if (t == T_WORD) {
			const char *w = p->t[p->pos].text;
			if (n->argc == 0 && is_assignment(w)) node_add_assign(n, ksh_strdup(w));
			else node_add_arg(n, ksh_strdup(w));
			advance(p);
		} else if (t == T_IO_NUMBER || is_redir_op(t)) {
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

static Node *parse_function(Parser *p) { // name() compound-command
	const char *name = p->t[p->pos].text;
	if (!var_valid_name(name, strlen(name))) { syntax_error(p); return NULL; }
	Node *n = node_new(N_FUNC);
	node_add_arg(n, ksh_strdup(name));
	p->pos += 2; // the name & the (
	if (!expect(p, peek(p) == T_RPAREN)) { ast_free(n); return NULL; }
	skip_newlines(p);
	if (!starts_compound(p)) { expect(p, 0); ast_free(n); return NULL; }
	Node *body = parse_compound(p);
	if (!body) { ast_free(n); return NULL; }
	node_add_kid(n, body);
	return n;
}

static Node *parse_command(Parser *p) {
	if (p->depth >= MAX_DEPTH) return fail(p, "commands nested too deep");
	p->depth++;

	Node *n;
	expand_alias(p);
	// `alias n=''` then a line with just `n`: there was a command here & now theres nothing, so an empty one it is
	if (p->emptied == p->pos + 1 && (peek(p) == T_NEWLINE || peek(p) == T_EOF || peek(p) == T_SEMI))
		n = node_new(N_SIMPLE);
	else if (starts_compound(p)) n = parse_compound(p);
	else if (peek(p) == T_WORD && p->t[p->pos + 1].type == T_LPAREN) n = parse_function(p);
	else if (at_list_end(p) || is_word(p, "!") || is_word(p, "in")) { // `fi` with no `if` & friends
		if (peek(p) == T_EOF) p->err = PARSE_INCOMPLETE;
		else syntax_error(p);
		n = NULL;
	} else n = parse_simple(p);

	p->depth--;
	return n;
}

static Node *parse_pipeline(Parser *p) {
	// a lone unquoted ! as the FIRST word flips the status. it only means that here, `echo !` & `'!' a` are normal words
	int negate = 0;
	expand_alias(p); // before the ! check, an alias can start with one
	if (is_word(p, "!")) {
		negate = 1;
		advance(p);
		if (peek(p) == T_NEWLINE || peek(p) == T_EOF) { // a ! with nothing after it
			syntax_error(p);
			return NULL;
		}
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

	int chain = 0;
	while (peek(p) == T_AND_IF || peek(p) == T_OR_IF) {
		NodeKind kind = peek(p) == T_AND_IF ? N_AND : N_OR;
		advance(p);
		skip_newlines(p);
		if (peek(p) == T_EOF) { p->err = PARSE_INCOMPLETE; ast_free(left); return NULL; }
		if (++chain > 4000) { ast_free(left); return fail(p, "&& || chain too long"); } // the tree grows one level per link
		Node *right = parse_pipeline(p);
		if (!right) { ast_free(left); return NULL; }

		Node *n = node_new(kind); // the old tree becomes the left side, so a && b || c = (a && b) || c
		node_add_kid(n, left);
		node_add_kid(n, right);
		left = n;
	}
	return left;
}

ParseStatus parse(TokenList *tl, Node **out) {
	Parser p;
	memset(&p, 0, sizeof(p));
	p.tl = tl;
	p.t = tl->v;
	Node *n = parse_body(&p, 1);

	if (n && peek(&p) != T_EOF) { // a stray `fi` or `)`
		syntax_error(&p);
		ast_free(n);
		n = NULL;
	}
	if (n && n->kind == N_SEQ && n->nkids == 0) { ast_free(n); n = NULL; } // blank line or just a comment
	*out = n;
	return p.err;
}
