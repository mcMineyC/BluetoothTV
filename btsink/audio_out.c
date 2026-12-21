/*
 * audio_out.c: S7b, PCM from the SBC decoder into an AudioQueue.
 *
 * Proven path (S7a, tools/tone.c): a root process started over ssh may init the C AudioSession with category
 * MediaPlayback and play through an AudioQueue with a NULL run loop; the route reported is "S/PDIF" (HDMI/optical),
 * hardware 48 kHz 2 ch. The AudioQueue resamples 44.1 kHz itself.
 *
 * Clock drift: the source's clock (it paces the A2DP packets) and the DAC's clock differ slightly, so the ring
 * fill level wanders. Crude control: underrun plays silence and re-primes; above cushion + HIGH_ABOVE_MS we drop down to the cushion
 * (prime_ms: 150 ms, +50 ms per underrun up to 350 ms, reset per stream).
 * Each correction is counted and printed by audio_out_report(). No resampling.
 */
#include <AudioToolbox/AudioToolbox.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_out.h"

#define NBUF            3
#define FRAMES_PER_BUF  1024        // ~23 ms at 44.1 kHz
#define RING_SECONDS    2
#define PRIME_MS        150         // start the queue once this much audio is buffered (initial value)
#define PRIME_STEP_MS   50          // each underrun raises the cushion by this much ...
#define PRIME_MAX_MS    350         // ... up to here. Gaps of ~210 ms between packets were measured even with no scan.
#define HIGH_ABOVE_MS   350         // drift cut when the buffer is this far above the cushion (was a fixed 500 ms)

static AudioQueueRef queue;
static AudioQueueBufferRef bufs[NBUF];
static uint32_t rate;
static int queue_running;
static float volume = 0.8f;

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static int16_t * ring;              // interleaved stereo
static uint32_t ring_frames, rd, fill;
static uint32_t underruns, drops, dropped_frames;
static int starving;                // callback ran dry since the last write
static uint32_t prime_ms = PRIME_MS; // current cushion: start/re-prime level and drift-cut target; reset per stream
static int session_ok;              // AudioSession initialised and active (may fail at boot, retried per stream)

static uint32_t ms_to_frames(uint32_t ms) { return (uint32_t) ((uint64_t) rate * ms / 1000); }

// caller holds mu
static void ring_take(int16_t * dst, uint32_t n)
{
    while (n) {
        uint32_t chunk = ring_frames - rd;
        if (chunk > n) chunk = n;
        if (dst) { memcpy(dst, ring + 2 * rd, chunk * 4); dst += 2 * chunk; }
        rd = (rd + chunk) % ring_frames;
        fill -= chunk;
        n -= chunk;
    }
}

static void callback(void * user, AudioQueueRef q, AudioQueueBufferRef b)
{
    (void) user;
    int16_t * dst = (int16_t *) b->mAudioData;
    pthread_mutex_lock(&mu);
    // after an underrun play silence until prime_ms is buffered again (audio_out_write clears starving),
    // instead of trickling out each packet as it lands: that rebuilds the jitter cushion
    uint32_t n = 0;
    if (!starving) {
        n = fill < FRAMES_PER_BUF ? fill : FRAMES_PER_BUF;
        ring_take(dst, n);
        if (n < FRAMES_PER_BUF && queue_running) {
            underruns++;
            starving = 1;
            if (prime_ms < PRIME_MAX_MS) prime_ms += PRIME_STEP_MS;   // jittery link: keep more in hand
        }
    }
    pthread_mutex_unlock(&mu);
    if (n < FRAMES_PER_BUF) memset(dst + 2 * n, 0, (FRAMES_PER_BUF - n) * 4);
    b->mAudioDataByteSize = FRAMES_PER_BUF * 4;
    AudioQueueEnqueueBuffer(q, b, 0, NULL);
}

static void dispose_queue(void)
{
    if (!queue) return;
    AudioQueueStop(queue, true);
    AudioQueueDispose(queue, true);
    queue = NULL;
    queue_running = 0;
}

static int create_queue(uint32_t sample_rate)
{
    AudioStreamBasicDescription f;
    memset(&f, 0, sizeof f);
    f.mSampleRate = sample_rate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    f.mChannelsPerFrame = 2;
    f.mBitsPerChannel = 16;
    f.mBytesPerFrame = 4;
    f.mFramesPerPacket = 1;
    f.mBytesPerPacket = 4;
    OSStatus st = AudioQueueNewOutput(&f, callback, NULL, NULL, NULL, 0, &queue);
    if (st) { printf("[audio] AudioQueueNewOutput failed: %d\n", (int) st); queue = NULL; return -1; }
    for (int i = 0; i < NBUF; i++) {
        st = AudioQueueAllocateBuffer(queue, FRAMES_PER_BUF * 4, &bufs[i]);
        if (st) { printf("[audio] AudioQueueAllocateBuffer failed: %d\n", (int) st); dispose_queue(); return -1; }
    }
    AudioQueueSetParameter(queue, kAudioQueueParam_Volume, volume);
    rate = sample_rate;
    printf("[audio] AudioQueue ready: %u Hz stereo s16, %d x %d frames\n", (unsigned) rate, NBUF, FRAMES_PER_BUF);
    return 0;
}

static void start_queue(void)
{
    if (!queue || queue_running) return;
    for (int i = 0; i < NBUF; i++) callback(NULL, queue, bufs[i]);   // prime (callback enqueues)
    OSStatus st = AudioQueueStart(queue, NULL);
    if (st) { printf("[audio] AudioQueueStart failed: %d\n", (int) st); return; }
    queue_running = 1;
    printf("[audio] playing\n");
}

// Started by launchd at boot (S8), btsink can come up before mediaserverd: then the session calls fail.
// audio_out_start() calls this again until it works.
static void session_setup(void)
{
    static int initialised;
    OSStatus st = initialised ? 0 : AudioSessionInitialize(NULL, NULL, NULL, NULL);
    if (st == 0 || st == kAudioSessionAlreadyInitialized) initialised = 1;
    UInt32 cat = kAudioSessionCategory_MediaPlayback;
    OSStatus st2 = AudioSessionSetProperty(kAudioSessionProperty_AudioCategory, sizeof cat, &cat);
    OSStatus st3 = AudioSessionSetActive(true);
    CFStringRef route = NULL;
    UInt32 sz = sizeof route;
    char name[64] = "?";
    if (AudioSessionGetProperty(kAudioSessionProperty_AudioRoute, &sz, &route) == 0 && route) {
        CFStringGetCString(route, name, sizeof name, kCFStringEncodingUTF8);
        CFRelease(route);
    }
    printf("[audio] session init %d, category %d, active %d, route %s\n", (int) st, (int) st2, (int) st3, name);
    session_ok = initialised && st2 == 0 && st3 == 0;
}

void audio_out_init(void)
{
    session_setup();
    ring_frames = 48000 * RING_SECONDS;
    ring = calloc(ring_frames, 4);
}

void audio_out_start(uint32_t sample_rate)
{
    audio_out_stop();
    if (!session_ok) { session_setup(); dispose_queue(); }
    if (!queue || rate != sample_rate) {
        dispose_queue();
        if (sample_rate > 48000) { printf("[audio] rate %u unsupported\n", (unsigned) sample_rate); return; }
        rate = sample_rate;
        create_queue(sample_rate);
    }
    pthread_mutex_lock(&mu);
    underruns = drops = dropped_frames = 0;
    prime_ms = PRIME_MS;
    pthread_mutex_unlock(&mu);
}

void audio_out_write(const int16_t * pcm, int frames, int channels)
{
    if (!queue || frames <= 0) return;
    pthread_mutex_lock(&mu);
    uint32_t wr = (rd + fill) % ring_frames;
    for (int i = 0; i < frames; i++) {
        if (fill == ring_frames) { ring_take(NULL, 1); drops++; dropped_frames++; }  // overrun: drop oldest
        int16_t l = pcm[i * channels], r = channels > 1 ? pcm[i * channels + 1] : l;
        ring[2 * wr] = l;
        ring[2 * wr + 1] = r;
        wr = (wr + 1) % ring_frames;
        fill++;
    }
    // drift: source runs faster than the DAC, latency creeps up. Cut back to the target.
    if (queue_running && fill > ms_to_frames(prime_ms + HIGH_ABOVE_MS)) {
        uint32_t cut = fill - ms_to_frames(prime_ms);
        ring_take(NULL, cut);
        drops++;
        dropped_frames += cut;
    }
    int ready = fill >= ms_to_frames(prime_ms);
    if (starving && ready) starving = 0;
    pthread_mutex_unlock(&mu);
    if (!queue_running && ready) start_queue();
}

void audio_out_stop(void)
{
    if (queue && queue_running) {
        AudioQueueStop(queue, true);
        printf("[audio] stopped\n");
    }
    queue_running = 0;
    pthread_mutex_lock(&mu);
    rd = fill = 0;
    starving = 0;
    pthread_mutex_unlock(&mu);
}

void audio_out_set_volume(uint8_t v)
{
    if (v > 127) v = 127;
    // square law: closer to perceived loudness than linear, 0 is silent
    float x = v / 127.0f;
    volume = x * x;
    if (queue) AudioQueueSetParameter(queue, kAudioQueueParam_Volume, volume);
    printf("[audio] volume %u/127 -> gain %.3f\n", v, volume);
}

void audio_out_report(void)
{
    pthread_mutex_lock(&mu);
    uint32_t f = fill, u = underruns, d = drops, df = dropped_frames;
    pthread_mutex_unlock(&mu);
    printf("[audio] buffered %u ms (cushion %u), underruns %u, drops %u (%u frames)%s\n", rate ? (unsigned) (f * 1000ull / rate) : 0,
           (unsigned) prime_ms, (unsigned) u, (unsigned) d, (unsigned) df, queue_running ? "" : ", not playing");
}
