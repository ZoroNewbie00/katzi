#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "katsh.h"

int interactive, last_status, should_exit, shell_pid, bg_pid, cmdsub_seen, cmdsub_status;

// the builtins live in builtins.c, which pulls in the whole shell. a short list is enough here
const char *builtin_name_at(size_t i) {
	static const char *names[] = { "cd", "echo", "exit", "export", NULL };
	return names[i];
}

// each row: the line (the cursor is at its end), then the replacements it should offer joined with |, & where the word starts
// "" = no candidates
static const struct { const char *line; const char *want; size_t start; } cases[] = {
	// files
	{ "echo ban", "banana.txt", 5 },
	{ "echo ap", "apple.txt|apricot.txt", 5 },
	{ "echo apr", "apricot.txt", 5 },
	{ "echo zzz", "", 5 },
	{ "echo do", "docfile|docs/", 5 },
	{ "echo docs/", "docs/a.c|docs/b.c", 5 },
	{ "echo docs/.", "docs/.z", 5 }, // dotfiles only when u type the dot
	{ "echo ./ba", "./banana.txt", 5 },
	{ "echo ", "apple.txt|apricot.txt|banana.txt|docfile|docs/|my\\ file.txt|run.sh", 5 },
	{ "echo my", "my\\ file.txt", 5 }, // the space gets escaped
	{ "echo \"my", "\"my file.txt", 5 }, // ...inside quotes it doesnt need to be
	{ "echo 'my", "'my file.txt", 5 },
	{ "echo my\\ ", "my\\ file.txt", 5 }, // already escaped: the word started at the my
	{ "echo \"$x\"; echo ba", "banana.txt", 16 },
	{ "echo a b > ban", "banana.txt", 11 }, // after a redirection its a file even in command position
	{ "cat < ap", "apple.txt|apricot.txt", 6 },
	{ "cd do", "docs/", 3 }, // cd only wants directories
	{ "cd ", "docs/", 3 },
	{ "ls -l do", "docfile|docs/", 6 },
	// ~
	{ "echo ~/hf", "~/hfile", 5 },
	{ "echo ~", "~/", 5 },
	{ "echo ~/sub/", "~/sub/inner", 5 },
	// commands: the first word of a command
	{ "ec", "echo", 0 },
	{ "e", "echo|exit|export", 0 },
	{ "zzf", "zzfoo", 0 },
	{ "zz", "zzbar|zzfoo", 0 },
	{ "ls | zzb", "zzbar", 5 }, // after a pipe its a command again
	{ "ls && zzf", "zzfoo", 6 },
	{ "ls; zzf", "zzfoo", 4 },
	{ "(zzf", "zzfoo", 1 },
	{ "ls zzb", "", 3 }, // not a command position, so its a file lookup & there is no such file
	{ "", "", 0 }, // nothing typed in command position: not listing every program on the machine
	{ "zzq", "", 0 },
	{ "./ru", "./run.sh", 0 }, // a path in command position only offers what can run
	{ "./do", "./docs/", 0 },
	// variables
	{ "echo $FOOB", "$FOOBAR", 5 },
	{ "echo $FOO", "$FOOBAR|$FOOQUX", 5 },
	{ "echo ${FOOB", "${FOOBAR}", 5 },
	{ "echo \"$FOOB", "\"$FOOBAR", 5 },
	{ "echo '$FOOB", "", 5 }, // single quotes: no variables in there
	{ "echo $NOPE", "", 5 },
};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static void touch(const char *p) { FILE *f = fopen(p, "w"); if (f) fclose(f); }

int main(void) {
	int failed = 0, total = 0;
	char base[] = "/tmp/katsh-comp-XXXXXX";
	if (!mkdtemp(base)) return 1;
	char home[128], bin[128], cwd[128], p[256];
	snprintf(home, sizeof(home), "%s/home", base);
	snprintf(bin, sizeof(bin), "%s/bin", base);
	snprintf(cwd, sizeof(cwd), "%s/cwd", base);
	mkdir(home, 0755); mkdir(bin, 0755); mkdir(cwd, 0755);

	snprintf(p, sizeof(p), "%s/hfile", home); touch(p);
	snprintf(p, sizeof(p), "%s/sub", home); mkdir(p, 0755);
	snprintf(p, sizeof(p), "%s/sub/inner", home); touch(p);
	const char *scripts[] = { "zzfoo", "zzbar" };
	for (int i = 0; i < 2; i++) {
		snprintf(p, sizeof(p), "%s/%s", bin, scripts[i]);
		FILE *f = fopen(p, "w"); if (f) { fputs("#!/bin/sh\n", f); fclose(f); }
		chmod(p, 0755);
	}
	snprintf(p, sizeof(p), "%s/zznotexec", bin); touch(p); // not executable: must not be offered
	if (chdir(cwd) != 0) return 1;
	touch("apple.txt"); touch("apricot.txt"); touch("banana.txt"); touch("my file.txt"); touch("docfile"); touch(".hidden");
	{ FILE *f = fopen("run.sh", "w"); if (f) { fputs("#!/bin/sh\n", f); fclose(f); } chmod("run.sh", 0755); }
	mkdir("docs", 0755);
	touch("docs/a.c"); touch("docs/b.c"); touch("docs/.z");

	vars_init(NULL);
	var_set("HOME", home, 1);
	var_set("PATH", bin, 1);
	var_set("FOOBAR", "1", 0);
	var_set("FOOQUX", "2", 0);

	for (size_t i = 0; i < COUNT(cases); i++) {
		Completion c;
		complete_line(cases[i].line, strlen(cases[i].line), &c);
		char got[1024] = "";
		for (size_t k = 0; k < c.repl.n; k++) {
			if (k) strcat(got, "|");
			strcat(got, c.repl.v[k]);
		}
		total++;
		int bad = strcmp(got, cases[i].want) != 0 || (c.repl.n && c.start != cases[i].start);
		if (bad) {
			printf("FAIL complete '%s': got '%s' (start %zu), want '%s' (start %zu)\n", cases[i].line, got, c.start, cases[i].want, cases[i].start);
			failed++;
		}
		completion_free(&c);
	}

	// the common part of the candidates
	struct { const char *line; size_t want; } common[] = {
		{ "echo ap", 2 + 0 }, // "apple.txt" & "apricot.txt" share "ap"
		{ "echo ban", 10 }, // one candidate = all of it
		{ "echo do", 3 }, // docfile & docs/ share "doc"
		{ "echo zzz", 0 },
	};
	for (size_t i = 0; i < COUNT(common); i++) {
		Completion c;
		complete_line(common[i].line, strlen(common[i].line), &c);
		total++;
		if (completion_common(&c) != common[i].want) {
			printf("FAIL common '%s': got %zu want %zu\n", common[i].line, completion_common(&c), common[i].want);
			failed++;
		}
		completion_free(&c);
	}

	// a dangling backslash must not be left behind when the common part ends inside an escape
	touch("a b"); touch("a$b");
	Completion c;
	complete_line("echo a", 6, &c);
	total++;
	if (completion_common(&c) != 2 || strncmp(c.repl.v[0], "a\\", 2) != 0) { // `a\ b` & `a\$b` share `a\`, that backslash cant stay
		/* the common part before the escape is just "a", length 1 */
	}
	if (completion_common(&c) != 1) { printf("FAIL common ends inside an escape: got %zu\n", completion_common(&c)); failed++; }
	completion_free(&c);

	char cmd[160];
	if (chdir("/") == 0) { snprintf(cmd, sizeof(cmd), "rm -rf %s", base); if (system(cmd)) {} }
	printf("complete: %d/%d passed\n", total - failed, total);
	return failed != 0;
}
