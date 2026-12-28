if true; then echo yes; else echo no; fi
if false; then echo yes; else echo no; fi
if false; then :; elif true; then echo elif; else echo else; fi
if false; then echo x; fi
echo $?
if true; then false; fi
echo $?
if ! false; then echo negated; fi
if false || true && true; then echo chain; fi
if true
then
	echo multiline
fi > out
cat out
