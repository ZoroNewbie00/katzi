// used AI for making the test

/*** includes ***/
#include <stdio.h>
#include <string.h>

#include "katsh.h"

/*** table driven tests ***/
// each row = an input + the token list we expect, written as text so the table is easy to read:
//   w:text - WORD, io:2 - IO_NUMBER, NL - newline, operators as themselves, INCOMPLETE - lexer wants another line
// the rule numbers in the comments are from POSIX 2.3 (token recognition)
static const struct { const char *in, *want; } lex_cases[] = {
	{ "", "" },
	{ "echo hi", "w:echo w:hi" },
	{ "   echo \t hi   ", "w:echo w:hi" }, // blanks just separate
	{ "ls|wc", "w:ls | w:wc" }, // operators split words even without spaces (rule 6)
	{ "a&&b||c", "w:a && w:b || w:c" }, // longest operator wins (rule 2)
	{ "a;b&c", "w:a ; w:b & w:c" },
	{ "a<b>c", "w:a < w:b > w:c" },
	{ "a>>b", "w:a >> w:b" },
	{ "cat <<EOF\nhi\nEOF", "w:cat << w:EOF NL" }, // the body is eaten by the lexer, its not tokens
	{ "cat <<EOF", "INCOMPLETE" },
	{ "cat <<", "w:cat <<" }, // no delimiter at all, thats for the parser to reject
	{ "a << <<-", "w:a << <<-" },
	{ "(a)", "( w:a )" },
	{ ";;", ";;" },
	{ "a\n\nb", "w:a NL NL w:b" },

	// quoting (rules 4 & 5): quotes stay inside the word, operators inside them are just chars
	{ "echo 'a  b'", "w:echo w:'a  b'" },
	{ "echo \"a  b\"", "w:echo w:\"a  b\"" },
	{ "echo 'a|b;c'", "w:echo w:'a|b;c'" },
	{ "echo \"a&&b\"", "w:echo w:\"a&&b\"" },
	{ "echo \"it's\"", "w:echo w:\"it's\"" }, // ' means nothing inside ""
	{ "echo 'say \"hi\"'", "w:echo w:'say \"hi\"'" },
	{ "echo a\\ b", "w:echo w:a\\ b" }, // escaped space doesnt split
	{ "echo a\\|b", "w:echo w:a\\|b" }, // escaped operator is a normal char
	{ "echo \"a\\\"b\"", "w:echo w:\"a\\\"b\"" }, // \" inside "" doesnt close it
	{ "echo 'a\\'", "w:echo w:'a\\'" }, // backslash isnt special in ''
	{ "echo a'b c'd\"e f\"g", "w:echo w:a'b c'd\"e f\"g" }, // quotes can sit in the middle of a word

	// comments (rule 10): only when the # STARTS a token
	{ "echo hi # nope | x", "w:echo w:hi" },
	{ "echo a#b", "w:echo w:a#b" },
	{ "echo 'a #b'", "w:echo w:'a #b'" },
	{ "echo \\# hi", "w:echo w:\\# w:hi" },
	{ "# only a comment", "" },
	{ "echo hi # c\necho yo", "w:echo w:hi NL w:echo w:yo" }, // the newline still ends the command

	// line continuation: backslash-newline just disappears
	{ "echo a\\\nb", "w:echo w:ab" },
	{ "echo 'a\\\nb'", "w:echo w:'a\\\nb'" }, // ...but not inside ''

	// io numbers (rule 7): all digits AND touching a < or >
	{ "echo 2>f", "w:echo io:2 > w:f" },
	{ "cmd 2>&1", "w:cmd io:2 >& w:1" },
	{ "cmd 3<>f", "w:cmd io:3 <> w:f" },
	{ "cmd 10>f", "w:cmd io:10 > w:f" },
	{ "echo 2 > f", "w:echo w:2 > w:f" }, // space in between = a normal arg
	{ "echo a2>f", "w:echo w:a2 > w:f" },
	{ "echo \"2\">f", "w:echo w:\"2\" > w:f" }, // quoted digits are a word
	{ "echo \\2>f", "w:echo w:\\2 > w:f" },
	{ "cmd >|f", "w:cmd >| w:f" },
	{ "cmd <&0", "w:cmd <& w:0" },

	// not finished, the reader should ask for another line
	{ "echo \"abc", "INCOMPLETE" },
	{ "echo 'abc", "INCOMPLETE" },
	{ "echo abc\\", "INCOMPLETE" },
	{ "echo \"abc\\", "INCOMPLETE" },
	{ "echo \"abc\\\"", "INCOMPLETE" },

	// $(...) ${...} `...` are ONE chunk no matter whats inside, even operators, spaces & quotes
	{ "echo $(a | b)", "w:echo w:$(a | b)" },
	{ "echo $(echo $(echo hi))", "w:echo w:$(echo $(echo hi))" },
	{ "echo $(a;(b))", "w:echo w:$(a;(b))" }, // the inner parens are counted, they dont close it early
	{ "echo $(echo ')')", "w:echo w:$(echo ')')" }, // ...but one inside quotes doesnt count
	{ "echo $(echo \")\")", "w:echo w:$(echo \")\")" },
	{ "echo \"$(a b)\"", "w:echo w:\"$(a b)\"" },
	{ "echo a$(b)c", "w:echo w:a$(b)c" },
	{ "echo ${x}", "w:echo w:${x}" },
	{ "echo ${x:-a b}", "w:echo w:${x:-a b}" },
	{ "echo ${x:-$(a)}", "w:echo w:${x:-$(a)}" },
	{ "echo \"${x}y\"", "w:echo w:\"${x}y\"" },
	{ "echo `a b`", "w:echo w:`a b`" },
	{ "echo `a \\` b`", "w:echo w:`a \\` b`" },
	{ "echo \"`a b`\"", "w:echo w:\"`a b`\"" },
	{ "echo $(a)|b", "w:echo w:$(a) | w:b" }, // an operator right AFTER it still splits
	{ "echo $# $? $$ $!", "w:echo w:$# w:$? w:$$ w:$!" }, // # in the middle of a word is a normal char
	{ "echo \\$(x)", "w:echo w:\\$ ( w:x )" }, // an escaped $ doesnt start anything, so the ( is a real operator
	{ "echo '$(a'", "w:echo w:'$(a'" },
	{ "echo $(a", "INCOMPLETE" },
	{ "echo $(a\nb)", "w:echo w:$(a\nb)" }, // a newline inside is fine, once it closes
	{ "echo ${x", "INCOMPLETE" },
	{ "echo `a", "INCOMPLETE" },
	{ "echo \"$(a\"", "INCOMPLETE" },
	{ "echo $(echo 'a)", "INCOMPLETE" },
};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static void render(const char *src, char *out, size_t cap) { // tokens -> that text format
	TokenList tl;
	size_t n = 0;
	out[0] = '\0';

	if (lex(src, &tl) == LEX_INCOMPLETE) {
		snprintf(out, cap, "INCOMPLETE");
		return;
	}
	for (size_t i = 0; i < tl.len && tl.v[i].type != T_EOF; i++) {
		const Token *t = &tl.v[i];
		const char *sep = i ? " " : "";
		if (t->type == T_WORD) n += snprintf(out + n, cap - n, "%sw:%s", sep, t->text);
		else if (t->type == T_IO_NUMBER) n += snprintf(out + n, cap - n, "%sio:%s", sep, t->text);
		else if (t->type == T_NEWLINE) n += snprintf(out + n, cap - n, "%sNL", sep);
		else n += snprintf(out + n, cap - n, "%s%s", sep, token_name(t->type));
	}
	toklist_free(&tl);
}

int main(void) {
	int failed = 0;
	char got[1024];

	for (size_t i = 0; i < COUNT(lex_cases); i++) {
		render(lex_cases[i].in, got, sizeof(got));
		if (strcmp(got, lex_cases[i].want) != 0) {
			printf("FAIL lex   %-28s got '%s'\n                                 want '%s'\n", lex_cases[i].in, got, lex_cases[i].want);
			failed++;
		}
	}
	printf("lexer: %zu/%zu passed\n", COUNT(lex_cases) - failed, COUNT(lex_cases));
	return failed != 0;
}
