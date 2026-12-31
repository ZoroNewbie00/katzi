/*** includes ***/
#include <errno.h>
#include <fcntl.h> // open, fcntl & the O_ flags
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "katsh.h"

/*** redirections ***/
// a file descriptor (fd) is just a small int that indexes into the process's table of open files. 0 = stdin, 1 = stdout, 2 = stderr
// programs dont care what those point to, they just read(0) / write(1). so a redirection = repointing the fd before the program starts
// dup2(a, b) makes fd b point to whatever a points to (closing b first if it was open)
// & since a fork'd child gets its own fd table, the shell can rewire the CHILD's fds without touching its own, thats why fork and exec are separate steps

int high_fd(int fd) {
	if (fd < 0 || fd >= 10) return fd;
	int up = fcntl(fd, F_DUPFD_CLOEXEC, 10);
	if (up < 0) return fd; // no room, leaving it where it is
	close(fd);
	return up;
}

static int open_flags(TokenType op) {
	switch (op) {
		case T_LESS: return O_RDONLY;
		case T_GREAT:
		case T_CLOBBER: return O_WRONLY | O_CREAT | O_TRUNC; // O_TRUNC - empties the file if it exists
		case T_DGREAT: return O_WRONLY | O_CREAT | O_APPEND; // O_APPEND - every write goes to the end
		default: return O_RDWR | O_CREAT; // <> opens for both reading & writing, no truncating
	}
}

// a here-document becomes a temp file thats deleted right away (the fd keeps it alive). a pipe would be the other way,
// but a body bigger than the pipes' buffer would block us forever cuz nobody is reading yet
static int heredoc_fd(const char *body) {
	const char *dir = var_get("TMPDIR");
	char path[PATH_MAX];
	snprintf(path, sizeof(path), "%s/ksh-heredoc-XXXXXX", dir && *dir ? dir : "/tmp");
	int fd = mkstemp(path); // fills in the XXXXXX with smth unused
	if (fd < 0) return -1;
	unlink(path);
	fcntl(fd, F_SETFD, FD_CLOEXEC);

	for (size_t done = 0, len = strlen(body); done < len;) {
		ssize_t w = write(fd, body + done, len - done);
		if (w < 0 && errno == EINTR) continue;
		if (w <= 0) { close(fd); return -1; }
		done += (size_t)w;
	}
	lseek(fd, 0, SEEK_SET); // back to the start for whoever reads it
	return fd;
}

static int redirect_open(TokenType op, int fd, const char *path) { // <  >  >>  <>  >|  <<
	int flags = op == T_DLESS ? 0 : open_flags(op);
	struct stat st;
	if (opt.C && op == T_GREAT) { // set -C: > wont flatten an existing file, >| still will
		if (stat(path, &st) != 0) flags |= O_EXCL;
		else if (S_ISREG(st.st_mode)) {
			fprintf(stderr, "ksh: %s: cannot overwrite existing file\n", path);
			return -1;
		}
	}

	int o = op == T_DLESS ? heredoc_fd(path) : open(path, flags | O_CLOEXEC, 0666); // 0666 only matters if the file gets created, the umask trims it. O_CLOEXEC - close it on exec so it cant leak
	if (o < 0) {
		fprintf(stderr, "ksh: %s: %s\n", op == T_DLESS ? "here-document" : path, strerror(errno));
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
// the targets are already expanded at this point (that happens before any fork)
int apply_redirs(const struct rredir *r, size_t n, struct saved *sv, int *nsv) {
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

void restore_redirs(struct saved *sv, int n) { // undoing in reverse, so `2>&1 >f` style stacks unwind properly
	while (n--) {
		if (sv[n].saved >= 0) {
			dup2(sv[n].saved, sv[n].fd);
			close(sv[n].saved);
		} else close(sv[n].fd); // it was closed before we touched it
	}
}

void free_redirs(struct rredir *r, size_t n) {
	for (size_t i = 0; i < n; i++) ksh_free(r[i].target);
	ksh_free(r);
}

int expand_redirs(const Redir *list, struct rredir **out, size_t *n) {
	size_t count = 0;
	for (const Redir *r = list; r; r = r->next) count++;
	struct rredir *v = ksh_malloc((count ? count : 1) * sizeof(*v));
	size_t k = 0;

	for (const Redir *r = list; r; r = r->next) {
		char *t;
		int ambiguous = 0;
		if (r->op == T_DLESS) t = r->quoted ? ksh_strdup(r->body ? r->body : "") : expand_heredoc(r->body ? r->body : "");
		else t = expand_one(r->target, &ambiguous);
		if (!t) { free_redirs(v, k); return ambiguous ? -2 : -1; }
		v[k].op = r->op;
		v[k].fd = r->fd;
		v[k].target = t;
		k++;
	}
	*out = v;
	*n = k;
	return 0;
}
