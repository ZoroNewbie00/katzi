a=1 b=$a; echo $b
HOME=/h; x=~; echo $x ~/y "~"
p=~:~/bin; echo $p
x="a  b"; y=$x; echo "$y"
x=*; echo "$x"
export E=1; E=2; sh -c 'echo $E'
F=tmp true; echo "[${F-}]"
G=kept :; echo $G
f() { echo $H; }; H=during f; echo "[${H-}]"
export X="a b"; sh -c 'echo "$X"'
unset X; sh -c 'echo "[${X-gone}]"'
