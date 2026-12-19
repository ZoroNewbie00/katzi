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
	for (size_t i = 0; i < n->argc; i++) ksh_free(n->argv[i]);
	ksh_free(n->argv);
	for (Redir *r = n->redirs, *next; r; r = next) {
		next = r->next;
		ksh_free(r->target);
		ksh_free(r);
	}
	for (size_t i = 0; i < n->nkids; i++) ast_free(n->kids[i]);
	ksh_free(n->kids);
	ksh_free(n);
}

/*** printing ***/
// (and (cmd a) (cmd b)) style, the shape of the tree shows up without any drawing
// redirs print as fd + op + target, like 2>&1 or 1>out
void ast_print(FILE *f, const Node *n) {
	static const char *names[] = { "cmd", "pipe", "and", "or", "seq", "bg" }; // same order as NodeKind

	fprintf(f, "(%s", names[n->kind]);
	for (size_t i = 0; i < n->argc; i++) fprintf(f, " %s", n->argv[i]);
	for (const Redir *r = n->redirs; r; r = r->next)
		fprintf(f, " %d%s%s", r->fd, token_name(r->op), r->target);
	for (size_t i = 0; i < n->nkids; i++) {
		fputc(' ', f);
		ast_print(f, n->kids[i]);
	}
	fputc(')', f);
}
