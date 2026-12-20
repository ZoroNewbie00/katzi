/*** includes ***/
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "katsh.h"

/*** the variable table ***/
// a hash table: hash(name) picks a bucket, & each bucket is a linked list of the vars that landed there
// lookups jump straight to the right bucket instead of walking every var. 128 buckets is plenty for a shell
#define NBUCKETS 128

static Var *table[NBUCKETS];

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
	return v ? v->value : NULL; // declared-but-unset (export X with no value) also gives NULL
}

int var_set(const char *name, const char *value, int export_flag) {
	Var *v = find(name);
	if (v && v->readonly) return -1;
	if (!v) v = create(name);

	char *copy = ksh_strdup(value); // copying first, value might be pointing into the old one
	ksh_free(v->value);
	v->value = copy;
	if (export_flag >= 0) v->exported = export_flag;
	return 0;
}

int var_unset(const char *name) {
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
		char *name = ksh_strndup(*envp, (size_t)(eq - *envp));
		var_set(name, eq + 1, 1);
		ksh_free(name);
	}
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
}

int params_shift(size_t n) {
	if (n > npos) return -1;
	for (size_t i = 0; i < n; i++) ksh_free(pos[i]);
	memmove(pos, pos + n, (npos - n) * sizeof(char *));
	npos -= n;
	return 0;
}
