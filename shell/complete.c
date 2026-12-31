/*** includes ***/
#include <ctype.h>
#include <dirent.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "katsh.h"

/*** tab completion ***/
// given the line & where the cursor is, works out what the word under the cursor could turn into
// 3 kinds: a command name (PATH + builtins) when its the first word of a command, a $variable, or a path for everything else
// every candidate comes with its full replacement for the word (escaped so it can be pasted into the line as is)

static int is_op(char c) {
	return c == '|' || c == '&' || c == ';' || c == '(' || c == ')' || c == '<' || c == '>';
}

// walks the line up to pos tracking quotes, to find where the word under the cursor starts & whether its a command position
static void scan(const char *line, size_t pos, size_t *start, char *quote, int *cmd_pos, char *cmdname, size_t cmdsz) {
	int expect_cmd = 1, after_redir = 0, in_word = 0, word_is_cmd = 0;
	char q = 0;
	size_t wstart = 0;
	cmdname[0] = '\0';

	for (size_t i = 0; i < pos; i++) {
		char c = line[i];
		if (q) {
			if (q == '"' && c == '\\' && i + 1 < pos) i++;
			else if (c == q) q = 0;
			continue;
		}
		if (c == '\\' && i + 1 <= pos) { // the escaped char is part of the word, even a space
			if (!in_word) { in_word = 1; wstart = i; word_is_cmd = expect_cmd && !after_redir; }
			if (i + 1 < pos) i++;
			continue;
		}
		if (c == '\'' || c == '"') {
			if (!in_word) { in_word = 1; wstart = i; word_is_cmd = expect_cmd && !after_redir; }
			q = c;
			continue;
		}
		if (isspace((unsigned char)c) || is_op(c)) {
			if (in_word) { // that word is over. if it was the command name we remember it (cd gets directories only)
				if (word_is_cmd) {
					size_t n = i - wstart < cmdsz - 1 ? i - wstart : cmdsz - 1;
					memcpy(cmdname, line + wstart, n);
					cmdname[n] = '\0';
					expect_cmd = 0;
				}
				after_redir = 0;
				in_word = 0;
			}
			if (c == '|' || c == '&' || c == ';' || c == '(') { expect_cmd = 1; cmdname[0] = '\0'; after_redir = 0; }
			else if (c == '<' || c == '>') after_redir = 1;
			continue;
		}
		if (!in_word) { in_word = 1; wstart = i; word_is_cmd = expect_cmd && !after_redir; }
	}

	if (!in_word) { wstart = pos; word_is_cmd = expect_cmd && !after_redir; }
	*start = wstart;
	*quote = q;
	*cmd_pos = word_is_cmd;
}

static char *unquote_prefix(const char *s, size_t n) { // quote removal on half a word: what the user MEANS so far
	char *out = ksh_malloc(n + 1), *o = out;
	char q = 0;
	for (size_t i = 0; i < n; i++) {
		char c = s[i];
		if (q == '\'') { if (c == '\'') q = 0; else *o++ = c; }
		else if (q == '"') {
			if (c == '"') q = 0;
			else if (c == '\\' && i + 1 < n && strchr("$`\"\\", s[i + 1])) *o++ = s[++i];
			else *o++ = c;
		} else {
			if (c == '\'' || c == '"') q = c;
			else if (c == '\\' && i + 1 < n) *o++ = s[++i];
			else if (c != '\\') *o++ = c;
		}
	}
	*o = '\0';
	return out;
}

static char *escape(const char *s, char quote, int keep_tilde) { // puts a name back into the shape it needs inside the word
	size_t n = strlen(s);
	char *out = ksh_malloc(n * 4 + 8), *o = out;
	if (quote) *o++ = quote; // the replacement covers the whole word, so the quote that opened it has to come back
	for (size_t i = 0; i < n; i++) {
		char c = s[i];
		if (quote == '\'') {
			if (c == '\'') { memcpy(o, "'\\''", 4); o += 4; } else *o++ = c;
		} else if (quote == '"') {
			if (strchr("\"\\$`", c)) *o++ = '\\';
			*o++ = c;
		} else {
			if (strchr(" \t\n\\'\"`$&;|<>()*?[]#{}!", c) || (c == '~' && i == 0 && !keep_tilde)) *o++ = '\\';
			*o++ = c;
		}
	}
	*o = '\0';
	return out;
}

static int cmp(const void *a, const void *b) {
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static int cmp_marked(const void *a, const void *b) { // the entries start with a d/f marker, sorting on the name after it
	return strcmp(*(char *const *)a + 1, *(char *const *)b + 1);
}

static void add_match(Completion *c, char *repl, char *show) {
	strlist_add(&c->repl, repl);
	strlist_add(&c->show, show);
}

/*** the 3 kinds ***/
static void complete_vars(Completion *c, const char *plain, int braced) {
	const char *prefix = plain + (braced ? 2 : 1);
	size_t n;
	const Var **all = vars_sorted(&n);
	for (size_t i = 0; i < n; i++) {
		if (strncmp(all[i]->name, prefix, strlen(prefix)) != 0) continue;
		size_t nl = strlen(all[i]->name);
		char *r = ksh_malloc(nl + 5);
		snprintf(r, nl + 5, "%s%s", braced ? "${" : "$", all[i]->name);
		if (braced) strcat(r, "}");
		if (c->quote) { // inside "" the quote has to be in front again
			char *q = ksh_malloc(strlen(r) + 2);
			q[0] = c->quote;
			strcpy(q + 1, r);
			ksh_free(r);
			r = q;
		}
		add_match(c, r, ksh_strdup(all[i]->name));
	}
	free(all);
	c->kind = 2;
}

static int is_exec_file(const char *path) {
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

static void complete_commands(Completion *c, const char *prefix) {
	StrList names = { NULL, 0, 0 };
	size_t pl = strlen(prefix);

	for (size_t i = 0; builtin_name_at(i); i++)
		if (strncmp(builtin_name_at(i), prefix, pl) == 0) strlist_add(&names, ksh_strdup(builtin_name_at(i)));

	const char *path = var_get("PATH");
	if (!path) path = "/usr/bin:/bin";
	char *copy = ksh_strdup(path);
	for (char *dir = copy, *next; dir; dir = next) {
		next = strchr(dir, ':');
		if (next) *next++ = '\0';
		DIR *d = opendir(*dir ? dir : ".");
		if (!d) continue;
		struct dirent *e;
		while ((e = readdir(d)) != NULL) {
			if (strncmp(e->d_name, prefix, pl) != 0 || e->d_name[0] == '.') continue;
			size_t dl = strlen(dir), nl = strlen(e->d_name);
			char *full = ksh_malloc(dl + nl + 2);
			snprintf(full, dl + nl + 2, "%s/%s", *dir ? dir : ".", e->d_name);
			if (is_exec_file(full)) strlist_add(&names, ksh_strdup(e->d_name));
			ksh_free(full);
		}
		closedir(d);
	}
	ksh_free(copy);

	if (names.n) qsort(names.v, names.n, sizeof(char *), cmp);
	for (size_t i = 0; i < names.n; i++) {
		if (i && strcmp(names.v[i], names.v[i - 1]) == 0) continue; // same name in 2 PATH dirs
		add_match(c, escape(names.v[i], 0, 0), ksh_strdup(names.v[i]));
	}
	strlist_free(&names);
	c->kind = 1;
}

static void complete_paths(Completion *c, const char *plain, const char *raw_word, const char *cmdname, int cmd_pos) {
	const char *slash = strrchr(plain, '/');
	size_t dl = slash ? (size_t)(slash - plain) + 1 : 0;
	char *dirpart = ksh_strndup(plain, dl);
	const char *base = plain + dl;
	int tilde = raw_word[0] == '~';
	int dirs_only = !strcmp(cmdname, "cd") || !strcmp(cmdname, "pushd");

	if (!slash && plain[0] == '~' && plain[1] == '\0') { // a bare ~ becomes ~/
		add_match(c, ksh_strdup("~/"), ksh_strdup("~/"));
		ksh_free(dirpart);
		return;
	}
	if (!slash && plain[0] == '~') { ksh_free(dirpart); return; } // ~user<tab> isnt supported

	char *lookup;
	if (dirpart[0] == '~') { // ~/x or ~user/x: the real dir for listing, the ~ stays in what we put back
		const char *rest = strchr(dirpart, '/');
		char *user = ksh_strndup(dirpart + 1, (size_t)(rest - dirpart - 1));
		const char *home = NULL;
		struct passwd *pw = NULL;
		if (!*user) home = var_get("HOME");
		else if ((pw = getpwnam(user)) != NULL) home = pw->pw_dir;
		ksh_free(user);
		if (!home) { ksh_free(dirpart); return; }
		size_t hl = strlen(home), rl = strlen(rest);
		lookup = ksh_malloc(hl + rl + 1);
		memcpy(lookup, home, hl);
		memcpy(lookup + hl, rest, rl + 1);
	} else lookup = ksh_strdup(dl ? dirpart : ".");

	DIR *d = opendir(lookup);
	if (d) {
		StrList names = { NULL, 0, 0 };
		struct dirent *e;
		size_t bl = strlen(base);
		while ((e = readdir(d)) != NULL) {
			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
			if (e->d_name[0] == '.' && base[0] != '.') continue; // dotfiles only when asked for with a dot
			if (strncmp(e->d_name, base, bl) != 0) continue;
			size_t ll = strlen(lookup), nl = strlen(e->d_name);
			char *full = ksh_malloc(ll + nl + 2);
			snprintf(full, ll + nl + 2, "%s/%s", lookup, e->d_name);
			struct stat st;
			int isdir = stat(full, &st) == 0 && S_ISDIR(st.st_mode);
			int ok = !dirs_only || isdir;
			if (ok && cmd_pos && !isdir) ok = is_exec_file(full); // ./foo<tab> only offers things u can run
			ksh_free(full);
			if (!ok) continue;
			char *mark = ksh_malloc(nl + 2); // the name, with a / on directories. the first char says which
			mark[0] = isdir ? 'd' : 'f';
			memcpy(mark + 1, e->d_name, nl + 1);
			strlist_add(&names, mark);
		}
		closedir(d);

		if (names.n) qsort(names.v, names.n, sizeof(char *), cmp_marked);
		for (size_t i = 0; i < names.n; i++) {
			int isdir = names.v[i][0] == 'd';
			const char *name = names.v[i] + 1;
			size_t nl = strlen(name);
			char *full = ksh_malloc(dl + nl + 2);
			memcpy(full, dirpart, dl);
			memcpy(full + dl, name, nl);
			full[dl + nl] = isdir ? '/' : '\0';
			full[dl + nl + (isdir ? 1 : 0)] = '\0';

			char *shown = ksh_malloc(nl + 2);
			snprintf(shown, nl + 2, "%s%s", name, isdir ? "/" : "");
			add_match(c, escape(full, c->quote, tilde), shown);
			ksh_free(full);
		}
		strlist_free(&names);
	}
	ksh_free(lookup);
	ksh_free(dirpart);
}

int complete_line(const char *line, size_t pos, Completion *c) {
	memset(c, 0, sizeof(*c));
	char cmdname[64];
	int cmd_pos;
	scan(line, pos, &c->start, &c->quote, &cmd_pos, cmdname, sizeof(cmdname));

	char *plain = unquote_prefix(line + c->start, pos - c->start);
	int single = c->quote == '\'';

	if (plain[0] == '$' && !single && !strchr(plain, '/')) {
		int braced = plain[1] == '{';
		const char *name = plain + (braced ? 2 : 1);
		size_t i = 0;
		while (name[i] && (isalnum((unsigned char)name[i]) || name[i] == '_')) i++;
		if (!name[i]) complete_vars(c, plain, braced);
	} else if (cmd_pos && !plain[0]) {
		// an empty command word: not listing every program on the machine
	} else if (cmd_pos && !strchr(plain, '/') && plain[0] != '~' && plain[0] != '.') {
		complete_commands(c, plain);
	} else {
		complete_paths(c, plain, line + c->start, cmdname, cmd_pos);
	}

	ksh_free(plain);
	return (int)c->repl.n;
}

void completion_free(Completion *c) {
	strlist_free(&c->repl);
	strlist_free(&c->show);
}

size_t completion_common(const Completion *c) { // how many leading chars ALL the replacements share
	if (c->repl.n == 0) return 0;
	size_t n = strlen(c->repl.v[0]);
	for (size_t i = 1; i < c->repl.n; i++) {
		size_t k = 0;
		while (k < n && c->repl.v[i][k] == c->repl.v[0][k]) k++;
		n = k;
	}
	size_t slashes = 0; // cutting in the middle of an escape (`a\ b` vs `a\$b` share `a\`) would leave a dangling backslash
	while (n > slashes && c->repl.v[0][n - 1 - slashes] == '\\') slashes++;
	if (slashes % 2) n--;
	return n;
}
