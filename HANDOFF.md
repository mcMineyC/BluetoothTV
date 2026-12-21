# BluetoothTV handoff

Goal: make an Apple TV 3rd gen (AppleTV3,2) act as a **Bluetooth A2DP audio receiver** (phone/laptop streams to it, it plays through HDMI/optical).

Tags used below: **[device]** observed on the box, **[disasm]** read from `otool` output, **[inference]** my interpretation, **[unverified]** not tested.

## 1. TL;DR

- Stock iOS stack on this box is **A2DP source only**. No sink. Can't be switched on. [device + disasm, string-level]
- The BT controller is a **Broadcom (BCM4334 family) with firmware already loaded and working**. We don't need to extract or load firmware. [device]
- We found the **exact recipe Apple's own BlueTool uses to talk HCI to the chip** (ctl socket, termios 3 Mbaud, hold `/dev/btwake`, H4). [device, `out/recon/33-trace.txt`]
- `tools/hci_probe.c` replays that recipe from our own process, and **`bash bt.sh link` passed: 6/6 read-only HCI commands answered** (`out/recon/34-link.txt`). We now have a working HCI transport that is not Apple's code. [device]
- Remaining work to a real receiver: HCI transport for a Bluetooth stack (BTstack is the candidate), A2DP sink + SBC decode, **audio output path (completely unexplored)**, pairing, persistence.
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
| `extract` | offline analysis of local binaries | n/a | n/a | `out/hcd*`, strings, help |
| `stty` | termios peek on the tty path | loaded | yes, useless (`EBUSY`) | `out/recon/13` |
| `all` | ping, verify, backup, recon, extract | untouched | yes | |

`hci` and `bluetool` now push the **new** `hci_probe`, so re-running them doubles as a regression check. **No stage reloads BTServer.** `hci`, `bluetool`, `trace` and `link` all leave it unloaded and print the reload command when they finish.

### Git behavior
After each stage that returns success, `bt.sh` runs `git add . && git commit -m "Stage <name> Complete"` (`--allow-empty`, so a rerun still leaves a marker; a failed commit, such as no git identity, is reported but does not fail the stage). `all` commits once per sub-stage.
- "Complete" means the script **ran to the end**. Stages ending in `| tee` return tee's status, so a stage whose remote part failed still counts as complete. **Read the output file.**
- **The repo tracks every file** (`.gitignore` is intentionally empty): Apple's `BlueTool`/`BTServer`, the Broadcom firmware blobs in `out/hcd/`, full disassembly (`out/BTServer.s` is about 17 MB), backups and built binaries, plus logs containing **this box's BD_ADDR and other identifiers.** Keep the repo private, or review it before publishing: it redistributes Apple and Broadcom code. If a file approaches hosting limits (GitHub warns at 50 MB and blocks at 100 MB), that is the first thing to revisit. Files like `.DS_Store` are tracked too.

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

## 7. Wrong turns and corrections (so nobody repeats them)

- **Firmware extraction was unnecessary.** Early plan assumed we had to load a `.hcd`. The chip is already running Apple's firmware.
- **"unit 2"** was a misread of the disassembly. BlueTool uses unit 0.
- **SHA-1 idea** (the hex40 strings next to names are hashes of the blobs): tested, 0 of 41 match. Dropped.
- **`stty` path**: `Resource busy`, and this box's `stty -f` rejected my syntax. Nothing learned. Termios is reachable only through the ctl socket's sockopts.
- **First `hci_probe`** was silent because of missing baud and wake, not because the HCI framing guess was wrong. (My ranking before the trace was "wake, then framing, then baud". Framing was fine.)
- My early guess that the chip variant was Monopoly or Cent from Wi-Fi file names was never verified and is now moot.

## 8. Known limitations and risks

1. **Our transport is proven only for a short, single session.** `link` ran for a few seconds: 6 command/event round trips. Not yet exercised: **ACL data packets**, long-running operation, behavior after the chip sleeps, close-and-reconnect, and whether a one-shot 4-byte `send` is always accepted (it worked here).
2. **BTServer's own init sequence is unknown.** BlueTool only did `hci info`. BTServer presumably sends event masks, SSP mode, class of device, name, LE setup and possibly Broadcom vendor commands. A new stack will send its own, but Broadcom-specific needs (sleep/LPM parameters, PCM/I2S, SCO routing) are **[unverified]**. We hold `/dev/btwake`, so LPM should not bite while running.
3. **Cold-boot behavior is unknown.** The chip may be unpowered or unloaded until BlueTool's `boot` script runs. `BlueTool -F boot` is assumed to do that, never run.
4. **Audio output is completely unexplored.** Frameworks exist (AudioToolbox, CoreAudio, AVFoundation, Celestial, `mediaserverd`, private AirPlayReceiver). Whether a root launchd daemon can play PCM to HDMI/optical, and how routing is chosen, is unknown.
5. **SBC decoding is not in Apple's stack.** We must bring our own decoder (BTstack's bundled decoder or libsbc) built for armv7.
6. **Feature bits were decoded from memory** of the Core spec (section 4b) and the supported-commands bitmap is not decoded. Before relying on a specific bit (for example SSP or EDR), check it against the spec.
7. **BTstack licensing:** it has non-commercial/commercial license terms. **Check the current terms before committing to it.**
8. **Wi-Fi/BT coexistence:** it is a combo chip on 2.4 GHz. Streaming over Wi-Fi at the same time may stutter. Untested.
9. **Not persistent.** `launchctl unload` without `-w` should not survive a reboot (BTServer would come back and grab the ctl). A real solution needs BTServer disabled persistently and our daemon started by launchd. Neither is done. [inference]
10. **No stage reloads BTServer.** Each unloading stage (`hci`, `bluetool`, `trace`, `link`) leaves it unloaded and prints the reload command at the end. If ssh drops mid-run there is nothing to restore, because the state is already "unloaded". `run_t` kills the local ssh client but can leave remote processes and orphan `sleep`s.
11. **`DYLD_INSERT_LIBRARIES` worked on BlueTool** with a fake-signed dylib. Not tried on BTServer. BTServer is launchd-managed and may refuse to run standalone.
12. **No `lsof` on the box**, so "who holds the ctl" is inferred (BTServer holds it: connect gives `EBUSY` before unload, succeeds after).
13. Default credentials `root/alpine`, tools left in `/var/mobile/bt/`.

## 9. Next steps (in order)

0. **Done: `bash bt.sh link`** passed 6/6 (section 4b). If a later change breaks it, re-run `link` first; `bluetool` gives a side-by-side with Apple's own tool.
1. **Audio-out feasibility, independent of Bluetooth.** Add a small `tools/tone.c` using AudioQueue or AudioUnit from the iPhoneOS 9.3 SDK. Run it as root from the shell, then from a launchd job. Does a tone come out of HDMI/optical? What decides the route (Celestial, `mediaserverd`, AirPlayReceiver)? This is the biggest unknown and could kill the project, so do it early. Add as stage `tone`.
2. **Capture BTServer's init** (optional but valuable): trace which HCI commands it sends after boot and which BlueTool scripts it asks for (`boot`, `deepsleep`). Increase the hex cap in `trace.c` (now 48 bytes) for writes. Try `DYLD_INSERT_LIBRARIES` via a copied launchd plist with a different label and `EnvironmentVariables`.
3. **Test cold-boot bring-up:** with BTServer unloaded, run `BlueTool -F boot` (or `BT_BOOT=1 bash bt.sh bluetool`), then `hci_probe`. Needed so our daemon can start the chip without BTServer.
4. **HCI transport for BTstack** (`hci_transport` over the ctl socket). Reuse `hci_probe`'s connect, termios, `/dev/btwake` and 1:1 H4 framing. Use BTstack's POSIX run loop with the socket fd as a data source. Chipset layer: `none` (firmware already loaded). Skip baud-change steps (already 3 Mbaud). Build with the JellyfinTV toolchain.
5. **A2DP sink first, PCM to a file.** Prove pairing, SDP, AVDTP, SBC decode and the stream using a recorded file before touching audio output. Class of device audio sink, SSP just-works, auto-accept, local name, discoverable mode.
6. **Wire PCM to the audio output** found in step 1. Optional: AVRCP and volume.
7. **Persistence:** disable BTServer persistently (`launchctl unload -w`), start BlueTool boot then our daemon from a launchd plist with KeepAlive. Handle reconnects and chip sleep.
8. **Fallbacks if step 1 fails or the stack port stalls:** a Raspberry Pi Zero 2 W with BlueALSA/PipeWire (hours of work), a ~$20 A2DP receiver into the amp, or keep the ATV3 as an AirPlay receiver only.

## 10. Open questions

- Which HCD / module vendor variant is on this unit? (Moot unless we ever load firmware ourselves.)
- What does `bcm -s` configure (sleep/LPM), and does BTServer enable chip low-power mode?
- Is wake really "open = assert"? Which fd/ioctl releases it early? (Only the open and close were seen.)
- What does `/dev/btpoweroff` do and how (the `power` command was not traced)?
- Does the ctl allow `sc_unit` != 0 concurrently?
- Is `/etc/bluetool/<chip>.boot.script` honored as an override?

## 11. Recovery cheat sheet

```sh
# reload Apple's BT stack (no bt.sh stage does this; each unloading stage prints this command)
sh tools/atv.sh 192.168.1.67 'launchctl load /System/Library/LaunchDaemons/com.apple.BTServer.plist'
# who is running
sh tools/atv.sh 192.168.1.67 'ps aux | grep -E "BlueTool|BTServer" | grep -v grep'
# clean up pushed tools
sh tools/atv.sh 192.168.1.67 'rm -rf /var/mobile/bt'
```
A power cycle should bring BTServer back (unload was not persistent). IR remote and SSH are unaffected by any of this.

## 12. Environment variables for `bt.sh`

`ATV_IP` (default 192.168.1.67), `ATV_PASSWORD` (default `alpine`), `PYTHON` (default `python3`), `JFTV` (default `~/Developer/JellyfinTV`, must contain `vendor/sdk/iPhoneOS9.3.sdk`), `HCI_YES=1` (skip confirmation prompts), `BT_BOOT=1` (`bluetool` stage also runs `BlueTool -F boot`).
