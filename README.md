# MemAnalyzer v2

**GCC-based Dynamic Memory Profiler — Introspection Engine**  
*PSU Systems Project*

A runtime memory bug detector for C and C++ programs on Linux, built around a custom **introspection engine** written in C. The engine takes the place of `malloc`, `free` and the rest of the allocator, maintains a shadow heap with canary guards and a quarantine for freed blocks, and streams structured telemetry to a React + D3 dashboard for interactive analysis.

Detected bug classes: **memory leaks**, **use-after-free** (writes always; reads in guard mode), **double free**, **invalid free**, and **heap overflow/underflow**.

---

## Demo

The dashboard opens with a plain-language guide: a topic menu explaining each kind of mistake with an everyday comparison, and a step-by-step tour of the charts.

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

**Without rebuilding it** — preload the engine:

```bash
LD_PRELOAD=$PWD/build/libmemanalyzer.so ./your_app
```

**Or link it in:**

```bash
gcc -g -fno-builtin your_app.c build/memanalyzer.o -rdynamic -lpthread -ldl -o your_app
```

Either way the program writes `memtrace.json` to its current directory. Load that file in the dashboard or pass it to `scripts/analyze.py`. Allocations made by shared libraries, including ones you can't rebuild, are traced too.

**Catch reads of freed memory** with guard mode:

```bash
MEMANALYZER_GUARD=1 LD_PRELOAD=$PWD/build/libmemanalyzer.so ./your_app
```

Each block gets its own pages, which are made inaccessible on `free()`. The first read or write of a freed block is reported with the function that did it, and the program carries on. It costs at least 4 KB per live block.

Good to know:

- Build with `-g -rdynamic` to see function names; otherwise call sites show as `binary+0xOFFSET` (feed to `addr2line`). `-fno-builtin` stops GCC from optimising allocations away.
- A freed block is watched while it is in the quarantine: the last 256 freed.
- Without guard mode, reads of freed memory are not detected. In guard mode, passing freed memory to a system call makes the call fail with `EFAULT` without a report.
- Guard mode uses a `SIGSEGV` handler; a program that installs its own replaces it.
- A program that crashes or ends with `_exit()` leaves a readable trace with no leak report.
- Only the launched process is traced (following `exec`), not its children.
- Programs that ship their own allocator (jemalloc, tcmalloc) or are statically linked (`-static`) are not supported.
- Reuse inside a custom object pool is invisible: the pool never calls `free()`.
- Up to 131,072 blocks are tracked at once; the run reports how many were missed beyond that.

---

## Bare-metal kernel

`kernel/` is a small x86-64 kernel with no operating system under it: a Multiboot entry that switches to long mode, its own page tables, a page-fault handler, serial drivers and a `kmalloc` that gives every object its own pages between unmapped guard pages (the idea behind Linux's KFENCE). Its buggy "subsystems" are caught by the MMU, and the trace leaves through the second serial port in the dashboard's format.

```bash
sudo apt install qemu-system-x86
```

```bash
make kernel-test   # boot it in QEMU and check the findings
```

It is a teaching kernel run in emulation, not a Linux kernel or module: one CPU, no processes, no interrupts beyond the page fault.

---

## Deployment

`.github/workflows/deploy.yml` runs on every push to `main`, weekly, and on demand. It runs the full CI, pushes two images to GHCR, publishes the dashboard to GitHub Pages and, if configured, rolls out to Kubernetes.

**One-time setup**

1. *Settings → Pages → Source:* **GitHub Actions**. The site is then at `https://udogg.github.io/MemAnalyzer/` (`kernel.html` shows the kernel run).
2. *Optional, your own cluster:* add a repository secret `KUBE_CONFIG` with a kubeconfig whose namespace you want to use, and make both GHCR packages public (or add a pull secret).

```bash
docker build -t memanalyzer . && docker run --rm -p 8080:8080 memanalyzer
```

**Automatic updates.** Dependabot checks npm, Docker and Actions weekly. `automerge.yml` merges minor and patch npm and Docker updates once CI passes, then redeploys; major versions and Actions updates wait for you. The weekly rebuild picks up base-image patches. GitHub pauses scheduled workflows after 60 days without repository activity, so re-enable it from the Actions tab if that happens.

---

## Project Structure

```
memanalyzer/
├── engine/                         # The introspection engine (C)
│   ├── mem_engine.h                #   Types, BugType enum, configuration
│   ├── mem_engine.c                #   Shadow heap, canaries, guard mode, JSON
│   └── interpose.c                 #   The replacement malloc / free / …
├── target/target_app.c             # 8 nuanced, non-obvious memory bugs
├── dashboard/
│   ├── app/                        #   React + D3 source (Vite)
│   ├── memanalyzer_v2.html         #   Built single-file dashboard
│   └── memtrace.json               #   Demo trace (refreshed by make run)
├── kernel/                         # Bare-metal x86-64 kernel with a guarded kmalloc
├── deploy/k8s/                     # Deployment, Service, kernel Job
├── tests/                          # Unit, libc, shared-library, guard, crash
├── scripts/                        # run_tests.sh, analyze.py, embed_demo.py
├── docs/ENGINE_DESIGN.md           # Architecture deep-dive
└── Makefile
```

---

## How the Engine Works

**Interposition (`interpose.c`).** The engine defines `malloc`, `free`, `realloc`, `calloc`, `strdup`, the aligned allocators and `malloc_usable_size`. Definitions in the program, or in a preloaded library, take precedence over glibc's for every caller in the process. glibc's allocator stays available as `__libc_malloc` and friends.

**Shadow heap (`mem_engine.c`).** Every block is padded and recorded:

```
[ head canary (16) ][ user data (N bytes) ][ tail canary (16) ][ red zone (128) ]
```

- Records come from a static pool and are found through a hash table.
- Canaries are checked at `free()`, `realloc()` and exit.
- Freed blocks are filled with `0xDE` and held in a quarantine; a changed byte is a use-after-free write. `realloc` always moves the block, so stale pointers are caught too.
- At exit, glibc is asked to free its own buffers, then whatever is still live is a leak.

**Reporter.** Events are written to `memtrace.json` as they happen, followed by leak events and a `stats` block at exit.

See [`docs/ENGINE_DESIGN.md`](docs/ENGINE_DESIGN.md) for details.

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
| GCC | ≥ 9.0 | |
| GNU Make | ≥ 4.0 | |
| Linux with glibc (x86-64) | — | Uses `__libc_malloc`, `backtrace()`, `/proc` |
| Python 3 | ≥ 3.8 | For `scripts/analyze.py` and the tests |
| Browser | Any modern | For `dashboard/memanalyzer_v2.html` |
| Node.js | ≥ 20.19 | Only to rebuild the dashboard |

---

## Build & Run

```bash
make               # build the demo
make run           # run it, refresh dashboard/
make run-preload   # run the demo built without the engine, preloaded
make lib           # engine for your own program
make test          # test suite
make check         # cppcheck
make kernel-test   # boot the kernel in QEMU
make site          # the web site, into build/site/
make dashboard     # rebuild the React dashboard (needs Node)
make clean
python3 scripts/analyze.py   # terminal report
```

---

## Engine Configuration

Constants in `engine/mem_engine.h`:

```c
#define ENGINE_MAX_ALLOCS     131072   // shadow heap pool size
#define ENGINE_MAX_STACK_DEPTH    16   // frames captured per alloc
#define ENGINE_CANARY_VALUE  0xDEADBEEFCAFEBABEULL
#define ENGINE_CANARY_SIZE        16   // guard bytes before/after
#define ENGINE_REDZONE_SIZE      128   // slack that absorbs overruns
#define ENGINE_QUARANTINE_BLOCKS 256   // freed blocks kept under watch
#define ENGINE_HASH_BUCKETS     1024   // hash table width
#define ENGINE_JSON_PATH  "memtrace.json"
#define ENGINE_FLUSH_INTERVAL      1   // events between fflush()
```

---

## License

MIT — see [`LICENSE`](LICENSE).
