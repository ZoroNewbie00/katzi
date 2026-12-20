# katzi

the whole stack, built from scratch in C. no ncurses, no readline, no dependencies, just syscalls.

| folder    | what                                                               | status               |
| --------- | ------------------------------------------------------------------ | -------------------- |
| `editor/` | **slim**, a terminal text editor (configurable through `~/.slimrc`) | works, still growing |
| `shell/`  | **katsh**, a shell that will host slim                             | in progress          |

## get it

ubuntu / debian (amd64), installs slim:

```bash
curl -fsSL https://zoronewbie00.github.io/katzi/setup.sh | sudo bash
```

slim reads an optional `~/.slimrc` (tabs, line numbers, wrapping, colors..), see [editor/README.md](editor/README.md#config).

or build from source:

```bash
make                   # builds slim + katsh
./editor/slim file.c
./shell/katsh
make test              # editor (pty) + shell (unit + end to end) tests
```

## where this is going

- [x] **slim**: the editor
- [ ] **vim-style modal editing** in slim
- [ ] **my own memory allocator**: malloc, free, the whole thing
- [ ] **my own shell**, which is where slim will live (parser, redirection, pipelines, variables, expansions & globbing are in, job control is next)
- [ ] **a shared library** that all three sit on, so they stop reinventing the same terminal code

then everything runs on my allocator, inside my shell, editing files in my editor.

each folder has its own readme.

## license

mit, see [LICENSE](LICENSE).
