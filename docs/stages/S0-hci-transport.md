# S0. HCI transport to the BCM4334 (DEVICE-OK)

Exit criterion met: 6/6 read-only HCI commands answered from our own process (`bash bt.sh link`, `out/recon/34-link.txt`).

## The bring-up recipe (traced from BlueTool, `out/recon/33-trace.txt`)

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

## What the controller told us (`out/recon/34-link.txt`)

- Termios: 9600 at connect. After our set, `cflag` reads back `0x30300` (CS8 + RTS/CTS), not the `0x38b00` we wrote. The driver does not echo CREAD/CLOCAL. Cosmetic: commands work. Baud reads back as 3,000,000.
- Version: HCI 4.1, LMP 4.1, Broadcom, revision 0x0959, LMP subversion 0x410D.
- Buffers: ACL 1021 bytes x 8 packets, SCO 192 bytes x 1 packet.
- **The controller still had its name "Apple TV" set.** BTServer's init state persists in controller RAM, so assume the controller is not clean. A new stack should start with `HCI_Reset`. [inference]
- LMP features page 0 = `bf fe cf fe db ff 7b 87`. My decode, **from memory of the Core spec and not re-checked against it**: BR/EDR supported, 3- and 5-slot packets, EDR ACL 2 and 3 Mb/s (including 3- and 5-slot EDR), role switch, sniff and sniff subrating, AFH, Secure Simple Pairing, extended inquiry response, non-flushable packet boundary flag, LE supported with simultaneous LE and BR/EDR. Hold mode and park state: not supported (irrelevant for A2DP).
- Supported-commands bitmap (64 bytes) is in the log. **Not decoded.**
- Net: nothing seen at the controller level blocks A2DP sink.

Back to the index: [`HANDOFF.md`](../../HANDOFF.md).
