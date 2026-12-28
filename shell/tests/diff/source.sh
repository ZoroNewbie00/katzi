cat > lib.sh <<'L'
lib_var=loaded
lib_fn() { echo from-lib $1; }
echo "args: $# $1"
return 3
echo no
L
set -- main1 main2
. ./lib.sh
echo $? $lib_var
lib_fn x
. ./lib.sh
echo $1
for i in 1 2; do . ./lib.sh >/dev/null; echo loop$i; done
