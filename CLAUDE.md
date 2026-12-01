# CLAUDE.md -- xplane-fpl-bridge

The X-Plane half of flight plan crossfill (AeroCommons FPLX3). Design authority:
brief `makerplane/briefs/xplane_fpl_sync.md` in maos-workspace (FPLX1), sections
4.3-4.6. fix-gateway's `xplane` plugin is the other end (FPLX4).

- **Keep the plugin thin.** Load, save, read back, edits, active entry, hello,
  heartbeat. No route logic, no FIX keys: those belong in fix-gateway, in Python.
- **`src/core.c` has no XPLM or socket code.** Logic goes there, behind
  `fplb_fms`, and gets a test in `tests/test_core.c` against the fake sim.
  `src/plugin.c` only adapts XPLM to it.
- **XPLM410 calls are resolved with `XPLMFindSymbol`, never linked.** Linking them
  would stop the plugin loading on X-Plane before 12.1. Do not define `XPLM410`.
- **Protocol changes** update `docs/PROTOCOL.md` in the same commit; a breaking
  one bumps `FPLB_PROTO`.
- **Apache-2.0.** Never copy fix-gateway (GPL-2.0) code in. The SDK is fetched
  (pinned SHA-256), never committed.
- Build and test: `README.md`. On the workstation, `build.bat` (MSVC 2017 Build
  Tools; its CMake is 3.12, hence `cmake_minimum_required(VERSION 3.12)`).
- No emojis. Commits carry `Backlog: FPLX3` (or the item) and `Board:` trailers.
