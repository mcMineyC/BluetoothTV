# S8. Persistence: btsink at boot instead of BTServer (DEVICE-OK)

`make -C app install IP=...` installs everything and makes it survive reboots: btsink as a launchd job, BTServer disabled, the appliance and the Settings hook. Files: `service/com.bluetoothtv.btsink.plist`, `service/btsink-service.sh`, targets in `app/Makefile`.

| Item | Status | Evidence (2026-12-21) |
|---|---|---|
| BTServer stays off across reboots | DEVICE-OK | `launchctl print-disabled system`: `com.apple.BTServer => true`; two cold reboots, no BTServer |
| btsink starts at boot (launchd, KeepAlive) | DEVICE-OK | `com.bluetoothtv.btsink` running after both reboots |
| Cold boot: chip needs `BlueTool -F boot` | DEVICE-OK | reboot 1: HCI_Reset unanswered, watchdog exit after 20 s, BlueTool, second start up. Reboot 2 (BlueTool on first start): up at once |
| Audio after a cold boot | DEVICE-OK | 1929 packets, 0 underruns, max gap 124 ms |
| AudioSession from launchd | DEVICE-OK | `session init 0, category 0, active 0` at boot; retried per stream if it ever fails |
| Revert (`make -C app uninstall-service`) and back | DEVICE-OK | BTServer + `BlueTool -R` came back; `install-service` took over again without a reboot |

## How it works

- `/Library/LaunchDaemons/com.bluetoothtv.btsink.plist` runs `/bin/sh /var/mobile/bt/btsink-service.sh` as root: `RunAtLoad`, `KeepAlive`, `ThrottleInterval` 10 s, stdout/stderr appended to `/var/mobile/bt/btsink.log` (moved to `btsink.log.1` above 2 MB at start).
- `btsink-service.sh`: unloads/kills BTServer and BlueTool if present. Runs `BlueTool -F boot` unless `/tmp/btsink-chip-ok` exists. The markers are dropped when `kern.boottime` changes, because `/tmp` (`/private/var/tmp`) is not guaranteed to be cleared. Then `exec btsink 0`.
- btsink creates `/tmp/btsink-chip-ok` when HCI is working. If HCI is not up within 20 s, it exits with status 3. launchd restarts it, and the script boots the chip first.
- **`launchctl unload -w` does not work for this on iOS 8**: on a job that is already unloaded it prints "Could not find specified service" and stores nothing. `launchctl disable system/com.apple.BTServer` stores it (`/private/var/db/com.apple.xpc.launchd/disabled.plist`). `uninstall-service` runs `launchctl enable` + `load`.
- `bash bt.sh btsink-start` / `btsink-stop` notice the installed job and go through `launchctl` instead of starting a second copy. `BTSINK_*` environment overrides do not apply to the launchd job; edit the script for that.

## Commands

```sh
make -C app install IP=192.168.1.67            # service + appliance + hook
make -C app install-service IP=192.168.1.67    # only the daemon part (rebuilds btsink, no auto-commit)
make -C app uninstall-service IP=192.168.1.67  # Apple's Bluetooth stack back (no reboot needed)
sh tools/atv.sh 192.168.1.67 'launchctl list | grep -E "btsink|BTServer"; launchctl print-disabled system'
```

## Open

- After `uninstall-service` and then `install-service` without a reboot, BTServer's `BlueTool -R` kept running next to btsink. HCI worked; a reboot clears it.
- Chip sleep / power draw: we hold `/dev/btwake` all the time. Not measured.
- Auto-reconnect to the last source at boot: not done (phones normally reconnect to a known sink).

Back to the index: [`HANDOFF.md`](../../HANDOFF.md).
