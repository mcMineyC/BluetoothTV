/*
 * media_ctl.c: S6, AVRCP controller + target for the A2DP sink, and the metadata/command channel for a UI.
 *
 * Controller (Category 1): we send play/pause/next/prev to the phone and read now-playing metadata
 * (GetElementAttributes), play status (length/position/state) and register for track/status/position notifications.
 * Target (Category 2): the phone sets our absolute volume; we map it onto the AudioQueue gain.
 *
 * State for a UI: <dir>/nowplaying.json (atomic rewrite). Commands: <dir>/btsink.cmd (FIFO, line based).
 * The app uses <dir>/btsink.sock instead: state pushed on change, commands back (state_sock.h).
 * Example:  echo toggle > /var/mobile/bt/btsink.cmd ;  cat /var/mobile/bt/nowplaying.json
 *
 * Cover art comes over a second connection (cover_art.c); this file passes it the image handle of each track.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "btstack_config.h"
#include "bluetooth.h"
#include "btstack_defines.h"
#include "btstack_event.h"
#include "btstack_run_loop.h"
#include "hci.h"
#include "btstack_util.h"
#include "classic/avrcp.h"
#include "classic/avrcp_controller.h"
#include "classic/avrcp_target.h"
#include "classic/sdp_server.h"
#include "classic/sdp_util.h"

#include "audio_out.h"
#include "cover_art.h"
#include "media_ctl.h"
#include "device_ctl.h"
#include "state_sock.h"

static uint8_t sdp_controller_record[200];
static uint8_t sdp_target_record[200];
static btstack_packet_callback_registration_t hci_cb;

static uint16_t avrcp_cid;
static bd_addr_t peer_addr;
static int peer_known;
static uint32_t supported_events;
static btstack_timer_source_t connect_timer, poll_timer, info_timer, info_done_timer;
static int info_with_art;           // the last metadata request asked for the cover art handle
static char art_handle[8];          // from its answer, "" if there was none

static char state_path[256], cmd_path[256];
static btstack_data_source_t cmd_ds;
static int cmd_fd = -1, cmd_keep_fd = -1;
static char cmd_line[160];
static int cmd_len;

// now-playing state
static struct {
    int connected;
    char device[18];
    char status[16];            // playing / paused / stopped / fwd_seek / rev_seek / error / unknown
    char title[256], artist[256], album[256], genre[128];
    int track, total_tracks;
    uint32_t length_ms, position_ms;
    double position_at;         // unix time at which position_ms was true
    int volume;                 // AVRCP 0..127
} np = { 0, "", "unknown", "", "", "", "", 0, 0, 0, 0, 0, 100 };

static double now_s(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

static void json_str(FILE * f, const char * k, const char * v, int comma)
{
    fprintf(f, "  \"%s\": \"", k);
    for (const unsigned char * p = (const unsigned char *) v; *p; p++) {
        if (*p == '"' || *p == '\\') fprintf(f, "\\%c", *p);
        else if (*p < 0x20) fprintf(f, "\\u%04x", *p);
        else fputc(*p, f);
    }
    fprintf(f, "\"%s\n", comma ? "," : "");
}

static void write_state(void)
{
    if (!state_path[0]) return;
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.tmp", state_path);
    FILE * f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "{\n  \"connected\": %s,\n", np.connected ? "true" : "false");
    json_str(f, "device", np.device, 1);
    json_str(f, "status", np.status, 1);
    json_str(f, "title", np.title, 1);
    json_str(f, "artist", np.artist, 1);
    json_str(f, "album", np.album, 1);
    json_str(f, "genre", np.genre, 1);
    fprintf(f, "  \"track\": %d,\n  \"total_tracks\": %d,\n", np.track, np.total_tracks);
    fprintf(f, "  \"length_ms\": %u,\n  \"position_ms\": %u,\n  \"position_at\": %.3f,\n", (unsigned) np.length_ms,
            (unsigned) np.position_ms, np.position_at);
    fprintf(f, "  \"volume\": %d,\n", np.volume);
    if (cover_art_path()) json_str(f, "artwork", cover_art_path(), 1);
    else fprintf(f, "  \"artwork\": null,\n");
    fprintf(f, "  \"updated_at\": %.3f\n}\n", now_s());
    fclose(f);
    rename(tmp, state_path);
    state_sock_publish_file("nowplaying", state_path);
}

static void clear_track(void)
{
    np.title[0] = np.artist[0] = np.album[0] = np.genre[0] = 0;
    np.track = np.total_tracks = 0;
    np.length_ms = np.position_ms = 0;
}

static void set_status(uint8_t s)
{
    const char * n;
    switch (s) {
    case AVRCP_PLAYBACK_STATUS_STOPPED: n = "stopped"; break;
    case AVRCP_PLAYBACK_STATUS_PLAYING: n = "playing"; break;
    case AVRCP_PLAYBACK_STATUS_PAUSED: n = "paused"; break;
    case AVRCP_PLAYBACK_STATUS_FWD_SEEK: n = "fwd_seek"; break;
    case AVRCP_PLAYBACK_STATUS_REV_SEEK: n = "rev_seek"; break;
    case AVRCP_PLAYBACK_STATUS_ERROR: n = "error"; break;
    default: n = "unknown"; break;
    }
    strncpy(np.status, n, sizeof np.status - 1);
}

static void copy_value(char * dst, size_t cap, const uint8_t * v, uint16_t len)
{
    if (len >= cap) len = (uint16_t) (cap - 1);
    memcpy(dst, v, len);
    dst[len] = 0;
}

// GetElementAttributes with an explicit id list. The Mac ignores the "all attributes" form (count 0) that
// avrcp_controller_get_now_playing_info() sends: no response, not even a reject (log 2026-12-21).
static void request_info(void)
{
    static avrcp_media_attribute_id_t ids[] = { AVRCP_MEDIA_ATTR_TITLE, AVRCP_MEDIA_ATTR_ARTIST, AVRCP_MEDIA_ATTR_ALBUM,
        AVRCP_MEDIA_ATTR_TRACK, AVRCP_MEDIA_ATTR_TOTAL_NUM_ITEMS, AVRCP_MEDIA_ATTR_GENRE, AVRCP_MEDIA_ATTR_SONG_LENGTH_MS,
        AVRCP_MEDIA_ATTR_DEFAULT_COVER_ART };   // last: only asked for while the cover art connection is up
    btstack_run_loop_remove_timer(&info_timer);
    btstack_run_loop_remove_timer(&info_done_timer);    // a pending one would report the cleared fields of the old track
    if (!avrcp_cid) return;
    int with_art = cover_art_connected();
    uint8_t st = avrcp_controller_get_element_attributes(avrcp_cid, sizeof ids / sizeof ids[0] - (with_art ? 0 : 1), ids);
    if (st == ERROR_CODE_COMMAND_DISALLOWED) {  // BTstack runs one AVRCP command at a time (often our position poll)
        btstack_run_loop_set_timer(&info_timer, 100);
        btstack_run_loop_add_timer(&info_timer);
        return;
    }
    info_with_art = with_art;
    art_handle[0] = 0;
}

static void info_retry_handler(btstack_timer_source_t * ts)
{
    (void) ts;
    request_info();
}

// All attributes of one answer are in. BTstack never emits NOW_PLAYING_INFO_DONE for an unfragmented answer (it counts
// the attribute-count byte in list_size but not in list_offset), so this runs 200 ms after the last attribute.
static void info_done_handler(btstack_timer_source_t * ts)
{
    (void) ts;
    printf("[avrcp] now playing: \"%s\" by \"%s\" from \"%s\" (%u ms) art \"%s\"\n", np.title, np.artist, np.album,
           (unsigned) np.length_ms, art_handle);
    if (info_with_art) cover_art_set_handle(art_handle);
    write_state();
}

static void info_attribute_received(void)
{
    btstack_run_loop_remove_timer(&info_done_timer);
    btstack_run_loop_set_timer(&info_done_timer, 200);
    btstack_run_loop_add_timer(&info_done_timer);
}

// ---- position polling: GetPlayStatus every 1 s while playing (works even if the peer lacks POS_CHANGED) ----

static void poll_handler(btstack_timer_source_t * ts)
{
    if (avrcp_cid && strcmp(np.status, "playing") == 0) avrcp_controller_get_play_status(avrcp_cid);
    btstack_run_loop_set_timer(ts, 1000);
    btstack_run_loop_add_timer(ts);
}

// ---- commands (FIFO) ----

static void run_command(char * c)
{
    while (*c == ' ' || *c == '\t') c++;
    size_t n = strlen(c);
    while (n && (c[n - 1] == '\r' || c[n - 1] == ' ')) c[--n] = 0;
    if (!n) return;
    if (device_ctl_command(c)) return;   // power, discoverable, scan, pair, connect, ... (device_ctl.c)
    uint8_t st = ERROR_CODE_SUCCESS;
    if (!avrcp_cid && strcmp(c, "refresh") != 0) { printf("[ctl] '%s' ignored: no AVRCP connection\n", c); return; }
    if (!strcmp(c, "play")) st = avrcp_controller_play(avrcp_cid);
    else if (!strcmp(c, "pause")) st = avrcp_controller_pause(avrcp_cid);
    else if (!strcmp(c, "toggle"))
        st = strcmp(np.status, "playing") == 0 ? avrcp_controller_pause(avrcp_cid) : avrcp_controller_play(avrcp_cid);
    else if (!strcmp(c, "stop")) st = avrcp_controller_stop(avrcp_cid);
    else if (!strcmp(c, "next")) st = avrcp_controller_forward(avrcp_cid);
    else if (!strcmp(c, "prev")) st = avrcp_controller_backward(avrcp_cid);
    else if (!strncmp(c, "vol ", 4)) {
        int v = atoi(c + 4);
        if (v < 0) v = 0;
        if (v > 127) v = 127;
        np.volume = v;
        audio_out_set_volume((uint8_t) v);
        st = avrcp_target_volume_changed(avrcp_cid, (uint8_t) v);   // tell the phone so its slider follows
        write_state();
    } else if (!strcmp(c, "refresh")) {
        if (avrcp_cid) { request_info(); avrcp_controller_get_play_status(avrcp_cid); }
        write_state();
    } else {
        printf("[ctl] unknown command '%s'\n", c);
        return;
    }
    printf("[ctl] %s -> status 0x%02x\n", c, st);
}

static void cmd_process(btstack_data_source_t * ds, btstack_data_source_callback_type_t type)
{
    (void) type;
    char buf[128];
    ssize_t r = read(ds->source.fd, buf, sizeof buf);
    if (r <= 0) return;
    for (ssize_t i = 0; i < r; i++) {
        if (buf[i] == '\n') {
            cmd_line[cmd_len] = 0;
            run_command(cmd_line);
            cmd_len = 0;
        } else if (cmd_len < (int) sizeof cmd_line - 1) {
            cmd_line[cmd_len++] = buf[i];
        }
    }
}

static void cmd_open(const char * dir)
{
    snprintf(cmd_path, sizeof cmd_path, "%s/btsink.cmd", dir);
    unlink(cmd_path);
    if (mkfifo(cmd_path, 0666) != 0) { printf("[ctl] mkfifo %s: %s\n", cmd_path, strerror(errno)); return; }
    chmod(cmd_path, 0666);   // let a mobile-user app write commands too
    cmd_fd = open(cmd_path, O_RDONLY | O_NONBLOCK);
    cmd_keep_fd = open(cmd_path, O_WRONLY | O_NONBLOCK);   // keep a writer so select() does not spin on EOF
    if (cmd_fd < 0) { printf("[ctl] open %s: %s\n", cmd_path, strerror(errno)); return; }
    btstack_run_loop_set_data_source_fd(&cmd_ds, cmd_fd);
    btstack_run_loop_set_data_source_handler(&cmd_ds, &cmd_process);
    btstack_run_loop_enable_data_source_callbacks(&cmd_ds, DATA_SOURCE_CALLBACK_READ);
    btstack_run_loop_add_data_source(&cmd_ds);
    printf("[ctl] commands: %s, state: %s\n", cmd_path, state_path);
}

// ---- AVRCP ----

static void connect_handler(btstack_timer_source_t * ts)
{
    (void) ts;
    if (avrcp_cid || !peer_known) return;
    uint16_t cid = 0;
    uint8_t st = avrcp_connect(peer_addr, &cid);
    printf("[avrcp] we connect to %s: status 0x%02x\n", bd_addr_to_str(peer_addr), st);
}

void media_ctl_a2dp_connected(bd_addr_t addr)
{
    bd_addr_copy(peer_addr, addr);
    peer_known = 1;
    // most sources open AVRCP themselves right after A2DP; give them 2 s before we do it, to avoid a collision
    btstack_run_loop_remove_timer(&connect_timer);
    btstack_run_loop_set_timer_handler(&connect_timer, &connect_handler);
    btstack_run_loop_set_timer(&connect_timer, 2000);
    btstack_run_loop_add_timer(&connect_timer);
}

static void avrcp_handler(uint8_t packet_type, uint16_t channel, uint8_t * packet, uint16_t size)
{
    (void) channel;
    (void) size;
    if (packet_type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != HCI_EVENT_AVRCP_META) return;
    switch (packet[2]) {
    case AVRCP_SUBEVENT_CONNECTION_ESTABLISHED: {
        uint8_t st = avrcp_subevent_connection_established_get_status(packet);
        if (st != ERROR_CODE_SUCCESS) { printf("[avrcp] connection failed 0x%02x\n", st); return; }
        avrcp_cid = avrcp_subevent_connection_established_get_avrcp_cid(packet);
        bd_addr_t a;
        avrcp_subevent_connection_established_get_bd_addr(packet, a);
        printf("[avrcp] connected %s cid 0x%02x\n", bd_addr_to_str(a), avrcp_cid);
        bd_addr_copy(peer_addr, a);
        np.connected = 1;
        strncpy(np.device, bd_addr_to_str(a), sizeof np.device - 1);
        clear_track();
        avrcp_target_support_event(avrcp_cid, AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED);
        supported_events = 0;
        avrcp_controller_get_supported_events(avrcp_cid);
        write_state();
        break;
    }
    case AVRCP_SUBEVENT_CONNECTION_RELEASED:
        printf("[avrcp] released cid 0x%02x\n", avrcp_subevent_connection_released_get_avrcp_cid(packet));
        avrcp_cid = 0;
        np.connected = 0;
        strcpy(np.status, "unknown");
        clear_track();
        btstack_run_loop_remove_timer(&info_timer);
        btstack_run_loop_remove_timer(&info_done_timer);
        cover_art_avrcp_released();
        write_state();
        break;
    default:
        break;
    }
}

static void controller_handler(uint8_t packet_type, uint16_t channel, uint8_t * packet, uint16_t size)
{
    (void) channel;
    (void) size;
    if (packet_type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != HCI_EVENT_AVRCP_META) return;
    if (!avrcp_cid) return;
    int changed = 1;
    if (packet[2] >= AVRCP_SUBEVENT_NOW_PLAYING_TRACK_INFO && packet[2] <= AVRCP_SUBEVENT_NOW_PLAYING_COVER_ART_INFO)
        info_attribute_received();
    switch (packet[2]) {
    case AVRCP_SUBEVENT_GET_CAPABILITY_EVENT_ID:
        supported_events |= 1u << avrcp_subevent_get_capability_event_id_get_event_id(packet);
        changed = 0;
        break;
    case AVRCP_SUBEVENT_GET_CAPABILITY_EVENT_ID_DONE:
        printf("[avrcp] peer notifications:");
        for (int e = AVRCP_NOTIFICATION_EVENT_FIRST_INDEX; e < AVRCP_NOTIFICATION_EVENT_LAST_INDEX; e++)
            if (supported_events & (1u << e)) printf(" %s", avrcp_notification2str((avrcp_notification_event_id_t) e));
        printf("\n");
        avrcp_controller_enable_notification(avrcp_cid, AVRCP_NOTIFICATION_EVENT_PLAYBACK_STATUS_CHANGED);
        avrcp_controller_enable_notification(avrcp_cid, AVRCP_NOTIFICATION_EVENT_TRACK_CHANGED);
        avrcp_controller_enable_notification(avrcp_cid, AVRCP_NOTIFICATION_EVENT_NOW_PLAYING_CONTENT_CHANGED);
        if (supported_events & (1u << AVRCP_NOTIFICATION_EVENT_PLAYBACK_POS_CHANGED))
            avrcp_controller_enable_notification(avrcp_cid, AVRCP_NOTIFICATION_EVENT_PLAYBACK_POS_CHANGED);
        request_info();
        avrcp_controller_get_play_status(avrcp_cid);
        cover_art_connect(peer_addr);
        changed = 0;
        break;
    case AVRCP_SUBEVENT_NOTIFICATION_PLAYBACK_STATUS_CHANGED:
        set_status(avrcp_subevent_notification_playback_status_changed_get_play_status(packet));
        printf("[avrcp] status %s\n", np.status);
        avrcp_controller_get_play_status(avrcp_cid);
        break;
    case AVRCP_SUBEVENT_NOTIFICATION_PLAYBACK_POS_CHANGED:
        np.position_ms = avrcp_subevent_notification_playback_pos_changed_get_playback_position_ms(packet);
        np.position_at = now_s();
        break;
    case AVRCP_SUBEVENT_NOTIFICATION_TRACK_CHANGED:
    case AVRCP_SUBEVENT_NOTIFICATION_NOW_PLAYING_CONTENT_CHANGED:
        printf("[avrcp] track changed\n");
        clear_track();
        request_info();
        avrcp_controller_get_play_status(avrcp_cid);
        cover_art_connect(peer_addr);       // no-op while connected
        break;
    case AVRCP_SUBEVENT_PLAY_STATUS:
        np.length_ms = avrcp_subevent_play_status_get_song_length(packet);
        np.position_ms = avrcp_subevent_play_status_get_song_position(packet);
        np.position_at = now_s();
        set_status(avrcp_subevent_play_status_get_play_status(packet));
        break;
    case AVRCP_SUBEVENT_NOW_PLAYING_TITLE_INFO:
        copy_value(np.title, sizeof np.title, avrcp_subevent_now_playing_title_info_get_value(packet),
                   avrcp_subevent_now_playing_title_info_get_value_len(packet));
        changed = 0;
        break;
    case AVRCP_SUBEVENT_NOW_PLAYING_ARTIST_INFO:
        copy_value(np.artist, sizeof np.artist, avrcp_subevent_now_playing_artist_info_get_value(packet),
                   avrcp_subevent_now_playing_artist_info_get_value_len(packet));
        changed = 0;
        break;
    case AVRCP_SUBEVENT_NOW_PLAYING_ALBUM_INFO:
        copy_value(np.album, sizeof np.album, avrcp_subevent_now_playing_album_info_get_value(packet),
                   avrcp_subevent_now_playing_album_info_get_value_len(packet));
        changed = 0;
        break;
    case AVRCP_SUBEVENT_NOW_PLAYING_GENRE_INFO:
        copy_value(np.genre, sizeof np.genre, avrcp_subevent_now_playing_genre_info_get_value(packet),
                   avrcp_subevent_now_playing_genre_info_get_value_len(packet));
        changed = 0;
        break;
    case AVRCP_SUBEVENT_NOW_PLAYING_TRACK_INFO:
        np.track = avrcp_subevent_now_playing_track_info_get_track(packet);
        changed = 0;
        break;
    case AVRCP_SUBEVENT_NOW_PLAYING_TOTAL_TRACKS_INFO:
        np.total_tracks = avrcp_subevent_now_playing_total_tracks_info_get_total_tracks(packet);
        changed = 0;
        break;
    case AVRCP_SUBEVENT_NOW_PLAYING_SONG_LENGTH_MS_INFO:
        np.length_ms = avrcp_subevent_now_playing_song_length_ms_info_get_song_length(packet);
        changed = 0;
        break;
    case AVRCP_SUBEVENT_NOW_PLAYING_COVER_ART_INFO:
        copy_value(art_handle, sizeof art_handle, avrcp_subevent_now_playing_cover_art_info_get_value(packet),
                   avrcp_subevent_now_playing_cover_art_info_get_value_len(packet));
        changed = 0;
        break;
    default:
        changed = 0;
        break;
    }
    if (changed) write_state();
}

static void target_handler(uint8_t packet_type, uint16_t channel, uint8_t * packet, uint16_t size)
{
    (void) channel;
    (void) size;
    if (packet_type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != HCI_EVENT_AVRCP_META) return;
    switch (packet[2]) {
    case AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED:
        np.volume = avrcp_subevent_notification_volume_changed_get_absolute_volume(packet);
        audio_out_set_volume((uint8_t) np.volume);
        write_state();
        break;
    case AVRCP_SUBEVENT_OPERATION: {
        uint8_t op = avrcp_subevent_operation_get_operation_id(packet);
        if (!avrcp_subevent_operation_get_button_pressed(packet)) break;
        int v = np.volume;
        if (op == AVRCP_OPERATION_ID_VOLUME_UP) v += 8;
        else if (op == AVRCP_OPERATION_ID_VOLUME_DOWN) v -= 8;
        else break;
        np.volume = v < 0 ? 0 : v > 127 ? 127 : v;
        audio_out_set_volume((uint8_t) np.volume);
        if (avrcp_cid) avrcp_target_volume_changed(avrcp_cid, (uint8_t) np.volume);
        write_state();
        break;
    }
    default:
        break;
    }
}

static void hci_handler(uint8_t packet_type, uint16_t channel, uint8_t * packet, uint16_t size)
{
    (void) channel;
    (void) size;
    if (packet_type != HCI_EVENT_PACKET) return;
    if (hci_event_packet_get_type(packet) == HCI_EVENT_DISCONNECTION_COMPLETE && !avrcp_cid) {
        np.connected = 0;
        write_state();
    }
}

void media_ctl_setup(const char * dir)
{
    snprintf(state_path, sizeof state_path, "%s/nowplaying.json", dir);
    avrcp_init();
    avrcp_controller_init();
    avrcp_target_init();
    avrcp_register_packet_handler(&avrcp_handler);
    avrcp_controller_register_packet_handler(&controller_handler);
    avrcp_target_register_packet_handler(&target_handler);
    cover_art_setup(dir, &request_info, &write_state);

    memset(sdp_controller_record, 0, sizeof sdp_controller_record);
    avrcp_controller_create_sdp_record(sdp_controller_record, sdp_create_service_record_handle(),
                                       1 << AVRCP_CONTROLLER_SUPPORTED_FEATURE_CATEGORY_PLAYER_OR_RECORDER |
                                       1 << AVRCP_CONTROLLER_SUPPORTED_FEATURE_COVER_ART_GET_IMAGE_PROPERTIES |
                                       1 << AVRCP_CONTROLLER_SUPPORTED_FEATURE_COVER_ART_GET_IMAGE |
                                       1 << AVRCP_CONTROLLER_SUPPORTED_FEATURE_COVER_ART_GET_LINKED_THUMBNAIL, NULL, NULL);
    sdp_register_service(sdp_controller_record);
    memset(sdp_target_record, 0, sizeof sdp_target_record);
    avrcp_target_create_sdp_record(sdp_target_record, sdp_create_service_record_handle(),
                                   1 << AVRCP_TARGET_SUPPORTED_FEATURE_CATEGORY_MONITOR_OR_AMPLIFIER, NULL, NULL);
    sdp_register_service(sdp_target_record);

    hci_cb.callback = &hci_handler;
    hci_add_event_handler(&hci_cb);

    btstack_run_loop_set_timer_handler(&info_timer, &info_retry_handler);
    btstack_run_loop_set_timer_handler(&info_done_timer, &info_done_handler);
    btstack_run_loop_set_timer_handler(&poll_timer, &poll_handler);
    btstack_run_loop_set_timer(&poll_timer, 1000);
    btstack_run_loop_add_timer(&poll_timer);

    audio_out_set_volume((uint8_t) np.volume);
    cmd_open(dir);
    state_sock_open(dir, &run_command);   // push channel for the app; same commands as the FIFO
    write_state();
    printf("[avrcp] controller + target SDP records registered\n");
}

void media_ctl_shutdown(void)
{
    np.connected = 0;
    cover_art_shutdown();
    write_state();
    if (cmd_fd >= 0) { btstack_run_loop_remove_data_source(&cmd_ds); close(cmd_fd); cmd_fd = -1; }
    if (cmd_keep_fd >= 0) { close(cmd_keep_fd); cmd_keep_fd = -1; }
    if (cmd_path[0]) unlink(cmd_path);
}
