/*
 * tone.c: S7a audio-out feasibility test. No Bluetooth involved.
 *
 *   tone [seconds] [hz]            env TONE_SESSION=0 skips the (deprecated) C AudioSession setup,
 *                                  TONE_RATE (default 44100)
 *
 * Plays a sine through an AudioQueue (16-bit stereo, the same format the A2DP sink will feed).
 * Prints every OSStatus and the current audio route so we learn whether a root process
 * started over ssh can reach HDMI/optical at all.
 */
#include <AudioToolbox/AudioToolbox.h>
#include <CoreFoundation/CoreFoundation.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define NBUF 3
#define FRAMES_PER_BUF 2048

static double phase, phase_inc;
static unsigned buffers_played;

static void fill(AudioQueueRef q, AudioQueueBufferRef b)
{
    int16_t * s = (int16_t *) b->mAudioData;
    for (int i = 0; i < FRAMES_PER_BUF; i++) {
        int16_t v = (int16_t) (sin(phase) * 8000.0);   // about -12 dBFS
        s[2 * i] = s[2 * i + 1] = v;
        phase += phase_inc;
        if (phase > 2 * M_PI) phase -= 2 * M_PI;
    }
    b->mAudioDataByteSize = FRAMES_PER_BUF * 4;
    OSStatus st = AudioQueueEnqueueBuffer(q, b, 0, NULL);
    if (st) printf("enqueue: %d\n", (int) st);
    buffers_played++;
}

static void out_cb(void * user, AudioQueueRef q, AudioQueueBufferRef b)
{
    (void) user;
    fill(q, b);
}

static void print_route(void)
{
    CFDictionaryRef route = NULL;
    UInt32 sz = sizeof(route);
    OSStatus st = AudioSessionGetProperty(kAudioSessionProperty_AudioRouteDescription, &sz, &route);
    printf("route description: status %d\n", (int) st);
    if (!st && route) { CFShow(route); CFRelease(route); }
    CFStringRef r = NULL;
    sz = sizeof(r);
    st = AudioSessionGetProperty(kAudioSessionProperty_AudioRoute, &sz, &r);
    if (!st && r) { printf("route: "); CFShow(r); CFRelease(r); }
}

int main(int argc, char ** argv)
{
    int secs = argc > 1 ? atoi(argv[1]) : 5;
    double hz = argc > 2 ? atof(argv[2]) : 440.0;
    const char * e = getenv("TONE_RATE");
    double rate = e ? atof(e) : 44100.0;
    int use_session = !(getenv("TONE_SESSION") && atoi(getenv("TONE_SESSION")) == 0);
    setvbuf(stdout, NULL, _IONBF, 0);
    phase_inc = 2 * M_PI * hz / rate;
    printf("tone: %d s, %.0f Hz, rate %.0f, session %d\n", secs, hz, rate, use_session);

    if (use_session) {
        OSStatus st = AudioSessionInitialize(NULL, NULL, NULL, NULL);
        printf("AudioSessionInitialize: %d\n", (int) st);
        UInt32 cat = kAudioSessionCategory_MediaPlayback;
        st = AudioSessionSetProperty(kAudioSessionProperty_AudioCategory, sizeof(cat), &cat);
        printf("set category MediaPlayback: %d\n", (int) st);
        st = AudioSessionSetActive(true);
        printf("AudioSessionSetActive: %d\n", (int) st);
        Float64 hw = 0; UInt32 sz = sizeof(hw);
        st = AudioSessionGetProperty(kAudioSessionProperty_CurrentHardwareSampleRate, &sz, &hw);
        printf("hardware sample rate: %d %.0f\n", (int) st, hw);
        UInt32 ch = 0; sz = sizeof(ch);
        st = AudioSessionGetProperty(kAudioSessionProperty_CurrentHardwareOutputNumberChannels, &sz, &ch);
        printf("hardware output channels: %d %u\n", (int) st, (unsigned) ch);
        print_route();
    }

    AudioStreamBasicDescription f = {0};
    f.mSampleRate = rate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    f.mChannelsPerFrame = 2;
    f.mBitsPerChannel = 16;
    f.mBytesPerFrame = 4;
    f.mFramesPerPacket = 1;
    f.mBytesPerPacket = 4;

    AudioQueueRef q;
    // NULL run loop: callbacks come on an AudioQueue-internal thread, main just sleeps
    OSStatus st = AudioQueueNewOutput(&f, out_cb, NULL, NULL, NULL, 0, &q);
    printf("AudioQueueNewOutput: %d\n", (int) st);
    if (st) return 2;
    for (int i = 0; i < NBUF; i++) {
        AudioQueueBufferRef b;
        st = AudioQueueAllocateBuffer(q, FRAMES_PER_BUF * 4, &b);
        if (st) { printf("alloc: %d\n", (int) st); return 3; }
        fill(q, b);
    }
    AudioQueueSetParameter(q, kAudioQueueParam_Volume, 1.0);
    st = AudioQueueStart(q, NULL);
    printf("AudioQueueStart: %d\n", (int) st);
    if (st) return 4;
    for (int i = 0; i < secs; i++) {
        sleep(1);
        AudioTimeStamp ts; Boolean disc = 0;
        OSStatus tst = AudioQueueGetCurrentTime(q, NULL, &ts, &disc);
        printf("t=%ds buffers=%u queue sampleTime=%.0f (status %d)\n", i + 1, buffers_played,
               tst ? -1.0 : ts.mSampleTime, (int) tst);
    }
    AudioQueueStop(q, true);
    AudioQueueDispose(q, true);
    if (use_session) { print_route(); AudioSessionSetActive(false); }
    printf("done\n");
    return 0;
}
