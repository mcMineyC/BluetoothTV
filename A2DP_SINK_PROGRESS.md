# A2DP sink progress

Goal: Apple TV 3 (AppleTV3,2, BCM4334, iOS 8.4.4) acts as a Bluetooth **A2DP sink**: a phone streams to it, audio comes out of HDMI/optical.
Background and all device findings live in `HANDOFF.md`. This file tracks the *implementation* in stages. Update it as each stage moves.

Status legend: `TODO` not started, `CODE` written but never run on the box, `HOST-OK` compiles/links on a dev machine, `DEVICE-OK` verified on the Apple TV, `BLOCKED`.

## Decision log

**D1. Stack: port BTstack, do not modify Apple's BTServer, do not write our own.**
- Apple's `BTServer` has no sink code (HANDOFF section 3). It is a 17 MB-disassembly, closed, XPC-coupled daemon. Adding AVDTP sink + SBC decode to it by patching ARM is far more work than porting a stack, and it would be fragile across rebuilds.
- Writing our own L2CAP/SDP/AVDTP/SSP is weeks of work; BTstack already has `a2dp_sink`, `avdtp_sink`, `avrcp`, SSP, link-key storage and a bundled SBC decoder (`btstack_sbc_decoder_bluedroid`).
- BlueZ/Fluoride/NimBLE do not fit: Linux-only or Android-HAL-bound, or no classic BT.
- BTstack is plain C with a POSIX run loop (select()), which iOS 8 provides. Cost: the only missing piece is the HCI transport, and HANDOFF section 4 already solved that (ctl socket + termios + `/dev/btwake`).
- **License caveat:** BTstack is free only for personal, non-commercial use (clause 4 of its LICENSE). Fine for this hobby project. Do not redistribute binaries commercially.

**D2. HCI transport = BTstack's stock H4 transport over a custom `btstack_uart_t`** (`btsink/btstack_uart_ctl.c`). Framing stays in BTstack. Our driver only replaces "open a tty": connect the ctl socket, set termios through sockopts, hold `/dev/btwake`. No chipset driver (firmware is already running), no baud change (already 3 Mbaud).

**D3. Audio-out is the biggest unknown (HANDOFF section 9 step 1) and can still kill the project.** Stage order below follows the request (BT first), but a CoreAudio tone test (S7a) is cheap and has no BT dependency. Recommend running it as soon as the box is reachable, before sinking time into S5.

## Stages

| # | Stage | Status | Exit criterion |
|---|---|---|---|
| S0 | HCI transport recipe + `bt.sh link` | DEVICE-OK | 6/6 read-only HCI commands answered (HANDOFF 4b) |
| S1 | BTstack vendored, ctl UART driver, build toolchain | DEVICE-OK | armv7 build works (after `ios_compat.h`), BTstack boots HCI over the ctl socket, 60 s session, clean power-off |
| S2 | Scanning and being discoverable | DEVICE-OK | we see others; user confirmed "Apple TV (BT sink)" is visible from another device |
| S3 | Pairing, sink role (phone pairs to us) | DEVICE-OK | a Mac paired, link key stored in TLV, `[pair] complete ... (BONDED)`. Reuse after restart and a phone still to check |
| S4 | Pairing, source role (we initiate) | CODE | we bond with a speaker/headset by BD_ADDR |
| S5 | A2DP sink: SDP, AVDTP, SBC decode to a WAV file | S5a DEVICE-OK (signalling + SBC config + media channel open); S5b TODO | S5a exit still open: real media packets (Mac never sent Start). Then decode to WAV |
| S6 | AVRCP (volume, metadata, play/pause) | TODO | optional |
| S7 | CoreAudio / AudioToolbox output | NEXT | S7a tone test, S7b BT PCM to AudioQueue |
| S8 | Persistence: launchd, BTServer disabled, reconnects | TODO | survives reboot, auto-reconnect |

### S1. Plumbing (CODE)
Files written:
- `btsink/btstack_uart_ctl.c/.h`: `btstack_uart_t` over the ctl socket. Mirrors `tools/hci_probe.c` (socket 32/1/2, `CTLIOCGINFO`, connect unit 0, `TIOCSETA` sockopt with the 44 bytes BlueTool uses, hold `/dev/btwake`). Non-blocking fd, driven by BTstack's select() run loop.
- `btsink/btstack_config.h`: classic only (BLE off), malloc, POSIX file I/O.
- `btsink/sources.txt`: the BTstack source subset.
- `bt.sh` stages: `btstack-fetch` (git clone pinned commit into `vendor/btstack`), `btsink-build`, `btsink`.
Open items:
- [ ] never compiled for armv7 / the iOS 9.3 SDK. First build may need `-Wl,-undefined,dynamic_lookup` tweaks or a missing-header fix. (Done so far: `btsink_main.c`, `btstack_uart_ctl.c` and the 19 BTstack files in `sources.txt` compiled with gcc on a Linux host against BTstack `8084741` and linked into a binary, no errors. That proves API usage and the source list, nothing about iOS.)
- [x] `bt.sh` passes `bash -n`; new stages show in usage output.
- [ ] unverified: a non-blocking `read()`/`write()` on the ctl socket behaves like `recv`/`send` in `hci_probe` (it should, `hci_probe` used `recv`/`send` and `select`).
- [ ] unverified: BlueTool reads 1 byte per call; BTstack asks for 1, then header, then payload. If the driver returns short reads on large ACL packets, the block reader handles it (it loops until the block is full).
- [ ] HCI_Reset on this firmware: expected harmless, not yet seen.

### S2. Scan and be discoverable (CODE)
`btsink/btsink_main.c`, stage 1 behaviour:
- power on HCI via BTstack, log BD_ADDR/version from `BTSTACK_EVENT_STATE`.
- local name `Apple TV (BT sink)` (override with `BTSINK_NAME`), class of device `0x200414` (Audio major, loudspeaker minor, rendering service class), page + inquiry scan on (`gap_connectable_control`, `gap_discoverable_control`).
- active inquiry loop (8 x 1.28 s), prints each BD_ADDR, CoD, RSSI, EIR name or a `Remote_Name_Request` result.
- logs incoming connection requests and disconnects.
- run for N seconds (`btsink <seconds>`), then `HCI_POWER_OFF`.
Test plan (on the box, BTServer unloaded):
1. `bash bt.sh btsink-build`, then `bash bt.sh btsink` (60 s).
2. Expect `BTstack up and running on 6c:94:f8:ec:7d:c2`.
3. Phone: Settings, Bluetooth, "Apple TV (BT sink)" appears in the list. (Pairing will fail until S3, that is fine.)
4. Own inquiry log lists nearby phones/headphones.
Exit criterion: (a) phone sees us, (b) we see the phone, (c) clean power-off, no hang.
Results (run 1, `out/recon/40-btsink.txt`, 60 s):
- DEVICE-OK: BTstack booted on the box (`BTstack up and running on 6C:94:F8:EC:7D:C2`), so `HCI_Reset` and BTstack's init sequence are accepted by the stock firmware.
- DEVICE-OK: inquiry rounds found 2 to 4 devices each round, `Remote_Name_Request` returned names for most: a Samsung TV, a headset-class device (CoD 0x244404), a MacBook Pro. One device answered `status=4` (page timeout, out of range or not pageable). Not a bug.
- DEVICE-OK: `time up` then `HCI off, bye`, exit 0. Clean shutdown.
- Note: `launchctl unload` printed "Could not find specified service" because BTServer was already unloaded by an earlier stage. Harmless.
- Note: `rssi=0` on every result. The controller is returning inquiry results without RSSI. Cosmetic. Fix later with Write_Inquiry_Mode (RSSI) if range info is wanted.
- NOT YET CONFIRMED: that others can see us. The log has no `[conn]` lines, so nobody tried to connect. Check: during a run, open Bluetooth settings on a phone/Mac and look for "Apple TV (BT sink)". Try `BTSINK_SCAN=0` too, in case our own inquiry loop hurts discoverability (a radio can't inquire and inquiry-scan at the same instant).
S2 closes when a second device is seen to list us, or a `[conn] incoming request` appears.

### S3. Pairing as a sink (CODE)
Implemented in `btsink_main.c`: SSP on, IO capability NoInputNoOutput (just works), bondable, auto-accept (BTstack's `hci.c` then sends the confirmation reply itself, checked in source), legacy PIN request answered `0000`, link keys in `/var/mobile/bt/btsink_<bdaddr>.tlv` via BTstack's TLV link-key DB (`BTSINK_DIR` to move it, `BTSINK_FORGET=1` to wipe). On start it lists bonded devices, so persistence is visible across runs. Log tags: `[pair] started/complete/link key issued`.
Test: `HCI_YES=1 BTSINK_UNTIL_REQUEST=1 bash bt.sh btsink`, tap "Apple TV (BT sink)" on a phone. Expect `[pair] complete ... status=0x00 (BONDED)`. Then run again: `[pair] 1 bonded device(s)`.
Run 3 result (a Mac, `88:66:5A:0A:DE:4C`, CoD 0x380104 = desktop): `[conn] incoming request`, `[conn] complete status=0`, then `[conn] disconnect reason=0x13` (remote user terminated). No `[pair]` line at all, 0 bonded. So the radio side works (connectable, accepts ACL) but the Mac hung up before pairing. Hypothesis, not confirmed: with no SDP server and no AVDTP PSM the Mac found nothing to use and dropped the link. Response: S5a registers SDP + AVDTP now (below). If the Mac still hangs up, rerun with `BTSINK_HCIDUMP=1` and read what it asked for (SDP search? L2CAP PSM? authentication?) before it left.

Run 4 result (after S5a, user: "bonded, stayed"): **PASS.** `pairing started, ssp 1, initiator 0` from the same Mac, auto-accepted confirmation, `[pair] complete ... status=0x00 (BONDED)`, link key type 4 written to `/var/mobile/bt/btsink_6C-94-F8-EC-7D-C2.tlv`, link stayed up. So the run 3 hang-up was the missing SDP/AVDTP service, as suspected. SDP answered, AVDTP discover/capabilities/set-config/open done, SBC 44.1 kHz joint stereo 16x8 loudness bitpool 2..53, media channel open (log `out/recon/40-btsink.txt`). 0 media packets: the Mac never sent Start; it closed the stream at +16 s and disconnected (0x13).

Known gap (superseded by S5a): we publish no SDP records yet, so after bonding the phone finds no audio service (that is S5). A phone may therefore drop the link or show "couldn't connect" even though bonding succeeded. Judge S3 by the `BONDED` line and the persisted key, not by the phone UI.

### S4. Pairing as a source (CODE)
`BTSINK_PAIR=aa:bb:cc:dd:ee:ff` makes us the initiator: `gap_dedicated_bonding()` to that address, logs `GAP_EVENT_DEDICATED_BONDING_COMPLETED`, exits 3 s later. Put the peer in pairing mode first. Uses the same key store. Candidates from the scan log: the headset-class device `abramtek 800`.

### (old S3 notes)
Plan: SSP enabled, IO capability `NoInputNoOutput` (just works), bondable, auto-accept, link keys in a TLV file under `/var/mobile/bt/`. Handle `HCI_EVENT_PIN_CODE_REQUEST` for legacy devices (reply `0000`). Verify the key survives a daemon restart.

### (old S4 notes)
Plan: `btsink pair <bd_addr>` calls `gap_dedicated_bonding()`, report `GAP_EVENT_DEDICATED_BONDING_COMPLETED`. Reuses S3's key store. Useful as a second test path with a speaker or headset, and later as the base for `a2dp_source` tests if wanted. Note: HANDOFF says stock iOS stack is a source; this is about our own stack initiating, not Apple's.

### S5. A2DP sink (CODE: S5a)
S5a written (`btsink/a2dp.c`): SDP A2DP-sink record (speaker feature bit), AVDTP signalling accepted by BTstack's `a2dp_sink`, one SBC endpoint (all rates/modes, bitpool 2..53), link policy allows sniff + role switch. Events logged as `[a2dp] ...` (signalling, SBC config, stream started/suspended/stopped), media packets counted every 100. No decode yet. New BTstack files in `sources.txt`: `a2dp.c`, `a2dp_sink.c`, `avdtp*.c`, `sdp_client.c`, `sdp_server.c`. Host build links; not yet run on the box.
S5a exit: `[a2dp] STREAM STARTED` and `media: N packets` from a phone playing music.
S5b (TODO): SBC decode to PCM/WAV.

### (old S5 plan)
Plan: port `example/a2dp_sink_demo.c` (SDP A2DP sink record, SBC codec capabilities, `a2dp_sink_init`, `btstack_sbc_decoder_bluedroid`) with the audio sink writing PCM to a WAV via BTstack's `wav_util`. Then compare the WAV against the source.

### S7. CoreAudio (TODO)
- S7a (independent of BT): `tools/tone.c`, AudioQueue sine to HDMI/optical, run as root then from launchd. Find what picks the route (Celestial / mediaserverd).
- S7b: implement BTstack's `btstack_audio_sink_t` with an AudioQueue (ring buffer, 16-bit stereo, rate from the SBC config, usually 44.1 or 48 kHz). Underrun handling: insert silence, do not block the run loop.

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
