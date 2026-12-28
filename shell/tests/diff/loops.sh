i=0
while [ $i -lt 3 ]; do echo w$i; i=$((i+1)); done
until [ $i -eq 0 ]; do i=$((i-1)); done
echo $i
for x in a 'b c' d; do echo "[$x]"; done
list="1 2 3"
for x in $list; do printf_not=$x; echo -n $x; done
echo
for x in; do echo never; done
echo $?
for x in *.none; do echo "$x"; done
set -- p q "r s"
for x do echo "($x)"; done
for x in 1 2 3; do
	if [ $x = 2 ]; then continue; fi
	echo $x
done
for a in 1 2 3; do
	for b in x y z; do
		[ $b = y ] && continue 2
		[ $a = 2 ] && break 2
		echo $a$b
	done
done
echo end $a $b
while true; do break; done; echo $?
while false; do :; done; echo $?
