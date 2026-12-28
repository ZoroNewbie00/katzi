x=1
{ x=2; echo in-brace; }
echo $x
( x=3; echo $x; exit 4 )
echo $? $x
{ echo a; echo b; } | { read one; read two; echo "$two $one"; }
(echo c; echo d) > f; cat f
{ echo e; } 2>&1
(cd /; pwd); [ "$(pwd)" != / ] && echo stayed
( (echo nested) )
(exit 1) || echo failed
! (exit 0); echo $?
