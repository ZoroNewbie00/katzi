echo one > f; echo two >> f; cat < f
{ echo g1; echo g2; } > g; cat g
for i in 1 2; do echo $i; done > h; cat h
if true; then echo in-if; fi > i; cat i
while read l; do echo "<$l>"; done < f > j; cat j
echo err >&2 2>/dev/null
{ echo out; echo oops >&2; } 2>&1 | cat
f() { echo fn-out; echo fn-err >&2; }
f >k 2>&1; cat k
: > empty; wc -c < empty
echo x 3>&1 1>&2 2>&3 3>&- | cat
cat nofile 2>/dev/null || echo nocat
echo data > /nonexistent/x 2>/dev/null; echo $?
echo still
ls /proc/self/fd | tr '\n' ' '; echo
exec 4>l; echo four >&4; exec 4>&-; cat l
echo closed >&- 2>/dev/null; echo $?
