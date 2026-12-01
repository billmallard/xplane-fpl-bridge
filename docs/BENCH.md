# Bench check (FPLX3 definition of done, item 3)

On X-Plane 12.1+ with the default G1000 (SR22 or C172): a push, a read-back, a
rollback and a reported pilot edit, each logged. `tools/fplb_client.py` stands
in for fix-gateway and logs every line both ways to a JSON-lines file; that
file plus a screenshot of the G1000 FPL page at each step is the evidence.

## Setup

1. Install the plugin (`docs/INSTALL.md`), or on Windows with the MSVC Build
   Tools: `build.bat "<X-Plane 12 folder>"`.
2. Start X-Plane, load the SR22 on a runway at KSBA, and open the G1000 FPL page.
3. `Log.txt` shows `xplane-fpl-bridge: listening on 127.0.0.1:49820`.
4. On the same machine: `python tools/fplb_client.py --log bench-fplx3.jsonl`

On connect the client prints `hello` (check `api: true` and the X-Plane
version), a `plan` snapshot with `reason=connect`, and `active`.

## The four steps

| Step | Type at the prompt | Pass |
|---|---|---|
| Push | `push samples/ksba-ksmx-rnav30-gvo.fms` | `ack` at once; the G1000 shows KSBA to KSMX with the RNAV 30 via GVO |
| Read-back | (wait ~4 s) | `pushed gen=1` lists the same airports and the approach legs X-Plane built; `plan text` is non-empty |
| Rollback | `rollback` | `ack`, then `rolled_back gen=1` shows the plan from before the push; so does the G1000 |
| Pilot edit | push again, then on the G1000 add or delete a waypoint by hand | within about a second, `plan gen=2 reason=edit` with the change |

Also worth a line in the log while you are there (FPLX2 wants these):
`dest 1` and `direct 2` move the G1000's active leg; `get` after an approach is
activated shows which plan's `dest` changed.

## Record

Attach `bench-fplx3.jsonl` and the screenshots to fix-gateway#279, with the
X-Plane version and the plugin commit.
