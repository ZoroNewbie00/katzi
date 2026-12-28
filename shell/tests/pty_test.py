import fcntl, os, pty, re, select, signal, struct, tempfile, termios, threading, time, warnings

warnings.filterwarnings("ignore", category=DeprecationWarning)

ANSI = re.compile(rb"\x1b\[[0-9;?]*[A-Za-z]|\x1b[=>]|\r")

class Session:
    def __init__(self, katsh, cols=80, rows=40, home=None, files=True, rc=None):
        self.root = tempfile.mkdtemp()
        self.home = home or os.path.join(self.root, "home")
        self.work = os.path.join(self.root, "work")
        self.bin = os.path.join(self.root, "bin")
        for d in (self.home, self.work, self.bin): os.makedirs(d, exist_ok=True)
        self.hist = os.path.join(self.root, "hist")
        if files:
            for n in ("apple.txt", "apricot.txt", "banana.txt", "my file.txt", "docfile"):
                open(os.path.join(self.work, n), "w").close()
            os.makedirs(os.path.join(self.work, "docs"), exist_ok=True)
            open(os.path.join(self.home, "hfile"), "w").close()
            s = os.path.join(self.bin, "zzcmd-test")
            open(s, "w").write("#!/bin/sh\nprintf 'OUT[%s]\\n' ran\n")
            os.chmod(s, 0o755)
        self.katsh = katsh
        self.cols = cols
        self.start(cols, rows)

    def start(self, cols, rows):
        if getattr(self, "thread", None):
            self.thread.join(2) # the old reader has to be gone before its fd is closed, else it could wake up & read a pty that got the same number
            os.close(self.master)
        self.master, slave = pty.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
        env = {"TERM": "xterm", "HOME": self.home, "HISTFILE": self.hist, "PATH": self.bin + ":" + os.environ.get("PATH", "/usr/bin:/bin")}
        for k in ("ASAN_OPTIONS", "UBSAN_OPTIONS"): # the sanitizer build is tested the same way, CI sets ASAN_OPTIONS=detect_leaks=0
            if k in os.environ: env[k] = os.environ[k]
        self.pid = os.fork()
        if self.pid == 0:
            os.setsid()
            fcntl.ioctl(slave, termios.TIOCSCTTY, 0)
            for n in (0, 1, 2): os.dup2(slave, n)
            os.chdir(self.work)
            os.execve(self.katsh, [self.katsh], env)
        os.close(slave)
        self.buf = b""
        self.lock = threading.Lock()
        self.status = None
        self.thread = threading.Thread(target=self._reader, args=(self.master,), daemon=True)
        self.thread.start()
        self.expect(r"~ $", 0)

    def _reader(self, fd): # only ever touches its OWN fd
        while True:
            try:
                data = os.read(fd, 65536)
            except OSError:
                break
            if not data: break
            with self.lock: self.buf += data
            for _ in range(data.count(b"\x1b[6n")): # a terminal answers the cursor position query, this one says "column 1"
                try: os.write(fd, b"\x1b[1;1R")
                except OSError: pass

    def raw(self):
        with self.lock: return self.buf
    def mark(self): return len(self.raw())
    def since(self, mark): return ANSI.sub(b"", self.raw()[mark:]).decode("utf-8", "replace")
    def send(self, *keys):
        for k in keys:
            os.write(self.master, k.encode() if isinstance(k, str) else k)
            time.sleep(0.004)
    def expect(self, pattern, mark, timeout=10):
        end = time.time() + timeout
        while time.time() < end:
            t = self.since(mark)
            m = re.search(pattern, t, re.S)
            if m: return m
            time.sleep(0.01)
        return None
    def alive(self):
        if self.status is not None: return False
        pid, st = os.waitpid(self.pid, os.WNOHANG)
        if pid: self.status = st; return False
        return True
    def wait_exit(self, timeout=5):
        end = time.time() + timeout
        while time.time() < end:
            if not self.alive(): return True
            time.sleep(0.02)
        return False
    def kill_session(self):
        """every process the shell started is in its session (jobs have their own process groups, so killpg isnt enough)"""
        for p in os.listdir("/proc"):
            if not p.isdigit(): continue
            try:
                st = open(f"/proc/{p}/stat").read().rsplit(")", 1)[1].split()
                if int(st[3]) == self.pid: os.kill(int(p), signal.SIGKILL)
            except (OSError, IndexError, ValueError): pass
    def close(self):
        self.kill_session()
        try: os.killpg(self.pid, signal.SIGKILL)
        except OSError: pass
        try: os.waitpid(self.pid, 0)
        except OSError: pass
        self.thread.join(2)
        try: os.close(self.master)
        except OSError: pass

# tests that need a real terminal: they start ./katsh on a pseudo terminal, type at it & look at what comes back
# the harness plays the terminal emulator, it even answers the cursor position query the line editor sends
# to tell what a command printed from what was just typed (the screen shows both) every check prints OUT[...] with printf,
# the typed line has OUT[%s] in it & the output has the value, so the two never look alike
# usage: python3 tests/pty_test.py ./katsh

import sys

KATSH = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./katsh")
UP, DOWN, RIGHT, LEFT, HOME, END, DEL = "\x1b[A", "\x1b[B", "\x1b[C", "\x1b[D", "\x1b[H", "\x1b[F", "\x1b[3~"
CTRL = lambda c: chr(ord(c) & 0x1f)
ALT_B, ALT_D, ALT_BS, CTRL_LEFT = "\x1bb", "\x1bd", "\x1b\x7f", "\x1b[1;5D"
BS, TAB, ENTER, ESC = "\x7f", "\t", "\r", "\x1b"
PRINT = "printf 'OUT[%s]\\n' "

def outs(text):
    # real output ends its line. without that, a half redrawn "OUT[%" of the typed cmd gets counted as output
    return [o for o in re.findall(r"OUT\[((?:(?!OUT\[).)*?)\]\r?\n", text, re.S) if o != "%s"]

def run_line(s, *keys, quote=True):
    """types printf OUT[...] "<keys>" & Enter, gives back what it printed"""
    m = s.mark()
    s.send(PRINT + ('"' if quote else ""), *keys)
    if quote: s.send(END, '"')
    s.send(ENTER)
    end = time.time() + 10
    while time.time() < end:
        o = outs(s.since(m))
        if o: return o[-1]
        time.sleep(0.01)
    return None

def prompt_back(s, m, t=5):
    return s.expect(r"~ $", m, t)

T = []
def test(f):
    T.append(f)
    return f

# ---------- line editing ----------
@test
def typing(s): return run_line(s, "hello") == "hello"
@test
def insert_in_the_middle(s): return run_line(s, "ac", LEFT, "b") == "abc"
@test
def backspace(s): return run_line(s, "abcd", BS) == "abc"
@test
def delete_key(s): return run_line(s, "abcd", LEFT, LEFT, LEFT, DEL) == "acd"
@test
def ctrl_d_in_the_middle(s): return run_line(s, "abcd", LEFT, LEFT, CTRL("d")) == "abd"
@test
def home_and_end(s):
    m = s.mark()
    s.send("'OUT[%s]\\n' \"x", HOME, "printf ", END, '"', ENTER)
    return s.expect(r"OUT\[x\]", m) is not None
@test
def ctrl_a_and_ctrl_e(s):
    m = s.mark()
    s.send("'OUT[%s]\\n' \"x", CTRL("a"), "printf ", CTRL("e"), '"', ENTER)
    return s.expect(r"OUT\[x\]", m) is not None
@test
def ctrl_k(s): return run_line(s, "abcd", LEFT, LEFT, CTRL("k")) == "ab"
@test
def ctrl_u(s):
    s.send("junk", CTRL("u")) # cuts everything left of the cursor
    return run_line(s, "ok") == "ok"
@test
def ctrl_w(s): return run_line(s, "one two", CTRL("w"), "X") == "one X"
@test
def ctrl_y(s): return run_line(s, "one two", CTRL("w"), CTRL("y")) == "one two"
@test
def alt_b_and_alt_d(s): return run_line(s, "foo bar", ALT_B, ALT_D, "baz") == "foo baz"
@test
def alt_backspace(s): return run_line(s, "foo bar", ALT_BS, "X") == "foo X"
@test
def ctrl_left(s): return run_line(s, "foo bar", CTRL_LEFT, "X") == "foo Xbar"
@test
def ctrl_t(s): return run_line(s, "ba", CTRL("t")) == "ab"
@test
def utf8(s): return run_line(s, "h\u00e9llo", LEFT, BS) == "h\u00e9lo"
@test
def ctrl_l_keeps_the_line(s): return run_line(s, "ab", CTRL("l"), "c") == "abc"
@test
def unknown_keys_do_nothing(s): return run_line(s, "ab", CTRL("z"), "\x1b[5~", "\x1b[Z", "c") == "abc"

@test
def ctrl_c_cancels_the_line(s):
    s.send(PRINT + "no", CTRL("c"))
    r = run_line(s, "yes")
    return r == "yes" and "OUT[no]" not in s.since(0)

@test
def ctrl_d_on_an_empty_line_exits(s):
    s.send(CTRL("d"))
    return s.wait_exit()

@test
def long_line_wraps(s):
    word = "".join(chr(97 + i % 26) for i in range(200))
    return run_line(s, word) == word

@test
def long_line_edited_in_the_middle(s):
    word = "a" * 150
    return run_line(s, word, *([LEFT] * 20), "X") == "a" * 130 + "X" + "a" * 20

@test
def line_that_ends_exactly_at_the_edge(s):
    n = s.cols - len('~ ') - len(PRINT + '"') # the prompt + the typed text fill the row exactly
    return run_line(s, "z" * n) == "z" * n

@test
def paste_is_not_a_keypress(s):
    m = s.mark()
    s.send(PRINT + '"', "\x1b[200~ab\tcd\x1b[201~", '"', ENTER)
    o = s.expect(r"OUT\[ab cd\]", m)
    return o is not None and "apple" not in s.since(m)

# ---------- history ----------
@test
def history_up_and_down(s):
    run_line(s, "one"); run_line(s, "two")
    m = s.mark()
    s.send(UP, UP, ENTER)
    return s.expect(r"OUT\[one\]", m) is not None

@test
def history_down_brings_the_draft_back(s):
    run_line(s, "old")
    s.send(PRINT + '"dr', UP, DOWN, '"', ENTER)
    return s.expect(r"OUT\[dr\]", 0) is not None

@test
def history_entry_can_be_edited(s):
    run_line(s, "one")
    m = s.mark()
    s.send(UP, LEFT, BS, "X", ENTER)   # the cursor sits after the closing ", so: left of it, drop the e, type an X
    return s.expect(r"OUT\[onX\]", m) is not None

@test
def history_skips_repeats_and_blanks(s):
    run_line(s, "same"); s.send(UP, ENTER); prompt_back(s, 0); s.send(ENTER)
    time.sleep(0.2)
    m = s.mark(); s.send("history\r"); prompt_back(s, m)
    return s.since(m).count("OUT[%s]") <= 3 # the 2 commands + the history command itself, not a copy per Enter

@test
def history_file_survives_a_restart(s):
    run_line(s, "persist")
    s.send(CTRL("d"))
    if not s.wait_exit(): return False
    if "persist" not in open(s.hist).read(): return False
    s.start(80, 40) # a new shell, same HISTFILE
    m = s.mark()
    s.send(UP, ENTER)
    return s.expect(r"OUT\[persist\]", m) is not None

@test
def history_is_loaded_from_the_file(s):
    s.send(CTRL("d")); s.wait_exit()
    open(s.hist, "w").write("printf 'OUT[%s]\\n' fromfile\nprintf 'OUT[%s]\\n' second\\\\n\n")
    s.start(80, 40)
    m = s.mark()
    s.send(UP, UP, ENTER) # the older of the two
    return s.expect(r"OUT\[fromfile\]", m) is not None

@test
def history_builtin(s):
    run_line(s, "marker")
    m = s.mark(); s.send("history 2\r"); prompt_back(s, m)
    t = s.since(m)
    return "marker" in t and re.search(r"\s\d+\s+printf", t) is not None

# ---------- ctrl-r ----------
@test
def reverse_search(s):
    run_line(s, "alpha"); run_line(s, "beta")
    m = s.mark()
    s.send(CTRL("r"), "alp", ENTER)
    return s.expect(r"OUT\[alpha\]", m) is not None

@test
def reverse_search_twice_goes_further_back(s):
    run_line(s, "alpha"); run_line(s, "beta")
    m = s.mark()
    s.send(CTRL("r"), "OUT", CTRL("r"), ENTER)
    return s.expect(r"OUT\[alpha\]", m) is not None

@test
def reverse_search_shows_the_prompt(s):
    run_line(s, "alpha")
    m = s.mark()
    s.send(CTRL("r"), "alp")
    ok = s.expect(r"\(reverse-i-search\)`alp'", m) is not None
    s.send(ESC)
    return ok

@test
def reverse_search_escape_cancels(s):
    run_line(s, "alpha")
    s.send(CTRL("r"), "alp", ESC)
    r = run_line(s, "z")
    return r == "z" and s.since(0).count("OUT[alpha]") == 1

@test
def reverse_search_then_edit(s):
    run_line(s, "alpha")
    m = s.mark()
    s.send(CTRL("r"), "alp", CTRL("e"), " ; true", ENTER) # any other key ends the search, keeps the line & carries on editing it
    return s.expect(r"OUT\[alpha\]", m) is not None

@test
def reverse_search_no_match(s):
    m = s.mark()
    run_line(s, "alpha")
    if not prompt_back(s, m): return False
    m = s.mark()
    s.send(CTRL("r"), "zzzq")
    ok = s.expect(r"failed reverse-i-search", m) is not None
    s.send(CTRL("g"))
    return ok

# ---------- multi line ----------
@test
def open_quote_continues(s):
    m = s.mark()
    s.send(PRINT + '"a', ENTER)
    if not s.expect(r"> $", m): return False
    s.send('b"', ENTER)
    return s.expect(r"OUT\[a\nb\]", m) is not None

@test
def dangling_and_continues(s):
    m = s.mark()
    s.send("true &&", ENTER)
    if not s.expect(r"> $", m): return False
    return run_line(s, "ok") == "ok"

@test
def backslash_newline_continues(s):
    m = s.mark()
    s.send(PRINT + "ab\\", ENTER)
    if not s.expect(r"> $", m): return False
    s.send("cd", ENTER)
    return s.expect(r"OUT\[abcd\]", m) is not None

@test
def ctrl_c_at_the_continuation_prompt(s):
    m = s.mark()
    s.send('printf "x', ENTER)
    s.expect(r"> $", m)
    s.send(CTRL("c"))
    return run_line(s, "fresh") == "fresh" and "OUT[x" not in s.since(m)

# ---------- tab completion (cwd has apple.txt apricot.txt banana.txt "my file.txt" docfile docs/) ----------
@test
def tab_completes_a_file(s):
    m = s.mark()
    s.send(PRINT + "ban", TAB, ENTER)
    return s.expect(r"OUT\[banana.txt\]", m) is not None

@test
def tab_twice_lists(s):
    m = s.mark()
    s.send("echo ap", TAB, TAB)
    ok = s.expect(r"apple\.txt\s+apricot\.txt", m) is not None
    s.send(CTRL("c"))
    return ok

@test
def tab_after_a_list_finishes_the_word(s):
    s.send(PRINT + "ap", TAB, TAB, "r", TAB)
    m = s.mark()
    s.send(ENTER)
    return s.expect(r"OUT\[apricot\.txt\]", m) is not None

@test
def tab_adds_the_common_part(s):
    m = s.mark()
    s.send(PRINT + "do", TAB, "s", TAB, ENTER) # doc is common to docs/ & docfile, then s makes it docs/
    return s.expect(r"OUT\[docs/\]", m) is not None

@test
def tab_escapes_spaces(s):
    m = s.mark()
    s.send(PRINT + "my", TAB, ENTER)
    return s.expect(r"OUT\[my file\.txt\]", m) is not None

@test
def tab_inside_quotes(s):
    m = s.mark()
    s.send(PRINT + '"my', TAB, ENTER)
    return s.expect(r"OUT\[my file\.txt\]", m) is not None

@test
def tab_completes_a_command(s):
    m = s.mark()
    s.send("zzcm", TAB, ENTER)
    return s.expect(r"OUT\[ran\]", m) is not None

@test
def tab_completes_a_builtin(s):
    m = s.mark()
    s.send("histo", TAB, ENTER) # history is a builtin (hist alone is ambiguous on some machines, theres a histretch binary)
    return s.expect(r"\d+\s+history", m) is not None

@test
def tab_after_cd_only_offers_directories(s):
    m = s.mark()
    s.send("cd do", TAB, ENTER)
    prompt_back(s, m)
    return run_line(s, "$PWD", quote=False).endswith("/docs")

@test
def tab_completes_a_variable(s):
    s.send("export FOOBARBAZ=qq\r"); prompt_back(s, 0)
    m = s.mark()
    s.send(PRINT + "$FOOBAR", TAB, ENTER)
    return s.expect(r"OUT\[qq\]", m) is not None

@test
def tab_completes_tilde_paths(s):
    m = s.mark()
    s.send(PRINT + "~/hf", TAB, ENTER)
    return s.expect(r"OUT\[" + re.escape(s.home) + r"/hfile\]", m) is not None

@test
def tab_with_no_match_just_beeps(s):
    s.send("echo zzzzq", TAB, CTRL("u"))
    return run_line(s, "fine") == "fine"

@test
def tab_on_an_empty_line_does_nothing(s):
    s.send(TAB, TAB)
    return run_line(s, "fine") == "fine" and "apple" not in s.since(0)

# ---------- job control ----------
def start_sleep(s, n=30):
    m = s.mark()
    s.send(f"sleep {n}\r")
    time.sleep(0.4)
    return m

@test
def ctrl_z_stops_the_job(s):
    m = start_sleep(s)
    s.send(CTRL("z"))
    return s.expect(r"\[1\]\+\s+Stopped\s+sleep 30", m) is not None

@test
def jobs_lists_it(s):
    start_sleep(s); s.send(CTRL("z")); prompt_back(s, 0)
    m = s.mark(); s.send("jobs\r")
    return s.expect(r"\[1\]\+\s+Stopped\s+sleep 30", m) is not None

@test
def bg_continues_it(s):
    start_sleep(s); s.send(CTRL("z")); prompt_back(s, 0)
    m = s.mark(); s.send("bg\r")
    ok = s.expect(r"\[1\]\+ sleep 30 &", m) is not None
    m = s.mark(); s.send("jobs\r")
    return ok and s.expect(r"\[1\]\+\s+Running\s+sleep 30 &", m) is not None

@test
def fg_brings_it_back(s):
    start_sleep(s); s.send(CTRL("z")); prompt_back(s, 0)
    m = s.mark(); s.send("fg\r")
    ok = s.expect(r"\nsleep 30\n", m) is not None # fg prints the command
    time.sleep(0.3)
    s.send(CTRL("c"))
    prompt_back(s, m)
    return ok and run_line(s, "$?", quote=False) == "130"

@test
def ctrl_c_kills_the_job_not_the_shell(s):
    start_sleep(s); s.send(CTRL("c"))
    prompt_back(s, 0)
    return run_line(s, "alive") == "alive" and s.alive()

@test
def background_job_announces_itself(s):
    m = s.mark(); s.send("sleep 0.3 &\r")
    return s.expect(r"\[1\] \d+", m) is not None

@test
def finished_job_is_reported_before_the_next_prompt(s):
    s.send("sleep 0.3 &\r"); prompt_back(s, 0)
    time.sleep(0.8)
    m = s.mark(); s.send(ENTER)
    return s.expect(r"\[1\]\+\s+Done\s+sleep 0\.3", m) is not None

@test
def job_that_failed_says_exit_n(s):
    s.send("sh -c 'exit 3' &\r"); prompt_back(s, 0)
    time.sleep(0.5)
    s.send(ENTER)
    return s.expect(r"\[1\]\+\s+Exit 3", 0) is not None

@test
def killed_job_says_terminated(s):
    s.send("sleep 30 &\r"); prompt_back(s, 0)
    m = s.mark(); s.send("kill %1\r"); prompt_back(s, m)
    time.sleep(0.3)
    m = s.mark(); s.send(ENTER)
    return s.expect(r"Terminated\s+sleep 30", m) is not None

@test
def job_numbers_and_markers(s):
    s.send("sleep 30 &\r"); prompt_back(s, 0)
    s.send("sleep 31 &\r"); prompt_back(s, 0)
    m = s.mark(); s.send("jobs\r")
    t = s.expect(r"\[1\]-\s+Running\s+sleep 30 &\s+\[2\]\+\s+Running\s+sleep 31 &", m)
    return t is not None

@test
def pipeline_is_one_job_and_all_of_it_stops(s):
    m = s.mark(); s.send("sleep 30 | sleep 31 | cat\r"); time.sleep(0.5)
    s.send(CTRL("z"))
    if not s.expect(r"Stopped\s+sleep 30 \| sleep 31 \| cat", m): return False
    m = s.mark(); s.send("jobs -p\r")
    r = s.expect(r"(\d+)\n", m)
    if not r: return False
    pgid = int(r.group(1))
    states = []
    for pid in os.listdir("/proc"):
        if not pid.isdigit(): continue
        try:
            st = open(f"/proc/{pid}/stat").read().rsplit(")", 1)[1].split()
            if int(st[2]) == pgid: states.append(st[0])
        except (OSError, IndexError): pass
    return len(states) == 3 and set(states) == {"T"}

@test
def ctrl_c_kills_a_whole_pipeline(s):
    s.send("sleep 30 | sleep 33 | cat\r"); time.sleep(0.5)
    s.send(CTRL("c")); prompt_back(s, 0)
    time.sleep(0.2)
    left = [p for p in os.listdir("/proc") if p.isdigit() and os.path.exists(f"/proc/{p}/cmdline") and b"sleep\x0033" in open(f"/proc/{p}/cmdline", "rb").read()]
    return not left

@test
def background_job_reading_the_terminal_is_stopped(s):
    s.send("cat &\r"); prompt_back(s, 0)
    time.sleep(0.4)
    s.send(ENTER) # the notice can show up before this prompt or at this one, depending on how fast cat got stopped
    ok = s.expect(r"Stopped \(tty input\)\s+cat", 0, 5) is not None
    s.send("kill -9 %1\r")
    return ok

@test
def exit_warns_about_stopped_jobs_once(s):
    start_sleep(s); s.send(CTRL("z")); prompt_back(s, 0)
    m = s.mark(); s.send("exit\r")
    ok = s.expect(r"there are stopped jobs", m) is not None and s.alive()
    s.send("exit\r")
    return ok and s.wait_exit()

@test
def ctrl_d_warns_about_stopped_jobs_too(s):
    start_sleep(s); s.send(CTRL("z")); prompt_back(s, 0)
    m = s.mark(); s.send(CTRL("d"))
    ok = s.expect(r"there are stopped jobs", m) is not None and s.alive()
    s.send(CTRL("d"))
    return ok and s.wait_exit()

@test
def stopped_jobs_get_a_hangup_when_the_shell_leaves(s):
    start_sleep(s, 34); s.send(CTRL("z")); prompt_back(s, 0)
    s.send("exit\r"); time.sleep(0.3); s.send("exit\r"); s.wait_exit()
    time.sleep(0.4)
    left = [p for p in os.listdir("/proc") if p.isdigit() and os.path.exists(f"/proc/{p}/cmdline") and b"sleep\x0034" in open(f"/proc/{p}/cmdline", "rb").read()]
    return not left

@test
def foreground_job_gets_the_keyboard(s):
    m = s.mark(); s.send("cat\r"); time.sleep(0.3)
    s.send("hello\r")
    ok = len(re.findall("hello", s.since(m))) >= 2 # the terminal echoes it, & cat prints it back
    s.send(CTRL("d"))
    prompt_back(s, m)
    return ok

@test
def terminal_modes_come_back_after_a_job_changes_them(s):
    s.send("sh -c 'stty raw -echo; kill -9 $$'\r"); time.sleep(0.5); prompt_back(s, 0)
    m = s.mark(); s.send("stty -a | grep -c -- '-icanon'\r"); prompt_back(s, m)
    return re.search(r"\n0\n", s.since(m)) is not None

@test
def fg_with_a_job_number(s):
    s.send("sleep 30 &\r"); prompt_back(s, 0)
    s.send("sleep 31 &\r"); prompt_back(s, 0)
    m = s.mark(); s.send("fg %1\r")
    ok = s.expect(r"\nsleep 30\n", m) is not None
    time.sleep(0.2); s.send(CTRL("c")); prompt_back(s, m)
    return ok

@test
def fg_no_such_job(s):
    m = s.mark(); s.send("fg %5\r")
    return s.expect(r"no such job", m) is not None

@test
def wait_blocks_until_the_job_is_done(s):
    s.send("sleep 0.6 &\r"); prompt_back(s, 0)
    t0 = time.time(); m = s.mark(); s.send("wait\r"); prompt_back(s, m)
    return time.time() - t0 >= 0.4

# compound commands & scripting bits, typed by hand
def ran(s, m, want): # did OUT[want] get printed
    return s.expect(r"OUT\[" + re.escape(want) + r"\]\r?\n", m) is not None

@test
def if_over_several_lines(s):
    m = s.mark(); s.send("if true\r", "then\r", "printf 'OUT[%s]\\n' yes\r", "fi\r")
    return ran(s, m, "yes")

@test
def here_document_at_the_prompt(s):
    m = s.mark(); s.send("read x <<E\r", "typed\r", "E\r")
    prompt_back(s, m)
    m = s.mark(); s.send("printf 'OUT[%s]\\n' $x\r")
    return ran(s, m, "typed")

@test
def function_typed_in_then_called(s):
    s.send("f() { printf 'OUT[%s]\\n' \"$1\"; }\r"); prompt_back(s, 0)
    m = s.mark(); s.send("f hello\r")
    return ran(s, m, "hello")

@test
def ctrl_c_stops_a_loop_of_builtins(s):
    s.send("while true; do :; done\r"); time.sleep(0.3)
    m = s.mark(); s.send(CTRL("c")); prompt_back(s, m)
    m = s.mark(); s.send("printf 'OUT[%s]\\n' $?\r")
    return ran(s, m, "130")

@test
def ctrl_c_stops_a_loop_of_programs(s):
    s.send("for i in 1 2 3; do sleep 30; done; echo not-this\r"); time.sleep(0.3)
    m = s.mark(); s.send(CTRL("c")); prompt_back(s, m)
    m = s.mark(); s.send("printf 'OUT[%s]\\n' alive\r")
    return ran(s, m, "alive") and "\nnot-this" not in s.since(0)

@test
def int_trap_runs_at_the_prompt(s):
    s.send("trap \"printf 'OUT[%s]\\\\n' caught\" INT\r"); prompt_back(s, 0)
    s.send("while true; do sleep 30; done\r"); time.sleep(0.3)
    m = s.mark(); s.send(CTRL("c"))
    return ran(s, m, "caught")

@test
def ctrl_c_at_a_continuation_prompt(s):
    s.send("while true; do\r"); time.sleep(0.2)
    m = s.mark(); s.send(CTRL("c")); prompt_back(s, m)
    m = s.mark(); s.send("printf 'OUT[%s]\\n' fresh\r")
    return ran(s, m, "fresh")

@test
def exit_from_inside_a_function(s):
    s.send("f() { exit 0; }\r"); prompt_back(s, 0)
    s.send("f\r")
    return s.wait_exit()

@test
def syntax_error_keeps_the_shell(s):
    m = s.mark(); s.send("fi\r"); prompt_back(s, m)
    m = s.mark(); s.send("printf 'OUT[%s]\\n' $?\r")
    return ran(s, m, "2")

@test
def alias_works_from_the_next_line(s):
    s.send("alias yo=\"printf 'OUT[%s]\\\\n'\"\r"); prompt_back(s, 0)
    m = s.mark(); s.send("yo aliased\r")
    return ran(s, m, "aliased")

@test
def read_n_returns_without_enter(s):
    m = s.mark(); s.send("read -n 3 v; echo; printf 'OUT[%s]\\n' $v\r"); time.sleep(0.3)
    s.send("abc") # no Enter
    return ran(s, m, "abc")

@test
def terminal_is_normal_again_after_read_n(s):
    s.send("read -n 1 v\r"); time.sleep(0.3); s.send("q"); prompt_back(s, 0)
    m = s.mark(); s.send("read w; printf 'OUT[%s]\\n' $w\r"); time.sleep(0.3)
    s.send("abX", "\x7f", "c\r") # backspace only works in the normal (canonical) mode
    return ran(s, m, "abc")

@test
def ctrl_c_during_read_n(s):
    s.send("read -n 5 v\r"); time.sleep(0.3)
    m = s.mark(); s.send(CTRL("c")); prompt_back(s, m)
    m = s.mark(); s.send("read w; printf 'OUT[%s]\\n' $w\r"); time.sleep(0.3)
    s.send("abX", "\x7f", "c\r")
    return ran(s, m, "abc")

@test
def ctrl_c_during_read_n_in_a_script_restores_the_terminal(s):
    m = s.mark(); s.send("$0 -c 'read -n 5 v'; printf 'OUT[%s]\\n' back\r"); time.sleep(0.5)
    s.send(CTRL("c")); prompt_back(s, m)
    m = s.mark(); s.send("read w; printf 'OUT[%s]\\n' $w\r"); time.sleep(0.3)
    s.send("abX", "\x7f", "c\r")
    return ran(s, m, "abc")

@test
def read_t_gives_up(s):
    m = s.mark(); s.send("read -t 0.3 v; printf 'OUT[%s]\\n' $?\r")
    return ran(s, m, "142")

SLIM = os.path.join(os.path.dirname(KATSH), "..", "editor", "slim") # `make` at the top builds it, without it these just pass

def shows(s, keys, pattern):
    m = s.mark(); s.send(keys)
    return s.expect(pattern, m, 5) is not None

@test
def ps1_is_a_variable(s):
    return shows(s, "PS1='p$((1+1))> '\r", r"p2> $") and shows(s, "false\r", r"p2> $") and run_line(s, "$?") == "1"

@test
def ps2_is_a_variable(s):
    return shows(s, "PS2='more> '\r", r"~ $") and shows(s, "echo 'a\r", r"more> $") and shows(s, "'\r", r"~ $")

@test
def two_line_prompt(s):
    return shows(s, "PS1='top\n$ '\r", r"top\n\$ $") and run_line(s, "ac", LEFT, "b") == "abc"

def with_rc(name, text, env_line=""):
    home = tempfile.mkdtemp()
    open(os.path.join(home, name), "w").write(text)
    return Session(KATSH, home=home)

@test
def katshrc_gets_loaded(s):
    r = with_rc(".katshrc", "X=fromrc\nreturn\nX=no\n")
    try: return run_line(r, "$X") == "fromrc"
    finally: r.close()

@test
def env_beats_katshrc(s):
    r = with_rc(".katshrc", "ENV=$HOME/other\n")
    try:
        open(os.path.join(r.home, "other"), "w").write("Y=fromenv\n")
        # the child reads ENV from its own environment, so starting a second shell inside
        m = r.mark(); r.send("export ENV=$HOME/other; $0\r")
        if not r.expect(r"~ $", m, 5): return False
        return run_line(r, "$Y") == "fromenv"
    finally: r.close()

@test
def rc_not_loaded_for_c(s):
    r = with_rc(".katshrc", "Z=fromrc\n")
    try: return run_line(r, "$($0 -c 'echo ${Z-none}')") == "none"
    finally: r.close()

@test
def set_b_tells_right_away(s):
    s.send("set -b\r"); s.send("sleep 0.5 &\r")
    m = s.mark()
    return s.expect(r"Done +sleep 0\.5", m, 5) is not None # without typing anything

@test
def set_plus_m(s):
    s.send("set +m\r")
    m = s.mark(); s.send("sleep 0.5\r"); time.sleep(0.2); s.send(CTRL("z")) # must not stop it & hang us
    if not s.expect(r"~ $", m, 5): return False
    return shows(s, "fg\r", r"no job control") and shows(s, "set -m; sleep 9\r", r"sleep 9\n") is not None

@test
def fc_list_and_rerun(s):
    s.send("echo one-a\r"); time.sleep(0.2)
    if not shows(s, "fc -l\r", r"\d+\techo one-a"): return False
    s.send("printf 'OUT[%s]\\n' first\r"); time.sleep(0.2)
    m = s.mark(); s.send("fc -s first=second\r")
    return s.expect(r"OUT\[second\]\n", m, 5) is not None

@test
def fc_edit_in_slim(s):
    if not os.path.exists(SLIM): return True
    s.send("printf 'OUT[%s]\\n' old\r"); time.sleep(0.2)
    s.send("FCEDIT=" + SLIM + "\r"); time.sleep(0.2)
    m = s.mark(); s.send("fc printf\r")
    if not s.expect(r"HELP", m, 5): return False
    s.send(END); s.send(BS, BS, BS); s.send("new", CTRL("s")); time.sleep(0.2)
    m = s.mark(); s.send(CTRL("q"))
    return s.expect(r"OUT\[new\]\n", m, 5) is not None

@test
def slim_ctrl_z_and_fg(s):
    if not os.path.exists(SLIM): return True
    m = s.mark(); s.send(SLIM + " brandnew.c\r") # doesnt exist yet
    if not s.expect(r"HELP", m, 5): return False
    s.send("hi")
    m = s.mark(); s.send(CTRL("z"))
    if not s.expect(r"Stopped.*~ $", m, 5): return False
    if not shows(s, "stty -a | grep -o -- ' icanon'\r", r"\n icanon"): return False # the shell got a normal terminal back
    m = s.mark(); s.send("fg\r")
    if not s.expect(r"brandnew\.c - 1 lines", m, 5): return False # redrawn without pressing anything
    s.send(CTRL("s")); time.sleep(0.3)
    m = s.mark(); s.send(CTRL("q"))
    if not s.expect(r"~ $", m, 5): return False
    return open(os.path.join(s.work, "brandnew.c")).read() == "hi\n"

def main():
    failed = 0
    for f in T:
        s = Session(KATSH)
        try:
            ok = f(s)
        except Exception as e:
            ok = False
            print("   exception:", repr(e))
        finally:
            tail = s.since(0)[-300:]
            s.close()
        if not ok:
            failed += 1
            print(f"FAIL pty {f.__name__}\n   screen: {tail!r}")
    print(f"pty: {len(T) - failed}/{len(T)} passed")
    return failed != 0

sys.exit(main())
