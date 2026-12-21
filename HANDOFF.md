# BluetoothTV handoff

Goal: make an Apple TV 3rd gen (AppleTV3,2) act as a **Bluetooth A2DP audio receiver** (phone/laptop streams to it, it plays through HDMI/optical).

Tags used below: **[device]** observed on the box, **[disasm]** read from `otool` output, **[inference]** my interpretation, **[unverified]** not tested.

## 1. TL;DR

- Stock iOS stack on this box is **A2DP source only**. No sink. Can't be switched on. [device + disasm, string-level]
- The BT controller is a **Broadcom (BCM4334 family) with firmware already loaded and working**. We don't need to extract or load firmware. [device]
- We found the **exact recipe Apple's own BlueTool uses to talk HCI to the chip** (ctl socket, termios 3 Mbaud, hold `/dev/btwake`, H4). [device, `out/recon/33-trace.txt`]
- `tools/hci_probe.c` replays that recipe from our own process, and **`bash bt.sh link` passed: 6/6 read-only HCI commands answered** (`out/recon/34-link.txt`). We now have a working HCI transport that is not Apple's code. [device]
- **A working Bluetooth stack now runs on the box (BTstack port, `btsink/`).** It boots the chip over our ctl-socket transport, is discoverable as "Apple TV (BT sink)", **pairs (SSP just-works, a Mac did it) and stores the link key**, and **accepts an A2DP sink connection: SDP, AVDTP, SBC configured (44.1 kHz joint stereo), media L2CAP channel open**. [device, `out/recon/40-btsink.txt`]
- **Not yet proven: any audio data.** The Mac opened the stream but never sent START (0 media packets), then closed it. No SBC decode exists yet, and **audio output (CoreAudio/HDMI/optical) is still completely unexplored.**
- **Next goal: get real A2DP data streamed into the iOS SDK audio frameworks** (section 9). Progress by stage is tracked in `A2DP_SINK_PROGRESS.md`.
- `com.apple.BTServer` is **unloaded** at the user's request (BT not otherwise in use). **No stage reloads it**; each unloading stage prints the reload command, also in section 11.

## 2. Target hardware and software

| Item | Value | Source |
|---|---|---|
| Model | AppleTV3,2, board J33iAP, SoC S5L8947X | `recon/01-system.txt` |
| OS | Darwin 14.0.0 (xnu-2784.40.6), build 12H1006, ProductVersion 8.4.4, MarketingVersion 8.4.3 | `recon/01-system.txt` |
| Access | SSH root / `alpine`, IP 192.168.1.67, old OpenSSH needing legacy algorithms (handled by `tools/atv.sh`) | `tools/atv.sh` |
| Jailbreak tools on box | `otool`, `ldid`, `plutil`, `python2.5`, `xxd`, `tar`, `nvram`, `sysctl`, `stty`, `killall`, `dmesg`, `launchctl` | `recon/05-bins.txt` |
| Missing on box | `lsof`, `strings`, `ioreg`, any compiler | `recon/05-bins.txt` |
| BT chip | Broadcom. Wi-Fi firmware dir is `4334b1`, so BCM4334 family. Exact module vendor (Murata/USI/TDK) **unknown** | `/usr/share/firmware/wifi/4334b1`, `recon/32` |
| BT controller identity | manufacturer 0x000f (Broadcom), HCI version 7 (4.1), LMP version 7, LMP subversion 0x410D, HCI revision wire bytes `59 09` = 0x0959 (BlueTool prints it as 0x5909) | `recon/32`, `33` |
| BD_ADDR | `6c:94:f8:ec:7d:c2` | `recon/32`, `33`, `34` |
| Controller buffers | ACL max 1021 bytes x 8 packets, SCO max 192 bytes x 1 packet | `recon/34` |
| Controller name | "Apple TV" (left over from BTServer's init) | `recon/34` |
| Audio frameworks present | AudioToolbox, CoreAudio, AudioUnit, AVFoundation, CoreMedia; private: AirPlayReceiver, BTLEAudioController, Celestial, MediaRemote; daemon `mediaserverd` | `recon/11-audio-fw.txt` |
| RAM | not measured (do not assume) | |

## 3. How Apple's BT stack is put together on this box

```
BTServer (mobile, KeepAlive)  --XPC-->  BlueTool -R (mobile, mach service com.apple.BlueTool)
   profiles, HCI/ACL data                  chip bring-up scripts, power, wake
        |                                        |
        +------ both connect to ------------------+
              kernel control "com.apple.uart.bluetooth"  (ctl_id 14)   <- exclusive, SOCK_STREAM
                           |
                     BT UART driver  ---  BCM4334 (HCI over UART, H4)
        /dev/btwake (BT_WAKE), /dev/btpoweroff (power);  /dev/btreset does NOT exist
```

- **BTServer** [disasm]: `socket(32,1,2)`, `ioctl(0xc0644e03)`, `connect()` to the ctl. Strings: `A2DPSendThread`, `A2dpStreamManager`, `A2DPAudioStart/Stop` (source side). 7 SBC strings, none decoder-looking. 15 "sink" strings, mostly `WiAPSink*`, `Health_Device_Profile_Sink`, `AudioSink` (role enum?). **Conclusion: no A2DP sink.** This is a string-level conclusion, not a full code audit.
- **BlueTool** [disasm + device]: a command interpreter. CLI flags `-h -f <file> -c <cmds> -F <sequence> -R`. Interactive commands include `device`, `hci`, `bcm`, `power`, `wake`, `msleep`. It handles **HCI commands/events only** (it prints "ACL/SCO DATA?!? ... A Bluetooth stack?" for data packets).
- **Boot scripts** are embedded in BlueTool [inference from `out/BlueTool.help.txt`]. Pattern seen for one chip (BCM4324B5): `power off; msleep 100; power on; bcm -B; msleep 200; bcm -W; device -s 115200; bcm -A; bcm -N ...`. `bcm -W` downloads the default HCD. The script for our chip was not read.
- **Chip and vendor are chosen at runtime from the Wi-Fi driver's IOKit properties** (product id / vendor id) [inference from strings].
- **Firmware**: 56 `.hcd` names and 86 Broadcom record chains (55 unique) are embedded in the BlueTool binary [device, `out/hcd_blobs.csv`]. Name-to-blob mapping is **unknown** (no absolute pointers to the names; 41 hex40 strings are not SHA-1s of the blobs). **This no longer matters**, see section 4.
- `/etc/bluetool/` does not exist [device, `recon/20`]. BlueTool has strings for `/etc/bluetool/%s.boot.script`; whether it would honor an override is **[unverified]**.

## 4. The bring-up recipe (traced from BlueTool, `out/recon/33-trace.txt`)

This is the key finding. With BTServer unloaded, `BlueTool -f t2.script` (`device -D -S`, `wake on`, `hci info`, `wake off`) was run with `tools/trace.c` injected. What it did, in order:

1. `socket(PF_SYSTEM=32, SOCK_STREAM=1, SYSPROTO_CONTROL=2)`. DGRAM gets `EPROTOTYPE`.
2. `ioctl(CTLIOCGINFO = 0xc0644e03)` with name `com.apple.uart.bluetooth` -> `ctl_id = 14`.
3. `connect()` with `sockaddr_ctl { len 0x20, family 32, sysaddr 2, id 14, unit 0 }`. **Unit 0.** (An earlier note of mine said unit 2. That was a disassembly misread. `hci_probe` unit 2 also connected when the ctl was free, so the unit seems not to matter.)
4. Termios is read and written with **`getsockopt` / `setsockopt` at level 2** (SYSPROTO_CONTROL) using the ioctl codes as option names:
   - `TIOCGETA = 0x402c7413`: at connect the link is **9600 8N1**.
   - `TIOCSETA = 0x802c7414` with these 44 bytes as 11 little-endian words:
     `iflag 5 (IGNBRK|IGNPAR), oflag 0, cflag 0x38b00 (CS8|CREAD|CLOCAL|CRTSCTS), lflag 0, cc all 0 except VMIN=1 (word 8), ispeed 3000000, ospeed 3000000`.
5. `open("/dev/btwake", O_RDONLY)` and **hold it open** for the whole exchange, close at the end. No ioctl/read/write was logged on that fd. [inference: the open itself asserts BT_WAKE]
6. H4 over the socket. BlueTool writes and reads **one byte per call**. Command: `01 <opcode lo> <opcode hi> <len> <params>`. Reply (Command Complete): `04 0e <len> 01 <opcode lo> <opcode hi> <status> ...`. Real bytes:
   - Read_Local_Version: send `01 01 10 00`, got `04 0e 0c 01 01 10 00 07 59 09 07 0f 00 0d 41`
   - Read_BD_ADDR: send `01 09 10 00`, got `04 0e 0a 01 09 10 00 c2 7d ec f8 94 6c`
7. A `TIOCDRAIN` ioctl (0x2000745e) after each write returned `ENOTSUP`. Harmless.

What the experiments isolate:
- **Right baud, no wake** (`t1`, `recon/32`): silence. So **wake is required**.
- **Wrong baud (9600), no wake, our own probe** (`recon/31`): silence. Whether baud alone would have broken it was **not isolated**.
- **3 Mbaud + wake** (`t2` and the trace): full replies.
- The chip does not need a boot/firmware step if it is already up. **After a cold reboot it may need one** (`BlueTool -F boot`, [unverified]).
- **Our own process (`link`)**: same recipe, 6/6 replies, first try. So the 9600-baud/no-wake setup was what silenced the first probe. Which of the two mattered individually is still not isolated.

### 4b. What the controller told us (`out/recon/34-link.txt`)

- Termios: 9600 at connect. After our set, `cflag` reads back `0x30300` (CS8 + RTS/CTS), not the `0x38b00` we wrote. The driver does not echo CREAD/CLOCAL. Cosmetic: commands work. Baud reads back as 3,000,000.
- Version: HCI 4.1, LMP 4.1, Broadcom, revision 0x0959, LMP subversion 0x410D.
- Buffers: ACL 1021 bytes x 8 packets, SCO 192 bytes x 1 packet.
- **The controller still had its name "Apple TV" set.** BTServer's init state persists in controller RAM, so assume the controller is not clean. A new stack should start with `HCI_Reset`. [inference]
- LMP features page 0 = `bf fe cf fe db ff 7b 87`. My decode, **from memory of the Core spec and not re-checked against it**: BR/EDR supported, 3- and 5-slot packets, EDR ACL 2 and 3 Mb/s (including 3- and 5-slot EDR), role switch, sniff and sniff subrating, AFH, Secure Simple Pairing, extended inquiry response, non-flushable packet boundary flag, LE supported with simultaneous LE and BR/EDR. Hold mode and park state: not supported (irrelevant for A2DP).
- Supported-commands bitmap (64 bytes) is in the log. **Not decoded.**
- Net: nothing seen at the controller level blocks A2DP sink.

## 5. Repository layout and tooling

```
bt.sh                     stage driver (see below)
tools/atv.sh              ssh helper copied from JellyfinTV (stdout is clean, so binary `cat` works)
tools/analyze_bluetool.py offline Mach-O analysis: HCD chain scan, string dumps, BTServer keyword scan
tools/probe_ctl.c         connect-only probe of the ctl (superseded by hci_probe, kept as a record)
tools/hci_probe.c         the bring-up recipe + 6 read-only HCI commands + H4 parser/decoders
tools/trace.c             DYLD_INSERT_LIBRARIES syscall tracer (open/socket/connect/ioctl/sockopt/read/write...)
btsink/                   our BTstack-based sink daemon (section 5b): btsink_main.c, a2dp.c/.h, btstack_uart_ctl.c/.h,
                          btstack_config.h, ios_compat.h, sources.txt (BTstack file list)
vendor/btstack/           BTstack, pinned (git .git dir removed so this repo can track it). Personal/non-commercial license.
A2DP_SINK_PROGRESS.md     staged tracker for the sink work (decision log, per-stage status, run log)
BlueTool, BTServer        copies pulled from the box (md5 verified equal). Tracked.
out/                      all outputs (recon logs, disassembly, HCD blobs, backups, built binaries). Tracked.
```

Toolchain (from `~/Developer/JellyfinTV`): `clang -target armv7-apple-ios8.0 -isysroot $JFTV/vendor/sdk/iPhoneOS9.3.sdk`, then `ldid -S` (fake sign). Link with `-Wl,-undefined,dynamic_lookup`: the patched SDK has no stub exporting `memcpy`, and without that flag `hci_probe` fails to link. Tools are pushed to `/var/mobile/bt/` on the box.

### Stages (`bash bt.sh <stage>`)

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
| `btsink` | build, push, **unload BTServer (left unloaded)**, run the sink daemon, `killall btsink` first. Env: section 12 | **left unloaded** | yes, works (discoverable, bonded, A2DP signalling) | `out/recon/40-btsink.txt` |
| `extract` | offline analysis of local binaries | n/a | n/a | `out/hcd*`, strings, help |
| `stty` | termios peek on the tty path | loaded | yes, useless (`EBUSY`) | `out/recon/13` |
| `all` | ping, verify, backup, recon, extract | untouched | yes | |

`hci` and `bluetool` now push the **new** `hci_probe`, so re-running them doubles as a regression check. **No stage reloads BTServer.** `hci`, `bluetool`, `trace` and `link` all leave it unloaded and print the reload command when they finish.

### Git behavior
After each stage that returns success, `bt.sh` runs `git add . && git commit -m "Stage <name> Complete"` (`--allow-empty`, so a rerun still leaves a marker; a failed commit, such as no git identity, is reported but does not fail the stage). `all` commits once per sub-stage.
- "Complete" means the script **ran to the end**. Stages ending in `| tee` return tee's status, so a stage whose remote part failed still counts as complete. **Read the output file.**
- **The repo tracks every file** (`.gitignore` is intentionally empty): Apple's `BlueTool`/`BTServer`, the Broadcom firmware blobs in `out/hcd/`, full disassembly (`out/BTServer.s` is about 17 MB), backups and built binaries, plus logs containing **this box's BD_ADDR and other identifiers.** Keep the repo private, or review it before publishing: it redistributes Apple and Broadcom code. If a file approaches hosting limits (GitHub warns at 50 MB and blocks at 100 MB), that is the first thing to revisit. Files like `.DS_Store` are tracked too.

## 5b. The A2DP sink daemon (`btsink`, BTstack port)

Decision (details in `A2DP_SINK_PROGRESS.md`, D1/D2): **port BTstack**, do not patch Apple's BTServer (closed, 17 MB of disassembly, XPC-coupled, no sink code), do not write our own L2CAP/SDP/AVDTP/SSP. BTstack is plain C with a select()-based POSIX run loop and already has A2DP sink, AVDTP, SSP, AVRCP and an SBC decoder. Pinned at `80847419689c627717684551d3dde0e8c47299cf`.

**Design.** BTstack's stock H4 transport sits on a custom `btstack_uart_t` (`btsink/btstack_uart_ctl.c`) that replaces "open a tty" with the section 4 recipe: ctl socket, `TIOCSETA` sockopt (3 Mbaud, RTS/CTS), hold `/dev/btwake`, non-blocking fd driven by BTstack's run loop. No chipset driver (firmware already running), no baud change.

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

## 6. Evidence index

| File | Shows |
|---|---|
| `out/recon/05-bins.txt` | what tools exist on the box |
| `out/recon/22,23-otool-*.txt` | both daemons import `socket/connect/ioctl` |
| `out/recon/24-uart-strings.txt` | `com.apple.uart.bluetooth` in both binaries |
| `out/BlueTool.help.txt` | BlueTool command help, boot-script text, `/etc/bluetool` paths |
| `out/BlueTool.socket-callers.txt` and siblings | `socket(0x20,1,2)`, `CTLIOCGINFO` in the disassembly |
| `out/BTServer.interesting.txt` | A2DP/SBC/sink strings |
| `out/hcd_blobs.csv`, `hcd_names.csv` | 86 chains / 55 unique / 56 names, no name-to-blob map |
| `out/recon/30-probe-ctl.txt` | ctl exists, STREAM only, `EBUSY` while BTServer holds it |
| `out/recon/31-hci-probe.txt` | connect OK after unload, silence without baud/wake |
| `out/recon/32-bluetool-cli.txt` | `t1` silent, `t2` (wake) full identity |
| `out/recon/33-trace.txt` | **the recipe in section 4** |
| `out/recon/40-btsink.txt` | **BTstack running on the box: init, discoverable, SSP pairing, link key, SDP, AVDTP/SBC config, media channel open** (final good run, with HCI dump) |
| `A2DP_SINK_PROGRESS.md` | stage tracker, decision log, per-run history |

## 7. Wrong turns and corrections (so nobody repeats them)

- **Firmware extraction was unnecessary.** Early plan assumed we had to load a `.hcd`. The chip is already running Apple's firmware.
- **"unit 2"** was a misread of the disassembly. BlueTool uses unit 0.
- **SHA-1 idea** (the hex40 strings next to names are hashes of the blobs): tested, 0 of 41 match. Dropped.
- **`stty` path**: `Resource busy`, and this box's `stty -f` rejected my syntax. Nothing learned. Termios is reachable only through the ctl socket's sockopts.
- **First `hci_probe`** was silent because of missing baud and wake, not because the HCI framing guess was wrong. (My ranking before the trace was "wake, then framing, then baud". Framing was fine.)
- My early guess that the chip variant was Monopoly or Cent from Wi-Fi file names was never verified and is now moot.
- **"Mac connects then hangs up, no pairing"** (run 3): we advertised an audio-sink class of device but published no SDP record and no AVDTP channel. Registering the A2DP sink (SDP + PSM 0x19) fixed it: the next attempt paired and stayed connected. Cause is inferred from the before/after, not from the Mac's side.

## 8. Known limitations and risks

1. **Transport is proven for short sessions with ACL data.** `link` did 6 command round trips. `btsink` has since run a ~60 s session with SDP/AVDTP/L2CAP data and a clean shutdown. Still not exercised: **hours of operation, sustained audio-rate ACL traffic**, behavior after the chip sleeps, and close-and-reconnect without restarting the daemon.
2. **BTServer's own init sequence is still unknown, and turned out not to matter for basic operation.** BTstack's own init (section 5b) was accepted in full without Broadcom vendor commands. Broadcom-specific needs for sustained streaming (sleep/LPM parameters, any coexistence settings) are **[unverified]**. We hold `/dev/btwake`, so LPM should not bite while running. PCM/SCO routing is irrelevant for A2DP (data goes over ACL).
3. **Cold-boot behavior is unknown.** The chip may be unpowered or unloaded until BlueTool's `boot` script runs. `BlueTool -F boot` is assumed to do that, never run.
4. **Audio output is completely unexplored.** Frameworks exist (AudioToolbox, CoreAudio, AVFoundation, Celestial, `mediaserverd`, private AirPlayReceiver). Whether a root launchd daemon can play PCM to HDMI/optical, and how routing is chosen, is unknown.
5. **SBC decoding is not in Apple's stack and is not wired up yet.** BTstack ships a decoder (`btstack_sbc_decoder_bluedroid.c` plus its `3rd-party/bluedroid` sources). Not yet in `sources.txt`, never built for armv7.
6. **Feature bits were decoded from memory** of the Core spec (section 4b) and the supported-commands bitmap is not decoded. Before relying on a specific bit (for example SSP or EDR), check it against the spec.
7. **BTstack licensing:** free for personal, non-commercial use only (clause 4 of `vendor/btstack/LICENSE`); a commercial license is required otherwise. Fine for this project. Do not ship binaries commercially.
8. **Wi-Fi/BT coexistence:** it is a combo chip on 2.4 GHz. Streaming over Wi-Fi at the same time may stutter. Untested.
9. **Not persistent.** `launchctl unload` without `-w` should not survive a reboot (BTServer would come back and grab the ctl). A real solution needs BTServer disabled persistently and our daemon started by launchd. Neither is done. [inference]
10. **No stage reloads BTServer.** Each unloading stage (`hci`, `bluetool`, `trace`, `link`) leaves it unloaded and prints the reload command at the end. If ssh drops mid-run there is nothing to restore, because the state is already "unloaded". `run_t` kills the local ssh client but can leave remote processes and orphan `sleep`s.
11. **`DYLD_INSERT_LIBRARIES` worked on BlueTool** with a fake-signed dylib. Not tried on BTServer. BTServer is launchd-managed and may refuse to run standalone.
12. **No `lsof` on the box**, so "who holds the ctl" is inferred (BTServer holds it: connect gives `EBUSY` before unload, succeeds after).
13. Default credentials `root/alpine`, tools left in `/var/mobile/bt/`.

## 9. Next steps (in order)

**Done so far:** HCI transport (`link`, 6/6), BTstack port booting the chip, discoverable, SSP pairing with link-key storage, SDP + AVDTP + SBC negotiation, media L2CAP channel open (section 5b, tracker S0 to S5a).

**Goal now: get real A2DP data streamed into the iOS SDK audio frameworks** (AudioToolbox/CoreAudio from the iPhoneOS 9.3 SDK). In this order:

1. **Prove audio-out feasibility without Bluetooth (tracker S7a).** Write `tools/tone.c` (AudioQueue first, AudioUnit if that fails), build with the JellyfinTV toolchain, run as root over ssh, then from a launchd job. Does a tone come out of HDMI or optical? What picks the route (Celestial, `mediaserverd`, AirPlayReceiver)? Do we need an audio session, entitlements, or `mediaserverd` running? **This is still the biggest unknown and can still kill the project.** Add as stage `tone`. It needs no Bluetooth and no BTServer unload, so it can be done first.
2. **Get real media packets (tracker S5a exit).** The Mac opened the stream but never sent Start. Add a real service mode to `btsink` (stay running, accept repeated connections, no 30 s exit; keep `BTSINK_UNTIL_REQUEST` for tests). Then play music from a phone (iPhone or Android) and confirm `[a2dp] STREAM STARTED` and `[a2dp] media: N packets`. Also check the bond is reused on the next run (`1 bonded device(s)`).
3. **SBC decode to PCM (tracker S5b).** Add BTstack's `btstack_sbc_decoder_bluedroid.c` and the `3rd-party/bluedroid/decoder` sources to `sources.txt`, build for armv7, decode the media packets (RTP header, SBC payload header with frame count, SBC frames). Write a WAV file first and compare it with the source track on a PC. Keeps the decoder and the audio output separately testable.
4. **Stream decoded PCM into CoreAudio (tracker S7b).** Implement BTstack's `btstack_audio_sink_t` (`src/btstack_audio.h`; see the stock `btstack_audio_*_sink_get_instance` implementations) on top of the AudioQueue/AudioUnit path proven in step 1:
   - 16-bit stereo at the rate from the SBC config (44.1 or 48 kHz); handle a mid-stream reconfigure.
   - ring buffer between the run loop (select-based, one thread) and the audio callback thread; lock-free or minimal locking; underrun means insert silence, never block the run loop; overrun means drop oldest.
   - start/stop/pause with AVDTP start/suspend; flush on stop.
   - measure latency and lip-sync drift; the 200 ms flush timeout and BTstack's buffering decide it.
5. **"From" direction (optional, tracker S4/S5 variant).** If we also want the box to act as a source with our own stack: BTstack has `a2dp_source` and an SBC encoder, fed from `btstack_audio_source_t` (a capture path). Stock BTServer already does A2DP source, and **capturing what the Apple TV plays is probably not possible on iOS without a loopback device [inference, unverified]**, so confirm the use case before building it. Also pending: test `BTSINK_PAIR` (we initiate pairing) on the device.
6. **AVRCP** (volume, play/pause, metadata), optional.
7. **Persistence (tracker S8):** disable BTServer persistently (`launchctl unload -w`), start BlueTool boot if the cold-boot test needs it, then our daemon from a launchd plist with KeepAlive. Handle reconnects and chip sleep. Test a cold boot (`BlueTool -F boot`, [unverified]).
8. **Optional, useful anytime:** capture BTServer's init and BlueTool boot scripts (`trace`), decode the supported-commands bitmap, check the feature bits against the spec, soak-test an hour of streaming with Wi-Fi active.
9. **Fallbacks if step 1 fails or CoreAudio will not cooperate:** a Raspberry Pi Zero 2 W with BlueALSA/PipeWire (hours of work), a ~$20 A2DP receiver into the amp, or keep the ATV3 as an AirPlay receiver only.

## 10. Open questions

- Which HCD / module vendor variant is on this unit? (Moot unless we ever load firmware ourselves.)
- What does `bcm -s` configure (sleep/LPM), and does BTServer enable chip low-power mode?
- Is wake really "open = assert"? Which fd/ioctl releases it early? (Only the open and close were seen.)
- What does `/dev/btpoweroff` do and how (the `power` command was not traced)?
- Does the ctl allow `sc_unit` != 0 concurrently?
- Is `/etc/bluetool/<chip>.boot.script` honored as an override?
- Why did the Mac close the AVDTP stream ~16 s after opening it without ever starting playback? (Nothing was playing, probably; unconfirmed. Retest with a phone playing audio.)
- Does the stored link key (type 4) survive a daemon restart and let the peer reconnect without re-pairing?
- Can a root daemon open an audio route to HDMI/optical at all, and does it need `mediaserverd`/Celestial state? (Step 1 of section 9.)

## 11. Recovery cheat sheet

```sh
# reload Apple's BT stack (no bt.sh stage does this; each unloading stage prints this command)
sh tools/atv.sh 192.168.1.67 'launchctl load /System/Library/LaunchDaemons/com.apple.BTServer.plist'
# who is running
sh tools/atv.sh 192.168.1.67 'ps aux | grep -E "BlueTool|BTServer" | grep -v grep'
# kill a stuck sink daemon (it holds the ctl)
sh tools/atv.sh 192.168.1.67 'killall btsink'
# forget all bonds (also: BTSINK_FORGET=1 on the next run)
sh tools/atv.sh 192.168.1.67 'rm -f /var/mobile/bt/btsink_*.tlv'
# clean up pushed tools
sh tools/atv.sh 192.168.1.67 'rm -rf /var/mobile/bt'
```
A power cycle should bring BTServer back (unload was not persistent). IR remote and SSH are unaffected by any of this.

## 12. Environment variables for `bt.sh`

`ATV_IP` (default 192.168.1.67), `ATV_PASSWORD` (default `alpine`), `PYTHON` (default `python3`), `JFTV` (default `~/Developer/JellyfinTV`, must contain `vendor/sdk/iPhoneOS9.3.sdk`), `HCI_YES=1` (skip confirmation prompts), `BT_BOOT=1` (`bluetool` stage also runs `BlueTool -F boot`).

For `bt.sh btsink` (all optional): `BTSINK_SECS` (run time, default 60; 600 with `BTSINK_UNTIL_REQUEST`), `BTSINK_NAME` (local name, default "Apple TV (BT sink)"), `BTSINK_SCAN=0|1` (own inquiry loop), `BTSINK_UNTIL_REQUEST=1` (passive, exit 30 s after the first incoming connection request), `BTSINK_PAIR=aa:bb:cc:dd:ee:ff` (we initiate pairing, then exit; untested on device), `BTSINK_FORGET=1` (delete stored link keys first), `BTSINK_HCIDUMP=1` (print every HCI/ACL packet), `BTSINK_DIR` and `BTSINK_BAUD` (daemon-side only, not forwarded by the stage). Typical run that produced the good log:
```sh
HCI_YES=1 BTSINK_UNTIL_REQUEST=1 BTSINK_HCIDUMP=1 bash bt.sh btsink
```
