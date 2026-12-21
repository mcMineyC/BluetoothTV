#ifndef BTSINK_AUDIO_OUT_H
#define BTSINK_AUDIO_OUT_H

#include <stdint.h>

// S7b: decoded A2DP PCM -> AudioQueue -> the box's current route (S/PDIF = HDMI/optical, see out/recon/50-tone.txt).
// All calls come from the BTstack run loop thread. The AudioQueue callback runs on an AudioQueue-internal thread;
// a mutex-protected ring buffer sits between them. Underrun plays silence, overrun drops the oldest audio.

void audio_out_init(void);                                    // audio session (MediaPlayback), once
void audio_out_start(uint32_t sample_rate);                   // new stream: flush, (re)create the queue if the rate changed
void audio_out_write(const int16_t * pcm, int frames, int channels); // 1 or 2 channels in, always stereo out
void audio_out_stop(void);                                    // stop at once and flush (AVDTP suspend/close)
void audio_out_set_volume(uint8_t avrcp_volume);              // AVRCP absolute volume 0..127
void audio_out_report(void);                                  // one log line: fill, underruns, drops

#endif
