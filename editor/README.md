# slim

a text editor in C. no ncurses, no dependencies, just raw termios. the first full version came in under 1000 lines, and with all the fluff it's ~2400 now.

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

| key                 | does                                                                               |
| ------------------- | ---------------------------------------------------------------------------------- |
| `Ctrl-S`            | save                                                                               |
| `Ctrl-F`            | search (arrows to jump, `Esc` to bail)                                             |
| `Ctrl-Q`            | quit (it'll nag you if unsaved)                                                    |
| `Ctrl-P`            | preview markdowns (visible in md files)                                            |
| `Shift` + arrows    | select (also `Shift-Home` / `Shift-End`)                                           |
| `Ctrl-B`            | mark mode, for terminals that eat shift+arrows                                     |
| `Ctrl-A`            | select all                                                                         |
| `Ctrl-C` / `Ctrl-X` | copy / cut the selection                                                           |
| `Ctrl-V`            | paste (typing or backspace over a selection replaces / deletes it, `Esc` drops it) |
| `Ctrl-T`            | tab key: spaces <-> real tabs                                                      |
| `Ctrl-O`            | auto indent on / off                                                               |
| `Ctrl-W`            | wrap: off -> soft -> hard                                                          |
| `Ctrl-N`            | line numbers: on -> relative -> off                                                |

## config

everything is configurable through a `~/.slimrc` (tabs, indent, wrapping, line numbers, colors, per language overrides). a commented example lives in [`slimrc.example`](slimrc.example).

syntax highlighting for C, python, js / ts, java, go, shell and rust. incremental search. markdown preview. that's all for now.
