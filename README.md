# slim

a text editor in C. no ncurses, no dependencies, just raw termios and ~1000 lines.

it's called `slim`. it works. it's still being built.

## get it

ubuntu / debian (amd64):

```bash
curl -fsSL https://zoronewbie00.github.io/katzi/setup.sh | sudo bash
```

or just build it:

```bash
make && ./slim file.c
```

## keys

| key      | does                                  |
| -------- | ------------------------------------- |
| `Ctrl-S` | save                                  |
| `Ctrl-F` | search (arrows to jump, `Esc` to bail) |
| `Ctrl-Q` | quit (it'll nag you if unsaved)       |
| `Ctrl-P` | preview markdowns (visible in md files) |

syntax highlighting for C. incremental search. that's all for now.

## where this is going

slim is the first piece. the plan is to build the whole stack myself:

- [x] **slim**: the editor
- [ ] **vim-style modal editing** in slim
- [ ] **my own memory allocator**: malloc, free, the whole thing
- [ ] **my own shell**, which is where slim will live
- [ ] **a shared library** that all three sit on, so they stop reinventing the same terminal code

then everything runs on my allocator, inside my shell, editing files in my editor.

that's the whole idea. check back later.
