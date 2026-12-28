# Contributing

Requires Linux (x86-64), GCC, GNU Make and Python 3.8+. `make check` also
needs cppcheck. The dashboard needs Node 20.19+.

```bash
make test
make check
```

- Add a test under `tests/` for any change in detection behaviour.
- Code in `engine/` runs inside `malloc`: set `engine_busy` around anything
  that may allocate, and keep it built with `-fno-builtin`.
- The bugs in `target/target_app.c` are intentional. If you change them,
  update the expected counts in `scripts/run_tests.sh`.
- Dashboard source is in `dashboard/app/`; `make dashboard` tests and rebuilds
  it. Never edit `dashboard/memanalyzer_v2.html` by hand.
- `make run` regenerates `dashboard/memtrace.json` and the demo data embedded
  in the dashboard. Commit them only when the trace format or demo changes.
