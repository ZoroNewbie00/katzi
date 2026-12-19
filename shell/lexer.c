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

/*** the lexer ***/
// a state machine = a loop that remembers which "mode" its in & decides what each char means based on that
// here the modes are: normal, inside '...', inside "..."
// follows the POSIX token recognition rules (2.3) for what we support so far. $(...), ${...} & backticks come with expansions (S7)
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

		// everything else is a word, walking it char by char & keeping the quotes in (quote removal happens later, in expand.c)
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
			if (c == '\'') { st = ST_SQUOTE; buf_add(&b, c); i++; continue; }
			if (c == '"') { st = ST_DQUOTE; buf_add(&b, c); i++; continue; }
			if (is_blank(c) || c == '\n' || match_op(&s[i]) >= 0) break; // word is over
			buf_add(&b, c); // a # in the middle of a word is just a normal char
			i++;
		}

		if (st != ST_NORMAL) { // ran outta input with a quote still open, caller should ask for more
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
