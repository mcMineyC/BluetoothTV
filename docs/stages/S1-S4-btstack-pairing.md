# S1 to S4. BTstack port, discoverable, pairing (S1-S3 DEVICE-OK, S4 CODE)

| # | Stage | Status | Exit criterion |
|---|---|---|---|
| S1 | BTstack vendored, ctl UART driver, build toolchain | DEVICE-OK | armv7 build works (after `ios_compat.h`), BTstack boots HCI over the ctl socket, 60 s session, clean power-off |
| S2 | Scanning and being discoverable | DEVICE-OK | we see others; user confirmed "Apple TV (BT sink)" is visible from another device |
| S3 | Pairing, sink role (phone pairs to us) | DEVICE-OK | a Mac paired, link key stored in TLV, `[pair] complete ... (BONDED)`. Reuse after a daemon restart confirmed 2026-12-21 (Mac reconnected, no re-pair). Phone still to check |
| S4 | Pairing, source role (we initiate) | CODE | we bond with a speaker/headset by BD_ADDR |

## The A2DP sink daemon (`btsink`, BTstack port)

Decision (details in `docs/progress-log.md`, D1/D2): **port BTstack**, do not patch Apple's BTServer (closed, 17 MB of disassembly, XPC-coupled, no sink code), do not write our own L2CAP/SDP/AVDTP/SSP. BTstack is plain C with a select()-based POSIX run loop and already has A2DP sink, AVDTP, SSP, AVRCP and an SBC decoder. Pinned at `80847419689c627717684551d3dde0e8c47299cf`.

**Design.** BTstack's stock H4 transport sits on a custom `btstack_uart_t` (`btsink/btstack_uart_ctl.c`) that replaces "open a tty" with the S0 recipe: ctl socket, `TIOCSETA` sockopt (3 Mbaud, RTS/CTS), hold `/dev/btwake`, non-blocking fd driven by BTstack's run loop. No chipset driver (firmware already running), no baud change.

**Files.** `btsink/btsink_main.c` (init, GAP, scan, pairing, link-key store, run-time modes), `btsink/a2dp.c` (SDP A2DP-sink record, SBC endpoint, AVDTP events, media packet counter), `btsink/btstack_uart_ctl.c`, `btsink/btstack_config.h` (classic only, BLE off), `btsink/ios_compat.h`, `btsink/sources.txt`.

**What runs, verified on the box** (`out/recon/40-btsink.txt`):
- **Bring-up.** BTstack sent `HCI_Reset`, read version/name/commands/BD_ADDR/buffer size/features, set event masks, Simple Pairing on, inquiry mode 0, class of device `0x200414`, name, EIR, page-scan settings, scan enable. **Every command was accepted. No Broadcom vendor commands and no firmware load were needed.** So BTServer's own init is not required. [device]
- **Scan and discoverable.** Own inquiry loop found a Samsung TV, a headset-class device and a MacBook, with name requests. Another device sees us as "Apple TV (BT sink)". [device]
- **Pairing, sink role.** A Mac (`88:66:5A:0A:DE:4C`, CoD 0x380104) connected; `pairing started, ssp 1, initiator 0`; user-confirmation auto-accepted; link key type 4 stored in `/var/mobile/bt/btsink_6C-94-F8-EC-7D-C2.tlv`; `[pair] complete ... (BONDED)`. IO capability NoInputNoOutput, bondable. [device]
- **SDP.** The Mac queried our SDP server (service search and attribute request) and got the A2DP sink record (service class 0x110B). [device]
- **AVDTP/A2DP.** Signalling channel on PSM 0x19; Discover, Get_All_Capabilities, Set_Configuration, Open all answered. Configured SBC: 44100 Hz, joint stereo, 16 blocks, 8 subbands, loudness allocation, bitpool 2..53. The media L2CAP channel opened (flush timeout 200 ms). [device]
- **Media data: none.** The Mac never sent AVDTP Start. About 16 s after open it sent Close, then disconnected (reason 0x13). `stream stopped after 0 packets`. [device]
- **Clean shutdown** at the timer: HCI power off, exit 0. [device]

**Not yet verified on the box:** actual SBC audio packets, link key reuse after a daemon restart (the code lists bonded devices at start, check the next run says `1 bonded device(s)`), we-initiate pairing (`BTSINK_PAIR`), reconnect, long sessions, phone as source (the evidence is from a Mac).

**Quirks and pitfalls learned (so nobody repeats them):**
- iPhoneOS 9.3 SDK has no `clock_gettime`/`CLOCK_MONOTONIC` (added in iOS 10). `ios_compat.h` shims it with `mach_absolute_time`, force-included via `-include` in `btsink-build` only.
- Do not include `btstack.h` (pulls in SBC encoder headers); include `bluetooth.h`, `gap.h`, `btstack_event.h` explicitly. `btstack_crypto.c` is BLE-only and excluded; BLE is off (`LE support 0` in BTstack's view even though the controller supports LE).
- One run was SIGKILLed (exit 137) before printing anything, right after re-pushing a binary over the previous one. Hypothesis, **not proven**: iOS kills a binary whose in-place-overwritten code signature is stale. `push_tool` now `rm -f`s the target first, and the stage prints `ls` + `dmesg` on exit codes >= 128. It worked afterwards.
- The ctl is exclusive: a leftover `btsink` blocks the next one, so the stage runs `killall btsink` first. `launchctl unload` prints "Could not find specified service" when BTServer is already unloaded, harmless.
- Inquiry results show `rssi=0` because BTstack sets inquiry mode 0 (standard results). Cosmetic.
- `BTSINK_UNTIL_REQUEST=1` is a test mode: passive, exits 30 s after the first incoming connection request. **There is no real "stay running as a service" mode yet.**
- BTstack is free for personal, non-commercial use only. Do not redistribute binaries commercially. The repo vendors the source.

## Stage notes from the tracker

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


Back to the index: [`HANDOFF.md`](../../HANDOFF.md).
