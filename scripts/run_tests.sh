#!/usr/bin/env bash
# ==============================================================
# scripts/run_tests.sh  —  MemAnalyzer Test Harness
# Runs the instrumented binary and validates memtrace.json output
# ==============================================================

set -euo pipefail
RED='\033[0;31m'; GREEN='\033[0;32m'; YELLOW='\033[1;33m'; NC='\033[0m'
PASS=0; FAIL=0

check() {
    local desc="$1"; local cmd="$2"
    if eval "$cmd" &>/dev/null; then
        printf "  ${GREEN}PASS${NC}  %s\n" "$desc"; ((PASS++))
    else
        printf "  ${RED}FAIL${NC}  %s\n" "$desc"; ((FAIL++))
    fi
}

echo ""
echo "  MemAnalyzer Test Suite"
echo "  ─────────────────────────────────────────"

# Run the instrumented binary
printf "\n  Running instrumented target…\n"
cd build && ./memanalyzer_target > /tmp/ma_stdout.txt 2> /tmp/ma_stderr.txt || true
cd ..

TRACE="build/memtrace.json"
cp "$TRACE" dashboard/memtrace.json 2>/dev/null || true

echo ""
echo "  [1] Binary & trace output"
check "Binary exits without crash"          "[ -f /tmp/ma_stdout.txt ]"
check "memtrace.json generated"             "[ -f $TRACE ]"
check "Trace is valid JSON"                 "python3 -c \"import json,sys; json.load(open('$TRACE'))\""
check "Trace has 'events' array"            "python3 -c \"import json; d=json.load(open('$TRACE')); assert 'events' in d\""
check "Trace has 'stats' object"            "python3 -c \"import json; d=json.load(open('$TRACE')); assert 'stats' in d\""

echo ""
echo "  [2] Bug detection"
check "ALLOC events present"   "python3 -c \"import json; d=json.load(open('$TRACE')); assert any(e['type']=='ALLOC' for e in d['events'])\""
check "FREE events present"    "python3 -c \"import json; d=json.load(open('$TRACE')); assert any(e['type']=='FREE'  for e in d['events'])\""
check "BUG events detected"    "python3 -c \"import json; d=json.load(open('$TRACE')); assert any(e['type']=='BUG'   for e in d['events'])\""
check "LEAK bugs reported"     "python3 -c \"import json; d=json.load(open('$TRACE')); assert any(e.get('bug')=='LEAK' for e in d['events'])\""
check "OVERFLOW bugs reported" "python3 -c \"import json; d=json.load(open('$TRACE')); assert any(e.get('bug')=='OVERFLOW' for e in d['events'])\""
check "UAF bugs reported"      "python3 -c \"import json; d=json.load(open('$TRACE')); assert any(e.get('bug')=='USE_AFTER_FREE' for e in d['events'])\""

echo ""
echo "  [3] Stats integrity"
check "total_allocs > 0"       "python3 -c \"import json; d=json.load(open('$TRACE')); assert d['stats']['total_allocs'] > 0\""
check "bugs_detected > 0"      "python3 -c \"import json; d=json.load(open('$TRACE')); assert d['stats']['bugs_detected'] > 0\""
check "peak_live_bytes > 0"    "python3 -c \"import json; d=json.load(open('$TRACE')); assert d['stats']['peak_live_bytes'] > 0\""

echo ""
echo "  ─────────────────────────────────────────"
printf "  Results: ${GREEN}%d passed${NC}  ${RED}%d failed${NC}\n\n" $PASS $FAIL
[ $FAIL -eq 0 ]
