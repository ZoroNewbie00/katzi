/*** includes ***/
#include <ctype.h>
#include <errno.h>
#include <limits.h> // PATH_MAX
#include <stdlib.h>
#include <string.h>
#include <unistd.h> // chdir, getcwd

#include "katsh.h"

/*** builtins ***/
// these run inside the shell itself, no fork. cd, export, unset & exit:
// a child only gets a COPY of the shell's state, so if it did the cd, only the child moves & then it dies lol
static int ksh_cd(char **args) {
	char old[PATH_MAX], now[PATH_MAX];
	const char *target = args[1];
	int print = 0;

	if (target && args[2]) {
		fprintf(stderr, "ksh: cd: too many arguments\n");
		return 1;
	}

	if (!target) { // plain "cd" takes u home
		target = var_get("HOME");
		if (!target) {
			fprintf(stderr, "ksh: cd: HOME not set\n");
			return 1;
		}
	} else if (strcmp(target, "-") == 0) { // "cd -" hops back to wherever u were before
		target = var_get("OLDPWD");
		if (!target) {
			fprintf(stderr, "ksh: cd: OLDPWD not set\n");
			return 1;
		}
		print = 1; // & it prints where u landed, like the real shells do
	}

	int have_old = getcwd(old, sizeof(old)) != NULL; // remembering where we are before moving

	if (chdir(target) != 0) { // chdir - changes the working dir of this process
		fprintf(stderr, "ksh: cd: %s: %s\n", target, strerror(errno));
		return 1;
	}

	// chdir doesnt touch PWD/OLDPWD, updating those is on us
	// target might be pointing into a variable's value (HOME/OLDPWD), so not touching it after var_set
	if (have_old)
		var_set("OLDPWD", old, 1); // 1 = exported too
	if (getcwd(now, sizeof(now))) {
		var_set("PWD", now, 1);
		if (print)
			puts(now);
	}
	return 0;
}

static int ksh_pwd(char **args) {
	char cwd[PATH_MAX];
	(void)args; // not using it, this just shuts the compiler up

	if (!getcwd(cwd, sizeof(cwd))) {
		perror("ksh: pwd");
		return 1;
	}
	puts(cwd);
	return 0;
}

static int ksh_echo(char **args) {
	int i = 1, newline = 1; // starting at 1 cuz args[0] is "echo" itself

	if (args[1] && strcmp(args[1], "-n") == 0) { // -n = dont add the newline
		newline = 0;
		i++;
	}
	for (int first = i; args[i]; i++)
		printf("%s%s", i > first ? " " : "", args[i]); // space between words, none before the first
	if (newline)
		putchar('\n');
	return 0;
}

static int ksh_env(char **args) {
	if (args[1]) // stuff like `env FAH=1 cmd` is extra work, letting /usr/bin/env handle it for now
		return ksh_launch(args, NULL); // NULL cuz any redirections are already applied to us & the child inherits them

	char **envp = vars_envp(); // only the exported ones are part of the environment
	for (char **e = envp; *e; e++)
		puts(*e);
	envp_free(envp);
	return 0;
}

static void print_quoted(const char *v) { // 'it'\''s' - single quotes around it, & a ' inside becomes '\'' so the output can be pasted back in
	putchar('\'');
	for (; *v; v++) {
		if (*v == '\'') fputs("'\\''", stdout);
		else putchar(*v);
	}
	putchar('\'');
}

// listing for `export`, `readonly` & `set` (no args). which = 'x' exported only, 'r' readonly only, 0 = everything
static void list_vars(char which, const char *prefix) {
	size_t n;
	const Var **all = vars_sorted(&n);
	for (size_t i = 0; i < n; i++) {
		if ((which == 'x' && !all[i]->exported) || (which == 'r' && !all[i]->readonly)) continue;
		printf("%s%s", prefix, all[i]->name);
		if (all[i]->value) {
			putchar('=');
			print_quoted(all[i]->value);
		}
		putchar('\n');
	}
	free(all);
}

// the environment is basically a list of NAME=value strings every process carries around.
// children get a copy of it on fork/exec, so whatever we export here, every cmd we run after can see it (never the other way around tho)
// a variable that isnt exported is only the shell's own: `x=1` then `sh -c 'echo $x'` prints nothing
static int ksh_export(char **args) {
	int status = 0;

	if (!args[1]) { // no args, just listing everything
		list_vars('x', "export ");
		return 0;
	}

	for (int i = 1; args[i]; i++) {
		char *eq = strchr(args[i], '='); // finding where the name ends
		size_t len = eq ? (size_t)(eq - args[i]) : strlen(args[i]); // pointer subtraction gives the name's length

		if (!var_valid_name(args[i], len)) {
			fprintf(stderr, "ksh: export: %s: not a valid name\n", args[i]);
			status = 1;
		} else if (eq) {
			*eq = '\0'; // chopping "NAME=value" into 2 strings right where it sits
			if (var_set(args[i], eq + 1, 1) < 0) {
				fprintf(stderr, "ksh: export: %s: readonly variable\n", args[i]);
				status = 1;
			}
		} else var_export(args[i]); // `export NAME` flags a var that already exists (or will exist)
	}
	return status;
}

static int ksh_readonly(char **args) { // like export, but the variable can never be changed or unset again
	int status = 0;

	if (!args[1]) {
		list_vars('r', "readonly ");
		return 0;
	}

	for (int i = 1; args[i]; i++) {
		char *eq = strchr(args[i], '=');
		size_t len = eq ? (size_t)(eq - args[i]) : strlen(args[i]);

		if (!var_valid_name(args[i], len)) {
			fprintf(stderr, "ksh: readonly: %s: not a valid name\n", args[i]);
			status = 1;
			continue;
		}
		if (eq) *eq = '\0';
		if (var_readonly(args[i], eq ? eq + 1 : NULL) < 0) {
			fprintf(stderr, "ksh: readonly: %s: already readonly\n", args[i]);
			status = 1;
		}
	}
	return status;
}

static int ksh_unset(char **args) {
	int status = 0;

	for (int i = 1; args[i]; i++) {
		if (!var_valid_name(args[i], strlen(args[i]))) {
			fprintf(stderr, "ksh: unset: %s: not a valid name\n", args[i]);
			status = 1;
		} else if (var_unset(args[i]) < 0) { // yeeting it from the table
			fprintf(stderr, "ksh: unset: %s: readonly variable\n", args[i]);
			status = 1;
		}
	}
	return status;
}

// the only forms so far: `set` lists the variables, `set -- a b c` / `set a b c` replaces $1 $2 $3...
static int ksh_set(char **args) {
	if (!args[1]) {
		list_vars(0, "");
		return 0;
	}

	int first = 1;
	if (strcmp(args[1], "--") == 0) first = 2; // everything after -- is data, even if it starts with a -
	else if (args[1][0] == '-' || args[1][0] == '+') {
		fprintf(stderr, "ksh: set: %s: options aren't supported yet\n", args[1]);
		return 2;
	}

	size_t n = 0;
	while (args[first + (int)n]) n++;
	params_set(&args[first], n);
	return 0;
}

static int ksh_shift(char **args) { // drops $1 (or the first n), the rest move down: $2 becomes $1
	size_t n = 1;

	if (args[1]) {
		char *end;
		long v = strtol(args[1], &end, 10);
		if (*args[1] == '\0' || *end != '\0' || v < 0) {
			fprintf(stderr, "ksh: shift: %s: numeric argument required\n", args[1]);
			return 2;
		}
		n = (size_t)v;
	}
	if (params_shift(n) < 0) {
		fprintf(stderr, "ksh: shift: shift count out of range\n");
		return 1;
	}
	return 0;
}

static int ksh_exit(char **args) {
	long code = last_status; // plain "exit" passes on the last cmd's status

	if (args[1]) {
		char *end; // strtol points this at the first char it couldnt read, so leftovers = not a number (atoi cant tell us that)
		code = strtol(args[1], &end, 10);
		if (*args[1] == '\0' || *end != '\0') {
			fprintf(stderr, "ksh: exit: %s: numeric argument required\n", args[1]);
			return 2;
		}
		if (args[2]) {
			fprintf(stderr, "ksh: exit: too many arguments\n");
			return 1;
		}
	}
	should_exit = 1; // not calling exit() right here, letting the loop finish & free its stuff
	return (int)(code & 0xFF); // only the low 8 bits make it to the parent, so 0-255
}

static int ksh_help(char **args); // prototype cuz the table below needs it, but it needs the table to print

// a name + function pointer for each builtin. `int (*fn)(char **)` = fn points to a function that takes args & returns an int
// so adding a new builtin is just one new row here, no giant if-else chain
static const struct builtin builtins[] = {
	{ "cd", ksh_cd },
	{ "pwd", ksh_pwd },
	{ "echo", ksh_echo },
	{ "env", ksh_env },
	{ "export", ksh_export },
	{ "readonly", ksh_readonly },
	{ "unset", ksh_unset },
	{ "set", ksh_set },
	{ "shift", ksh_shift },
	{ "exit", ksh_exit },
	{ "help", ksh_help },
};

#define NUM_BUILTINS (sizeof(builtins) / sizeof(builtins[0]))

static int ksh_help(char **args) {
	(void)args;
	puts("ZoroNewbie's katsh (work in progress)");
	puts("Built-in commands:");
	for (size_t i = 0; i < NUM_BUILTINS; i++)
		printf("  %s\n", builtins[i].name);
	return 0;
}

const struct builtin *find_builtin(const char *name) { // NULL = not a builtin
	for (size_t i = 0; i < NUM_BUILTINS; i++)
		if (strcmp(name, builtins[i].name) == 0) return &builtins[i];
	return NULL;
}
