trap 'echo int' INT
kill -INT $$
echo a $?
trap 'echo hup; x=changed' HUP
x=orig; kill -HUP $$; echo $x
trap 'false' USR2; true; kill -USR2 $$; echo $?
i=0
trap 'i=$((i+1))' USR1
while [ $i -lt 3 ]; do kill -USR1 $$; done; echo $i
sleep 1 &
p=$!
trap 'echo in-wait' ALRM
(sleep 0.2; kill -ALRM $$) &
wait $p; [ $? -gt 128 ] && echo interrupted
wait
f() { trap 'echo ret-trap' EXIT; }
f
echo end
