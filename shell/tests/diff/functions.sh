greet() { echo "hi $1 ($#)"; }
greet bob alice
set -- outer
show() { echo "$1 $#"; set -- changed; echo "$1"; }
show inner x
echo "$1 $#"
ret() { return $1; echo no; }
ret 3; echo $?
ret 0; echo $?
last() { false; return; }
last; echo $?
count() { n=$1; [ $n -le 0 ] && return 0; echo $n; count $((n-1)); }
count 4
fact() { if [ $1 -le 1 ]; then echo 1; else echo $(( $1 * $(fact $(($1-1))) )); fi; }
fact 6
x=before
setx() { x=after; }
setx; echo $x
x=a; showx() { echo $x; }; x=tmp showx; echo $x
redir() { echo to-file; } > r.txt
redir; cat r.txt
sub() ( x=in-sub; echo $x )
sub; echo $x
redefine() { redefine() { echo second; }; echo first; }
redefine; redefine
loop() { for i in 1 2 3; do [ $i = 2 ] && return 7; echo $i; done; }
loop; echo $?
ls() { echo my-ls; }
ls
unset -f ls
greet() { echo replaced; }; greet
