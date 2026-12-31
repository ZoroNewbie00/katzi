/*** includes ***/
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h> // waitpid & the macros for decoding what it gives back
#include <unistd.h> // fork, execvp, dup2, close, pipe2

#include "katsh.h"

extern char **environ;

/*** defines ***/
#define MAX_CALLS 1000 // functions calling functions. `f() { f; }` has to end in an error, not a segfault

/*** data ***/
int cmdsub_seen;
int cmdsub_status;

Flow flow;
int flow_count;
int loop_depth;
int func_depth;
int dot_depth;
int no_errexit;
int in_subshell;

void shell_fatal(int status) {
	last_status = status;
	flow = (interactive && !in_subshell) ? FLOW_INTR : FLOW_EXIT;
}

/*** functions ***/
struct func {
	char *name;
	Node *body; // shared with the parse tree it came from (refs keeps it alive)
	struct func *next;
};

static struct func *funcs;

static struct func *find_func(const char *name) {
	for (struct func *f = funcs; f; f = f->next)
		if (strcmp(f->name, name) == 0) return f;
	return NULL;
}

int func_exists(const char *name) {
	return find_func(name) != NULL;
}

static void define_func(const char *name, Node *body) {
	struct func *f = find_func(name);
	body->refs++;
	if (f) ast_free(f->body); // if its running right now, its own ref keeps it around till it returns
	else {
		f = ksh_malloc(sizeof(*f));
		f->name = ksh_strdup(name);
		f->next = funcs;
		funcs = f;
	}
	f->body = body;
}

void func_unset(const char *name) {
	for (struct func **p = &funcs; *p; p = &(*p)->next) {
		if (strcmp((*p)->name, name) != 0) continue;
		struct func *f = *p;
		*p = f->next;
		ast_free(f->body);
		ksh_free(f->name);
		ksh_free(f);
		return;
	}
}

static int call_function(Node *body, char **argv, size_t argc) {
	if (func_depth >= MAX_CALLS) {
		fprintf(stderr, "ksh: %s: too much recursion\n", argv[0]);
		shell_fatal(2);
		return 2;
	}

	struct local_var *outer = locals_enter();
	Params old = params_save(); // $1.. are the functions' arguments while it runs
	params_set(argv + 1, argc - 1);
	int loops = loop_depth;
	loop_depth = 0; // a `break` in here cant reach the callers' loop
	func_depth++;
	body->refs++; // it might redefine or unset itself mid run

	int status = exec_node(body);

	ast_free(body);
	func_depth--;
	loop_depth = loops;
	params_restore(old);
	locals_leave(outer);
	if (flow == FLOW_RETURN) { // `return` stops here
		flow = FLOW_NONE;
		status = last_status;
	}
	return status;
}

/*** subshells ***/
// a subshell = a fork of the whole shell. same variables, functions & options, but nothing it changes comes back
static void subshell_enter(void) {
	in_subshell = 1;
	job_control = 0;
	loop_depth = 0;
	flow = FLOW_NONE;
	interrupt_clear();
	traps_subshell();
}

static void subshell_exit(int status) { // never returns
	last_status = status;
	flow = FLOW_NONE;
	traps_exit();
	if (fflush(stdout) != 0 && !last_status) { // a failed flush = we couldnt write the output, thats an error too
		fprintf(stderr, "ksh: write error: %s\n", strerror(errno));
		last_status = 1;
	}
	_exit(last_status); // _exit, the parents stdio buffers got copied into us & arent ours to flush
}

/*** getting a command ready ***/
// everything that can be expanded gets expanded HERE, in the shell, BEFORE any fork: argv, redirect targets, assignment values
// (building argv after the fork is a classic pitfall, the child should only do fd work & exec)
static void free_cmd(struct cmd *c) {
	for (size_t i = 0; i < c->argc; i++) ksh_free(c->argv[i]);
	ksh_free(c->argv);
	free_redirs(c->redirs, c->nredirs);
	for (size_t i = 0; i < c->nassigns; i++) { ksh_free(c->assigns[i].name); ksh_free(c->assigns[i].value); }
	ksh_free(c->assigns);
	memset(c, 0, sizeof(*c));
}

static int prepare_cmd(const Node *n, struct cmd *c) { // 0 ok, else it failed (already complained, c is freed)
	StrList args = { NULL, 0, 0 };
	memset(c, 0, sizeof(*c));

	int local = 0;
	for (size_t i = 0; i < n->argc; i++) { // one word can turn into 0, 1 or many args (think $x, *.c or "$@")
		const char *w = n->argv[i], *eq = strchr(w, '=');
		if (local && eq && var_valid_name(w, (size_t)(eq - w))) { // `local x=$1` keeps $1 in one piece, like a plain assignment
			char *v = expand_assign(eq + 1);
			if (!v) { strlist_free(&args); return -1; }
			size_t nl = (size_t)(eq - w) + 1;
			char *arg = ksh_malloc(nl + strlen(v) + 1);
			memcpy(arg, w, nl);
			strcpy(arg + nl, v);
			ksh_free(v);
			strlist_add(&args, arg);
			continue;
		}
		if (expand_word(w, &args) < 0) { strlist_free(&args); return -1; }
		if (i == 0) local = strcmp(w, "local") == 0;
	}
	c->argc = args.n;
	c->argv = strlist_take(&args);

	int rc = expand_redirs(n->redirs, &c->redirs, &c->nredirs);
	if (rc < 0) { free_cmd(c); return rc; }

	size_t na = n->nassigns;
	c->assigns = ksh_malloc((na ? na : 1) * sizeof(*c->assigns));
	for (size_t i = 0; i < na; i++) {
		const char *raw = n->assigns[i];
		const char *eq = strchr(raw, '='); // the parser only lets NAME=... through, so this is always there
		char *v = expand_assign(eq + 1);
		if (!v) { free_cmd(c); return -1; }
		c->assigns[c->nassigns].name = ksh_strndup(raw, (size_t)(eq - raw));
		c->assigns[c->nassigns].value = v;
		c->nassigns++;
		// `a=1 b=$a` with no command: a is set before b gets expanded. (a readonly one gets complained about later)
		if (!c->argc && i + 1 < na) var_set(c->assigns[i].name, v, -1);
	}
	return 0;
}

static void trace(const struct cmd *c) { // set -x: showing each command, after expansion
	const char *ps4 = var_get("PS4");
	fputs(ps4 ? ps4 : "+ ", stderr);
	const char *gap = "";
	for (size_t i = 0; i < c->nassigns; i++, gap = " ") fprintf(stderr, "%s%s=%s", gap, c->assigns[i].name, c->assigns[i].value);
	for (size_t i = 0; i < c->argc; i++, gap = " ") fprintf(stderr, "%s%s", gap, c->argv[i]);
	fputc('\n', stderr);
}

static int assign_all(const struct cmd *c, int export_flag) { // `x=1` with no command: sets the shell variable for good
	for (size_t i = 0; i < c->nassigns; i++) {
		if (var_set(c->assigns[i].name, c->assigns[i].value, export_flag) < 0) { // -1 = keeps whatever exported flag it had
			fprintf(stderr, "ksh: %s: readonly variable\n", c->assigns[i].name);
			shell_fatal(2);
			return -1;
		}
	}
	return 0;
}

// `x=1 cmd`: x only exists for that one command. for an external one the child just sets it in its own copy of the table,
// but a builtin or function runs IN the shell so we set it, run, & put the old value (or the lack of one) back
struct varsave {
	const char *name;
	char *old;
	int had, exported;
};

static void restore_vars(struct varsave *vs, size_t n) {
	while (n--) {
		if (!vs[n].had) var_unset(vs[n].name);
		else if (vs[n].old) var_set(vs[n].name, vs[n].old, vs[n].exported);
		else { var_unset(vs[n].name); if (vs[n].exported) var_export(vs[n].name); } // was declared but had no value
		ksh_free(vs[n].old);
	}
}

static int tmp_assign(const struct cmd *c, struct varsave *vs) {
	for (size_t i = 0; i < c->nassigns; i++) {
		const Var *v = var_find(c->assigns[i].name);
		vs[i].name = c->assigns[i].name;
		vs[i].had = v != NULL;
		vs[i].old = (v && v->value) ? ksh_strdup(v->value) : NULL;
		vs[i].exported = v ? v->exported : 0;

		if (var_set(c->assigns[i].name, c->assigns[i].value, 1) < 0) { // 1 = exported, the command should see it in its env
			fprintf(stderr, "ksh: %s: readonly variable\n", c->assigns[i].name);
			ksh_free(vs[i].old);
			restore_vars(vs, i);
			shell_fatal(2);
			return -1;
		}
	}
	return 0;
}

/*** waiting ***/
static int wait_for(pid_t pid) { // exit status of that child
	int status;
	while (waitpid(pid, &status, 0) < 0) { // parent waits here untill the child is done. this also reaps it, else it sticks around as a zombie
		if (errno != EINTR) { // EINTR = a signal just interrupted the wait
			perror("ksh: waitpid");
			return 1;
		}
	}

	// status is a packed int (how it died + the code), so we use macros to unpack it
	if (WIFSIGNALED(status)) // got killed by a signal, like Ctrl-C
		return 128 + WTERMSIG(status); // shell convention: 128 + signal no (Ctrl-C = 128 + 2 = 130)
	return WEXITSTATUS(status); // exited normally, passing its code along
}

/*** external commands ***/
// the classic unix trio: fork -> exec -> wait
// fork() clones the shell, so now there are 2 processes running the same code. it returns 0 in the child & the child's pid in the parent (thats how they know who is who)
// exec then swaps the child's whole program for the one desired, whilst the parent (our shell) chills & waits
static int exec_now(char **argv, const char *path) { // only comes back if it failed, with the status to use
	traps_child(); // signals u told the shell to ignore stay ignored in the program
	char **own = environ, **envp = vars_envp(); // the child's environment = the exported variables, not whatever the shell was started with
	environ = envp;

	// execvp looks up PATH in environ, which we just swapped, so it sees the shells' PATH. if it works it never returns
	execvp(path ? path : argv[0], argv); // v - takes args as an array, p - searches PATH for the program
	int code = (errno == ENOENT) ? 127 : 126; // 127 - not found, 126 - found but cant run it. errno first cuz fprintf can overwrite it
	fprintf(stderr, "ksh: %s: %s\n", argv[0], strerror(errno));
	environ = own; // still alive (a failed `exec` at the prompt), so no leaking the copy
	envp_free(envp);
	return code;
}

static void exec_external(char **argv, const struct cmd *c) { // runs in a child, never returns
	if (c) {
		if (apply_redirs(c->redirs, c->nredirs, NULL, NULL) < 0) // wiring up the fds between fork & exec, only the child is affected. a failure kills just this command
			_exit(1);
		if (assign_all(c, 1) < 0) _exit(1); // x=1 cmd: this child's copy of the table gets it, exported
	}
	_exit(exec_now(argv, c ? c->path : NULL)); // exit() flushes stdio buffers, & the child is holding a copy of the parent's, so things would get printed twice
}

// every command that runs as its own process is a JOB, even a plain `ls`. the job knows its process group, which is what lets
// Ctrl-C & Ctrl-Z reach it (see jobs.c). text = what `jobs` shows for it
static int launch_job(char **argv, const struct cmd *c, const char *text) {
	struct job *j = job_new(text);
	fflush(stdout); // anything still buffered would get copied into the child too
	pid_t pid = fork(); // cheap cuz of copy-on-write, memory only gets copied when one of em writes to it

	if (pid < 0) {
		perror("ksh: fork");
		job_discard(j);
		return 1;
	}
	if (pid == 0) {
		job_child_setup(j, 1, 0); // its own process group, the terminal, default signals
		exec_external(argv, c);
	}
	job_add_proc(j, pid);
	return job_wait_fg(j); // hands it the terminal & waits, a Ctrl-Z comes back as a stopped job
}

int ksh_launch(char **argv, const struct cmd *c) { // for the env builtin, which has no node to show
	size_t len = 1;
	for (char **a = argv; *a; a++) len += strlen(*a) + 1;
	char *text = ksh_malloc(len), *t = text;
	for (char **a = argv; *a; a++) t += sprintf(t, "%s%s", a == argv ? "" : " ", *a);
	*t = '\0';
	int status = launch_job(argv, c, text);
	ksh_free(text);
	return status;
}

const char *standard_path(void) { // the system's own PATH, wtv the user did to theirs
	static char buf[256];
	if (!*buf && !confstr(_CS_PATH, buf, sizeof(buf))) strcpy(buf, "/bin:/usr/bin");
	return buf;
}

char *find_in_path(const char *name, int mode) {
	return search_path(name, mode, var_get("PATH"));
}

char *search_path(const char *name, int mode, const char *path) { // walking PATH like execvp does
	if (strchr(name, '/')) return access(name, mode) == 0 ? ksh_strdup(name) : NULL;
	if (!path) return NULL;

	for (const char *p = path;; p++) {
		const char *end = strchr(p, ':');
		size_t len = end ? (size_t)(end - p) : strlen(p);
		char *full = ksh_malloc(len + strlen(name) + 3);
		sprintf(full, "%.*s/%s", (int)(len ? len : 1), len ? p : ".", name); // an empty entry means the current dir

		struct stat st;
		if (stat(full, &st) == 0 && S_ISREG(st.st_mode) && access(full, mode) == 0) return full;
		ksh_free(full);
		if (!end) return NULL;
		p = end;
	}
}

// where is this program? remembered spot first, else walk PATH & remember it
static char *cmd_path(const struct cmd *c) {
	const char *name = c->argv[0];
	if (strchr(name, '/')) return NULL; // its already a path

	if (c->std_path) {
		char *p = search_path(name, X_OK, standard_path());
		return p ? p : ksh_strdup(""); // "" makes execvp say not found, instead of going thru the users PATH
	}
	for (size_t i = 0; i < c->nassigns; i++)
		if (strcmp(c->assigns[i].name, "PATH") == 0) return NULL; // PATH=x cmd, the remembered spot is for the old one

	const char *old = cmdpath_get(name);
	if (old && access(old, X_OK) == 0) return ksh_strdup(old);

	char *p = find_in_path(name, X_OK);
	if (p && p[0] == '/') cmdpath_put(name, p); // not the relative ones, they change with cd
	return p;
}

static void hash_body(const Node *n) { // set -h: looking up a functions' commands when its defined
	if (n->kind == N_SIMPLE && n->argc) {
		const char *w = n->argv[0];
		if (!w[strcspn(w, "/$`'\"\\*?[~")] && !find_builtin(w)) { // only plain names
			char *p = find_in_path(w, X_OK);
			if (p && p[0] == '/') cmdpath_put(w, p);
			ksh_free(p);
		}
	}
	for (size_t i = 0; i < n->nkids; i++) hash_body(n->kids[i]);
}

// `exec cmd` turns the shell INTO cmd, no fork. `exec 3>log` with no cmd keeps the redirection for good
static int exec_replace(struct cmd *c) {
	char **argv = c->argv + 1;
	if (*argv && strcmp(*argv, "--") == 0) argv++;

	fflush(stdout);
	if (apply_redirs(c->redirs, c->nredirs, NULL, NULL) < 0) {
		shell_fatal(2);
		return 2;
	}
	if (assign_all(c, *argv ? 1 : -1) < 0) return 2;
	if (!*argv) return 0;

	int keys[] = { SIGINT, SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU };
	struct sigaction old[5], dfl;
	memset(&dfl, 0, sizeof(dfl));
	dfl.sa_handler = SIG_DFL;
	if (interactive && !in_subshell) // the program shouldnt inherit the shells' ignoring
		for (int i = 0; i < 5; i++) sigaction(keys[i], &dfl, &old[i]);

	int code = exec_now(argv, NULL);

	if (interactive && !in_subshell) { // didnt work out, a human keeps their shell
		for (int i = 0; i < 5; i++) sigaction(keys[i], &old[i], NULL);
		return code;
	}
	shell_fatal(code);
	return code;
}

/*** simple commands ***/
// builtins, functions & redirection/assignment-only cmds like `> file` or `x=1` run IN the shell, so we rewire our own
// fds, run it, then put them back. in a child theres nothing to put back
static int run_inside(struct cmd *c, const struct builtin *b, Node *body, int in_child) {
	struct saved *sv = ksh_malloc((c->nredirs ? c->nredirs : 1) * sizeof(*sv));
	struct varsave *vs = ksh_malloc((c->nassigns ? c->nassigns : 1) * sizeof(*vs));
	int nsv = 0, status = 0;

	fflush(stdout); // whatever is buffered belongs to the OLD stdout
	if (apply_redirs(c->redirs, c->nredirs, in_child ? NULL : sv, &nsv) < 0) { // a failed redirect means the cmd doesnt run
		status = 1;
		if (b && b->special) { status = 2; shell_fatal(2); } // on a special builtin it takes the script down too
	} else if (body || (b && !b->special)) {
		if (tmp_assign(c, vs) < 0) status = 2;
		else {
			status = body ? call_function(body, c->argv, c->argc) : b->fn(c->argv);
			restore_vars(vs, c->nassigns);
		}
	} else { // special builtins & bare assignments: the variables stay
		if (assign_all(c, -1) < 0) status = 2;
		else if (b) status = b->fn(c->argv);
		else if (cmdsub_seen) status = cmdsub_status; // `x=$(false)` has the status of the substitution
	}

	// builtins write thru stdio, so flushing NOW pushes the bytes into the redirected fd, not after we restore it
	if (fflush(stdout) != 0) { // fails when stdout points at smth closed/full, like `echo hi >&-`
		fprintf(stderr, "ksh: write error: %s\n", strerror(errno));
		clearerr(stdout);
		if (!status) status = 1;
	}
	restore_redirs(sv, nsv);
	ksh_free(sv);
	ksh_free(vs);
	return status;
}

static int exec_simple(Node *n, int in_child) { // in_child = we're already a throwaway process, so no need to fork again
	struct cmd c;
	cmdsub_seen = 0;
	cur_line = n->line;
	int rc = prepare_cmd(n, &c);
	if (rc == -2) return 1; // `> $x` with no single file to go to: just this command fails
	if (rc < 0) { // an expansion failed, the command never runs
		shell_fatal(2);
		return 2;
	}
	if (opt.x) trace(&c);

	// `command foo` skips functions named foo. the word (& -p) gets dropped here & the rest runs as usual
	int no_funcs = 0;
	c.std_path = 0;
	c.path = NULL;
	while (c.argc > 1 && strcmp(c.argv[0], "command") == 0) {
		size_t skip = 1;
		int p = 0;
		while (skip < c.argc && strcmp(c.argv[skip], "-p") == 0) skip++, p = 1;
		if (skip < c.argc && strcmp(c.argv[skip], "--") == 0) skip++;
		else if (skip < c.argc && c.argv[skip][0] == '-') break; // -v & -V belong to the builtin
		if (skip >= c.argc) break;

		for (size_t i = 0; i < skip; i++) ksh_free(c.argv[i]);
		memmove(c.argv, c.argv + skip, (c.argc - skip + 1) * sizeof(char *)); // +1, the NULL moves too
		c.argc -= skip;
		c.std_path |= p;
		no_funcs = 1;
	}

	const struct builtin *b = c.argc ? find_builtin(c.argv[0]) : NULL;
	struct func *f = c.argc && !no_funcs && !(b && b->special) ? find_func(c.argv[0]) : NULL;
	if (f) b = NULL; // a function wins over a normal builtin

	int status;
	if (b && strcmp(b->name, "exec") == 0) status = exec_replace(&c);
	else if (c.argc && !b && !f) {
		c.path = cmd_path(&c);
		if (in_child) exec_external(c.argv, &c);
		char *text = ast_text(n);
		status = launch_job(c.argv, &c, text); // external, the child does the redirecting
		ksh_free(text);
	} else status = run_inside(&c, b, f ? f->body : NULL, in_child);

	ksh_free(c.path);
	free_cmd(&c);
	return status;
}

/*** running a node in its own process ***/
static void run_child(Node *n) { // never returns
	if (n->kind == N_SIMPLE) {
		subshell_exit(exec_simple(n, 1));
	}
	if (n->kind == N_SUBSHELL) { // we ARE the subshell already, no point forking a second time
		struct rredir *r;
		size_t nr;
		if (expand_redirs(n->redirs, &r, &nr) < 0 || apply_redirs(r, nr, NULL, NULL) < 0) subshell_exit(1);
		exec_node(n->kids[0]);
	} else exec_node(n);
	subshell_exit(last_status);
}

static int fork_job(Node *n, int fg) { // ( list ), & anything with a & after it
	char *text = ast_text(n);
	struct job *j = job_new(text);
	ksh_free(text);
	fflush(stdout);
	pid_t pid = fork();

	if (pid < 0) {
		perror("ksh: fork");
		job_discard(j);
		return 1;
	}
	if (pid == 0) {
		job_child_setup(j, fg, !fg);
		subshell_enter();
		run_child(n);
	}
	job_add_proc(j, pid);
	if (fg) return job_wait_fg(j);
	job_start_bg(j);
	return 0; // a background command is always "successful", its real status is for `wait`
}

/*** pipelines ***/
// a | b | c : 3 processes, 2 pipes. a pipe is a one way tube, 2 fds: [0] to read from, [1] to write to
// a's stdout -> pipe1 write end, b's stdin <- pipe1 read end, b's stdout -> pipe2 write end... & so on
//
// THE rule: every process has to close every pipe end it doesnt use. a reader only sees EOF once EVERY copy of the write end is gone,
// so if the shell or a sibling still holds one open, `b` waits forever & the whole thing hangs. (& the other way around: a writer only
// gets SIGPIPE once every read end is closed, so `yes | head -1` would never stop)
// all the pipes get made up front, so every child inherits all of them & closes ALL of them right after dup2ing its own two
// every command of a pipeline runs in its OWN process, builtins included. so `cd / | cat` never moves the shell
static int run_pipeline(Node *n, int fg) { // fg = wait for it, else it runs in the background as a job
	size_t cnt = n->nkids, npipes = 0, forked = 0;
	int (*pipes)[2] = ksh_malloc((cnt > 1 ? cnt - 1 : 1) * sizeof(*pipes));
	char *text = ast_text(n);
	struct job *j = job_new(text);
	ksh_free(text);
	int failed = 0;

	while (npipes + 1 < cnt) {
		if (pipe2(pipes[npipes], O_CLOEXEC) < 0) { // O_CLOEXEC: an exec'd program never inherits a stray pipe end by accident
			perror("ksh: pipe");
			failed = 1;
			break;
		}
		pipes[npipes][0] = high_fd(pipes[npipes][0]); // out of the way of 0-9
		pipes[npipes][1] = high_fd(pipes[npipes][1]);
		npipes++;
	}

	if (!failed) {
		fflush(stdout);
		for (size_t i = 0; i < cnt; i++) {
			pid_t pid = fork();
			if (pid < 0) {
				perror("ksh: fork");
				failed = 1;
				break;
			}
			if (pid == 0) {
				job_child_setup(j, fg, !fg); // all of them join the group of the first one, so the whole pipeline is one job
				subshell_enter();
				if (i > 0) dup2(pipes[i - 1][0], 0); // my stdin = the read end of the pipe before me (dup2 gives the copy no CLOEXEC)
				if (i + 1 < cnt) dup2(pipes[i][1], 1); // my stdout = the write end of the pipe after me
				for (size_t j2 = 0; j2 < npipes; j2++) { // now closing every original end, mine included, the copies on 0 & 1 are all i need
					close(pipes[j2][0]);
					close(pipes[j2][1]);
				}
				run_child(n->kids[i]);
			}
			job_add_proc(j, pid);
			forked++;
		}
	}

	for (size_t k = 0; k < npipes; k++) { // the shell lets go of every end BEFORE waiting, else the last reader never gets its EOF
		close(pipes[k][0]);
		close(pipes[k][1]);
	}
	ksh_free(pipes);

	if (forked == 0) { // nothing started at all
		job_discard(j);
		return 1;
	}
	if (!fg) {
		job_start_bg(j);
		return failed ? 1 : 0;
	}

	int status = job_wait_fg(j); // waits for ALL of them (no zombies). the last one decides the status, unless pipefail is on
	if (failed) status = 1;
	return status;
}

/*** command substitution ***/
// $(cmd): run cmd in a child whose stdout is a pipe, read everything it writes, wait for it, & trim the trailing newlines
// (only the trailing ones, `$(printf 'a\n\nb\n')` keeps the one in the middle)
int command_substitute(const char *cmd, char **out) {
	TokenList tl;
	Node *tree = NULL;

	// parsing in the parent, so a syntax error is reported once, here, rather than from inside the child
	if (lex(cmd, &tl) == LEX_INCOMPLETE) {
		fprintf(stderr, "ksh: syntax error in command substitution\n");
		return -1;
	}
	lex_shift_lines(&tl, cur_line ? cur_line - 1 : 0);
	ParseStatus ps = parse(&tl, &tree);
	toklist_free(&tl);
	if (ps != PARSE_OK) {
		if (ps == PARSE_INCOMPLETE) fprintf(stderr, "ksh: syntax error in command substitution\n");
		ast_free(tree);
		return -1;
	}

	int fds[2];
	if (pipe2(fds, O_CLOEXEC) < 0) {
		perror("ksh: pipe");
		ast_free(tree);
		return -1;
	}
	fds[0] = high_fd(fds[0]);
	fds[1] = high_fd(fds[1]);

	fflush(stdout);
	pid_t pid = fork();
	if (pid < 0) {
		perror("ksh: fork");
		close(fds[0]);
		close(fds[1]);
		ast_free(tree);
		return -1;
	}

	if (pid == 0) { // the subshell: stdout goes into the pipe, then it runs the command like any other
		if (interactive) { // it isnt the one that manages jobs, whatever it starts is part of the same foreground group
			signal(SIGINT, SIG_DFL);
			signal(SIGQUIT, SIG_DFL);
		}
		subshell_enter();
		dup2(fds[1], 1);
		close(fds[0]);
		close(fds[1]);
		last_status = 0;
		if (tree) exec_node(tree);
		subshell_exit(last_status);
	}

	close(fds[1]); // the parent must close its copy of the write end or the read loop below never sees EOF (same rule as pipelines)
	size_t len = 0, cap = 256;
	char *buf = ksh_malloc(cap);
	for (;;) {
		if (len + 1 >= cap) { cap *= 2; buf = ksh_realloc(buf, cap); }
		ssize_t r = read(fds[0], buf + len, cap - len - 1);
		if (r < 0 && errno == EINTR) continue;
		if (r <= 0) break; // 0 = EOF, the child closed its end
		len += (size_t)r;
	}
	close(fds[0]);

	cmdsub_status = wait_for(pid);
	ast_free(tree);

	while (len && buf[len - 1] == '\n') len--; // trimming trailing newlines
	buf[len] = '\0';
	*out = buf;
	return 0;
}

/*** compound commands ***/
// after running a piece of a loop: did a break/continue/return/exit happen in there? 1 = stop looping
static int leave_loop(void) {
	if (flow == FLOW_BREAK || flow == FLOW_CONTINUE) {
		if (--flow_count > 0) return 1; // `break 2`, meant for a loop further out
		int stop = flow == FLOW_BREAK;
		flow = FLOW_NONE;
		return stop;
	}
	return flow != FLOW_NONE;
}

static int test_of(Node *cond) { // the condition of if/while. failing there is normal, so set -e looks away
	no_errexit++;
	int status = exec_node(cond);
	no_errexit--;
	return status;
}

static int run_while(Node *n) {
	int status = 0; // the status of the last body run, 0 if it never ran
	loop_depth++;
	for (;;) {
		int c = test_of(n->kids[0]);
		if (flow != FLOW_NONE) {
			if (leave_loop()) break;
			continue;
		}
		if ((c == 0) == (n->kind == N_UNTIL)) break; // while stops on failure, until stops on success
		status = exec_node(n->kids[1]);
		if (leave_loop()) break;
	}
	loop_depth--;
	return status;
}

static int run_for(Node *n) {
	StrList words = { NULL, 0, 0 };
	cur_line = n->line;
	if (n->has_in) {
		for (size_t i = 1; i < n->argc; i++)
			if (expand_word(n->argv[i], &words) < 0) { strlist_free(&words); shell_fatal(2); return 2; }
	} else { // no `in` = over the arguments
		for (size_t i = 1; i <= params_count(); i++) strlist_add(&words, ksh_strdup(param_at(i)));
	}

	int status = 0;
	loop_depth++;
	for (size_t i = 0; i < words.n; i++) {
		if (var_set(n->argv[0], words.v[i], -1) < 0) {
			fprintf(stderr, "ksh: %s: readonly variable\n", n->argv[0]);
			shell_fatal(2);
			status = 2;
			break;
		}
		status = exec_node(n->kids[0]);
		if (leave_loop()) break;
	}
	loop_depth--;
	strlist_free(&words);
	return status;
}

static int run_case(Node *n) {
	unsigned char *q = NULL;
	cur_line = n->line;
	char *word = expand_pattern(n->argv[0], &q);
	ksh_free(q);
	if (!word) { shell_fatal(2); return 2; }

	int status = 0;
	for (size_t i = 0; i < n->nkids; i++) {
		Node *item = n->kids[i];
		int hit = 0;
		for (size_t k = 0; k < item->argc && !hit; k++) { // patterns are only expanded till one matches
			char *pat = expand_pattern(item->argv[k], &q);
			if (!pat) { ksh_free(word); shell_fatal(2); return 2; }
			hit = glob_match(pat, q, word);
			ksh_free(pat);
			ksh_free(q);
		}
		if (hit) {
			if (item->nkids) status = exec_node(item->kids[0]);
			break; // first match wins, no falling thru
		}
	}
	ksh_free(word);
	return status;
}

static int run_compound(Node *n) {
	switch (n->kind) {
		case N_GROUP:
			return exec_node(n->kids[0]);
		case N_IF: {
			int c = test_of(n->kids[0]);
			if (flow != FLOW_NONE) return last_status;
			if (c == 0) return exec_node(n->kids[1]);
			return n->nkids > 2 ? exec_node(n->kids[2]) : 0;
		}
		case N_WHILE:
		case N_UNTIL:
			return run_while(n);
		case N_FOR:
			return run_for(n);
		case N_CASE:
			return run_case(n);
		default:
			return 0;
	}
}

static int exec_compound(Node *n) { // `while ...; done < file` - the redirection covers the whole thing
	if (!n->redirs) return run_compound(n);

	struct rredir *r;
	size_t nr;
	if (expand_redirs(n->redirs, &r, &nr) < 0) return 1;
	struct saved *sv = ksh_malloc(nr * sizeof(*sv));
	int nsv = 0, status = 1;

	fflush(stdout);
	if (apply_redirs(r, nr, sv, &nsv) == 0) status = run_compound(n);
	fflush(stdout);
	restore_redirs(sv, nsv);
	ksh_free(sv);
	free_redirs(r, nr);
	return status;
}

/*** running the tree ***/
static void check_errexit(int status) { // set -e: a command failed & nobody was testing for it
	if (status && opt.e && !no_errexit && flow == FLOW_NONE) flow = FLOW_EXIT;
}

int exec_node(Node *n) { // walking the tree, every node gives back an exit status
	if (flow != FLOW_NONE) return last_status; // we're on the way out, nothing else runs
	if (opt.n && !interactive) return 0; // set -n: only checking the syntax

	int status = 0;
	switch (n->kind) {
		case N_SIMPLE:
			status = exec_simple(n, 0);
			last_status = status;
			check_errexit(status);
			break;
		case N_PIPELINE:
			if (n->nkids == 1) { // just a `!`. no fork, else `! read x` would read into a copy
				status = test_of(n->kids[0]);
				if (flow == FLOW_NONE) status = !status;
				break;
			}
			status = run_pipeline(n, 1);
			if (n->negate) status = status == 0 ? 1 : 0; // `! cmd`: success becomes failure & any failure becomes success
			last_status = status;
			if (!n->negate) check_errexit(status);
			break;
		case N_AND: // right side only runs if the left one succeeded (status 0)
			status = test_of(n->kids[0]);
			if (status == 0) status = exec_node(n->kids[1]);
			break;
		case N_OR: // right side only runs if the left one failed
			status = test_of(n->kids[0]);
			if (status != 0) status = exec_node(n->kids[1]);
			break;
		case N_SEQ:
			for (size_t i = 0; i < n->nkids && flow == FLOW_NONE; i++) status = exec_node(n->kids[i]);
			break;
		case N_BACKGROUND: {
			Node *kid = n->kids[0];
			status = kid->kind == N_PIPELINE && kid->nkids > 1 ? run_pipeline(kid, 0) : fork_job(kid, 0);
			break;
		}
		case N_SUBSHELL:
			status = fork_job(n, 1);
			last_status = status;
			check_errexit(status);
			break;
		case N_FUNC:
			define_func(n->argv[0], n->kids[0]);
			if (opt.h) hash_body(n->kids[0]);
			break;
		default:
			status = exec_compound(n);
			break;
	}

	if (flow == FLOW_NONE) last_status = status; // so `false; exit` & $? know what the last one gave
	checkpoint(); // traps, ctrl-c, finished jobs
	return flow == FLOW_NONE ? status : last_status;
}
