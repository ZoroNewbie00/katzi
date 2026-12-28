unset u; e=; s=value
echo "1:${u-def} 2:${u:-def} 3:${e-def} 4:${e:-def} 5:${s-def}"
echo "6:${u+alt} 7:${e+alt} 8:${e:+alt} 9:${s:+alt}"
echo "${u=assigned}"; echo "$u"
echo "${e:=filled}"; echo "$e"
echo ${#s} ${#e} ${#nothing}
p=/usr/local/lib/thing.tar.gz
echo ${p##*/}
echo ${p#*/}
echo ${p%.*}
echo ${p%%.*}
echo ${p%/*}
echo "${p#"/usr"}"
echo ${u:-$(echo from-sub)}
echo ${zz:-'a  b'} "${zz:-c  d}"
set -- a b c d e f g h i j k
echo $# ${10} ${11} $10
IFS=:; echo "$*"; unset IFS
for x in "$@"; do printf=$x; done; echo $printf
echo "$-" | { read f; case $f in *e*) echo has-e;; *) echo no-e;; esac; }
