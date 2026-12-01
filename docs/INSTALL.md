# Installing xplane-fpl-bridge

**Needs X-Plane 12.1 or later**, with a navigator X-Plane drives itself: the
default G1000 (SR22, C172) is proven; the default GNS 430/530 and FMS are not
yet. Add-on navigators (GTN, study-level FMCs) run their own flight plans and
cannot be reached.

## Install

1. Unzip the release. It holds one folder, `xplane-fpl-bridge`.
2. Move that folder into `X-Plane 12/Resources/plugins/`, so you have
   `Resources/plugins/xplane-fpl-bridge/64/win.xpl` (and `mac.xpl`, `lin.xpl`).
3. Start X-Plane. `Log.txt` shows `xplane-fpl-bridge: listening on 127.0.0.1:49820`.

## fix-gateway on another computer

If fix-gateway runs on a different machine from X-Plane (a Raspberry Pi panel,
for example), edit `xplane-fpl-bridge/config.txt`:

```
bind = 192.168.1.20     # this X-Plane computer's LAN address
port = 49820
```

and allow inbound TCP on that port in the X-Plane computer's firewall. Restart
X-Plane, or reload plugins, after editing.

**There is no password.** Anything on your network that can reach this port can
load a flight plan into the sim. Keep the default `127.0.0.1` unless you need
the LAN.

## Uninstall

Delete the `xplane-fpl-bridge` folder from `Resources/plugins`.

## Troubleshooting

- **`cannot bind ... (in use ...)` in `Log.txt`:** another program holds the
  port, or `bind` is not an address of this computer. The plugin retries every
  5 seconds. Change `port` in `config.txt` (and in fix-gateway) if it is taken.
- **`this X-Plane has no flight plan API`:** X-Plane is older than 12.1. The
  plugin stays loaded and tells fix-gateway so, and does nothing else.
