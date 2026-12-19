# slim

a text editor in C. no ncurses, no dependencies, just raw termios and ~1400 lines.

## get it

ubuntu / debian (amd64):

```bash
curl -fsSL https://zoronewbie00.github.io/katzi/setup.sh | sudo bash
```

or build it:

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

syntax highlighting for C. incremental search. markdown preview. that's all for now.
