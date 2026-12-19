/*** includes ***/
#include <ctype.h>
#include <errno.h>
#include <fcntl.h> // open, fcntl & the O_ flags
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h> // waitpid & the macros for decoding what it gives back
#include <unistd.h> // fork, execvp, dup2, close

#include "katsh.h"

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
	if (!isdigit((unsigned char)target[0]) || target[1]) { // single digit only, like the parser's fd rule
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
// sv = NULL in the child (it can wreck its own fds, it's about to exec anyway). for builtins running in the shell we back each fd up first
static int apply_redirs(const Redir *r, struct saved *sv, int *nsv) {
	for (; r; r = r->next) {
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

		char *target = unquote(r->target); // quote removal on the filename / fd
		int rc = (r->op == T_LESSAND || r->op == T_GREATAND) ? redirect_dup(r->fd, target)
		                                                      : redirect_open(r->op, r->fd, target);
		ksh_free(target);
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

/*** external commands ***/
// the classic unix trio: fork -> exec -> wait
// fork() clones the shell, so now there are 2 processes running the same code. it returns 0 in the child & the child's pid in the parent (thats how they know who is who)
// exec then swaps the child's whole program for the one desired, whilst the parent (our shell) chills & waits
int ksh_launch(char **argv, const Redir *redirs) {
	int status;
	fflush(stdout); // anything still buffered would get copied into the child too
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
		if (apply_redirs(redirs, NULL, NULL) < 0) // wiring up the fds between fork & exec, only the child is affected. a failure kills just this command
			_exit(1);
		execvp(argv[0], argv); // v - takes args as an array, p - searches PATH for the program. if it works it never returns
		int code = (errno == ENOENT) ? 127 : 126; // 127 - not found, 126 - found but cant run it. errno first cuz fprintf can overwrite it
		fprintf(stderr, "ksh: %s: %s\n", argv[0], strerror(errno));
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

/*** running the tree ***/
static int exec_simple(Node *n) {
	// fresh argv with the quotes stripped (the tree keeps the original text)
	char **argv = ksh_malloc((n->argc + 1) * sizeof(char *));
	for (size_t i = 0; i < n->argc; i++) argv[i] = unquote(n->argv[i]);
	argv[n->argc] = NULL; // execvp needs the NULL at the end

	const struct builtin *b = n->argc ? find_builtin(argv[0]) : NULL;
	int status;

	if (n->argc && !b) {
		status = ksh_launch(argv, n->redirs); // external, the child does the redirecting
	} else {
		// builtins (& redirection-only cmds like `> file`) run IN the shell, so we rewire our own fds, run it, then put them back
		int count = 0;
		for (const Redir *r = n->redirs; r; r = r->next) count++;
		struct saved *sv = ksh_malloc((count ? count : 1) * sizeof(*sv));
		int nsv = 0;

		fflush(stdout); // whatever is buffered belongs to the OLD stdout
		if (apply_redirs(n->redirs, sv, &nsv) < 0) status = 1; // a failed redirect means the cmd doesnt run, just this one tho
		else status = b ? b->fn(argv) : 0;

		// builtins write thru stdio, so flushing NOW pushes the bytes into the redirected fd, not after we restore it
		if (fflush(stdout) != 0) { // fails when stdout points at smth closed/full, like `echo hi >&-`
			fprintf(stderr, "ksh: write error: %s\n", strerror(errno));
			clearerr(stdout);
			if (!status) status = 1;
		}
		restore_redirs(sv, nsv);
		ksh_free(sv);
	}

	for (size_t i = 0; i < n->argc; i++) ksh_free(argv[i]);
	ksh_free(argv);
	return status;
}

int exec_node(Node *n) { // walking the tree, every node gives back an exit status
	int status = 0;

	switch (n->kind) {
		case N_SIMPLE:
			status = exec_simple(n);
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
		case N_PIPELINE:
			fprintf(stderr, "ksh: pipelines aren't built yet (S6)\n");
			status = 1;
			break;
		case N_BACKGROUND:
			fprintf(stderr, "ksh: background jobs aren't built yet (S8)\n");
			status = 1;
			break;
	}

	last_status = status; // so `false; exit` knows what to exit with
	return status;
}
