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
    │  __real_malloc(64 + 2×CANARY_SIZE)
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
gcc -Wl,--wrap=malloc,--wrap=free,--wrap=realloc,--wrap=calloc
```

**Re-entrancy guard:** A thread-local `_intercept_active` flag prevents infinite recursion. When the engine itself calls `fprintf` or `fopen`, glibc's internal allocator may call `malloc` — this flag ensures those calls bypass the interceptor.

**Pointer offset:** The user pointer returned is `raw_ptr + ENGINE_CANARY_SIZE`. This is the critical invariant: `__wrap_free` must recover `raw_ptr` from the shadow heap before calling `__real_free`.

---

## Sub-System 2: The Shadow Heap (`mem_engine.c`)

### AllocRecord Pool

The engine never calls `malloc` for its own bookkeeping. It uses a statically-allocated pool of `AllocRecord` structs:

```c
static AllocRecord _pool[ENGINE_MAX_ALLOCS];  // 8192 slots
static int         _pool_used = 0;
```

This avoids recursion and keeps the engine's memory footprint entirely out of the target's address space.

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
[ 8-byte head canary ][ user data (N bytes) ][ 8-byte tail canary ]
  0xDEADBEEFCAFEBABE                           0xDEADBEEFCAFEBABE
```

Canaries are checked:
1. At every `free()` call — detects write-after-free and off-by-one overflows.
2. At program exit via `__attribute__((destructor))` — catches overflows that occurred on blocks still live at shutdown.

---

## Sub-System 3: The Reporter (`mem_engine.c`)

Events are streamed to `memtrace.json` as a JSON array. Each event object includes:

| Field | Description |
|---|---|
| `type` | `ALLOC`, `FREE`, `REALLOC`, `BUG` |
| `seq` | Monotonic event counter |
| `ts` | Timestamp in µs (CLOCK_MONOTONIC) |
| `addr` | User-visible pointer address |
| `size` | User-requested size |
| `site` | Call site tag (`"malloc"`, `"calloc"`, etc.) |
| `bugs` | `BugType` bitmask |
| `stack` | Up to 4 raw return addresses from `backtrace()` |
| `live_bytes` | Snapshot of total live bytes at event time |
| `live_count` | Snapshot of live block count at event time |

Flushing happens every `ENGINE_FLUSH_INTERVAL` (50) events to amortise `fwrite` overhead.

---

## Sub-System 4: GDB Integration (`gdb_integration.c`)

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
| `BUG_LEAK` | `0x01` | Shutdown scan: any `!freed` record |
| `BUG_USE_AFTER_FREE` | `0x02` | `free()` of already-freed pointer |
| `BUG_DOUBLE_FREE` | `0x04` | `rec->freed == 1` on second free |
| `BUG_INVALID_FREE` | `0x08` | Pointer not found in shadow heap |
| `BUG_OVERFLOW` | `0x10` | Tail canary corrupted |
| `BUG_UNDERFLOW` | `0x20` | Head canary corrupted |
| `BUG_REALLOC_LEAK` | `0x40` | `realloc(ptr, 0)` used as free |
| `BUG_STALE_REALLOC` | `0x80` | Old ptr used after realloc moved block |

---

## Thread Safety

The engine uses a single `pthread_mutex_t _lock` guarding all shadow heap operations. The re-entrancy flag `_in_engine` is a plain `int` (not mutex-protected) — it only prevents recursive entry from the same thread via stdio internals, not cross-thread reentrancy, which is handled by the mutex.
