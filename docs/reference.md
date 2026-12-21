# Reference: hardware, Apple's BT stack, evidence

Background that does not belong to one stage. Tags: **[device]** observed on the box, **[disasm]** read from `otool` output, **[inference]** interpretation, **[unverified]** not tested.

## 1. Target hardware and software

| Item | Value | Source |
|---|---|---|
| Model | AppleTV3,2, board J33iAP, SoC S5L8947X | `recon/01-system.txt` |
| OS | Darwin 14.0.0 (xnu-2784.40.6), build 12H1006, ProductVersion 8.4.4, MarketingVersion 8.4.3 | `recon/01-system.txt` |
| Access | SSH root / `alpine`, IP 192.168.1.67, old OpenSSH needing legacy algorithms (handled by `tools/atv.sh`) | `tools/atv.sh` |
| Jailbreak tools on box | `otool`, `ldid`, `plutil`, `python2.5`, `xxd`, `tar`, `nvram`, `sysctl`, `stty`, `killall`, `dmesg`, `launchctl` | `recon/05-bins.txt` |
| Missing on box | `lsof`, `strings`, `ioreg`, any compiler | `recon/05-bins.txt` |
| BT chip | Broadcom BCM4334B1 (ROM LMP subversion 0x410D). Module "monopoly" by USI (Wi-Fi driver `AppleBCMWLANCore` `module-instance` / `vendor-id`) | S8, `recon/32` |
| Board key | `IODeviceTree:/product` `product-id` = `7169b72cbedc82a81adf3f756a023e903d941f52` (BlueTool's firmware table key); device tree `bluetooth` node: compatible `bluetooth,n88`, transport-speed 3000000 | S8 |
| BT controller identity | manufacturer 0x000f (Broadcom), HCI version 7 (4.1), LMP version 7, LMP subversion 0x410D, HCI revision wire bytes `59 09` = 0x0959 (BlueTool prints it as 0x5909) | `recon/32`, `33` |
| BD_ADDR | `6c:94:f8:ec:7d:c2` | `recon/32`, `33`, `34` |
| Controller buffers | ACL max 1021 bytes x 8 packets, SCO max 192 bytes x 1 packet | `recon/34` |
| Controller name | "Apple TV" (left over from BTServer's init) | `recon/34` |
| Audio frameworks present | AudioToolbox, CoreAudio, AudioUnit, AVFoundation, CoreMedia; private: AirPlayReceiver, BTLEAudioController, Celestial, MediaRemote; daemon `mediaserverd` | `recon/11-audio-fw.txt` |
| RAM | not measured (do not assume) | |

## 2. How Apple's BT stack is put together on this box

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
- **BlueTool chooses the firmware** from the device-tree `product-id` (board), the Wi-Fi driver's `vendor-id` (module vendor) and the ROM's Read_Local_Version (chip) [device values + strings; the code was not disassembled]. btsink uses the Wi-Fi driver's `module-instance` + `vendor-id` instead (S8).
- **Firmware**: 56 `.hcd` names and 86 Broadcom record chains (55 unique) are embedded in the BlueTool binary [device, `out/hcd_blobs.csv`]. Name-to-blob mapping is not stored, but each blob embeds its own description ("BCM4334B1 37.4 MHz Monopoly OS"), which is enough to choose one (S8). The 41 hex40 strings are board keys (`product-id`), not SHA-1s.
- `/etc/bluetool/` does not exist [device, `recon/20`]. BlueTool has strings for `/etc/bluetool/%s.boot.script`; whether it would honor an override is **[unverified]**.

## 3. Evidence index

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
| `out/recon/33-trace.txt` | **the S0 recipe** (`docs/stages/S0-hci-transport.md`) |
| `out/recon/40-btsink.txt` | **BTstack running on the box: init, discoverable, SSP pairing, link key, SDP, AVDTP/SBC config, media channel open** (final good run, with HCI dump) |
| `docs/progress-log.md` | decision log, per-run history |
| `out/recon/50-tone.txt` | S7a: AudioQueue tone, route S/PDIF, 48 kHz hardware |

## 4. Wrong turns and corrections (so nobody repeats them)

- **"Firmware extraction is unnecessary" was wrong.** It held only while BTServer had already booted the chip. After a cold boot the chip needs a power cycle and its `.hcd` (S8), which btsink now extracts from the box's BlueTool.
- **"unit 2"** was a misread of the disassembly. BlueTool uses unit 0.
- **SHA-1 idea** (the hex40 strings next to names are hashes of the blobs): tested, 0 of 41 match. Dropped.
- **`stty` path**: `Resource busy`, and this box's `stty -f` rejected my syntax. Nothing learned. Termios is reachable only through the ctl socket's sockopts.
- **First `hci_probe`** was silent because of missing baud and wake, not because the HCI framing guess was wrong. (My ranking before the trace was "wake, then framing, then baud". Framing was fine.)
- My early guess that the chip variant was Monopoly or Cent from Wi-Fi file names was never verified and is now moot.
- **"Mac connects then hangs up, no pairing"** (run 3): we advertised an audio-sink class of device but published no SDP record and no AVDTP channel. Registering the A2DP sink (SDP + PSM 0x19) fixed it: the next attempt paired and stayed connected. Cause is inferred from the before/after, not from the Mac's side.

## 5. Open questions (hardware and Apple's stack)

- ~~Which HCD is on this unit?~~ Answered (S8): blob 26 (`out/hcd/blob_26_001aa411.hcd`), matched against a trace of `BlueTool -F boot`. btsink now loads it itself. Its own description is "BCM4334B1 37.4 MHz Monopoly OS" = `BCM4334B1_12.5.1839.2393_Monopoly_OS_USI_20150326.hcd`. Every blob carries such a description; btsink uses it for auto-detection (S8).
- What does `bcm -s` configure (sleep/LPM), and does BTServer enable chip low-power mode?
- Is wake really "open = assert"? Which fd/ioctl releases it early? (Only the open and close were seen.)
- ~~What does `/dev/btpoweroff` do?~~ Answered (S8): holding it open keeps the chip powered off; closing it powers the chip on. No ioctl.
- Does the ctl allow `sc_unit` != 0 concurrently?
- Is `/etc/bluetool/<chip>.boot.script` honored as an override?
- Feature bits (S0 doc, 4b) were decoded from memory of the Core spec and the supported-commands bitmap is not decoded. Check against the spec before relying on a bit.


Back to the index: [`HANDOFF.md`](../HANDOFF.md).
