# BluetoothTV handoff

Goal: make an Apple TV 3rd gen (AppleTV3,2, iOS 8.4.4, jailbroken) a **Bluetooth A2DP audio receiver**: a phone or laptop streams to it, audio comes out of HDMI/optical, and a UI on the TV shows what is playing and can play/pause it.

This file is the index, and section 7 collects what a new agent needs to know to work here safely. Details live in one file per stage under `docs/stages/`, plus `docs/reference.md` (hardware, Apple's stack, evidence), `docs/tooling.md` (repo layout, `bt.sh` stages, env vars) and `docs/progress-log.md` (decision log and run history).

Tags: **[device]** observed on the box, **[disasm]** from `otool`, **[inference]** interpretation, **[unverified]** not tested.

## 1. Status (2026-12-21)

- **End to end works.** A Mac streams music over A2DP, our own Bluetooth stack (BTstack port, `btsink`) decodes the SBC, and an AudioQueue plays it. **The user heard it from the TV.** [device]
- Apple's BTServer is **unloaded** (left unloaded by every stage; reload command in section 5). `btsink` owns the BT controller.
- AVRCP works for transport control (pause from the box paused Spotify on the Mac), status and absolute volume. **Track metadata does not come from a Mac**; a phone test is next.
- **UI (S10, S11):** the `BluetoothTV` appliance (FRKit) manages btsink: Bluetooth on/off, Discoverable on/off, name, device list with scan-on-view, connect/disconnect/forget, pairing that needs approval on the TV (code shown), and a Now Playing screen that opens on play and closes on disconnect. **Settings > General > Bluetooth opens it** through a one-method MobileSubstrate hook. Installed on the box; flows that need a phone are untested.
- **Persistent (S8):** `make -C app install` installs btsink as a launchd job (`com.bluetoothtv.btsink`) and disables BTServer. Survives cold reboots (tested six times, the last three with no BlueTool at all). btsink power-cycles the chip and loads its firmware patch itself (`chip_boot.c`). The firmware is extracted from the box's own `/usr/sbin/BlueTool` at install (`chip_fw.c`); BlueTool is not run. `make -C app uninstall-service` gives Apple's stack back.
- **UI talks to btsink over a socket** (`/var/mobile/bt/btsink.sock`, S10): the daemon pushes state; no file polling.
- **Scan pauses while audio plays** (S10): an inquiry blocks media packets for up to ~1 s.
- State of the box at the end of 2026-12-21: the launchd service, the appliance and the hook are installed. BTServer is disabled. The FRKit debug flag is on (`/var/mobile/Library/Caches/bluetoothtvdebug`). One bond: the iMac `88:66:5A:0A:DE:4C`. `/var/mobile/bt/trace.dylib` (S0 tracer) is still there.

## 2. Stages

| # | Stage | Status | Doc |
|---|---|---|---|
| S0 | HCI transport to the BCM4334 (ctl socket, 3 Mbaud, `/dev/btwake`) | DEVICE-OK | [S0-hci-transport](docs/stages/S0-hci-transport.md) |
| S1 | BTstack port, ctl UART driver, armv7 build | DEVICE-OK | [S1-S4-btstack-pairing](docs/stages/S1-S4-btstack-pairing.md) |
| S2 | Discoverable + inquiry scan | DEVICE-OK | same |
| S3 | Pairing as a sink (SSP just works, TLV link keys, reuse after restart) | DEVICE-OK | same |
| S4 | We initiate pairing (`BTSINK_PAIR`) | CODE | same |
| S5 | A2DP sink: SDP, AVDTP, media packets, SBC decode | DEVICE-OK (WAV compare open) | [S5-a2dp-sink-decode](docs/stages/S5-a2dp-sink-decode.md) |
| S6 | AVRCP: metadata channel (`nowplaying.json`), commands (`btsink.cmd`), volume | partly DEVICE-OK; metadata needs a phone; artwork TODO | [S6-avrcp-metadata](docs/stages/S6-avrcp-metadata.md) |
| S7 | Audio out via AudioQueue (S7a tone, S7b A2DP PCM) | DEVICE-OK; soak test + drift tuning open | [S7-audio-output](docs/stages/S7-audio-output.md) |
| S8 | Persistence: launchd, BTServer disabled, cold boot | DEVICE-OK | [S8-persistence](docs/stages/S8-persistence.md) |
| S9 | UI: native BT menu vs custom appliance | ANALYSIS done: custom appliance + Settings hook (built in S11) | [S9-ui-integration](docs/stages/S9-ui-integration.md) |
| S10 | Device control in btsink: power, discoverable, scan lease, pair/connect/forget, pairing approval, `bluetooth.json` | DEVICE-OK; pairing approval needs a phone | [S10-device-control](docs/stages/S10-device-control.md) |
| S11 | `BluetoothTV.frappliance` (FRKit) + Settings > Bluetooth hook + Now Playing auto open/close | DEVICE-OK; phone flows untested | [S11-bluetoothtv-app](docs/stages/S11-bluetoothtv-app.md) |

## 3. Next steps (in order)

1. **Phone as source (S5, S6, S10, S11).** Pair an iPhone and an Android phone from the phone's Bluetooth menu: the TV must show the pairing prompt with the phone's code (S11 test list). Play music: expect title/artist/album/length/position in `nowplaying.json` and Now Playing opening by itself. The Mac sends no metadata. Use `BTSINK_HCIDUMP=1` only for short captures.
2. **Soak test (S7).** One hour of music: count `underruns` and `drops` in `[audio] buffered ...` lines. If drift cuts are frequent, replace the cut with BTstack's sample-rate compensation + resampler.
3. **Artwork (S6).** AVRCP cover art over OBEX/BIP; plan in the S6 doc. After step 1 passes.
4. **0x08 on the first connect to an idle Mac (S10).** One retry hides it; find the cause (role switch, coexistence) with an HCI dump of a failing attempt.
5. **Long-session test (S7, S8):** hours of playback, chip sleep, Wi-Fi load.
6. Optional: AAC codec (S5), `BTSINK_PAIR` test (S4), lip-sync/latency work (S7).

Fallbacks if the box route ever dead-ends: a Raspberry Pi Zero 2 W with BlueALSA/PipeWire, a cheap A2DP receiver into the amp, or AirPlay only.

## 4. Quick start

```sh
bash bt.sh btsink-start            # build, push, unload BTServer, run btsink in service mode (log /var/mobile/bt/btsink.log)
out/bin/macsrc connect 6c-94-f8-ec-7d-c2   # Mac as test source (or pick "Apple TV (BT sink)" in the Mac's Bluetooth menu)
bash bt.sh btsink-log              # log tail + nowplaying.json
sh tools/atv.sh 192.168.1.67 'echo toggle > /var/mobile/bt/btsink.cmd'   # play/pause on the source
bash bt.sh btsink-stop             # SIGTERM, clean HCI power-off
bash bt.sh tone 5 440              # CoreAudio sanity check, no Bluetooth
make -C app install IP=192.168.1.67             # everything, persistent: btsink service (BTServer disabled), appliance, Settings hook
make -C app uninstall-service IP=192.168.1.67   # Apple's Bluetooth stack back
```
All stages, env vars and the git auto-commit behaviour: `docs/tooling.md`. The box is `root@192.168.1.67` (password `alpine`, old OpenSSH handled by `tools/atv.sh`).

## 5. Recovery cheat sheet

```sh
# Apple's BT stack back, with the S8 service installed (removes our job, enables + loads BTServer; no reboot)
make -C app uninstall-service IP=192.168.1.67
# without the service (a bt.sh stage only unloaded BTServer): each unloading stage prints this
sh tools/atv.sh 192.168.1.67 'launchctl enable system/com.apple.BTServer; launchctl load /System/Library/LaunchDaemons/com.apple.BTServer.plist'
# btsink keeps failing at boot: look at the log, or skip its chip boot by adding BTSINK_NOBOOT=1 to service/btsink-service.sh
sh tools/atv.sh 192.168.1.67 'tail -40 /var/mobile/bt/btsink.log'
# who is running
sh tools/atv.sh 192.168.1.67 'ps aux | grep -E "BlueTool|BTServer|btsink" | grep -v grep'
# stop the sink daemon (it holds the ctl exclusively)
sh tools/atv.sh 192.168.1.67 'killall btsink'
# forget all bonds (also: BTSINK_FORGET=1 on the next run)
sh tools/atv.sh 192.168.1.67 'rm -f /var/mobile/bt/btsink_*.tlv'
# clean up pushed tools, logs, state
sh tools/atv.sh 192.168.1.67 'rm -rf /var/mobile/bt'
```
With the S8 service installed, BTServer stays disabled across power cycles and `killall btsink` only restarts it (KeepAlive). Use `make -C app uninstall-service` to go back. Without the service, a power cycle brings BTServer back. IR remote and SSH are unaffected by any of this.

## 6. Known limitations and risks

1. **Scanning and streaming share the radio** (S10). One inquiry round blocks media packets for up to ~1 s. So the scan pauses while audio plays. The UI shows "Paused" under Other Devices.
2. **The stock Bluetooth screen has no backend** while `btsink` runs (it talks to BTServer over XPC, S9). The S11 hook sends Settings > Bluetooth to our app instead; without the hook the stock screen shows nothing useful. Bluetooth keyboards paired through Apple's stack stop working.
3. **Metadata from Macs: none** (S6). Phones untested.
4. **Pairing approval is local-only security**: any process on the box can send `pair-accept` through the FIFO or the socket (both mode 0666).
5. **Drift handling is crude** (S7): a cut when the buffer passes the cushion + 350 ms. Audible skip. No resampler yet.
6. Long sessions, chip sleep, Wi-Fi/BT coexistence under load: untested (S7, S8). Cold boot is tested (S8).
6a. **Firmware choice is proven on one module only** (monopoly/USI, S8). Another Apple TV 3 revision should work through the matcher, but has never been booted.
7. One unexplained link loss (`reason=0x08`, supervision timeout) 5 s after a connect while the HCI dump was writing to the log. The reconnect worked.
8. Only SBC is offered (S5).
9. **BTstack licence:** free for personal, non-commercial use only (clause 4 of `vendor/btstack/LICENSE`). Do not ship binaries commercially.
10. **Apple's and Broadcom's files live in a private repo**, `mcMineyC/BluetoothTV-blobs`, not here: `tools/blobs.sh pull` (`docs/tooling.md`, Git behavior). The docs still contain this box's BD_ADDR.
11. Default credentials `root/alpine`; tools and state are in `/var/mobile/bt/`.

## 7. Notes for agents working here

Things learned the hard way. Read before touching the box or git.

### Working with the box
- Run commands with `sh tools/atv.sh 192.168.1.67 '<cmd>'`. In zsh, `A='sh tools/atv.sh ...'; $A cmd` does not word-split; use a function: `A() { sh tools/atv.sh 192.168.1.67 "$1"; }`.
- After a reboot or an AppleTV.app restart, ssh fails with "Connection timed out during banner exchange" for a minute or more. Wait ~170 s after `reboot`, then retry every 30 s. The load average is ~40 right after boot.
- The box has no `lsof`, `strings`, `ioreg` or compiler. Probe IOKit with a small cross-compiled tool (link `-framework IOKit`; the SDK has no IOKit headers, so declare the prototypes by hand, as `chip_boot.c` does).
- IR remote and ssh never depend on Bluetooth, so a broken btsink cannot lock you out.
- UI driving and screenshots: `FRKit/tools/drive.sh 192.168.1.67 BluetoothTV <out.jpg|-> <commands>` (S11 debug channel). The app log is `/var/mobile/Library/Logs/BluetoothTV.log`.
- Files on the box, all in `/var/mobile/bt/`: `btsink` and `btsink-service.sh`; `btsink.log` (rotated to `.1` above 2 MB); `bluetooth.json`, `nowplaying.json`, `btsink.cmd` (FIFO), `btsink.sock`; `btsink.conf`, `devices.tsv`, `btsink_*.tlv` (bonds); `firmware.hcd` (extracted at install).

### Testing recipes
- **Mac as audio source:** `out/bin/macsrc connect 6c-94-f8-ec-7d-c2`, then `out/bin/macsrc route "Apple TV"` (`docs/tooling.md`). Afterwards set the Mac's output back to "iMac Speakers" (`macsrc outputs` lists them). The Mac sends **no** track metadata and flaps between playing and stopped (S6). Its first page after idling fails with 0x08 about half the time; btsink retries once (S10).
- **Dropouts:** btsink.log prints, every 100 media packets, `max gap N ms` and an `[audio]` report with underruns, drops and the cushion. Test with the BluetoothTV screen closed (no scan), and again with it open (scan requested; it must show "Paused"). Good numbers: 0 underruns, gaps under ~200 ms.
- **Cold boot:** `A 'reboot'`, wait and retry as above. Then grep btsink.log from the last `btsink-service start` for `[boot]`, `[fw]` and `BTstack up`. Expect "firmware ... Monopoly OS", "chip booted in ~3000 ms" and BTstack up on the **first** start. Exit 3 = HCI watchdog (20 s); exit 4 = chip boot failed; launchd retries every 10 s.
- **Without the UI:** write commands into the FIFO (`echo "scan start" > /var/mobile/bt/btsink.cmd`) and read `bluetooth.json` (S10).

### Git, repos and other sessions
- **Private remote:** `mcMineyC/BluetoothTV`. Pull before starting. Push `main` after each finished piece of work; use a branch for larger changes. Commit after every stage.
- **History was rewritten on 2026-12-21** to remove Apple's and Broadcom's files. Never merge or push anything based on the old history (backup: `~/Developer/BluetoothTV-backup-2026-12-21.bundle`): it would bring the blobs back.
- **Never commit** BlueTool, BTServer, `*.hcd` or `out/` (other than `out/ui/`). They are git-ignored and stored in the private `mcMineyC/BluetoothTV-blobs` (`tools/blobs.sh pull|push|status`, clone in `.blobs/`). The build does not need them.
- `bt.sh` stages auto-commit with `git add .`; that also sweeps in `app/build/` (tracked, always dirty). `BT_NOCOMMIT=1` skips the commit; `make -C app btsink` sets it.
- **FRKit:** the app builds against the submodule `FRKit/` (pinned at `32f7033`), not `~/Developer/FRKit`. Other sessions work on FRKit (`~/Developer/FRKit`, `~/Developer/FRKit-upstream`); do not edit those. The FRKit session bumps the pin; after a bump, run `make -C app` and reinstall.
- **Several Claude sessions share this Mac and the Apple TV.** Before you install, restart or reboot anything on the box, check with the other sessions (ListAgents / SendMessage). Answer their requests to borrow it, and do not touch it while they hold it.

### Pitfalls already hit (do not repeat)
- `launchctl unload -w` stores nothing on iOS 8 when the job is already unloaded. Use `launchctl disable|enable system/<label>`.
- During chip boot, the Command Complete for `0xFC18` (baud change) arrives at the **old** rate; switch the host rate after it.
- Without btsink's chip boot, HCI_Reset gets no answer after a cold boot: the chip needs the power cycle plus the firmware (S8). The early idea that "the chip already runs Apple's firmware" held only while BTServer had booted it.
- In BTstack, `gap_inquiry_stop()` can emit INQUIRY_COMPLETE synchronously, so a handler can run re-entrantly; guard deferred work (`busy.started` in `device_ctl.c`). A failed connect is reported twice (A2DP, then HCI); the retry needs its own guard (`retry_pending`).
- Removing a BTstack run-loop data source inside its own callback is safe.
- bash 3.2 (macOS) mangles brace expansion inside `<( )` inside `$( )`; this silently disabled `bt.sh`'s undefined-symbol check once.
- In `bt.sh` the Python variable is `$PY`, not `$PYTHON`.
- `.s` files built with clang need `-isysroot "$SDK"`, or clang warns about the macOS sysroot.
- A fixed drift ceiling fights an adaptive cushion: the ceiling must be relative to the cushion (S10).

