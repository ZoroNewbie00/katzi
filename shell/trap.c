/*** includes ***/
#include <ctype.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

#include "katsh.h"

/*** traps ***/
// a signal handler runs in the middle of WHATEVER the shell was doing (maybe half way thru a malloc), so almost nothing is
// safe in there. ours only jot down "signal N came in". the actual action runs later from checkpoint(), between commands
#define NSIGS 65

static char *actions[NSIGS];   // NULL = default, "" = ignore it, else shell code. [0] is EXIT
static char *inherited[NSIGS]; // a subshell's copy of its parents' traps, only so `$(trap)` can still list them
static char born_ignored[NSIGS];
static volatile sig_atomic_t pending[NSIGS];
static volatile sig_atomic_t any_pending, got_int;
static int running; // inside a trap action rn, they dont nest
int trap_status = -1;

void trap_note(int sig) {
	if (sig <= 0 || sig >= NSIGS || !actions[sig] || !*actions[sig]) return;
	pending[sig] = 1;
	any_pending = 1;
}

static void on_trap(int sig) {
	if (sig > 0 && sig < NSIGS) { pending[sig] = 1; any_pending = 1; }
}

void interrupt_note(void) {
	got_int = 1;
	trap_note(SIGINT);
}

void on_interrupt(int sig) {
	(void)sig;
	got_int = 1;
}

void interrupt_clear(void) {
	got_int = 0;
}

int traps_pending(void) { // for `wait` & `read`, which have to give up when smth comes in
	if (got_int) return SIGINT;
	if (any_pending)
		for (int i = 1; i < NSIGS; i++) if (pending[i]) return i;
	return 0;
}

static void set_handler(int sig, void (*fn)(int)) {
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = fn; // no SA_RESTART: a blocked read() or waitpid() should wake up
	sigemptyset(&sa.sa_mask);
	sigaction(sig, &sa, NULL);
}

static void reset_handler(int sig) { // what the shell does with a signal when nobody trapped it
	if (interactive && !in_subshell) {
		if (sig == SIGINT) { set_handler(sig, on_interrupt); return; }
		if (sig == SIGQUIT || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU) { set_handler(sig, SIG_IGN); return; }
	}
	set_handler(sig, SIG_DFL);
}

void traps_init(void) {
	for (int i = 1; i < NSIGS; i++) {
		struct sigaction sa;
		if (sigaction(i, NULL, &sa) == 0 && sa.sa_handler == SIG_IGN) born_ignored[i] = 1; // like under nohup
	}
}

static void forget_inherited(void) {
	for (int i = 0; i < NSIGS; i++) { ksh_free(inherited[i]); inherited[i] = NULL; }
}

static void set_trap(int sig, const char *action) { // action NULL = back to default
	if (sig == SIGKILL || sig == SIGSTOP) return; // the kernel wont let anyone catch these
	if (sig && born_ignored[sig] && !interactive) return; // POSIX: whoever started us wanted it ignored, stays that way
	forget_inherited();
	ksh_free(actions[sig]);
	actions[sig] = action ? ksh_strdup(action) : NULL;

	if (sig == 0 || sig == SIGCHLD) return; // EXIT isnt a signal, & SIGCHLD's handler belongs to jobs.c
	pending[sig] = 0;
	if (!action) reset_handler(sig);
	else set_handler(sig, *action ? on_trap : SIG_IGN);
}

static void run_action(const char *action) {
	char *copy = ksh_strdup(action); // the action is allowed to change its own trap
	int saved = last_status, outer = trap_status;
	Flow was = flow;
	int count = flow_count;
	flow = FLOW_NONE;
	trap_status = saved;
	running++;

	run_string(copy);

	running--;
	trap_status = outer;
	if (flow == FLOW_NONE) { // the action didnt exit or return, so carry on like it never happened
		last_status = saved;
		flow = was;
		flow_count = count;
	}
	ksh_free(copy);
}

void traps_run(void) {
	if (!any_pending || running) return;
	any_pending = 0;
	for (int i = 1; i < NSIGS; i++) {
		if (!pending[i]) continue;
		pending[i] = 0;
		if (actions[i] && *actions[i]) run_action(actions[i]);
	}
}

void traps_exit(void) { // runs once, as the shell (or a subshell) leaves
	if (!actions[0]) return;
	char *a = actions[0];
	actions[0] = NULL; // so an `exit` inside it cant run it again
	flow = FLOW_NONE;
	run_action(a);
	ksh_free(a);
}

void traps_subshell(void) {
	forget_inherited();
	any_pending = 0;
	for (int i = 0; i < NSIGS; i++) {
		pending[i] = 0;
		if (!actions[i] || !*actions[i]) continue; // ignored ones stay ignored
		if (i && i != SIGCHLD) {
			struct sigaction cur;
			if (sigaction(i, NULL, &cur) == 0 && cur.sa_handler != SIG_IGN) set_handler(i, SIG_DFL);
		}
		inherited[i] = actions[i];
		actions[i] = NULL;
	}
}

void traps_child(void) {
	for (int i = 1; i < NSIGS; i++)
		if ((actions[i] && !*actions[i]) || born_ignored[i]) set_handler(i, SIG_IGN);
}

void checkpoint(void) {
	if (jobs_changed()) jobs_reap(); // no zombies piling up while a long loop runs
	if (got_int) {
		int trapped = actions[SIGINT] != NULL;
		got_int = 0;
		if (!trapped && flow == FLOW_NONE) { // ctrl-c while the shell itself was busy: drop the whole line
			last_status = 130;
			flow = FLOW_INTR;
		}
	}
	traps_run();
}

/*** the builtin ***/
static int condition(const char *s) { // EXIT, 0, INT, SIGINT, 2 ...  -1 = no such thing
	if (strcmp(s, "EXIT") == 0) return 0;
	int n = signal_number(s);
	return n < NSIGS ? n : -1;
}

static void list_traps(void) {
	for (int i = 0; i < NSIGS; i++) {
		const char *a = actions[i] ? actions[i] : inherited[i];
		if (!a) continue;
		fputs("trap -- '", stdout);
		for (; *a; a++) {
			if (*a == '\'') fputs("'\\''", stdout);
			else putchar(*a);
		}
		const char *name = i ? signal_name(i) : "EXIT";
		if (name) printf("' %s\n", name);
		else printf("' %d\n", i);
	}
}

int bi_trap(char **args) { // trap 'cmds' SIG..  |  trap - SIG..  |  trap '' SIG..  |  trap
	int i = 1;
	if (args[i] && strcmp(args[i], "-p") == 0) i++;
	if (args[i] && strcmp(args[i], "--") == 0) i++;
	if (!args[i]) {
		list_traps();
		return 0;
	}

	const char *action = args[i];
	if (strcmp(action, "-") == 0) { action = NULL; i++; }
	else if (isdigit((unsigned char)action[0]) || !args[i + 1]) action = NULL; // `trap 2 15` & `trap INT` both mean reset
	else i++;

	int status = 0;
	for (; args[i]; i++) {
		int sig = condition(args[i]);
		if (sig < 0) {
			fprintf(stderr, "ksh: trap: %s: invalid signal specification\n", args[i]);
			status = 1;
			continue;
		}
		set_trap(sig, action);
	}
	return status;
}
