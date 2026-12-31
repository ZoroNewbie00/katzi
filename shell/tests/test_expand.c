// used AI for making the test

/*** includes ***/
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "katsh.h"

/*** stubs ***/
// expand.c talks to the rest of the shell thru a few globals & command_substitute() (which lives in exec.c & forks)
// so the test supplies its own. the fake substitution just gives back the command text, so we can check how the
// RESULT of a $(...) gets split / quoted without running anything
int interactive, last_status = 7, should_exit, shell_pid, bg_pid, cmdsub_seen, cmdsub_status;

int command_substitute(const char *cmd, char **out) {
	*out = ksh_strdup(cmd);
	return 0;
}

/*** table driven tests ***/
// each row: the value of IFS (NULL = unset = default), the raw word, & the fields it should turn into, written <one><two>
// no fields at all = "", one empty field = "<>", ERR = the expansion failed
// the variables, set up below: x="a b"  e=""  star="*.c"  and u/xy are not set. the params are $1=p1 $2="p 2" $3=p3
#define DEF NULL

static const struct { const char *ifs, *in, *want; } cases[] = {
	// quote removal
	{ DEF, "echo", "<echo>" },
	{ DEF, "'a b'", "<a b>" },
	{ DEF, "\"a b\"", "<a b>" },
	{ DEF, "a\\ b", "<a b>" },
	{ DEF, "'a\"b'", "<a\"b>" },
	{ DEF, "\"it's\"", "<it's>" },
	{ DEF, "\"a\\\"b\"", "<a\"b>" },
	{ DEF, "\"a\\\\b\"", "<a\\b>" },
	{ DEF, "\"a\\nb\"", "<a\\nb>" }, // \n isnt special in "", backslash stays
	{ DEF, "'a\\'", "<a\\>" },
	{ DEF, "a\"b c\"d'e f'", "<ab cde f>" },
	{ DEF, "\"\"", "<>" },
	{ DEF, "''", "<>" },
	{ DEF, "a''b", "<ab>" },
	{ DEF, "\\'", "<'>" },
	{ DEF, "\"a\\\nb\"", "<ab>" }, // backslash-newline in "" vanishes

	// variables: unquoted results split, quoted ones dont
	{ DEF, "$x", "<a><b>" },
	{ DEF, "\"$x\"", "<a b>" },
	{ DEF, "'$x'", "<$x>" },
	{ DEF, "\\$x", "<$x>" },
	{ DEF, "\"\\$x\"", "<$x>" },
	{ DEF, "a$x", "<aa><b>" },
	{ DEF, "$x$x", "<a><ba><b>" },
	{ DEF, "\"a b\"$x", "<a ba><b>" },
	{ DEF, "${x}", "<a><b>" },
	{ DEF, "${x}y", "<a><by>" },
	{ DEF, "\"${x}y\"", "<a by>" },
	{ DEF, "$xy", "" }, // the name is xy, not x
	{ DEF, "$u", "" }, // unset & unquoted = vanishes
	{ DEF, "$e", "" },
	{ DEF, "\"$u\"", "<>" }, // unset & quoted = one empty arg
	{ DEF, "\"$e\"", "<>" },
	{ DEF, "a$u", "<a>" },
	{ DEF, "$u$u", "" },
	{ DEF, "\"$u\"$u", "<>" },
	{ DEF, "$", "<$>" },
	{ DEF, "a$", "<a$>" },
	{ DEF, "$+", "<$+>" },
	{ DEF, "\"$\"", "<$>" },

	// special params
	{ DEF, "$1", "<p1>" },
	{ DEF, "$2", "<p><2>" },
	{ DEF, "\"$2\"", "<p 2>" },
	{ DEF, "$#", "<3>" },
	{ DEF, "${#}", "<3>" },
	{ DEF, "$0", "<katsh>" },
	{ DEF, "$9", "" },
	{ DEF, "${10}", "" },
	{ DEF, "$10", "<p10>" }, // $1 followed by a 0
	{ DEF, "${1}0", "<p10>" },
	{ DEF, "$?", "<7>" },
	{ DEF, "$!", "" }, // no background jobs yet
	{ DEF, "$-", "" },
	{ DEF, "$@", "<p1><p><2><p3>" },
	{ DEF, "$*", "<p1><p><2><p3>" },
	{ DEF, "\"$@\"", "<p1><p 2><p3>" }, // each param its own field, spaces kept
	{ DEF, "\"$*\"", "<p1 p 2 p3>" },
	{ DEF, "\"a$@b\"", "<ap1><p 2><p3b>" },
	{ DEF, "x$@", "<xp1><p><2><p3>" },
	{ ":", "\"$*\"", "<p1:p 2:p3>" }, // glued with the first char of IFS
	{ "", "\"$*\"", "<p1p 2p3>" }, // empty IFS: glued with nothing

	// things that are errors
	{ DEF, "${x:-d}", "<a><b>" }, // x is set, so the d isnt used
	{ DEF, "${u:-d e}", "<d><e>" },
	{ DEF, "\"${u:-d e}\"", "<d e>" },
	{ DEF, "${e-d}", "" }, // set but empty: without the : that still counts as set
	{ DEF, "${e:-d}", "<d>" },
	{ DEF, "${x:+yes}", "<yes>" },
	{ DEF, "${u+yes}", "" },
	{ DEF, "${star#*.}", "<c>" },
	{ DEF, "${ban#*a}", "<nana>" },
	{ DEF, "${ban##*a}", "" },
	{ DEF, "${ban%a*}", "<banan>" },
	{ DEF, "${ban%%a*}", "<b>" },
	{ DEF, "${ban#\"*\"}", "<banana>" }, // a quoted * is just a *
	{ DEF, "${u?gone}", "ERR" },
	{ DEF, "${#x}", "<3>" },
	{ DEF, "${#u}", "<0>" },
	{ DEF, "${}", "ERR" },
	{ DEF, "${1x}", "ERR" },
	{ DEF, "${x", "ERR" },
	{ DEF, "$(a", "ERR" },
	{ DEF, "$((1+2))", "<3>" },
	{ DEF, "$((2 + 3 * 4))", "<14>" },
	{ DEF, "$(( (2+3)*4 ))", "<20>" },
	{ DEF, "$((7/2)):$((-7%3))", "<3:-1>" },
	{ DEF, "$((1 ? 10 : 20))", "<10>" },
	{ DEF, "$((0 && 1/0))", "<0>" }, // the right side of a short circuit is never worked out
	{ DEF, "$((1/0))", "ERR" },
	{ DEF, "$((1+))", "ERR" },

	// command substitution (the fake one hands back the command text)
	{ DEF, "$(a b)", "<a><b>" },
	{ DEF, "\"$(a b)\"", "<a b>" },
	{ DEF, "x$(a)y", "<xay>" },
	{ DEF, "`a b`", "<a><b>" },
	{ DEF, "\"`a b`\"", "<a b>" },
	{ DEF, "`a\\$b`", "<a$b>" }, // \$ inside backticks loses its backslash first
	{ DEF, "$(a)$x", "<aa><b>" },

	// tilde: HOME is /home/t
	{ DEF, "~", "</home/t>" },
	{ DEF, "~/x", "</home/t/x>" },
	{ DEF, "\"~\"", "<~>" },
	{ DEF, "'~'", "<~>" },
	{ DEF, "\\~", "<~>" },
	{ DEF, "a~", "<a~>" },
	{ DEF, "a/~", "<a/~>" },
	{ DEF, "~nosuchuser_zzz", "<~nosuchuser_zzz>" },
	{ DEF, "~\"\"", "<~>" }, // a quote in the prefix means its not a tilde prefix

	// IFS: whitespace in IFS collapses, other chars delimit & make empty fields
	{ DEF, "$w", "<a><b>" }, // w="  a \t b\n"
	{ ":", "$c", "<a><b><><c>" }, // c="a:b::c:" (a trailing delimiter doesnt add a field)
	{ ":", "$l", "<><a>" }, // l=":a"
	{ ":", "$t", "<a>" }, // t="a:"
	{ ":", "$cc", "<>" }, // cc=":"
	{ ":", "$d", "<a><>" }, // d="a::"
	{ " :", "$m", "<a><b>" }, // m=" a : b "  the spaces & the colon are ONE separator
	{ ": ", "$m", "<a><b>" },
	{ "", "$c", "<a:b::c:>" }, // IFS empty = no splitting at all
	{ ":", "\"$c\"", "<a:b::c:>" }, // quoted never splits
	{ ":", "a:b", "<a:b>" }, // chars typed in the word never split, only the ones that came out of an expansion
	{ ",", "a$x", "<aa b>" }, // x has a space but IFS is only a comma
	{ "a", "$ban", "<b><n><n>" }, // ban="banana"

	// pathname expansion: the test dir has a.c b.c c.h .hid "sp ace.txt" dir/x.c dir/y.h dir/.z
	{ DEF, "*.c", "<a.c><b.c>" },
	{ DEF, "*", "<a.c><b.c><c.h><dir><sp ace.txt>" }, // sorted, no dotfiles
	{ DEF, ".*", "<.hid>" },
	{ DEF, "\"*\"", "<*>" },
	{ DEF, "'*.c'", "<*.c>" },
	{ DEF, "\\*.c", "<*.c>" },
	{ DEF, "'*'.c", "<*.c>" },
	{ DEF, "*'.c'", "<a.c><b.c>" }, // the wildcard is unquoted, the .c being quoted only makes it literal
	{ DEF, "*.zzz", "<*.zzz>" }, // no match = stays as it was
	{ DEF, "?.c", "<a.c><b.c>" },
	{ DEF, "[ab].c", "<a.c><b.c>" },
	{ DEF, "[!a].c", "<b.c>" },
	{ DEF, "[a-b]*", "<a.c><b.c>" },
	{ DEF, "dir/*", "<dir/x.c><dir/y.h>" },
	{ DEF, "*/x.c", "<dir/x.c>" },
	{ DEF, "d*/*.h", "<dir/y.h>" },
	{ DEF, "dir/.*", "<dir/.z>" },
	{ DEF, "*/", "<dir/>" },
	{ DEF, "sp*", "<sp ace.txt>" }, // a name with a space is still ONE field
	{ DEF, "$star", "<a.c><b.c>" }, // results of expansions glob too
	{ DEF, "\"$star\"", "<*.c>" },
	{ DEF, "[", "<[>" },
	{ DEF, "[a", "<[a>" },
	{ DEF, "nope/*", "<nope/*>" },
};

// the value of NAME=value in the same table style
static const struct { const char *in, *want; } assign_cases[] = {
	{ "a\\ b", "a b" },
	{ "$x", "a b" }, // no splitting
	{ "\"$x\"", "a b" },
	{ "$x$x", "a ba b" },
	{ "", "" },
	{ "$u", "" },
	{ "*.c", "*.c" }, // no globbing
	{ "~/b", "/home/t/b" },
	{ "~/b:~/c", "/home/t/b:/home/t/c" }, // a tilde after every : in an assignment
	{ "x:~", "x:/home/t" },
	{ "x~", "x~" },
	{ "'~'", "~" },
	{ "$@", "p1 p 2 p3" },
	{ "$*", "p1 p 2 p3" },
	{ "a$(b c)", "ab c" },
	{ "${x", NULL }, // error
};

// expand_one is for redirect targets: exactly one field or its an error
static const struct { const char *in, *want; } one_cases[] = {
	{ "\"$x\"", "a b" },
	{ "plain", "plain" },
	{ "~/f", "/home/t/f" },
	{ "*.zzz", "*.zzz" },
	{ "$x", NULL }, // 2 fields
	{ "$u", NULL }, // 0 fields
	{ "*.c", NULL }, // matches 2 files
};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static void render(const char *in, char *out, size_t cap) {
	StrList l = { NULL, 0, 0 };
	size_t n = 0;
	out[0] = '\0';

	if (expand_word(in, &l) < 0) { snprintf(out, cap, "ERR"); strlist_free(&l); return; }
	for (size_t i = 0; i < l.n; i++) n += snprintf(out + n, cap - n, "<%s>", l.v[i]);
	strlist_free(&l);
}

static void touch(const char *path) {
	FILE *f = fopen(path, "w");
	if (f) fclose(f);
}

int main(void) {
	int failed = 0;
	char got[1024], tmpl[] = "/tmp/katsh-test-XXXXXX";

	if (!freopen("/dev/null", "w", stderr)) return 1; // expansion errors get printed, hiding em

	if (!mkdtemp(tmpl) || chdir(tmpl) != 0) { printf("cant make the temp dir\n"); return 1; }
	touch("a.c"); touch("b.c"); touch("c.h"); touch(".hid"); touch("sp ace.txt");
	mkdir("dir", 0755);
	touch("dir/x.c"); touch("dir/y.h"); touch("dir/.z");

	vars_init(NULL);
	params_init("katsh");
	var_set("HOME", "/home/t", 1);
	var_set("x", "a b", 0);
	var_set("e", "", 0);
	var_set("star", "*.c", 0);
	var_set("w", "  a \t b\n", 0);
	var_set("c", "a:b::c:", 0);
	var_set("l", ":a", 0);
	var_set("t", "a:", 0);
	var_set("cc", ":", 0);
	var_set("d", "a::", 0);
	var_set("m", " a : b ", 0);
	var_set("ban", "banana", 0);
	char *ps[] = { "p1", "p 2", "p3" };
	params_set(ps, 3);

	for (size_t i = 0; i < COUNT(cases); i++) {
		if (cases[i].ifs) var_set("IFS", cases[i].ifs, 0);
		else var_unset("IFS");

		render(cases[i].in, got, sizeof(got));
		if (strcmp(got, cases[i].want) != 0) {
			printf("FAIL expand %-18s got '%s'\n%*swant '%s'\n", cases[i].in, got, 30, "", cases[i].want);
			failed++;
		}
	}
	var_unset("IFS");

	for (size_t i = 0; i < COUNT(assign_cases); i++) {
		char *r = expand_assign(assign_cases[i].in);
		if ((r == NULL) != (assign_cases[i].want == NULL) || (r && strcmp(r, assign_cases[i].want) != 0)) {
			printf("FAIL assign %-18s got '%s' want '%s'\n", assign_cases[i].in, r ? r : "(error)", assign_cases[i].want ? assign_cases[i].want : "(error)");
			failed++;
		}
		ksh_free(r);
	}

	for (size_t i = 0; i < COUNT(one_cases); i++) {
		int ambiguous;
		char *r = expand_one(one_cases[i].in, &ambiguous);
		if ((r == NULL) != (one_cases[i].want == NULL) || (r && strcmp(r, one_cases[i].want) != 0)) {
			printf("FAIL one    %-18s got '%s' want '%s'\n", one_cases[i].in, r ? r : "(error)", one_cases[i].want ? one_cases[i].want : "(error)");
			failed++;
		}
		ksh_free(r);
	}

	// $$ & ~root depend on the machine, so they cant sit in the table
	render("$$", got, sizeof(got));
	char want[64];
	shell_pid = 4242;
	render("$$", got, sizeof(got));
	snprintf(want, sizeof(want), "<4242>");
	if (strcmp(got, want) != 0) { printf("FAIL expand $$ got '%s'\n", got); failed++; }

	struct passwd *pw = getpwnam("root");
	if (pw) {
		char *r = expand_assign("~root/x");
		snprintf(want, sizeof(want), "%s/x", pw->pw_dir);
		if (!r || strcmp(r, want) != 0) { printf("FAIL ~root got '%s' want '%s'\n", r ? r : "(error)", want); failed++; }
		ksh_free(r);
	}

	size_t total = COUNT(cases) + COUNT(assign_cases) + COUNT(one_cases) + 2;
	if (chdir("/") == 0) { char cmd[64]; snprintf(cmd, sizeof(cmd), "rm -rf %s", tmpl); if (system(cmd)) {} }
	printf("expand: %zu/%zu passed\n", total - (size_t)failed, total);
	return failed != 0;
}
