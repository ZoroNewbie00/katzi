false; a=$?; echo $a $?
x=$(exit 3); echo $?
x=$(exit 3) y=1; echo $?
echo $(exit 3); echo $?
true & wait $!; echo $?
(exit 9) & wait $!; echo $?
wait; echo $?
nosuchcommand_zzz 2>/dev/null; echo $?
./nofile 2>/dev/null; echo $?
: > plain; ./plain 2>/dev/null; echo $?
sh -c 'kill -TERM $$'; echo $?
