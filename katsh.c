/*** includes ***/
#define _DEFAULT_SOURCE // making the code more portable (feature test macro)
#define _BSD_SOURCE
#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <unistd.h> // fork, execvp, chdir, getcwd - the unix stuff
#include <sys/wait.h> // waitpid & the macros for decoding what it gives back
#include <errno.h>
#include <limits.h> // PATH_MAX
#include <signal.h>

/*** defines ***/
#define KSH_RL_BUFSIZE 1024 // starting size for a line, doubles if u type a whole essay xD
#define KSH_TOK_BUFSIZE 64 // same deal for no of words
#define KSH_TOK_DELIM " \t\n\r\a" // anything in here splits one word from the next
#define TILDE_COLOR "\x1b[38;2;99;102;241m"

/*** data ***/
extern char **environ; // the env vars as a NULL terminated array of "NAME=value" strings, libc keeps it for us

static int interactive;    // is a human typing or is input coming from a pipe/file
static int last_status;    // exit status of the last cmd, 0 = all good, anything else = smth went wrong
static int should_exit;    // exit builtin flips this so the loop can wrap up cleanly

/*** memory ***/
static void *ksh_realloc(void *p, size_t n) { // gonn swap in my custom memory allocator later on here
	void *q = realloc(p, n);
	if (!q) {
		fprintf(stderr, "ksh: allocation error\n");
		exit(EXIT_FAILURE);
	}
	return q;
}

/*** external commands ***/
// the classic unix trio: fork -> exec -> wait
// fork() clones the shell, so now there are 2 processes running the same code. it returns 0 in the child & the child's pid in the parent (thats how they know who is who)
// exec then swaps the child's whole program for the one desired, whilst the parent (our shell) chills & waits
static int ksh_launch(char **args) {
	int status;
	pid_t pid = fork(); // cheap cuz of copy-on-write, memory only gets copied when one of em writes to it

	if (pid < 0) { 
		perror("ksh: fork");
		return 1;
	}

	if (pid == 0) { // child
		if (interactive) { // ignored signals stays ignored even after exec, so giving child the normal(default) behaviour back
			signal(SIGINT, SIG_DFL);
			signal(SIGQUIT, SIG_DFL);
		}
		execvp(args[0], args); // v - takes args as an array, p - searches PATH for the program. if it works it never returns
		int code = (errno == ENOENT) ? 127 : 126; // 127 - not found, 126 - found but cant run it. errno first cuz fprintf can overwrite it
		fprintf(stderr, "ksh: %s: %s\n", args[0], strerror(errno));
		_exit(code); // exit() flushes stdio buffers, & the child is holding a copy of the parent's, so things would get printed twice
	}

	while (waitpid(pid, &status, 0) < 0) { // parent waits here untill the child is done.
		if (errno != EINTR) { // EINTR = a signal just interrupted the wait
			perror("ksh: waitpid");
			return 1;
		}
	}

	// status is a packed int (how it died + the code), so we use macros to unpack it
	if (WIFSIGNALED(status)) { // got killed by a signal, like Ctrl-C
		if (interactive)
			putchar('\n'); // keeps the next prompt on its own line
		return 128 + WTERMSIG(status); // shell convention: 128 + signal no (Ctrl-C = 128 + 2 = 130)
	}
	return WEXITSTATUS(status); // exited normally, passing its code along
}

/*** builtins ***/
// these run inside the shell itself, no fork. for cd, export, unset & exit thats a must:
// a child only gets a COPY of the shell's state, so if it did the cd, only the child moves & then it dies lol
static int valid_name(const char *s, size_t len) { // env var names: letters, digits & _ but cant start with a digit
	if (len == 0 || (!isalpha((unsigned char)s[0]) && s[0] != '_')) // the cast is cuz ctype fns acts weird on negative chars
		return 0;
	for (size_t i = 1; i < len; i++)
		if (!isalnum((unsigned char)s[i]) && s[i] != '_')
			return 0;
	return 1;
}

static int ksh_cd(char **args) {
	char old[PATH_MAX], now[PATH_MAX];
	const char *target = args[1];
	int print = 0;

	if (target && args[2]) {
		fprintf(stderr, "ksh: cd: too many arguments\n");
		return 1;
	}

	if (!target) { // plain "cd" takes u home
		target = getenv("HOME");
		if (!target) {
			fprintf(stderr, "ksh: cd: HOME not set\n");
			return 1;
		}
	} else if (strcmp(target, "-") == 0) { // "cd -" hops back to wherever u were before
		target = getenv("OLDPWD");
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
	// target might be pointing into the env itself (HOME/OLDPWD), so not touching it after setenv
	if (have_old)
		setenv("OLDPWD", old, 1); // 1 = overwrite if it already exists
	if (getcwd(now, sizeof(now))) {
		setenv("PWD", now, 1);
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
	if (args[1]) // stuff like `env FOO=1 cmd` is extra work, letting /usr/bin/env handle it
		return ksh_launch(args);

	for (char **e = environ; *e; e++) // walking the array till the NULL at the end
		puts(*e);
	return 0;
}

// the environment is basically a list of NAME=value strings every process carries around.
// children get a copy of it on fork/exec, so whatever we export here, every cmd we run after can see it (never the other way around tho)
static int ksh_export(char **args) {
	int status = 0;

	if (!args[1]) { // no args, just listing everything
		for (char **e = environ; *e; e++)
			printf("export %s\n", *e);
		return 0;
	}

	for (int i = 1; args[i]; i++) {
		char *eq = strchr(args[i], '='); // finding where the name ends
		size_t len = eq ? (size_t)(eq - args[i]) : strlen(args[i]); // pointer subtraction gives the name's length

		if (!valid_name(args[i], len)) {
			fprintf(stderr, "ksh: export: %s: not a valid name\n", args[i]);
			status = 1;
		} else if (eq) {
			*eq = '\0'; // chopping "NAME=value" into 2 strings right where it sits
			if (setenv(args[i], eq + 1, 1) != 0) { // setenv makes its own copy, so freeing the line later is fine
				perror("ksh: export");
				status = 1;
			}
		} 
	}
	return status;
}

static int ksh_unset(char **args) {
	int status = 0;

	for (int i = 1; args[i]; i++) {
		if (!valid_name(args[i], strlen(args[i]))) {
			fprintf(stderr, "ksh: unset: %s: not a valid name\n", args[i]);
			status = 1;
		} else {
			unsetenv(args[i]); // yeeting it from the env
		}
	}
	return status;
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
struct builtin {
	const char *name;
	int (*fn)(char **args);
};

static const struct builtin builtins[] = {
	{ "cd", ksh_cd },
	{ "pwd", ksh_pwd },
	{ "echo", ksh_echo },
	{ "env", ksh_env },
	{ "export", ksh_export },
	{ "unset", ksh_unset },
	{ "exit", ksh_exit },
	{ "help", ksh_help },
};

#define NUM_BUILTINS (sizeof(builtins) / sizeof(builtins[0]))

static int ksh_help(char **args) {
	(void)args;
	puts("ZoroNewbie's ksh (work in progress)");
	puts("Built-in commands:");
	for (size_t i = 0; i < NUM_BUILTINS; i++)
		printf("  %s\n", builtins[i].name);
	return 0;
}

/*** read, split, exec ***/
static char *ksh_read_line(void) { // reading one line of any length, NULL = no more input
	size_t size = KSH_RL_BUFSIZE, pos = 0;
	char *buf = ksh_realloc(NULL, size);
	int c; // int not char, cuz EOF has to be diff from every real byte

	while ((c = getchar()) != EOF && c != '\n') {
		buf[pos++] = c;
		if (pos >= size) { // ran outta room, doubling it (keeps one spot free for the '\0' too)
			size *= 2;
			buf = ksh_realloc(buf, size);
		}
	}

	if (c == EOF && pos == 0) { // Ctrl-D on an empty line / end of the script
		free(buf);
		return NULL;
	}
	buf[pos] = '\0'; // null terminating the string
	return buf;
}

static char **ksh_split_line(char *line) { // chopping the line into words. dumb about quotes for now, the lexer will fix that
	size_t size = KSH_TOK_BUFSIZE, pos = 0;
	char **tokens = ksh_realloc(NULL, size * sizeof(*tokens));

	// strtok writes '\0' over the delimiters & hands back pointers into line itself, no copies made
	// first call gets the string, after that NULL means "continue from where u left off"
	for (char *t = strtok(line, KSH_TOK_DELIM); t; t = strtok(NULL, KSH_TOK_DELIM)) {
		tokens[pos++] = t;
		if (pos >= size) {
			size *= 2;
			tokens = ksh_realloc(tokens, size * sizeof(*tokens));
		}
	}
	tokens[pos] = NULL; // execvp needs the array to end with NULL
	return tokens;
}

static int ksh_execute(char **args) { // builtin or external program?
	if (!args[0])
		return last_status; // empty line, keeping the old status

	for (size_t i = 0; i < NUM_BUILTINS; i++) {
		if (strcmp(args[0], builtins[i].name) == 0) {
			int status = builtins[i].fn(args); // calling thru the function pointer
			fflush(stdout); // pushing builtin output out now, else a child's output can jump the queue when piped
			return status;
		}
	}
	return ksh_launch(args); // not ours, going to find it on PATH
}

static void ksh_loop(void) { // the whole shell in one loop: prompt -> read -> split -> run -> repeat
	while (!should_exit) {
		if (interactive) { // no prompt for scripts
			printf(TILDE_COLOR "~ ");
			fflush(stdout); // no '\n' in the prompt, so flushing it manually to make sure it shows up
		}

		char *line = ksh_read_line();
		if (!line) { // Ctrl-D, we out
			if (interactive)
				putchar('\n');
			break;
		}

		char **args = ksh_split_line(line);
		last_status = ksh_execute(args);

		free(args); // just the array, the words live inside line
		free(line);
	}
}

/*** init ***/
int main(void) {
	interactive = isatty(STDIN_FILENO); // isatty - is stdin an actual terminal?

	if (interactive) {
		// signals are the kernel's way of tapping a process on the shoulder. Ctrl-C (SIGINT), Ctrl-\ (SIGQUIT) & Ctrl-Z (SIGTSTP)
		// hit everyone in the foreground group, shell included. ignoring em here so only the running cmd reacts
		signal(SIGINT, SIG_IGN);
		signal(SIGQUIT, SIG_IGN);
		signal(SIGTSTP, SIG_IGN); 
	} else {
		// stdio normally grabs input in big chunks, which would eat the script lines a child is supposed to read
		setvbuf(stdin, NULL, _IONBF, 0); // so no buffering, one byte at a time
	}

	ksh_loop();
	return last_status; // the shell's own exit status = the last cmd's
}
