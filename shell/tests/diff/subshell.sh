x=1; (x=2; (x=3; echo $x); echo $x); echo $x
y=$(x=9; echo $x); echo $y $x
(cd /; echo $PWD) ; [ "$PWD" = / ] || echo back
echo a | x=piped; echo $x
(exit 3); echo $?
( false ); echo $?
(set -e; false; echo no); echo $?
f() { exit 6; }; (f); echo $?
set -- 1 2; (set -- 3; echo $1); echo $1 $#
for i in 1 2; do (break) 2>/dev/null; echo $i; done
