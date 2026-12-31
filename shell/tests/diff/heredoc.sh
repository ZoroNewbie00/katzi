name=world
cat <<END
hello $name $((1+1)) $(echo sub)
  "quotes" 'stay' \$literal
END
cat <<'END'
hello $name
END
cat <<-END
	tabbed
		more
	END
cat <<A; cat <<B
first
A
second
B
f() { cat <<X
in function $1
X
}
f one; f two
v=$(cat <<IN
inside sub
IN
)
echo "$v"
while read x; do echo "<$x>"; done <<L
l1
l2
L
