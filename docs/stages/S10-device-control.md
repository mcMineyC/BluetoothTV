# S10. Device control in btsink: power, visibility, scan, pair, connect (DEVICE-OK, pairing prompt untested with a phone)

Goal: everything the UI (S11) needs to manage Bluetooth, inside the daemon, behind the S6 file + FIFO interface. Code: `btsink/device_ctl.c` (scan and pairing moved there from `btsink_main.c`).

| Feature | Status | Notes |
|---|---|---|
| Bluetooth on/off (`power on\|off`) | DEVICE-OK | soft off: HCI stays up; not connectable, not discoverable, links dropped, scan stopped |
| Discoverable on/off | DEVICE-OK | separate from power. Bonded devices still reconnect while not discoverable (page scan stays on) |
| Settings persist across restarts | DEVICE-OK | `btsink.conf` |
| Scan on demand with a lease | DEVICE-OK | `scan start` every 8 s from the UI; stops 25 s after the last renewal, so a crashed UI cannot leave it on |
| Names of found and bonded devices | DEVICE-OK | inquiry EIR + remote name requests; `devices.tsv` |
| `connect <addr>` (we open A2DP + AVRCP to a bonded source) | DEVICE-OK | 4 tries to the Mac: 2 first tries failed 0x08, retries worked; one automatic retry added |
| `disconnect`, `forget` | DEVICE-OK | forget drops the link and deletes the key; the peer has to forget the TV too before it can pair again |
| `pair <addr>` (dedicated bonding, then A2DP) | CODE | needs a phone in pairing mode |
| Pairing approval on the TV | reject DEVICE-OK, accept not completed yet | with the Mac, 2026-12-21: same code on both sides, reject fails the pairing (0x05). Accept: the TV's User Confirmation Reply goes out and the chip accepts it (HCI dump), but the Mac never confirmed: macOS wants a click in its own dialog within about 30 s. `pairing auto` pairing completes and bonds |

## Socket `/var/mobile/bt/btsink.sock` (what the app uses)

A Unix stream socket, mode 0666, up to 8 clients (`btsink/state_sock.c`). The daemon sends one JSON object per line, `{"topic": "bluetooth" | "nowplaying", "state": {...}}`. The `state` is exactly the content of the matching file below. A new client first gets the latest state of both topics, then every change. Clients send the command lines below over the same socket. Sends are non-blocking: a client that stops reading is dropped, so it can never stall the audio path; it reconnects and gets a fresh snapshot. EOF = daemon gone. Shell test: `nc -U /var/mobile/bt/btsink.sock` if `nc` is installed.

The JSON files and the FIFO stay, for shell tools and tests.

## Commands (FIFO `/var/mobile/bt/btsink.cmd` or the socket, one per line)

```
power on|off              discoverable on|off        pairing code|auto        name <text>
scan start|stop           pair <addr>                connect <addr>           disconnect <addr>
forget <addr>             pair-accept <addr>         pair-reject <addr>       state
```
The S6 media commands (`play`, `pause`, `toggle`, `next`, `prev`, `vol N`, `refresh`) still work; `media_ctl.c` hands every line to `device_ctl_command()` first.

## State file `/var/mobile/bt/bluetooth.json` (atomic rewrite on every change)

```json
{
  "running": true, "working": true, "pid": 6382,
  "power": true, "discoverable": true, "pairing_mode": "code", "scanning": false,
  "name": "Apple TV (BT sink)", "address": "6C:94:F8:EC:7D:C2",
  "paired": [ {"address": "88:66:5A:0A:DE:4C", "name": "My iMac", "kind": "computer", "connected": false} ],
  "found":  [ {"address": "F4:4E:FC:43:CD:43", "name": "abramtek 800", "kind": "audio", "rssi": 0} ],
  "pairing": {"address": "...", "name": "iPhone", "kind": "compare", "code": "482193", "expires_in": 24.1},
  "busy":    {"address": "...", "action": "connecting"},
  "result":  {"address": "...", "name": "...", "action": "connect", "ok": false, "status": 8, "at": 1797884729.573},
  "updated_at": 1797884737.270
}
```
`pairing`, `busy` and `result` are `null` when there is nothing to show. On SIGTERM the file becomes `{"running": false, ...}`; the UI also checks `pid` with `kill(pid, 0)` in case the daemon was killed. `found` leaves out bonded devices. `kind` comes from the class of device: computer, phone, audio, peripheral, other, unknown. `rssi` is 0: the inquiry runs in standard mode.

Other files: `btsink.conf` (`power=1`, `discoverable=1`, `pairing=code`, `name=...`) and `devices.tsv` (address, class of device, name; at most 32 entries).

## Pairing protection (`pairing code`, the default)

- We are **DisplayYesNo** and ask for MITM protection, and auto-accept is off. A phone or computer gets **numeric comparison**: both screens show the same 6-digit code, and the pairing completes only after **Pair** is chosen on the TV (`pair-accept`).
- A peer without a display (just works) still needs the TV-side **Pair** ("confirm" prompt, which starts on "Don't Pair").
- A peer with only a keyboard gets the **passkey** shown on the TV, to type on the peer.
- **Legacy PIN** peers (pre-2.1): a random 4-digit PIN is shown on the TV and has to be typed on the peer. The old fixed `0000` applies only in `pairing auto`.
- A request nobody answers is rejected after 28 s, so with no UI running nothing can pair. Bonded devices reconnect without a prompt.
- A passkey request towards us (we would have to type the peer's code) is refused: the remote has no digits.
- `pairing auto` restores the old behaviour (NoInputNoOutput, just works, auto-accept). The UI asks for confirmation before switching to it.

Whoever can write the FIFO (mode 0666) can also send `pair-accept`. Only local processes can, so this is accepted.

## Scanning while audio plays (measured 2026-12-21)

The Mac streamed a 150 s test signal to the TV while the UI asked for a scan.

| Condition | Underruns | Longest gap between media packets |
|---|---|---|
| Scan running (old behaviour) | ~11 per 100 packets (every ~2.3 s): constant dropouts | 0.75–1.3 s |
| No scan | 0 in ~1300 packets | ≤ 177 ms |
| Scan requested, paused while streaming, adaptive cushion | 5 in 90 s | 270–670 ms, a few times (source side) |
| After a cold boot, no scan | 0 in 1929 packets | 124 ms |

An inquiry round (6 × 1.28 s) and name requests (paging) take the radio. Each blocks packets for up to ~1 s, and the jitter buffer was 150 ms. Changes:

- **The scan pauses while an A2DP stream plays** (`device_ctl_streaming()` from `a2dp.c`: started / suspended, stopped, released). A running inquiry is cancelled, and no inquiry or name request to a found device starts. The lease keeps running, and the scan resumes when the stream stops. `bluetooth.json` has `"scan_paused": true`; the UI shows "Paused" under Other Devices.
- **Adaptive cushion** in `audio_out.c`: starts at 150 ms. Each underrun adds 50 ms, up to 350 ms, and it resets per stream. The drift cut now triggers at cushion + 350 ms, not at a fixed 500 ms: with a 350 ms cushion, the fixed 500 ms ceiling made two ~250 ms skips.
- Every media report now prints the longest packet gap (`max gap N ms`) and the cushion.

## Findings (2026-12-21)

- **Inquiry and paging do not mix.** A connect or pair command ends the scan at once: `gap_inquiry_stop()` (HCI Inquiry Cancel, BTstack reports INQUIRY_COMPLETE), and a pending remote-name request is cancelled with HCI Remote Name Request Cancel. BTstack has no API for that, so `hci_send_cmd` is used directly. The cancelled name is asked again later. The operation starts as soon as the controller reports the cancel, without waiting for the round to end. No new inquiry or name request starts while an operation is pending.
- **First page to an idle Mac fails with 0x08** (connection timeout, not 0x04 page timeout) about half the time; an immediate second try works. Same signature as the unexplained 0x08 link loss in HANDOFF section 6. Mitigation: one automatic retry after 1.5 s. Root cause open [inference: role switch or Wi-Fi/BT coexistence during link setup].
- Devices we connect out to were never named (no CONNECTION_REQUEST, so no `known` entry). Fixed: every completed ACL creates an entry, and the name request follows. The Mac now shows under its own name.
- bt.sh's undefined-symbol guard had never run: bash 3.2 split `{AudioToolbox,CoreFoundation}` inside `<( )` inside `$( )`, `comm` printed its usage and the check passed. Fixed; `strchr`/`strrchr`/`strcspn` allow-listed (libSystem, missing from the patched stubs).

## Test without a UI

```sh
A='sh tools/atv.sh 192.168.1.67'
$A 'echo "scan start" > /var/mobile/bt/btsink.cmd; sleep 15; cat /var/mobile/bt/bluetooth.json'
$A 'echo "connect 88:66:5A:0A:DE:4C" > /var/mobile/bt/btsink.cmd'
$A 'echo "pair-accept" > /var/mobile/bt/btsink.cmd'      # answers whatever prompt is pending
```

Back to the index: [`HANDOFF.md`](../../HANDOFF.md).
