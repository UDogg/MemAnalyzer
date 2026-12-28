#!/usr/bin/env python3
"""Check that the kernel run found exactly the planted bugs."""
import json
import sys

EXPECTED = [
    ("OVERFLOW", "fs_copy_name", "tail canary"),
    ("OVERFLOW", "dma_fill_ring", "write into the guard page, in dma_fill_ring"),
    ("USE_AFTER_FREE", "sched_reap_task", "read of a freed object, in sched_reap_task"),
    ("USE_AFTER_FREE", "timer_cancel", "write to a freed object, in timer_cancel"),
    ("DOUBLE_FREE", "tty_close", "already freed"),
    ("INVALID_FREE", "irq_unregister", "not the start"),
    ("LEAK", "net_rx_init", "still allocated"),
]

with open(sys.argv[1]) as f:
    data = json.load(f)
bugs = [e for e in data["events"] if e["type"] == "BUG"]

ok = len(bugs) == len(EXPECTED)
for bug, (kind, site, detail) in zip(bugs, EXPECTED):
    good = bug["bug"] == kind and bug["site"] == site and detail in bug["detail"]
    print(("  PASS  " if good else "  FAIL  ") + f"{bug['bug']:<15} {bug['site']:<16} {bug['detail']}")
    ok &= good
s = data["stats"]
ok &= s["total_allocs"] == s["total_frees"] + s["current_live_count"]
print(f"  {len(bugs)} findings, {len(EXPECTED)} expected")
sys.exit(0 if ok else 1)
