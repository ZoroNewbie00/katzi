# used AI for making the test

#!/bin/sh
# end to end tests: feeds a script to ./katsh on stdin & checks its stdout + exit status
# usage: sh tests/run.sh          (KATSH=./katsh-asan sh tests/run.sh  to test the sanitizer build)
KATSH=$(cd "$(dirname "${KATSH:-./katsh}")" && pwd)/$(basename "${KATSH:-./katsh}")
work=$(mktemp -d)
cd "$work" || exit 1
fail=0 total=0

check() { # name, expected stdout, expected status - the script comes in on stdin (heredoc)
	total=$((total + 1))
	out=$(timeout 5 "$KATSH" 2>"$work/.err")
	st=$?
	if [ "$out" = "$2" ] && [ "$st" = "$3" ]; then
		:
	else
		echo "FAIL $1: got '$out' ($st), want '$2' ($3)"
		sed 's/^/     stderr: /' "$work/.err" | head -3
		fail=$((fail + 1))
	fi
}

# ---------- S1 / S2 (still working?) ----------
check "end of input" '' 0 <<'T'
T
check "not found" '' 127 <<'T'
nosuchcmd
T
check "not executable" '' 126 <<'T'
/etc/passwd
T
check "exit n" '' 3 <<'T'
exit 3
echo no
T
check "exit keeps status" '' 1 <<'T'
false
exit
T
check "bad exit" '' 2 <<'T'
exit abc
T
check "killed by signal" '' 143 <<'T'
sh -c 'kill -TERM $$'
T
check "output order" 'a
b
c' 0 <<'T'
echo a
printf 'b\n'
echo c
T
check "cd and pwd" '/tmp' 0 <<'T'
cd /tmp
pwd
T
check "cd -" '/tmp' 0 <<'T'
cd /tmp
cd /
cd -
T
check "export and unset" '1' 1 <<'T'
export X=1
printenv X
unset X
printenv X
T
check "bad name" '' 1 <<'T'
export 1X=2
exit
T
check "env with command" '2' 0 <<'T'
env Y=2 printenv Y
T
check "child reads stdin" 'hello' 0 <<'T'
head -n1
hello
T

# ---------- S3: lexer through the whole shell ----------
check "double quotes keep spaces" 'a   b' 0 <<'T'
echo "a   b"
T
check "single quotes keep spaces" 'a  b' 0 <<'T'
echo 'a  b'
T
check "quotes glue together" 'ab cde f' 0 <<'T'
echo a"b c"d'e f'
T
check "backslash space" 'a b' 0 <<'T'
echo a\ b
T
check "quoted operators are words" '> | ; &&' 0 <<'T'
echo ">" '|' ";" "&&"
T
check "operator inside a word" 'a>b' 0 <<'T'
echo a'>'b
T
check "comment" 'hi' 0 <<'T'
echo hi # echo no
T
check "hash mid word" 'a#b' 0 <<'T'
echo a#b
T
check "operators without spaces" 'a
b' 0 <<'T'
echo a;echo b
T
check "multi-line quote" 'a
b' 0 <<'T'
echo "a
b"
T
check "line continuation" 'ab' 0 <<'T'
echo a\
b
T
check "unterminated quote" '' 2 <<'T'
echo "abc
T

# ---------- S4: lists, and-or, syntax errors ----------
check "and runs on success" 'ok' 0 <<'T'
true&&echo ok
T
check "and skips on failure" '' 1 <<'T'
false && echo no
T
check "or runs on failure" 'ok' 0 <<'T'
false||echo ok
T
check "or skips on success" '' 0 <<'T'
true || echo no
T
check "and-or left to right" 'b' 0 <<'T'
false && echo a || echo b
T
check "chain with sequence" 'a
c' 0 <<'T'
true && echo a ; false && echo b ; echo c
T
check "exit inside list stops it" 'a' 3 <<'T'
echo a ; exit 3 ; echo b
T
check "exit inside and-or" '' 4 <<'T'
true && exit 4 || echo no
T
check "trailing operator continues" 'hi
yo' 0 <<'T'
echo hi &&
echo yo
T
check "syntax error stops a script" '' 2 <<'T'
echo a ;; echo b
echo c
T
check "dangling pipe at eof" '' 2 <<'T'
echo a &&
T
check "pipeline not built yet" '' 1 <<'T'
echo a | cat
T

# ---------- S5: redirection ----------
check "> creates and writes" 'hi' 0 <<'T'
echo hi > f
cat f
T
check "> truncates" 'b' 0 <<'T'
echo a > f
echo b > f
cat f
T
check ">> appends" 'a
b' 0 <<'T'
echo a > f
echo b >> f
cat f
T
check "< reads" 'hi' 0 <<'T'
echo hi > f
cat < f
T
check "quoted filename" 'hi' 0 <<'T'
echo hi > "my file"
cat 'my file'
T
check "redirect position" 'hi' 0 <<'T'
> f echo hi
cat f
T
check "builtin stdout is restored" 'back
hi' 0 <<'T'
echo hi > f
echo back
cat f
T
check "builtin stderr redirect" 'katsh: cd: /nonexistent: No such file or directory' 0 <<'T'
cd /nonexistent 2> f
cat f
T
check "stderr to file" 'oops' 0 <<'T'
sh -c 'echo oops >&2' 2> f
cat f
T
check "2>&1 after > (both to file)" 'out
err' 0 <<'T'
sh -c 'echo out; echo err >&2' > f 2>&1
cat f
T
check "2>&1 before > (order matters)" 'err
out' 0 <<'T'
sh -c 'echo out; echo err >&2' 2>&1 > f
cat f
T
check "n>&m with a custom fd" 'x' 0 <<'T'
sh -c 'echo x >&3' 3> f
cat f
T
check "<> opens read+write" 'hello' 0 <<'T'
echo hello > f
cat <> f
T
check "<> creates the file" 'made' 0 <<'T'
cat <> g
test -f g && echo made
T
check "redirect only creates file" 'yes' 0 <<'T'
> made
test -f made && echo yes
T
check "closing an fd" '' 1 <<'T'
cat /etc/passwd >&-
exit
T
check "builtin with closed stdout" 'b' 0 <<'T'
echo a >&-
echo b
T
check "missing input aborts only that cmd" 'next' 0 <<'T'
cat < nofile
echo next
T
check "missing input status" '' 1 <<'T'
cat < nofile
exit
T
check "failed redirect doesnt run cmd" '' 1 <<'T'
echo hi > /nonexistent/dir/f
exit
T
check "left to right, earlier ones happen" 'created' 0 <<'T'
echo hi > f1 < nofile
test -f f1 && echo created
T
check "bad fd" '' 1 <<'T'
echo hi >&7
exit
T
check "fd inherited thru env builtin" '1' 0 <<'T'
env FOO=1 printenv FOO > f
cat f
T
check "fd above 9 rejected" '' 2 <<'T'
echo hi 10>f
T
check "heredoc not supported yet" '' 2 <<'T'
cat << EOF
T

echo "$((total - fail))/$total passed"
cd / && rm -rf "$work"
exit $fail
