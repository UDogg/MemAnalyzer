#!/usr/bin/env python3
"""
scripts/analyze.py  —  MemAnalyzer CLI Report Generator

Reads a memtrace.json produced by the engine and prints a
structured terminal report. Useful for CI pipelines where
you want a text summary without opening the dashboard.

Usage:
    python3 scripts/analyze.py [path/to/memtrace.json]
    python3 scripts/analyze.py             # defaults to dashboard/memtrace.json
"""

import json, sys, os
from collections import defaultdict, Counter

RED    = "\033[0;31m";  GREEN  = "\033[0;32m"
YELLOW = "\033[1;33m";  CYAN   = "\033[0;36m"
BOLD   = "\033[1m";     DIM    = "\033[2m";    NC = "\033[0m"

def fmt_bytes(n):
    if n >= 1_048_576: return f"{n/1_048_576:.2f} MB"
    if n >= 1_024:     return f"{n/1_024:.1f} KB"
    return f"{n} B"

def severity_color(bug):
    if bug in ("USE_AFTER_FREE", "DOUBLE_FREE", "OVERFLOW", "UNDERFLOW"):
        return RED
    if bug in ("LEAK", "STALE_REALLOC"):
        return YELLOW
    return CYAN

def load_trace(path):
    """Parse a trace; rebuild what we can if the program died mid-run."""
    with open(path) as f:
        text = f.read()
    try:
        return json.loads(text)
    except ValueError:
        if not text.startswith('{\n  "events": ['):
            raise

    events = []
    for line in text.splitlines():
        try:
            events.append(json.loads(line.strip().rstrip(",")))
        except ValueError:
            pass                      # header, or a half-written last line
    events = [e for e in events if isinstance(e, dict) and "type" in e]

    of = lambda kind: [e for e in events if e["type"] == kind]
    bugs = Counter(e.get("bug") for e in of("BUG"))
    last = events[-1] if events else {}
    return {"events": events, "truncated": True, "stats": {
        "total_allocs": len(of("ALLOC")),
        "total_frees": len(of("FREE")),
        "total_reallocs": len(of("REALLOC")),
        "total_bytes_allocated": sum(e["size"] for e in of("ALLOC"))
                                 + sum(e["new_size"] for e in of("REALLOC")),
        "peak_live_bytes": max((e["live_bytes"] for e in events), default=0),
        "current_live_bytes": last.get("live_bytes", 0),
        "current_live_count": last.get("live_count", 0),
        "bugs_detected": sum(bugs.values()),
        "canary_violations": bugs["OVERFLOW"] + bugs["UNDERFLOW"],
        "double_frees": bugs["DOUBLE_FREE"],
        "use_after_frees": bugs["USE_AFTER_FREE"],
    }}

def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "dashboard/memtrace.json"
    if not os.path.exists(path):
        print(f"{RED}Error:{NC} File not found: {path}")
        sys.exit(1)

    try:
        data = load_trace(path)
    except ValueError as err:
        print(f"{RED}Error:{NC} {path} is not a trace: {err}")
        sys.exit(2)

    events = data.get("events", [])
    stats  = data.get("stats", {})
    bugs   = [e for e in events if e["type"] == "BUG"]
    allocs = [e for e in events if e["type"] == "ALLOC"]

    # ── Header ──────────────────────────────────────────────
    print(f"\n{BOLD}{'═'*62}{NC}")
    print(f"{BOLD}  MemAnalyzer v2  —  Post-Run Analysis Report{NC}")
    print(f"{BOLD}{'═'*62}{NC}")
    print(f"  Trace file : {DIM}{path}{NC}")
    print(f"  Events     : {len(events)}")
    if data.get("truncated"):
        print(f"  {YELLOW}Trace ended early (crash or kill): no leak report.{NC}")
    if stats.get("untracked_allocs"):
        print(f"  {YELLOW}{stats['untracked_allocs']} allocations were not checked.{NC}")

    # ── Stats summary ────────────────────────────────────────
    print(f"\n{BOLD}  Runtime Statistics{NC}")
    print(f"  {'─'*40}")
    s = stats
    print(f"  {'Total allocations':<28} {s.get('total_allocs',0)}")
    print(f"  {'Total frees':<28} {s.get('total_frees',0)}")
    print(f"  {'Total reallocs':<28} {s.get('total_reallocs',0)}")
    print(f"  {'Bytes allocated':<28} {fmt_bytes(s.get('total_bytes_allocated',0))}")
    print(f"  {'Bytes freed':<28} {fmt_bytes(s.get('total_bytes_freed',0))}")
    print(f"  {'Peak live heap':<28} {CYAN}{fmt_bytes(s.get('peak_live_bytes',0))}{NC}")
    print(f"  {'Live at exit (leaked)':<28} {RED}{fmt_bytes(s.get('current_live_bytes',0))}{NC}  ({s.get('current_live_count',0)} blocks)")

    # ── Bug summary ──────────────────────────────────────────
    print(f"\n{BOLD}  Bug Summary{NC}")
    print(f"  {'─'*40}")
    bug_counts = Counter(e.get("bug","?") for e in bugs)
    if not bug_counts:
        print(f"  {GREEN}No bugs detected.{NC}")
    else:
        for bug, count in sorted(bug_counts.items(), key=lambda x: -x[1]):
            col = severity_color(bug)
            print(f"  {col}{'●'}{NC}  {bug:<24} {count:>4} occurrence{'s' if count!=1 else ''}")
        print(f"\n  {'Total bugs':<28} {RED}{BOLD}{sum(bug_counts.values())}{NC}")
        print(f"  {'Canary violations':<28} {s.get('canary_violations',0)}")
        print(f"  {'Double-frees':<28} {s.get('double_frees',0)}")
        print(f"  {'Use-after-frees':<28} {s.get('use_after_frees',0)}")

    # ── Hotspots ─────────────────────────────────────────────
    print(f"\n{BOLD}  Allocation Hotspots (top 8 call sites){NC}")
    print(f"  {'─'*40}")
    site_counts = Counter(e.get("site","unknown") for e in allocs)
    for site, cnt in site_counts.most_common(8):
        bar = "█" * min(cnt * 3, 24)
        print(f"  {cnt:>4}  {DIM}{bar:<24}{NC}  {site}")

    # ── Critical bugs detail ─────────────────────────────────
    critical = [e for e in bugs if e.get("bug") in
                ("USE_AFTER_FREE","DOUBLE_FREE","OVERFLOW","UNDERFLOW","INVALID_FREE")]
    if critical:
        print(f"\n{BOLD}  Critical Bug Detail{NC}")
        print(f"  {'─'*40}")
        for b in critical[:10]:
            col = severity_color(b.get("bug","?"))
            print(f"  {col}{b.get('bug','?'):<22}{NC}  addr={b.get('addr','?')}")
            if b.get("detail"):
                print(f"  {DIM}  └─ {b['detail'][:72]}{NC}")
            if b.get("site"):
                print(f"  {DIM}  └─ at {b['site']}{NC}")

    # ── Leak totals ──────────────────────────────────────────
    leaks = [e for e in bugs if e.get("bug") == "LEAK"]
    if leaks:
        leak_bytes = sum(e.get("size",0) for e in leaks)
        print(f"\n{BOLD}  Memory Leaks{NC}")
        print(f"  {'─'*40}")
        print(f"  {YELLOW}{len(leaks)} leaked blocks{NC}  ({fmt_bytes(leak_bytes)} total)")
        leak_sites = Counter(e.get("site","?") for e in leaks)
        for site, cnt in leak_sites.most_common(6):
            print(f"  {cnt:>4}×  {site}")

    print(f"\n{BOLD}{'═'*62}{NC}\n")

    # Exit code: non-zero if critical bugs found
    sys.exit(1 if critical else 0)

if __name__ == "__main__":
    main()
