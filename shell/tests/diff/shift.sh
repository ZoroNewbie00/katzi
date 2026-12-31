set -- a b c d e
while [ $# -gt 0 ]; do echo $1; shift; done
set -- 1 2 3 4; shift 2; echo "$@"
shift 0; echo $#
set --; echo $#
(shift 3) 2>/dev/null; [ $? -ne 0 ] && echo bad-shift
