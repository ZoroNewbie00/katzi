for i in 1 2 3; do case $i in 2) continue;; 3) break;; esac; echo $i; done
i=0; while [ $i -lt 5 ]; do i=$((i+1)); [ $i = 2 ] && continue; [ $i = 4 ] && break; echo $i; done
for i in 1 2; do { echo $i; break; }; done
for i in 1 2; do for j in a b; do break 99; done; echo no; done; echo out
break; echo $?
for i in 1 2; do if true; then continue; fi; echo no; done; echo $?
