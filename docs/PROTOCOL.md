# Protocol (version 1)

The link between this plugin, inside X-Plane, and fix-gateway's `xplane` plugin.
Design: AeroCommons brief FPLX1, sections 4.3 and 4.4.

- **TCP, newline-framed JSON.** One JSON object per line, UTF-8, `\n`
  terminated (`\r\n` is accepted). The plugin listens; fix-gateway connects.
- **One client at a time.** A new connection replaces the old one, since a
  bridge that restarted leaves a half-open socket behind.
- **Loopback by default** (`bind = 127.0.0.1` in `config.txt`). There is no
  authentication, so on a LAN anything that can reach the port can load a plan
  into the sim. Acceptable for a simulator; `INSTALL.md` says so.
- **Plan text is X-Plane's own `.fms` format** (1100 version), carried as one
  JSON string. The plugin never parses it; X-Plane does, when it loads it.
- **The plugin knows nothing about routes, segments or FIX keys.** fix-gateway
  translates, compares the read-back, and decides whether to keep or roll back.

## Generations

`gen` is an integer that names a version of the plan. fix-gateway gives every
push a `gen` greater than the last one it has seen from either side. When the
plugin sees a pilot edit, it bumps its own copy (`gen + 1`) and reports the plan
with it. After a push or rollback settles, the plugin's `gen` is at least the
request's.

## Flight plan ids

X-Plane's `XPLMNavFlightPlan`: `0` pilot primary, `1` copilot primary, `2`
pilot approach, `3` copilot approach (`4`/`5`, the FMS temporary plans, are not
used). Requests name a plan as `"plan": "primary" | "approach"` plus
`"device": 0 | 1` (default 0, the pilot side). Arrays indexed by plan id
(`active.dest`, `active.count`, `hello.device0.count`) use the numeric ids.

## From fix-gateway to the plugin

| `op` | Fields | Effect | Reply |
|---|---|---|---|
| `hello` | | | `hello` again |
| `get` | `device`? | | `plan` with `reason: "request"` |
| `push` | `gen`, `plan` (.fms text), `device`? | Saves the device's current plan and active entries as the rollback copy, then loads the new text | `ack` now; `pushed` after the settle time |
| `rollback` | `gen`? | Reloads the rollback copy (the plan before the latest push), then restores each plan's active entry | `ack` now; `rolled_back` after the settle time |
| `set_dest` | `plan`, `index`, `device`? | Fly toward entry `index`, on the leg from `index - 1` | `ack` |
| `direct_to` | `plan`, `index`, `device`? | Fly direct from present position to entry `index` | `ack` |
| `hb` | `steer` (0 or 1), `fd` (0 or 1)? | Arms or disarms the steering and flight director watchdogs (below) | none |

A push or rollback that is still settling refuses another (`busy`).

## From the plugin to fix-gateway

Every message has a `type`.

**`hello`**, on connect and on request:

```json
{"type":"hello","proto":1,"plugin":"0.1.0","xplane":12400,"xplm":420,
 "aircraft":"Cirrus SR22.acf","api":true,
 "device0":{"save_len":812,"count":[6,0,9,0]},"settle_ms":4000,"watchdog_ms":2000,"watchdog_fd":1}
```

- `api: false` means this X-Plane has no flight plan API (before 12.1). Every
  request but `hello` then fails with `no_api`, and nothing else is sent but
  heartbeats.
- `device0` is what the pilot-side unit answers with: how long its saved plan
  is, and each plan id's entry count. A third-party navigator answers nothing
  at all. Telling that apart from an empty default unit is still open (FPLX2
  measures it).

**`plan`**, a snapshot. `reason` is `"connect"` (sent right after `hello`),
`"request"` (a `get`) or `"edit"` (the pilot changed the plan in the sim;
`gen` is bumped). **`pushed`** and **`rolled_back`** are the read-back after
a push or rollback settles, with the request's `gen`. All four carry the same
body:

```json
{"type":"pushed","gen":7,"device":0,
 "plan":"I\n1100 Version\nCYCLE 2511\n...",
 "entries":{"primary":[{"type":1,"id":"KSBA","alt":0,"lat":34.426212,"lon":-119.840378},...],
            "approach":[...]},
 "dest":{"primary":1,"approach":-1}}
```

- `plan` is what X-Plane saves back (`XPLMSaveFMSFlightPlan`), so fix-gateway
  can compare it with what it sent. `truncated: true` is added if it was over
  64 KB.
- `entries` are `XPLMGetFMSFlightPlanEntryInfo` for each entry: `type` is
  `XPLMNavType` (1 airport, 2 NDB, 4 VOR, 512 fix, 2048 lat/lon, ...), `alt`
  in feet.
- `dest` is each plan's active (destination) entry index.

**`active`**, when any plan's active entry or entry count changes, and once on
connect:

```json
{"type":"active","dest":[3,-1,0,-1],"count":[6,0,9,0]}
```

**`ack`**: `{"type":"ack","op":"push","gen":7}` (`gen` on push and rollback).

**`error`**: `{"type":"error","op":"push","gen":8,"code":"busy","msg":"..."}`.
Codes: `bad_message`, `unknown_op`, `busy`, `no_api`, `bad_index`,
`no_rollback`, `too_big`.

- `watchdog_ms` (plugin 0.2.0 and later) says the plugin watches fix-gateway's
  heartbeat; fix-gateway sends `hb` only to a plugin that says so, since an
  older one answers it `unknown_op`.
- `watchdog_fd` (plugin 0.3.0 and later) says the plugin also watches `fd`.

**`hb`**: `{"type":"hb","seq":42}` once a second. A link with no line for a few
seconds is lost.

## The steering watchdog (XPSTEER2)

While its flight plan engine steers X-Plane's autopilot, fix-gateway sets
`sim/operation/override/override_gps` and writes the GPS course and deviation
over UDP (fix-gateway XPSTEER1). The flag lives in X-Plane: if fix-gateway
died with it set, the autopilot in NAV would fly the last needle written, a
frozen course and deviation, and nothing outside X-Plane could clear it.

So fix-gateway sends `{"op":"hb","steer":1}` once a second while it steers,
and at once when that changes (`steer` 0 when it does not). The plugin clears
the flag (writes 0) and logs it when the latest `hb` said `steer` 1 and then

- the link drops, or
- no line at all has come from fix-gateway for `watchdog_ms` (`config.txt`,
  default 2000).

Once per loss: the next `hb` with `steer` 1 arms it again. The plugin never
sets the flag, and never touches it unless fix-gateway said it steers, so a
flag another add-on owns is left alone. A flag that already reads 0 is not
written.

## The flight director watchdog (ATTWDOG1)

fix-gateway's `xplane_inner` plugin flies X-Plane's servos through
`sim/operation/override/override_flightdir`, writing the flight director's
pitch and bank at 20 Hz (fix-gateway ATTX1). X-Plane flies the last pitch and
bank written for as long as the override stays set (fix-gateway XPB-035), so
a gateway that died engaged would leave the airplane in a held attitude.

So the same `hb` carries `fd` 1 while `xplane_inner` holds the override, and
`fd` 0 when it does not. When the latest `hb` said `fd` 1 and the link then
drops or goes quiet for `watchdog_ms`, the plugin

- runs `sim/autopilot/servos_fdir_off`, so X-Plane's servos and flight
  director are off, and then
- writes 0 to `override_flightdir`, `override_flightdir_ptch` and
  `override_flightdir_roll`, each that reads set,

and logs it. The rules are the GPS flag's: once per loss, never set, left
alone unless fix-gateway said `fd` 1, and nothing is done when all three
already read 0 (fix-gateway let go itself). An `hb` without `fd` is `fd` 0.
Without the three datarefs or the command the watchdog is off, and `hello`
carries no `watchdog_fd`.

Not covered: with crossfill off in fix-gateway (no `crossfill:` block, so no
link) there is no heartbeat, and a dead gateway still leaves either override
set.

## Edit detection

Once a second, while no push or rollback is settling, the plugin hashes the
pilot-side unit's saved plan text (less the altitude column of each entry line)
and the type and ident of each primary and approach entry. Coordinates and
altitudes are left out: in flight the navigator rewrites them by itself (the
departure airport's altitude at takeoff, conditional legs such as `(413)` every
second), which plugin 0.1.0 reported as an edit a second (FPLX2 bench flight,
2026-12-01).
A hash that differs from the last one is a pilot edit, unless it is the plan a
push or rollback just produced: that becomes the new baseline when it settles.

## Open until FPLX2 measures them

- Whether the saved text round-trips procedures exactly. It does **not**
  round-trip the text: X-Plane rewrites the cycle, airport coordinates and
  elevations, and spacing on save (bench, 2026-12-01), so compare plans by
  content, never by raw text. On the G1000 the saved text did not change on its
  own while idle (no spurious edits in two minutes). A rollback to "no plan"
  loads the empty saved header, and that clears both plans (bench, 2026-12-01).
- How a GNS 430/530 pair, device 1, and a default FMS answer.
- Which of the primary and approach plans is the one being flown: the API has
  no call for it, so the plugin reports both destinations.
