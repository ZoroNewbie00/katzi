fizz() {
	i=1
	while [ $i -le 15 ]; do
		if [ $((i % 15)) -eq 0 ]; then echo FizzBuzz
		elif [ $((i % 3)) -eq 0 ]; then echo Fizz
		elif [ $((i % 5)) -eq 0 ]; then echo Buzz
		else echo $i
		fi
		i=$((i + 1))
	done
}
fizz | tr '\n' ' '; echo
gcd() { a=$1 b=$2; while [ $b -ne 0 ]; do t=$b; b=$((a % b)); a=$t; done; echo $a; }
gcd 1071 462
join() { sep=$1; shift; out=$1; shift; for x; do out="$out$sep$x"; done; echo "$out"; }
join , a b c
parse() {
	while [ $# -gt 0 ]; do
		case $1 in
		-v) verbose=1 ;;
		-n) name=$2; shift ;;
		--) shift; break ;;
		*) break ;;
		esac
		shift
	done
	echo "v=${verbose:-0} n=${name:-none} rest=$*"
}
parse -v -n bob -- x y
n=0; while read -r w; do n=$((n + ${#w})); done <<E
alpha
beta
E
echo $n
