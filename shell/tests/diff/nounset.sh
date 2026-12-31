set -u
x=1; echo $x ${y-ok} ${y:-ok2} $# "$@" $*
echo before
(echo $zzz; echo no) 2>/dev/null
echo sub-failed
echo $zzz
echo not-reached
