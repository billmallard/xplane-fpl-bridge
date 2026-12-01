# xplane-fpl-bridge

An X-Plane 12 plugin that lets [fix-gateway](https://github.com/billmallard/fix-gateway)
and [pyEfis](https://github.com/billmallard/pyEfis) share a flight plan with
X-Plane's own navigator. Build a route on the pyEfis flight plan page, and it
appears on X-Plane's G1000, so the sim's autopilot in NAV flies the route the
glass shows. Edit it on the G1000, and fix-gateway hears about it.

X-Plane's flight plan can only be read or written from inside X-Plane, which
is why this plugin exists. It is deliberately thin: it loads, saves and reads
back plans, reports pilot edits and the active entry, and sets the active
entry. Every decision (what to send, whether X-Plane reproduced it, when to
roll back) is made in fix-gateway's `xplane` plugin, in Python, where it can be
tested without the sim.

**Status: 0.1, in development.** The plugin and its protocol are built and
unit-tested, and the G1000 bench check passed on X-Plane 12.4.4
([bench/2026-12-01-fplx3-g1000.md](bench/2026-12-01-fplx3-g1000.md)). fix-gateway's
side (FPLX4) is not written yet. Design: AeroCommons brief FPLX1;
backlog item FPLX3 ([fix-gateway#279](https://github.com/billmallard/fix-gateway/issues/279)).

- Install: [docs/INSTALL.md](docs/INSTALL.md)
- Wire protocol: [docs/PROTOCOL.md](docs/PROTOCOL.md)
- Bench check on the G1000: [docs/BENCH.md](docs/BENCH.md)

## Build

Tests build with any C99 compiler and CMake; the plugin also needs the X-Plane
SDK, which `tools/fetch_sdk.py` downloads and checks against a pinned SHA-256.

```sh
python tools/fetch_sdk.py sdk
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DXPSDK=$PWD/sdk/SDK
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The plugin lands in `build/xplane-fpl-bridge/64/`. On Windows with the MSVC
Build Tools, `build.bat [X-Plane folder]` does all of that and can install it.
CI builds `win.xpl`, `mac.xpl` (universal) and `lin.xpl` and packages the
install zip; a `v*` tag publishes it as a release.

## Layout

| Path | What |
|---|---|
| `src/plugin.c` | X-Plane glue: finds the 12.1 flight plan API at start, reads `config.txt`, runs the rest from the flight loop |
| `src/core.c` | The protocol and its logic, with no X-Plane or socket code, so it is tested against a fake sim |
| `src/net.c` | Non-blocking TCP server, one client, newline-framed |
| `src/json.c` | The little JSON the protocol needs |
| `tests/` | `test_core` (fake sim), `test_json`, `test_net` (loopback bind refuses the LAN address) |

## Licence

Apache-2.0. The flight plan code started from
[xplane-bench](https://github.com/billmallard/xplane-bench) (Apache-2.0); see
[NOTICE](NOTICE). fix-gateway is GPL-2.0, which is why this lives in its own
repository: the two talk over a socket and share no code.
