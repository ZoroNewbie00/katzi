// used AI for making the test

/*** includes ***/
#include <fnmatch.h>
#include <stdio.h>
#include <string.h>

#include "katsh.h"

/*** the matcher ***/
// part 1: a table of hand picked cases. part 2: the real test, my matcher vs libc's fnmatch(3) on EVERY combination of a bunch of
// patterns & strings. fnmatch is the oracle here: same pattern language, so any difference is a bug in mine
static const struct { const char *pat, *str; int want; } cases[] = {
	{ "*", "", 1 }, { "*", "abc", 1 }, { "a*", "a", 1 }, { "a*b", "aXXb", 1 }, { "a*b", "aXXbc", 0 },
	{ "?", "", 0 }, { "?", "a", 1 }, { "??", "a", 0 }, { "*a*b*", "xaybz", 1 }, { "*?*", "", 0 },
	{ "**", "x", 1 }, { "a**b", "ab", 1 },
	{ "[abc]", "b", 1 }, { "[abc]", "d", 0 }, { "[a-c]", "b", 1 }, { "[!a-c]", "d", 1 }, { "[^a-c]", "b", 0 },
	{ "[]]", "]", 1 }, { "[!]]", "a", 1 }, { "[a-]", "-", 1 }, { "[-a]", "-", 1 },
	{ "[[:digit:]]", "5", 1 }, { "[[:digit:]]", "a", 0 }, { "[[:alpha:][:digit:]]", "7", 1 }, { "[![:upper:]]", "a", 1 },
	{ "\\*", "*", 1 }, { "\\*", "a", 0 }, { "a\\?b", "a?b", 1 }, { "a\\?b", "axb", 0 },
	{ "[", "[", 1 }, { "[a", "[a", 1 }, { "a[b", "a[b", 1 }, { "[]", "[]", 1 },
	{ "*.c", "x.c", 1 }, { "*.c", "x.h", 0 }, { "*.c", ".c", 1 },
	{ "\xc3\xa9?", "\xc3\xa9x", 1 },   // é followed by one char
	{ "?x", "\xc3\xa9x", 1 },          // ? eats the whole 2 byte é, not half of it
	{ "?", "\xc3\xa9", 1 },
};

// quoted wildcards: pq says which pattern chars were quoted
static const struct { const char *pat; unsigned char pq[8]; const char *str; int want; } qcases[] = {
	{ "*", { 1 }, "*", 1 },
	{ "*", { 1 }, "a", 0 },
	{ "a?b", { 0, 1, 0 }, "a?b", 1 },
	{ "a?b", { 0, 1, 0 }, "axb", 0 },
	{ "a*b", { 0, 0, 1 }, "aXb", 1 },     // quoting the b changes nothing, only quoted WILDCARDS lose their power
	{ "[ab]", { 1, 0, 0, 0 }, "[ab]", 1 }, // quoted [ is a literal [
	{ "[ab]", { 1, 0, 0, 0 }, "a", 0 },
	{ "[a]b]", { 0, 0, 1, 0, 0 }, "]b", 0 }, // ...
	{ "\\*", { 1, 1 }, "\\*", 1 },        // a quoted backslash is just a backslash char
	{ "\\*", { 1, 1 }, "*", 0 },
};

static const char *pats[] = {
	"*", "?", "a", "ab", "a*", "*a", "*a*", "a*b", "a?b", "?*", "*?", "a**", "*a*b*c*", "??", "???",
	"[ab]", "[a-c]", "[!a]", "[^a]", "[!a-c]", "[]a]", "[!]a]", "[a-]", "[-a]", "[a-c-]", "[b-a]", "[abc", "[", "a[", "[]",
	"[[:alpha:]]", "[[:digit:]]", "[![:digit:]]", "[[:alpha:][:digit:]]", "[[:space:]]", "[[:upper:]a]", "[[:punct:]]",
	"\\*", "\\?", "a\\b", "\\[a]", "a\\*b", "[\\]]", "[a\\-c]",
	"*.c", "a.*", ".*", "*/*", "a/b", "a?/", "a[/]b",
};

static const char *strs[] = {
	"", "a", "b", "c", "ab", "ba", "abc", "aab", "abab", "aXb", "a?b", "a*b", "ab/", "a/b", "a/", ".", ".a", ".c", "x.c", "a.c", "a.b.c",
	"*", "?", "[", "]", "[a", "[]", "-", "^", "!", "0", "5", "A", "Z", "z", "\\", "\\a", " ", "ab-c", "a-c",
};

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

int main(void) {
	int failed = 0, total = 0;

	for (size_t i = 0; i < COUNT(cases); i++, total++) {
		if (glob_match(cases[i].pat, NULL, cases[i].str) != cases[i].want) {
			printf("FAIL match  '%s' vs '%s' want %d\n", cases[i].pat, cases[i].str, cases[i].want);
			failed++;
		}
	}
	for (size_t i = 0; i < COUNT(qcases); i++, total++) {
		if (glob_match(qcases[i].pat, qcases[i].pq, qcases[i].str) != qcases[i].want) {
			printf("FAIL quoted '%s' vs '%s' want %d\n", qcases[i].pat, qcases[i].str, qcases[i].want);
			failed++;
		}
	}

	for (size_t p = 0; p < COUNT(pats); p++) {
		for (size_t s = 0; s < COUNT(strs); s++, total++) {
			int want = fnmatch(pats[p], strs[s], 0) == 0;
			int got = glob_match(pats[p], NULL, strs[s]);
			if (got != want) {
				printf("FAIL oracle '%s' vs '%s': mine %d, fnmatch %d\n", pats[p], strs[s], got, want);
				failed++;
			}
		}
	}

	printf("glob: %d/%d passed\n", total - failed, total);
	return failed != 0;
}
