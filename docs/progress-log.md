# Decision log and run history

Moved here from the old `A2DP_SINK_PROGRESS.md` on 2026-12-21. Newest entries at the bottom. Older entries say "HANDOFF section N": that is the pre-split `HANDOFF.md` (see git history before 2026-12-21). Section 4 is now `docs/stages/S0-hci-transport.md`, 5b is `docs/stages/S1-S4-btstack-pairing.md`, 9 is `HANDOFF.md` section 3.

## Decision log

**D1. Stack: port BTstack, do not modify Apple's BTServer, do not write our own.**
- Apple's `BTServer` has no sink code (HANDOFF section 3). It is a 17 MB-disassembly, closed, XPC-coupled daemon. Adding AVDTP sink + SBC decode to it by patching ARM is far more work than porting a stack, and it would be fragile across rebuilds.
- Writing our own L2CAP/SDP/AVDTP/SSP is weeks of work; BTstack already has `a2dp_sink`, `avdtp_sink`, `avrcp`, SSP, link-key storage and a bundled SBC decoder (`btstack_sbc_decoder_bluedroid`).
- BlueZ/Fluoride/NimBLE do not fit: Linux-only or Android-HAL-bound, or no classic BT.
- BTstack is plain C with a POSIX run loop (select()), which iOS 8 provides. Cost: the only missing piece is the HCI transport, and HANDOFF section 4 already solved that (ctl socket + termios + `/dev/btwake`).
- **License caveat:** BTstack is free only for personal, non-commercial use (clause 4 of its LICENSE). Fine for this hobby project. Do not redistribute binaries commercially.

**D2. HCI transport = BTstack's stock H4 transport over a custom `btstack_uart_t`** (`btsink/btstack_uart_ctl.c`). Framing stays in BTstack. Our driver only replaces "open a tty": connect the ctl socket, set termios through sockopts, hold `/dev/btwake`. No chipset driver (firmware is already running), no baud change (already 3 Mbaud).

**D3. Audio-out is the biggest unknown (HANDOFF section 9 step 1) and can still kill the project.** Stage order below follows the request (BT first), but a CoreAudio tone test (S7a) is cheap and has no BT dependency. Recommend running it as soon as the box is reachable, before sinking time into S5.

## Log

- (start) Read HANDOFF.md. Cloned BTstack `8084741` in a scratch sandbox to study `btstack_uart_t` and the POSIX port. Chose D1/D2. Wrote S1/S2 code (not yet run).
- Host-compiled and linked btsink against BTstack (fixed: `btstack.h` pulls in SBC encoder headers, replaced with `bluetooth.h`/`gap.h`; added `ad_parser.c`; dropped `btstack_crypto.c`, BLE-only). Added `bt.sh` stages `btstack-fetch`, `btsink-build`, `btsink`, and `btsink/sources.txt`.
- First real armv7 build (user): only failure was `btstack_run_loop_posix.c`, `clock_gettime`/`CLOCK_MONOTONIC` missing in the iOS 9.3 SDK (iOS 10+ API). Fix: `btsink/ios_compat.h` (mach_absolute_time shim), force-included via `-include` in `btsink-build` only. All other BTstack files and our two compiled clean on armv7. Rebuild not yet confirmed.
- Run 1 result: scan DEVICE-OK, see S2 results. Added `BTSINK_UNTIL_REQUEST=1` mode: passive (no own inquiry), runs until the first `HCI_EVENT_CONNECTION_REQUEST` (cap 600 s), then lingers 15 s so the pairing attempt is logged, then powers off. `bt.sh btsink` also `killall btsink` before start. Host-compiled OK, not yet run.
- Run 2 (`BTSINK_UNTIL_REQUEST=1`): `btsink` printed nothing and died with exit 137 (SIGKILL) before reaching HCI (log has no `BTstack up` line). Hypothesis, **not confirmed**: `push_tool` re-pushed over the already-run `/var/mobile/bt/btsink` via `cat >` (same inode), and iOS SIGKILLs a binary whose cached code signature no longer matches. Change: `push_tool` now `rm -f` first; `btsink` stage prints `ls -l` + `dmesg | tail` when the exit code is >= 128. If it still dies, check whether `ldid -S` signing on the box itself (it has `ldid`) fixes it, and read the dmesg lines.
- S2 closed: user confirmed the box is visible. Wrote S3 + S4 code (SSP just-works, TLV link keys, PIN 0000 fallback, `BTSINK_PAIR`, `BTSINK_FORGET`). Host-compiled and linked OK; added `btstack_link_key_db_tlv.c` and `btstack_tlv_posix.c` to `sources.txt`. Not yet run on the box.
- Run 3 (Mac tried to connect): ACL up, then the Mac disconnected with 0x13, no pairing events. Added S5a (SDP + AVDTP sink, SBC endpoint, packet counting) as the likely fix. Host link OK, not yet run.
- Run 4: bonded and stayed connected (S3 DEVICE-OK, S5a signalling DEVICE-OK, 0 media packets). User asked to write everything into `HANDOFF.md` (done: new section 5b, updated limits, section 9 rewritten) and set the next goal: **get actual A2DP data streamed into the iOS SDK audio frameworks**.
- **Next actions:** (1) S7a `tools/tone.c`, prove a tone reaches HDMI/optical, no BT needed; (2) real service mode in `btsink` + phone playing music for real media packets; (3) S5b SBC decode to WAV; (4) S7b `btstack_audio_sink_t` on AudioQueue. Details in HANDOFF.md section 9.

- **2026-12-21 (session 3).** Found the last run log (`out/recon/40-btsink.txt`, run 5) already had real media: `STREAM STARTED`, 315 packets of 965 bytes, then suspend. HANDOFF still said "0 media packets"; it was stale. Uncommitted S5b decode code (SBC + WAV) was in `btsink/a2dp.c`.
- S7a `bt.sh tone`: AudioSession init/category/active all `0`, hardware 48000 Hz 2 ch, route `S/PDIF`, AudioQueue consumed 229037 samples in 5 s (real time). Root over ssh can play audio. **DEVICE-OK.**
- S5b build: `btstack_sbc_bluedroid.c` holds encoder and decoder, so the bluedroid encoder sources link too. Added the undefined-symbol check to `btsink-build` after `SBC_Encoder` slipped through `dynamic_lookup`.
- S7b + S6 written (`audio_out.c`, `media_ctl.c`), service mode (`btsink 0`), `btsink-start/stop/log` stages.
- Run 6 (Spotify on the Mac): **user heard the music from the TV.** 3783 packets decoded, 0 underruns at first, ~190 ms buffered. AVRCP absolute volume from the Mac moved the gain. `pause` via the FIFO suspended the Mac's stream (user confirmed Spotify paused). After resume: 8 underruns, buffer fell to 46 ms. Fix: re-prime (silence until 150 ms buffered) after an underrun.
- Run 7/8 (Music.app, local m4a): Mac answers GetCapabilities and status notifications (`playing`/`paused`/`track changed`), and GetPlayStatus with **length 0, position 0**. It never answers GetElementAttributes, neither "all attributes" nor an explicit id list. So **no title/artist/album from a Mac.** Needs a phone test.
- One connection dropped with `reason=0x08` (supervision timeout) 5 s after connect, with HCI dump to the log file on. The reconnect worked. Not explained.
- `btsink-start` bug: `VAR=x ( nohup ... & )` is a shell syntax error, so the daemon never started. Fixed with `export` + `( nohup ... & )`; the stage now returns at once.
- Docs split into `HANDOFF.md` (index) + `docs/`.

- **2026-12-21 (session 4).** User asked for a Bluetooth app on FRKit, opened from the stock Settings toggle through MobileSubstrate: scan, connect, pair with a code, separate Bluetooth and Discoverable toggles, scan only while the UI is open, and a Now Playing screen that opens on play and closes on disconnect.
- S10 `device_ctl.c`: commands + `bluetooth.json`, pairing approval (DisplayYesNo + MITM, prompt on the TV, 28 s timeout), soft power off, scan lease. DEVICE-OK for power, discoverable, scan, connect, disconnect.
- Settings row found by `otool -ov` on AppleTV: `-[SettingsGeneralViewController _bluetoothSettingSelected]`. Hooked; the real remote path opens our app.
- S11 appliance restyled to the stock Settings look, measured from a screenshot of General. FRKit stays unmodified.
- The stock Settings look moved from `app/src/BTVStyle.m` into FRKit (`useSettingsLook`, `FRKStyleFocus`, `FRKList`, `FRKListScreen`), and FRKit became the git submodule `FRKit/` instead of the sibling checkout. Builds; not yet installed on the box.
- Connect from the TV to the idle Mac: the first page fails 0x08 about half the time, even with no inquiry running; the second works. Outgoing operations now wait for inquiry/name requests to end, plus one automatic retry.
- Now Playing open on `playing` and close on `connected: false` checked with a hand-written `nowplaying.json`. Real phone pairing and metadata are still untested.
- User asked: test glitches while scanning, make `make install` persistent, end the scan early for connections.
- Glitch test (Mac → TV, test tone, Mac output switched with a CoreAudio helper and restored): scanning = ~11 underruns per 100 packets, gaps up to 1.3 s; no scan = 0. Scan now pauses while streaming; adaptive jitter cushion 150–350 ms. Residual: 5 underruns in 90 s from 270–670 ms gaps on the Mac side.
- Connect/pair now cancel the pending remote-name request too (the inquiry cancel was already immediate).
- BTVBridge polling replaced by a push socket (`btsink.sock`, `state_sock.c`): snapshot on connect, one JSON line per change, commands back. Checked: scan lease, discoverable commands, connect, daemon restart and reconnect in ~1 s.
- BlueTool removed from the chip bring-up: traced `BlueTool -F boot` (`out/recon/60-bluetool-boot-trace.txt`), found power = holding `/dev/btpoweroff` open, matched the HCD to blob 26, reimplemented in `btsink/chip_boot.c`. Warm start and cold reboot both came up on the first try (~3 s boot); audio 0 underruns.
- Firmware auto-detect: BlueTool keys its table by `IODeviceTree:/product` `product-id` (this unit `7169b72c…` = Monopoly entry) plus the Wi-Fi driver's `vendor-id`. btsink now links all 55 blobs and chooses by the Wi-Fi driver's `module-instance` + `vendor-id` against each blob's own description. Tested warm and with a cold reboot.
- S8 done: launchd job + `launchctl disable system/com.apple.BTServer` (`unload -w` stores nothing on iOS 8 when the job is already unloaded). Cold boot needs `BlueTool -F boot`: found by the new 20 s HCI watchdog on the first reboot, then run on the first start of every boot. Two reboots OK; uninstall/reinstall round trip OK.
- Apple/Broadcom files removed from the repo and its history (all commit hashes changed), moved to the private `BluetoothTV-blobs` (`tools/blobs.sh`). btsink no longer links the firmware: `btsink extract-fw` takes it from the box's BlueTool at install.
- **Artwork (S6)** with the user's Android phone: `cover_art.c` fetches cover art over BIP; shown on the Now Playing screen. The phone offers 200x200 only. Two BTstack quirks worked around in `media_ctl.c` (S6 doc).


Back to the index: [`HANDOFF.md`](../HANDOFF.md).
