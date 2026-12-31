printf 'a  b  c  \n' | { read x y; echo "[$x][$y]"; }
printf '1:2:3:\n' | { IFS=: read a b; echo "[$a][$b]"; }
printf '1::3\n' | { IFS=: read a b c; echo "[$a][$b][$c]"; }
printf 'x\\\ny\n' | { read v; echo "[$v]"; }
printf 'first\nsecond\n' | { read a; cat; }
printf 'l1\nl2\n' > f; { read a; read b; } < f; echo $b $a
read x < /dev/null; echo $? "[$x]"
