# zalloc

malloc, from scratch. Linux x86-64.

## where its wired

| program | include lives in | off switch |
|---|---|---|
| slim | `editor/slim.c` | `zalloc = off` in slimrc |
| katsh | `shell/mem.c` | `ZALLOC=off` in `~/.katshrc` |

both Makefiles rebuild when `zalloc.c` changes.

## use it elsewhere

in exactly one `.c` file of ur program:

```c
#include "../allocator/zalloc.c"
```

done. `malloc`, `calloc`, `realloc`, `free` are now zalloc's, libc's own `getline`/`strdup` included. call `zalloc` & co by name if u feel like it, same heap.

- needs `_GNU_SOURCE`: include it first or pass `-D_GNU_SOURCE`
- glibc older than 2.34 wants `-pthread` (maybe `-ldl` too)
- ur build system has to know about the include, or edits to `zalloc.c` go unnoticed

## off switch

default is on. to hand everything back to glibc:

| where | line |
|---|---|
| `~/.slimrc` or `./.slimrc` | `zalloc = off` |
| `~/.katshrc` | `ZALLOC=off` |
| one run | `ZALLOC=off slim file.c` |

read once, at the first allocation, so restart to apply. the env var wins over the file. katsh checks its rc for this even when running scripts.

check which ur on: `ZALLOC_STATS=1` prints arena stats at exit only when zalloc is running.

another program? before the include, define `ZALLOC_RC_VAR` (env var naming the rc file), `ZALLOC_RC` (filename in `$HOME`) & optionally `ZALLOC_RC_LOCAL` (also read `./`).

## flags

| flag | does |
|---|---|
| `-DZALLOC_DEBUG` | canaries, poison, quarantine. for bug hunting |
| `-DZALLOC_NAMES_ONLY` | leaves `malloc` alone. use `z*` only, never cross the streams. the gc (`zcollect`) lives here |

## knobs

| env / katshrc | slimrc | default | does |
|---|---|---|---|
| `ZALLOC_ARENA_MAX` | `zalloc_arena_max` | 8 per cpu | separate heaps for threads (1-64) |
| `ZALLOC_TCACHE` | `zalloc_tcache` | on | per thread pockets for small blocks |
| `ZALLOC_TCACHE_COUNT` | `zalloc_tcache_count` | 16 | blocks per pocket (0-127) |
| `ZALLOC_TCACHE_MAX` | `zalloc_tcache_max` | 1032 | biggest request that gets pocketed, bytes (0-1032) |
| `ZALLOC_MMAP_THRESHOLD` | `zalloc_mmap_threshold` | 128K | blocks this big get their own mapping (4K-32M). setting it stops it adapting |
| `ZALLOC_TRIM_THRESHOLD` | `zalloc_trim_threshold` | 128K | free space at the top before it goes back to the os |
| `ZALLOC_TOP_PAD` | `zalloc_top_pad` | 64K | slack kept when trimming |
| `ZALLOC_COMMIT_STEP` | `zalloc_commit_step` | 128K | memory grabbed at a time (the closest thing to a pool size) |
| `ZALLOC_QUARANTINE` | `zalloc_quarantine` | 256 | debug builds only: freed blocks held back (0-4096). 0 misses use after free |
| `ZALLOC_CHECK` | `zalloc_check` | off | walk the whole heap on every alloc & free. slow |
| `ZALLOC_STATS` | `zalloc_stats` | off | print arena stats on exit |

sizes take `K` & `M`. env beats the rc file. out of range gets clamped, junk gets ignored. all read once at startup.

no slabs yet. the thread pockets (`tcache`) are the closest thing. segment size (64 MB) is compile time.

## map

| file | job |
|---|---|
| `zalloc.c` | the allocator, gc & takeover, all in one |
| `zalloc.h` | the z* names |
| `region.c` | optional. bump allocate, drop it all at once |
| `tests/test*.c`, `tests/bench.c` | proof |

`make test`, `make demo`, `make bench`

## fine print

- each arena segment reserves 64 MB of address space (128 briefly). a tight `ulimit -v` will feel it
- the gc trusts anything pointer shaped, so some junk survives. it cant see TLS or libc's heap
- left out on purpose: fastbins, large tcache, TLSF, per-cpu caches, huge pages, NUMA, slab pools
