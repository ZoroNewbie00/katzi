/*** includes ***/
#include <string.h>

#include "katsh.h"

/*** quote removal ***/
// the lexer kept every quote char in the word, so `echo "a  b"` still has the quotes in it
// this is the LAST expansion step in POSIX, & right now its the only one we have (variables, globs etc come in S7)
// rules: '...' is fully literal. "..." is literal too except \ only escapes $ ` " \ & newline (any other \ stays as is)
// outside quotes, a backslash just means "take the next char literally"
char *unquote(const char *w) {
	char *out = ksh_malloc(strlen(w) + 1), *o = out; // result is never longer than the input
	int st = 0; // 0 - normal, 1 - inside '...', 2 - inside "..."

	for (const char *s = w; *s; s++) {
		if (st == 1) {
			if (*s == '\'') st = 0;
			else *o++ = *s;
		} else if (st == 2) {
			if (*s == '"') st = 0;
			else if (*s == '\\' && s[1] && strchr("$`\"\\\n", s[1])) { // the s[1] check cuz strchr would match the '\0' too
				s++;
				if (*s != '\n') *o++ = *s; // backslash-newline inside "" disappears completely
			} else *o++ = *s;
		} else {
			if (*s == '\'') st = 1;
			else if (*s == '"') st = 2;
			else if (*s == '\\' && s[1]) { s++; *o++ = *s; }
			else *o++ = *s;
		}
	}
	*o = '\0';
	return out;
}
