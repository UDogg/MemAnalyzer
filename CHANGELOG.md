# Changelog

## 2.0.0

### Fixed
- The build no longer fails over a source file that was never committed.
- Double frees and invalid frees are reported instead of crashing.
- Returned pointers are aligned as `malloc` and `posix_memalign` guarantee.
- `getline`, `reallocarray` and shared libraries no longer abort on tracked
  blocks.
- `fork()` no longer corrupts the trace.
- Blocks freed by destructors, and libc's own buffers, are not reported as
  leaks.
- Demo bug #2 now leaks, as described (it previously freed early).
- The test script no longer exits after its first passing check.

### Added
- A plain-language guide and tour on the dashboard.
- A bare-metal x86-64 kernel with a page-guarded `kmalloc`, run in QEMU.
- Docker images, Kubernetes manifests and a deploy workflow (GHCR, GitHub
  Pages, optional cluster rollout) with Dependabot auto-merge.
- Use-after-free and stale-`realloc` write detection (poison + quarantine).
- Guard mode (`MEMANALYZER_GUARD=1`) to catch reads of freed memory.
- Tracing of allocations made by shared libraries.
- Full detection under `LD_PRELOAD`, with no rebuild.
- React + D3 dashboard with bug filters and a fragmentation view.
- `make lib`, `make check`, a CI workflow and a larger test suite.

### Changed
- The engine replaces the allocator functions instead of using GCC `--wrap`,
  which could not see calls made by libraries.
- The dashboard demo is generated from a real engine run.

### Removed
- The GDB integration layer and its citations: its source was never part of
  the repository.
