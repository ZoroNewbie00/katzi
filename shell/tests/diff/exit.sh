f() { trap 'echo trapped $?' EXIT; exit 4; }
(f); echo $?
g() { return 200; }; g; echo $?
(exit 257); echo $?
x=$(exit 5; echo no); echo "$x$?"
true; exit
