/*** includes ***/
#include <ctype.h>
#include <string.h>

#include "katsh.h"

/*** operators ***/
// longest ones first, so ">>" gets picked before ">" (the lexer takes the first match)
static const struct { const char *s; TokenType type; } ops[] = {
	{ "&&", T_AND_IF }, { "||", T_OR_IF }, { ">>", T_DGREAT }, { "<<", T_DLESS },
	{ "<&", T_LESSAND }, { ">&", T_GREATAND }, { "<>", T_LESSGREAT }, { ">|", T_CLOBBER },
	{ "|", T_PIPE }, { "&", T_AMP }, { ";", T_SEMI }, { "<", T_LESS }, { ">", T_GREAT },
	{ "(", T_LPAREN }, { ")", T_RPAREN },
};

#define NUM_OPS (sizeof(ops) / sizeof(ops[0]))

static int match_op(const char *s) { // index of the operator that starts at s, -1 if there isnt one
	for (size_t i = 0; i < NUM_OPS; i++)
		if (strncmp(s, ops[i].s, strlen(ops[i].s)) == 0) return (int)i;
	return -1;
}

const char *token_name(TokenType t) {
	for (size_t i = 0; i < NUM_OPS; i++)
		if (ops[i].type == t) return ops[i].s;
	switch (t) {
		case T_WORD: return "word";
		case T_IO_NUMBER: return "io number";
		case T_NEWLINE: return "newline";
		case T_EOF: return "end of input";
		default: return "?";
	}
}

/*** token list ***/
static void push(TokenList *tl, TokenType type, char *text) { // takes ownership of text
	if (tl->len == tl->cap) {
		tl->cap = tl->cap ? tl->cap * 2 : 16;
		tl->v = ksh_realloc(tl->v, tl->cap * sizeof(Token));
	}
	tl->v[tl->len].type = type;
	tl->v[tl->len].text = text;
	tl->len++;
}

void toklist_free(TokenList *tl) {
	for (size_t i = 0; i < tl->len; i++) ksh_free(tl->v[i].text);
	ksh_free(tl->v);
	tl->v = NULL;
	tl->len = tl->cap = 0;
}

/*** growable string for building a word ***/
typedef struct { char *p; size_t len, cap; } Buf;

static void buf_add(Buf *b, char c) {
	if (b->len + 1 >= b->cap) { // +1 keeps room for the '\0'
		b->cap = b->cap ? b->cap * 2 : 32;
		b->p = ksh_realloc(b->p, b->cap);
	}
	b->p[b->len++] = c;
	b->p[b->len] = '\0';
}

/*** scanning $(...) ${...} `...` ***/
// these constructs can hold spaces, quotes, operators & even whole commands, so the lexer has to copy them into the word as ONE
// chunk without looking inside. the trick is knowing where they END: count the nesting
// & skip over quotes, cuz a ) inside 'quotes' doesnt close anything. they copy into b as they go (b = NULL: just walking)
// all return 0, or -1 if the input ran out before it closed (= incomplete, the reader asks for another line)
static void put(Buf *b, char c) {
	if (b) buf_add(b, c);
}

static int scan_dollar(const char *s, size_t *i, Buf *b);

static int scan_backtick(const char *s, size_t *i, Buf *b) { // `...`
	put(b, s[(*i)++]);
	while (s[*i]) {
		char c = s[*i];
		if (c == '\\' && s[*i + 1]) { put(b, c); put(b, s[*i + 1]); *i += 2; continue; }
		put(b, c);
		(*i)++;
		if (c == '`') return 0;
	}
	return -1;
}

static int scan_dq(const char *s, size_t *i, Buf *b) { // "..." that sits inside a $( ) or ${ }
	put(b, s[(*i)++]);
	while (s[*i]) {
		char c = s[*i];
		if (c == '\\' && s[*i + 1]) { put(b, c); put(b, s[*i + 1]); *i += 2; continue; }
		if (c == '$' && (s[*i + 1] == '(' || s[*i + 1] == '{')) { if (scan_dollar(s, i, b) < 0) return -1; continue; }
		if (c == '`') { if (scan_backtick(s, i, b) < 0) return -1; continue; }
		put(b, c);
		(*i)++;
		if (c == '"') return 0;
	}
	return -1;
}

static int scan_dollar(const char *s, size_t *i, Buf *b) { // $( ... ) or ${ ... }, s[*i] is the $
	char open = s[*i + 1], close = open == '(' ? ')' : '}';
	int depth = 1; // how many of our open chars are still waiting for their close

	put(b, s[(*i)++]);
	put(b, s[(*i)++]);
	while (s[*i]) {
		char c = s[*i];
		if (c == '\\' && s[*i + 1]) { put(b, c); put(b, s[*i + 1]); *i += 2; continue; }
		if (c == '\'') { // inside '' nothing counts
			put(b, c);
			(*i)++;
			while (s[*i] && s[*i] != '\'') put(b, s[(*i)++]);
			if (!s[*i]) return -1;
			put(b, s[(*i)++]);
			continue;
		}
		if (c == '"') { if (scan_dq(s, i, b) < 0) return -1; continue; }
		if (c == '`') { if (scan_backtick(s, i, b) < 0) return -1; continue; }
		if (c == '$' && (s[*i + 1] == '(' || s[*i + 1] == '{')) { if (scan_dollar(s, i, b) < 0) return -1; continue; }
		if (c == open) depth++;
		else if (c == close && --depth == 0) { put(b, c); (*i)++; return 0; }
		put(b, c);
		(*i)++;
	}
	return -1;
}

size_t lex_construct_end(const char *s, size_t i) { // for expand.c, which needs to find where one ends in an already lexed word
	size_t j = i;
	int rc = s[i] == '`' ? scan_backtick(s, &j, NULL) : scan_dollar(s, &j, NULL);
	return rc < 0 ? (size_t)-1 : j;
}

/*** the lexer ***/
// a state machine = a loop that remembers which "mode" its in & decides what each char means based on that
// here the modes are: normal, inside '...', inside "..."
enum { ST_NORMAL, ST_SQUOTE, ST_DQUOTE };

static int is_blank(char c) {
	return c == ' ' || c == '\t' || c == '\r';
}

LexStatus lex(const char *s, TokenList *out) {
	size_t i = 0;
	out->v = NULL;
	out->len = out->cap = 0;

	while (s[i]) {
		char c = s[i];

		if (is_blank(c)) { i++; continue; } // blanks only split tokens, they never become one
		if (c == '\\' && s[i + 1] == '\n') { i += 2; continue; } // backslash-newline = line continuation, it just vanishes
		if (c == '#') { // a # at the START of a token eats the rest of the line (the newline stays, it still ends the command)
			while (s[i] && s[i] != '\n') i++;
			continue;
		}
		if (c == '\n') { push(out, T_NEWLINE, NULL); i++; continue; }

		int op = match_op(&s[i]);
		if (op >= 0) {
			push(out, ops[op].type, NULL);
			i += strlen(ops[op].s);
			continue;
		}

		// everything else is a word, walking it char by char & keeping the quotes in
		Buf b = { NULL, 0, 0 };
		int st = ST_NORMAL;
		while (s[i]) {
			c = s[i];

			if (st == ST_SQUOTE) { // inside '...' EVERYTHING is literal, the only way out is the closing quote
				buf_add(&b, c);
				i++;
				if (c == '\'') st = ST_NORMAL;
				continue;
			}
			if (st == ST_DQUOTE) { // inside "..." backslash still escapes the next char (so \" doesnt close the string)
				if (c == '\\' && s[i + 1]) {
					buf_add(&b, c);
					buf_add(&b, s[i + 1]);
					i += 2;
					continue;
				}
				if (c == '$' && (s[i + 1] == '(' || s[i + 1] == '{')) { // $(cmd) & ${var} inside "" stay in one piece
					if (scan_dollar(s, &i, &b) < 0) goto incomplete;
					continue;
				}
				if (c == '`') {
					if (scan_backtick(s, &i, &b) < 0) goto incomplete;
					continue;
				}
				buf_add(&b, c);
				i++;
				if (c == '"') st = ST_NORMAL;
				continue;
			}

			// normal mode
			if (c == '\\') {
				if (!s[i + 1]) { // backslash at the very end, the escaped char hasnt been typed yet
					ksh_free(b.p);
					toklist_free(out);
					return LEX_INCOMPLETE;
				}
				if (s[i + 1] == '\n') { i += 2; continue; } // line continuation in the middle of a word
				buf_add(&b, c);
				buf_add(&b, s[i + 1]); // keeping both, so the escaped char cant act as an operator/blank/quote
				i += 2;
				continue;
			}
			if (c == '$' && (s[i + 1] == '(' || s[i + 1] == '{')) { // the ( in $( isnt an operator here, whole thing is part of the word
				if (scan_dollar(s, &i, &b) < 0) goto incomplete;
				continue;
			}
			if (c == '`') {
				if (scan_backtick(s, &i, &b) < 0) goto incomplete;
				continue;
			}
			if (c == '\'') { st = ST_SQUOTE; buf_add(&b, c); i++; continue; }
			if (c == '"') { st = ST_DQUOTE; buf_add(&b, c); i++; continue; }
			if (is_blank(c) || c == '\n' || match_op(&s[i]) >= 0) break; // word is over
			buf_add(&b, c); // a # in the middle of a word is just a normal char
			i++;
		}

		if (st != ST_NORMAL) { // ran outta input with a quote still open, caller should ask for more
incomplete:
			ksh_free(b.p);
			toklist_free(out);
			return LEX_INCOMPLETE;
		}

		// all digits & touching a < or > = io number (the 2 in 2>file), else a normal word
		// quotes/backslashes arent digits, so "2">f & \2>f stay words like POSIX wants
		int digits = 1;
		for (size_t k = 0; k < b.len; k++)
			if (!isdigit((unsigned char)b.p[k])) digits = 0;
		push(out, (digits && (s[i] == '<' || s[i] == '>')) ? T_IO_NUMBER : T_WORD, b.p);
	}

	push(out, T_EOF, NULL);
	return LEX_OK;
}
