for w in apple banana cherry 'a*b' '' x.c .hidden 5 Z; do
	case $w in
		a\*b) echo "$w: literal star" ;;
		a*) echo "$w: starts a" ;;
		banana|cherry) echo "$w: fruit" ;;
		'') echo "empty" ;;
		*.c) echo "$w: c file" ;;
		.*) echo "$w: dot" ;;
		[0-9]) echo "$w: digit" ;;
		(*) echo "$w: other" ;;
	esac
done
pat='a*'
case abc in $pat) echo var-pattern ;; esac
case abc in "$pat") echo no ;; *) echo quoted-is-literal ;; esac
case x in y) ;; esac; echo $?
case x in x) false ;; esac; echo $?
case x in
esac
echo $?
v=$(case a in a) echo inside-sub;; esac)
echo $v
