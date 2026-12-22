# Tooling: repository layout, `bt.sh` stages, git behaviour, environment

```
bt.sh                     stage driver (see below)
tools/atv.sh              ssh helper copied from JellyfinTV (stdout is clean, so binary `cat` works)
tools/analyze_bluetool.py offline Mach-O analysis: HCD chain scan, string dumps, BTServer keyword scan
tools/probe_ctl.c         connect-only probe of the ctl (superseded by hci_probe, kept as a record)
tools/hci_probe.c         the bring-up recipe + 6 read-only HCI commands + H4 parser/decoders
tools/trace.c             DYLD_INSERT_LIBRARIES syscall tracer (open/socket/connect/ioctl/sockopt/read/write...)
btsink/                   our BTstack-based sink daemon (`docs/stages/`): btsink_main.c, a2dp.c/.h, media_ctl.c + cover_art.c (S6), device_ctl.c (S10), btstack_uart_ctl.c/.h,
                          btstack_config.h, ios_compat.h, sources.txt (BTstack file list)
vendor/btstack/           BTstack, pinned (git .git dir removed so this repo can track it). Personal/non-commercial license.
FRKit/                    git submodule (https://github.com/mcMineyC/FRKit): the UI toolkit app/ is built with
app/                      S11: BluetoothTV appliance (built with FRKit): Makefile, Info.plist, src/BTV*.m, Resources/, make-icon.swift
hook/                     S11: BluetoothTVHook (MobileSubstrate): Settings > General > Bluetooth opens the appliance
HANDOFF.md                index: status, stage table, next steps, recovery
docs/                     reference.md, tooling.md, progress-log.md (decision log + run history), stages/S*.md (one per stage)
BlueTool, BTServer        copies pulled from the box (md5 verified equal). Not in this repo: `tools/blobs.sh pull`.
out/                      all outputs (recon logs, disassembly, HCD blobs, backups, built binaries). Ignored, except the screenshots in `out/ui/`.
tools/blobs.sh            keeps the ignored Apple/Broadcom files in the private repo BluetoothTV-blobs (see Git behavior)
```

Toolchain (from `~/Developer/JellyfinTV`): `clang -target armv7-apple-ios8.0 -isysroot $JFTV/vendor/sdk/iPhoneOS9.3.sdk`, then `ldid -S` (fake sign). Link with `-Wl,-undefined,dynamic_lookup`: the patched SDK has no stub exporting `memcpy`, and without that flag `hci_probe` fails to link. Tools are pushed to `/var/mobile/bt/` on the box.

## Stages (`bash bt.sh <stage>`)

| Stage | What it does | BTServer | Run on device? | Output |
|---|---|---|---|---|
| `ping` | ssh check | untouched | yes | stdout |
| `verify` | size + md5 of local binaries vs box | untouched | yes, MATCH | stdout |
| `backup` | pulls BT plists/binaries/MobileBluetooth files | untouched | yes | `out/backup/` |
| `recon` | 12 read-only probes | untouched | yes | `out/recon/01..12` |
| `recon2` | `/etc/bluetool`, kexts, otool imports, uart strings | untouched | yes | `out/recon/20..25` |
| `disasm` | `otool -tvV` + callers of `socket/connect/ioctl` | untouched | yes | `out/*.s`, `out/*callers.txt` |
| `probe` | connect-only ctl probe | loaded | yes | `out/recon/30` |
| `hci` | unload, run `hci_probe` | **left unloaded** | yes, with the old probe (`31` predates the rewrite) | `out/recon/31` |
| `bluetool` | unload, drive Apple's BlueTool CLI vs `hci_probe` | **left unloaded** | yes, old probe | `out/recon/32` |
| `trace` | unload, BlueTool + `trace.dylib` | **left unloaded** | yes | `out/recon/33` |
| `link` | unload, run new `hci_probe`, **leave unloaded** | **left unloaded** | yes, **6/6 commands OK** | `out/recon/34-link.txt` |
| `btstack-fetch` | clone BTstack at pinned commit into `vendor/btstack`, drop its `.git` | untouched | no (local) | `vendor/` |
| `btsink-build` | cross-compile BTstack subset + `btsink/*.c` for armv7, fake-sign | untouched | no (local) | `out/bin/btsink` |
| `btsink` | build, push, **unload BTServer (left unloaded)**, run the sink daemon, `killall btsink` first. Env: see below | **left unloaded** | yes, works (discoverable, bonded, A2DP signalling) | `out/recon/40-btsink.txt` |
| `extract` | offline analysis of local binaries | n/a | n/a | `out/hcd*`, strings, help |
| `stty` | termios peek on the tty path | loaded | yes, useless (`EBUSY`) | `out/recon/13` |
| `all` | ping, verify, backup, recon, extract | untouched | yes | |

`hci` and `bluetool` now push the **new** `hci_probe`, so re-running them doubles as a regression check. **No stage reloads BTServer.** `hci`, `bluetool`, `trace` and `link` all leave it unloaded and print the reload command when they finish.

## Git behavior
After each stage that returns success, `bt.sh` runs `git add . && git commit -m "Stage <name> Complete"` (`--allow-empty`, so a rerun still leaves a marker; a failed commit, such as no git identity, is reported but does not fail the stage). `all` commits once per sub-stage.
- "Complete" means the script **ran to the end**. Stages ending in `| tee` return tee's status, so a stage whose remote part failed still counts as complete. **Read the output file.**
- **Apple's and Broadcom's files are not in this repo.** `BlueTool`, `BTServer`, `*.hcd` and `out/` (disassembly, firmware, backups, logs from the box) are git-ignored and were removed from the history on 2026-12-21. They are stored in the private repo `mcMineyC/BluetoothTV-blobs`:
  - `tools/blobs.sh pull` puts them at their usual paths (clone in `.blobs/`), `push` saves new and changed ones, `status` lists them.
  - After each stage commit, `bt.sh` runs `push`. It never deletes, and it does not upload unless GitHub reports the repo as private.
  - `out/bin`, `out/btsink-obj` are not stored: `bt.sh btsink-build` makes them.
  - Building and installing need none of it. Only `verify`, `extract` and `disasm` do.
- Still in this repo: Bluetooth addresses and the default IP in docs, and compiled app objects in `app/build/`.

New stages added for S5b to S7 (2026-12-21):

| Stage | What it does | BTServer | Output |
|---|---|---|---|
| `tone [secs] [hz]` | S7a: build `tools/tone.c`, play a sine through an AudioQueue, print the AudioSession route. No Bluetooth | untouched | `out/recon/50-tone.txt` |
| `btsink-start` | build, push, **unload BTServer (left unloaded)**, start `btsink 0` (service mode, no time limit) in the background with `nohup`. Log `/var/mobile/bt/btsink.log`. With the S8 launchd job installed: push and restart through `launchctl` instead | **left unloaded** | box log |
| `btsink-stop` | `killall -TERM btsink` (clean HCI power-off), prints the log tail. Not committed | n/a | stdout |
| `btsink-log` | log tail (`LINES_N`, default 80) + `/var/mobile/bt/nowplaying.json`. Not committed | n/a | stdout |

`btsink-build` now fails if the binary has an undefined symbol that the SDK stubs (`libSystem`, AudioToolbox, CoreFoundation `.tbd`) do not export. This matters because the link uses `-Wl,-undefined,dynamic_lookup`: without the check a missing BTstack source file only shows up as a crash on the box. `mem*`/`str*` are allow-listed (libSystem has them; the patched stubs do not).

`build_tool <name> [link flags]` takes extra link flags now (`tone` passes `-framework AudioToolbox -framework CoreFoundation`).

Mac-side helper `tools/macsrc.m` (Homebrew refuses `blueutil`/`switchaudio-osx` on this Intel Mac):
```sh
clang -fobjc-arc -framework Foundation -framework IOBluetooth -framework CoreAudio tools/macsrc.m -o out/bin/macsrc
out/bin/macsrc connect 6c-94-f8-ec-7d-c2     # open the ACL; macOS then brings up A2DP + AVRCP itself
out/bin/macsrc outputs                       # list output devices, * = default ("Apple TV (BT sink)" appears when connected)
out/bin/macsrc route "Apple TV"              # make it the default output
```

## Environment variables for `bt.sh`

`ATV_IP` (default 192.168.1.67), `ATV_PASSWORD` (default `alpine`), `PYTHON` (default `python3`), `JFTV` (default `~/Developer/JellyfinTV`, must contain `vendor/sdk/iPhoneOS9.3.sdk`), `HCI_YES=1` (skip confirmation prompts), `BT_BOOT=1` (`bluetool` stage also runs `BlueTool -F boot`).

For `bt.sh btsink` (all optional): `BTSINK_SECS` (run time, default 60; 600 with `BTSINK_UNTIL_REQUEST`), `BTSINK_NAME` (local name, default "Apple TV (BT sink)"), `BTSINK_SCAN=0|1` (own inquiry loop), `BTSINK_UNTIL_REQUEST=1` (passive, exit 30 s after the first incoming connection request), `BTSINK_PAIR=aa:bb:cc:dd:ee:ff` (we initiate pairing, then exit; untested on device), `BTSINK_FORGET=1` (delete stored link keys first), `BTSINK_HCIDUMP=1` (print every HCI/ACL packet), `BTSINK_DIR` and `BTSINK_BAUD` (daemon-side only, not forwarded by the stage). Typical run that produced the good log:
```sh
HCI_YES=1 BTSINK_UNTIL_REQUEST=1 BTSINK_HCIDUMP=1 bash bt.sh btsink
```

`BTSINK_NOBOOT=1`: skip btsink's own chip power cycle + firmware load (`chip_boot.c`), for a chip that is already up. `BTSINK_HCD=<file>` forces a firmware file instead of the auto-detected one. `BTSINK_BLUETOOL=<file>` reads the firmware from another copy of BlueTool. `btsink extract-fw` saves this unit's firmware to `/var/mobile/bt/firmware.hcd` (run by `install-service`; `chip_fw.c`). btsink links IOKit (device-tree address, Wi-Fi module info).

New `btsink` variables: `BTSINK_WAV=<path on the box>` (also write the decoded PCM to a WAV file, first stream only), argument `0` = service mode (run until SIGINT/SIGTERM). The `btsink`, `btsink-start` stages forward `BTSINK_WAV`. `tone` stage: `TONE_SESSION=0` skips the AudioSession setup, `TONE_RATE` (default 44100).


## UI build (S11)

Not a `bt.sh` stage: `make -C app` (targets `install` = `install-service` + `install-hook` + appliance, `uninstall-service`, `uninstall-hook`, `log`, `icon`; `btsink` builds the daemon through `bt.sh` with `BT_NOCOMMIT=1`, which skips the auto-commit; `IP` defaults to 192.168.1.67, `FRKIT` to `../FRKit`, the submodule). After a clone: `git submodule update --init`, then `make -C app sdk` once. The appliance and the hook are fake-signed with `ldid` like everything else. Files the UI reads and writes on the box: `/var/mobile/bt/{bluetooth.json,nowplaying.json,btsink.cmd}`, `/var/mobile/Library/Preferences/BluetoothTV.plist` (Show Now Playing), `/var/mobile/Library/Logs/BluetoothTV.log`.

Note: `bt.sh`'s auto-commit (`git add .`) also picks up whatever is in `app/` at that moment.

## The .deb (`packaging/`, `.github/workflows/release.yml`)

Release: `git tag v1.2.0 && git push origin v1.2.0`. GitHub Actions builds `BluetoothTV_1.2.0.deb` and attaches it to a release; a suffix (`v1.2.0-beta1`) makes it a prerelease. Locally: `packaging/build-deb.sh 1.2.0` writes `out/BluetoothTV_1.2.0.deb`.

It holds the app, btsink with its launchd job, and the Settings hook, and does what `make -C app install` does. Copy it to the box, then:
```sh
dpkg -i BluetoothTV_1.2.0.deb   # also replaces a "make install" copy; bonds and settings are kept
dpkg -r com.bluetoothtv         # Apple's Bluetooth stack back, bonds and settings kept
dpkg -P com.bluetoothtv         # and delete those too
```
No Apple or Broadcom firmware is inside: `postinst` runs `btsink extract-fw` on the box and leaves Apple's stack alone if that fails. The BTstack licence allows personal, non-commercial use only.

Checked on the box with `dpkg-deb` and `dpkg --no-act`; a real install, upgrade and removal are still untested.

Back to the index: [`HANDOFF.md`](../HANDOFF.md).
