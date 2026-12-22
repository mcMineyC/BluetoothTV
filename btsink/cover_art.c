/*
 * cover_art.c: S6, AVRCP cover art client (see cover_art.h).
 *
 * Per image: GetImageProperties lists the sizes the phone offers, then GetImage fetches the best JPEG for the
 * TV screen. If either fails, GetLinkedThumbnail (200x200 JPEG, mandatory for the phone) is the fallback.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "btstack_config.h"
#include "btstack_defines.h"
#include "btstack_event.h"
#include "btstack_util.h"
#include "l2cap.h"
#include "classic/avrcp.h"
#include "classic/avrcp_cover_art_client.h"
#include "classic/goep_client.h"

#include "cover_art.h"

#define IMAGE_MAX     (4 * 1024 * 1024)   // give up on anything larger
#define PIXELS_WANTED 640                 // largest edge worth fetching: the Now Playing artwork is 540 px at 1080p
#define CONNECT_TRIES 3                   // per AVRCP connection

// An ERTM frame must fit HCI_ACL_PAYLOAD_SIZE (1025) with 10 bytes of L2CAP overhead. BTstack divides what the MTU
// leaves of the buffer over the 4 + 2 frame slots: at most (7400 - 1800) / 6 = 933 bytes each.
static uint8_t ertm_buffer[7400] __attribute__((aligned(16)));
static l2cap_ertm_config_t ertm_config = {
    .ertm_mandatory = 1,
    .max_transmit = 3,
    .retransmission_timeout_ms = 2000,
    .monitor_timeout_ms = 12000,
    .local_mtu = 1800,
    .num_rx_buffers = 4,
    .num_tx_buffers = 2,
    .fcs_option = 1,
};

static avrcp_cover_art_client_t client;     // goep_cid != 0 while BTstack has an L2CAP channel for it
static uint16_t cid;
static int connected, tries, unsupported;
static bd_addr_t pending_addr;
static int pending;                         // connect to pending_addr once the old channel is closed

static enum { OP_NONE, OP_PROPERTIES, OP_IMAGE, OP_THUMBNAIL } op;
static char want[8], fetching[8], have[8];  // image handles: current track, in transfer, on disk (or known bad)
static char descriptor[160];                // BTstack keeps the pointer during the transfer, as it does for fetching
static uint8_t * data;
static size_t data_len, data_cap;
static int data_bad;

static char dir[200], path[256];
static unsigned serial;
static void (*ready_cb)(void);
static void (*changed_cb)(void);

static void start_fetch(void);

static void drop_image(void)
{
    if (!path[0]) return;
    unlink(path);
    path[0] = 0;
    changed_cb();
}

static void data_reset(void)
{
    free(data);
    data = NULL;
    data_len = data_cap = 0;
    data_bad = 0;
}

static void data_add(const uint8_t * p, size_t n)
{
    if (data_bad) return;
    if (data_len + n + 1 > data_cap) {      // + 1: room to terminate the properties XML
        size_t cap = (data_len + n + 1) * 2;
        uint8_t * d = data_len + n > IMAGE_MAX ? NULL : realloc(data, cap);
        if (!d) { data_bad = 1; return; }
        data = d;
        data_cap = cap;
    }
    memcpy(data + data_len, p, n);
    data_len += n;
}

// ---- choosing a size ----

// Copies attribute `name` of the XML element in [e, end) to out; 0 if it is missing.
static int xml_attr(const char * e, const char * end, const char * name, char * out, size_t cap)
{
    size_t n = strlen(name);
    for (const char * p = e; p + n + 2 < end; p++) {
        if ((p[-1] != ' ' && p[-1] != '\t' && p[-1] != '\n' && p[-1] != '\r') || strncmp(p, name, n) || p[n] != '=') continue;
        char q = p[n + 1];
        if (q != '"' && q != '\'') continue;
        const char * v = p + n + 2;
        size_t len = 0;
        while (v + len < end && v[len] != q) len++;
        if (v + len >= end || len >= cap) return 0;
        memcpy(out, v, len);
        out[len] = 0;
        return 1;
    }
    return 0;
}

// Fills descriptor with the best JPEG in the properties: the largest within PIXELS_WANTED, else the smallest above.
// Elements: <native encoding="JPEG" pixel="1000*1000" .../> <variant encoding="JPEG" pixel="80*80-640*640" .../>
static int choose_image(const char * xml)
{
    int best_w = 0, best_h = 0;
    for (const char * e = strchr(xml, '<'); e; e = strchr(e + 1, '<')) {
        const char * end = strchr(e, '>');
        if (!end) break;
        if (strncmp(e, "<native", 7) && strncmp(e, "<variant", 8)) continue;
        char enc[16], px[48];
        if (!xml_attr(e + 1, end, "encoding", enc, sizeof enc) || strcmp(enc, "JPEG")) continue;
        if (!xml_attr(e + 1, end, "pixel", px, sizeof px)) continue;
        int w, h, w2, h2;
        int n = sscanf(px, "%d*%d-%d*%d", &w, &h, &w2, &h2);
        if (n == 4) {                       // a range: any size in it, take the wanted one or the nearest end
            int lo = w > h ? w : h, hi = w2 > h2 ? w2 : h2;
            if (hi <= PIXELS_WANTED) { w = w2; h = h2; }
            else if (lo < PIXELS_WANTED && w2 == h2) w = h = PIXELS_WANTED;
        } else if (n != 2) {
            continue;                       // "w**-w2*h2" (fixed aspect ratio): not handled
        }
        if (w <= 0 || h <= 0) continue;
        int edge = w > h ? w : h, best = best_w > best_h ? best_w : best_h;
        int better = !best || (edge <= PIXELS_WANTED ? best > PIXELS_WANTED || edge > best : best > PIXELS_WANTED && edge < best);
        if (better) { best_w = w; best_h = h; }
    }
    if (!best_w) return 0;
    snprintf(descriptor, sizeof descriptor,
             "<image-descriptor version=\"1.0\"><image encoding=\"JPEG\" pixel=\"%d*%d\"/></image-descriptor>", best_w, best_h);
    printf("[art] %s: asking for %dx%d\n", fetching, best_w, best_h);
    return 1;
}

// ---- transfers ----

static int save_image(void)
{
    if (data_bad || data_len < 4 || data[0] != 0xff || data[1] != 0xd8) return 0;   // not a JPEG
    char file[256];
    snprintf(file, sizeof file, "%s/artwork-%u.jpg", dir, ++serial);
    FILE * f = fopen(file, "wb");
    if (!f) { printf("[art] cannot write %s\n", file); return 0; }
    int ok = fwrite(data, 1, data_len, f) == data_len;
    ok = fclose(f) == 0 && ok;
    if (!ok) { unlink(file); return 0; }
    printf("[art] %s: %u bytes -> %s\n", fetching, (unsigned) data_len, file);
    char old[256];
    strcpy(old, path);
    strcpy(path, file);
    changed_cb();                           // publish the new path before the old file goes away
    if (old[0]) unlink(old);
    return 1;
}

static void fetch_failed(uint8_t status)
{
    printf("[art] %s: no image (status 0x%02x, %u bytes)\n", fetching, status, (unsigned) data_len);
    op = OP_NONE;
    data_reset();
    strcpy(have, fetching);                 // do not ask again for the same handle
    if (!strcmp(want, fetching)) drop_image();
}

static void fetch_thumbnail(void)
{
    data_reset();
    op = OP_THUMBNAIL;
    uint8_t st = avrcp_cover_art_client_get_linked_thumbnail(cid, fetching);
    if (st) fetch_failed(st);
}

static void start_fetch(void)
{
    if (!connected || op != OP_NONE || !want[0] || !strcmp(want, have)) return;
    strcpy(fetching, want);
    data_reset();
    op = OP_PROPERTIES;
    if (avrcp_cover_art_client_get_image_properties(cid, fetching)) fetch_thumbnail();
}

static void operation_complete(uint8_t status)
{
    if (op == OP_NONE) return;
    if (status == OBEX_DISCONNECTED) { op = OP_NONE; data_reset(); return; }   // the released event follows
    if (strcmp(want, fetching)) {           // the track changed during the transfer
        op = OP_NONE;
        data_reset();
        start_fetch();
        return;
    }
    switch (op) {
    case OP_PROPERTIES:
        if (!status && !data_bad && data_len) {
            data[data_len] = 0;
            printf("[art] %s: properties %s\n", fetching, (const char *) data);
            if (choose_image((const char *) data)) {
                data_reset();
                op = OP_IMAGE;
                if (!avrcp_cover_art_client_get_image(cid, fetching, descriptor)) return;
            }
        }
        fetch_thumbnail();
        break;
    case OP_IMAGE:
    case OP_THUMBNAIL:
        if (!status && save_image()) {
            strcpy(have, fetching);
            op = OP_NONE;
            data_reset();
        } else if (op == OP_IMAGE) {
            printf("[art] %s: GetImage failed (0x%02x), trying the thumbnail\n", fetching, status);
            fetch_thumbnail();
        } else {
            fetch_failed(status);
        }
        break;
    default:
        break;
    }
}

// ---- connection ----

static void reset_connection(void)
{
    connected = 0;
    op = OP_NONE;
    data_reset();
    want[0] = have[0] = 0;                  // handles are only valid within one connection
}

static void connect_pending(void)
{
    if (!pending) return;
    pending = 0;
    cover_art_connect(pending_addr);
}

static void art_handler(uint8_t packet_type, uint16_t channel, uint8_t * packet, uint16_t size)
{
    (void) channel;
    if (packet_type == BIP_DATA_PACKET) {
        if (op != OP_NONE) data_add(packet, size);
        return;
    }
    if (packet_type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != HCI_EVENT_AVRCP_META) return;
    switch (packet[2]) {
    case AVRCP_SUBEVENT_COVER_ART_CONNECTION_ESTABLISHED: {
        uint8_t st = avrcp_subevent_cover_art_connection_established_get_status(packet);
        if (st) {
            printf("[art] connection failed 0x%02x%s\n", st, st == SDP_SERVICE_NOT_FOUND ? " (source offers no cover art)" : "");
            if (st == SDP_SERVICE_NOT_FOUND) unsupported = 1;
            if (st == OBEX_CONNECT_FAILED) goep_client_disconnect(client.goep_cid);   // BTstack leaves the channel open
            else connect_pending();
            return;
        }
        printf("[art] connected\n");
        connected = 1;
        ready_cb();
        break;
    }
    case AVRCP_SUBEVENT_COVER_ART_OPERATION_COMPLETE:
        operation_complete(avrcp_subevent_cover_art_operation_complete_get_status(packet));
        break;
    case AVRCP_SUBEVENT_COVER_ART_CONNECTION_RELEASED:
        printf("[art] released\n");
        reset_connection();
        drop_image();
        connect_pending();
        break;
    default:
        break;
    }
}

void cover_art_connect(bd_addr_t addr)
{
    if (connected || unsupported || tries >= CONNECT_TRIES) return;
    if (client.goep_cid) {                  // opening, or the previous channel is still closing
        bd_addr_copy(pending_addr, addr);
        pending = !bd_addr_cmp(client.addr, addr) && client.state < AVRCP_COVER_ART_CONNECTED ? 0 : 1;
        return;
    }
    if (client.state == AVRCP_COVER_ART_W4_SDP_QUERY_COMPLETE && tries) return;   // query of this connection still running
    tries++;
    uint8_t st = avrcp_cover_art_client_connect(&client, &art_handler, addr, ertm_buffer, sizeof ertm_buffer, &ertm_config, &cid);
    if (st) {
        printf("[art] connect: status 0x%02x\n", st);
        client.goep_cid = 0;
    }
}

void cover_art_avrcp_released(void)
{
    if (connected) avrcp_cover_art_client_disconnect(cid);
    reset_connection();
    pending = tries = unsupported = 0;
    drop_image();
}

int cover_art_connected(void) { return connected; }

void cover_art_set_handle(const char * handle)
{
    if (!connected) return;
    if (strlen(handle) != 7) {
        want[0] = have[0] = 0;
        drop_image();
        return;
    }
    strcpy(want, handle);
    start_fetch();                          // the old image stays up until the new one is here
}

const char * cover_art_path(void) { return path[0] ? path : NULL; }

void cover_art_setup(const char * state_dir, void (*on_ready)(void), void (*on_changed)(void))
{
    ready_cb = on_ready;
    changed_cb = on_changed;
    snprintf(dir, sizeof dir, "%s", state_dir);
    serial = (unsigned) time(NULL);         // paths stay unique across restarts, for UIs that cache by path
    DIR * d = opendir(dir);                 // left over from a crash
    for (struct dirent * e; d && (e = readdir(d));) {
        char p[512];
        if (strncmp(e->d_name, "artwork-", 8)) continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        unlink(p);
    }
    if (d) closedir(d);
    goep_client_init();
    avrcp_cover_art_client_init();
}

void cover_art_shutdown(void)
{
    if (path[0]) unlink(path);
    path[0] = 0;
}
