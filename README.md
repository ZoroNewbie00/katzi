# katzi

the whole stack, built from scratch in C. no ncurses, no readline, no dependencies, just syscalls and sheer grit. even `malloc` is homemade.

| folder    | what                                                               | status               |
| --------- | ------------------------------------------------------------------ | -------------------- |
| `editor/` | **slim**, a terminal text editor (configurable through `~/.slimrc`) | done, still growing |
| `shell/`  | **katsh**, a shell that will host slim                             | done          |
| `allocator/`| **zalloc**, the memory allocator slim & katsh run on          | done          |
| `libterm/`| raw mode + key decoding, shared by the shell (slim can use it too) | works                |

## get it

ubuntu / debian (amd64), installs slim & katsh:

```bash
curl -fsSL https://zoronewbie00.github.io/katzi/setup.sh | sudo bash
```

slim reads an optional `~/.slimrc` (config file), see [editor/README.md](editor/README.md#config).  `slim --init-config` & `katsh --init-config` write commented starter ones.

both run on zalloc out of the box. to fall back to glibc's malloc:

```
zalloc = off      # in ~/.slimrc
ZALLOC=off        # in ~/.katshrc
```

or build from source:

```bash
make                   # builds slim + katsh
./editor/slim file.c
./shell/katsh
make test              # shell (unit + end to end) tests
```

## where this is going

- [x] **slim**: the editor
- [x] **vim-style modal editing** in slim (off by default)
- [x] **my own memory allocator**: malloc, free, the whole thing (katsh + zalloc = katzi)
- [x] **my own shell**, which is where slim will live (pipes, redirection, variables, globbing, job control, history, tab completion & scripting are in)
- [ ] **a shared library** that all three sit on, so they stop reinventing the same terminal code (`libterm/` is the start of it, the shell uses it)

now it all runs on my allocator, inside my shell, editing files in my editor.

each folder has its own readme.

## license

mit, see [LICENSE](LICENSE).
