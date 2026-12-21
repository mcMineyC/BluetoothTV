# S5. A2DP sink: signalling, media, SBC decode (DEVICE-OK)

| Part | Status | Evidence |
|---|---|---|
| S5a signalling: SDP record, AVDTP discover/capabilities/set-config/open, SBC 44.1 kHz joint stereo 16x8 loudness bitpool 2..53, media channel | DEVICE-OK | `out/recon/40-btsink.txt` |
| S5a media: `STREAM STARTED`, 965-byte packets arrive | DEVICE-OK | `out/recon/40-btsink.txt` (315 packets), run 6 (3783 packets) |
| S5b SBC decode to PCM | DEVICE-OK | run 6: PCM frames = 1024 x packets, peaks up to 6946/32767 on music; the user heard it through S7b |
| S5b WAV dump (`BTSINK_WAV`) | DEVICE-OK | 2026-12-21: 440 Hz left / 1 kHz right from the Mac: channels correct, no gaps in 15 s, SNR 66 dB |

## How it works (`btsink/a2dp.c`)

- SDP A2DP-sink record (speaker feature bit), one SBC stream endpoint offering all rates/modes, bitpool 2..53. BTstack's `a2dp_sink` answers AVDTP.
- Media packet layout: 12-byte RTP header (+4 per CSRC), 1-byte SBC payload header (frame count; fragmented SBC is bit 7 and is not handled, nor RTP extensions), then SBC frames.
- Decoder: BTstack's bluedroid SBC decoder (`btstack_sbc_decoder_bluedroid_init_instance`, `decode_signed_16`), reset on every `STREAM STARTED`. Its PCM callback feeds `audio_out_write()` (S7b) and, with `BTSINK_WAV=<path>`, `wav_util` (one file per run, closed on stream release or exit).
- Log lines: `[a2dp] media: N packets, B bytes, F PCM frames, peak P/32767` every 100 packets; `[audio] buffered ...` every 1000.
- Each 965-byte packet carries 1024 PCM frames (8 SBC frames x 128), about 23 ms at 44.1 kHz.

## Sources (`btsink/sources.txt`)

`btstack_sbc_bluedroid.c` contains both the encoder and the decoder instance, so the **bluedroid encoder sources must link too**, even though we never encode. `btstack_sbc_decoder_bluedroid.c`, `btstack_sbc_plc.c`, `3rd-party/bluedroid/decoder/srce/*.c`, `3rd-party/bluedroid/encoder/srce/*.c`, `platform/posix/wav_util.c`. Include paths for both `3rd-party/bluedroid/*/include` are in `btsink-build`.

## Open items

- Compare a `BTSINK_WAV` capture with the source file on a PC (bit-exactness is not expected, SBC is lossy; listen and check the length and the level).
- Only SBC is offered. AAC would help quality with Apple sources; BTstack has no AAC decoder, and iOS 8 AudioToolbox may decode AAC (`AudioConverter`). Not explored.
- 48 kHz SBC config never seen (the Mac picks 44.1 kHz). `audio_out_start` recreates the queue on a rate change; untested.
- Phone as source (iPhone/Android) not yet tested. Every run so far used the Mac `88:66:5A:0A:DE:4C`.

Back to the index: [`HANDOFF.md`](../../HANDOFF.md).
