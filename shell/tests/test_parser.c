// used AI for making the test

/*** includes ***/
#include <stdio.h>
#include <string.h>

#include "katsh.h"

/*** table driven tests ***/
// input -> the ast printed as an s-expression, or INCOMPLETE (ask for more) / ERROR (syntax error)
// reading the output: (and (cmd a) (cmd b)) = a && b. redirs print as fd+op+target, so 2>&1 is "2>&1" & `> f` is "1>f"
static const struct { const char *in, *want; } cases[] = {
	{ "", "(empty)" },
	{ "# just a comment", "(empty)" },
	{ "ls", "(cmd ls)" },
	{ "ls -l /tmp", "(cmd ls -l /tmp)" },
	{ "echo 'a  b' \"c\"", "(cmd echo 'a  b' \"c\")" }, // quotes survive, the executor strips them

	// pipelines
	{ "a | b", "(pipe (cmd a) (cmd b))" },
	{ "a | b | c", "(pipe (cmd a) (cmd b) (cmd c))" },
	{ "a |\nb", "(pipe (cmd a) (cmd b))" }, // newline allowed after |

	// and-or: same precedence, left to right
	{ "a && b", "(and (cmd a) (cmd b))" },
	{ "a || b", "(or (cmd a) (cmd b))" },
	{ "a && b || c", "(or (and (cmd a) (cmd b)) (cmd c))" },
	{ "a || b && c", "(and (or (cmd a) (cmd b)) (cmd c))" },
	{ "a | b && c", "(and (pipe (cmd a) (cmd b)) (cmd c))" }, // | binds tighter than &&
	{ "a &&\n\nb", "(and (cmd a) (cmd b))" },

	// sequences & background
	{ "a ; b", "(seq (cmd a) (cmd b))" },
	{ "a\nb", "(seq (cmd a) (cmd b))" },
	{ "a;", "(cmd a)" }, // trailing ; is fine
	{ "a &", "(bg (cmd a))" },
	{ "a & b", "(seq (bg (cmd a)) (cmd b))" },
	{ "a && b &", "(bg (and (cmd a) (cmd b)))" }, // & covers the whole and-or
	{ "a | b && c ; d &", "(seq (and (pipe (cmd a) (cmd b)) (cmd c)) (bg (cmd d)))" },
	{ "\n\na\n\n", "(cmd a)" },

	// redirections: default fds, explicit fds, any position
	{ "echo hi > out", "(cmd echo hi 1>out)" },
	{ "echo hi >out", "(cmd echo hi 1>out)" },
	{ "cat < in", "(cmd cat 0<in)" },
	{ "cat < in > out", "(cmd cat 0<in 1>out)" },
	{ "echo hi >> log", "(cmd echo hi 1>>log)" },
	{ "echo hi 2> err", "(cmd echo hi 2>err)" },
	{ "echo hi 2>&1", "(cmd echo hi 2>&1)" },
	{ "echo hi >&2", "(cmd echo hi 1>&2)" },
	{ "cmd <&3", "(cmd cmd 0<&3)" },
	{ "cmd 3<>f", "(cmd cmd 3<>f)" },
	{ "cmd <>f", "(cmd cmd 0<>f)" },
	{ "cmd >|f", "(cmd cmd 1>|f)" },
	{ "cmd 2>&-", "(cmd cmd 2>&-)" },
	{ "> f", "(cmd 1>f)" }, // redirection only
	{ "> f echo hi", "(cmd echo hi 1>f)" }, // redirections can come first
	{ "echo >f hi", "(cmd echo hi 1>f)" }, // or in the middle
	{ "cmd >f 2>&1", "(cmd cmd 1>f 2>&1)" }, // order is kept, it matters
	{ "cmd 2>&1 >f", "(cmd cmd 2>&1 1>f)" },
	{ "echo hi 2>&1 &", "(bg (cmd echo hi 2>&1))" },


	// ! negation: only counts as the first word of a pipeline
	{ "! a", "(pipe! (cmd a))" },
	{ "! a | b", "(pipe! (cmd a) (cmd b))" },
	{ "! a && b", "(and (pipe! (cmd a)) (cmd b))" }, // ! covers just the pipeline, not the && after it
	{ "a | ! b", "(pipe (cmd a) (cmd ! b))" }, // not at the start = just a word (a command called !)
	{ "echo !", "(cmd echo !)" },
	{ "'!' a", "(cmd '!' a)" }, // quoted = not the reserved word
	{ "! ! a", "(pipe! (cmd ! a))" },
	{ "!", "ERROR" },
	{ "! | a", "ERROR" },
	{ "a | b |", "INCOMPLETE" },

	// assignments: NAME=value words BEFORE the command name. they sit in [ ] in the printout
	{ "x=1", "(cmd [x=1])" },
	{ "x=1 y=2", "(cmd [x=1 y=2])" },
	{ "x=1 echo hi", "(cmd [x=1] echo hi)" },
	{ "echo x=1", "(cmd echo x=1)" }, // after the command name its a normal arg
	{ "x=1 echo y=2", "(cmd [x=1] echo y=2)" },
	{ "x= y=", "(cmd [x= y=])" },
	{ "x='a b'", "(cmd [x='a b'])" },
	{ "x=$(a | b)", "(cmd [x=$(a | b)])" },
	{ "FOO=bar > f", "(cmd [FOO=bar] 1>f)" },
	{ "> f FOO=bar cmd", "(cmd [FOO=bar] cmd 1>f)" },
	{ "x=1 | y=2", "(pipe (cmd [x=1]) (cmd [y=2]))" },
	{ "1x=2", "(cmd 1x=2)" }, // not a valid name
	{ "a-b=2", "(cmd a-b=2)" },
	{ "'x'=1", "(cmd 'x'=1)" }, // quotes in the name part, so no
	{ "=1", "(cmd =1)" },
	{ "echo $(a | b) | c", "(pipe (cmd echo $(a | b)) (cmd c))" }, // the | inside $( ) is not a pipe

	// not finished
	{ "a |", "INCOMPLETE" },
	{ "a &&", "INCOMPLETE" },
	{ "a ||\n", "INCOMPLETE" },
	{ "a && b |\n\n", "INCOMPLETE" },

	// syntax errors
	{ "| a", "ERROR" },
	{ "; a", "ERROR" },
	{ "a ;; b", "ERROR" },
	{ "a ; ; b", "ERROR" },
	{ "a && && b", "ERROR" },
	{ "a | | b", "ERROR" },
	{ "& a", "ERROR" },
	{ "a & & b", "ERROR" },
	{ "a &;", "ERROR" },
	{ "echo >", "ERROR" }, // nothing to redirect to
	{ "echo > > f", "ERROR" },
	{ "echo > |", "ERROR" },
	{ "(a)", "ERROR" }, 
	{ "a )", "ERROR" },
	{ "cat << EOF", "ERROR" }, // heredocs arent a thing yet
	{ "echo 10>f", "ERROR" }, // fds above 9 are reserved for the shell's own backups
};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static void run(const char *src, char *out, size_t cap) {
	TokenList tl;
	Node *tree = NULL;
	ParseStatus ps;

	if (lex(src, &tl) == LEX_INCOMPLETE) { snprintf(out, cap, "LEX-INCOMPLETE"); return; }
	ps = parse(&tl, &tree);
	toklist_free(&tl);

	if (ps == PARSE_INCOMPLETE) snprintf(out, cap, "INCOMPLETE");
	else if (ps == PARSE_ERROR) snprintf(out, cap, "ERROR");
	else if (!tree) snprintf(out, cap, "(empty)");
	else {
		FILE *f = fmemopen(out, cap, "w"); // printing the tree straight into the string
		ast_print(f, tree);
		fclose(f);
	}
	ast_free(tree);
}

int main(void) {
	int failed = 0;
	char got[1024];

	if (!freopen("/dev/null", "w", stderr)) return 1; // the parser prints syntax errors, hiding em so the test output stays readable

	for (size_t i = 0; i < COUNT(cases); i++) {
		memset(got, 0, sizeof(got)); // fmemopen doesnt always terminate, zeroing first
		run(cases[i].in, got, sizeof(got));
		if (strcmp(got, cases[i].want) != 0) {
			printf("FAIL parse %-22s got  %s\n                           want %s\n", cases[i].in, got, cases[i].want);
			failed++;
		}
	}

	printf("parser: %zu/%zu passed\n", COUNT(cases) - failed, COUNT(cases));
	return failed != 0;
}
