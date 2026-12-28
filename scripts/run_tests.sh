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

printf "\n  [5] Preloaded demo\n"
rm -f build/memtrace.json
check "preloaded demo exits 0" \
    sh -c 'cd build && LD_PRELOAD="$PWD/libmemanalyzer.so" ./target_plain'
check "same findings as the linked demo" \
    trace "dict(b) == {'LEAK': 19, 'OVERFLOW': 5, 'INVALID_FREE': 1, 'USE_AFTER_FREE': 1}"

printf "\n  [6] Shared libraries\n"
for mode in linked preloaded; do
    rm -f build/memtrace.json
    if [ $mode = linked ]; then
        check "$mode: runs" sh -c 'cd build && ./test_shlib'
    else
        check "$mode: runs" \
            sh -c 'cd build && LD_PRELOAD="$PWD/libmemanalyzer.so" ./plain_shlib'
    fi
    check "$mode: library's leak found, nothing else" \
        trace "[(x['bug'], x['size']) for x in e if x['type'] == 'BUG'] == [('LEAK', 77)]"
done

printf "\n  [7] Guard mode (reads of freed memory)\n"
for mode in linked preloaded; do
    rm -f build/memtrace.json
    if [ $mode = linked ]; then
        check "$mode: program survives" \
            sh -c 'cd build && MEMANALYZER_GUARD=1 ./test_guard'
    else
        check "$mode: program survives" sh -c \
            'cd build && MEMANALYZER_GUARD=1 LD_PRELOAD="$PWD/libmemanalyzer.so" ./plain_guard'
    fi
    check "$mode: read, write and realloc reported" \
        trace "[x['detail'].split()[0] for x in e if x['type'] == 'BUG'] == ['read', 'write', 'freed']"
done
rm -f build/memtrace.json
check "guard mode gives the demo the same findings" \
    sh -c 'cd build && MEMANALYZER_GUARD=1 ./memanalyzer_target'
check "guard demo counts" \
    trace "dict(b) == {'LEAK': 19, 'OVERFLOW': 5, 'INVALID_FREE': 1, 'USE_AFTER_FREE': 1}"

# Leave the linked demo's trace behind for the report check and CI artifact.
(cd build && ./memanalyzer_target) >/dev/null 2>&1

printf "\n  [8] CLI report\n"
python3 scripts/analyze.py build/memtrace.json >/dev/null 2>&1; rc=$?
check "analyze.py exits 1 on critical bugs" test "$rc" -eq 1

printf "\n  ─────────────────────────────────────────\n"
printf "  Results: ${GREEN}%d passed${NC}  ${RED}%d failed${NC}\n\n" $PASS $FAIL
[ $FAIL -eq 0 ]
