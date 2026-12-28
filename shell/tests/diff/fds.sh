cat 3<<E <&3
from fd three
E
echo one > f
exec 3<f
cat <&3
exec 3<&-
exec 3>g; sh -c 'echo inherited >&3'; exec 3>&-; cat g
{ sh -c 'echo nine >&9'; } 9>h; cat h
x=$(cat <<E
in sub
E
); echo $x
while read a <&4; do echo "[$a]"; done 4<<E
p
q
E
