printf_() { :; }
echo 'a b c d' | { read x y; echo "[$x][$y]"; }
echo '  lead  trail  ' | { read x; echo "[$x]"; }
echo 'a:b:c' | { IFS=: read x y z; echo "$z $y $x"; }
echo 'a\ b c' | { read x y; echo "[$x][$y]"; }
echo 'a\ b c' | { read -r x y; echo "[$x][$y]"; }
echo one > f; echo two >> f; echo three >> f
while read line; do echo "got $line"; done < f
echo -n partial | { read x; echo "$? $x"; }
echo '' | { read x; echo "$? [$x]"; }
cat <<END | while read a b; do echo "$b:$a"; done
1 one
2 two
END
