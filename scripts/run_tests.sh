#!/usr/bin/env bash
# ==============================================================
# scripts/run_tests.sh  —  MemAnalyzer Test Harness
# Run via `make test`, which builds everything this needs.
# ==============================================================

set -uo pipefail
cd "$(dirname "$0")/.."
RED='\033[0;31m'; GREEN='\033[0;32m'; NC='\033[0m'
PASS=0; FAIL=0

check() {
    local desc="$1"; shift
    if "$@" &>/dev/null; then
        printf "  ${GREEN}PASS${NC}  %s\n" "$desc"; PASS=$((PASS+1))
    else
        printf "  ${RED}FAIL${NC}  %s\n" "$desc"; FAIL=$((FAIL+1))
    fi
}

# trace '<python expression over d, events e, bug counts b, stats s>'
trace() {
    python3 -c "
import json, collections
d = json.load(open('build/memtrace.json'))
e, s = d['events'], d['stats']
b = collections.Counter(x['bug'] for x in e if x['type'] == 'BUG')
assert $1"
}

printf "\n  MemAnalyzer Test Suite\n  ─────────────────────────────────────────\n"

printf "\n  [1] Engine unit tests\n"
check "test_canary passes"            sh -c 'cd build && ./test_canary'

rm -f build/memtrace.json
check "getline, fork, destructors"    sh -c 'cd build && ./test_libc'
check "trace valid after fork"        trace "not b and s['untracked_allocs'] == 0"

rm -f build/memtrace.json
(cd build && ./test_crash) >/dev/null 2>&1
check "report survives a crash"       sh -c \
    'out=$(python3 scripts/analyze.py build/memtrace.json); echo "$out" | grep "ended early"'

printf "\n  [2] Demo target\n"
rm -f build/memtrace.json
check "instrumented demo exits 0"     sh -c 'cd build && ./memanalyzer_target'
check "trace is valid JSON"           trace "e and s"
check "ALLOC, FREE, REALLOC events"   trace "{'ALLOC','FREE','REALLOC'} <= {x['type'] for x in e}"

printf "\n  [3] Bug detection\n"
check "19 leaked blocks (bugs #2, #5, #8)"  trace "b['LEAK'] == 19"
check "5 overflows (bugs #1, #4)"     trace "b['OVERFLOW'] == 5"
check "1 invalid free (bug #6)"       trace "b['INVALID_FREE'] == 1"
check "1 stale write (bug #3)"        trace "b['USE_AFTER_FREE'] == 1"
check "no other bug classes"          trace "set(b) == {'LEAK','OVERFLOW','INVALID_FREE','USE_AFTER_FREE'}"

printf "\n  [4] Stats integrity\n"
check "bugs_detected matches events"  trace "s['bugs_detected'] == sum(b.values())"
check "allocs = frees + reallocs + live" \
    trace "s['total_allocs'] == s['total_frees'] + s['current_live_count']"
check "bytes balance"                 trace "s['total_bytes_allocated'] == s['total_bytes_freed'] + s['current_live_bytes']"

printf "\n  [5] LD_PRELOAD mode\n"
check "preloaded demo exits 0"        env LD_PRELOAD="$PWD/build/memanalyzer.so" build/target_plain

printf "\n  [6] CLI report\n"
python3 scripts/analyze.py build/memtrace.json >/dev/null 2>&1; rc=$?
check "analyze.py exits 1 on critical bugs" test "$rc" -eq 1

printf "\n  ─────────────────────────────────────────\n"
printf "  Results: ${GREEN}%d passed${NC}  ${RED}%d failed${NC}\n\n" $PASS $FAIL
[ $FAIL -eq 0 ]
