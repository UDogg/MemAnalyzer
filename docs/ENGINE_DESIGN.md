# Engine Design — MemAnalyzer Introspection Engine

*Internal technical reference for `engine/`*

---

## Architecture Overview

The engine sits between the target application and glibc's allocator. It intercepts every heap operation, maintains a parallel "shadow heap" with metadata, and streams events to `memtrace.json` for dashboard consumption.

```
Target App
    │  malloc(64)
    ▼
__wrap_malloc()          ← interceptor.c
    │  __real_malloc(ENGINE_RAW_SIZE(64))
    │      ▼
    │   glibc malloc
    │      │  raw_ptr
    │◄─────┘
    │  engine_on_alloc(raw_ptr, 64, "malloc")
    │      ▼
    │   Shadow Heap     ← mem_engine.c
    │   Hash Table
    │   Write canaries
    │   Emit JSON event
    │
    └──► user_ptr = raw_ptr + CANARY_SIZE
         (returned to target app)
```

---

## Sub-System 1: The Interceptor (`interceptor.c`)

**Mechanism:** GCC's `--wrap` linker flag. Every call to `malloc` in the linked binary is rewritten to `__wrap_malloc` at link time. The real `malloc` is still reachable as `__real_malloc`.

```
gcc -Wl,--wrap=malloc,--wrap=free,--wrap=realloc,--wrap=calloc,--wrap=strdup,--wrap=strndup,--wrap=reallocarray,
    --wrap=getline,--wrap=getdelim,--wrap=__getdelim
```

**Re-entrancy guard:** A thread-local `_intercept_active` flag makes allocations from inside the engine bypass the interceptor.

**Call sites:** `dladdr` turns the caller's return address into `op@function+offset`. This needs `-rdynamic`; `static` functions appear as raw addresses.

**libc functions that reallocate:** `getline`, `getdelim` and `reallocarray` call `realloc` inside libc, out of reach of `--wrap`. Given an offset pointer glibc would abort, so the interceptor reimplements them. Any other library code that reallocates or frees a tracked pointer itself has the same problem.

**Pointer offset:** The user pointer returned is `raw_ptr + ENGINE_CANARY_SIZE`. This is the critical invariant: `__wrap_free` must recover `raw_ptr` from the shadow heap before calling `__real_free`.

---

## Sub-System 2: The Shadow Heap (`mem_engine.c`)

### AllocRecord Pool

The engine never calls `malloc` for its own bookkeeping. It uses a statically-allocated pool of `AllocRecord` structs:

```c
static AllocRecord _pool[ENGINE_MAX_ALLOCS];  // 131072 slots
static int         _pool_used = 0;
```

This avoids recursion. Records are recycled when their block leaves the quarantine. If the pool runs out, further blocks are returned untracked.

### Hash Table

Lookup by pointer address is O(1) via a power-of-2 hash table with intrusive chaining:

```c
static AllocRecord* _hash[ENGINE_HASH_BUCKETS];  // 1024 buckets

// Hash: Wang hash applied to pointer bits
v ^= (v >> 16); v *= 0x45d9f3b; v ^= (v >> 16);
```

`engine_find(ptr)` is called on every `free()` — it must be fast.

### Canary System

Every allocation is padded:

```
[ 16-byte head canary ][ user data (N bytes) ][ 16-byte tail canary ][ 128-byte red zone ]
```

Canaries are checked at `free()`, `realloc()` and program exit. The red zone keeps a modest overrun from corrupting glibc's metadata before it can be reported.

### Quarantine

A freed block is filled with `0xDE` and placed in a FIFO of 256 blocks. It is verified when it is evicted, or at exit; a changed byte is a use-after-free write. `realloc` always allocates a new block and quarantines the old one, so writes through stale pointers are caught the same way. Reads are not detected.

### Untracked and invalid pointers

A pointer inside a tracked block that is not its start is an invalid free. Otherwise `/proc/self/maps` decides: heap or anonymous memory is passed to `free()` (it may come from `getline` or similar); anything else is an invalid free.

---

## Sub-System 3: The Reporter (`mem_engine.c`)

Events are streamed to `memtrace.json` as a JSON array. Each event object includes:

| Field | Description |
|---|---|
| `type` | `ALLOC`, `FREE`, `REALLOC`, `BUG` (with `bug` and `detail`) |
| `seq` | Monotonic event counter |
| `ts` | Timestamp in µs (CLOCK_MONOTONIC) |
| `addr` | User-visible pointer address |
| `size` | User-requested size |
| `site` | Call site, e.g. `"malloc@vec_new+0x24"` |
| `bugs` | `BugType` bitmask |
| `stack` | Up to 4 raw return addresses from `backtrace()` |
| `live_bytes` | Snapshot of total live bytes at event time |
| `live_count` | Snapshot of live block count at event time |

The `stats` block also carries `block_overhead`, the guard bytes around each block, which the dashboard subtracts when measuring holes.

Each event is flushed as it is written (`ENGINE_FLUSH_INTERVAL` 1), so a crash leaves a truncated but recoverable file: `analyze.py` and the dashboard rebuild the statistics from the events.

In a forked child the engine stops writing, so only the parent is traced.

---

## Sub-System 4: GDB Integration (`gdb_integration.c`)

> The source file is not currently in this repository.

Approximately 20% of `gdb_integration.c` is derived from GDB's internals, cited inline. The four GDB-borrowed sub-systems are:

| GDB Source File | What We Borrow |
|---|---|
| `gdb/breakpoint.c` | Shadow byte table (`BpLocation`), `bp_locations_shadow_len_after_address_max` range guard |
| `gdb/breakpoint.h` | `struct bp_location` field layout (`inserted`, `shadow_contents`, `address`) |
| `gdb/infrun.c` | `execution_control_state` struct, `handle_signal_stop` pipeline, `do_target_resume` ptrace call pattern |
| `gdb/stack.c` | `#N  0xADDR in FUNCTION` backtrace output format from `do_print_frame_info()` |

---

## Bug Classification

The `BugType` enum is a bitmask — a single block can have multiple flags set:

| Flag | Value | Detected By |
|---|---|---|
| `BUG_LEAK` | `0x01` | Shutdown scan: any live record |
| `BUG_USE_AFTER_FREE` | `0x02` | Poison byte changed in a quarantined block |
| `BUG_DOUBLE_FREE` | `0x04` | `free()` of a quarantined block |
| `BUG_INVALID_FREE` | `0x08` | Interior or non-heap pointer |
| `BUG_OVERFLOW` | `0x10` | Tail canary corrupted |
| `BUG_UNDERFLOW` | `0x20` | Head canary corrupted |
| `BUG_REALLOC_LEAK` | `0x40` | Reserved, not reported |
| `BUG_STALE_REALLOC` | `0x80` | Marks blocks moved by `realloc` |

---

## Thread Safety

A single mutex, `_engine_lock`, guards the shadow heap. The interceptor's re-entrancy flag is thread-local.
