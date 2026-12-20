# katsh

a shell in C, written from scratch. it runs commands, redirects, chains with `&&` `||` `;`, and it's the home slim will live in.

```bash
make            # builds ./katsh
make test       # lexer, parser, expansion & glob unit tests, then the end to end script
./katsh --ast   # prints the parse tree of every command (to stderr) before running it
```

## what works

| step | what                                                              | status |
| ---- | ----------------------------------------------------------------- | ------ |
| 1.   | prompt loop, external commands, exit statuses (127 / 126 / 128+sig) | done   |
| 2.   | builtins: `cd` `pwd` `echo` `env` `export` `unset` `exit` `help`   | done   |
| 3.   | lexer: quotes, backslash, comments, every operator                 | done   |
| 4.   | parser + AST: `;` `&` `&&` `\|\|` pipelines, AST printer           | done   |
| 5.   | redirection: `<` `>` `>>` `<>` `>&` `<&` `n>&m`, fd restore for builtins | done |
| 6.   | pipelines: n commands, n-1 pipes, every unused end closed, `!` negation | done |
| 7.   | variables (`x=1`, `x=1 cmd`, export / readonly / set / shift), `$x` `${x}` `$?` `$$` `$#` `$0` `$1` `"$@"`, `~`, IFS splitting, `*` `?` `[..]` globbing (own matcher), `$(cmd)` and backticks | done |
| 8.   | job control, `&`                                                   |        |
| 9+.  | line editing, compound commands, scripting                         |        |

## layout

| file         | does                                                    |
| ------------ | ------------------------------------------------------- |
| `katsh.h`    | every shared type + prototype                           |
| `lexer.c`    | characters to tokens (a small state machine)            |
| `parser.c`   | tokens to a tree (recursive descent)                    |
| `ast.c`      | tree building, freeing, printing                        |
| `expand.c`   | tilde, `$`, `$(..)`, IFS splitting, globbing, quote removal |
| `vars.c`     | the variable table (hash table) + positional params     |
| `glob.c`     | the wildcard matcher + directory walking                |
| `exec.c`     | walks the tree, fork/exec, pipelines, redirections, `$(..)` |
| `builtins.c` | the builtins table                                      |
| `mem.c`      | allocation wrappers, the future allocator plugs in here |
| `main.c`     | the read, parse, run loop                               |
| `tests/`     | table driven unit tests (glob is checked against libc `fnmatch`), end to end script |

## not yet

`&` / job control, `${x:-d}` style operators and `$((math))`, here-documents, `( )` subshells, `if`/`while`/`for`, functions, `set -e`.
