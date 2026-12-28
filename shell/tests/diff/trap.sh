trap 'echo bye $?' EXIT
trap 'echo got-usr1' USR1
kill -USR1 $$
echo after
trap '' TERM
kill -TERM $$
echo survived
trap - TERM
(trap 'echo sub-exit' EXIT; echo in-sub)
(echo plain-sub)
f() { kill -USR1 $$; echo f-after; }
f
x=$(trap 'echo from-sub-trap' EXIT; echo body); echo "$x"
false
