/*** includes ***/
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "katsh.h"

/*** arithmetic ***/
// the inside of $(( )). same idea as parser.c (recursive descent), but it works out the value as it goes instead of
// building a tree. precedence is the C one, loosest first:  =  ?:  ||  &&  |  ^  &  == !=  < >  << >>  + -  * / %  unary
//
// `off` = we're in the half of && || ?: that doesnt get run. it still has to be parsed, but x=5 in there must not happen
//
// signed overflow is undefined behaviour in C, so the math is done unsigned (which just wraps) & cast back

typedef struct {
	const char *s;
	const char *err;
	int depth;
} Arith;

typedef long long num;
#define U(x) ((uint64_t)(x))
#define S(x) ((num)(x))

static num assign(Arith *a, int off);

static void skip(Arith *a) {
	while (isspace((unsigned char)*a->s)) a->s++;
}

static num bad(Arith *a, const char *why) {
	if (!a->err) a->err = why;
	return 0;
}

static int eat(Arith *a, const char *op) { // if the next thing is op, step over it
	skip(a);
	size_t n = strlen(op);
	if (strncmp(a->s, op, n) != 0) return 0;
	a->s += n;
	return 1;
}

static num to_num(Arith *a, const char *s) { // the value of a variable: empty = 0, 0x.. is hex, a leading 0 is octal
	while (isspace((unsigned char)*s)) s++;
	if (!*s) return 0;
	char *end;
	errno = 0;
	num v = strtoll(s, &end, 0);
	while (isspace((unsigned char)*end)) end++;
	if (*end || errno) return bad(a, "not a number");
	return v;
}

static size_t name_len(const char *s) {
	if (!isalpha((unsigned char)*s) && *s != '_') return 0;
	size_t n = 1;
	while (isalnum((unsigned char)s[n]) || s[n] == '_') n++;
	return n;
}

static num var_num(Arith *a, const char *name) {
	const char *v = var_get(name);
	if (!v && opt.u) return bad(a, "parameter not set");
	return v ? to_num(a, v) : 0;
}

static num primary(Arith *a) {
	skip(a);
	if (eat(a, "(")) {
		num v = assign(a, 0);
		if (!eat(a, ")")) return bad(a, "missing )");
		return v;
	}
	if (isdigit((unsigned char)*a->s)) {
		char *end;
		errno = 0;
		num v = S(strtoull(a->s, &end, 0));
		if (isalnum((unsigned char)*end) || *end == '_') return bad(a, "bad number");
		a->s = end;
		return v;
	}
	size_t n = name_len(a->s);
	if (n) {
		char *name = ksh_strndup(a->s, n);
		a->s += n;
		num v = var_num(a, name);
		ksh_free(name);
		return v;
	}
	return bad(a, "expected a number");
}

static num unary(Arith *a, int off) {
	if (a->depth >= 200) return bad(a, "too deeply nested");
	a->depth++;
	num v;
	skip(a);
	if (eat(a, "+")) v = unary(a, off);
	else if (eat(a, "-")) v = S(0 - U(unary(a, off)));
	else if (eat(a, "~")) v = S(~U(unary(a, off)));
	else if (eat(a, "!")) v = !unary(a, off);
	else if (*a->s == '(') { // parens restart at the lowest level, `off` has to follow along
		a->s++;
		v = assign(a, off);
		if (!eat(a, ")")) v = bad(a, "missing )");
	} else v = primary(a);
	a->depth--;
	return v;
}

// every binary operator with how tight it binds, bigger = tighter. longer spellings first so << isnt read as <
static const struct { const char *op; int prec; } binops[] = {
	{ "||", 1 }, { "&&", 2 }, { "==", 6 }, { "!=", 6 }, { "<=", 7 }, { ">=", 7 }, { "<<", 8 }, { ">>", 8 },
	{ "|", 3 }, { "^", 4 }, { "&", 5 }, { "<", 7 }, { ">", 7 }, { "+", 9 }, { "-", 9 }, { "*", 10 }, { "/", 10 }, { "%", 10 },
};

static num apply(Arith *a, const char *op, num l, num r, int off) {
	switch (op[0]) {
		case '+': return S(U(l) + U(r));
		case '-': return S(U(l) - U(r));
		case '*': return S(U(l) * U(r));
		case '/':
		case '%':
			if (r == 0) return off ? 0 : bad(a, "division by zero");
			if (r == -1) return op[0] == '/' ? S(0 - U(l)) : 0; // smallest number / -1 would crash the cpu
			return op[0] == '/' ? l / r : l % r;
		case '^': return l ^ r;
		case '=': return l == r;
		case '!': return l != r;
		case '|': return op[1] ? (l || r) : l | r;
		case '&': return op[1] ? (l && r) : l & r;
		case '<':
			if (op[1] == '<') return S(U(l) << (U(r) & 63));
			return op[1] ? l <= r : l < r;
		default:
			if (op[1] == '>') return l >> (U(r) & 63);
			return op[1] ? l >= r : l > r;
	}
}

// precedence climbing: instead of one function per level, loop & only take operators at least as tight as `min`
static num binary(Arith *a, int min, int off) {
	num l = unary(a, off);
	while (!a->err) {
		skip(a);
		size_t i, count = sizeof(binops) / sizeof(binops[0]);
		for (i = 0; i < count; i++)
			if (strncmp(a->s, binops[i].op, strlen(binops[i].op)) == 0) break;
		if (i == count || binops[i].prec < min) break;
		const char *op = binops[i].op;
		if (a->s[strlen(op)] == '=' && binops[i].prec != 6 && strcmp(op, "<=") && strcmp(op, ">=")) break; // thats += and co.
		a->s += strlen(op);

		int skip_right = off || (!strcmp(op, "&&") && !l) || (!strcmp(op, "||") && l); // short circuit
		num r = binary(a, binops[i].prec + 1, skip_right);
		l = apply(a, op, l, r, skip_right);
	}
	return l;
}

static num ternary(Arith *a, int off) {
	num c = binary(a, 1, off);
	if (!eat(a, "?")) return c;
	num yes = assign(a, off || !c);
	if (!eat(a, ":")) return bad(a, "missing :");
	num no = ternary(a, off || c);
	return c ? yes : no;
}

static num assign(Arith *a, int off) {
	if (a->err) return 0;
	if (a->depth >= 200) return bad(a, "too deeply nested");
	a->depth++;

	static const char *ops[] = { "<<=", ">>=", "+=", "-=", "*=", "/=", "%=", "&=", "^=", "|=", "=" };
	skip(a);
	const char *start = a->s;
	size_t n = name_len(a->s);
	num v;

	if (n) { // could be `x = ...`, have to peek past the name
		a->s += n;
		skip(a);
		for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
			size_t len = strlen(ops[i]);
			if (strncmp(a->s, ops[i], len) != 0 || (len == 1 && a->s[1] == '=')) continue; // == isnt an assignment
			a->s += len;
			char *name = ksh_strndup(start, n);
			v = assign(a, off);
			if (len > 1 && !off) {
				char op[3] = { ops[i][0], len == 3 ? ops[i][1] : '\0', '\0' };
				v = apply(a, op, var_num(a, name), v, off);
			}
			if (!off && !a->err) {
				char buf[32];
				snprintf(buf, sizeof(buf), "%lld", v);
				if (var_set(name, buf, -1) < 0) bad(a, "readonly variable");
			}
			ksh_free(name);
			a->depth--;
			return v;
		}
		a->s = start; // nope, just a normal expression
	}
	v = ternary(a, off);
	a->depth--;
	return v;
}

int arith_eval(const char *expr, long long *out) {
	Arith a = { expr, NULL, 0 };
	skip(&a);
	num v = *a.s ? assign(&a, 0) : 0; // $(( )) is just 0
	skip(&a);
	if (!a.err && *a.s) a.err = "syntax error";
	if (a.err) {
		fprintf(stderr, "ksh: arithmetic: %s: %s\n", expr, a.err);
		return -1;
	}
	*out = v;
	return 0;
}
