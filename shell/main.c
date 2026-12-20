/*** includes ***/
#include <limits.h> // PATH_MAX
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "katsh.h"

/*** defines ***/
#define KSH_RL_BUFSIZE 1024 // starting size for a line, doubles if u type a whole essay xD
#define PS1 "\x1b[38;2;99;102;241m~ \x1b[39m" // indigo ~, then 39 = back to the default color
#define PS2 "> " // show when a command isnt finished yet

extern char **environ;

/*** data ***/
int interactive;    // input - human typing or coming from a pipe/file
int last_status;    // exit status of the last cmd, 0 = all good, anything else = smth went wrong
int should_exit;    // exit builtin flips this so the loop can wrap up cleanly
int shell_pid;      // $$
int bg_pid;         // $!
static int show_ast; // `./ksh --ast` prints the tree of every command to stderr before running it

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

static char *prompt_and_read(const char *prompt) { // PS1 for a fresh command, PS2 ("> ") when the previous line wasnt finished
	if (interactive) {
		fputs(prompt, stdout);
		fflush(stdout); // no '\n' in the prompt, so flushing it manually to make sure it shows up
	}
	return ksh_read_line();
}

enum { RC_EOF, RC_OK, RC_SYNTAX };

// grabbing lines until they add up to ONE complete command. an open quote, a trailing \ or a dangling | && || means
// "not done yet", so we ask for another line & glue it on (with the newline), then lex + parse the whole thing again
static int read_command(Node **tree) {
	char *text = prompt_and_read(PS1);
	if (!text) return RC_EOF;

	for (;;) {
		TokenList tl;
		ParseStatus ps = PARSE_OK;
		*tree = NULL;

		LexStatus ls = lex(text, &tl);
		if (ls == LEX_OK) {
			ps = parse(&tl, tree);
			toklist_free(&tl);
		}

		if (ls == LEX_OK && ps == PARSE_OK) { ksh_free(text); return RC_OK; } // *tree is NULL for a blank line, thats fine
		if (ls == LEX_OK && ps == PARSE_ERROR) { ksh_free(text); return RC_SYNTAX; } // parser already printed the complaint

		char *more = prompt_and_read(PS2); // incomplete, needs more
		if (!more) {
			fprintf(stderr, "ksh: syntax error: unexpected end of input\n");
			if (interactive) clearerr(stdin); // Ctrl-D sets a sticky EOF flag on stdin, clearing it or the next read_line would think input is over
			ksh_free(text);
			return RC_SYNTAX;
		}

		size_t a = strlen(text), b = strlen(more);
		text = ksh_realloc(text, a + b + 2);
		text[a] = '\n';
		memcpy(text + a + 1, more, b + 1); // +1 copies the '\0' too
		ksh_free(more);
	}
}

static void ksh_loop(void) { // the whole shell in one loop: prompt -> read -> lex -> parse -> run -> repeat
	while (!should_exit) {
		Node *tree;
		int r = read_command(&tree);

		if (r == RC_EOF) { // Ctrl-D, we out
			if (interactive)
				putchar('\n');
			break;
		}
		if (r == RC_SYNTAX) {
			last_status = 2; // 2 = syntax error, same as dash
			if (!interactive) should_exit = 1; // POSIX: a script with a syntax error stops, only a human gets to try again
			continue;
		}
		if (!tree) continue; // blank line, keeping the old status

		if (show_ast) {
			ast_print(stderr, tree);
			fputc('\n', stderr);
		}
		exec_node(tree);
		ast_free(tree);
	}
}

/*** init ***/
int main(int argc, char **argv) {
	for (int i = 1; i < argc; i++)
		if (strcmp(argv[i], "--ast") == 0) show_ast = 1;

	interactive = isatty(STDIN_FILENO); // isatty - is stdin an actual terminal?
	shell_pid = getpid(); // saving it once, $$ in a subshell is still the MAIN shell's pid
	vars_init(environ); // the env we were started with becomes our exported variables
	params_init(argv[0]); // $0
	if (!var_get("PWD")) { // some launchers dont set it
		char cwd[PATH_MAX];
		if (getcwd(cwd, sizeof(cwd))) var_set("PWD", cwd, 1);
	}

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
