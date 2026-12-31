x=$(printf 'a\n\n\n'); echo "[$x]"
echo "$(echo "nested $(echo "deep $(echo deeper)")")"
echo `echo \`echo back\``
echo $(case x in (x) echo paren-pattern;; esac)
echo $( # comment with ) paren
echo after-comment)
a='$b'; b=no; echo $a "$a"
echo "a\$b\`c\\d\e"
echo a\
b
if true; then echo "x
y"; fi
for in in in; do echo $in; done
echo done fi then esac
{ echo brace; } && ( echo paren ) || echo no
f() { echo "$#:$*"; }; f "" ''  ; f $nothing
IFS=' :'; v='a : b::c'; set -- $v; echo $#; unset IFS
echo ${#?} ${#1}
x=abc; echo ${x#?}${x%?}
v='*'; echo "${v#\*}|end"
x=1; x=2 eval 'echo $x'; echo $x
var=outer; var=inner sh -c 'echo $var'; echo $var
true && { false; echo $?; }
! { false; } && echo ok
