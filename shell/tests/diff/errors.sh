(: ${u?boom}; echo no); [ $? -ne 0 ] && echo param-error
(readonly r=1; r=2; echo no); [ $? -ne 0 ] && echo ro-error
(for i in a; do readonly i; done; for i in b; do :; done; echo no); [ $? -ne 0 ] && echo ro-loop
(echo $((1/0)); echo no); [ $? -ne 0 ] && echo div
(eval 'if'; echo no); [ $? -ne 0 ] && echo eval-syntax
(. /nonexistent_zzz; echo no); [ $? -ne 0 ] && echo dot-missing
(shift 9; echo no); [ $? -ne 0 ] && echo shift
(exit abc; echo no); [ $? -ne 0 ] && echo exit-abc
(set -e; x=$(false); echo no); [ $? -ne 0 ] && echo sub-errexit
(set -u; echo ${q}; echo no); [ $? -ne 0 ] && echo braced-nounset
cd /nonexistent_zzz 2>/dev/null || echo cd-fail
export 1bad 2>/dev/null || echo not-reached
