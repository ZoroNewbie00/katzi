cmd='echo evaluated'
eval $cmd
eval 'x=1; y=2'; echo $x$y
eval "for i in 1 2; do echo \$i; done"
a=b; b=value; eval echo \$$a
eval ''; echo $?
eval false; echo $?
f() { eval 'return 5'; echo no; }; f; echo $?
for i in 1 2 3; do eval break; done; echo $i
eval 'echo (' 2>/dev/null
echo after-syntax-error
