touch f; mkdir d; echo data > g
for t in "-e f" "-f f" "-d d" "-d f" "-s f" "-s g" "-r f" "-x f" "-x d" "-e nope"; do
	if [ $t ]; then echo "$t yes"; else echo "$t no"; fi
done
[ -z "" ] && echo z
[ -n "" ] || echo not-n
[ abc = abc ] && echo eq
[ abc != abd ] && echo ne
[ 3 -eq 3 -a 2 -lt 5 ] && echo both
[ 3 -gt 4 -o 1 -le 1 ] && echo either
[ ! -e nope ] && echo missing
test 5 -ge 5 && echo ge
test; echo $?
test x; echo $?
[ "" ]; echo $?
[ -f ]; echo $?
[ = = = ]; echo $?
[ \( a = a \) ] && echo paren
[ 1 -eq x ] 2>/dev/null; echo $?
[ 1 = 1 2>/dev/null; echo $?
