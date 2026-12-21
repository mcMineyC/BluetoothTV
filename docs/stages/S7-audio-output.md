# S7. Audio output through CoreAudio (S7a DEVICE-OK, S7b DEVICE-OK, tuning open)

This was the biggest unknown in the project ("can still kill the project"). It is solved: a root process started over ssh can play audio, and the user heard A2DP music from the TV on 2026-12-21.

## S7a. Tone test (`tools/tone.c`, `bash bt.sh tone`)

Result, `out/recon/50-tone.txt`:
- C AudioSession API (deprecated but present on iOS 8): `AudioSessionInitialize` 0, category `kAudioSessionCategory_MediaPlayback` 0, `AudioSessionSetActive(true)` 0.
- Hardware sample rate 48000, 2 output channels. Route `S/PDIF` (port type `S/PDIF`, channels "S/PDIF 1/2"). On this box HDMI audio and optical both show up as S/PDIF [inference].
- `AudioQueueNewOutput` with a NULL run loop (callbacks on an AudioQueue-internal thread) works. 229037 samples consumed in 5 s at 44100 Hz: real time, so the queue is really draining into hardware.
- `mediaserverd` was running (pid 67). No entitlements and no `launchd` job were needed for this. Not tested: running with `mediaserverd` down, or from a launchd job (S8 needs this).
- After the queue stopped, three `enqueue: -66632` lines (`kAudioQueueErr_EnqueueDuringReset`). Harmless, from callbacks racing the stop.

## S7b. A2DP PCM to an AudioQueue (`btsink/audio_out.c`)

- One AudioQueue, 16-bit interleaved stereo at the SBC rate (44.1 kHz from the Mac; the queue resamples to the 48 kHz hardware). Mono input is duplicated to both channels. 3 buffers x 1024 frames.
- Ring buffer (2 s, mutex) between the BTstack run loop (writer) and the AudioQueue thread (reader).
- Start: the queue starts once 150 ms is buffered (`PRIME_MS`).
- Underrun: play silence and **re-prime** (do not consume again until 150 ms is buffered). Added after run 6, where trickle playback after an underrun sat at 46 ms and kept underrunning.
- Drift: when the buffer passes 500 ms (`HIGH_MS`), cut back to 150 ms (`TARGET_MS`) at once. Crude: an audible skip. No resampling yet.
- Overrun of the ring: drop the oldest frames.
- AVDTP suspend/stop/release: `AudioQueueStop(immediate)`, flush.
- Volume: AVRCP absolute volume 0..127 maps to `kAudioQueueParam_Volume = (v/127)^2`. Default 100/127.

Run 6 (Spotify on the Mac): 0 underruns over the first ~87 s, 185 to 208 ms buffered. After a pause/resume: 3 then 8 underruns, one drift cut of 15529 frames, buffer down to 46 ms. Re-prime is built and running but **not yet measured on a long session**.

## Known issues and next steps

1. **Route said `broadcast` in the btsink runs**, `S/PDIF` in the tone test. The user still heard audio from the TV, so `broadcast` is probably just the route name before playback starts [inference]. Log the route again after the queue starts to be sure.
2. Soak test: an hour of music, count underruns and drift cuts. If drift cuts are frequent, add proper rate matching (BTstack has `btstack_resample.c` and `btstack_sample_rate_compensation.c`, used by `a2dp_sink_demo.c`) instead of the cut.
3. Latency is about 150 to 250 ms plus the source's own buffering. Fine for music, not for video lip-sync.
4. Interaction with AirPlay and the Apple TV UI sounds (both use `mediaserverd`): not tested. What happens if someone AirPlays while BT is playing?
5. Wi-Fi/BT coexistence: the box streamed over Wi-Fi (ssh) during the test without obvious problems. Not measured.

Back to the index: [`HANDOFF.md`](../../HANDOFF.md).
