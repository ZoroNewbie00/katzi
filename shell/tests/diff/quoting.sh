x='a   b'
echo $x
echo "$x"
y='*'
echo "$y"
e=
set -- $e; echo $#
set -- "$e"; echo $#
set -- "$@"; echo $#
set --; set -- "$@"; echo $#
set --; set -- x"$@"y; echo "$# $1"
set -- "a b" c; for i in "$@"; do echo "<$i>"; done
for i in $@; do echo "<$i>"; done
for i in "$*"; do echo "<$i>"; done
IFS=,; z='1,2,,3'; for i in $z; do echo "<$i>"; done
