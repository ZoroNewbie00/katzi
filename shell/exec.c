/*** includes ***/
#include <errno.h>
#include <fcntl.h> // open, fcntl & the O_ flags
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h> // waitpid & the macros for decoding what it gives back
#include <unistd.h> // fork, execvp, dup2, close, pipe2

#include "katsh.h"

extern char **environ;

int cmdsub_seen;
int cmdsub_status;

/*** redirections ***/
// a file descriptor (fd) is just a small int that indexes into the process's table of open files. 0 = stdin, 1 = stdout, 2 = stderr
// programs dont care what those point to, they just read(0) / write(1). so a redirection = repointing the fd before the program starts
// dup2(a, b) makes fd b point to whatever a points to (closing b first if it was open)
// & since a fork'd child gets its own fd table, the shell can rewire the CHILD's fds without touching its own, thats why fork and exec are separate steps

struct saved {
	int fd;    // which fd got redirected
	int saved; // a backup copy of what it pointed to before. -1 = it was closed
};

static int open_flags(TokenType op) {
	switch (op) {
		case T_LESS: return O_RDONLY;
		case T_GREAT: // `>|` is the same for us, it only differs from > once noclobber exists
		case T_CLOBBER: return O_WRONLY | O_CREAT | O_TRUNC; // O_TRUNC - empties the file if it exists
		case T_DGREAT: return O_WRONLY | O_CREAT | O_APPEND; // O_APPEND - every write goes to the end
		default: return O_RDWR | O_CREAT; // <> opens for both reading & writing, no truncating
	}
}

static int redirect_open(TokenType op, int fd, const char *path) { // <  >  >>  <>  >|
	int o = open(path, open_flags(op) | O_CLOEXEC, 0666); // 0666 only matters if the file gets created, the umask trims it. O_CLOEXEC - close it on exec so it cant leak
	if (o < 0) {
		fprintf(stderr, "ksh: %s: %s\n", path, strerror(errno));
		return -1;
	}
	if (o == fd) { // open already handed us the fd we wanted (it was closed), just letting it survive exec
		fcntl(fd, F_SETFD, 0);
		return 0;
	}
	if (dup2(o, fd) < 0) { // dup2'd fds dont get close-on-exec, which is what we want here
		fprintf(stderr, "ksh: %s\n", strerror(errno));
		close(o);
		return -1;
	}
	close(o); // fd is the only one that matters now
	return 0;
}

static int redirect_dup(int fd, const char *target) { // >&n  <&n  >&-
	if (strcmp(target, "-") == 0) { // n>&- just closes n
		close(fd);
		return 0;
	}
	if (target[0] < '0' || target[0] > '9' || target[1]) { // single digit only, like the parser's fd rule
		fprintf(stderr, "ksh: %s: bad file descriptor\n", target);
		return -1;
	}
	int from = target[0] - '0';
	if (dup2(from, fd) < 0) { // fails with EBADF if from isnt open
		fprintf(stderr, "ksh: %d: %s\n", from, strerror(errno));
		return -1;
	}
	return 0;
}

// applying them one by one, left to right. thats why `cmd >f 2>&1` and `cmd 2>&1 >f` differ:
// the first sends stderr to the file (fd 1 already points there when 2 copies it), the second sends stderr to the OLD stdout
// sv = NULL in a child (it can wreck its own fds, it's about to exec anyway). for builtins running in the shell we back each fd up first
// the targets are already expanded at this point (prepare_cmd did that, before any fork)
static int apply_redirs(const struct rredir *r, size_t n, struct saved *sv, int *nsv) {
	for (size_t k = 0; k < n; k++, r++) {
		if (sv) {
			// backing up BEFORE opening, else if fd was closed open() could reuse it & we'd back up the new file
			int s = fcntl(r->fd, F_DUPFD_CLOEXEC, 10); // F_DUPFD - dup to the lowest free fd >= 10, so the backup cant collide with 0-9 (users fds)
			if (s < 0 && errno != EBADF) { // EBADF just means fd was closed, thats fine
				fprintf(stderr, "ksh: %s\n", strerror(errno));
				return -1;
			}
			sv[*nsv].fd = r->fd;
			sv[*nsv].saved = s;
			(*nsv)++;
		}

		int rc = (r->op == T_LESSAND || r->op == T_GREATAND) ? redirect_dup(r->fd, r->target)
		                                                      : redirect_open(r->op, r->fd, r->target);
		if (rc < 0) return -1;
	}
	return 0;
}

static void restore_redirs(struct saved *sv, int n) { // undoing in reverse, so `2>&1 >f` style stacks unwind properly
	while (n--) {
		if (sv[n].saved >= 0) {
			dup2(sv[n].saved, sv[n].fd);
			close(sv[n].saved);
		} else close(sv[n].fd); // it was closed before we touched it
	}
}

/*** getting a command ready ***/
// everything that can be expanded gets expanded HERE, in the shell, BEFORE any fork: argv, redirect targets, assignment values
// (building argv after the fork is a classic pitfall, the child should only do fd work & exec)
static void free_cmd(struct cmd *c) {
	for (size_t i = 0; i < c->argc; i++) ksh_free(c->argv[i]);
	ksh_free(c->argv);
	for (size_t i = 0; i < c->nredirs; i++) ksh_free(c->redirs[i].target);
	ksh_free(c->redirs);
	for (size_t i = 0; i < c->nassigns; i++) { ksh_free(c->assigns[i].name); ksh_free(c->assigns[i].value); }
	ksh_free(c->assigns);
	memset(c, 0, sizeof(*c));
}

static int prepare_cmd(const Node *n, struct cmd *c) { // 0 ok, -1 an expansion failed (already complained, c is freed)
	StrList args = { NULL, 0, 0 };
	memset(c, 0, sizeof(*c));

	for (size_t i = 0; i < n->argc; i++) { // one word can turn into 0, 1 or many args (think $x, *.c or "$@")
		if (expand_word(n->argv[i], &args) < 0) { strlist_free(&args); return -1; }
	}
	c->argc = args.n;
	c->argv = strlist_take(&args);

	size_t nr = 0, na = n->nassigns;
	for (const Redir *r = n->redirs; r; r = r->next) nr++;
	c->redirs = ksh_malloc((nr ? nr : 1) * sizeof(*c->redirs));
	c->assigns = ksh_malloc((na ? na : 1) * sizeof(*c->assigns));

	for (const Redir *r = n->redirs; r; r = r->next) {
		char *t = expand_one(r->target);
		if (!t) { free_cmd(c); return -1; }
		c->redirs[c->nredirs].op = r->op;
		c->redirs[c->nredirs].fd = r->fd;
		c->redirs[c->nredirs].target = t;
		c->nredirs++;
	}

	for (size_t i = 0; i < na; i++) {
		const char *raw = n->assigns[i];
		const char *eq = strchr(raw, '='); // the parser only lets NAME=... through, so this is always there
		char *v = expand_assign(eq + 1);
		if (!v) { free_cmd(c); return -1; }
		c->assigns[c->nassigns].name = ksh_strndup(raw, (size_t)(eq - raw));
		c->assigns[c->nassigns].value = v;
		c->nassigns++;
	}
	return 0;
}

static int run_assignments(const struct cmd *c) { // `x=1` with no command: sets the shell variable for good
	for (size_t i = 0; i < c->nassigns; i++) {
		if (var_set(c->assigns[i].name, c->assigns[i].value, -1) < 0) { // -1 = keeps whatever exported flag it had
			fprintf(stderr, "ksh: %s: readonly variable\n", c->assigns[i].name);
			return 1;
		}
	}
	return 0;
}

// `x=1 cmd`: x only exists for that one command. for an external one the child just sets it in its own copy of the table,
// but a builtin runs IN the shell so we set it, run, & put the old value (or the lack of one) back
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
			return -1;
		}
	}
	return 0;
}

/*** waiting ***/
static int wait_for(pid_t pid, int announce) { // exit status of that child. announce = print the newline when ctrl-c killed it
	int status;
	while (waitpid(pid, &status, 0) < 0) { // parent waits here untill the child is done. this also reaps it, else it sticks around as a zombie
		if (errno != EINTR) { // EINTR = a signal just interrupted the wait
			perror("ksh: waitpid");
			return 1;
		}
	}

	// status is a packed int (how it died + the code), so we use macros to unpack it
	if (WIFSIGNALED(status)) { // got killed by a signal, like Ctrl-C
		if (announce && interactive)
			putchar('\n'); // keeps the next prompt on its own line
		return 128 + WTERMSIG(status); // shell convention: 128 + signal no (Ctrl-C = 128 + 2 = 130)
	}
	return WEXITSTATUS(status); // exited normally, passing its code along
}

/*** external commands ***/
// the classic unix trio: fork -> exec -> wait
// fork() clones the shell, so now there are 2 processes running the same code. it returns 0 in the child & the child's pid in the parent (thats how they know who is who)
// exec then swaps the child's whole program for the one desired, whilst the parent (our shell) chills & waits
static void exec_external(char **argv, const struct cmd *c) { // runs in a child, never returns
	if (interactive) { // ignored signals stays ignored even after exec, so giving child the normal(default) behaviour back
		signal(SIGINT, SIG_DFL);
		signal(SIGQUIT, SIG_DFL);
	}
	if (c) {
		if (apply_redirs(c->redirs, c->nredirs, NULL, NULL) < 0) // wiring up the fds between fork & exec, only the child is affected. a failure kills just this command
			_exit(1);
		for (size_t i = 0; i < c->nassigns; i++) { // x=1 cmd: this child's copy of the table gets it, exported
			if (var_set(c->assigns[i].name, c->assigns[i].value, 1) < 0) {
				fprintf(stderr, "ksh: %s: readonly variable\n", c->assigns[i].name);
				_exit(1);
			}
		}
	}
	environ = vars_envp(); // the child's environment = the exported variables, not whatever the shell was started with
	execvp(argv[0], argv); // v - takes args as an array, p - searches PATH for the program. if it works it never returns
	int code = (errno == ENOENT) ? 127 : 126; // 127 - not found, 126 - found but cant run it. errno first cuz fprintf can overwrite it
	fprintf(stderr, "ksh: %s: %s\n", argv[0], strerror(errno));
	_exit(code); // exit() flushes stdio buffers, & the child is holding a copy of the parent's, so things would get printed twice
}

int ksh_launch(char **argv, const struct cmd *c) {
	fflush(stdout); // anything still buffered would get copied into the child too
	pid_t pid = fork(); // cheap cuz of copy-on-write, memory only gets copied when one of em writes to it

	if (pid < 0) {
		perror("ksh: fork");
		return 1;
	}
	if (pid == 0) exec_external(argv, c);
	return wait_for(pid, 1);
}

/*** one command inside a pipeline ***/
// every command of a pipeline runs in its OWN process, builtins included. so `cd / | cat` never moves the shell, & `exit | cat`
// only ends that child. this is what POSIX calls running in a subshell environment
static void run_in_subshell(Node *n) { // never returns
	struct cmd c;
	if (interactive) {
		signal(SIGINT, SIG_DFL);
		signal(SIGQUIT, SIG_DFL);
	}

	cmdsub_seen = 0;
	if (prepare_cmd(n, &c) < 0) _exit(1);

	const struct builtin *b = c.argc ? find_builtin(c.argv[0]) : NULL;
	if (c.argc && !b) exec_external(c.argv, &c);

	// a builtin (or just assignments) in the child. our own fds are the child's, so no need to back anything up
	if (apply_redirs(c.redirs, c.nredirs, NULL, NULL) < 0) _exit(1);

	int status = 0;
	if (b) {
		for (size_t i = 0; i < c.nassigns && !status; i++)
			if (var_set(c.assigns[i].name, c.assigns[i].value, 1) < 0) {
				fprintf(stderr, "ksh: %s: readonly variable\n", c.assigns[i].name);
				status = 1;
			}
		if (!status) status = b->fn(c.argv);
	} else {
		status = run_assignments(&c);
		if (!status && cmdsub_seen) status = cmdsub_status;
	}

	if (fflush(stdout) != 0) { // a failed flush = we couldnt write the output, thats an error too
		fprintf(stderr, "ksh: write error: %s\n", strerror(errno));
		if (!status) status = 1;
	}
	_exit(status); // _exit, the parents stdio buffers got copied into us & arent ours to flush
}

/*** pipelines ***/
// a | b | c : 3 processes, 2 pipes. a pipe is a one way tube, 2 fds: [0] to read from, [1] to write to
// a's stdout -> pipe1 write end, b's stdin <- pipe1 read end, b's stdout -> pipe2 write end... & so on
//
// THE rule: every process has to close every pipe end it doesnt use. a reader only sees EOF once EVERY copy of the write end is gone,
// so if the shell or a sibling still holds one open, `b` waits forever & the whole thing hangs. (& the other way around: a writer only
// gets SIGPIPE once every read end is closed, so `yes | head -1` would never stop)
// all the pipes get made up front, so every child inherits all of them & closes ALL of them right after dup2ing its own two
static int exec_pipeline(Node *n) {
	size_t cnt = n->nkids, npipes = 0, forked = 0;
	int (*pipes)[2] = ksh_malloc((cnt > 1 ? cnt - 1 : 1) * sizeof(*pipes));
	pid_t *pids = ksh_malloc(cnt * sizeof(*pids));
	int failed = 0;

	while (npipes + 1 < cnt) {
		if (pipe2(pipes[npipes], O_CLOEXEC) < 0) { // O_CLOEXEC: an exec'd program never inherits a stray pipe end by accident
			perror("ksh: pipe");
			failed = 1;
			break;
		}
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
				if (i > 0) dup2(pipes[i - 1][0], 0); // my stdin = the read end of the pipe before me (dup2 gives the copy no CLOEXEC)
				if (i + 1 < cnt) dup2(pipes[i][1], 1); // my stdout = the write end of the pipe after me
				for (size_t j = 0; j < npipes; j++) { // now closing every original end, mine included, the copies on 0 & 1 are all i need
					close(pipes[j][0]);
					close(pipes[j][1]);
				}
				run_in_subshell(n->kids[i]);
			}
			pids[forked++] = pid;
		}
	}

	for (size_t j = 0; j < npipes; j++) { // the shell lets go of every end BEFORE waiting, else the last reader never gets its EOF
		close(pipes[j][0]);
		close(pipes[j][1]);
	}

	int status = failed ? 1 : 0;
	for (size_t i = 0; i < forked; i++) { // wait for ALL of them (no zombies), but only the last one decides the status
		int s = wait_for(pids[i], i + 1 == forked);
		if (i + 1 == forked && !failed) status = s;
	}

	if (n->negate) status = status == 0 ? 1 : 0; // `! cmd`: success becomes failure & any failure becomes success

	ksh_free(pipes);
	ksh_free(pids);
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
		dup2(fds[1], 1);
		close(fds[0]);
		close(fds[1]);
		if (tree) exec_node(tree);
		fflush(stdout);
		_exit(last_status);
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

	cmdsub_status = wait_for(pid, 0);
	ast_free(tree);

	while (len && buf[len - 1] == '\n') len--; // trimming trailing newlines
	buf[len] = '\0';
	*out = buf;
	return 0;
}

/*** running the tree ***/
static int exec_simple(Node *n) {
	struct cmd c;
	cmdsub_seen = 0;
	if (prepare_cmd(n, &c) < 0) return 1; // an expansion failed, the command never runs

	const struct builtin *b = c.argc ? find_builtin(c.argv[0]) : NULL;
	int status;

	if (c.argc && !b) {
		status = ksh_launch(c.argv, &c); // external, the child does the redirecting
	} else {
		// builtins (& redirection/assignment-only cmds like `> file` or `x=1`) run IN the shell, so we rewire our own fds, run it, then put them back
		struct saved *sv = ksh_malloc((c.nredirs ? c.nredirs : 1) * sizeof(*sv));
		struct varsave *vs = ksh_malloc((c.nassigns ? c.nassigns : 1) * sizeof(*vs));
		int nsv = 0;

		fflush(stdout); // whatever is buffered belongs to the OLD stdout
		if (apply_redirs(c.redirs, c.nredirs, sv, &nsv) < 0) status = 1; // a failed redirect means the cmd doesnt run, just this one tho
		else if (b) {
			if (tmp_assign(&c, vs) < 0) status = 1;
			else {
				status = b->fn(c.argv);
				restore_vars(vs, c.nassigns);
			}
		} else {
			status = run_assignments(&c);
			if (!status && cmdsub_seen) status = cmdsub_status; // `x=$(false)` has the status of the substitution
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
	}

	free_cmd(&c);
	return status;
}

int exec_node(Node *n) { // walking the tree, every node gives back an exit status
	int status = 0;

	switch (n->kind) {
		case N_SIMPLE:
			status = exec_simple(n);
			break;
		case N_PIPELINE:
			status = exec_pipeline(n);
			break;
		case N_AND: // right side only runs if the left one succeeded (status 0)
			status = exec_node(n->kids[0]);
			if (status == 0 && !should_exit) status = exec_node(n->kids[1]);
			break;
		case N_OR: // right side only runs if the left one failed
			status = exec_node(n->kids[0]);
			if (status != 0 && !should_exit) status = exec_node(n->kids[1]);
			break;
		case N_SEQ:
			for (size_t i = 0; i < n->nkids; i++) {
				status = exec_node(n->kids[i]);
				if (should_exit) break; // `exit` in the middle of a list stops the rest
			}
			break;
		case N_BACKGROUND:
			fprintf(stderr, "ksh: background jobs aren't built yet \n");
			status = 1;
			break;
	}

	last_status = status; // so `false; exit` & $? know what the last one gave
	return status;
}
