printf 'abcdef\n' | { read -n 3 a; read b; echo "$a|$b"; }
printf 'ab\ncd\n' | { read -n 5 a; echo "$a"; }
printf 'x y z\n' | { read -rn3 a b; echo "[$a][$b]"; }
printf 'done\n' | { read -t 5 a; echo "$? $a"; }
(sleep 1; echo late) | { read -t 0.1 a; [ $? -gt 128 ] && echo timed-out; }
