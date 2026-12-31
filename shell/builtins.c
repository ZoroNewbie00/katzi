/*** includes ***/
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h> // PATH_MAX
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <signal.h>
#include <sys/resource.h> // ulimit & times
#include <sys/stat.h> // umask
#include <termios.h>  // read -n
#include <time.h>     // read -t
#include <unistd.h> // chdir, getcwd

#include "katsh.h"

/*** builtins ***/
// these run inside the shell itself, no fork. cd, export, unset & exit:
// a child only gets a COPY of the shell's state, so if it did the cd, only the child moves & then it dies lol
int pwd_is_right(void) { // $PWD can lie (deleted dir, someone set it by hand), so comparing it with "."
	const char *pwd = var_get("PWD");
	struct stat a, b;
	return pwd && pwd[0] == '/' && stat(pwd, &a) == 0 && stat(".", &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

// the -L (default) way: work out the new path as TEXT, so `cd ..` out of a symlinked dir goes back the way u came
static int logical_path(const char *target, char *out, size_t sz) { // 0 = couldnt
	size_t len = 0;
	if (target[0] != '/') {
		const char *pwd = var_get("PWD");
		if (!pwd || pwd[0] != '/' || strlen(pwd) >= sz) return 0;
		len = strlen(pwd);
		memcpy(out, pwd, len);
		while (len && out[len - 1] == '/') len--;
	}
	for (const char *p = target; *p;) {
		size_t n = strcspn(p, "/");
		if (n == 2 && p[0] == '.' && p[1] == '.') {
			struct stat st;
			out[len] = '\0';
			if (len && (stat(out, &st) != 0 || !S_ISDIR(st.st_mode))) return 0; // `nope/..` has to fail
			while (len && out[--len] != '/') {}
		} else if (n && !(n == 1 && p[0] == '.')) {
			if (len + n + 2 > sz) return 0;
			out[len++] = '/';
			memcpy(out + len, p, n);
			len += n;
		}
		p += n;
		while (*p == '/') p++;
	}
	if (!len) out[len++] = '/';
	out[len] = '\0';
	return 1;
}

// -L & -P, shared by cd & pwd. gives back where the real args start, -1 = bad option
static int link_opts(char **args, int *physical) {
	int i = 1;
	*physical = 0;
	for (; args[i] && args[i][0] == '-' && args[i][1]; i++) { // a lone "-" isnt an option
		if (strcmp(args[i], "--") == 0) return i + 1;
		for (const char *c = args[i] + 1; *c; c++) {
			if (*c != 'L' && *c != 'P') {
				fprintf(stderr, "ksh: %s: -%c: invalid option\n", args[0], *c);
				return -1;
			}
			*physical = *c == 'P';
		}
	}
	return i;
}

static int ksh_cd(char **args) {
	char old[PATH_MAX], now[PATH_MAX], path[PATH_MAX];
	int print = 0, physical;
	int i = link_opts(args, &physical);
	if (i < 0) return 2;
	const char *target = args[i];

	if (target && args[i + 1]) {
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

	// remembering where we are before moving
	const char *pwd = var_get("PWD");
	int have_old = pwd && *pwd && strlen(pwd) < sizeof(old);
	if (have_old) strcpy(old, pwd);
	else have_old = getcwd(old, sizeof(old)) != NULL;

	int logical = !physical && *target && logical_path(target, path, sizeof(path)) && chdir(path) == 0;
	if (!logical && chdir(target) != 0) { // chdir - changes the working dir of this process
		fprintf(stderr, "ksh: cd: %s: %s\n", target, strerror(errno));
		return 1;
	}

	// chdir doesnt touch PWD/OLDPWD, updating those is on us
	// target might be pointing into a variable's value (HOME/OLDPWD), so not touching it after var_set
	if (have_old)
		var_set("OLDPWD", old, 1); // 1 = exported too
	const char *landed = logical ? path : getcwd(now, sizeof(now));
	if (landed) {
		var_set("PWD", landed, 1);
		if (print)
			puts(landed);
	}
	return 0;
}

static int ksh_pwd(char **args) {
	char cwd[PATH_MAX];
	int physical;
	if (link_opts(args, &physical) < 0) return 2;

	if (!physical && pwd_is_right()) {
		puts(var_get("PWD"));
		return 0;
	}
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

	if (!args[1] || (strcmp(args[1], "-p") == 0 && !args[2])) { // no args, just listing everything
		list_vars('x', "export ");
		return 0;
	}

	for (int i = 1; args[i]; i++) {
		char *eq = strchr(args[i], '='); // finding where the name ends
		size_t len = eq ? (size_t)(eq - args[i]) : strlen(args[i]); // pointer subtraction gives the name's length

		if (!var_valid_name(args[i], len)) {
			fprintf(stderr, "ksh: export: %s: not a valid name\n", args[i]);
			status = 2;
			shell_fatal(2);
		} else if (eq) {
			*eq = '\0'; // chopping "NAME=value" into 2 strings right where it sits
			if (var_set(args[i], eq + 1, 1) < 0) {
				fprintf(stderr, "ksh: export: %s: readonly variable\n", args[i]);
				status = 2;
				shell_fatal(2);
			}
		} else var_export(args[i]); // `export NAME` flags a var that already exists (or will exist)
	}
	return status;
}

static int ksh_readonly(char **args) { // like export, but the variable can never be changed or unset again
	int status = 0;

	if (!args[1] || (strcmp(args[1], "-p") == 0 && !args[2])) {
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
	int status = 0, i = 1, fns = 0;
	for (; args[i] && args[i][0] == '-' && args[i][1]; i++) { // -f = functions, -v = variables (the default)
		if (!strcmp(args[i], "-f")) fns = 1;
		else if (!strcmp(args[i], "-v")) fns = 0;
		else if (!strcmp(args[i], "--")) { i++; break; }
		else { fprintf(stderr, "ksh: unset: %s: invalid option\n", args[i]); shell_fatal(2); return 2; }
	}

	for (; args[i]; i++) {
		if (fns) func_unset(args[i]);
		else if (!var_valid_name(args[i], strlen(args[i]))) {
			fprintf(stderr, "ksh: unset: %s: not a valid name\n", args[i]);
			status = 1;
		} else if (var_unset(args[i]) < 0) { // yeeting it from the table
			fprintf(stderr, "ksh: unset: %s: readonly variable\n", args[i]);
			status = 2;
			shell_fatal(2);
		}
	}
	return status;
}

// `set -eu`, `set +x`, `set -o pipefail`, `set -- a b c` (replaces $1 $2 $3...). - turns an option on & + turns it off, yea
static int ksh_set(char **args) {
	if (!args[1]) {
		list_vars(0, "");
		return 0;
	}

	int i = 1, params = 0, was_m = opt.m;
	for (; args[i]; i++) {
		const char *a = args[i];
		if (!strcmp(a, "--")) { i++; params = 1; break; } // everything after -- is data, even if it starts with a -
		if ((a[0] != '-' && a[0] != '+') || !a[1]) break;
		int on = a[0] == '-';
		for (const char *c = a + 1; *c; c++) {
			const char *name = NULL;
			if (*c == 'o') name = args[i + 1] ? args[++i] : NULL; // -euo pipefail: the o takes the next word
			if (set_option(*c, name, on) < 0) {
				fprintf(stderr, "ksh: set: %c%s: invalid option\n", a[0], name ? name : (char[]){ *c, 0 });
				shell_fatal(2);
				return 2;
			}
		}
	}

	if (opt.m != was_m) jobs_monitor(opt.m);

	if (params || args[i]) {
		size_t n = 0;
		while (args[i + (int)n]) n++;
		params_set(&args[i], n);
	}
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
		shell_fatal(1);
		return 1;
	}
	return 0;
}

// a small "give me the number after the command" for exit, return, break, continue
static int count_arg(char **args, long fallback, long *out) {
	*out = fallback;
	if (!args[1]) return 0;
	char *end; // strtol points this at the first char it couldnt read, so leftovers = not a number (atoi cant tell us that)
	*out = strtol(args[1], &end, 10);
	if (*args[1] == '\0' || *end != '\0' || *out < 0) {
		fprintf(stderr, "ksh: %s: %s: numeric argument required\n", args[0], args[1]);
		shell_fatal(2);
		return -1;
	}
	if (args[2]) {
		fprintf(stderr, "ksh: %s: too many arguments\n", args[0]);
		return -1;
	}
	return 0;
}

static int ksh_exit(char **args) {
	long code;
	// plain "exit" passes on the last cmd's status (inside a trap, the status from before the trap)
	if (count_arg(args, trap_status >= 0 ? trap_status : last_status, &code) < 0) return 2;
	flow = FLOW_EXIT; // not calling exit() right here, letting everything finish & free its stuff
	return (int)(code & 0xFF); // only the low 8 bits make it to the parent, so 0-255
}

static int ksh_return(char **args) {
	long code;
	if (count_arg(args, last_status, &code) < 0) return 2;
	flow = func_depth || dot_depth ? FLOW_RETURN : FLOW_EXIT; // at the top of a script theres nothing to return to
	return (int)(code & 0xFF);
}

static int ksh_loop_control(char **args) { // break [n] & continue [n]
	long n;
	if (count_arg(args, 1, &n) < 0) return 2;
	if (n < 1) {
		fprintf(stderr, "ksh: %s: loop count out of range\n", args[0]);
		return 1;
	}
	if (!loop_depth) return 0; // no loop around us, nothing to do
	flow_count = n > loop_depth ? loop_depth : (int)n;
	flow = args[0][0] == 'b' ? FLOW_BREAK : FLOW_CONTINUE;
	return 0;
}

static int ksh_true(char **args) { // also `:`, which does nothing but still expands its arguments: `: ${x:=5}`
	(void)args;
	return 0;
}

static int ksh_false(char **args) {
	(void)args;
	return 1;
}

static int ksh_eval(char **args) { // glue the args together & run em as shell code
	size_t len = 1;
	for (int i = 1; args[i]; i++) len += strlen(args[i]) + 1;
	char *code = ksh_malloc(len), *t = code;
	for (int i = 1; args[i]; i++) t += sprintf(t, "%s%s", i > 1 ? " " : "", args[i]);
	*t = '\0';
	int status = run_string(code);
	ksh_free(code);
	return status;
}

static int ksh_source(char **args) { // `. file` runs it in THIS shell, so its variables & functions stick around
	if (!args[1]) {
		fprintf(stderr, "ksh: %s: filename argument required\n", args[0]);
		shell_fatal(2);
		return 2;
	}
	char *path = find_in_path(args[1], R_OK);
	FILE *f = NULL;
	if (path) {
		int fd = high_fd(open(path, O_RDONLY | O_CLOEXEC));
		if (fd >= 0) f = fdopen(fd, "r");
	}
	ksh_free(path);
	if (!f) {
		fprintf(stderr, "ksh: %s: %s: not found\n", args[0], args[1]);
		shell_fatal(2);
		return 2;
	}

	Params old = { NULL, 0, { 1, 0 } };
	int swapped = args[2] != NULL; // extra args become $1.. just while the file runs
	if (swapped) {
		size_t n = 0;
		while (args[2 + n]) n++;
		old = params_save();
		params_set(args + 2, n);
	}
	dot_depth++;
	int status = run_file(f);
	dot_depth--;
	if (flow == FLOW_RETURN) {
		flow = FLOW_NONE;
		status = last_status;
	}
	if (swapped) params_restore(old);
	fclose(f);
	return status;
}

/*** read ***/
static volatile sig_atomic_t read_killed; // ctrl-c while the terminal is in our weird mode

static void on_read_kill(int sig) {
	read_killed = sig;
}

static long long now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t); // monotonic = doesnt jump when the clock gets changed
	return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

// one byte per read() on purpose: whatever comes after the newline belongs to the next command
// -r raw, -p prompt, -t seconds, -n max chars (-t & -n arent POSIX, they work like bash)
static int ksh_read(char **args) {
	int raw = 0, i = 1;
	const char *prompt = NULL;
	double secs = -1; // no -t
	long nmax = -1;   // no -n
	for (; args[i] && args[i][0] == '-' && args[i][1]; i++) {
		if (!strcmp(args[i], "--")) { i++; break; }
		for (const char *c = args[i] + 1; *c; c++) {
			if (*c == 'r') { raw = 1; continue; }
			if (!strchr("ptn", *c)) { fprintf(stderr, "ksh: read: -%c: invalid option\n", *c); return 2; }
			char what = *c;
			const char *val = c[1] ? c + 1 : args[++i]; // -n5 & -n 5 both work
			if (!val) { fprintf(stderr, "ksh: read: -%c: option requires an argument\n", what); return 2; }
			char *end = NULL;
			if (what == 'p') prompt = val;
			else if (what == 't') secs = strtod(val, &end);
			else nmax = strtol(val, &end, 10);
			if (end && (end == val || *end || (what == 't' ? !(secs >= 0 && secs <= 1e9) : nmax < 0))) {
				fprintf(stderr, "ksh: read: %s: invalid number\n", val);
				return 2;
			}
			break; // the value ate the rest of this arg
		}
	}
	for (int k = i; args[k]; k++)
		if (!var_valid_name(args[k], strlen(args[k]))) { fprintf(stderr, "ksh: read: %s: not a valid name\n", args[k]); return 2; }
	if (prompt && isatty(0)) fputs(prompt, stderr);

	struct pollfd pf = { 0, POLLIN, 0 };
	if (secs == 0) return poll(&pf, 1, 0) > 0 ? 0 : 1; // `-t 0` only asks "is there smth to read"

	// a terminal normally hands over input a LINE at a time. -n wants it char by char, so canonical mode goes off for a bit
	struct termios cooked;
	struct sigaction catch_int, old_int;
	int restore = 0, caught = 0;
	if (nmax >= 0 && tcgetattr(0, &cooked) == 0) { // fails when stdin isnt a terminal, then theres nothing to do
		sigaction(SIGINT, NULL, &old_int);
		if (old_int.sa_handler == SIG_DFL) { // a ctrl-c would kill us & leave the terminal like that
			memset(&catch_int, 0, sizeof(catch_int));
			catch_int.sa_handler = on_read_kill;
			read_killed = 0;
			sigaction(SIGINT, &catch_int, NULL);
			caught = 1;
		}
		struct termios one = cooked;
		one.c_lflag &= ~(tcflag_t)ICANON;
		one.c_cc[VMIN] = 1;
		one.c_cc[VTIME] = 0;
		restore = tcsetattr(0, TCSANOW, &one) == 0;
	}

	size_t len = 0, cap = 128;
	char *line = ksh_malloc(cap), *lit = ksh_malloc(cap); // lit[k] = that char was escaped, so it cant split
	int status = 0, escaped = 0;
	long chars = 0;
	int more = 0; // bytes still missing from a multibyte (UTF-8) char
	long long deadline = secs > 0 ? now_ms() + (long long)(secs * 1000) : 0;

	while (nmax < 0 || chars < nmax || more) {
		if (deadline) {
			long long left = deadline - now_ms();
			int ready = left > 0 ? poll(&pf, 1, left > 60000 ? 60000 : (int)left) : 0;
			if (ready == 0 && left > 60000) continue;
			if (ready == 0) { status = 128 + SIGALRM; break; } // took too long, same status as bash
		}
		char c;
		ssize_t r = read(0, &c, 1); // a signal makes the poll() or this one come back early
		if (r < 0 && errno == EINTR) {
			int sig = read_killed ? (int)read_killed : traps_pending();
			if (sig) { status = 128 + sig; break; }
			continue;
		}
		if (r <= 0) { status = 1; break; } // end of input, whatever we got still gets assigned
		if (c == '\0') continue;
		if (restore && c == cooked.c_cc[VEOF] && !len) { status = 1; break; } // Ctrl-D is just a byte in this mode
		if (more && ((unsigned char)c & 0xC0) == 0x80) more--;
		else {
			unsigned char u = (unsigned char)c;
			more = (u & 0xE0) == 0xC0 ? 1 : (u & 0xF0) == 0xE0 ? 2 : (u & 0xF8) == 0xF0 ? 3 : 0;
			if (!(c == '\\' && !raw && !escaped) && c != '\n') chars++;
		}
		if (!raw && !escaped && c == '\\') { escaped = 1; continue; }
		if (c == '\n') {
			if (!escaped) break;
			escaped = 0; // backslash-newline: the line goes on
			continue;
		}
		if (len + 1 >= cap) {
			cap *= 2;
			line = ksh_realloc(line, cap);
			lit = ksh_realloc(lit, cap);
		}
		line[len] = c;
		lit[len++] = (char)escaped;
		escaped = 0;
	}
	line[len] = '\0';
	if (restore) tcsetattr(0, TCSANOW, &cooked);
	if (caught) {
		sigaction(SIGINT, &old_int, NULL);
		if (read_killed) raise(SIGINT); // terminal is back to normal, now it can do its thing
	}

	// splitting on IFS: each name gets one field, the last one gets all thats left
	const char *ifs = var_get("IFS");
	if (!ifs) ifs = " \t\n";
#define SEP(k) (!lit[k] && strchr(ifs, line[k]))
#define WSP(k) (SEP(k) && (line[k] == ' ' || line[k] == '\t' || line[k] == '\n'))

	static char reply[] = "REPLY";
	char *none[] = { reply, NULL };
	char **names = args[i] ? args + i : none;
	size_t p = 0;
	while (p < len && WSP(p)) p++;

	for (int k = 0; names[k]; k++) {
		size_t start = p, end;
		while (p < len && !SEP(p)) p++;
		end = p;
		if (p < len) { // stepping over ONE separator: spaces, maybe a : or so, then spaces
			while (p < len && WSP(p)) p++;
			if (p < len && SEP(p) && !WSP(p)) p++;
			while (p < len && WSP(p)) p++;
		}
		if (!names[k + 1] && p < len) { // theres more: the last name takes the whole rest, minus trailing blanks
			end = len;
			while (end > start && WSP(end - 1)) end--;
			p = len;
		}
		char *v = ksh_strndup(line + start, end - start);
		if (var_set(names[k], v, -1) < 0) {
			fprintf(stderr, "ksh: read: %s: readonly variable\n", names[k]);
			status = 2;
		}
		ksh_free(v);
	}
#undef SEP
#undef WSP
	ksh_free(line);
	ksh_free(lit);
	return status;
}

static int ksh_umask(char **args) { // the permission bits that NEW files dont get
	mode_t old = umask(0);
	umask(old);
	if (!args[1]) {
		printf("%04o\n", (unsigned)old);
		return 0;
	}
	char *end;
	long m = strtol(args[1], &end, 8);
	if (*end || m < 0 || m > 0777) {
		fprintf(stderr, "ksh: umask: %s: only octal numbers for now\n", args[1]);
		return 1;
	}
	umask((mode_t)m);
	return 0;
}

static void print_alias(const Alias *a) {
	printf("%s=", a->name);
	print_quoted(a->value);
	putchar('\n');
}

// command -v name / type name: what would actually run if u typed it
static int describe(const char *name, int wordy, const char *lookin) {
	const Alias *a = alias_find(name);
	if (a) {
		if (wordy) printf("%s is an alias for %s\n", name, a->value);
		else { printf("alias "); print_alias(a); }
		return 0;
	}
	static const char *keywords[] = { "!", "{", "}", "case", "do", "done", "elif", "else", "esac", "fi", "for", "if", "in", "then", "until", "while" };
	for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++)
		if (!strcmp(name, keywords[i])) {
			printf(wordy ? "%s is a shell keyword\n" : "%s\n", name);
			return 0;
		}
	if (func_exists(name)) { printf(wordy ? "%s is a function\n" : "%s\n", name); return 0; }
	if (find_builtin(name)) { printf(wordy ? "%s is a shell builtin\n" : "%s\n", name); return 0; }

	char *path = search_path(name, X_OK, lookin);
	if (!path) {
		if (wordy) fprintf(stderr, "ksh: %s: not found\n", name);
		return 127;
	}
	if (wordy) printf("%s is %s\n", name, path);
	else puts(path);
	ksh_free(path);
	return 0;
}

static int ksh_command(char **args) { // plain `command foo` is handled in exec.c, only -v & -V land here
	int wordy = args[0][0] == 't', i = 1, status = 0;
	const char *lookin = var_get("PATH");
	for (; !wordy && args[i] && args[i][0] == '-' && args[i][1]; i++) {
		if (!strcmp(args[i], "--")) { i++; break; }
		if (!strcmp(args[i], "-p")) lookin = standard_path();
		else if (!strcmp(args[i], "-v")) { i++; break; }
		else if (!strcmp(args[i], "-V")) { i++; wordy = 1; break; }
		else { fprintf(stderr, "ksh: command: %s: invalid option\n", args[i]); return 2; }
	}
	for (; args[i]; i++) status = describe(args[i], wordy, lookin);
	return status;
}

/*** hash ***/
static int ksh_hash(char **args) {
	if (!args[1]) { // just listing wtv we remember
		for (const CmdPath *c = cmdpath_first(); c; c = c->next) puts(c->path);
		return 0;
	}
	if (strcmp(args[1], "-r") == 0) {
		cmdpath_forget();
		return 0;
	}
	int status = 0;
	for (int i = 1; args[i]; i++) {
		if (find_builtin(args[i]) || func_exists(args[i]) || strchr(args[i], '/')) continue; // nothing to look up
		char *p = find_in_path(args[i], X_OK);
		if (p) cmdpath_put(args[i], p);
		else { fprintf(stderr, "ksh: hash: %s: not found\n", args[i]); status = 1; }
		ksh_free(p);
	}
	return status;
}

/*** fc ***/
// `fc` = fix command. list old ones, re-run one, or open em in an editor & run wtv u saved
// a number is what `history` shows, a negative one counts back, a word = the latest cmd starting with it
static long fc_find(const char *s, long n) { // -1 = nothing matches
	char *end;
	long v = strtol(s, &end, 10);
	if (*s && !*end) {
		v = v < 0 ? n + v : v - 1;
		return v < 0 ? 0 : v >= n ? n - 1 : v;
	}
	for (long i = n - 1; i >= 0; i--)
		if (strncmp(hist_get((size_t)i), s, strlen(s)) == 0) return i;
	return -1;
}

static int fc_run(const char *cmds) { // showing it, putting it in history instead of the `fc` line, running it
	static int inside;
	if (inside) { // an fc that re-runs itself would never stop
		fprintf(stderr, "ksh: fc: already running a command from history\n");
		return 1;
	}
	hist_drop_last();
	for (const char *p = cmds; *p;) {
		size_t n = strcspn(p, "\n");
		char *line = ksh_strndup(p, n);
		fprintf(stderr, "%s\n", line);
		hist_add(line);
		ksh_free(line);
		p += n + (p[n] == '\n');
	}
	inside = 1;
	int status = run_string(cmds);
	inside = 0;
	return status;
}

static int fc_edit(const char *editor, long first, long last, long step) {
	char file[] = "/tmp/katsh-fc-XXXXXX";
	int fd = mkstemp(file);
	FILE *f = fd >= 0 ? fdopen(fd, "w") : NULL;
	if (!f) {
		perror("ksh: fc");
		return 1;
	}
	for (long i = first;; i += step) {
		fprintf(f, "%s\n", hist_get((size_t)i));
		if (i == last) break;
	}
	fclose(f);

	char *cmd = ksh_malloc(strlen(editor) + sizeof(file) + 4);
	sprintf(cmd, "%s '%s'", editor, file);
	int status = run_string(cmd);
	ksh_free(cmd);

	char *text = NULL;
	size_t len = 0;
	if (status == 0 && (f = fopen(file, "re"))) { // editor failed = dont run anything
		if (getdelim(&text, &len, '\0', f) < 0) { free(text); text = NULL; }
		fclose(f);
	}
	unlink(file);
	if (text) status = fc_run(text);
	free(text); // getdelim used plain malloc, so plain free
	return status;
}

static int ksh_fc(char **args) {
	int list = 0, nonum = 0, rev = 0, again = 0, i = 1;
	const char *editor = NULL, *swap = NULL;

	for (; args[i] && args[i][0] == '-' && args[i][1] && !isdigit((unsigned char)args[i][1]); i++) { // -3 is a number, not a flag
		if (!strcmp(args[i], "--")) { i++; break; }
		for (const char *c = args[i] + 1; *c; c++) {
			if (*c == 'l') list = 1;
			else if (*c == 'n') nonum = 1;
			else if (*c == 'r') rev = 1;
			else if (*c == 's') again = 1;
			else if (*c == 'e' && args[i + 1]) { editor = args[++i]; break; }
			else {
				fprintf(stderr, "ksh: fc: -%c: invalid option\n", *c);
				return 2;
			}
		}
	}

	long n = (long)hist_count() - 1; // the last entry is this `fc` line itself
	if (n <= 0) {
		fprintf(stderr, "ksh: fc: history is empty\n");
		return 1;
	}
	if (again && args[i] && strchr(args[i], '=')) swap = args[i++]; // fc -s old=new

	long first = list ? (n > 16 ? n - 16 : 0) : n - 1, last = n - 1;
	if (args[i]) {
		first = fc_find(args[i], n);
		if (!list) last = first;
		if (args[i + 1]) last = fc_find(args[i + 1], n);
	}
	if (first < 0 || last < 0) {
		fprintf(stderr, "ksh: fc: no such command in history\n");
		return 1;
	}

	if (again) {
		const char *old = hist_get((size_t)first), *eq = swap ? strchr(swap, '=') : NULL;
		char *from = eq ? ksh_strndup(swap, (size_t)(eq - swap)) : NULL;
		const char *hit = from && *from ? strstr(old, from) : NULL;
		char *cmd;
		if (hit) { // only the first match gets swapped
			cmd = ksh_malloc(strlen(old) + strlen(eq + 1) + 1);
			sprintf(cmd, "%.*s%s%s", (int)(hit - old), old, eq + 1, hit + strlen(from));
		} else cmd = ksh_strdup(old);
		ksh_free(from);
		int status = fc_run(cmd);
		ksh_free(cmd);
		return status;
	}

	if (rev) { long t = first; first = last; last = t; }
	long step = first <= last ? 1 : -1;

	if (list) {
		for (long k = first;; k += step) {
			if (nonum) printf("\t%s\n", hist_get((size_t)k));
			else printf("%ld\t%s\n", k + 1, hist_get((size_t)k));
			if (k == last) break;
		}
		return 0;
	}

	if (!editor) editor = var_get("FCEDIT"); // FCEDIT=slim
	if (!editor || !*editor) editor = var_get("EDITOR");
	if (!editor || !*editor) editor = "ed";
	return fc_edit(editor, first, last, step);
}

/*** local ***/
static int ksh_local(char **args) {
	if (!func_depth) {
		fprintf(stderr, "ksh: local: not in a function\n");
		return 1;
	}
	for (int i = 1; args[i]; i++) {
		const char *eq = strchr(args[i], '=');
		size_t nl = eq ? (size_t)(eq - args[i]) : strlen(args[i]);
		if (!var_valid_name(args[i], nl)) {
			fprintf(stderr, "ksh: local: %s: not a valid name\n", args[i]);
			shell_fatal(2);
			return 2;
		}
		char *name = ksh_strndup(args[i], nl);
		int rc = var_local(name, eq ? eq + 1 : NULL);
		ksh_free(name);
		if (rc < 0) {
			fprintf(stderr, "ksh: local: %s: readonly variable\n", args[i]);
			shell_fatal(2);
			return 2;
		}
	}
	return 0;
}

/*** getopts ***/
// `while getopts ab:c opt; do ...`, one option per call. a letter followed by : in the spec takes a value ($OPTARG)
// a spec starting with : = silent mode, the script handles the errors itself
static int ksh_getopts(char **args) {
	if (!args[1] || !args[2]) {
		fprintf(stderr, "ksh: getopts: usage: getopts optstring name [arg ...]\n");
		return 2;
	}
	if (!var_valid_name(args[2], strlen(args[2]))) {
		fprintf(stderr, "ksh: getopts: %s: not a valid name\n", args[2]);
		return 2;
	}

	const char *spec = args[1];
	int silent = spec[0] == ':';
	if (silent) spec++;

	int argc = 0;
	if (args[3]) while (args[3 + argc]) argc++; // parsing the given words instead of $1 $2..
	else argc = (int)params_count();

	int ind = getopts_pos.ind, off = getopts_pos.off;
	if (ind > argc + 1) ind = argc + 1;
	const char *arg = NULL;
	for (;;) {
		arg = ind <= argc ? (args[3] ? args[2 + ind] : param_at((size_t)ind)) : NULL;
		if (!off || (arg && (size_t)off < strlen(arg))) break;
		ind++; // that one is used up (or it changed under us)
		off = 0;
	}

	char result[2] = "?", value[2] = "";
	const char *optarg = NULL;
	int status = 0;

	if (!off && (!arg || arg[0] != '-' || !arg[1] || !strcmp(arg, "--"))) { // no more options
		if (arg && !strcmp(arg, "--")) ind++;
		status = 1;
	} else {
		if (!off) off = 1; // past the -
		char c = arg[off++];
		const char *found = c != ':' ? strchr(spec, c) : NULL;
		value[0] = c;

		if (!found) {
			if (silent) optarg = value;
			else fprintf(stderr, "ksh: getopts: illegal option -- %c\n", c);
		} else if (found[1] == ':') {
			result[0] = c;
			if (arg[off]) optarg = arg + off; // -ofile
			else if (ind < argc) { ind++; optarg = args[3] ? args[2 + ind] : param_at((size_t)ind); } // -o file
			else if (silent) { result[0] = ':'; optarg = value; }
			else { result[0] = '?'; fprintf(stderr, "ksh: getopts: option requires an argument -- %c\n", c); }
			ind++;
			off = 0;
		} else result[0] = c;

		if (off && !arg[off]) { ind++; off = 0; }
	}

	int failed = 0;
	if (optarg) failed |= var_set("OPTARG", optarg, -1) < 0;
	else failed |= var_unset("OPTARG") < 0;
	char num[16];
	snprintf(num, sizeof(num), "%d", ind);
	failed |= var_set("OPTIND", num, -1) < 0;
	failed |= var_set(args[2], result, -1) < 0;
	getopts_pos.ind = ind; // after var_set, writing OPTIND resets these
	getopts_pos.off = off;
	if (failed) {
		fprintf(stderr, "ksh: getopts: readonly variable\n");
		return 2;
	}
	return status;
}

/*** alias ***/
static int ksh_alias(char **args) { // `alias ll='ls -l'` sets, `alias ll` shows one, plain `alias` shows all
	if (!args[1]) {
		for (const Alias *a = alias_first(); a; a = a->next) print_alias(a);
		return 0;
	}
	int status = 0;
	for (int i = 1; args[i]; i++) {
		const char *eq = strchr(args[i] + 1, '='); // +1: a name cant be empty
		if (eq && *args[i]) {
			char *name = ksh_strndup(args[i], (size_t)(eq - args[i]));
			if (name[strcspn(name, " \t\n/$`'\"\\|&;<>()=")]) {
				fprintf(stderr, "ksh: alias: %s: invalid alias name\n", name);
				status = 1;
			} else alias_set(name, eq + 1);
			ksh_free(name);
			continue;
		}
		const Alias *a = alias_find(args[i]);
		if (a) print_alias(a);
		else {
			fprintf(stderr, "ksh: alias: %s: not found\n", args[i]);
			status = 1;
		}
	}
	return status;
}

static int ksh_unalias(char **args) {
	if (args[1] && !strcmp(args[1], "-a")) {
		alias_clear();
		return 0;
	}
	if (!args[1]) {
		fprintf(stderr, "ksh: unalias: usage: unalias [-a] name ...\n");
		return 2;
	}
	int status = 0;
	for (int i = 1; args[i]; i++)
		if (alias_unset(args[i]) < 0) {
			fprintf(stderr, "ksh: unalias: %s: not found\n", args[i]);
			status = 1;
		}
	return status;
}

/*** ulimit ***/
// the kernels' per process limits. unit = how many bytes (or whatever) one step of the number is
static const struct { char flag; int res; rlim_t unit; const char *name; } limits[] = {
	{ 't', RLIMIT_CPU, 1, "time(seconds)" },
	{ 'f', RLIMIT_FSIZE, 512, "file(blocks)" },
	{ 'd', RLIMIT_DATA, 1024, "data(kbytes)" },
	{ 's', RLIMIT_STACK, 1024, "stack(kbytes)" },
	{ 'c', RLIMIT_CORE, 512, "coredump(blocks)" },
	{ 'm', RLIMIT_RSS, 1024, "memory(kbytes)" },
	{ 'l', RLIMIT_MEMLOCK, 1024, "locked memory(kbytes)" },
	{ 'u', RLIMIT_NPROC, 1, "process" },
	{ 'n', RLIMIT_NOFILE, 1, "nofiles" },
	{ 'v', RLIMIT_AS, 1024, "vmemory(kbytes)" },
};
#define NUM_LIMITS (sizeof(limits) / sizeof(limits[0]))

static void print_limit(rlim_t v, rlim_t unit) {
	if (v == RLIM_INFINITY) puts("unlimited");
	else printf("%llu\n", (unsigned long long)(v / unit));
}

static int ksh_ulimit(char **args) { // -S soft (what gets enforced), -H hard (the ceiling u cant raise again)
	int soft = 0, hard = 0, all = 0, i = 1;
	size_t which = 1; // -f unless told otherwise
	for (; args[i] && args[i][0] == '-' && args[i][1]; i++) {
		for (const char *c = args[i] + 1; *c; c++) {
			if (*c == 'S') soft = 1;
			else if (*c == 'H') hard = 1;
			else if (*c == 'a') all = 1;
			else {
				size_t k = 0;
				while (k < NUM_LIMITS && limits[k].flag != *c) k++;
				if (k == NUM_LIMITS) { fprintf(stderr, "ksh: ulimit: -%c: invalid option\n", *c); return 2; }
				which = k;
			}
		}
	}

	struct rlimit r;
	if (all) {
		for (size_t k = 0; k < NUM_LIMITS; k++) {
			if (getrlimit(limits[k].res, &r) < 0) continue;
			printf("%-22s -%c ", limits[k].name, limits[k].flag);
			print_limit(hard ? r.rlim_max : r.rlim_cur, limits[k].unit);
		}
		return 0;
	}
	if (getrlimit(limits[which].res, &r) < 0) {
		fprintf(stderr, "ksh: ulimit: %s\n", strerror(errno));
		return 1;
	}
	const char *val = args[i];
	if (!val) {
		print_limit(hard ? r.rlim_max : r.rlim_cur, limits[which].unit);
		return 0;
	}

	rlim_t v;
	if (!strcmp(val, "unlimited")) v = RLIM_INFINITY;
	else if (!strcmp(val, "hard")) v = r.rlim_max;
	else if (!strcmp(val, "soft")) v = r.rlim_cur;
	else {
		char *end;
		errno = 0;
		unsigned long long n = strtoull(val, &end, 10);
		if (*val < '0' || *val > '9' || *end || errno || n > (RLIM_INFINITY - 1) / limits[which].unit) {
			fprintf(stderr, "ksh: ulimit: %s: invalid number\n", val);
			return 2;
		}
		v = (rlim_t)n * limits[which].unit;
	}
	if (!soft && !hard) soft = hard = 1; // neither given = both
	if (soft) r.rlim_cur = v;
	if (hard) r.rlim_max = v;
	if (setrlimit(limits[which].res, &r) < 0) {
		fprintf(stderr, "ksh: ulimit: %s\n", strerror(errno));
		return 1;
	}
	return 0;
}

/*** times ***/
static void print_times(int who) { // user time & system time, as minutes + seconds
	struct rusage u;
	if (getrusage(who, &u) < 0) memset(&u, 0, sizeof(u));
	const struct timeval *tv[] = { &u.ru_utime, &u.ru_stime };
	for (int i = 0; i < 2; i++)
		printf("%ldm%ld.%03lds%c", (long)tv[i]->tv_sec / 60, (long)tv[i]->tv_sec % 60, (long)tv[i]->tv_usec / 1000, i ? '\n' : ' ');
}

static int ksh_times(char **args) { // line 1: the shell itself. line 2: all the children it waited for
	(void)args;
	print_times(RUSAGE_SELF);
	print_times(RUSAGE_CHILDREN);
	return 0;
}

static int ksh_help(char **args); // prototype cuz the table below needs it, but it needs the table to print

// a name + function pointer for each builtin. `int (*fn)(char **)` = fn points to a function that takes args & returns an int
// so adding a new builtin is just one new row here, no giant if-else chain. the 3rd column: POSIX "special" builtin or not
static const struct builtin builtins[] = {
	{ ":", ksh_true, 1 },
	{ ".", ksh_source, 1 },
	{ "break", ksh_loop_control, 1 },
	{ "continue", ksh_loop_control, 1 },
	{ "eval", ksh_eval, 1 },
	{ "exec", ksh_true, 1 }, // the real work is in exec.c, it needs the redirections
	{ "exit", ksh_exit, 1 },
	{ "export", ksh_export, 1 },
	{ "readonly", ksh_readonly, 1 },
	{ "return", ksh_return, 1 },
	{ "set", ksh_set, 1 },
	{ "shift", ksh_shift, 1 },
	{ "times", ksh_times, 1 },
	{ "trap", bi_trap, 1 },
	{ "unset", ksh_unset, 1 },
	{ "[", bi_test, 0 },
	{ "alias", ksh_alias, 0 },
	{ "bg", bi_bg, 0 },
	{ "cd", ksh_cd, 0 },
	{ "command", ksh_command, 0 },
	{ "echo", ksh_echo, 0 },
	{ "env", ksh_env, 0 },
	{ "false", ksh_false, 0 },
	{ "fc", ksh_fc, 0 },
	{ "fg", bi_fg, 0 },
	{ "getopts", ksh_getopts, 0 },
	{ "hash", ksh_hash, 0 },
	{ "help", ksh_help, 0 },
	{ "history", bi_history, 0 },
	{ "jobs", bi_jobs, 0 },
	{ "kill", bi_kill, 0 },
	{ "local", ksh_local, 0 },
	{ "pwd", ksh_pwd, 0 },
	{ "read", ksh_read, 0 },
	{ "source", ksh_source, 0 },
	{ "test", bi_test, 0 },
	{ "true", ksh_true, 0 },
	{ "type", ksh_command, 0 },
	{ "ulimit", ksh_ulimit, 0 },
	{ "umask", ksh_umask, 0 },
	{ "unalias", ksh_unalias, 0 },
	{ "wait", bi_wait, 0 },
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

const char *builtin_name_at(size_t i) {
	return i < NUM_BUILTINS ? builtins[i].name : NULL;
}
