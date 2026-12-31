/*** includes ***/
#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "katsh.h"

/*** the matcher ***/
// pattern matching written by hand (no fnmatch/glob from libc). the wildcards:
//   *  any run of chars (even none)     ?  exactly one char
//   [abc] [a-z] [!abc] [^abc] [[:digit:]]  one char out of a set. a ] right after the [ (or [!) is just a normal member
//   \x  the char x literally
// pq is the "was this char quoted" array. a quoted * is just a star char, not a wildcard (this is why we cant use glob() directly)
#define Q(i) (pq && pq[i])

static size_t clen(const char *s) { // length of the utf-8 char starting at s: 10xxxxxx bytes are always the tail of one
	size_t n = 1;
	while (((unsigned char)s[n] & 0xC0) == 0x80) n++;
	return n;
}

static int in_class(const char *name, size_t len, int ch) { // [:alpha:] etc. -1 = no such class
	static const struct { const char *n; int (*f)(int); } cl[] = {
		{ "alpha", isalpha }, { "digit", isdigit }, { "alnum", isalnum }, { "upper", isupper },
		{ "lower", islower }, { "space", isspace }, { "punct", ispunct }, { "xdigit", isxdigit },
		{ "blank", isblank }, { "cntrl", iscntrl }, { "print", isprint }, { "graph", isgraph },
	};
	for (size_t i = 0; i < sizeof(cl) / sizeof(cl[0]); i++)
		if (strlen(cl[i].n) == len && strncmp(cl[i].n, name, len) == 0) return cl[i].f(ch) != 0;
	return -1;
}

// pat[pi] is a '['. does ch match the set? 1/0, & *end = where the pattern continues after the ].
// -1 = there is no closing ], so the [ isnt a set at all, its a literal [
static int bracket(const char *pat, const unsigned char *pq, size_t pi, int ch, size_t *end) {
	size_t i = pi + 1;
	int neg = 0, matched = 0, first = 1;

	if ((pat[i] == '!' || pat[i] == '^') && !Q(i)) { neg = 1; i++; }

	for (;;) {
		if (!pat[i]) return -1;
		if (pat[i] == ']' && !Q(i) && !first) { // the real end
			*end = i + 1;
			return matched != neg;
		}
		first = 0;

		if (pat[i] == '[' && pat[i + 1] == ':' && !Q(i)) { // [:class:]
			const char *close = strstr(pat + i + 2, ":]");
			if (close) {
				int r = in_class(pat + i + 2, (size_t)(close - (pat + i + 2)), ch);
				if (r >= 0) {
					if (r) matched = 1;
					i = (size_t)(close - pat) + 2;
					continue;
				}
			}
		}

		int lo = (unsigned char)pat[i];
		if (pat[i] == '\\' && !Q(i) && pat[i + 1]) lo = (unsigned char)pat[++i];
		i++;

		if (pat[i] == '-' && !Q(i) && pat[i + 1] && !(pat[i + 1] == ']' && !Q(i + 1))) { // a range lo-hi, but a - right before ] is just a -
			int hi = (unsigned char)pat[i + 1];
			size_t adv = 2;
			if (pat[i + 1] == '\\' && !Q(i + 1) && pat[i + 2]) { hi = (unsigned char)pat[i + 2]; adv = 3; }
			i += adv;
			if (lo <= ch && ch <= hi) matched = 1;
		} else if (lo == ch) matched = 1;
	}
}

// matching ONE element of the pattern against the string at s. 1 = it matched (np/ns = where we are now), 0 = no
static int step(const char *pat, const unsigned char *pq, size_t pi, const char *s, size_t *np, const char **ns) {
	char p = pat[pi];
	if (!p) return 0;

	if (p == '?' && !Q(pi)) {
		*np = pi + 1;
		*ns = s + clen(s);
		return 1;
	}
	if (p == '[' && !Q(pi)) {
		size_t end;
		int r = bracket(pat, pq, pi, (unsigned char)*s, &end);
		if (r >= 0) {
			if (!r) return 0;
			*np = end;
			*ns = s + clen(s);
			return 1;
		}
		// r == -1: no closing ], falling thru so the [ gets compared as a normal char
	}
	if (p == '\\' && !Q(pi) && pat[pi + 1]) p = pat[++pi]; // escaped, so the next char is literal

	if (p != *s) return 0;
	*np = pi + 1;
	*ns = s + 1;
	return 1;
}

// no recursion: when a * has to give back chars we just remember where the last * was (star) & where in the string it
// started eating (ss), & on a mismatch jump back there & let it eat one more char. each char gets retried only so many times
int glob_match(const char *pat, const unsigned char *pq, const char *s) {
	size_t pi = 0, star = (size_t)-1;
	const char *sp = s, *ss = NULL;

	for (;;) {
		if (pat[pi] == '*' && !Q(pi)) {
			while (pat[pi] == '*' && !Q(pi)) pi++; // ** is the same as *
			star = pi;
			ss = sp;
			if (!pat[pi]) return 1; // a * at the very end swallows the rest
			continue;
		}

		if (*sp) {
			size_t np;
			const char *nsp;
			if (step(pat, pq, pi, sp, &np, &nsp)) { pi = np; sp = nsp; continue; }
		} else if (!pat[pi]) return 1; // both ran out together

		// mismatch (or one side ended early). the last * eats one more char & we try again
		if (star != (size_t)-1 && *ss) {
			ss += clen(ss);
			sp = ss;
			pi = star;
			continue;
		}
		return 0;
	}
}

/*** pathname expansion ***/
// the pattern gets chopped on '/' & each piece is matched against the dir entries one level at a time,
// so `src/*.c` = list src, keep the names matching *.c. a piece with no wildcard is just appended, no listing needed
struct comp {
	char *text;
	unsigned char *q; // quoted flags for text
	int meta;         // has an unquoted * ? [ or \ in it
};

static int cmp_names(const void *a, const void *b) {
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static char *join(const char *base, const char *name) {
	size_t bl = strlen(base), nl = strlen(name);
	char *r = ksh_malloc(bl + nl + 2);
	memcpy(r, base, bl);
	if (bl && base[bl - 1] != '/') r[bl++] = '/';
	memcpy(r + bl, name, nl + 1);
	return r;
}

static void walk(const char *base, const struct comp *cs, size_t n, size_t k, int trailing, StrList *out) {
	if (k == n) { // every piece matched, but does the thing exist? (a plain literal piece never got checked)
		struct stat st;
		if (stat(base, &st) != 0) return; // stat follows symlinks, so a link to a dir counts as a dir for the trailing /
		if (trailing && !S_ISDIR(st.st_mode)) return;
		size_t bl = strlen(base);
		char *r = ksh_malloc(bl + 2);
		memcpy(r, base, bl);
		if (trailing && (bl == 0 || base[bl - 1] != '/')) r[bl++] = '/';
		r[bl] = '\0';
		strlist_add(out, r);
		return;
	}

	const struct comp *c = &cs[k];
	if (!c->meta) {
		char *next = join(base, c->text);
		walk(next, cs, n, k + 1, trailing, out);
		ksh_free(next);
		return;
	}

	DIR *d = opendir(base[0] ? base : ".");
	if (!d) return;

	// dotfiles only match when the pattern itself starts with a dot, so `*` skips .bashrc but `.*` finds it
	int dot_ok = c->text[0] == '.' || (c->text[0] == '\\' && c->text[1] == '.');
	StrList names = { NULL, 0, 0 };
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
		if (e->d_name[0] == '.' && !dot_ok) continue;
		if (glob_match(c->text, c->q, e->d_name)) strlist_add(&names, ksh_strdup(e->d_name));
	}
	closedir(d);

	if (names.n) qsort(names.v, names.n, sizeof(char *), cmp_names); // readdir order is whatever the filesystem feels like
	for (size_t i = 0; i < names.n; i++) {
		char *next = join(base, names.v[i]);
		walk(next, cs, n, k + 1, trailing, out);
		ksh_free(next);
	}
	strlist_free(&names);
}

int glob_expand(const char *pat, const unsigned char *pq, StrList *out) {
	size_t plen = strlen(pat), before = out->n;
	int absolute = pat[0] == '/', trailing = plen > 1 && pat[plen - 1] == '/';

	struct comp *cs = ksh_malloc((plen + 1) * sizeof(*cs)); // there cant be more pieces than chars
	size_t n = 0;
	for (size_t i = 0; i < plen;) {
		if (pat[i] == '/') { i++; continue; } // a//b is the same as a/b
		size_t j = i;
		while (j < plen && pat[j] != '/') j++;

		struct comp *c = &cs[n++];
		c->text = ksh_strndup(pat + i, j - i);
		c->q = ksh_malloc(j - i + 1);
		c->meta = 0;
		for (size_t k = i; k < j; k++) {
			c->q[k - i] = pq ? pq[k] : 0;
			if (!c->q[k - i] && strchr("*?[\\", pat[k])) c->meta = 1;
		}
		i = j;
	}

	walk(absolute ? "/" : "", cs, n, 0, trailing, out);

	for (size_t i = 0; i < n; i++) { ksh_free(cs[i].text); ksh_free(cs[i].q); }
	ksh_free(cs);
	return (int)(out->n - before);
}
