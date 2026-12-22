# MemAnalyzer v2

**GCC-based Dynamic Memory Profiler — Introspection Engine**  
*PSU Systems Project*

A runtime memory bug detector for C programs, built around a custom **introspection engine** written entirely in C. The engine intercepts every heap operation at the linker level, maintains a parallel shadow heap with canary guards and a quarantine for freed blocks, and streams structured telemetry to a React + D3 dashboard for interactive analysis.

Detected bug classes: **memory leaks**, **double free**, **invalid free**, **heap overflow/underflow** (via canary), and **writes** after free or through stale `realloc` pointers.

**Limitations:** reads of freed memory are not detected, and neither is reuse inside a custom object pool (the pool never calls `free()`). A freed block is only watched while it stays in the quarantine (256 blocks by default).

---

## Demo

Open `dashboard/memanalyzer_v2.html` in any browser — the demo trace loads automatically.

To run against the included buggy target:

```bash
make          # build
make run      # run the demo, refresh the trace and the dashboard
# open dashboard/memanalyzer_v2.html → click "Load JSON" → select memtrace.json
```

### Profile your own program

```bash
make lib
```

```bash
gcc -g -fno-builtin your_app.c build/libmemanalyzer.a @build/wrap.flags -rdynamic -lpthread -ldl -o your_app
```

Run `./your_app`; it writes `memtrace.json` to the current directory. Load that file in the dashboard or pass it to `scripts/analyze.py`.

- `-fno-builtin` stops GCC from optimising allocations away before the engine sees them.
- If the program crashes, the trace up to that point is still readable, but has no leak report.
- After `fork()`, only the parent is traced.
- Allocations made inside prebuilt shared libraries are not wrapped.
- Up to 131,072 blocks are tracked at once; the run reports how many were missed beyond that.

---

## Project Structure

```
memanalyzer/
│
├── engine/                         # The introspection engine (C)
│   ├── mem_engine.h                #   Public API, types, BugType enum
│   ├── mem_engine.c                #   Shadow heap, canary system, JSON reporter
│   ├── interceptor.c               #   GCC --wrap hooks (malloc family + strdup)
│   └── preload.c                   #   LD_PRELOAD shim (leak summary only)
│
├── target/                         # Demo target application
│   └── target_app.c                #   8 nuanced, non-obvious memory bugs
│
├── dashboard/                      # Frontend visualizer
│   ├── app/                        #   React + D3 source (Vite)
│   ├── memanalyzer_v2.html         #   Built single-file dashboard
│   └── memtrace.json               #   Last trace output (auto-updated by make run)
│
├── tests/                          # Test suite
│   └── test_canary.c               #   Canary system unit tests
│
├── scripts/                        # Tooling
│   ├── run_tests.sh                #   CI test harness (validates trace JSON)
│   ├── embed_demo.py               #   Embeds the trace into the dashboard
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
gcc -Wl,--wrap=malloc,--wrap=free,--wrap=realloc,--wrap=calloc,--wrap=strdup,--wrap=strndup
```

The interceptor allocates the requested size plus guard space, then hands the raw pointer to the engine. The **user pointer returned to the application is offset by `ENGINE_CANARY_SIZE` bytes**, which makes canary detection possible without modifying application code.

A thread-local `_intercept_active` flag prevents re-entrancy while the engine is running.

### 2 — The Tracker (`mem_engine.c`)

Manages the **shadow heap**: a parallel data structure that mirrors every live allocation.

```
[ 16-byte head canary ][ user data (N bytes) ][ 16-byte tail canary ][ 128-byte red zone ]
```

- **Pool allocator**: The engine uses a statically pre-allocated pool of `AllocRecord` structs — it never calls `malloc` for its own bookkeeping, eliminating recursive interception.
- **Hash table**: O(1) pointer lookup via a 1024-bucket power-of-2 hash table with intrusive chaining (Wang hash on pointer bits).
- **Canary verification**: Checked at `free()`, `realloc()` and program exit.
- **Quarantine**: Freed blocks are filled with `0xDE` and held back. A changed byte means a use-after-free write. `realloc` always moves the block so stale pointers are caught too.
- **Call stack capture**: `backtrace()` records up to 16 raw return addresses per allocation.

### 3 — The Reporter (`mem_engine.c`)

Streams every event to `memtrace.json` as a JSON object array. At shutdown, appends leak events and a `stats` block with aggregate counters. The dashboard reads this file directly — no server required.

### 4 — GDB Integration (not in this repository)

A `ptrace` attach-mode layer, `engine/gdb_integration.c`, is described in [`docs/GDB_CITATIONS.md`](docs/GDB_CITATIONS.md) but its source is not included here. The Makefile builds it if the file is added. No current feature depends on it.

---

## The Eight Demo Bugs

`target/target_app.c` contains eight memory defects that are deliberately hard to catch — the kind that pass code review and survive unit tests:

| # | Bug | Why It's Hard to Catch | Reported as |
|---|---|---|---|
| 1 | `calloc(n, sizeof(char*))` instead of `sizeof(Event)` | Compiles silently; both args are `size_t`. | `OVERFLOW` |
| 2 | Ref-count release checks `< 0` instead of `<= 0` | Unit tests verify the counter changes, not that `free()` is ever called. | `LEAK` |
| 3 | Write through a stale pointer after `realloc` | With glibc it only fails if the block moves. | `USE_AFTER_FREE` |
| 4 | `malloc(strlen(s))` missing `+1` | The overflow is one implicit byte written by `strcpy`. | `OVERFLOW` |
| 5 | `cfg->buf` leaked in an error path that frees `cfg` | The `free(cfg->buf)` at the normal exit fools reviewers. | `LEAK` |
| 6 | `free()` of `r->msg`, an interior pointer | `msg` is an inline `char[64]` field, not a separate allocation. | `INVALID_FREE` |
| 7 | Object pool use-after-recycle | The address is unchanged after recycling. | not detected |
| 8 | `strdup()` return value discarded | Looks like defensive coding. Leaks on every call. | `LEAK` |

---

## Bug Classification

The `BugType` enum in `mem_engine.h` is a bitmask — a single block can carry multiple flags:

```c
typedef enum {
    BUG_LEAK           = 1 << 0,  // live at exit
    BUG_USE_AFTER_FREE = 1 << 1,  // write to a freed block
    BUG_DOUBLE_FREE    = 1 << 2,  // free() called twice
    BUG_INVALID_FREE   = 1 << 3,  // pointer not from malloc
    BUG_OVERFLOW       = 1 << 4,  // tail canary corrupted
    BUG_UNDERFLOW      = 1 << 5,  // head canary corrupted
    BUG_REALLOC_LEAK   = 1 << 6,  // reserved, not reported
    BUG_STALE_REALLOC  = 1 << 7,  // block was moved by realloc
} BugType;
```

---

## Dashboard Panels

| Panel | Description |
|---|---|
| **Heap Timeline** | Live heap bytes over execution time. Bug markers as vertical dashed lines. |
| **Heap Fragmentation** | Score over time, with a slider and an address map of the live blocks at each step. |
| **Bug Report** | Defects table, filterable by type, with addresses, call sites and details. |
| **Allocation Hotspots** | Call sites ranked by allocation count. |
| **Size Distribution** | Histogram of allocation sizes. |
| **Realloc Pressure** | Each realloc with its old and new address and size. |
| **Raw Event Stream** | Every event with timestamp, address and call site. |

The fragmentation score is `1 − largest hole ÷ all hole bytes`, where holes are the gaps between live tracked blocks after guard space is subtracted. It describes the *instrumented* heap: gaps also include quarantined blocks and memory the engine does not track (such as libc's own buffers), so treat it as a trend rather than an exact measure.

The built page is committed, so viewing it needs no Node. To change it, edit `dashboard/app/` and run `make dashboard`.

---

## Prerequisites

| Requirement | Version | Notes |
|---|---|---|
| GCC | ≥ 9.0 | Needs `--wrap` linker support |
| GNU Make | ≥ 4.0 | |
| Linux (x86-64) | — | `backtrace()`, `/proc` needed |
| Python 3 | ≥ 3.8 | For `scripts/analyze.py` and test harness |
| Browser | Any modern | For `dashboard/memanalyzer_v2.html` |
| Node.js | ≥ 20.19 | Only to rebuild the dashboard |

---

## Build & Run

```bash
# Build instrumented target
make

# Run the demo, refresh dashboard/
make run

# View terminal report (no browser)
python3 scripts/analyze.py

# Leak summary for an uninstrumented binary
make run-preload

# Library for your own program
make lib

# Run test suite and static analysis
make test
make check

# Rebuild the React dashboard (needs Node)
make dashboard

# Clean build artifacts
make clean
```

---

## Engine Configuration

Constants in `engine/mem_engine.h`:

```c
#define ENGINE_MAX_ALLOCS     131072   // shadow heap pool size
#define ENGINE_MAX_STACK_DEPTH    16   // frames captured per alloc
#define ENGINE_CANARY_VALUE  0xDEADBEEFCAFEBABEULL
#define ENGINE_CANARY_SIZE       16   // guard bytes before/after
#define ENGINE_REDZONE_SIZE     128   // slack that absorbs overruns
#define ENGINE_QUARANTINE_BLOCKS 256  // freed blocks kept under watch
#define ENGINE_HASH_BUCKETS    1024   // hash table width
#define ENGINE_JSON_PATH  "memtrace.json"
#define ENGINE_FLUSH_INTERVAL      1  // events between fflush()
```

---

## License

MIT — see [`LICENSE`](LICENSE). `engine/gdb_integration.c`, if added, contains GDB-derived sections under **GPL v3**; see [`docs/GDB_CITATIONS.md`](docs/GDB_CITATIONS.md).
