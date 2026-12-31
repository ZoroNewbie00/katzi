# slim

a text editor in C. no ncurses, no dependencies, just raw termios. the first full version came in under 1000 lines, and with all the fluff it's ~5000 now.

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
| `Ctrl-Q`            | quit (it'll nag you if anything is unsaved, in any file)                           |
| `Ctrl-Z`            | suspend, `fg` brings it back                                                       |
| `Ctrl-U` / `Ctrl-Y` | undo / redo                                                                        |
| `Ctrl-F`            | search (arrows to jump, `Esc` to bail)                                             |
| `Ctrl-R`            | replace: type what, then with what, then `y` / `n` / `a`ll / `q`uit per match      |
| `Ctrl-G`            | go to line                                                                         |
| `Shift` + arrows    | select (also `Shift-Home` / `Shift-End`)                                           |
| `Ctrl-B`            | mark mode, for terminals that eat shift+arrows                                     |
| `Ctrl-A`            | select all                                                                         |
| `Ctrl-C` / `Ctrl-X` | copy / cut the selection                                                           |
| `Ctrl-K`            | cut the current line (or the selection, if there is one)                           |
| `Ctrl-V`            | paste (typing or backspace over a selection replaces / deletes it, `Esc` drops it) |
| `Ctrl-D`            | files: then `o` open, `n` next, `p` previous, `c` close, `1`-`9` jump              |
| `Ctrl-]`            | next file                                                                          |
| `Ctrl-E`            | run a shell command & insert what it prints                                        |
| `Ctrl-P`            | preview markdowns (visible in md files)                                            |
| `Ctrl-T`            | tab key: spaces <-> real tabs                                                      |
| `Ctrl-O`            | auto indent on / off (see below)                                                   |
| `Ctrl-W`            | wrap: off -> soft -> hard                                                          |
| `Ctrl-N`            | line numbers: on -> relative -> off                                                |

everything is configurable through a ~/.slimrc. 

syntax highlighting for C, python, js / ts, java, go, shell and rust. incremental search, replace, undo/redo, go-to-line, multi-file editing, utf-8 support, vi-like modal editing, shell-command insertion and markdown preview. that's all for now.

## memory

slim runs on [zalloc](../allocator/README.md), the allocator from this repo. if u want glibc's back:

```
zalloc = off      # in ~/.slimrc or ./.slimrc
```

or just for one run: `ZALLOC=off slim file.c`. its read once at startup, so restart slim after changing it. `ZALLOC_STATS=1 slim` prints arena stats on exit, only if zalloc is actually on.

allocator tuning (`zalloc_tcache_count`, `zalloc_mmap_threshold`, ..) goes in slimrc too, see the [knobs](../allocator/README.md#knobs).

## modal mode (vim-like)

off by default. the `Ctrl-` keys above keep working in every mode.

| keys (i forget them too xD)                                   | does                                                  |
| --------------------------------------- | ----------------------------------------------------- |
| `i` `a` `I` `A` `o` `O`, `Esc`          | into insert mode & back                               |
| `h` `j` `k` `l` `w` `b` `e` `0` `^` `$` | move, with counts (`5j`)                              |
| `gg` `G` `12G`                          | first line, last line, line 12                        |
| `d` `c` `y` + a move, `dd` `cc` `yy`    | delete / change / yank                                |
| `x` `X` `s` `S` `D` `C` `Y` `p` `P`     | the usual                                             |
| `r` `J` `u`                             | replace a char, join lines, undo (`Ctrl-Y` redoes)    |
| `>>` `<<` `==`, `>j` `<j` `=j`          | indent, unindent, reindent by existing rules; counts work |
| `>` `<` `=` in visual mode              | indent, unindent, or reindent selected lines          |
| `f` `F` `t` `T`, `;` `,`                | find on this line; repeat or reverse the last find    |
| `iw` `aw` `i"` `a"` `i'` `a'` `i()` `a()` `i[]` `a[]` `i{}` `a{}` `ip` `ap` | text objects for operators and visual mode |
| `.`                                     | repeat the last text change                           |
| `v` / `V`, then `d` `y` `c` `o`         | characterwise / linewise visual selection             |
| `/` `n` `N`                             | search                                                |
| `:w` `:q` `:q!` `:wq` `:x` `:12` `:$`   | save, quit, go to line                                |
| `:w name`                               | write a copy (`:w!` overwrites)                       |
| `:e file` `:bn` `:bp` `:b 2` `:bd`      | files                                                 |

