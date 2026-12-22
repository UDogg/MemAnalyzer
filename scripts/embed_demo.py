#!/usr/bin/env python3
"""Embed dashboard/memtrace.json into the dashboard as its demo trace."""
import json
import pathlib
import re

root = pathlib.Path(__file__).resolve().parent.parent
page = root / "dashboard" / "memanalyzer_v2.html"
data = json.loads((root / "dashboard" / "memtrace.json").read_text())
blob = json.dumps(data, separators=(",", ":")).replace("</", "<\\/")

html, n = re.subn(r"^const DEMO_DATA = .*;$", lambda _: f"const DEMO_DATA = {blob};",
                  page.read_text(), flags=re.M)
if n != 1:
    raise SystemExit("DEMO_DATA line not found")
page.write_text(html)
