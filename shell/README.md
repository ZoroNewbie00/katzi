# katsh

a shell in C, written from scratch, and it's the home slim will live in.

```bash
make            # builds ./katsh
make test       # unit tests, the end to end scripts, then the ones that type at it on a real terminal (needs python3)
make fuzz       # throws random junk at the lexer + parser till u ctrl-c it (needs AFL++)

./katsh                     # interactive
./katsh script.sh a b       # run a file, $1 = a
./katsh -c 'echo $1' x yo   # run a string, $0 = x
./katsh -eux script.sh      # same flags as `set`
./katsh --ast               # prints the parse tree of every command (to stderr) before running it
```

## install on Ubuntu/Debian

The project setup script installs both `slim` and `katsh`:

```bash
curl -fsSL https://zoronewbie00.github.io/katzi/setup.sh | sudo bash
katsh
```

## what it can do

katsh is a shell with command execution, builtins, the full shell syntax (conditionals, loops, functions, pipelines, redirection, and heredocs), plus variables, substitutions, arithmetic, and globbing. It handles scripts and job control, has an interactive prompt with editing, history, and completion, and includes handy extras like aliases, `getopts`, an rc file, and plenty of shell options. It’s been compared against dash and bash, fuzzed, and run under ASan/UBSan.

## layout

| file         | does                                                    |
| ------------ | ------------------------------------------------------- |
| `katsh.h`    | every shared type + prototype                           |
| `lexer.c`    | characters to tokens (a small state machine)            |
| `parser.c`   | tokens to a tree (recursive descent)                    |
| `ast.c`      | tree building, freeing, printing                        |
| `expand.c`   | tilde, `$`, `${..}`, `$(..)`, IFS splitting, globbing, quote removal |
| `arith.c`    | the `$((..))` calculator                                |
| `vars.c`     | the variable table (hash table) + positional params     |
| `glob.c`     | the wildcard matcher + directory walking                |
| `exec.c`     | walks the tree: fork/exec, pipelines, if / loops / case, functions, `$(..)` |
| `redir.c`    | redirections + here-documents, & putting the fds back   |
| `input.c`    | gets one full command at a time, from the prompt, a file or a string |
| `trap.c`     | signal traps: the handler only sets a flag, the action runs between commands |
| `test.c`     | `test` and `[`                                          |
| `jobs.c`     | the job table, process groups, handing the terminal around, `jobs` `fg` `bg` `wait` `kill` |
| `lineedit.c` | the prompt line: editing keys, history walking, Ctrl-R, redraw over wrapped lines |
| `history.c`  | the history list + `~/.ksh_history` (`HISTFILE`, `HISTSIZE`) + the `history` builtin |
| `complete.c` | works out what Tab should turn the word under the cursor into |
| `builtins.c` | the builtins + their table                              |
| `mem.c`      | allocation wrappers, [zalloc](../allocator/README.md) plugs in here |
| `main.c`     | command line flags, startup, the prompt loop            |
| `tests/`     | table driven unit tests (glob is checked against libc `fnmatch`), an end to end script, the scripts in `diff/` (run under katsh, dash & bash, outputs compared), a fuzz target, & `pty_test.py` which types at the shell on a pseudo terminal |

## prompt & rc file

an interactive shell reads `$ENV` when it starts, or `~/.katshrc` if thats not set. scripts & `-c` skip it.

```sh
# ~/.katshrc
PS1='${PWD##*/} $ '   # expanded before every prompt, $(..) works too
PS2='.. '
FCEDIT=slim           # `fc` opens old commands in slim, save & quit to run em
```

## memory

katsh runs on [zalloc](../allocator/README.md), the allocator from this repo. to use glibc's malloc instead:

```sh
# ~/.katshrc
ZALLOC=off
```

or just for one run: `ZALLOC=off ./katsh`. its read once at startup, so restart katsh after changing it.

`ZALLOC_STATS=1 ./katsh -c :` prints arena stats only if zalloc is on.

## keys at the prompt

| key | does |
| --- | ---- |
| arrows, `Ctrl-B` `Ctrl-F`, `Home` `End`, `Ctrl-A` `Ctrl-E` | move |
| `Ctrl-Left` `Ctrl-Right`, `Alt-b` `Alt-f` | by word |
| `Backspace` `Delete` `Ctrl-D` | delete (`Ctrl-D` on an empty line leaves) |
| `Ctrl-K` `Ctrl-U` `Ctrl-W` `Alt-d` `Alt-Backspace`, `Ctrl-Y` | cut, paste it back |
| `Up` `Down` `Ctrl-P` `Ctrl-N` | history |
| `Ctrl-R` | search the history as you type, `Ctrl-R` again goes further back |
| `Tab` | complete, a second `Tab` lists the candidates |
| `Ctrl-C` | throw the line away, `Ctrl-L` clears the screen, `Ctrl-T` swaps 2 chars |

## good to know

- `$LINENO` is the line in the file, inside functions too.
- `set -b` only jumps in while ur sitting at the prompt, during a running cmd the notice waits.
- quitting the `fc` editor without changing anything still runs the cmd, thats what posix wants.
- `local x` without a value keeps the current one (same as `dash`).
- aliases kick in from the NEXT line, the current one is already parsed by then.
- `read -t` & `read -n` arent in POSIX, they behave like the `bash` ones.
