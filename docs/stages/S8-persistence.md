# S8. Persistence: btsink at boot instead of BTServer (DEVICE-OK)

`make -C app install IP=...` installs everything and makes it survive reboots: btsink as a launchd job, BTServer disabled, the appliance and the Settings hook. Files: `service/com.bluetoothtv.btsink.plist`, `service/btsink-service.sh`, targets in `app/Makefile`.

| Item | Status | Evidence (2026-12-21) |
|---|---|---|
| BTServer stays off across reboots | DEVICE-OK | `launchctl print-disabled system`: `com.apple.BTServer => true`; two cold reboots, no BTServer |
| btsink starts at boot (launchd, KeepAlive) | DEVICE-OK | `com.bluetoothtv.btsink` running after both reboots |
| Cold boot: chip needs a power cycle + firmware patch | DEVICE-OK | first seen with BlueTool (reboot 1: HCI_Reset unanswered until `BlueTool -F boot`). **Now done by btsink itself** (`chip_boot.c`, no BlueTool): cold reboot 4, up on the first start, boot 3.06 s |
| Audio with btsink's own chip boot | DEVICE-OK | 1900 packets, 0 underruns, max gap 56 ms |
| Firmware auto-detect (module-instance + vendor-id) | DEVICE-OK | warm start and cold reboot 5: "monopoly"/"usi" → Monopoly OS blob, first start |
| Firmware taken from BlueTool on the box at install (`btsink extract-fw`) | DEVICE-OK | saved file has SHA-1 `7bf75ae8…`; warm start and cold reboot 6: loaded on the first start, 436 records, boot 3.04 s |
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

  BlueTool also sets the local name "Apple-TV"; BTstack sets ours instead. A boot takes ~3 s. If it fails, btsink exits with status 4 and launchd retries.
- **The firmware comes from the box's own BlueTool** (`btsink/chip_fw.c`); neither the repo nor the btsink binary contains any. `install-service` runs `btsink extract-fw`, before it disables Apple's stack. It scans `/usr/sbin/BlueTool` for the firmware blobs (chains of HCI commands ending in Launch_RAM; 55 distinct), chooses one and saves it as `/var/mobile/bt/firmware.hcd`. Every start loads that file. If it is missing or damaged, btsink reads BlueTool directly.
- **The choice is automatic.** Each blob describes itself, for example "BCM4334B1 37.4 MHz Monopoly OS". btsink reads the Wi-Fi driver's (`AppleBCMWLANCore`, else the HSIC/SDIO bus interface) `module-instance` ("monopoly") and `vendor-id` ("USI"). It takes the blob whose description names that module, and that vendor when the module has several blobs. At boot, the ROM's LMP subversion is checked against the chip named in the description (known: `0x410D` = BCM4334B1). `BTSINK_HCD=<file>` overrides the choice. On this unit it picks blob 26 (73221 bytes, SHA-1 `7bf75ae8…`), which is the blob the trace showed BlueTool loading: all 436 records match.
- How BlueTool itself chooses: the chip from Read_Local_Version (the only query before the download). The board from the 20-byte `IODeviceTree:/product` `product-id`, printed as 40 hex digits: here `7169b72cbedc…`, exactly a key in its table next to the Monopoly USI file. The vendor from the Wi-Fi driver's `vendor-id`. Strings and values are confirmed; the comparison code was not disassembled. btsink skips the `product-id` table: its key-to-file mapping cannot be rebuilt reliably from the strings.
- Offline check of the matcher over every module × vendor in the set: one blob each, except BCM4350 (iPhone 6) Riesling/Zinfandel ST/STC variants. Those fail with a list of candidates.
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
- Only this unit's module (monopoly/USI) has been booted for real. Other modules are covered by the matcher, but not tested on hardware. The ROM-to-chip check knows one value (0x410D); others pass unchecked.
- Chip sleep / power draw: we hold `/dev/btwake` all the time. Not measured.
- Auto-reconnect to the last source at boot: not done (phones normally reconnect to a known sink).

Back to the index: [`HANDOFF.md`](../../HANDOFF.md).
