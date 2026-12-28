/*** includes ***/
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include "katsh.h"

/*** job control ***/
// a job = one command line thing we started: a command, a pipeline or a `&` list. its processes all sit in ONE process group
// so the terminal & signals can address them together. the terminal has one foreground process group: Ctrl-C & Ctrl-Z go to that
// group & to nobody else. so running a foreground job = hand it the terminal, wait, take the terminal back
// the shell is in its own group & ignores those signals itself, thats how Ctrl-C kills the job but not the shell
int job_control;                  // only the interactive shell that owns a terminal does all this, scripts & subshells dont
static pid_t shell_pgid;
static int own_tty; // is the terminal ours to hand around? a script with `set -m` in the background doesnt have one
static struct termios shell_tmodes; // how the terminal looked when we got it, put back after every job (a program that dies mid-edit can leave it in raw mode)
static volatile sig_atomic_t got_sigchld;

struct proc {
	pid_t pid;
	int done, stopped, status, stopsig;
};

struct job {
	int id;
	pid_t pgid;
	char *text;
	struct proc *procs;
	size_t nprocs;
	int bg, notified;
	int grouped; // made while job control was on, so it has its own process group
	struct termios tmodes; // the terminal settings the job had when it got stopped, restored for fg
	int has_tmodes;
	struct job *next;
};

static struct job *head, *cur_job, *prev_job; // + and - in the job list
static struct { pid_t pid; int id, status; } finished[64]; // the status of jobs that are gone, so `wait $!` & `wait %1` still work after they were cleaned up
static size_t nfinished;

static void on_sigchld(int sig) {
	got_sigchld = 1; // only a flag in here, nothing else is safe in a signal handler. the main loop does the reaping
	trap_note(sig);  // also just sets flags
}

void jobs_init(void) {
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sigchld;
	sa.sa_flags = SA_RESTART; // dont make read() fail with EINTR every time a child dies
	sigaction(SIGCHLD, &sa, NULL);

	if (!interactive) {
		if (opt.m) jobs_monitor(1); // katsh -m script.sh
		return;
	}

	// signals are the kernel's way of tapping a process on the shoulder. Ctrl-C (SIGINT), Ctrl-\ (SIGQUIT) & Ctrl-Z (SIGTSTP)
	// go to the whole foreground group. ctrl-c is only noted down: it has to be able to stop a `while :; do :; done`
	// thats running inside the shell itself. no SA_RESTART so it can also interrupt a `read`
	struct sigaction si;
	memset(&si, 0, sizeof(si));
	si.sa_handler = on_interrupt;
	sigaction(SIGINT, &si, NULL);
	signal(SIGQUIT, SIG_IGN); // the rest the shell ignores, so only the running job reacts
	signal(SIGTSTP, SIG_IGN);
	signal(SIGTTIN, SIG_IGN); // these 2 stop a background process that touches the terminal, the shell must never get stopped by them
	signal(SIGTTOU, SIG_IGN);

	if (tcgetpgrp(STDIN_FILENO) < 0) return; // stdin is a terminal but not ours (no controlling terminal): no job control, rest works

	while (tcgetpgrp(STDIN_FILENO) != (shell_pgid = getpgrp())) // started in the background (`katsh &`)? stop till someone brings us to the front
		kill(-shell_pgid, SIGTTIN);

	shell_pgid = getpid();
	if (getpgrp() != shell_pgid && setpgid(shell_pgid, shell_pgid) < 0) { // our own group, so we can hand the terminal around
		perror("ksh: couldnt put the shell in its own process group");
		return;
	}
	tcsetpgrp(STDIN_FILENO, shell_pgid);
	tcgetattr(STDIN_FILENO, &shell_tmodes);
	own_tty = 1;
	job_control = opt.m = 1;
}

void jobs_monitor(int on) {
	job_control = on;
	if (!on) return;
	shell_pgid = getpgrp();
	own_tty = isatty(STDIN_FILENO) && tcgetpgrp(STDIN_FILENO) == shell_pgid;
	if (own_tty) {
		tcgetattr(STDIN_FILENO, &shell_tmodes);
		signal(SIGTTOU, SIG_IGN); // taking the terminal back from a job would stop us otherwise
	}
}

/*** the table ***/
struct job *job_new(const char *text) {
	struct job *j = ksh_malloc(sizeof(*j));
	memset(j, 0, sizeof(*j));
	j->text = ksh_strdup(text);

	int id = 1; // the smallest number nobody uses
	for (;;) {
		struct job *k = head;
		while (k && k->id != id) k = k->next;
		if (!k) break;
		id++;
	}
	j->id = id;
	j->grouped = job_control;

	struct job **p = &head;
	while (*p) p = &(*p)->next;
	*p = j;
	return j;
}

static void fix_current(void) { // after a job leaves: + and - need to point at jobs that still exist
	struct job *j;
	for (j = head; j && j != cur_job; j = j->next) {}
	if (!j) cur_job = NULL;
	for (j = head; j && j != prev_job; j = j->next) {}
	if (!j) prev_job = NULL;

	if (!cur_job) { cur_job = prev_job; prev_job = NULL; }
	if (!cur_job) for (j = head; j; j = j->next) cur_job = j;
	if (!prev_job || prev_job == cur_job) {
		prev_job = NULL;
		for (j = head; j; j = j->next) if (j != cur_job) prev_job = j;
	}
}

static void set_current(struct job *j) {
	if (cur_job == j) return;
	prev_job = cur_job;
	cur_job = j;
}

static void job_remove(struct job *j) {
	for (struct job **p = &head; *p; p = &(*p)->next) {
		if (*p == j) { *p = j->next; break; }
	}
	ksh_free(j->text);
	ksh_free(j->procs);
	ksh_free(j);
	fix_current();
}

void job_discard(struct job *j) { // a job that never got started
	job_remove(j);
}

void job_add_proc(struct job *j, pid_t pid) {
	j->procs = ksh_realloc(j->procs, (j->nprocs + 1) * sizeof(struct proc));
	memset(&j->procs[j->nprocs], 0, sizeof(struct proc));
	j->procs[j->nprocs++].pid = pid;
	if (j->pgid == 0) j->pgid = pid; // the first process names the group
	if (job_control) setpgid(pid, j->pgid); // the child does this too, whichever gets there first wins, doing both removes the race
}

void job_child_setup(struct job *j, int fg, int async) { // runs in the child right after the fork
	pid_t pid = getpid();
	for (struct job **p = &head; *p; p = &(*p)->next) { // the job this process belongs to is half built in the copy of the table it inherited, `jobs | cat` shouldnt list it
		if (*p == j) { *p = j->next; break; }
	}
	fix_current();
	if (job_control) {
		if (j->pgid == 0) j->pgid = pid;
		setpgid(pid, j->pgid);
		if (fg && own_tty) tcsetpgrp(STDIN_FILENO, j->pgid); // the foreground job gets the terminal
	}

	// the shell ignores these, & ignored signals stay ignored thru exec, so the job gets the normal behaviour back
	// an async job with no job control (a script's `cmd &`) keeps ignoring ctrl-c, like a daemon would
	signal(SIGINT, (!job_control && async) ? SIG_IGN : SIG_DFL);
	signal(SIGQUIT, (!job_control && async) ? SIG_IGN : SIG_DFL);
	// after `set +m` the job sits in OUR group, a ctrl-z would stop it & leave us waiting on it forever
	signal(SIGTSTP, (!job_control && interactive && !in_subshell) ? SIG_IGN : SIG_DFL);
	signal(SIGTTIN, SIG_DFL);
	signal(SIGTTOU, SIG_DFL);
	signal(SIGCHLD, SIG_DFL);

	if (async && !job_control) { // nothing to read from the terminal in the background, POSIX says /dev/null (a redirection can still override it)
		int fd = open("/dev/null", O_RDONLY);
		if (fd >= 0 && fd != STDIN_FILENO) { dup2(fd, STDIN_FILENO); close(fd); }
	}
	job_control = 0; // whatever this child runs is a subshell, it doesnt manage jobs
}

/*** states ***/
static int job_done(const struct job *j) {
	for (size_t i = 0; i < j->nprocs; i++) if (!j->procs[i].done) return 0;
	return 1;
}

static int job_stopped(const struct job *j) { // every process that is still alive is stopped
	int any = 0;
	for (size_t i = 0; i < j->nprocs; i++) {
		if (j->procs[i].done) continue;
		if (!j->procs[i].stopped) return 0;
		any = 1;
	}
	return any;
}

static int proc_code(const struct proc *p) {
	return WIFSIGNALED(p->status) ? 128 + WTERMSIG(p->status) : WEXITSTATUS(p->status);
}

static int job_code(const struct job *j) { // the status of a job = the status of its last process
	if (opt.pipefail) // ...or with pipefail, of the last one that failed
		for (size_t i = j->nprocs; i-- > 0;)
			if (proc_code(&j->procs[i])) return proc_code(&j->procs[i]);
	return j->nprocs ? proc_code(&j->procs[j->nprocs - 1]) : 0;
}

static int update_proc(pid_t pid, int st) { // a child changed state: finds its job & writes it down. 0 = not one of ours
	for (struct job *j = head; j; j = j->next) {
		for (size_t i = 0; i < j->nprocs; i++) {
			struct proc *p = &j->procs[i];
			if (p->pid != pid) continue;
			if (WIFSTOPPED(st)) { p->stopped = 1; p->stopsig = WSTOPSIG(st); }
			else if (WIFCONTINUED(st)) { p->stopped = 0; j->notified = 0; }
			else { p->done = 1; p->stopped = 0; p->status = st; }
			return 1;
		}
	}
	return 0;
}

void jobs_reap(void) { // picks up every child that changed state, without waiting
	int st;
	pid_t pid;
	got_sigchld = 0;
	while ((pid = waitpid(-1, &st, WNOHANG | WUNTRACED | WCONTINUED)) > 0) update_proc(pid, st);
}

int jobs_changed(void) {
	return got_sigchld;
}

int jobs_pending(void) { // is there anything to look at: a child signalled us, or we have background jobs to keep an eye on
	return got_sigchld || head != NULL;
}

static void state_text(const struct job *j, char *buf, size_t sz) {
	if (job_done(j)) {
		const struct proc *p = &j->procs[j->nprocs - 1];
		if (WIFSIGNALED(p->status)) snprintf(buf, sz, "%s", strsignal(WTERMSIG(p->status))); // Terminated, Killed, Hangup...
		else if (WEXITSTATUS(p->status) == 0) snprintf(buf, sz, "Done");
		else snprintf(buf, sz, "Exit %d", WEXITSTATUS(p->status));
	} else if (job_stopped(j)) {
		int sig = 0;
		for (size_t i = 0; i < j->nprocs; i++) if (j->procs[i].stopped) sig = j->procs[i].stopsig;
		if (sig == SIGTSTP) snprintf(buf, sz, "Stopped");
		else if (sig == SIGTTIN) snprintf(buf, sz, "Stopped (tty input)");
		else if (sig == SIGTTOU) snprintf(buf, sz, "Stopped (tty output)");
		else snprintf(buf, sz, "Stopped (signal)");
	} else snprintf(buf, sz, "Running");
}

// [1]+  Stopped                 sleep 100          the + is the current job (what fg takes), the - the one before it
static void print_job(const struct job *j, int with_pid) {
	char state[48];
	state_text(j, state, sizeof(state));
	char mark = j == cur_job ? '+' : j == prev_job ? '-' : ' ';
	int running = !job_done(j) && !job_stopped(j);

	if (with_pid) printf("[%d]%c %d %-22s%s%s\n", j->id, mark, (int)j->pgid, state, j->text, running ? " &" : "");
	else printf("[%d]%c  %-22s%s%s\n", j->id, mark, state, j->text, running ? " &" : "");
	fflush(stdout);
}

/*** running them ***/
int job_wait_fg(struct job *j) {
	j->bg = 0;

	if (job_control && j->grouped) {
		if (own_tty) {
			if (!interactive) tcgetattr(STDIN_FILENO, &shell_tmodes);
			tcsetpgrp(STDIN_FILENO, j->pgid); // the job gets the keyboard
		}
		while (!job_done(j) && !job_stopped(j)) {
			int st;
			pid_t pid = waitpid(-j->pgid, &st, WUNTRACED); // -pgid = any child in that group. WUNTRACED = also tell me when one gets stopped
			if (pid < 0) {
				if (errno == EINTR) continue;
				for (size_t i = 0; i < j->nprocs; i++) j->procs[i].done = 1; // they are gone & somebody else reaped them
				break;
			}
			update_proc(pid, st);
		}
		if (own_tty) {
			if (job_stopped(j)) { tcgetattr(STDIN_FILENO, &j->tmodes); j->has_tmodes = 1; } // keeping the terminal settings it left, for when it comes back
			tcsetpgrp(STDIN_FILENO, shell_pgid); // the shell takes the keyboard back...
			// ...& the terminal modes, a program that died mid-edit can leave the terminal in raw mode
			if (interactive || job_stopped(j)) tcsetattr(STDIN_FILENO, TCSADRAIN, &shell_tmodes); // (a script running `stty` keeps its change)
		}
	} else {
		for (size_t i = 0; i < j->nprocs; i++) { // no groups here, just waiting for each process in turn
			while (!j->procs[i].done) {
				int st;
				pid_t pid = waitpid(j->procs[i].pid, &st, 0);
				if (pid < 0 && errno == EINTR) continue;
				if (pid < 0) { j->procs[i].done = 1; break; }
				update_proc(pid, st);
			}
		}
	}

	if (job_stopped(j)) { // Ctrl-Z: the job stays in the table, fg or bg brings it back
		set_current(j);
		j->notified = 1;
		int sig = SIGTSTP;
		for (size_t i = 0; i < j->nprocs; i++) if (j->procs[i].stopped) sig = j->procs[i].stopsig;
		if (loop_depth) flow = FLOW_INTR; // Ctrl-Z inside a loop: leaving the loop, else it just starts the next one
		if (interactive) {
			putchar('\n'); // the terminal echoed ^Z & left the cursor right behind it
			print_job(j, 0);
		}
		return 128 + sig;
	}

	int status = job_code(j);
	if (job_done(j) && j->nprocs && WIFSIGNALED(j->procs[j->nprocs - 1].status)) { // "Terminated", "Segmentation fault"..
		int sig = WTERMSIG(j->procs[j->nprocs - 1].status);
		if (sig != SIGINT && sig != SIGPIPE) fprintf(stderr, "%s\n", strsignal(sig)); // those two are business as usual
	}
	if (job_done(j) && j->nprocs && WIFSIGNALED(j->procs[j->nprocs - 1].status) && interactive) {
		putchar('\n'); // keeps the next prompt on its own line after a ctrl-c
		// with job control the ctrl-c went to the job & not to us, so this is how the shell finds out, & stops its loops
		if (job_control && WTERMSIG(j->procs[j->nprocs - 1].status) == SIGINT) interrupt_note();
	}
	job_remove(j);
	return status;
}

void job_start_bg(struct job *j) { // it just keeps running, we dont wait
	j->bg = 1;
	set_current(j);
	if (j->nprocs) bg_pid = (int)j->procs[j->nprocs - 1].pid; // $!
	if (interactive) {
		printf("[%d] %d\n", j->id, bg_pid);
		fflush(stdout);
	}
}

static void forget(struct job *j) { // remembers how it ended, then drops it
	if (j->nprocs) {
		finished[nfinished % 64].pid = j->procs[j->nprocs - 1].pid;
		finished[nfinished % 64].id = j->id;
		finished[nfinished % 64].status = job_code(j);
		nfinished++;
	}
	job_remove(j);
}

void jobs_notify(void) { // before each prompt: say what finished or stopped while we werent looking
	struct job *j = head, *next;
	while (j) {
		next = j->next;
		if (job_done(j)) {
			if (interactive && j->bg) print_job(j, 0);
			forget(j);
		} else if (job_stopped(j) && !j->notified) {
			if (interactive) print_job(j, 0);
			j->notified = 1;
		}
		j = next;
	}
}

int jobs_have_news(void) {
	jobs_reap();
	for (struct job *j = head; j; j = j->next)
		if ((job_done(j) && j->bg) || (!job_done(j) && job_stopped(j) && !j->notified)) return 1;
	return 0;
}

int jobs_have_stopped(void) {
	for (struct job *j = head; j; j = j->next) if (job_stopped(j)) return 1;
	return 0;
}

void jobs_hup_all(void) { // the shell is going away: a stopped job would stay stopped forever, so it gets a hangup (& a CONT so it can act on it)
	for (struct job *j = head; j; j = j->next) {
		if (job_done(j)) continue;
		kill(-j->pgid, SIGHUP);
		if (job_stopped(j)) kill(-j->pgid, SIGCONT);
	}
}

static void continue_job(struct job *j, int fg) {
	for (size_t i = 0; i < j->nprocs; i++) j->procs[i].stopped = 0;
	j->notified = 0;
	set_current(j);
	if (fg) {
		j->bg = 0;
		if (own_tty) {
			tcsetpgrp(STDIN_FILENO, j->pgid);
			if (j->has_tmodes) tcsetattr(STDIN_FILENO, TCSADRAIN, &j->tmodes); // the terminal the way the job left it
		}
	} else j->bg = 1;
	if (kill(-j->pgid, SIGCONT) < 0) perror("ksh: kill");
}

/*** job specs ***/
// %1  %%  %+  %-  %name (starts with)  %?name (contains). a bare number works too
static struct job *find_job(const char *spec) {
	if (!spec || !*spec || !strcmp(spec, "%") || !strcmp(spec, "%%") || !strcmp(spec, "%+")) return cur_job;
	if (!strcmp(spec, "%-")) return prev_job;

	const char *s = spec[0] == '%' ? spec + 1 : spec;
	if (isdigit((unsigned char)s[0])) {
		int id = atoi(s);
		for (struct job *j = head; j; j = j->next) if (j->id == id) return j;
		return NULL;
	}
	if (spec[0] != '%') return NULL;
	int contains = s[0] == '?';
	if (contains) s++;
	for (struct job *j = head; j; j = j->next) {
		if (contains ? strstr(j->text, s) != NULL : strncmp(j->text, s, strlen(s)) == 0) return j;
	}
	return NULL;
}

/*** builtins ***/
int bi_jobs(char **args) {
	int with_pid = 0, only_pid = 0, i = 1;
	jobs_reap();
	for (; args[i] && args[i][0] == '-' && args[i][1]; i++) {
		if (!strcmp(args[i], "-l")) with_pid = 1;
		else if (!strcmp(args[i], "-p")) only_pid = 1;
		else { fprintf(stderr, "ksh: jobs: %s: invalid option\n", args[i]); return 2; }
	}

	struct job *j = head, *next;
	while (j) {
		next = j->next;
		int wanted = !args[i];
		for (int k = i; args[k]; k++) if (find_job(args[k]) == j) wanted = 1;
		if (wanted) {
			if (only_pid) printf("%d\n", (int)j->pgid);
			else print_job(j, with_pid);
			if (job_done(j)) forget(j); // listed once, then its gone
		}
		j = next;
	}
	return 0;
}

int bi_fg(char **args) {
	if (!job_control) { fprintf(stderr, "ksh: fg: no job control\n"); return 1; }
	struct job *j = find_job(args[1]);
	if (!j) { fprintf(stderr, "ksh: fg: %s: no such job\n", args[1] ? args[1] : "current"); return 1; }
	if (!j->grouped) { fprintf(stderr, "ksh: fg: job %d was started without job control\n", j->id); return 1; }
	printf("%s\n", j->text); // like bash does, so u see what came to the front
	fflush(stdout);
	continue_job(j, 1);
	return job_wait_fg(j);
}

int bi_bg(char **args) {
	if (!job_control) { fprintf(stderr, "ksh: bg: no job control\n"); return 1; }
	int status = 0, i = 1;
	do {
		struct job *j = find_job(args[i]);
		if (!j) { fprintf(stderr, "ksh: bg: %s: no such job\n", args[i] ? args[i] : "current"); status = 1; continue; }
		if (!job_stopped(j)) { fprintf(stderr, "ksh: bg: job %d already in background\n", j->id); continue; }
		continue_job(j, 0);
		printf("[%d]%c %s &\n", j->id, j == cur_job ? '+' : j == prev_job ? '-' : ' ', j->text);
		fflush(stdout);
	} while (args[i] && args[++i]);
	return status;
}

static int any_running(void) { // a job that is still going (a stopped one isnt, wait doesnt hang on those)
	for (struct job *j = head; j; j = j->next) if (!job_done(j) && !job_stopped(j)) return 1;
	return 0;
}

// waitpid that a signal cant sneak past. just checking a flag & THEN blocking has a gap in between where the signal can land & we'd
// sleep right thru it. so: block everything, check, & let sigsuspend unblock + sleep in one step
static pid_t wait_or_signal(int *st) {
	struct sigaction sa, was;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sigchld; // sigsuspend only wakes up for signals with a handler, & subshells run with the default one
	sigaction(SIGCHLD, &sa, &was);

	sigset_t all, old;
	sigfillset(&all);
	sigprocmask(SIG_BLOCK, &all, &old);
	pid_t pid;
	for (;;) {
		int sig = traps_pending();
		if (sig && sig != SIGCHLD) {
			pid = -1;
			errno = EINTR;
			break;
		}
		pid = waitpid(-1, st, WUNTRACED | WNOHANG); // WNOHANG = dont block, 0 means nothing to report yet
		if (pid != 0) break;
		sigsuspend(&old);
	}
	int err = errno;
	sigprocmask(SIG_SETMASK, &old, NULL);
	sigaction(SIGCHLD, &was, NULL);
	errno = err;
	return pid;
}

int bi_wait(char **args) {
	if (!args[1]) { // wait for all of them
		while (any_running()) {
			int st;
			pid_t pid = wait_or_signal(&st);
			if (pid < 0 && errno == EINTR) return 128 + traps_pending(); // a trapped signal (or ctrl-c) ends the wait right away
			if (pid < 0) break;
			update_proc(pid, st);
		}
		jobs_notify();
		return 0;
	}

	int status = 0;
	for (int i = 1; args[i]; i++) {
		struct job *j = NULL;
		if (args[i][0] == '%') {
			j = find_job(args[i]);
			if (!j && isdigit((unsigned char)args[i][1])) { // `wait %1` for a job that finished (& was cleaned up) already
				int id = atoi(args[i] + 1), got = 0;
				for (size_t n = nfinished; n > 0 && nfinished - n < 64 && !got; n--) {
					if (finished[(n - 1) % 64].id == id) { status = finished[(n - 1) % 64].status; got = 1; }
				}
				if (got) continue;
			}
		} else {
			char *end;
			long pid = strtol(args[i], &end, 10);
			if (*end || end == args[i]) { fprintf(stderr, "ksh: wait: %s: not a pid or a valid job spec\n", args[i]); status = 2; continue; }
			for (struct job *k = head; k && !j; k = k->next)
				for (size_t n = 0; n < k->nprocs; n++) if (k->procs[n].pid == pid) j = k;
			if (!j) { // already finished & cleaned up?
				status = 127;
				for (size_t n = 0; n < nfinished && n < 64; n++) {
					size_t at = nfinished > 64 ? (nfinished - 64 + n) % 64 : n;
					if (finished[at].pid == pid) status = finished[at].status;
				}
				if (status == 127) fprintf(stderr, "ksh: wait: pid %ld is not a child of this shell\n", pid);
				continue;
			}
		}
		if (!j) { fprintf(stderr, "ksh: wait: %s: no such job\n", args[i]); status = 127; continue; }
		while (!job_done(j) && !job_stopped(j)) {
			int st;
			pid_t pid = wait_or_signal(&st);
			if (pid < 0 && errno == EINTR) return 128 + traps_pending();
			if (pid < 0) break;
			update_proc(pid, st);
		}
		status = job_stopped(j) ? 128 + SIGTSTP : job_code(j);
		if (job_done(j)) forget(j);
	}
	return status;
}

/*** kill ***/
static int signal_job(struct job *j, int sig) { // the whole group when there is one (job control), else each process of it
	if (job_control && j->grouped) return kill(-j->pgid, sig);
	int rc = 0;
	for (size_t i = 0; i < j->nprocs; i++) if (!j->procs[i].done && kill(j->procs[i].pid, sig) < 0) rc = -1;
	return rc;
}

static const struct { const char *name; int sig; } signals[] = {
	{ "HUP", SIGHUP }, { "INT", SIGINT }, { "QUIT", SIGQUIT }, { "ILL", SIGILL }, { "ABRT", SIGABRT }, { "FPE", SIGFPE },
	{ "KILL", SIGKILL }, { "USR1", SIGUSR1 }, { "SEGV", SIGSEGV }, { "USR2", SIGUSR2 }, { "PIPE", SIGPIPE }, { "ALRM", SIGALRM },
	{ "TERM", SIGTERM }, { "CHLD", SIGCHLD }, { "CONT", SIGCONT }, { "STOP", SIGSTOP }, { "TSTP", SIGTSTP }, { "TTIN", SIGTTIN },
	{ "TTOU", SIGTTOU },
};

const char *signal_name(int sig) {
	for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); i++) if (signals[i].sig == sig) return signals[i].name;
	return NULL;
}

int signal_number(const char *s) { // TERM, SIGTERM or 15. -1 = not a signal
	if (isdigit((unsigned char)s[0])) {
		char *end;
		long n = strtol(s, &end, 10);
		return *end || n < 0 || n > 64 ? -1 : (int)n;
	}
	if (!strncmp(s, "SIG", 3)) s += 3;
	for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); i++) if (!strcmp(signals[i].name, s)) return signals[i].sig;
	return -1;
}

int bi_kill(char **args) {
	int sig = SIGTERM, i = 1;

	if (args[1] && !strcmp(args[1], "-l")) {
		for (size_t k = 0; k < sizeof(signals) / sizeof(signals[0]); k++) printf("%s%c", signals[k].name, k + 1 < sizeof(signals) / sizeof(signals[0]) ? ' ' : '\n');
		return 0;
	}
	if (args[1] && (!strcmp(args[1], "-s") || !strcmp(args[1], "-n"))) {
		if (!args[2]) { fprintf(stderr, "ksh: kill: %s: option requires an argument\n", args[1]); return 2; }
		sig = signal_number(args[2]);
		i = 3;
	} else if (args[1] && args[1][0] == '-' && args[1][1] && strcmp(args[1], "--")) {
		sig = signal_number(args[1] + 1);
		i = 2;
	}
	if (sig < 0) { fprintf(stderr, "ksh: kill: %s: invalid signal specification\n", args[i - 1]); return 1; }
	if (args[i] && !strcmp(args[i], "--")) i++;
	if (!args[i]) { fprintf(stderr, "usage: kill [-s sigspec | -sigspec] pid | %%job ...\n"); return 2; }

	int status = 0;
	for (; args[i]; i++) {
		if (args[i][0] == '%') {
			struct job *j = find_job(args[i]);
			if (!j) { fprintf(stderr, "ksh: kill: %s: no such job\n", args[i]); status = 1; continue; }
			if (signal_job(j, sig) < 0) { fprintf(stderr, "ksh: kill: %s: %s\n", args[i], strerror(errno)); status = 1; }
			else if (job_stopped(j) && (sig == SIGTERM || sig == SIGHUP)) signal_job(j, SIGCONT); // a stopped process only acts on TERM once it runs again
			continue;
		}
		char *end;
		long pid = strtol(args[i], &end, 10);
		if (*end || end == args[i]) { fprintf(stderr, "ksh: kill: %s: arguments must be process or job IDs\n", args[i]); status = 1; continue; }
		if (kill((pid_t)pid, sig) < 0) { fprintf(stderr, "ksh: kill: (%ld) - %s\n", pid, strerror(errno)); status = 1; }
	}
	return status;
}
