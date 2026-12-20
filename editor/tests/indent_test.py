# used AI for making the test
#
# drives the REAL slim binary in a pseudo terminal: types keys at it, saves with Ctrl-S, then compares the file with what vscode would give
# usage: python3 tests/indent_test.py [path/to/slim]    (run it from the editor/ folder, `make test` does that)
import fcntl, os, pty, select, struct, sys, tempfile, termios, time

SLIM = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./slim")
ENTER, LEFT, RIGHT, UP, DOWN, END, HOME = "\r", "\x1b[D", "\x1b[C", "\x1b[A", "\x1b[B", "\x1b[F", "\x1b[H"
SAVE, QUIT = "\x13", "\x11"

def tokens(keys):
    """a list of keys & strings -> one token per key press, so an escape sequence is never cut in half"""
    out = []
    for k in keys:
        if k in (LEFT, RIGHT, UP, DOWN, END, HOME) or k.startswith("\x1b[200~"):
            out.append(k)
        else:
            out.extend(k)
    return out

def drain(fd, wait=0.0):
    while select.select([fd], [], [], wait)[0]:
        try:
            if not os.read(fd, 65536): return
        except OSError:
            return

def run(name, initial, keys, rc=""):
    d = tempfile.mkdtemp()
    path = os.path.join(d, name)
    rcpath = os.path.join(d, "slimrc")
    open(path, "w").write(initial)
    open(rcpath, "w").write(rc)

    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0)) # slim asks for the size at startup, so it has to be there BEFORE the exec
    pid = os.fork()
    if pid == 0:
        os.setsid()
        fcntl.ioctl(slave, termios.TIOCSCTTY, 0)
        for n in (0, 1, 2): os.dup2(slave, n)
        os.chdir(d)
        env = {"TERM": "xterm", "SLIMRC": rcpath, "PATH": os.environ.get("PATH", "")} # SLIMRC so ~/.slimrc never leaks into a test
        for k in ("ASAN_OPTIONS", "UBSAN_OPTIONS"): # slim never frees at exit, so on the sanitizer build CI sets ASAN_OPTIONS=detect_leaks=0
            if k in os.environ: env[k] = os.environ[k]
        os.execve(SLIM, [SLIM, name], env)
    os.close(slave)
    drain(master, 0.3)

    for t in tokens(keys) + [SAVE, QUIT]:
        os.write(master, t.encode())
        drain(master, 0.002)

    deadline = time.time() + 5
    status = 0
    while time.time() < deadline:
        drain(master, 0.05)
        done, status = os.waitpid(pid, os.WNOHANG)
        if done: break
    else:
        os.kill(pid, 9); os.waitpid(pid, 0)
        return None # hung
    os.close(master)
    if status != 0: return None # crashed (or a sanitizer complained)
    return open(path).read()

# each case: name, file name (the extension picks the language), what the file starts as, the keys, what the file should end up as
# the file ends with a newline after the last row, the expected text leaves that out
C = []
def case(name, fname, initial, keys, want, rc=""):
    C.append((name, fname, initial, keys, want, rc))

# ---- brackets (any language, even with no highlighting) ----
case("for with a brace", "t.c", "", ["for(int i = 0; i < 10; i++) {", ENTER, "foo();", ENTER, "}"],
     "for(int i = 0; i < 10; i++) {\n    foo();\n}")
case("the screenshot, indent after {", "t.c", "", ["for(int i = 0; i < 10; i++) {", ENTER, "x"],
     "for(int i = 0; i < 10; i++) {\n    x")
case("nested braces", "t.c", "", ["if (a) {", ENTER, "if (b) {", ENTER, "x;", ENTER, "}", ENTER, "y;", ENTER, "}"],
     "if (a) {\n    if (b) {\n        x;\n    }\n    y;\n}")
case("else on the closing line", "t.c", "", ["if (a) {", ENTER, "b;", ENTER, "} else {", ENTER, "c;", ENTER, "}"],
     "if (a) {\n    b;\n} else {\n    c;\n}")
case("Enter inside {}", "t.c", "", ["int main() {}", LEFT, ENTER, "return 0;"],
     "int main() {\n    return 0;\n}")
case("Enter inside ()", "t.c", "", ["foo()", LEFT, ENTER, "a"],
     "foo(\n    a\n)")
case("Enter inside []", "t.js", "", ["x = []", LEFT, ENTER, "1"],
     "x = [\n    1\n]")
case("closer left of the cursor goes out", "t.c", "", ["{", ENTER, "foo();}", LEFT, ENTER],
     "{\n    foo();\n}")
case("round brackets over lines", "t.c", "", ["foo(", ENTER, "a,", ENTER, "b", ENTER, ")"],
     "foo(\n    a,\n    b\n)")
case("array over lines", "t.c", "", ["x = [", ENTER, "1,", ENTER, "2", ENTER, "]"],
     "x = [\n    1,\n    2\n]")
case("after a closing brace the next line stays out", "t.c", "", ["if(a){", ENTER, "b;", ENTER, "}", ENTER, "c;"],
     "if(a){\n    b;\n}\nc;")
case("json, no highlighting at all", "t.json", "", ["{", ENTER, '"a": [', ENTER, "1", ENTER, "]", ENTER, "}"],
     '{\n    "a": [\n        1\n    ]\n}')
case("a comment ending in { doesnt indent", "t.c", "", ["// foo {", ENTER, "bar"], "// foo {\nbar")
case("a { inside a string doesnt indent", "t.c", "", ['puts("{");', ENTER, "x"], 'puts("{");\nx')
case("trailing comment after the {", "t.c", "", ["if (a) { // why", ENTER, "x"], "if (a) { // why\n    x")
case("a } inside a string isnt a closer", "t.c", "", ["if (a) {", ENTER, 'puts("}");', ENTER, "}"],
     'if (a) {\n    puts("}");\n}')
case("a } in a comment isnt a closer", "t.c", "", ["if (a) {", ENTER, "/* } */", ENTER, "}"],
     "if (a) {\n    /* } */\n}")
case("rust lifetimes", "t.rs", "", ["fn f<'a>(x: &'a str) {", ENTER, "x"], "fn f<'a>(x: &'a str) {\n    x")

# ---- blank lines ----
case("Enter twice wipes the auto whitespace", "t.c", "", ["{", ENTER, ENTER, "x"], "{\n\n    x")
case("keeps the indent on real text lines", "t.c", "", ["{", ENTER, "x;", ENTER, "y;"], "{\n    x;\n    y;")
case("Enter at column 0 just pushes down", "t.c", "    foo();\n", [ENTER], "\n    foo();\n")

# ---- braceless statements ----
case("braceless if", "t.c", "", ["if (x)", ENTER, "foo();", ENTER, "bar();"], "if (x)\n    foo();\nbar();")
case("braceless if / else", "t.c", "", ["if (x)", ENTER, "foo();", ENTER, "else", ENTER, "bar();", ENTER, "baz();"],
     "if (x)\n    foo();\nelse\n    bar();\nbaz();")
case("nested braceless", "t.c", "", ["if (a)", ENTER, "if (b)", ENTER, "x;", ENTER, "y;"],
     "if (a)\n    if (b)\n        x;\ny;")
case("for / while braceless", "t.js", "", ["for (;;)", ENTER, "a();", ENTER, "while (x)", ENTER, "b();", ENTER, "c();"],
     "for (;;)\n    a();\nwhile (x)\n    b();\nc();")
case("a one line if doesnt indent", "t.c", "", ["if (x) foo();", ENTER, "bar();"], "if (x) foo();\nbar();")
case("unfinished condition doesnt indent", "t.c", "", ["if (a &&", ENTER, "b)"], "if (a &&\nb)")

# ---- switch ----
case("switch / case", "t.c", "", ["switch (x) {", ENTER, "case 1:", ENTER, "break;", ENTER, "case 2:", ENTER, "break;", ENTER, "}"],
     "switch (x) {\n    case 1:\n        break;\n    case 2:\n        break;\n}")
case("stacked case labels", "t.java", "", ["switch (x) {", ENTER, "case 1:", ENTER, "case 2:", ENTER, "f();", ENTER, "default:", ENTER, "g();", ENTER, "}"],
     "switch (x) {\n    case 1:\n    case 2:\n        f();\n    default:\n        g();\n}")
case("go switch", "t.go", "", ["switch x {", ENTER, "case 1:", ENTER, "a()", ENTER, "case 2:"],
     "switch x {\n    case 1:\n        a()\n    case 2:")

# ---- python ----
case("python colon", "t.py", "", ["def f(x):", ENTER, "if x:", ENTER, "return 1", ENTER, "else:", ENTER, "return 2"],
     "def f(x):\n    if x:\n        return 1\n    else:\n        return 2")
case("python return goes back out", "t.py", "", ["def f():", ENTER, "return 1", ENTER, "x"], "def f():\n    return 1\nx")
case("python else snaps back", "t.py", "", ["if a:", ENTER, "foo()", ENTER, "else:", ENTER, "bar()"], "if a:\n    foo()\nelse:\n    bar()")
case("python elif / except / finally", "t.py", "",
     ["try:", ENTER, "a()", ENTER, "except E:", ENTER, "b()", ENTER, "finally:", ENTER, "c()"],
     "try:\n    a()\nexcept E:\n    b()\nfinally:\n    c()")
case("python for / else", "t.py", "", ["for x in y:", ENTER, "a()", ENTER, "else:", ENTER, "b()"], "for x in y:\n    a()\nelse:\n    b()")
case("python dict over lines", "t.py", "", ["d = {", ENTER, "'a': 1,", ENTER, "'b': 2", ENTER, "}"], "d = {\n    'a': 1,\n    'b': 2\n}")
case("python nested", "t.py", "", ["class A:", ENTER, "def f(self):", ENTER, "pass", ENTER, "x"], "class A:\n    def f(self):\n        pass\n    x")

# ---- block comments ----
case("comment stars", "t.c", "", ["/**", ENTER, "doc", ENTER, "more"], "/**\n * doc\n * more")
case("comment between /** and */", "t.c", "", ["/***/", LEFT, LEFT, ENTER, "x"], "/**\n * x\n */")
case("after the comment ends", "t.c", "", ["/**", ENTER, "doc", ENTER, "*/", ENTER, "int x;"], "/**\n * doc\n * */\nint x;")
case("comment in a function", "t.js", "", ["function f() {", ENTER, "/* a", ENTER, "b"], "function f() {\n    /* a\n     * b")

# ---- the indent unit comes from the file ----
case("tabs in the file = tabs", "t.c", "void f() {\n\tx;\n}\n", [END, ENTER, "y;"], "void f() {\n\ty;\n\tx;\n}")
case("2 spaces in the file = 2 spaces", "t.js", "a {\n  b {\n    c;\n  }\n}\n", [DOWN, END, ENTER, "q;"], "a {\n  b {\n    q;\n    c;\n  }\n}")
case("tab unit for a nested block", "t.c", "void f() {\n\tif (a) {\n\t\tx;\n\t}\n}\n", [DOWN, END, ENTER, "if (b) {", ENTER, "y;"],
     "void f() {\n\tif (a) {\n\t\tif (b) {\n\t\t\ty;\n\t\tx;\n\t}\n}")
case("empty go file uses the rc (real tabs)", "t.go", "", ["func f() {", ENTER, "x", ENTER, "}"], "func f() {\n\tx\n}", rc="[go]\nsoft_tabs = off\n")
case("indent_width from the rc", "t.c", "", ["{", ENTER, "x"], "{\n  x", rc="indent_width = 2\n")

# ---- the old modes ----
case("keep mode only copies", "t.c", "", ["{", ENTER, "x;", ENTER, "y"], "{\nx;\ny", rc="auto_indent = keep\n")
case("keep mode copies existing indent", "t.c", "    a;\n", [END, ENTER, "b;"], "    a;\n    b;\n", rc="auto_indent = keep\n")
case("off does nothing", "t.c", "    a;\n", [END, ENTER, "b;"], "    a;\nb;\n", rc="auto_indent = off\n")
case("off: no snapping either", "t.c", "", ["{", ENTER, "}"], "{\n}", rc="auto_indent = off\n")

# ---- things that must not be touched ----
case("paste stays raw", "t.c", "", ["\x1b[200~if (a) {\n  b;\n}\x1b[201~"], "if (a) {\n  b;\n}")
case("typing } mid line doesnt snap", "t.c", "", ["{", ENTER, "x = {1}"], "{\n    x = {1}")
case("a stray } with nothing open", "t.c", "", ["    }"], "    }")
case("Enter inside the indent keeps the total", "t.c", "        x;\n", [RIGHT, RIGHT, ENTER], "  \n        x;\n")

def main():
    failed = 0
    for name, fname, initial, keys, want, rc in C:
        got = run(fname, initial, keys, rc)
        exp = want if want.endswith("\n") else want + "\n" # the file always ends with a newline after the last row
        if got != exp:
            failed += 1
            print(f"FAIL {name}\n   got  {got!r}\n   want {exp!r}")
    print(f"indent: {len(C) - failed}/{len(C)} passed")
    return failed != 0

sys.exit(main())
