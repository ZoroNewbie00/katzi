echo $LINENO

echo $LINENO
if true; then
	echo $LINENO
fi
for i in 1; do
	echo $LINENO
done
cat <<E
line $LINENO
E
echo a \
	b
echo $LINENO
echo $((LINENO + 100))
x=$(echo $LINENO); echo $x
