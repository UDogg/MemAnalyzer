# MemAnalyzer v2

**GCC-based Dynamic Memory Profiler — Introspection Engine**  
*PSU Systems Project*

A runtime memory bug detector for C programs, built around a custom **introspection engine** written entirely in C. The engine intercepts every heap operation at the linker level, maintains a parallel shadow heap with canary guards, and streams structured telemetry to a D3.js dashboard for interactive analysis.

Detected bug classes: **memory leaks**, **use-after-free**, **double-free**, **heap overflow/underflow** (via canary), **invalid free**, **stale realloc pointers**, and **ABA / use-after-recycle** in object pools.

---

## Demo

Open `dashboard/memanalyzer_v2.html` in any browser — the demo trace loads automatically.

To run against the included buggy target:

```bash
make          # build
make run      # instrument + run → auto-copies trace to dashboard/
# open dashboard/memanalyzer_v2.html → click "Load JSON" → select memtrace.json
```

---

## Project Structure

```
memanalyzer/
│
├── engine/                         # The introspection engine (C)
│   ├── mem_engine.h                #   Public API, types, BugType enum
│   ├── mem_engine.c                #   Shadow heap, canary system, JSON reporter
│   ├── interceptor.c               #   GCC --wrap hooks (malloc/free/realloc/calloc)
│   └── gdb_integration.c           #   ptrace layer; ~20% derived from GDB source
│
├── target/                         # Demo target application
│   └── target_app.c                #   8 nuanced, non-obvious memory bugs
│
├── dashboard/                      # Frontend visualizer
│   ├── memanalyzer_v2.html         #   Single-file D3.js dashboard
│   └── memtrace.json               #   Last trace output (auto-updated by make run)
│
├── tests/                          # Test suite
│   └── test_canary.c               #   Canary system unit tests
│
├── scripts/                        # Tooling
│   ├── run_tests.sh                #   CI test harness (validates trace JSON)
│   └── analyze.py                  #   CLI report generator (no browser needed)
│
├── docs/                           # Technical documentation
│   ├── ENGINE_DESIGN.md            #   Architecture deep-dive
│   └── GDB_CITATIONS.md            #   Full citation log for GDB-derived code
│
├── Makefile                        # Root build file
└── README.md                       # This file
```

---

## How the Engine Works

The engine has three tightly coupled sub-systems:

### 1 — The Interceptor (`interceptor.c`)

GCC's `--wrap` linker flag rewrites every call to `malloc` in the linked binary to `__wrap_malloc` at link time. The real allocator is still accessible as `__real_malloc`.

```
gcc -Wl,--wrap=malloc,--wrap=free,--wrap=realloc,--wrap=calloc
```

The interceptor calls the real allocator for `size + 2×CANARY_SIZE` bytes, then hands the raw pointer to the engine. The **user pointer returned to the application is offset by `CANARY_SIZE` bytes** — this is the critical invariant that makes canary detection possible without modifying application code.

A thread-local `_intercept_active` flag prevents re-entrancy when the engine itself calls `fprintf` or `fopen`.

### 2 — The Tracker (`mem_engine.c`)

Manages the **shadow heap**: a parallel data structure that mirrors every live allocation.

```
[ 8-byte head canary ][ user data (N bytes) ][ 8-byte tail canary ]
  0xDEADBEEFCAFEBABE                           0xDEADBEEFCAFEBABE
```

- **Pool allocator**: The engine uses a statically pre-allocated pool of `AllocRecord` structs — it never calls `malloc` for its own bookkeeping, eliminating recursive interception.
- **Hash table**: O(1) pointer lookup via a 1024-bucket power-of-2 hash table with intrusive chaining (Wang hash on pointer bits).
- **Canary verification**: Checked at every `free()` and at program exit via `__attribute__((destructor))`.
- **Call stack capture**: `backtrace()` records up to 16 raw return addresses per allocation.

### 3 — The Reporter (`mem_engine.c`)

Streams every event to `memtrace.json` as a JSON object array. At shutdown, appends a `stats` block with aggregate counters. The dashboard reads this file directly — no server required.

### 4 — GDB Integration (`gdb_integration.c`)

A `ptrace`-based layer for attach-mode profiling. Approximately **20% of this file is derived from GDB source code**, cited inline with source file, function name, and repository URL. See [`docs/GDB_CITATIONS.md`](docs/GDB_CITATIONS.md) for the full citation log.

| GDB Source | Borrowed Pattern |
|---|---|
| `gdb/breakpoint.c` | Shadow byte table, `bp_locations_shadow_len_after_address_max` range guard |
| `gdb/breakpoint.h` | `struct bp_location` field layout (`inserted`, `shadow_contents`, `address`) |
| `gdb/infrun.c` | `execution_control_state` struct, `handle_signal_stop` pipeline, `do_target_resume` ptrace pattern |
| `gdb/stack.c` | `#N  0xADDR in FUNCTION` backtrace output format |

---

## The Eight Demo Bugs

`target/target_app.c` contains eight memory defects that are deliberately hard to catch — the kind that pass code review and survive unit tests:

| # | Bug | Why It's Hard to Catch |
|---|---|---|
| 1 | `calloc(n, sizeof(char*))` instead of `sizeof(Event)` | Compiles silently; both args are `size_t`. Allocates ~4× too little. |
| 2 | Ref-count release checks `> 0` instead of `<= 0` | Unit tests verify the counter changes, not that `free()` is ever called. |
| 3 | Stale pointer into array after `realloc` moves block | Non-deterministic — passes 90% of the time if `realloc` extends in-place. |
| 4 | `malloc(strlen(s))` missing `+1` for null terminator | The overflow is one implicit byte written by `strcpy`. Looks careful. |
| 5 | `cfg->buf` leaked in error-path that frees `cfg` | The `free(cfg->buf)` at the normal exit fools reviewers. |
| 6 | `free()` called on `&result.msg` — an interior pointer | `msg` is an inline `char[64]` field, not a separate heap allocation. |
| 7 | Object pool ABA / use-after-recycle | Address unchanged after recycle — address-based sanitizers miss this. |
| 8 | `strdup()` return value silently discarded | Looks like defensive coding. Leaks O(log\_calls) over program lifetime. |

---

## Bug Classification

The `BugType` enum in `mem_engine.h` is a bitmask — a single block can carry multiple flags:

```c
typedef enum {
    BUG_LEAK           = 1 << 0,  // live at exit
    BUG_USE_AFTER_FREE = 1 << 1,  // read/write on freed block
    BUG_DOUBLE_FREE    = 1 << 2,  // free() called twice
    BUG_INVALID_FREE   = 1 << 3,  // pointer not from malloc
    BUG_OVERFLOW       = 1 << 4,  // tail canary corrupted
    BUG_UNDERFLOW      = 1 << 5,  // head canary corrupted
    BUG_REALLOC_LEAK   = 1 << 6,  // realloc(ptr, 0) misuse
    BUG_STALE_REALLOC  = 1 << 7,  // old ptr used after block moved
} BugType;
```

---

## Dashboard Panels

| Panel | Description |
|---|---|
| **Heap Timeline** | Live heap bytes over execution time. Bug markers as vertical dashed lines. |
| **Bug Report** | Classified defects table with severity badges, addresses, call sites, and explanations. |
| **Allocation Hotspots** | Bar chart of call sites by allocation count — pinpoints the most allocating code paths. |
| **Size Distribution** | Histogram of allocation sizes, bucketed by order of magnitude. |
| **Fragmentation Map** | Address-space visualization of live vs. freed blocks with a fragmentation score. |
| **Realloc Pressure** | List of realloc operations showing growth/shrink direction and size ratios. |
| **Raw Event Stream** | Scrollable log of every event with timestamps, addresses, and call sites. |

---

## Prerequisites

| Requirement | Version | Notes |
|---|---|---|
| GCC | ≥ 9.0 | Needs `--wrap` linker support |
| GNU Make | ≥ 4.0 | |
| Linux (x86-64) | — | `ptrace`, `backtrace()`, `/proc` needed |
| Python 3 | ≥ 3.8 | For `scripts/analyze.py` and test harness |
| Browser | Any modern | For `dashboard/memanalyzer_v2.html` |

---

## Build & Run

```bash
# Build instrumented target
make

# Run target, generate memtrace.json, copy to dashboard/
make run

# View terminal report (no browser)
python3 scripts/analyze.py

# Run test suite
make test

# Build engine as shared library
make engine.so

# Clean build artifacts
make clean
```

---

## Engine Configuration

Constants in `engine/mem_engine.h`:

```c
#define ENGINE_MAX_ALLOCS       8192   // shadow heap pool size
#define ENGINE_MAX_STACK_DEPTH    16   // frames captured per alloc
#define ENGINE_CANARY_VALUE  0xDEADBEEFCAFEBABEULL
#define ENGINE_CANARY_SIZE        8   // guard bytes before/after
#define ENGINE_HASH_BUCKETS    1024   // hash table width
#define ENGINE_JSON_PATH  "memtrace.json"
#define ENGINE_FLUSH_INTERVAL     50  // events between fflush()
```

---

## GDB-Derived Code

`engine/gdb_integration.c` integrates approximately **20% derived code** from the GNU Debugger source. All borrowed sections are tagged `[GDB-DERIVED]` in the source and reference the exact GDB source file and function. The full citation log is in [`docs/GDB_CITATIONS.md`](docs/GDB_CITATIONS.md).

GDB is licensed under the GNU General Public License v3+.  
GDB source: `git://sourceware.org/git/binutils-gdb.git`  
GitHub mirror: `https://github.com/bminor/binutils-gdb`

The remaining ~80% of `gdb_integration.c` — the `ptrace` attach/detach logic, event loop, and engine bridge — is original MemAnalyzer code under MIT License.

---

## License

Original MemAnalyzer code: **MIT License**  
GDB-derived sections in `engine/gdb_integration.c`: **GPL v3** (FSF)  
See `docs/GDB_CITATIONS.md` for the precise line ranges of each derived section.
