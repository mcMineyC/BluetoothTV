# S8. Persistence: start at boot, keep running (TODO)

Today `btsink` runs only when started by hand (`bash bt.sh btsink-start`), and BTServer stays unloaded only until a reboot.

## What exists

- Service mode: `btsink 0` runs until SIGINT/SIGTERM, accepts repeated connections, powers HCI off cleanly on SIGTERM. Seen surviving a Mac disconnect (`reason=0x08`) followed by a reconnect, in the same process.
- Bonds persist in `/var/mobile/bt/btsink_6C-94-F8-EC-7D-C2.tlv`. Reuse after a daemon restart is **confirmed** (`[pair] 1 bonded device(s)`, the Mac reconnected without re-pairing).

## To do

1. `launchctl unload -w /System/Library/LaunchDaemons/com.apple.BTServer.plist` so BTServer stays off across reboots. Side effect: anything that uses Apple's BT stack stops working (Bluetooth keyboards paired in Settings, the Remote app over BT if any). The IR remote and AirPlay are not affected.
2. A launchd plist for `btsink 0` (`/Library/LaunchDaemons/`, `KeepAlive`, `StandardOutPath` to a rotated log, `RunAtLoad`). Check that AudioSession init works from launchd, not only from an ssh shell (S7a only tested ssh).
3. Cold boot: after a power cycle the chip may be unpowered or without firmware until `BlueTool -F boot` runs (that is BTServer's job today). Test: reboot, BTServer disabled, start `btsink` alone. If HCI_Reset gets no answer, run `BlueTool -F boot` first in the launchd job.
4. Chip sleep / LPM: we hold `/dev/btwake` the whole time, so the chip should not sleep. Check power draw is not an issue.
5. Log rotation: the HCI dump writes ~1 MB per 10 s of audio. Never run the service with `BTSINK_HCIDUMP=1`. Without it the log grows by one line per 100 packets (~2.3 s).
6. Auto-reconnect to the last source on boot (optional; phones normally reconnect to a known sink themselves).
7. Revert path: `launchctl load -w` the BTServer plist, remove our plist.

Back to the index: [`HANDOFF.md`](../../HANDOFF.md).
