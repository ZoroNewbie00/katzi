# used AI for making the test

#!/bin/sh
# end to end tests: feeds a script to ./katsh on stdin & checks its stdout + exit status
# usage: sh tests/run.sh          (KATSH=./katsh-asan sh tests/run.sh  to test the sanitizer build)
KATSH=$(cd "$(dirname "${KATSH:-./katsh}")" && pwd)/$(basename "${KATSH:-./katsh}")
work=$(mktemp -d)
cd "$work" || exit 1
fail=0 total=0

# the fds a plain child has on THIS machine (0 1 2 + the dir ls opens, & any extras the CI runner leaves open). the leak tests compare against it
fds=$(sh -c 'ls /proc/self/fd' </dev/null | cat)
fds_line=$(echo $fds)

check() { # name, expected stdout, expected status - the script comes in on stdin (heredoc)
	total=$((total + 1))
	d=$(mktemp -d "$work/t.XXXXXX") # every test runs in its own empty dir, so the glob ones dont see each others files
	out=$(cd "$d" && timeout 5 "$KATSH" 2>"$work/.err")
	st=$?
	if [ "$out" = "$2" ] && [ "$st" = "$3" ]; then
		:
	else
		echo "FAIL $1: got '$out' ($st), want '$2' ($3)"
		sed 's/^/     stderr: /' "$work/.err" | head -3
		fail=$((fail + 1))
	fi
}

# ---------- basics: exit statuses, builtins ----------
check "end of input" '' 0 <<'T'
T
check "not found" '' 127 <<'T'
PATH=/usr/bin:/bin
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
check "bad name" '' 2 <<'T'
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

# ---------- quoting & the lexer, thru the whole shell ----------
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

# ---------- lists, and-or, syntax errors ----------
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

# ---------- redirection ----------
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
check "builtin stderr redirect" 'ksh: cd: /nonexistent: No such file or directory' 0 <<'T'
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
echo hi 7>&- >&7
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


# ---------- pipelines ----------
check "simple pipe" 'hi' 0 <<'T'
echo hi | cat
T
check "long pipe" 'b' 0 <<'T'
echo a | cat | cat | tr a b
T
check "ten stages" 'x' 0 <<'T'
echo x | cat | cat | cat | cat | cat | cat | cat | cat | cat
T
check "pipe into sort" 'a
b' 0 <<'T'
printf 'b\na\n' | sort
T
check "reader sees EOF" '1' 0 <<'T'
printf 'x\n' | wc -l
T
check "writer stops when reader is gone" 'y
y' 0 <<'T'
yes | head -n2
T
check "lots of data (no deadlock)" '20000' 0 <<'T'
seq 1 20000 | wc -l
T
check "status of the last command" '' 0 <<'T'
false | true
exit
T
check "status of the last command 2" '' 1 <<'T'
true | false
exit
T
check "exit status inside a pipe" '' 5 <<'T'
true | exit 5
exit
T
check "missing command in a pipe" '' 127 <<'T'
PATH=/usr/bin:/bin
echo hi | nosuchcmd
exit
T
check "negate true" '' 1 <<'T'
! true
exit
T
check "negate false" '' 0 <<'T'
! false
exit
T
check "negate the whole pipeline" '' 0 <<'T'
! true | false
exit
T
check "negate keeps the output" 'hi' 1 <<'T'
! echo hi | cat
exit
T
check "negate in and-or" 'ok' 0 <<'T'
! false && echo ok
T
check "bang as an argument" '!' 0 <<'T'
echo !
T
check "pipeline in and-or" 'a
b' 0 <<'T'
echo a | cat && echo b
T
check "cd in a pipe doesnt move the shell" '/tmp' 0 <<'T'
cd /tmp
cd / | cat
pwd
T
check "exit in a pipe only ends that part" 'still' 0 <<'T'
exit 3 | cat
echo still
T
check "redirect inside a pipeline" 'hi' 0 <<'T'
echo hi | cat > f
cat f
T
check "redirect beats the pipe" 'hi' 0 <<'T'
echo hi > f | cat
cat f
T
check "stderr into the pipe" 'err' 0 <<'T'
sh -c 'echo err >&2' 2>&1 | cat
T
check "no leaked pipe fds" "$fds" 0 <<'T'
sh -c 'ls /proc/self/fd' | cat
T

# ---------- variables ----------
check "assign and use" 'hello' 0 <<'T'
x=hello
echo $x
T
check "braces" 'hithere' 0 <<'T'
x=hi
echo ${x}there
T
check "unset is empty" 'ab' 0 <<'T'
echo a${nope}b
T
check "not exported = not in child" '[]' 0 <<'T'
x=1
sh -c 'echo [$x]'
T
check "export makes the child see it" '[1]' 0 <<'T'
export x=1
sh -c 'echo [$x]'
T
check "export an existing var" '1' 0 <<'T'
x=1
export x
sh -c 'echo $x'
T
check "assign keeps the export flag" '2' 0 <<'T'
export x=1
x=2
sh -c 'echo $x'
T
check "prefix assignment, external" '1
[]' 0 <<'T'
x=1 sh -c 'echo $x'
echo [$x]
T
check "prefix assignment, builtin restores" 'hi
old' 0 <<'T'
x=old
x=new echo hi
echo $x
T
check "prefix assignment reaches env" 'FOO=1' 0 <<'T'
FOO=1 env | grep ^FOO=
T
check "several assignments" '1 2' 0 <<'T'
a=1 b=2
echo $a $b
T
check "quoted value keeps spaces" 'a  b' 0 <<'T'
x="a  b"
echo "$x"
T
check "unquoted value is split" 'a b' 0 <<'T'
x="a  b"
echo $x
T
check "assignment doesnt split" '[a b]' 0 <<'T'
y="a b"
x=$y
echo "[$x]"
T
check "tilde in assignment" '/h/b:/h/c' 0 <<'T'
HOME=/h
x=~/b:~/c
echo $x
T
check "readonly blocks assignment" '' 2 <<'T'
readonly r=1
r=2
echo $r
T
check "readonly assignment fails" '' 2 <<'T'
readonly r=1
r=2
exit
T
check "readonly blocks unset" '' 2 <<'T'
readonly r=1
unset r
echo $r
T
check "unset" '[]' 0 <<'T'
x=1
unset x
echo [$x]
T
check "listing set" "x='1'" 0 <<'T'
x=1
set | grep ^x=
T
check "listing export" "export FOO='a'" 0 <<'T'
export FOO=a
export | grep '^export FOO='
T
check "export with no value" 'export NEWVAR' 0 <<'T'
export NEWVAR
export | grep NEWVAR
T
check "env shows only exported" '1' 0 <<'T'
x=1
export y=2
env | grep -c '^[xy]='
T
check "PWD follows cd" '/tmp
/tmp' 0 <<'T'
cd /tmp
echo $PWD
cd /
echo $OLDPWD
T

# ---------- special parameters ----------
check "dollar question" '1
0
7' 0 <<'T'
false
echo $?
true
echo $?
sh -c 'exit 7'
echo $?
T
check "dollar question after a pipeline" '0' 0 <<'T'
false | true
echo $?
T
check "dollar dollar is a pid" 'num' 0 <<'T'
test $$ -gt 0 && echo num
T
check "dollar dollar stays in a subshell" 'same' 0 <<'T'
echo $$ > p1
echo $(echo $$) > p2
cmp p1 p2 && echo same
T
check "children have their own pid" 'differ' 0 <<'T'
sh -c 'echo $$' > c
echo $$ > p
cmp -s c p || echo differ
T
check "dollar zero" "$KATSH" 0 <<'T'
echo $0
T
check "dollar bang with no jobs" '[]' 0 <<'T'
echo [$!]
T
check "dollar hash" '0
3' 0 <<'T'
echo $#
set -- a b c
echo $#
T
check "positional params" 'a d [b c] []' 0 <<'T'
set -- a "b c" d
echo $1 $3 [$2] [$4]
T
check "double digit needs braces" 'a0 [] j' 0 <<'T'
set -- a b c d e f g h i j
echo $10 [${11}] ${10}
T
check "quoted at keeps params" '2' 0 <<'T'
set -- a "b c"
sh -c 'echo $#' x "$@"
T
check "unquoted at splits" '3' 0 <<'T'
set -- a "b c"
sh -c 'echo $#' x $@
T
check "at with nothing" '0' 0 <<'T'
set --
sh -c 'echo $#' x "$@"
T
check "star joins with a space" 'a b' 0 <<'T'
set -- a b
echo "$*"
T
check "star joins with IFS" 'a:b' 0 <<'T'
IFS=:
set -- a b
echo "$*"
T
check "shift" 'b 2' 0 <<'T'
set -- a b c
shift
echo $1 $#
T
check "shift n" '1 c' 0 <<'T'
set -- a b c
shift 2
echo $# $1
T
check "shift too far" '' 1 <<'T'
set -- a
shift 3
exit
T
check "set without --" 'y' 0 <<'T'
set x y
echo $2
T
check "set -- clears" '0' 0 <<'T'
set -- a b
set --
echo $#
T

# ---------- field splitting ----------
check "unquoted var splits" '2' 0 <<'T'
x="a b"
sh -c 'echo $#' x $x
T
check "quoted var doesnt" '1' 0 <<'T'
x="a b"
sh -c 'echo $#' x "$x"
T
check "whitespace is trimmed" '2' 0 <<'T'
x="  a   b  "
sh -c 'echo $#' x $x
T
check "IFS colon" '3' 0 <<'T'
IFS=:
x=a:b:c
sh -c 'echo $#' x $x
T
check "IFS empty field" '3' 0 <<'T'
IFS=:
x=a::b
sh -c 'echo $#' x $x
T
check "chars typed in the word dont split" '1' 0 <<'T'
IFS=:
sh -c 'echo $#' x a:b
T
check "empty unquoted vanishes" '0' 0 <<'T'
sh -c 'echo $#' x $nope
T
check "empty quoted stays" '1' 0 <<'T'
sh -c 'echo $#' x "$nope"
T
check "empty IFS = no splitting" '1' 0 <<'T'
IFS=
x="a b"
sh -c 'echo $#' x $x
T

# ---------- pathname expansion ----------
check "star" 'a.c b.c' 0 <<'T'
> a.c
> b.c
> c.h
echo *.c
T
check "plain star is sorted" 'a b c' 0 <<'T'
> b
> a
> c
echo *
T
check "no match stays" '*.zzz' 0 <<'T'
echo *.zzz
T
check "quoted star" '*.c *.c *.c' 0 <<'T'
> a.c
echo "*.c" '*.c' \*.c
T
check "quote in the middle" '*.c' 0 <<'T'
> a.c
echo '*'.c
T
check "question and brackets" 'a.c b.c c.h' 0 <<'T'
> a.c
> b.c
> c.h
echo ?.c [a-c].h
T
check "brackets negated" 'b.c' 0 <<'T'
> a.c
> b.c
echo [!a].c
T
check "dotfiles need a dot" 'x
.hid' 0 <<'T'
> .hid
> x
echo *
echo .*
T
check "glob from a variable" 'a.c
*.c' 0 <<'T'
> a.c
x='*.c'
echo $x
echo "$x"
T
check "glob in a subdir" 'd/x.c d/y.h' 0 <<'T'
mkdir d
> d/x.c
> d/y.h
echo d/*
T
check "glob thru dirs" 'd/x.c' 0 <<'T'
mkdir d
> d/x.c
echo */x.c
T
check "name with a space is one arg" 'sp ace' 0 <<'T'
> "sp ace"
echo sp*
T
check "glob as redirect target" 'hi' 0 <<'T'
echo hi > a.c
cat < *.c
T
check "ambiguous glob redirect" '' 1 <<'T'
> a.c
> b.c
cat < *.c
exit
T
check "ambiguous var redirect" '' 1 <<'T'
x="a b"
echo hi > $x
exit
T
check "quoted var redirect is fine" 'hi' 0 <<'T'
x="a b"
echo hi > "$x"
cat 'a b'
T

# ---------- command substitution ----------
check "basic" 'hi' 0 <<'T'
echo $(echo hi)
T
check "backticks" 'bt' 0 <<'T'
echo `echo bt`
T
check "nested" 'deep' 0 <<'T'
echo $(echo $(echo deep))
T
check "trailing newlines trimmed, inner ones kept" '[a

b]' 0 <<'T'
x=$(printf 'a\n\nb\n\n\n')
echo "[$x]"
T
check "result is split" '3' 0 <<'T'
sh -c 'echo $#' x $(echo 1 2 3)
T
check "quoted result isnt" '1' 0 <<'T'
sh -c 'echo $#' x "$(echo 1 2 3)"
T
check "status of an assignment" '' 1 <<'T'
x=$(false)
exit
T
check "status of an assignment 2" '' 7 <<'T'
x=$(exit 7)
exit
T
check "status of echo wins" '' 0 <<'T'
echo $(false)
exit
T
check "exit inside doesnt exit the shell" 'still' 0 <<'T'
x=$(exit 3)
echo still
T
check "assignments inside dont leak" '1 2' 0 <<'T'
x=1
y=$(x=2; echo $x)
echo $x $y
T
check "cd inside doesnt leak" '/tmp' 0 <<'T'
cd /tmp
x=$(cd /; pwd)
pwd
T
check "pipeline inside" 'b' 0 <<'T'
echo $(echo a | tr a b)
T
check "multi-line" 'a
b' 0 <<'T'
x=$(echo a
echo b)
echo "$x"
T
check "paren in quotes" ')' 0 <<'T'
echo $(echo ')')
T
check "in a redirect target" 'hi' 0 <<'T'
echo hi > $(echo out)
cat out
T
check "syntax error inside" '' 2 <<'T'
echo $(echo |)
echo next
T
check "big output (more than a pipe holds)" '50000' 0 <<'T'
x=$(seq 1 50000)
echo "$x" | wc -l
T
check "no leaked fds" "$fds_line" 0 <<'T'
x=$(sh -c 'ls /proc/self/fd')
echo $x
T

# ---------- errors dont kill the shell ----------
check "bad substitution" '' 2 <<'T'
echo ${x@}
echo next
T
check "arithmetic" '3
next' 0 <<'T'
echo $((1+2))
echo next
T
check "dollar in single quotes" '$x' 0 <<'T'
echo '$x'
T
check "escaped dollar" '$x' 0 <<'T'
echo \$x
T
check "lone dollar" 'a$' 0 <<'T'
echo a$
T


# ---------- background jobs, wait, kill ----------
check "background then wait" 'hi
done' 0 <<'T'
echo hi &
wait
echo done
T
check "background keeps going while we do other things" 'a
b' 0 <<'T'
echo a &
sleep 0.2
echo b
T
check "dollar bang is a pid" 'yes' 0 <<'T'
sleep 0.1 &
test $! -gt 0 && echo yes
wait
T
check "dollar bang is the last background pid" 'same' 0 <<'T'
sleep 0.1 &
a=$!
sleep 0.1 &
b=$!
test $a != $b && echo same
wait
T
check "wait returns the exit status" '3' 0 <<'T'
sh -c 'exit 3' &
wait $!
echo $?
T
check "wait with no args returns 0" '0' 0 <<'T'
sh -c 'exit 3' &
wait
echo $?
T
check "wait for a job number" '5' 0 <<'T'
sh -c 'exit 5' &
wait %1
echo $?
T
check "wait for several" '2' 0 <<'T'
sh -c 'exit 4' &
a=$!
sh -c 'exit 2' &
wait $a $!
echo $?
T
check "wait for something already finished" '7' 0 <<'T'
sh -c 'exit 7' &
p=$!
sleep 0.3
wait $p
echo $?
T
check "wait for a pid that isnt ours" '127' 0 <<'T'
wait 99999
echo $?
T
check "wait for junk" '2' 0 <<'T'
wait abc
echo $?
T
check "kill a background job" '143' 0 <<'T'
sleep 5 &
kill $!
wait $!
echo $?
T
check "kill with a job spec" '143' 0 <<'T'
sleep 5 &
kill %1
wait %1
echo $?
T
check "kill with a signal name" '137' 0 <<'T'
sleep 5 &
kill -KILL $!
wait $!
echo $?
T
check "kill -s" '129' 0 <<'T'
sleep 5 &
kill -s HUP $!
wait $!
echo $?
T
check "kill with a number" '137' 0 <<'T'
sleep 5 &
kill -9 $!
wait $!
echo $?
T
check "kill signal 0 only checks" '' 0 <<'T'
kill -0 $$
T
check "kill a pid that isnt there" '' 1 <<'T'
kill 99999
exit
T
check "kill with a bad signal" '' 1 <<'T'
kill -s NOPE 1
exit
T
check "kill with a bad job" '' 1 <<'T'
kill %9
exit
T
check "kill -l" '1' 0 <<'T'
kill -l | grep -c TERM
T
check "background list" 'sub' 0 <<'T'
true && echo sub &
wait
T
check "background or list" 'alt' 0 <<'T'
false || echo alt &
wait
T
check "background pipeline" 'x' 0 <<'T'
echo x | cat &
wait
T
check "background sequence" 'a
b' 0 <<'T'
echo a; echo b &
wait
T
check "background does not move the shell" '/tmp' 0 <<'T'
cd /tmp
cd / &
wait
pwd
T
check "assignments in the background dont leak" '[]' 0 <<'T'
x=1 &
wait
echo [$x]
T
check "background reads nothing from the terminal" 'ok' 0 <<'T'
cat &
wait
echo ok
T
check "background with a redirect" 'hi' 0 <<'T'
echo hi > f &
wait
cat f
T
check "background ignores SIGINT in a script" 'survived' 0 <<'T'
sh -c 'kill -INT $$; echo survived' &
wait
T
check "background status doesnt matter" '0' 0 <<'T'
false &
echo $?
wait
T
check "jobs lists running ones" "$(printf '[1]+  %-22ssleep 0.3 &' Running)" 0 <<'T'
sleep 0.3 &
jobs
wait
T
check "jobs shows both and the markers" "$(printf '[1]-  %-22ssleep 0.3 &\n[2]+  %-22ssleep 0.4 &' Running Running)" 0 <<'T'
sleep 0.3 &
sleep 0.4 &
jobs
wait
T
check "jobs -l has the pid" '1' 0 <<'T'
sleep 0.3 &
jobs -l | grep -c "^\[1\]+ [0-9]"
wait
T
check "jobs -p" '1' 0 <<'T'
sleep 0.3 &
jobs -p | grep -c "^[0-9]"
wait
T
check "jobs after they are gone" '' 0 <<'T'
true &
wait
jobs
T
check "job text shows the whole pipeline" "$(printf '[1]+  %-22ssleep 0.3 | cat &' Running)" 0 <<'T'
sleep 0.3 | cat &
jobs
wait
T
check "job text keeps the quotes" "$(printf "[1]+  %-22ssh -c 'sleep 0.3' &" Running)" 0 <<'T'
sh -c 'sleep 0.3' &
jobs
wait
T
check "job text of a list" "$(printf '[1]+  %-22strue && sleep 0.3 &' Running)" 0 <<'T'
true && sleep 0.3 &
jobs
wait
T
check "a pipeline in a pipeline doesnt list itself" "$(printf '[1]+  %-22ssleep 0.3 &' Running)" 0 <<'T'
sleep 0.3 &
jobs | cat
wait
T
check "wait for a finished job by number" '6' 0 <<'T'
sh -c 'exit 6' &
sleep 0.3
wait %1
echo $?
T
check "fg and bg need a terminal" '' 1 <<'T'
fg
exit
T
check "bg without job control" '' 1 <<'T'
bg
exit
T
check "history is empty in a script" 'ok' 0 <<'T'
history
echo ok
T
check "history with a bad argument" '' 2 <<'T'
history abc
exit
T
check "child of a background job doesnt hold the pipe" 'x' 0 <<'T'
echo x | cat &
wait
T

# ---------- set -v -b -m -h, cd -P, command -p, hash ----------
check "set -v" 'a' 0 <<'T'
set -v
echo a
T
check "new set flags show up in \$-" 'yes' 0 <<'T'
set -bhv
case $- in *b*h*v*) echo yes;; esac
T
check "set -m in a script" '[1] 0' 0 <<'T'
set -m
sleep 0.1 &
j=$(jobs | cut -c1-3)
wait %1
echo "$j $?"
T
check "cd -L keeps the symlink, -P doesnt" 'link
real' 0 <<'T'
mkdir -p real/sub
ln -s real link
cd link
basename "$PWD"
cd -P .
basename "$(pwd)"
T
check "cd .. thru a missing dir fails" '1' 0 <<'T'
cd nope/.. 2>/dev/null
echo $?
T
check "command -p ignores PATH" 'hi' 0 <<'T'
PATH=/nowhere
command -p cat <<E
hi
E
T
check "command -p not found" '127' 0 <<'T'
command -p nosuchcmd_q 2>/dev/null
echo $?
T
check "hash remembers, PATH forgets" '/bin/ls
--' 0 <<'T'
PATH=/bin
ls >/dev/null
hash
PATH=/bin:/usr/bin
echo --
hash
T
check "set -h looks up functions' commands" '/bin/ls' 0 <<'T'
PATH=/bin
set -h
f() { ls; }
hash
T
check "kill a job from before set -m" 'ok' 0 <<'T'
sleep 1 &
set -m
kill %1 && wait
echo ok
T

echo "$((total - fail))/$total passed"
cd / && rm -rf "$work"
exit $fail
