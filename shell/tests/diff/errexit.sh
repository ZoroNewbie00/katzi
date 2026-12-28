set -e
false || echo or-ok
false && echo never
if false; then :; fi
while false; do :; done
! false
! true
echo still-here
f() { false; echo in-f-after; }
f || echo never
if f; then echo f-ok; fi
(false) || echo sub-ok
x=$(echo v); echo $x
false | true
echo after-pipe
{ false && true; }
echo after-and
f
echo not-reached
