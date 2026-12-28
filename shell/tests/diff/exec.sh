echo one
exec 3>log
echo into-three >&3
echo two
exec 3>&-
cat log
(exec echo replaced; echo no)
exec > out
echo hidden
exec >&2
cat out >&2
exec 2>&1
cat out
exec sh -c 'echo last; exit 5'
echo never
