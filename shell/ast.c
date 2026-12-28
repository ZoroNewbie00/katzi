/*** includes ***/
#include <string.h>

#include "katsh.h"

/*** building nodes ***/
Node *node_new(NodeKind kind) {
	Node *n = ksh_malloc(sizeof(*n));
	memset(n, 0, sizeof(*n)); // everything NULL/0 to start with
	n->kind = kind;
	return n;
}

void node_add_assign(Node *n, char *word) {
	n->assigns = ksh_realloc(n->assigns, (n->nassigns + 1) * sizeof(char *));
	n->assigns[n->nassigns++] = word;
}

void node_add_arg(Node *n, char *word) {
	n->argv = ksh_realloc(n->argv, (n->argc + 1) * sizeof(char *));
	n->argv[n->argc++] = word;
}

void node_add_kid(Node *n, Node *kid) {
	n->kids = ksh_realloc(n->kids, (n->nkids + 1) * sizeof(Node *));
	n->kids[n->nkids++] = kid;
}

void node_add_redir(Node *n, Redir *r) { // sticking it on the END, redirections run left to right
	Redir **p = &n->redirs;
	while (*p) p = &(*p)->next;
	*p = r;
}

void ast_free(Node *n) {
	if (!n) return;
	if (n->refs > 0) { n->refs--; return; } // somebody else is still holding on to it
	for (size_t i = 0; i < n->nassigns; i++) ksh_free(n->assigns[i]);
	ksh_free(n->assigns);
	for (size_t i = 0; i < n->argc; i++) ksh_free(n->argv[i]);
	ksh_free(n->argv);
	for (Redir *r = n->redirs, *next; r; r = next) {
		next = r->next;
		ksh_free(r->target);
		ksh_free(r->body);
		ksh_free(r);
	}
	for (size_t i = 0; i < n->nkids; i++) ast_free(n->kids[i]);
	ksh_free(n->kids);
	ksh_free(n);
}

/*** printing ***/
// (and (cmd a) (cmd b)) style, the shape of the tree shows up without any drawing
// redirs print as fd + op + target, like 2>&1 or 1>out. assignments sit in [ ] in front of the words, & a ! pipeline is "pipe!"
void ast_print(FILE *f, const Node *n) {
	static const char *names[] = { "cmd", "pipe", "and", "or", "seq", "bg", "group", "sub", // same order as NodeKind
	                               "if", "while", "until", "for", "case", "item", "func" };

	fprintf(f, "(%s%s%s", names[n->kind], n->negate ? "!" : "", n->has_in ? " in" : "");
	if (n->nassigns) {
		fputs(" [", f);
		for (size_t i = 0; i < n->nassigns; i++) fprintf(f, "%s%s", i ? " " : "", n->assigns[i]);
		fputc(']', f);
	}
	for (size_t i = 0; i < n->argc; i++) fprintf(f, " %s", n->argv[i]);
	for (const Redir *r = n->redirs; r; r = r->next)
		fprintf(f, " %d%s%s", r->fd, token_name(r->op), r->target);
	for (size_t i = 0; i < n->nkids; i++) {
		fputc(' ', f);
		ast_print(f, n->kids[i]);
	}
	fputc(')', f);
}

/*** back to source text ***/
// the command written out again, for the job list ([1]+ Running  sleep 100 | cat &). the words are the raw ones from the lexer
// so quotes come back exactly as typed
struct sb {
	char *b;
	size_t len, cap;
};

static void sb_add(struct sb *s, const char *t) {
	size_t n = strlen(t);
	if (s->len + n + 1 > s->cap) {
		s->cap = (s->len + n + 1) * 2;
		s->b = ksh_realloc(s->b, s->cap);
	}
	memcpy(s->b + s->len, t, n + 1);
	s->len += n;
}

static void text_of(struct sb *s, const Node *n);

static void redirs_of(struct sb *s, const Redir *r, int first) {
	for (; r; r = r->next) {
		int dflt = (r->op == T_LESS || r->op == T_LESSAND || r->op == T_LESSGREAT || r->op == T_DLESS) ? 0 : 1;
		char num[16] = "";
		if (r->fd != dflt) snprintf(num, sizeof(num), "%d", r->fd); // the default fd isnt written, `> f` not `1> f`
		if (!first) sb_add(s, " ");
		sb_add(s, num);
		sb_add(s, token_name(r->op));
		sb_add(s, r->op == T_LESSAND || r->op == T_GREATAND ? "" : " ");
		sb_add(s, r->target);
		first = 0;
	}
}

static void words_of(struct sb *s, const Node *n, size_t from, const char *between) {
	for (size_t i = from; i < n->argc; i++) { if (i > from) sb_add(s, between); sb_add(s, n->argv[i]); }
}

static void text_of(struct sb *s, const Node *n) {
	switch (n->kind) {
		case N_GROUP:
		case N_SUBSHELL:
			sb_add(s, n->kind == N_GROUP ? "{ " : "( ");
			text_of(s, n->kids[0]);
			sb_add(s, n->kind == N_GROUP ? "; }" : " )");
			break;
		case N_IF:
			sb_add(s, "if ");
			text_of(s, n->kids[0]);
			sb_add(s, "; then ");
			text_of(s, n->kids[1]);
			if (n->nkids > 2) { sb_add(s, "; else "); text_of(s, n->kids[2]); }
			sb_add(s, "; fi");
			break;
		case N_WHILE:
		case N_UNTIL:
			sb_add(s, n->kind == N_WHILE ? "while " : "until ");
			text_of(s, n->kids[0]);
			sb_add(s, "; do ");
			text_of(s, n->kids[1]);
			sb_add(s, "; done");
			break;
		case N_FOR:
			sb_add(s, "for ");
			sb_add(s, n->argv[0]);
			if (n->has_in) { sb_add(s, " in "); words_of(s, n, 1, " "); }
			sb_add(s, "; do ");
			text_of(s, n->kids[0]);
			sb_add(s, "; done");
			break;
		case N_CASE:
			sb_add(s, "case ");
			sb_add(s, n->argv[0]);
			sb_add(s, " in ");
			for (size_t i = 0; i < n->nkids; i++) { text_of(s, n->kids[i]); sb_add(s, ";; "); }
			sb_add(s, "esac");
			break;
		case N_ITEM:
			words_of(s, n, 0, "|");
			sb_add(s, ") ");
			if (n->nkids) text_of(s, n->kids[0]);
			break;
		case N_FUNC:
			sb_add(s, n->argv[0]);
			sb_add(s, "() ");
			text_of(s, n->kids[0]);
			break;
		case N_SIMPLE: {
			int first = 1;
			for (size_t i = 0; i < n->nassigns; i++) { if (!first) sb_add(s, " "); sb_add(s, n->assigns[i]); first = 0; }
			for (size_t i = 0; i < n->argc; i++) { if (!first) sb_add(s, " "); sb_add(s, n->argv[i]); first = 0; }
			redirs_of(s, n->redirs, first);
			break;
		}
		case N_PIPELINE:
			if (n->negate) sb_add(s, "! ");
			for (size_t i = 0; i < n->nkids; i++) { if (i) sb_add(s, " | "); text_of(s, n->kids[i]); }
			break;
		case N_AND:
		case N_OR:
			text_of(s, n->kids[0]);
			sb_add(s, n->kind == N_AND ? " && " : " || ");
			text_of(s, n->kids[1]);
			break;
		case N_SEQ:
			for (size_t i = 0; i < n->nkids; i++) { if (i) sb_add(s, "; "); text_of(s, n->kids[i]); }
			break;
		case N_BACKGROUND:
			text_of(s, n->kids[0]);
			sb_add(s, " &");
			break;
	}
	if (n->kind != N_SIMPLE) redirs_of(s, n->redirs, 0); // the ones hanging off a compound command
}

char *ast_text(const Node *n) {
	struct sb s = { NULL, 0, 0 };
	sb_add(&s, ""); // so an empty tree still gives back a valid string
	text_of(&s, n);
	return s.b;
}
