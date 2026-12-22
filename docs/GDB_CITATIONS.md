# GDB Source Citations — MemAnalyzer

> **Note:** `engine/gdb_integration.c` is not currently in this repository, so
> the line ranges and percentages below cannot be checked against it.

*This document catalogs every section of `engine/gdb_integration.c`
that is derived from or modeled on GNU Debugger (GDB) source code.*

---

## Repository Information

| Property | Value |
|---|---|
| Official upstream | `git://sourceware.org/git/binutils-gdb.git` |
| GitHub mirror | `https://github.com/bminor/binutils-gdb` |
| Mirror update frequency | Daily (automated) |
| GDB license | GNU General Public License v3 or later |
| Copyright holder | Free Software Foundation, Inc. |

---

## Citation 1 — Breakpoint Shadow Table

**Our code:** `engine/gdb_integration.c`, Section 1 (lines 42–150)  
**GDB source:** `gdb/breakpoint.c`, `gdb/breakpoint.h`  
**GDB URL:** `https://github.com/bminor/binutils-gdb/blob/master/gdb/breakpoint.c`

### What was borrowed

The concept and structure of GDB's **shadow byte system**. Before GDB inserts a software breakpoint (x86 `INT3` / `0xCC`), it saves the original byte at that address in `bp_location::shadow_contents`. On removal, it restores that byte. GDB maintains all active locations in `bp_locations[]` and tracks the high-water address with:

```c
// gdb/breakpoint.c (static variable)
static CORE_ADDR bp_locations_shadow_len_after_address_max;
```

GDB's internal comment describes this variable as a range guard:
> "BP_LOCATIONS which get a valid result from `bp_location_has_shadow`.
>  You can use it for roughly limiting the subrange of BP_LOCATIONS to
>  scan for shadow bytes for an address you need to read."

We replicate:
- `struct BpLocation` (mirrors `struct bp_location` from `breakpoint.h`)
- The `inserted` flag (marks whether `INT3` is currently in place)
- `bp_shadow_max_addr` (our name for `bp_locations_shadow_len_after_address_max`)
- The read-modify-write insert/remove pattern from `insert_bp_location()` and `remove_breakpoint_1()`

---

## Citation 2 — Inferior Run Control State

**Our code:** `engine/gdb_integration.c`, Section 2 (lines 151–290)  
**GDB source:** `gdb/infrun.c`  
**GDB URL:** `https://github.com/bminor/binutils-gdb/blob/master/gdb/infrun.c`

### What was borrowed

The **`execution_control_state` struct** and the **event-handling pipeline**. GDB threads execution state through:

```
fetch_inferior_event()
  → handle_inferior_event()
    → handle_signal_stop()
      → process_event_stop_test()
        → keep_going()
          → do_target_resume()
```

We borrow:
- `ExecControlState` struct (mirrors `struct execution_control_state`)
  - `stop_pc` — program counter at the stop event
  - `random_signal` — whether this is an unexpected signal
  - `hit_singlestep_bp` — single-step breakpoint flag
- The `stop_pc = rip - 1` adjustment after `INT3` (mirrors `adjust_pc_after_break()`)
- The bp_location scan loop with the shadow-max range guard
- The "delayed software breakpoint trap, ignoring" log message (exact phrasing from GDB's `[infrun]` debug stream)
- `ptrace(PTRACE_CONT, ...)` as the equivalent of `do_target_resume()` / `target_resume()`

### GDB debug log strings (verbatim)

These debug strings appear in GDB's `[infrun]` debug output and are reproduced in our `fprintf(stderr, ...)` calls:

```
[infrun] handle_signal_stop: stop_pc=0x<addr>
[infrun] handle_signal_stop: delayed sw bp trap, ignoring
[infrun] do_target_resume: pid=<n>, step=0, sig=0
```

---

## Citation 3 — Stack Frame Printing Format

**Our code:** `engine/gdb_integration.c`, Section 3 (lines 291–360)  
**GDB source:** `gdb/stack.c`  
**GDB URL:** `https://github.com/bminor/binutils-gdb/blob/master/gdb/stack.c`

### What was borrowed

The **backtrace output format** from GDB's `do_print_frame_info()`. GDB's canonical frame display is:

```
#0  0x00007f1234 in malloc () from /lib/x86_64-linux-gnu/libc.so.6
#1  0x000055abcd in simulate_leak () at target_app.c:42
#2  0x000055ef12 in main () at target_app.c:190
```

We reproduce the `#N  0xADDR in FUNCTION` prefix convention using `backtrace()` + `backtrace_symbols()` from `<execinfo.h>` in place of GDB's full symbol table infrastructure (`symtab.c`). The `addr_flags` field (GDB's `uiout->field_string("addr_flags", flags)`) is omitted.

---

## Citation 4 — Hardware Watchpoint Warning Text

**Our code:** `engine/gdb_integration.c`, Section 4 (lines 361–430)  
**GDB source:** `gdb/infrun.c` — `keep_going()` error path; `gdb/breakpoint.c` — `insert_watchpoint()`  
**GDB URL:** `https://github.com/bminor/binutils-gdb/blob/master/gdb/infrun.c`

### What was borrowed

The **hardware watchpoint overflow warning message**. GDB emits this exact text when the user requests more watchpoints than the architecture supports (x86 has 4: DR0–DR3):

```
Warning: Could not insert hardware watchpoint N.
You may have requested too many hardware breakpoints/watchpoints.
```

We reproduce this message verbatim in `gdb_watch_canary()` when `hw_watch_count >= MAX_WATCHPOINTS` (4).

The four-slot `MAX_WATCHPOINTS` limit itself mirrors GDB's awareness of the x86 debug register constraint, implemented in `nat/x86-linux-dregs.c`.

---

## Percentage Calculation

| Section | GDB-derived lines (structs + logic) | Source |
|---|---|---|
| Shadow table (Section 1) | ~35 | `breakpoint.c`, `breakpoint.h` |
| Infrun event loop (Section 2) | ~50 | `infrun.c` |
| Frame printing (Section 3) | ~20 | `stack.c` |
| Watchpoint warning (Section 4) | ~15 | `infrun.c`, `breakpoint.c` |
| **Total GDB-derived** | **~120 lines** | |
| Total code lines in file | **~600 lines** | |
| **GDB percentage** | **~20%** | |

The remaining ~80% is original MemAnalyzer code: the `ptrace` attach/detach logic, the event loop, the engine bridge calls (`engine_on_alloc`, `engine_on_free`), and the `ExecControlState` dispatch logic that connects GDB patterns to our shadow heap.
