set -e
g() { return 2; }
(g; echo no) && echo never || echo $?
(set -e; false; echo no); echo never
