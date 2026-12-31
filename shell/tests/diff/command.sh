command -v cd
command -v if
f() { :; }
command -v f
command -v nosuch_zzz; echo $?
echo() { :; }
command echo through
unset -f echo
: ${d:=set-by-colon}; echo $d
true; echo $?
export A=1 B; env | grep '^A='
umask 022; umask
