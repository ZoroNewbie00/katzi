/*** includes ***/
#include <ctype.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>

#include "katsh.h"

/*** how expansion works ***/
// POSIX fixes the ORDER, & each step only touches what the earlier ones left behind:
//   1. tilde, parameter ($x), command substitution ($(..)) - the "expansions". quote removal happens in the same walk
//   2. field splitting - the unquoted results of step 1 get chopped on IFS chars
//   3. pathname expansion - unquoted * ? [ get matched against files
// the trick that makes it work: while walking the word we write every output char into a buffer together with a FLAG saying
// where it came from. later steps look at the flags to know what they are allowed to touch
//   XF_QUOTED - came from quotes / a backslash / the result of ~ : never split, never a wildcard
//   XF_SPLIT  - came out of an unquoted $x or $(..) : can be split on IFS (& it can still be a wildcard)
//   (no flag) - a plain char typed in the word : can be a wildcard, never split
#define XF_QUOTED 1
#define XF_SPLIT 2

typedef struct { // one field in the making
	char *c;
	unsigned char *f;
	size_t len, cap;
	int keep; // saw a quote in it, so even if its empty it counts as a field ("" is an argument, an unset $x is nothing)
} XBuf;

typedef struct {
	XBuf *v;
	size_t n, cap;
} XList;

struct xctx {
	XList L;
	int assign; // expanding the value of NAME=value: tilde after every :, no splitting, "$@" turns into "$*"
	int err;
	int dq_other, dq_at; // bookkeeping for "..." so that "$@" with no params gives NO field while "" gives an empty one
};

static void xb_add(XBuf *b, char ch, unsigned char fl) {
	if (b->len + 1 >= b->cap) { // +1 so theres always room for a '\0' at the end
		b->cap = b->cap ? b->cap * 2 : 16;
		b->c = ksh_realloc(b->c, b->cap);
		b->f = ksh_realloc(b->f, b->cap);
	}
	b->c[b->len] = ch;
	b->f[b->len] = fl;
	b->len++;
	b->c[b->len] = '\0';
}

static void xl_push(XList *L, XBuf b) { // moves b in (the buffers now belong to the list)
	if (L->n == L->cap) {
		L->cap = L->cap ? L->cap * 2 : 4;
		L->v = ksh_realloc(L->v, L->cap * sizeof(XBuf));
	}
	L->v[L->n++] = b;
}

static void xl_free(XList *L) {
	for (size_t i = 0; i < L->n; i++) { ksh_free(L->v[i].c); ksh_free(L->v[i].f); }
	ksh_free(L->v);
	L->v = NULL;
	L->n = L->cap = 0;
}

static XBuf *cur(struct xctx *x) {
	return &x->L.v[x->L.n - 1];
}

static void add(struct xctx *x, char ch, unsigned char fl) {
	xb_add(cur(x), ch, fl);
}

static void add_str(struct xctx *x, const char *s, unsigned char fl) {
	for (; *s; s++) add(x, *s, fl);
}

static void new_field(struct xctx *x) {
	XBuf b = { NULL, NULL, 0, 0, 0 };
	xl_push(&x->L, b);
}

static void fail(struct xctx *x, const char *what, const char *raw, size_t len) {
	fprintf(stderr, "ksh: %.*s: %s\n", (int)len, raw, what);
	x->err = 1;
}

/*** parameters ***/
// $1 $2.. , $? $$ $! $# $0 $- and plain variables. gives the value (NULL = unset, expands to nothing)
static const char *param_value(const char *name, char *buf, size_t bufsz) {
	if (isdigit((unsigned char)name[0])) return param_at((size_t)strtoul(name, NULL, 10));

	switch (name[0]) {
		case '?': snprintf(buf, bufsz, "%d", last_status); return buf;
		case '$': snprintf(buf, bufsz, "%d", shell_pid); return buf;
		case '!': if (!bg_pid) return NULL; snprintf(buf, bufsz, "%d", bg_pid); return buf;
		case '#': snprintf(buf, bufsz, "%zu", params_count()); return buf;
		case '-': return interactive ? "i" : ""; 
	}
	return var_get(name);
}

static char ifs_first(void) { // the char "$*" glues the params with: first char of IFS, a space if IFS is unset, nothing if its empty
	const char *ifs = var_get("IFS");
	return ifs ? ifs[0] : ' ';
}

// $@ and $*
// "$@"  every param is its OWN field (this is why it exists)   "$*"  one field, params glued with the first IFS char
// $@ and $* unquoted: each param is its own field too, but then they get split further like any unquoted expansion
static void expand_all_params(struct xctx *x, int star, int dq) {
	size_t n = params_count();
	unsigned char fl = dq ? XF_QUOTED : XF_SPLIT;

	if (dq) { if (star || n) x->dq_other = 1; else x->dq_at = 1; } // "$@" with nothing to expand shouldnt leave an empty field

	if (star && (dq || x->assign)) { // one field, glued
		char sep = ifs_first();
		for (size_t i = 1; i <= n; i++) {
			if (i > 1 && sep) add(x, sep, fl);
			add_str(x, param_at(i), fl);
		}
		return;
	}
	if (x->assign) { // x=$@ in an assignment, no fields to make so its glued with spaces
		for (size_t i = 1; i <= n; i++) {
			if (i > 1) add(x, ' ', fl);
			add_str(x, param_at(i), fl);
		}
		return;
	}
	for (size_t i = 1; i <= n; i++) {
		if (i > 1) new_field(x);
		add_str(x, param_at(i), fl);
		if (dq) cur(x)->keep = 1; // an empty param is still an argument inside "$@"
	}
}

static void expand_param(struct xctx *x, const char *name, int dq) {
	if (name[0] == '@' || name[0] == '*') { expand_all_params(x, name[0] == '*', dq); return; }

	char buf[32];
	const char *v = param_value(name, buf, sizeof(buf));
	if (dq) x->dq_other = 1; // "$x" with x unset is still an (empty) argument
	if (v) add_str(x, v, dq ? XF_QUOTED : XF_SPLIT);
}

/*** command substitution ***/
static void expand_cmdsub(struct xctx *x, const char *cmd, int dq) {
	char *out;
	if (command_substitute(cmd, &out) < 0) { x->err = 1; return; }
	cmdsub_seen = 1;
	if (dq) x->dq_other = 1;
	add_str(x, out, dq ? XF_QUOTED : XF_SPLIT);
	ksh_free(out);
}

// `...` is the old way to write $(...). only difference: inside, \$ \` & \\ lose their backslash first
// (and \" too when the backticks are inside double quotes)
static void expand_backtick(struct xctx *x, const char *w, size_t *i, int dq) {
	size_t end = lex_construct_end(w, *i);
	if (end == (size_t)-1) { fail(x, "unterminated `", w + *i, strlen(w + *i)); return; }

	char *inner = ksh_malloc(end - *i);
	size_t k = 0;
	for (size_t j = *i + 1; j < end - 1; j++) {
		if (w[j] == '\\' && strchr(dq ? "$`\\\"" : "$`\\", w[j + 1]) && j + 1 < end - 1) j++;
		inner[k++] = w[j];
	}
	inner[k] = '\0';
	expand_cmdsub(x, inner, dq);
	ksh_free(inner);
	*i = end;
}

/*** the $ ***/
static void expand_dollar(struct xctx *x, const char *w, size_t *i, int dq) { // w[*i] == '$'
	size_t j = *i + 1;
	char c = w[j];
	char name[2] = { 0, 0 };

	if (c == '(') { // $(cmd), or $((arithmetic)) which we dont do
		size_t end = lex_construct_end(w, *i);
		if (end == (size_t)-1) { fail(x, "unterminated $(", w + *i, strlen(w + *i)); return; }
		if (w[j + 1] == '(' && w[end - 2] == ')') { fail(x, "arithmetic expansion isn't supported yet", w + *i, end - *i); return; }
		char *inner = ksh_strndup(w + j + 1, end - j - 2);
		expand_cmdsub(x, inner, dq);
		ksh_free(inner);
		*i = end;
		return;
	}

	if (c == '{') { // ${name}, ${10}, ${?}.. 
		size_t end = lex_construct_end(w, *i);
		if (end == (size_t)-1) { fail(x, "unterminated ${", w + *i, strlen(w + *i)); return; }
		char *in = ksh_strndup(w + j + 1, end - j - 2);
		size_t len = strlen(in), k = 0;

		if (len && isdigit((unsigned char)in[0])) { while (k < len && isdigit((unsigned char)in[k])) k++; } // ${10}
		else if (len == 1 && strchr("?$!#@*-", in[0])) k = 1;
		else if (var_valid_name(in, len)) k = len;

		if (k != len || len == 0) fail(x, "bad substitution", w + *i, end - *i);
		else expand_param(x, in, dq);
		ksh_free(in);
		*i = end;
		return;
	}

	if (isalpha((unsigned char)c) || c == '_') { // $name
		size_t k = j;
		while (isalnum((unsigned char)w[k]) || w[k] == '_') k++;
		char *nm = ksh_strndup(w + j, k - j);
		expand_param(x, nm, dq);
		ksh_free(nm);
		*i = k;
		return;
	}

	if (c && (isdigit((unsigned char)c) || strchr("?$!#@*-", c))) { // $1 $? $$ ... , only ONE digit: $10 is $1 followed by a 0
		name[0] = c;
		expand_param(x, name, dq);
		*i = j + 1;
		return;
	}

	add(x, '$', dq ? XF_QUOTED : 0); // a lone $ is just a dollar sign
	*i = j;
}

/*** tilde ***/
// ~ = $HOME, ~name = name's home dir. only at the START of a word (or after a : in an assignment) & only if nothing in the
// prefix (up to the first /) is quoted. the result is marked quoted, so a home dir with a * in it wont glob
static int expand_tilde(struct xctx *x, const char *w, size_t *i) {
	size_t j = *i + 1;
	while (w[j] && w[j] != '/' && !(x->assign && w[j] == ':')) {
		if (strchr("\\'\"$`", w[j])) return 0; // `~"user"` or `~$x` arent tilde prefixes
		j++;
	}

	const char *home;
	if (j == *i + 1) {
		home = var_get("HOME");
	} else {
		char *user = ksh_strndup(w + *i + 1, j - *i - 1);
		struct passwd *pw = getpwnam(user);
		ksh_free(user);
		home = pw ? pw->pw_dir : NULL;
	}
	if (!home) return 0; // unknown user or no HOME, the ~ stays as it is

	add_str(x, home, XF_QUOTED);
	*i = j;
	return 1;
}

/*** step 1: walk the word ***/
static void expand_raw(const char *w, struct xctx *x) {
	size_t i = 0;
	int st = 0; // 0 - normal, 1 - inside '...', 2 - inside "..."

	memset(&x->L, 0, sizeof(x->L));
	new_field(x);

	while (w[i] && !x->err) {
		char c = w[i];

		if (st == 1) { // '...' everything is literal
			if (c == '\'') st = 0;
			else add(x, c, XF_QUOTED);
			i++;
		} else if (st == 2) { // "..." $ and ` still work in here, results are quoted so they dont split
			if (c == '"') {
				st = 0;
				if (x->dq_other || !x->dq_at) cur(x)->keep = 1; // `""` & "$x" are real (empty) args, a "$@" with no params isnt
				i++;
			} else if (c == '\\' && w[i + 1] && strchr("$`\"\\\n", w[i + 1])) { // only these can be escaped in ""
				if (w[i + 1] != '\n') add(x, w[i + 1], XF_QUOTED); // backslash-newline vanishes
				x->dq_other = 1;
				i += 2;
			} else if (c == '$') expand_dollar(x, w, &i, 1);
			else if (c == '`') expand_backtick(x, w, &i, 1);
			else { add(x, c, XF_QUOTED); x->dq_other = 1; i++; }
		} else { // normal
			if (c == '\\' && w[i + 1]) { add(x, w[i + 1], XF_QUOTED); i += 2; }
			else if (c == '\'') { st = 1; cur(x)->keep = 1; i++; }
			else if (c == '"') { st = 2; x->dq_other = x->dq_at = 0; i++; }
			else if (c == '$') expand_dollar(x, w, &i, 0);
			else if (c == '`') expand_backtick(x, w, &i, 0);
			else if (c == '~' && (i == 0 || (x->assign && w[i - 1] == ':')) && expand_tilde(x, w, &i)) { /* done */ }
			else { add(x, c, 0); i++; }
		}
	}
}

/*** step 2: field splitting ***/
// IFS whitespace (space, tab, newline) in IFS: runs of it make ONE separator, & it never makes empty fields at the ends
// other IFS chars (like : or ,) each separate fields, so a::b is 3 fields and the middle one is empty
// separators next to each other (a whitespace one hugging a non-whitespace one) count as just one
// only chars flagged XF_SPLIT can separate anything: the literal spaces u typed in the word never do
static int is_ifs_space(char c) {
	return c == ' ' || c == '\t' || c == '\n';
}

static void split_fields(const XBuf *in, const char *ifs, XList *out) {
	enum { START, IN_FIELD, AFTER_WS, AFTER_DELIM } st = START;
	XBuf f = { NULL, NULL, 0, 0, 0 };

	for (size_t i = 0; i < in->len; i++) {
		char ch = in->c[i];
		unsigned char fl = in->f[i];
		int sep = (fl & XF_SPLIT) && !(fl & XF_QUOTED) && ch && strchr(ifs, ch);

		if (!sep) { xb_add(&f, ch, fl); st = IN_FIELD; continue; }

		if (is_ifs_space(ch)) {
			if (st == IN_FIELD) { xl_push(out, f); memset(&f, 0, sizeof(f)); st = AFTER_WS; }
			// else: leading or repeated whitespace, nothing to do
		} else if (st == IN_FIELD) {
			xl_push(out, f);
			memset(&f, 0, sizeof(f));
			st = AFTER_DELIM;
		} else if (st == AFTER_WS) {
			st = AFTER_DELIM; // `a , b` the whitespace & the comma are ONE separator
		} else { // start of the word or another delimiter right after one: an empty field in between
			XBuf e = { NULL, NULL, 0, 0, 1 };
			xl_push(out, e);
			st = AFTER_DELIM;
		}
	}

	if (st == IN_FIELD) xl_push(out, f);
	else { ksh_free(f.c); ksh_free(f.f); }

	if (out->n == 0 && in->keep) { // the word was just quotes, like "" or '' , its still one empty arg
		XBuf e = { NULL, NULL, 0, 0, 1 };
		xl_push(out, e);
	}
}

/*** step 3 + 4: wildcards, then the field is a plain string ***/
static void emit_field(const XBuf *b, StrList *out) {
	if (b->len == 0 && !b->keep) return; // an unset/empty unquoted $x vanishes completely

	int has_glob = 0;
	for (size_t i = 0; i < b->len; i++)
		if (!(b->f[i] & XF_QUOTED) && strchr("*?[", b->c[i])) has_glob = 1;

	if (has_glob) {
		unsigned char *pq = ksh_malloc(b->len + 1);
		for (size_t i = 0; i < b->len; i++) pq[i] = (b->f[i] & XF_QUOTED) != 0;
		int found = glob_expand(b->c, pq, out);
		ksh_free(pq);
		if (found > 0) return; // replaced by the matching filenames
	}
	strlist_add(out, ksh_strndup(b->c, b->len)); // no wildcard, or it matched nothing: the word stays as it was (quotes removed)
}

int expand_word(const char *w, StrList *out) {
	struct xctx x = { { NULL, 0, 0 }, 0, 0, 0, 0 };
	expand_raw(w, &x);

	if (!x.err) {
		const char *ifs = var_get("IFS");
		if (!ifs) ifs = " \t\n"; // unset = the default, empty = no splitting at all

		for (size_t k = 0; k < x.L.n; k++) {
			XList parts = { NULL, 0, 0 };
			if (*ifs) split_fields(&x.L.v[k], ifs, &parts);
			else { xl_push(&parts, x.L.v[k]); x.L.v[k].c = NULL; x.L.v[k].f = NULL; } // moving it, nothing to split

			for (size_t p = 0; p < parts.n; p++) emit_field(&parts.v[p], out);
			xl_free(&parts);
		}
	}
	xl_free(&x.L);
	return x.err ? -1 : 0;
}

char *expand_assign(const char *w) {
	struct xctx x = { { NULL, 0, 0 }, 1, 0, 0, 0 };
	expand_raw(w, &x);

	char *r = NULL;
	if (!x.err) r = ksh_strndup(x.L.v[0].c ? x.L.v[0].c : "", x.L.v[0].len); // only ever one field in here
	xl_free(&x.L);
	return r;
}

char *expand_one(const char *w) {
	StrList l = { NULL, 0, 0 };
	if (expand_word(w, &l) < 0) { strlist_free(&l); return NULL; }
	if (l.n != 1) { // `> $x` where x is empty or has spaces: which file would that be?
		fprintf(stderr, "ksh: %s: ambiguous redirect\n", w);
		strlist_free(&l);
		return NULL;
	}
	char *r = l.v[0];
	l.v[0] = NULL;
	strlist_free(&l);
	return r;
}
