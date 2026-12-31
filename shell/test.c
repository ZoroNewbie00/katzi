/*** includes ***/
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "katsh.h"

/*** test & [ ***/
// `[ -f x ]` is a normal command whose exit status is the answer: 0 = true, 1 = false, 2 = u wrote it wrong
// POSIX decides what the words mean by HOW MANY there are, thats how `[ -n = -n ]` can still work
typedef struct {
	char **a;
	int n, pos;
	int err;
} Test;

static int complain(Test *t, const char *what, const char *why) {
	if (!t->err) fprintf(stderr, "ksh: test: %s: %s\n", what, why);
	t->err = 1;
	return 0;
}

static long long number(Test *t, const char *s) {
	char *end;
	errno = 0;
	long long v = strtoll(s, &end, 10);
	while (*end == ' ' || *end == '\t') end++;
	if (end == s || *end || errno) return complain(t, s, "integer expression expected");
	return v;
}

static int is_unary(const char *op) {
	return op[0] == '-' && op[1] && !op[2] && strchr("bcdefghkLnprsStuwxzOG", op[1]);
}

static const char *binaries[] = { "=", "==", "!=", "<", ">", "-eq", "-ne", "-gt", "-ge", "-lt", "-le", "-nt", "-ot", "-ef" };

static int is_binary(const char *op) {
	for (size_t i = 0; i < sizeof(binaries) / sizeof(binaries[0]); i++)
		if (strcmp(op, binaries[i]) == 0) return 1;
	return 0;
}

static int unary(Test *t, const char *op, const char *arg) {
	struct stat st;
	switch (op[1]) {
		case 'n': return *arg != '\0';
		case 'z': return *arg == '\0';
		case 't': return isatty((int)number(t, arg));
		case 'r': return access(arg, R_OK) == 0;
		case 'w': return access(arg, W_OK) == 0;
		case 'x': return access(arg, X_OK) == 0;
		case 'h':
		case 'L': return lstat(arg, &st) == 0 && S_ISLNK(st.st_mode); // lstat - doesnt follow the link
	}
	if (stat(arg, &st) != 0) return 0;
	switch (op[1]) {
		case 'e': return 1;
		case 'f': return S_ISREG(st.st_mode);
		case 'd': return S_ISDIR(st.st_mode);
		case 'b': return S_ISBLK(st.st_mode);
		case 'c': return S_ISCHR(st.st_mode);
		case 'p': return S_ISFIFO(st.st_mode);
		case 'S': return S_ISSOCK(st.st_mode);
		case 's': return st.st_size > 0;
		case 'u': return (st.st_mode & S_ISUID) != 0;
		case 'g': return (st.st_mode & S_ISGID) != 0;
		case 'k': return (st.st_mode & S_ISVTX) != 0;
		case 'O': return st.st_uid == geteuid();
		case 'G': return st.st_gid == getegid();
	}
	return 0;
}

static int newer(const struct stat *a, const struct stat *b) {
	if (a->st_mtim.tv_sec != b->st_mtim.tv_sec) return a->st_mtim.tv_sec > b->st_mtim.tv_sec;
	return a->st_mtim.tv_nsec > b->st_mtim.tv_nsec;
}

static int binary(Test *t, const char *l, const char *op, const char *r) {
	if (!strcmp(op, "=") || !strcmp(op, "==")) return strcmp(l, r) == 0;
	if (!strcmp(op, "!=")) return strcmp(l, r) != 0;
	if (!strcmp(op, "<")) return strcmp(l, r) < 0;
	if (!strcmp(op, ">")) return strcmp(l, r) > 0;

	if (!strcmp(op, "-nt") || !strcmp(op, "-ot") || !strcmp(op, "-ef")) {
		struct stat a, b;
		int ha = stat(l, &a) == 0, hb = stat(r, &b) == 0;
		if (!strcmp(op, "-ef")) return ha && hb && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
		if (!strcmp(op, "-nt")) return ha && (!hb || newer(&a, &b));
		return hb && (!ha || newer(&b, &a));
	}

	long long x = number(t, l), y = number(t, r);
	if (!strcmp(op, "-eq")) return x == y;
	if (!strcmp(op, "-ne")) return x != y;
	if (!strcmp(op, "-gt")) return x > y;
	if (!strcmp(op, "-ge")) return x >= y;
	if (!strcmp(op, "-lt")) return x < y;
	return x <= y;
}

// the long forms with -a -o & parens, a little recursive descent (-a binds tighter than -o)
static int or_expr(Test *t);

static int primary(Test *t) {
	if (t->pos >= t->n) return complain(t, "", "argument expected");
	const char *w = t->a[t->pos];
	int left = t->n - t->pos;

	if (left >= 3 && is_binary(t->a[t->pos + 1])) {
		t->pos += 3;
		return binary(t, w, t->a[t->pos - 2], t->a[t->pos - 1]);
	}
	if (!strcmp(w, "!")) {
		t->pos++;
		return !primary(t);
	}
	if (!strcmp(w, "(") && left > 1) {
		t->pos++;
		int v = or_expr(t);
		if (t->pos >= t->n || strcmp(t->a[t->pos], ")")) return complain(t, "(", "missing )");
		t->pos++;
		return v;
	}
	if (is_unary(w) && left > 1) {
		t->pos += 2;
		return unary(t, w, t->a[t->pos - 1]);
	}
	t->pos++;
	return *w != '\0';
}

static int and_expr(Test *t) {
	int v = primary(t);
	while (!t->err && t->pos < t->n && !strcmp(t->a[t->pos], "-a")) {
		t->pos++;
		v = primary(t) && v;
	}
	return v;
}

static int or_expr(Test *t) {
	int v = and_expr(t);
	while (!t->err && t->pos < t->n && !strcmp(t->a[t->pos], "-o")) {
		t->pos++;
		v = and_expr(t) || v;
	}
	return v;
}

static int evaluate(Test *t, char **a, int n) {
	if (n == 0) return 0;
	if (n == 1) return *a[0] != '\0';
	if (n == 2) {
		if (!strcmp(a[0], "!")) return !evaluate(t, a + 1, 1);
		if (is_unary(a[0])) return unary(t, a[0], a[1]);
		return complain(t, a[0], "unknown operator");
	}
	if (n == 3) {
		if (is_binary(a[1])) return binary(t, a[0], a[1], a[2]);
		if (!strcmp(a[1], "-a")) return *a[0] && *a[2];
		if (!strcmp(a[1], "-o")) return *a[0] || *a[2];
		if (!strcmp(a[0], "!")) return !evaluate(t, a + 1, 2);
		if (!strcmp(a[0], "(") && !strcmp(a[2], ")")) return *a[1] != '\0';
		return complain(t, a[1], "unknown operator");
	}
	if (n == 4) {
		if (!strcmp(a[0], "!")) return !evaluate(t, a + 1, 3);
		if (!strcmp(a[0], "(") && !strcmp(a[3], ")")) return evaluate(t, a + 1, 2);
	}
	if (n > 500) return complain(t, a[0], "too many arguments");
	Test whole = { a, n, 0, 0 };
	int v = or_expr(&whole);
	if (!whole.err && whole.pos < n) complain(&whole, a[whole.pos], "unexpected argument");
	t->err |= whole.err;
	return v;
}

int bi_test(char **args) {
	int n = 0;
	while (args[n]) n++;
	if (strcmp(args[0], "[") == 0) { // [ needs its closing ]
		if (n < 2 || strcmp(args[n - 1], "]") != 0) {
			fprintf(stderr, "ksh: [: missing ]\n");
			return 2;
		}
		n--;
	}
	Test t = { NULL, 0, 0, 0 };
	int v = evaluate(&t, args + 1, n - 1);
	return t.err ? 2 : !v;
}
