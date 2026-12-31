/*** includes ***/
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "katsh.h"

/*** history ***/
// the lines u typed, oldest first. lives in memory while the shell runs & in a file (HISTFILE, ~/.ksh_history if its not set)
// so the next shell has it too. one physical line per entry, a multi line command is just several entries
// in the file a backslash is written as \\ & a newline as \n, so an entry can never break the format
#define HIST_DEFAULT 1000

static char **entries;
static size_t count, cap, max_entries = HIST_DEFAULT;
static char *file_path; // NULL = nothing gets saved

static char *encode(const char *s) {
	char *out = ksh_malloc(strlen(s) * 2 + 1), *o = out;
	for (; *s; s++) {
		if (*s == '\\') { *o++ = '\\'; *o++ = '\\'; }
		else if (*s == '\n') { *o++ = '\\'; *o++ = 'n'; }
		else *o++ = *s;
	}
	*o = '\0';
	return out;
}

static char *decode(const char *s) {
	char *out = ksh_malloc(strlen(s) + 1), *o = out;
	for (; *s; s++) {
		if (*s == '\\' && s[1] == 'n') { *o++ = '\n'; s++; }
		else if (*s == '\\' && s[1] == '\\') { *o++ = '\\'; s++; }
		else *o++ = *s;
	}
	*o = '\0';
	return out;
}

static void push(char *line) { // takes ownership. drops the oldest when theres no room left
	if (count == max_entries && count > 0) {
		ksh_free(entries[0]);
		memmove(entries, entries + 1, (count - 1) * sizeof(char *));
		count--;
	}
	if (count == cap) {
		cap = cap ? cap * 2 : 64;
		entries = ksh_realloc(entries, cap * sizeof(char *));
	}
	entries[count++] = line;
}

static void rewrite_file(void) { // writes the entries we kept back out, thru a temp file so a crash cant leave half a history
	if (!file_path) return;
	size_t pl = strlen(file_path);
	char *tmp = ksh_malloc(pl + 5);
	memcpy(tmp, file_path, pl);
	memcpy(tmp + pl, ".tmp", 5);

	FILE *f = fopen(tmp, "we");
	if (f) {
		for (size_t i = 0; i < count; i++) {
			char *e = encode(entries[i]);
			fprintf(f, "%s\n", e);
			ksh_free(e);
		}
		if (fclose(f) == 0) rename(tmp, file_path);
		else unlink(tmp);
	}
	ksh_free(tmp);
}

void hist_init(void) {
	for (size_t i = 0; i < count; i++) ksh_free(entries[i]);
	count = 0;
	ksh_free(file_path);
	file_path = NULL;
	max_entries = HIST_DEFAULT;

	const char *hs = var_get("HISTSIZE");
	if (hs && atoi(hs) > 0) max_entries = (size_t)atoi(hs);

	const char *hf = var_get("HISTFILE"), *home = var_get("HOME");
	if (hf && *hf) file_path = ksh_strdup(hf);
	else if (home && *home) {
		size_t hl = strlen(home);
		file_path = ksh_malloc(hl + 16);
		memcpy(file_path, home, hl);
		memcpy(file_path + hl, "/.ksh_history", 14);
	}
	if (!file_path) return;

	FILE *f = fopen(file_path, "re");
	if (!f) return;
	char *line = NULL;
	size_t linecap = 0, loaded = 0;
	ssize_t len;
	while ((len = getline(&line, &linecap, f)) != -1) {
		if (len > 0 && line[len - 1] == '\n') line[--len] = '\0';
		if (len == 0) continue;
		push(decode(line));
		loaded++;
	}
	free(line);
	fclose(f);
	if (loaded > max_entries * 2) rewrite_file(); // the file only grows while shells run, trimming it now & then
}

void hist_add(const char *line) {
	const char *p = line;
	while (*p == ' ' || *p == '\t') p++;
	if (!*p) return; // blank
	if (count && strcmp(entries[count - 1], line) == 0) return; // same as the last one

	push(ksh_strdup(line));
	if (!file_path) return;
	int fd = open(file_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600); // 0600 = only me, its got everything i typed
	if (fd < 0) return;
	char *e = encode(line);
	size_t n = strlen(e);
	e = ksh_realloc(e, n + 2);
	e[n] = '\n';
	if (write(fd, e, n + 1) < 0) {} // nothing to do if it fails, the history just wont be saved
	ksh_free(e);
	close(fd);
}

void hist_drop_last(void) { // only from memory, the file keeps it
	if (count) ksh_free(entries[--count]);
}

size_t hist_count(void) {
	return count;
}

const char *hist_get(size_t i) {
	return i < count ? entries[i] : NULL;
}

// looks for needle inside the entries, starting at index start & walking dir (-1 older, +1 newer). 1 = found, *found = where
int hist_find(const char *needle, size_t start, int dir, size_t *found) {
	if (count == 0 || start >= count) return 0;
	for (long i = (long)start; i >= 0 && i < (long)count; i += dir) {
		if (strstr(entries[i], needle)) {
			*found = (size_t)i;
			return 1;
		}
	}
	return 0;
}

void hist_clear(void) {
	for (size_t i = 0; i < count; i++) ksh_free(entries[i]);
	count = 0;
	if (file_path) {
		FILE *f = fopen(file_path, "we"); // truncating the file too
		if (f) fclose(f);
	}
}

int bi_history(char **args) {
	size_t from = 0;

	if (args[1] && strcmp(args[1], "-c") == 0) {
		hist_clear();
		return 0;
	}
	if (args[1]) {
		char *end;
		long n = strtol(args[1], &end, 10);
		if (*args[1] == '\0' || *end != '\0' || n < 0) {
			fprintf(stderr, "ksh: history: %s: numeric argument required\n", args[1]);
			return 2;
		}
		if ((size_t)n < count) from = count - (size_t)n; // history 10 = just the last 10
	}
	for (size_t i = from; i < count; i++) printf("%5zu  %s\n", i + 1, entries[i]);
	return 0;
}
