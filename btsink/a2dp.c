/*
 * a2dp.c: A2DP sink front end for btsink (stage S5a).
 *
 * Publishes the SDP records a phone/computer looks for (A2DP sink), accepts AVDTP signalling and a
 * stream with SBC, and for now only COUNTS the media packets. SBC decode to PCM/WAV is S5b, audio out is S7.
 *
 * This is also the likely cure for hosts that connect and then hang up without pairing: with no SDP
 * service and no AVDTP PSM they find nothing to use and drop the link (seen with a Mac, run 3).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "btstack_config.h"

#include "bluetooth.h"
#include "btstack_defines.h"
#include "btstack_event.h"
#include "btstack_run_loop.h"
#include "btstack_util.h"
#include "classic/a2dp_sink.h"
#include "classic/avdtp.h"
#include "classic/btstack_sbc.h"
#include "classic/btstack_sbc_bluedroid.h"
#include "wav_util.h"
#include "audio_out.h"
#include "media_ctl.h"
#include "device_ctl.h"
#include "classic/sdp_server.h"
#include "classic/sdp_util.h"
#include "gap.h"
#include "hci.h"
#include "l2cap.h"

#include "a2dp.h"

// SBC capabilities we offer: all sampling rates, all channel modes, all block lengths/subbands/allocation,
// bitpool 2..53 (the BTstack demo values). Byte layout per A2DP spec 4.3.2.
static uint8_t sbc_capabilities[] = { 0xFF, 0xFF, 2, 53 };
static uint8_t sbc_configuration[4];
static uint8_t sdp_record[150];

static uint32_t media_packets;
static uint32_t media_bytes;
static uint32_t media_last_report;
static uint16_t sbc_sample_rate;

// S5b: SBC -> PCM. BTSINK_WAV=<path> also writes the PCM to a WAV file (one file per run).
static btstack_sbc_decoder_bluedroid_t sbc_decoder_context;
static const btstack_sbc_decoder_t * sbc_decoder;
static const char * wav_path;
static int wav_open, wav_rate, wav_channels;
static int pcm_peak;               // largest |sample| since the last report
static uint32_t pcm_frames;        // sample frames since stream start

static void wav_finish(void)
{
    if (wav_open != 1) return;
    wav_writer_close();
    wav_open = 2;                  // closed for good, do not overwrite
    printf("[a2dp] wrote %s\n", wav_path);
}

static void pcm_handler(int16_t * data, int num_frames, int num_channels, int sample_rate, void * context)
{
    (void) context;
    for (int i = 0; i < num_frames * num_channels; i++) {
        int v = abs(data[i]);
        if (v > pcm_peak) pcm_peak = v;
    }
    pcm_frames += (uint32_t) num_frames;
    audio_out_write(data, num_frames, num_channels);
    if (!wav_path) return;
    if (wav_open == 0) {
        if (wav_writer_open(wav_path, num_channels, sample_rate) != 0) {
            printf("[a2dp] cannot open %s\n", wav_path);
            wav_path = NULL;
            return;
        }
        wav_open = 1;
        wav_rate = sample_rate;
        wav_channels = num_channels;
    }
    if (wav_open == 1 && sample_rate == wav_rate && num_channels == wav_channels)
        wav_writer_write_int16(num_frames * num_channels, data);
}

static void decoder_reset(void)
{
    sbc_decoder->configure(&sbc_decoder_context, SBC_MODE_STANDARD, &pcm_handler, NULL);
}

static const char * channel_mode_str(uint8_t m)
{
    switch (m) {
    case AVDTP_CHANNEL_MODE_MONO:         return "mono";
    case AVDTP_CHANNEL_MODE_DUAL_CHANNEL: return "dual";
    case AVDTP_CHANNEL_MODE_STEREO:       return "stereo";
    case AVDTP_CHANNEL_MODE_JOINT_STEREO: return "joint-stereo";
    default:                              return "?";
    }
}

static void a2dp_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t * packet, uint16_t size)
{
    (void) channel;
    (void) size;
    if (packet_type != HCI_EVENT_PACKET) return;
    if (hci_event_packet_get_type(packet) != HCI_EVENT_A2DP_META) return;

    switch (packet[2]) {
    case A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED: {
        bd_addr_t addr;
        a2dp_subevent_signaling_connection_established_get_bd_addr(packet, addr);
        printf("[a2dp] signalling connection %s status=0x%02x cid=0x%04x\n", bd_addr_to_str(addr),
               a2dp_subevent_signaling_connection_established_get_status(packet),
               a2dp_subevent_signaling_connection_established_get_a2dp_cid(packet));
        if (a2dp_subevent_signaling_connection_established_get_status(packet) == 0) media_ctl_a2dp_connected(addr);
        device_ctl_a2dp_signalling(addr, a2dp_subevent_signaling_connection_established_get_status(packet));
        break;
    }
    case A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED:
        printf("[a2dp] signalling released cid=0x%04x\n", a2dp_subevent_signaling_connection_released_get_a2dp_cid(packet));
        break;
    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION:
        sbc_sample_rate = a2dp_subevent_signaling_media_codec_sbc_configuration_get_sampling_frequency(packet);
        printf("[a2dp] SBC config: %u Hz, %u ch (%s), blocks=%u subbands=%u alloc=%u bitpool=%u..%u reconfigure=%u\n", sbc_sample_rate,
               a2dp_subevent_signaling_media_codec_sbc_configuration_get_num_channels(packet),
               channel_mode_str(a2dp_subevent_signaling_media_codec_sbc_configuration_get_channel_mode(packet)),
               a2dp_subevent_signaling_media_codec_sbc_configuration_get_block_length(packet),
               a2dp_subevent_signaling_media_codec_sbc_configuration_get_subbands(packet),
               a2dp_subevent_signaling_media_codec_sbc_configuration_get_allocation_method(packet),
               a2dp_subevent_signaling_media_codec_sbc_configuration_get_min_bitpool_value(packet),
               a2dp_subevent_signaling_media_codec_sbc_configuration_get_max_bitpool_value(packet),
               a2dp_subevent_signaling_media_codec_sbc_configuration_get_reconfigure(packet));
        break;
    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_OTHER_CONFIGURATION:
        printf("[a2dp] peer configured a non-SBC codec (we only offer SBC)\n");
        break;
    case A2DP_SUBEVENT_STREAM_ESTABLISHED:
        printf("[a2dp] stream established status=0x%02x\n", a2dp_subevent_stream_established_get_status(packet));
        break;
    case A2DP_SUBEVENT_START_STREAM_REQUESTED:
        printf("[a2dp] peer requests start\n");
        break;
    case A2DP_SUBEVENT_STREAM_STARTED:
        media_packets = media_bytes = media_last_report = 0;
        pcm_frames = 0;
        pcm_peak = 0;
        decoder_reset();
        audio_out_start(sbc_sample_rate ? sbc_sample_rate : 44100);
        printf("[a2dp] STREAM STARTED\n");
        device_ctl_streaming(1);
        break;
    case A2DP_SUBEVENT_STREAM_SUSPENDED:
        printf("[a2dp] stream suspended after %u packets / %u bytes\n", (unsigned) media_packets, (unsigned) media_bytes);
        audio_out_report();
        audio_out_stop();
        device_ctl_streaming(0);
        break;
    case A2DP_SUBEVENT_STREAM_STOPPED:
        printf("[a2dp] stream stopped after %u packets / %u bytes\n", (unsigned) media_packets, (unsigned) media_bytes);
        audio_out_stop();
        device_ctl_streaming(0);
        break;
    case A2DP_SUBEVENT_STREAM_RELEASED:
        printf("[a2dp] stream released\n");
        audio_out_stop();
        device_ctl_streaming(0);
        wav_finish();
        break;
    default:
        break;
    }
}

// raw AVDTP media packet: 12-byte RTP header, 1-byte SBC payload header (frame count), SBC frames
static void a2dp_media_handler(uint8_t seid, uint8_t * packet, uint16_t size)
{
    (void) seid;
    media_packets++;
    media_bytes += size;
    // longest gap between two media packets since the last report: shows radio stalls (inquiry, paging)
    static uint32_t last_ms, max_gap_ms;
    uint32_t t = btstack_run_loop_get_time_ms();
    if (last_ms && t - last_ms > max_gap_ms) max_gap_ms = t - last_ms;
    last_ms = t;

    // RTP header (12 bytes + 4 per CSRC), then SBC payload header, then SBC frames
    if (size < 13) return;
    uint16_t pos = 12 + 4 * (packet[0] & 0x0f);
    if (pos >= size || (packet[0] & 0x10) || (packet[pos] & 0x80)) return; // RTP extension / fragmented SBC: not handled
    pos++;
    sbc_decoder->decode_signed_16(&sbc_decoder_context, 0, packet + pos, size - pos);

    if (media_packets - media_last_report >= 100) {
        media_last_report = media_packets;
        printf("[a2dp] media: %u packets, %u bytes, %u PCM frames, peak %d/32767, max gap %u ms\n", (unsigned) media_packets,
               (unsigned) media_bytes, (unsigned) pcm_frames, pcm_peak, (unsigned) max_gap_ms);
        pcm_peak = 0;
        max_gap_ms = 0;
        audio_out_report();
    }
}

void a2dp_setup(void)
{
    audio_out_init();
    sbc_decoder = btstack_sbc_decoder_bluedroid_init_instance(&sbc_decoder_context);
    decoder_reset();
    const char * e = getenv("BTSINK_WAV");
    if (e && *e) {
        wav_path = e;
        atexit(&wav_finish);
    }

    sdp_init();
    a2dp_sink_init();
    a2dp_sink_register_packet_handler(&a2dp_packet_handler);
    a2dp_sink_register_media_handler(&a2dp_media_handler);

    avdtp_stream_endpoint_t * sep = a2dp_sink_create_stream_endpoint(AVDTP_AUDIO, AVDTP_CODEC_SBC, sbc_capabilities, sizeof sbc_capabilities,
                                                                     sbc_configuration, sizeof sbc_configuration);
    if (!sep) printf("[a2dp] FAILED to create stream endpoint\n");

    memset(sdp_record, 0, sizeof sdp_record);
    a2dp_sink_create_sdp_record(sdp_record, sdp_create_service_record_handle(), AVDTP_SINK_FEATURE_MASK_SPEAKER, NULL, NULL);
    sdp_register_service(sdp_record);

    // allow sniff and role switch, as the BTstack demo does (a phone may want to become master)
    gap_set_default_link_policy_settings(LM_LINK_POLICY_ENABLE_ROLE_SWITCH | LM_LINK_POLICY_ENABLE_SNIFF_MODE);
    gap_set_allow_role_switch(true);
    printf("[a2dp] SDP A2DP sink record + AVDTP/SBC endpoint registered\n");
}
