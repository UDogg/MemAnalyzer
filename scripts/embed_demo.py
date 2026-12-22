#!/usr/bin/env python3
"""Embed dashboard/memtrace.json into the dashboard as its demo trace."""
import json
import pathlib
import re

root = pathlib.Path(__file__).resolve().parent.parent
page = root / "dashboard" / "memanalyzer_v2.html"
data = json.loads((root / "dashboard" / "memtrace.json").read_text())
blob = json.dumps(data, separators=(",", ":")).replace("</", "<\\/")

tag = r'(<script id="demo-trace" type="application/json">).*?(</script>)'
html, n = re.subn(tag, lambda m: m[1] + blob + m[2], page.read_text(), flags=re.S)
if n != 1:
    raise SystemExit("demo-trace tag not found")
page.write_text(html)
