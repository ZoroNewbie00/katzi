#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "katsh.h"

int interactive, last_status, should_exit, shell_pid, bg_pid, cmdsub_seen, cmdsub_status;

static int failed, total;

static void check(const char *what, int ok) {
	total++;
	if (!ok) { printf("FAIL history: %s\n", what); failed++; }
}

static char *slurp(const char *path) {
	FILE *f = fopen(path, "r");
	if (!f) return ksh_strdup("");
	char *buf = ksh_malloc(8192);
	size_t n = fread(buf, 1, 8191, f);
	buf[n] = '\0';
	fclose(f);
	return buf;
}

int main(void) {
	char tmpl[] = "/tmp/katsh-hist-XXXXXX";
	if (!mkdtemp(tmpl)) return 1;
	char file[128];
	snprintf(file, sizeof(file), "%s/h", tmpl);

	vars_init(NULL);
	var_set("HISTFILE", file, 0);
	var_set("HISTSIZE", "5", 0);
	hist_init();
	check("starts empty", hist_count() == 0);

	hist_add("echo one");
	hist_add("echo two");
	hist_add("echo two"); // repeat of the last
	hist_add("");
	hist_add("   \t ");
	hist_add("echo one"); // repeat, but not of the LAST one, so it counts
	check("blanks and repeats skipped", hist_count() == 3);
	check("order is oldest first", !strcmp(hist_get(0), "echo one") && !strcmp(hist_get(1), "echo two") && !strcmp(hist_get(2), "echo one"));
	check("out of range", hist_get(3) == NULL);

	char *f = slurp(file);
	check("saved right away", !strcmp(f, "echo one\necho two\necho one\n"));
	free(f);

	// loading it again
	hist_init();
	check("reloaded", hist_count() == 3 && !strcmp(hist_get(1), "echo two"));

	// backslashes & the escaping
	hist_add("echo a\\b \\n");
	check("backslashes survive a reload", (hist_init(), !strcmp(hist_get(hist_count() - 1), "echo a\\b \\n")));
	f = slurp(file);
	check("backslashes are doubled in the file", strstr(f, "echo a\\\\b \\\\n\n") != NULL);
	free(f);

	// HISTSIZE = 5 drops the oldest
	hist_add("e5");
	hist_add("e6");
	hist_add("e7");
	check("size limit", hist_count() == 5 && !strcmp(hist_get(0), "echo one") && !strcmp(hist_get(1), "echo a\\b \\n"));
	check("newest kept", !strcmp(hist_get(4), "e7"));

	// searching
	size_t at;
	check("find newest match", hist_find("e", hist_count() - 1, -1, &at) && at == 4);
	check("find older", hist_find("e", at - 1, -1, &at) && at == 3);
	check("find substring", hist_find("a\\b", hist_count() - 1, -1, &at) && at == 1);
	check("no match", !hist_find("zzz", hist_count() - 1, -1, &at));
	check("forward", hist_find("e6", 0, 1, &at) && at == 3);

	hist_clear();
	check("clear", hist_count() == 0);
	f = slurp(file);
	check("clear empties the file", !*f);
	free(f);

	// a big file gets trimmed on load (more than 2x the size)
	FILE *fp = fopen(file, "w");
	for (int i = 0; i < 40; i++) fprintf(fp, "line %d\n", i);
	fclose(fp);
	hist_init();
	check("only the last 5 are kept", hist_count() == 5 && !strcmp(hist_get(0), "line 35"));
	f = slurp(file);
	check("file was trimmed", !strncmp(f, "line 35\n", 8));
	free(f);

	// no HISTFILE & no HOME: nothing is saved but nothing breaks
	var_unset("HISTFILE");
	var_unset("HOME");
	hist_init();
	hist_add("x");
	check("works without a file", hist_count() == 1);

	char cmd[160];
	snprintf(cmd, sizeof(cmd), "rm -rf %s", tmpl);
	if (system(cmd)) {}
	printf("history: %d/%d passed\n", total - failed, total);
	return failed != 0;
}
