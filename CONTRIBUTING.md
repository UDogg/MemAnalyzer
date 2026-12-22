# Contributing

Requires Linux (x86-64), GCC, GNU Make and Python 3.8+. `make check` also
needs cppcheck.

```bash
make test
make check
```

- Add a test to `tests/test_canary.c` for any change in detection behaviour.
- The bugs in `target/target_app.c` are intentional. If you change them,
  update the expected counts in `scripts/run_tests.sh`.
- `make run` regenerates `dashboard/memtrace.json` and the demo data embedded
  in the dashboard. Commit them only when the trace format or demo changes.
