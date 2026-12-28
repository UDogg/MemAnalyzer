#!/usr/bin/env python3
"""Embed a trace into the dashboard as the data it opens with.

usage: embed_demo.py [trace.json page.html]
"""
import json
import pathlib
import re
import sys

root = pathlib.Path(__file__).resolve().parent.parent
trace, page = (map(pathlib.Path, sys.argv[1:3]) if len(sys.argv) == 3 else
               (root / "dashboard" / "memtrace.json",
                root / "dashboard" / "memanalyzer_v2.html"))
data = json.loads(trace.read_text())
blob = json.dumps(data, separators=(",", ":")).replace("</", "<\\/")

tag = r'(<script id="demo-trace" type="application/json">).*?(</script>)'
html, n = re.subn(tag, lambda m: m[1] + blob + m[2], page.read_text(), flags=re.S)
if n != 1:
    raise SystemExit("demo-trace tag not found")
page.write_text(html)
