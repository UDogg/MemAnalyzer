# Changelog

## 2.0.0

### Fixed
- The build no longer fails when `engine/gdb_integration.c` is absent.
- Added the missing `--wrap=strdup,strndup` link flags.
- Double frees and invalid frees are reported instead of crashing.
- `realloc` of an untracked pointer no longer shifts its contents.
- Returned pointers are 16-byte aligned, as `malloc` guarantees.
- Demo bug #2 now leaks, as described (it previously freed early).
- The `LD_PRELOAD` demo runs an uninstrumented binary and finishes.
- The test script no longer exits after its first passing check.

### Added
- React + D3 dashboard with bug filters and a fragmentation timeline and
  heap map.
- Use-after-free and stale-`realloc` write detection (poison + quarantine).
- Call sites reported as `op@function+offset`.
- `make check`, a CI workflow and a larger unit test suite.

### Changed
- The dashboard demo is generated from a real engine run.
- Canaries are 16 bytes, followed by a 128-byte red zone.
- Removed the `engine.so` target (the library could not be loaded) and the
  unused `MA_INSTRUMENT` macros.
