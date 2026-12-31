x=global y=global
f() { local x=in-f; local y; y=changed; echo $x $y; }
f; echo $x $y
a() { local v=from-a; b; echo after-b $v; }
b() { echo b-sees $v; v=set-by-b; }
v=top; a; echo $v
g() { local x="$1"; local z=$1; echo "[$x][$z]"; }
g 'two words'
unset n; h() { local n=1; }; h; echo ${n-unset}
r() { local d=$1; [ $d -gt 0 ] && r $((d-1)); echo -n $d; }; r 3; echo
k() { local x=first; local x=second; echo $x; }; k; echo $x
i() { local p q=2; p=1; echo $p$q; }; i; echo ${p-p-gone} ${q-q-gone}
