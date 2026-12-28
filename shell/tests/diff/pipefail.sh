false | true; echo $?
(exit 3) | (exit 0); echo $?
set -o pipefail 2>/dev/null || exit 0
false | true; echo $?
(exit 3) | (exit 4) | true; echo $?
true | true; echo $?
! false | true; echo $?
