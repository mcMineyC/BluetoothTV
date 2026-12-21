# S8. Persistence: btsink at boot instead of BTServer (DEVICE-OK)

`make -C app install IP=...` installs everything and makes it survive reboots: btsink as a launchd job, BTServer disabled, the appliance and the Settings hook. Files: `service/com.bluetoothtv.btsink.plist`, `service/btsink-service.sh`, targets in `app/Makefile`.

| Item | Status | Evidence (2026-12-21) |
|---|---|---|
| BTServer stays off across reboots | DEVICE-OK | `launchctl print-disabled system`: `com.apple.BTServer => true`; two cold reboots, no BTServer |
| btsink starts at boot (launchd, KeepAlive) | DEVICE-OK | `com.bluetoothtv.btsink` running after both reboots |
| Cold boot: chip needs a power cycle + firmware patch | DEVICE-OK | first seen with BlueTool (reboot 1: HCI_Reset unanswered until `BlueTool -F boot`). **Now done by btsink itself** (`chip_boot.c`, no BlueTool): cold reboot 4, up on the first start, boot 3.06 s |
| Audio with btsink's own chip boot | DEVICE-OK | 1900 packets, 0 underruns, max gap 56 ms |
| Audio after a cold boot | DEVICE-OK | 1929 packets, 0 underruns, max gap 124 ms |
| AudioSession from launchd | DEVICE-OK | `session init 0, category 0, active 0` at boot; retried per stream if it ever fails |
| Revert (`make -C app uninstall-service`) and back | DEVICE-OK | BTServer + `BlueTool -R` came back; `install-service` took over again without a reboot |

## How it works

- `/Library/LaunchDaemons/com.bluetoothtv.btsink.plist` runs `/bin/sh /var/mobile/bt/btsink-service.sh` as root: `RunAtLoad`, `KeepAlive`, `ThrottleInterval` 10 s, stdout/stderr appended to `/var/mobile/bt/btsink.log` (moved to `btsink.log.1` above 2 MB at start).
- `btsink-service.sh`: unloads/kills BTServer and BlueTool if present, then `exec btsink 0`.
- **btsink boots the chip itself on every start** (`btsink/chip_boot.c`, before `hci_init`; `BTSINK_NOBOOT=1` skips it). The sequence was traced from `BlueTool -F boot` (`out/recon/60-bluetool-boot-trace.txt`):
  1. ctl socket at 115200 baud, `/dev/btwake` held.
  2. Power cycle: `/dev/btpoweroff` held open 225 ms (open = off, close = on), then ~200 ms.
  3. HCI_Reset, then `0xFC18` to 3 Mbaud. The Command Complete comes at the old rate; then the host switches and waits ~300 ms.
  4. Read_Local_Version (ROM: HCI 6, LMP subversion 0x410D).
  5. `0xFC2E` Download_Minidriver, then the HCD: 435 × `0xFC4C` Write_RAM + `0xFC4E` Launch_RAM.
  6. ~280 ms, host back to 115200, ~280 ms, `0xFC18` to 3 Mbaud again.
  7. `0xFC01` Write_BD_ADDR from the device tree (`IOServiceNameMatching("bluetooth")`, IODeviceTree `local-mac-address`, like BlueTool's `bcm -A`).
  8. `0xFC27` Set_Sleep_Mode with BlueTool's 12 parameter bytes.

  BlueTool also sets the local name "Apple-TV"; BTstack sets ours instead. The HCD is BlueTool's embedded blob 26 (`btsink/firmware/bcm4334_appletv3.hcd`, 73221 bytes, SHA-1 `7bf75ae8…`). All 436 traced records match it in length and logged bytes; no other blob does. `bt.sh` compiles it into the binary (`xxd -i`). A boot takes ~3 s. If it fails, btsink exits with status 4 and launchd retries.
- If HCI is still not up 20 s after the boot, btsink exits with status 3 (watchdog), and launchd restarts it.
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

- After `uninstall-service` and then `install-service` without a reboot, BTServer's `BlueTool -R` kept running next to btsink. HCI worked; a reboot clears it. (The service script now kills BlueTool at start.)
- The firmware blob is specific to this unit's chip/module (BCM4334, ROM LMP subversion 0x410D). Another Apple TV 3 revision may need a different blob from BlueTool's table.
- Chip sleep / power draw: we hold `/dev/btwake` all the time. Not measured.
- Auto-reconnect to the last source at boot: not done (phones normally reconnect to a known sink).

Back to the index: [`HANDOFF.md`](../../HANDOFF.md).
