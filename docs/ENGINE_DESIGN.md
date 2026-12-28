# Engine Design — MemAnalyzer Introspection Engine

*Internal technical reference for `engine/`*

## Architecture

```
program, shared libraries, libc
    │  malloc(64)
    ▼
malloc()                 ← interpose.c
    │  __libc_malloc(16 + 64 + 16 + 128)
    │  engine_on_alloc(raw, 16, 64, …)
    │      ▼
    │   shadow heap      ← mem_engine.c
    │   write canaries, emit JSON event
    ▼
user_ptr = raw + 16      (returned to the caller)
```

## Interposition (`interpose.c`)

The file defines the allocator functions themselves. A definition in the executable or in an `LD_PRELOAD`ed library wins symbol lookup over glibc's, so calls from shared libraries and from inside libc (`getline`, `open_memstream`) arrive here too. That matters: a library that frees or reallocates one of our offset pointers through glibc directly would abort the program.

An earlier version used GCC's `--wrap`, which only rewrites calls in object files being linked and so missed all of the above.

- **One object, two modes.** `build/memanalyzer.o` is linked into a program; `build/libmemanalyzer.so` is preloaded. Both are the same source.
- **Re-entrancy.** While `engine_busy` is set on a thread, its allocations go straight to glibc.
- **Alignment.** The user pointer is `raw + pad`, where `pad` is 16 or the requested alignment.
- **Call sites.** `dladdr` gives `op@function+offset`, or `op@file+offset` without symbols.
- **Loader allocations** are not tracked: `ld.so` keeps them for the life of the process.
- **Child processes.** The preload constructor records its pid in `MEMANALYZER_PID`. A process with another pid does not open the trace. `exec` keeps the pid, so a wrapper script hands tracing on.

## Shadow Heap (`mem_engine.c`)

Records live in a static pool (`ENGINE_MAX_ALLOCS`, 131072), so the engine never allocates for its own bookkeeping. A chained hash table maps user pointers to records. If the pool runs out, further blocks are plain glibc blocks and are counted as `untracked_allocs`.

```
[ padding, ending in a 16-byte canary ][ user data ][ 16-byte canary ][ 128-byte red zone ]
```

The red zone keeps a modest overrun from corrupting glibc's metadata before it can be reported.

### Quarantine

A freed block is filled with `0xDE` and placed in a FIFO of 256 blocks. It is verified when evicted, or at exit; a changed byte is a use-after-free write.

### Guard mode (`MEMANALYZER_GUARD=1`)

Each block is its own `mmap` region, set to `PROT_NONE` while quarantined. A `SIGSEGV` handler looks the fault address up, reports `USE_AFTER_FREE` with the access type and faulting function, restores access and returns, so the instruction is retried. Each block is reported once. Faults outside quarantined blocks go to the previous handler. The handler is not strictly async-signal-safe; it relies on the fault being synchronous and outside the engine.

### Untracked and invalid pointers

A pointer inside a tracked block that is not its start is an invalid free. Otherwise `/proc/self/maps` decides: heap or anonymous memory is passed to glibc (the engine may not have been tracking when it was allocated); anything else is an invalid free.

### Exit

A destructor at priority 101 runs after the program's own. If no other thread is alive it calls `__libc_freeres()` (and libstdc++'s equivalent) so that stdio buffers and the like are not reported as leaks. Then every live record is a leak. `_exit()` skips destructors, so there is no leak report.

## Reporter

| Field | Description |
|---|---|
| `type` | `ALLOC`, `FREE`, `REALLOC`, `BUG` (with `bug` and `detail`) |
| `seq` | Monotonic event counter |
| `ts` | Timestamp in µs (`CLOCK_MONOTONIC`) |
| `addr` | User-visible pointer |
| `size` | Requested size |
| `site` | Call site, e.g. `malloc@vec_new+0x24` |
| `bugs` | `BugType` bitmask |
| `stack` | Up to 4 raw return addresses |
| `live_bytes`, `live_count` | Snapshot at the time of the event |

`stats` also carries `untracked_allocs`, `guard_mode` and `block_overhead` (guard bytes per block, which the dashboard subtracts when measuring holes).

Each event is flushed as written, so a crash leaves a truncated but recoverable file: `analyze.py` and the dashboard rebuild the statistics from the events. A forked child stops writing.

## Bug Classification

| Flag | Value | Detected by |
|---|---|---|
| `BUG_LEAK` | `0x01` | Exit scan |
| `BUG_USE_AFTER_FREE` | `0x02` | Changed poison byte, guard-mode fault, or `realloc` of a freed block |
| `BUG_DOUBLE_FREE` | `0x04` | `free()` of a quarantined block |
| `BUG_INVALID_FREE` | `0x08` | Interior or non-heap pointer |
| `BUG_OVERFLOW` | `0x10` | Tail canary corrupted |
| `BUG_UNDERFLOW` | `0x20` | Head canary corrupted |
| `BUG_REALLOC_LEAK` | `0x40` | Reserved, not reported |
| `BUG_STALE_REALLOC` | `0x80` | Marks blocks moved by `realloc` |

## Thread Safety

One mutex, `_engine_lock`, guards the shadow heap; `_table_lock` guards the summary counters. Both are held across `fork()`. `engine_busy` is thread-local.
