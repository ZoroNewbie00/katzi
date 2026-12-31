/*** includes ***/
#include <fcntl.h>
#include <errno.h>
#include <limits.h> // PATH_MAX
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <stdio.h>

#include "katsh.h"

/*** defines ***/
#define KSH_RL_BUFSIZE 1024 // starting size for a line, doubles if u type a whole essay xD
#define PS1 "\x1b[38;2;99;102;241m~ \x1b[39m" // indigo ~, then 39 = back to the default color
#define PS2 "> " // show when a command isnt finished yet

extern char **environ;

/*** data ***/
int interactive;    // input - human typing or coming from a pipe/file
int last_status;    // exit status of the last cmd, 0 = all good, anything else = smth went wrong
int shell_pid;      // $$
int bg_pid;         // $!
int show_ast;        // `./ksh --ast` prints the tree of every command to stderr before running it
static int use_editor; // a real terminal: the line editor (arrows, history, tab completion) instead of plain reading

/*** read, lex, parse, exec ***/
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
		ksh_free(buf);
		return NULL;
	}
	buf[pos] = '\0'; // null terminating the string
	return buf;
}

// PS1 for a fresh command, PS2 ("> ") when the previous line wasnt finished. LE_OK = got a line, LE_EOF = Ctrl-D, LE_INTR = Ctrl-C
static int prompt_and_read(const char *prompt, char **out) {
	if (use_editor) return lineedit_read(prompt, out);
	if (interactive) {
		fputs(prompt, stdout);
		fflush(stdout); // no '\n' in the prompt, so flushing it manually to make sure it shows up
	}
	*out = ksh_read_line();
	return *out ? LE_OK : LE_EOF;
}

// PS1 & PS2 get their $stuff expanded every single time, so smth like PS1='$PWD $ ' stays up to date
static char *prompt_text(const char *name) {
	const char *v = var_get(name);
	char *raw = ksh_strdup(v ? v : "");
	int status = last_status, seen = cmdsub_seen, sub = cmdsub_status; // a $(...) in the prompt shouldnt change $?
	char *s = expand_heredoc(raw);
	last_status = status;
	cmdsub_seen = seen;
	cmdsub_status = sub;
	if (!s) return raw; // broken prompt, showing it as typed
	ksh_free(raw);
	return s;
}

// the line source for a human: PS1 for a fresh command, PS2 when the previous line wasnt finished
static int from_prompt(void *ctx, int more, char **out) {
	(void)ctx;
	char *prompt = prompt_text(more ? "PS2" : "PS1");
	int rc = prompt_and_read(prompt, out);
	ksh_free(prompt);
	if (rc == LE_OK && opt.v) fprintf(stderr, "%s\n", *out);
	if (rc == LE_EOF && more) clearerr(stdin); // Ctrl-D sets a sticky EOF flag on stdin, clearing it or the next read would think input is over
	return rc;
}

/*** rc file ***/
static void load_rc(void) { // $ENV is the posix way, ~/.katshrc if thats not set
	const char *env = var_get("ENV"), *home = var_get("HOME");
	char *path = NULL;

	if (env && *env) path = expand_heredoc(env); // ENV='$HOME/.myrc' is allowed
	else if (home && *home) {
		path = ksh_malloc(strlen(home) + 10);
		sprintf(path, "%s/.katshrc", home);
	}
	if (!path) return;

	int fd = high_fd(open(path, O_RDONLY | O_CLOEXEC));
	FILE *f = fd >= 0 ? fdopen(fd, "r") : NULL;
	ksh_free(path);
	if (!f) return; // no rc file, no problem

	dot_depth++; // its basically `. file`, so `return` works in there
	run_file(f);
	dot_depth--;
	if (flow == FLOW_RETURN) flow = FLOW_NONE;
	fclose(f);
}

static void interactive_loop(void) { // the whole shell in one loop: prompt -> read -> lex -> parse -> run -> repeat
	int exit_warned = 0; // we only say "there are stopped jobs" once, the second exit goes thru
	while (flow != FLOW_EXIT) {
		Node *tree;
		checkpoint();
		flow = FLOW_NONE; // whatever got interrupted is over, fresh start
		interrupt_clear();
		if (jobs_pending()) { // what finished or stopped while we were busy gets reported before the prompt
			jobs_reap();
			jobs_notify();
		}
		int r = read_command(from_prompt, NULL, &tree);

		if (r == RC_EOF) { // Ctrl-D, we out
			putchar('\n');
			if (job_control && jobs_have_stopped() && !exit_warned) {
				fprintf(stderr, "ksh: there are stopped jobs\n");
				exit_warned = 1;
				continue;
			}
			break;
		}
		if (r == RC_INTR) { // Ctrl-C at the prompt: nothing runs, a fresh prompt comes
			last_status = 130;
			continue;
		}
		if (r == RC_SYNTAX) {
			last_status = 2; // 2 = syntax error, same as dash. only a human gets to try again
			continue;
		}
		if (!tree) continue; // blank line, keeping the old status

		if (show_ast) {
			ast_print(stderr, tree);
			fputc('\n', stderr);
		}
		int was_warned = exit_warned;
		exit_warned = 0;
		exec_node(tree);
		ast_free(tree);
		if (flow == FLOW_EXIT && job_control && jobs_have_stopped() && !was_warned) { // `exit` with stopped jobs around: once is a warning
			fprintf(stderr, "ksh: there are stopped jobs\n");
			exit_warned = 1;
			flow = FLOW_NONE;
		}
	}
}

/*** init ***/
static void usage_error(const char *msg, const char *arg) {
	fprintf(stderr, "ksh: %s: %s\n", arg, msg);
	exit(2);
}

/*** starter config ***/
static const char *rc_default[] = {
#include "katshrc_default.h" // katshrc.example in disguise, the Makefile bakes it
};

static int rc_init(void) { // --init-config. never clobbers
	const char *env = getenv("ENV"), *home = getenv("HOME");
	const char *rest = env && !strncmp(env, "$HOME/", 6) ? env + 6 : NULL;
	char path[PATH_MAX];
	int n;
	if (env && *env && !rest) n = snprintf(path, sizeof(path), "%s", env); // thats the one katsh would read
	else if (home && *home) n = snprintf(path, sizeof(path), "%s/%s", home, rest ? rest : ".katshrc");
	else {
		fprintf(stderr, "ksh: no $HOME, where would i even put it\n");
		return 1;
	}
	if (n >= (int)sizeof(path)) {
		fprintf(stderr, "ksh: config path too long\n");
		return 1;
	}

	int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644); // O_EXCL = urs stays urs
	FILE *f = fd >= 0 ? fdopen(fd, "w") : NULL;
	if (!f) {
		if (errno == EEXIST) fprintf(stderr, "ksh: %s is already there, not touching it\n", path);
		else fprintf(stderr, "ksh: %s: %s\n", path, strerror(errno));
		if (fd >= 0) close(fd);
		return 1;
	}
	int bad = 0;
	for (size_t i = 0; i < sizeof(rc_default) / sizeof(rc_default[0]); i++)
		bad |= fprintf(f, "%s\n", rc_default[i]) < 0;
	if (fclose(f) || bad) {
		fprintf(stderr, "ksh: couldnt write %s\n", path);
		unlink(path); // half a config is worse than none
		return 1;
	}
	printf("ksh: wrote %s\n", path);
	return 0;
}

// ksh [-aCefnuxis] [-o name] [-c 'code' [name args..] | script [args..]]
int main(int argc, char **argv) {
	if (argc == 2 && !strcmp(argv[1], "--init-config")) return rc_init();

	const char *code = NULL;
	int i = 1, want_c = 0, force_i = 0, from_stdin = 0;

	for (; i < argc; i++) {
		const char *a = argv[i];
		if (strcmp(a, "--ast") == 0) { show_ast = 1; continue; }
		if (strcmp(a, "--") == 0 || strcmp(a, "-") == 0) { i++; break; }
		if ((a[0] != '-' && a[0] != '+') || !a[1]) break;
		int on = a[0] == '-';
		for (const char *c = a + 1; *c; c++) {
			if (*c == 'c') want_c = 1;
			else if (*c == 'i') force_i = 1;
			else if (*c == 's') from_stdin = 1;
			else {
				const char *name = *c == 'o' && i + 1 < argc ? argv[++i] : NULL;
				if (set_option(*c, name, on) < 0) usage_error("invalid option", a);
			}
		}
	}

	const char *script = NULL, *arg0 = argv[0];
	if (want_c) {
		if (i >= argc) usage_error("option requires an argument", "-c");
		code = argv[i++];
		if (i < argc) arg0 = argv[i++]; // the word after the code is $0, then come $1 $2..
	} else if (!from_stdin && i < argc) {
		script = argv[i++];
		arg0 = script;
	}

	// isatty - is stdin an actual terminal?
	interactive = force_i || (!code && !script && isatty(STDIN_FILENO));
	shell_pid = getpid(); // saving it once, $$ in a subshell is still the MAIN shell's pid
	vars_init(environ); // the env we were started with becomes our exported variables
	var_set("OPTIND", "1", 0); // getopts starts at the first arg, whatever the env says
	params_init(arg0); // $0
	params_set(argv + i, (size_t)(argc - i));
	if (!pwd_is_right()) { // some launchers dont set it, or leave a stale one behind
		char cwd[PATH_MAX];
		if (getcwd(cwd, sizeof(cwd))) var_set("PWD", cwd, 1);
	}

	traps_init(); // has to be before jobs_init, its looking at how the signals were handed to us
	jobs_init(); // the SIGCHLD handler, & for a terminal: its own process group, the terminal & the signals to ignore

	if (code) run_string(code);
	else if (script) {
		// the fd goes up to 10+ so a script doing `exec 3>log` cant land on top of it
		int fd = high_fd(open(script, O_RDONLY | O_CLOEXEC));
		FILE *f = fd >= 0 ? fdopen(fd, "r") : NULL;
		if (!f) {
			fprintf(stderr, "ksh: %s: %s\n", script, strerror(errno));
			return 127;
		}
		run_file(f);
		fclose(f);
	} else if (!interactive) {
		// stdio normally grabs input in big chunks, which would eat the script lines a child is supposed to read
		setvbuf(stdin, NULL, _IONBF, 0); // so no buffering, one byte at a time
		run_file(stdin);
	} else {
		if (!var_get("PS1")) var_set("PS1", PS1, 0); // defaults go in first so the rc file can change em
		if (!var_get("PS2")) var_set("PS2", PS2, 0);
		load_rc(); // before the history, it might set HISTFILE
		if (lineedit_enabled()) {
			use_editor = 1;
			hist_init(); // the history file
		}
		interactive_loop();
	}

	traps_exit(); // the EXIT trap gets the last word (& can change the status)
	if (job_control) jobs_hup_all(); // jobs that are still stopped would stay stopped forever
	return last_status; // the shell's own exit status = the last cmd's
}
