#!/bin/sh
# runs every script in tests/diff under katsh, dash & bash --posix, then compares what came out
# usage: sh tests/diff.sh [script...]     (KATSH=./katsh-asan to test the sanitizer build)
# stdout & the exit status have to match exactly. error messages are worded diff in every shell,
# so for stderr only "did it complain or not" is compared. when dash & bash disagree, matching either one is fine
KATSH=$(cd "$(dirname "${KATSH:-./katsh}")" && pwd)/$(basename "${KATSH:-./katsh}")
tests=$(cd "$(dirname "$0")" && pwd)/diff
command -v dash >/dev/null 2>&1 || { echo "diff: dash isnt installed, skipping"; exit 0; }
command -v bash >/dev/null 2>&1 || { echo "diff: bash isnt installed, skipping"; exit 0; }
work=$(mktemp -d) || exit 1
fail=0 total=0

run() { # outfile, then the shell. every run gets a fresh empty dir
	out=$1
	shift
	d=$(mktemp -d "$work/t.XXXXXX")
	(cd "$d" && timeout 10 "$@" "$script" </dev/null >"$out" 2>"$out.err")
	echo "status: $?" >>"$out"
	[ -s "$out.err" ] && echo "stderr: yes" >>"$out"
}

[ $# -gt 0 ] || set -- "$tests"/*.sh
for script; do
	case $script in /*) ;; *) script=$PWD/$script ;; esac
	total=$((total + 1))
	run "$work/ours" "$KATSH"
	run "$work/dash" dash
	cmp -s "$work/ours" "$work/dash" && continue
	run "$work/bash" bash --posix
	cmp -s "$work/ours" "$work/bash" && continue
	echo "FAIL ${script##*/}  (< katsh, > dash)"
	diff "$work/ours" "$work/dash" | head -12
	sed 's/^/     katsh stderr: /' "$work/ours.err" | head -5
	fail=$((fail + 1))
done

rm -rf "$work"
echo "diff: $((total - fail))/$total passed"
[ "$fail" -eq 0 ]
