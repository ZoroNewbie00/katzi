alias hi='echo hello'
hi there
alias e='echo ' w=WORLD
e w
alias echo='echo pre'
echo x
unalias echo
alias two='echo 1; echo 2'
two
alias chk='if true; then' end='; fi'
chk echo inside; fi
alias a1=a2 a2='echo chain'
a1
'hi' 2>/dev/null || echo quoted-not-expanded
x=1 hi
: | hi piped
f() { hi in-func; }
unalias hi
f
alias z=1
unalias -a
alias
unalias nothing 2>/dev/null || echo no-such
alias n=""
n
echo after
n echo hi
true && n
echo two
x=1 n
echo three $x
