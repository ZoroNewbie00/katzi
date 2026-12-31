set -- -a -b val -cd -efoo file -x
while getopts ab:cde: o; do echo "$o ${OPTARG-none} $OPTIND"; done
echo "end $o $OPTIND"
shift $((OPTIND-1)); echo "$@"
p() { local o OPTIND=1; while getopts xy: o "$@"; do echo "$o:$OPTARG"; done; }
p -x -y 1; p -y2 -x
OPTIND=1
while getopts :a: o -q -a; do echo "$o $OPTARG"; done
OPTIND=1
while getopts a o -- -a -- -a; do echo "$o"; done; echo $OPTIND
OPTIND=1; getopts a o -z 2>/dev/null; echo "$o ${OPTARG-unset}"
OPTIND=1; getopts a o plain; echo $? $o $OPTIND
OPTIND=1; getopts ab o -ab; echo $o; getopts ab o -ab; echo $o; getopts ab o -ab; echo $? $OPTIND
