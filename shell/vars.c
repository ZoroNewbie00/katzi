/*** includes ***/
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "katsh.h"

/*** the variable table ***/
// a hash table: hash(name) picks a bucket, & each bucket is a linked list of the vars that landed there
// lookups jump straight to the right bucket instead of walking every var. 128 buckets is plenty for a shell
#define NBUCKETS 128

static Var *table[NBUCKETS];

struct options opt; // lives here cuz variables & expansion both look at it
int cur_line;
struct getopts_pos getopts_pos = { 1, 0 };

static unsigned hash(const char *s) { // FNV-1a, tiny & spreads names out nicely
	unsigned h = 2166136261u;
	for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
	return h;
}

int var_valid_name(const char *s, size_t len) { // letters, digits & _ but cant start with a digit
	if (len == 0 || (!isalpha((unsigned char)s[0]) && s[0] != '_')) // cast cuz ctype fns acts weird on negative chars
		return 0;
	for (size_t i = 1; i < len; i++)
		if (!isalnum((unsigned char)s[i]) && s[i] != '_')
			return 0;
	return 1;
}

static Var *find(const char *name) {
	for (Var *v = table[hash(name) % NBUCKETS]; v; v = v->next)
		if (strcmp(v->name, name) == 0) return v;
	return NULL;
}

static Var *create(const char *name) { // new empty var, sticking it at the front of its bucket
	Var *v = ksh_malloc(sizeof(*v));
	unsigned b = hash(name) % NBUCKETS;
	v->name = ksh_strdup(name);
	v->value = NULL;
	v->exported = v->readonly = 0;
	v->next = table[b];
	table[b] = v;
	return v;
}

const Var *var_find(const char *name) {
	return find(name);
}

const char *var_get(const char *name) {
	Var *v = find(name);
	if (v) return v->value; // declared-but-unset (export X with no value) also gives NULL
	if (strcmp(name, "LINENO") == 0) { // not really stored, worked out when asked. assigning to it takes over
		static char buf[16];
		snprintf(buf, sizeof(buf), "%d", cur_line);
		return buf;
	}
	return NULL;
}

int var_set(const char *name, const char *value, int export_flag) {
	Var *v = find(name);
	if (v && v->readonly) return -1;
	if (!v) v = create(name);
	if (strcmp(name, "PATH") == 0) cmdpath_forget(); // the remembered spots might be wrong now

	char *copy = ksh_strdup(value); // copying first, value might be pointing into the old one
	ksh_free(v->value);
	v->value = copy;
	if (export_flag >= 0) v->exported = export_flag;
	if (opt.a) v->exported = 1; // set -a: everything u assign gets exported
	if (strcmp(name, "OPTIND") == 0) { // `OPTIND=1` = start parsing over
		int n = atoi(copy);
		getopts_pos.ind = n > 0 ? n : 1;
		getopts_pos.off = 0;
	}
	return 0;
}

int var_unset(const char *name) {
	if (strcmp(name, "PATH") == 0) cmdpath_forget();
	unsigned b = hash(name) % NBUCKETS;
	for (Var **p = &table[b]; *p; p = &(*p)->next) {
		if (strcmp((*p)->name, name) != 0) continue;
		Var *v = *p;
		if (v->readonly) return -1;
		*p = v->next; // unlinking it from the chain
		ksh_free(v->name);
		ksh_free(v->value);
		ksh_free(v);
		return 0;
	}
	return 0; // wasnt there, fine
}

void var_export(const char *name) {
	Var *v = find(name);
	if (!v) v = create(name); // `export X` before X exists: remembering it so a later X=1 is exported
	v->exported = 1;
}

int var_readonly(const char *name, const char *value) {
	Var *v = find(name);
	if (value && v && v->readonly) return -1;
	if (!v) v = create(name);
	if (value) {
		char *copy = ksh_strdup(value);
		ksh_free(v->value);
		v->value = copy;
	}
	v->readonly = 1;
	return 0;
}

void vars_init(char **envp) { // the env we were started with becomes our exported variables
	for (; envp && *envp; envp++) {
		const char *eq = strchr(*envp, '=');
		if (!eq || !var_valid_name(*envp, (size_t)(eq - *envp))) continue; // junk in the env, skipping it
		if (strncmp(*envp, "LINENO=", 7) == 0) continue; // ours is worked out, a parents' copy would freeze it
		char *name = ksh_strndup(*envp, (size_t)(eq - *envp));
		var_set(name, eq + 1, 1);
		ksh_free(name);
	}
}

/*** local variables ***/
// `local x` doesnt make a new scope for x, it just remembers what x was, & that gets put back when the function returns
// (so functions that this one calls see the local value too, thats how sh does it)
struct local_var {
	char *name, *value;
	int had, exported, readonly;
	struct local_var *next;
};
static struct local_var *locals; // the running functions' list

struct local_var *locals_enter(void) {
	struct local_var *outer = locals;
	locals = NULL;
	return outer;
}

void locals_leave(struct local_var *outer) {
	while (locals) {
		struct local_var *l = locals;
		locals = l->next;
		Var *v = find(l->name);
		if (v) v->readonly = 0; // a `readonly` done inside the function ends with it
		if (!l->had) var_unset(l->name);
		else {
			if (!v) v = create(l->name);
			if (l->value) var_set(l->name, l->value, -1); // thru var_set so OPTIND notices
			else { ksh_free(v->value); v->value = NULL; }
			v->exported = l->exported;
			v->readonly = l->readonly;
		}
		ksh_free(l->name);
		ksh_free(l->value);
		ksh_free(l);
	}
	locals = outer;
}

int var_local(const char *name, const char *value) {
	Var *v = find(name);
	if (v && v->readonly) return -1;

	struct local_var *l = locals;
	while (l && strcmp(l->name, name) != 0) l = l->next;
	if (!l) { // first `local` for this name in this call, saving whats there
		l = ksh_malloc(sizeof(*l));
		l->name = ksh_strdup(name);
		l->value = v && v->value ? ksh_strdup(v->value) : NULL;
		l->had = v != NULL;
		l->exported = v ? v->exported : 0;
		l->readonly = 0;
		l->next = locals;
		locals = l;
	}
	return value ? var_set(name, value, -1) : 0;
}

/*** aliases ***/
static Alias *aliases;

const Alias *alias_first(void) {
	return aliases;
}

const Alias *alias_find(const char *name) {
	for (Alias *a = aliases; a; a = a->next)
		if (strcmp(a->name, name) == 0) return a;
	return NULL;
}

void alias_set(const char *name, const char *value) {
	Alias **p = &aliases;
	while (*p && strcmp((*p)->name, name) < 0) p = &(*p)->next; // keeping it sorted
	if (*p && strcmp((*p)->name, name) == 0) {
		char *copy = ksh_strdup(value);
		ksh_free((*p)->value);
		(*p)->value = copy;
		return;
	}
	Alias *a = ksh_malloc(sizeof(*a));
	a->name = ksh_strdup(name);
	a->value = ksh_strdup(value);
	a->next = *p;
	*p = a;
}

int alias_unset(const char *name) {
	for (Alias **p = &aliases; *p; p = &(*p)->next) {
		if (strcmp((*p)->name, name) != 0) continue;
		Alias *a = *p;
		*p = a->next;
		ksh_free(a->name);
		ksh_free(a->value);
		ksh_free(a);
		return 0;
	}
	return -1;
}

void alias_clear(void) {
	while (aliases) alias_unset(aliases->name);
}

static int cmp_vars(const void *a, const void *b) {
	return strcmp((*(const Var *const *)a)->name, (*(const Var *const *)b)->name);
}

const Var **vars_sorted(size_t *n) { // hash order is random-ish, sorting so `set` & friends print the same every time
	size_t count = 0;
	for (size_t b = 0; b < NBUCKETS; b++)
		for (Var *v = table[b]; v; v = v->next) count++;

	const Var **all = ksh_malloc((count ? count : 1) * sizeof(*all));
	size_t k = 0;
	for (size_t b = 0; b < NBUCKETS; b++)
		for (Var *v = table[b]; v; v = v->next) all[k++] = v;
	qsort(all, count, sizeof(*all), cmp_vars);
	*n = count;
	return all;
}

char **vars_envp(void) { // what a child gets as its environment: just the exported vars that actually have a value
	size_t n;
	const Var **all = vars_sorted(&n);
	char **envp = ksh_malloc((n + 1) * sizeof(char *));
	size_t k = 0;

	for (size_t i = 0; i < n; i++) {
		if (!all[i]->exported || !all[i]->value) continue;
		size_t nl = strlen(all[i]->name), vl = strlen(all[i]->value);
		char *e = ksh_malloc(nl + vl + 2);
		memcpy(e, all[i]->name, nl);
		e[nl] = '=';
		memcpy(e + nl + 1, all[i]->value, vl + 1);
		envp[k++] = e;
	}
	envp[k] = NULL;
	free(all);
	return envp;
}

void envp_free(char **envp) {
	for (char **e = envp; *e; e++) ksh_free(*e);
	ksh_free(envp);
}

/*** positional parameters ***/
// $0 and $1 $2 ... they arent in the table, they have their own little array
static char *arg0;
static char **pos;
static size_t npos;

void params_init(const char *name) {
	ksh_free(arg0);
	arg0 = ksh_strdup(name);
}

size_t params_count(void) {
	return npos;
}

const char *param_at(size_t i) {
	if (i == 0) return arg0;
	return i <= npos ? pos[i - 1] : NULL;
}

void params_set(char **args, size_t n) { // copying them, the caller's args die after the command
	char **fresh = ksh_malloc((n ? n : 1) * sizeof(char *));
	for (size_t i = 0; i < n; i++) fresh[i] = ksh_strdup(args[i]);
	for (size_t i = 0; i < npos; i++) ksh_free(pos[i]);
	ksh_free(pos);
	pos = fresh;
	npos = n;
	getopts_pos.off = 0; // new args, being half way thru an old one means nothing
}

int params_shift(size_t n) {
	if (n > npos) return -1;
	for (size_t i = 0; i < n; i++) ksh_free(pos[i]);
	memmove(pos, pos + n, (npos - n) * sizeof(char *));
	npos -= n;
	return 0;
}

Params params_save(void) {
	Params p = { pos, npos, getopts_pos };
	pos = NULL;
	npos = 0;
	getopts_pos = (struct getopts_pos){ 1, 0 }; // getopts in a function starts from its own first arg
	return p;
}

void params_restore(Params p) {
	params_set(NULL, 0); // frees whatever the function had
	ksh_free(pos);
	pos = p.v;
	npos = p.n;
	getopts_pos = p.opts;
}

/*** shell options ***/
static const struct { char letter; const char *name; int *flag; } options[] = {
	{ 'a', "allexport", &opt.a }, { 'b', "notify", &opt.b }, { 'C', "noclobber", &opt.C }, { 'e', "errexit", &opt.e }, { 'f', "noglob", &opt.f },
	{ 'h', "hashall", &opt.h }, { 'm', "monitor", &opt.m }, { 'n', "noexec", &opt.n }, { 'u', "nounset", &opt.u }, { 'v', "verbose", &opt.v }, { 'x', "xtrace", &opt.x }, { 0, "pipefail", &opt.pipefail },
};

int set_option(char letter, const char *name, int on) { // by letter, or by name when letter is 'o'
	for (size_t i = 0; i < sizeof(options) / sizeof(options[0]); i++) {
		if (letter == 'o' ? (name && strcmp(name, options[i].name) == 0) : (letter && letter == options[i].letter)) {
			*options[i].flag = on;
			return 0;
		}
	}
	if (letter == 'o' && !name) { // `set -o` shows em all, `set +o` prints em as commands
		for (size_t i = 0; i < sizeof(options) / sizeof(options[0]); i++) {
			if (on) printf("%-12s%s\n", options[i].name, *options[i].flag ? "on" : "off");
			else printf("set %co %s\n", *options[i].flag ? '-' : '+', options[i].name);
		}
		return 0;
	}
	return -1;
}

/*** remembered commands ***/
static CmdPath *cmdpaths;

const char *cmdpath_get(const char *name) {
	for (CmdPath *c = cmdpaths; c; c = c->next)
		if (strcmp(c->name, name) == 0) return c->path;
	return NULL;
}

const CmdPath *cmdpath_first(void) {
	return cmdpaths;
}

void cmdpath_put(const char *name, const char *path) {
	CmdPath *c = cmdpaths;
	while (c && strcmp(c->name, name) != 0) c = c->next;
	if (!c) { // new one, goes in front
		c = ksh_malloc(sizeof(*c));
		c->name = ksh_strdup(name);
		c->path = NULL;
		c->next = cmdpaths;
		cmdpaths = c;
	}
	char *copy = ksh_strdup(path); // copying first, same reason as var_set
	ksh_free(c->path);
	c->path = copy;
}

void cmdpath_forget(void) {
	while (cmdpaths) {
		CmdPath *c = cmdpaths;
		cmdpaths = c->next;
		ksh_free(c->name);
		ksh_free(c->path);
		ksh_free(c);
	}
}
