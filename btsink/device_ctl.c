/*
 * device_ctl.c: S10, device management and pairing approval for the BluetoothTV UI. See device_ctl.h.
 *
 * Pairing protection ("pairing code" mode, the default):
 *  - We are DisplayYesNo and ask for MITM protection, so a phone or computer gets numeric comparison: both
 *    screens show the same 6-digit code, and the pairing only completes if someone accepts it on the TV
 *    (`pair-accept <addr>`). A peer without a display (just works) still needs the TV-side accept.
 *  - Legacy (pre-2.1) peers get a random 4-digit PIN that is shown on the TV and has to be typed on the peer.
 *  - A request that nobody answers is rejected after PAIR_TIMEOUT_S, so with no UI running nothing pairs.
 *  - Bonded devices reconnect without a prompt.
 * "auto" mode is the old behaviour (just works, auto-accept, PIN 0000).
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "btstack_config.h"
#include "bluetooth.h"
#include "btstack_defines.h"
#include "btstack_event.h"
#include "btstack_run_loop.h"
#include "btstack_tlv_posix.h"
#include "btstack_util.h"
#include "classic/a2dp_sink.h"
#include "classic/btstack_link_key_db_tlv.h"
#include "gap.h"
#include "hci.h"
#include "hci_cmd.h"

#include "device_ctl.h"
#include "state_sock.h"

#define MAX_FOUND        32
#define MAX_KNOWN        32
#define MAX_CONNS        4
#define INQUIRY_UNITS    6      // x 1.28 s per inquiry round
#define SCAN_LEASE_S     25     // UI renews every ~10 s
#define PAIR_TIMEOUT_S   28     // the controller's own LMP timeout is about 30 s
#define BUSY_TIMEOUT_S   45

typedef struct {
    bd_addr_t addr;
    uint32_t  cod;
    int8_t    rssi;
    uint8_t   psrm;             // page scan repetition mode
    uint16_t  clock_offset;
    uint8_t   have_name, name_tried;
    char      name[249];
} found_t;

typedef struct {
    bd_addr_t addr;
    uint32_t  cod;
    uint8_t   name_tried;
    char      name[64];
} known_t;

typedef struct {
    bd_addr_t       addr;
    hci_con_handle_t handle;
    uint8_t         used;
} conn_t;

static char dir_path[200], json_path[256], conf_path[256], names_path[256];
static btstack_packet_callback_registration_t hci_cb;
static btstack_timer_source_t tick_timer, bond_timer, retry_timer;

// persisted settings
static int  powered = 1, discoverable = 1, pairing_code = 1;
static char local_name[64];

// TLV link key store
static btstack_tlv_posix_t tlv_context;
static const btstack_tlv_t * tlv_impl;
static int tlv_open;
static bd_addr_t local_addr;
static int working;

static found_t found[MAX_FOUND];
static int     found_count;
static known_t known[MAX_KNOWN];
static int     known_count;
static conn_t  conns[MAX_CONNS];

// scanning
static int    scan_on, scan_forever, inquiry_active, name_pending, name_cancelled;
// An A2DP stream is playing. Inquiry and paging (name requests to found devices) take the radio for up to
// ~1 s and the 150 ms jitter buffer underruns: measured 2026-12-21, ~11 underruns per 100 packets while
// scanning, none without. So the scan pauses while audio plays; the lease keeps running.
static int    streaming;
static bd_addr_t name_addr;      // target of the pending remote name request
static double scan_until;

// pairing prompt for the UI
static struct {
    int       active;
    bd_addr_t addr;
    char      kind[10];         // compare | confirm | passkey | pin
    char      code[8];
    double    expires;
} pend;

// an operation started from the UI
static struct {
    int       active;
    bd_addr_t addr;
    char      action[12];       // pairing | connecting
    double    since;
    int       connect_after;    // pair command: open A2DP once bonded
    int       deferred;         // waiting for an inquiry or name request to end (they make paging fail, 0x08)
    int       started;          // the HCI side of the operation has been started
    int       retried;          // a connect that failed with 0x04/0x08 is tried once more
    int       retry_pending;    // the retry timer runs; the failure's second report (HCI after A2DP) is ignored
} busy;

static struct {
    int       valid;
    bd_addr_t addr;
    char      action[12];
    int       ok;
    unsigned  status;
    double    at;
} result;

static void write_state(void);
static void scan_kick(void);
static void next_name(void);
static void run_busy_op(void);

static double now_s(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

// ---- small helpers ----

static const char * kind_for_cod(uint32_t cod)
{
    switch ((cod >> 8) & 0x1f) {
    case 1: return "computer";
    case 2: return "phone";
    case 4: return "audio";
    case 5: return "peripheral";
    default: return cod ? "other" : "unknown";
    }
}

static found_t * find_found(const bd_addr_t a)
{
    for (int i = 0; i < found_count; i++) if (bd_addr_cmp(found[i].addr, a) == 0) return &found[i];
    return NULL;
}

static known_t * find_known(const bd_addr_t a)
{
    for (int i = 0; i < known_count; i++) if (bd_addr_cmp(known[i].addr, a) == 0) return &known[i];
    return NULL;
}

static known_t * add_known(const bd_addr_t a)
{
    known_t * k = find_known(a);
    if (k) return k;
    if (known_count >= MAX_KNOWN) {   // drop the oldest that is not bonded
        int drop = 0;
        for (int i = 0; i < known_count; i++) {
            link_key_t key;
            link_key_type_t t;
            if (!gap_get_link_key_for_bd_addr(known[i].addr, key, &t)) { drop = i; break; }
        }
        memmove(&known[drop], &known[drop + 1], (size_t) (known_count - drop - 1) * sizeof known[0]);
        known_count--;
    }
    k = &known[known_count++];
    memset(k, 0, sizeof *k);
    bd_addr_copy(k->addr, a);
    return k;
}

static const char * name_for(const bd_addr_t a)
{
    known_t * k = find_known(a);
    if (k && k->name[0]) return k->name;
    found_t * f = find_found(a);
    if (f && f->have_name) return f->name;
    return "";
}

static uint32_t cod_for(const bd_addr_t a)
{
    known_t * k = find_known(a);
    if (k && k->cod) return k->cod;
    found_t * f = find_found(a);
    return f ? f->cod : 0;
}

static int is_bonded(bd_addr_t a)
{
    link_key_t key;
    link_key_type_t t;
    return working && gap_get_link_key_for_bd_addr(a, key, &t);
}

static conn_t * find_conn(const bd_addr_t a)
{
    for (int i = 0; i < MAX_CONNS; i++) if (conns[i].used && bd_addr_cmp(conns[i].addr, a) == 0) return &conns[i];
    return NULL;
}

static int any_connected(void)
{
    for (int i = 0; i < MAX_CONNS; i++) if (conns[i].used) return 1;
    return 0;
}

static void set_result(const bd_addr_t a, const char * action, int ok, unsigned status)
{
    result.valid = 1;
    bd_addr_copy(result.addr, a);
    snprintf(result.action, sizeof result.action, "%s", action);
    result.ok = ok;
    result.status = status;
    result.at = now_s();
}

static void clear_busy(void)
{
    busy.active = 0;
    busy.connect_after = 0;
    busy.deferred = 0;
    busy.started = 0;
    busy.retried = 0;
    busy.retry_pending = 0;
    btstack_run_loop_remove_timer(&retry_timer);
}

// ---- persistence ----

static void save_conf(void)
{
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.tmp", conf_path);
    FILE * f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "power=%d\ndiscoverable=%d\npairing=%s\nname=%s\n", powered, discoverable, pairing_code ? "code" : "auto", local_name);
    fclose(f);
    rename(tmp, conf_path);
}

static void load_conf(void)
{
    FILE * f = fopen(conf_path, "r");
    if (!f) return;
    char line[160];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char * v = strchr(line, '=');
        if (!v) continue;
        *v++ = 0;
        if (!strcmp(line, "power")) powered = atoi(v) != 0;
        else if (!strcmp(line, "discoverable")) discoverable = atoi(v) != 0;
        else if (!strcmp(line, "pairing")) pairing_code = strcmp(v, "auto") != 0;
        else if (!strcmp(line, "name") && *v) snprintf(local_name, sizeof local_name, "%s", v);
    }
    fclose(f);
}

static void save_names(void)
{
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.tmp", names_path);
    FILE * f = fopen(tmp, "w");
    if (!f) return;
    for (int i = 0; i < known_count; i++)
        fprintf(f, "%s\t%06x\t%s\n", bd_addr_to_str(known[i].addr), (unsigned) known[i].cod, known[i].name);
    fclose(f);
    rename(tmp, names_path);
}

static void load_names(void)
{
    FILE * f = fopen(names_path, "r");
    if (!f) return;
    char line[200];
    while (fgets(line, sizeof line, f) && known_count < MAX_KNOWN) {
        line[strcspn(line, "\r\n")] = 0;
        char * c = strchr(line, '\t');
        if (!c) continue;
        *c++ = 0;
        char * n = strchr(c, '\t');
        if (!n) continue;
        *n++ = 0;
        bd_addr_t a;
        if (!sscanf_bd_addr(line, a)) continue;
        known_t * k = add_known(a);
        k->cod = (uint32_t) strtoul(c, NULL, 16);
        snprintf(k->name, sizeof k->name, "%s", n);
    }
    fclose(f);
}

static void remember(const bd_addr_t a, uint32_t cod, const char * name)
{
    known_t * k = add_known(a);
    int changed = 0;
    if (cod && k->cod != cod) { k->cod = cod; changed = 1; }
    if (name && *name && strcmp(k->name, name) != 0) { snprintf(k->name, sizeof k->name, "%s", name); changed = 1; }
    if (changed) save_names();
}

// ---- bluetooth.json ----

static void json_str(FILE * f, const char * k, const char * v, int comma)
{
    fprintf(f, "\"%s\": \"", k);
    for (const unsigned char * p = (const unsigned char *) v; *p; p++) {
        if (*p == '"' || *p == '\\') fprintf(f, "\\%c", *p);
        else if (*p < 0x20) fprintf(f, "\\u%04x", *p);
        else fputc(*p, f);
    }
    fprintf(f, "\"%s", comma ? ", " : "");
}

static void write_state(void)
{
    if (!json_path[0]) return;
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.tmp", json_path);
    FILE * f = fopen(tmp, "w");
    if (!f) return;
    double t = now_s();
    fprintf(f, "{\n  \"running\": true, \"working\": %s, \"pid\": %d,\n  ", working ? "true" : "false", (int) getpid());
    fprintf(f, "\"power\": %s, \"discoverable\": %s, \"pairing_mode\": \"%s\", \"scanning\": %s, \"scan_paused\": %s,\n  ",
            powered ? "true" : "false", discoverable ? "true" : "false", pairing_code ? "code" : "auto",
            scan_on ? "true" : "false", scan_on && streaming ? "true" : "false");
    json_str(f, "name", local_name, 1);
    json_str(f, "address", working ? bd_addr_to_str(local_addr) : "", 0);
    fprintf(f, ",\n  \"paired\": [");

    int n = 0;
    btstack_link_key_iterator_t it;
    bd_addr_t ka;
    link_key_t kk;
    link_key_type_t kt;
    if (working && gap_link_key_iterator_init(&it)) {
        while (gap_link_key_iterator_get_next(&it, ka, kk, &kt)) {
            fprintf(f, "%s\n    {", n++ ? "," : "");
            json_str(f, "address", bd_addr_to_str(ka), 1);
            json_str(f, "name", name_for(ka), 1);
            json_str(f, "kind", kind_for_cod(cod_for(ka)), 1);
            fprintf(f, "\"connected\": %s}", find_conn(ka) ? "true" : "false");
        }
        gap_link_key_iterator_done(&it);
    }
    fprintf(f, "%s],\n  \"found\": [", n ? "\n  " : "");
    n = 0;
    for (int i = 0; i < found_count; i++) {
        if (is_bonded(found[i].addr)) continue;
        fprintf(f, "%s\n    {", n++ ? "," : "");
        json_str(f, "address", bd_addr_to_str(found[i].addr), 1);
        json_str(f, "name", found[i].have_name ? found[i].name : "", 1);
        json_str(f, "kind", kind_for_cod(found[i].cod), 1);
        fprintf(f, "\"rssi\": %d}", found[i].rssi);
    }
    fprintf(f, "%s],\n  \"pairing\": ", n ? "\n  " : "");
    if (pend.active) {
        fprintf(f, "{");
        json_str(f, "address", bd_addr_to_str(pend.addr), 1);
        json_str(f, "name", name_for(pend.addr), 1);
        json_str(f, "kind", pend.kind, 1);
        json_str(f, "code", pend.code, 1);
        fprintf(f, "\"expires_in\": %.1f}", pend.expires - t);
    } else {
        fprintf(f, "null");
    }
    fprintf(f, ",\n  \"busy\": ");
    if (busy.active) {
        fprintf(f, "{");
        json_str(f, "address", bd_addr_to_str(busy.addr), 1);
        json_str(f, "action", busy.action, 0);
        fprintf(f, "}");
    } else {
        fprintf(f, "null");
    }
    fprintf(f, ",\n  \"result\": ");
    if (result.valid) {
        fprintf(f, "{");
        json_str(f, "address", bd_addr_to_str(result.addr), 1);
        json_str(f, "name", name_for(result.addr), 1);
        json_str(f, "action", result.action, 1);
        fprintf(f, "\"ok\": %s, \"status\": %u, \"at\": %.3f}", result.ok ? "true" : "false", result.status, result.at);
    } else {
        fprintf(f, "null");
    }
    fprintf(f, ",\n  \"updated_at\": %.3f\n}\n", t);
    fclose(f);
    rename(tmp, json_path);
    state_sock_publish_file("bluetooth", json_path);
}

// ---- power, visibility, pairing mode ----

static void apply_ssp(void)
{
    gap_ssp_set_enable(1);
    gap_set_bondable_mode(1);
    if (pairing_code) {
        gap_ssp_set_io_capability(SSP_IO_CAPABILITY_DISPLAY_YES_NO);
        gap_ssp_set_authentication_requirement(SSP_IO_AUTHREQ_MITM_PROTECTION_REQUIRED_GENERAL_BONDING);
        gap_ssp_set_auto_accept(0);
    } else {
        gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
        gap_ssp_set_authentication_requirement(SSP_IO_AUTHREQ_MITM_PROTECTION_NOT_REQUIRED_GENERAL_BONDING);
        gap_ssp_set_auto_accept(1);
    }
}

static void reject_pending(const char * why)
{
    if (!pend.active) return;
    printf("[pair] %s: rejecting %s request from %s\n", why, pend.kind, bd_addr_to_str(pend.addr));
    if (!strcmp(pend.kind, "compare") || !strcmp(pend.kind, "confirm")) gap_ssp_confirmation_negative(pend.addr);
    pend.active = 0;
}

static void apply_power(void)
{
    if (powered) {
        gap_connectable_control(1);
        gap_discoverable_control((uint8_t) discoverable);
    } else {
        reject_pending("power off");
        scan_on = 0;
        if (inquiry_active) gap_inquiry_stop();
        clear_busy();
        for (int i = 0; i < MAX_CONNS; i++) if (conns[i].used) gap_disconnect(conns[i].handle);
        gap_discoverable_control(0);
        gap_connectable_control(0);
    }
    printf("[dev] power %s, discoverable %s, pairing %s\n", powered ? "on" : "off", discoverable ? "on" : "off",
           pairing_code ? "code" : "auto");
}

// ---- scanning ----

static void scan_kick(void)
{
    if (!working || !powered || !scan_on || streaming || busy.active || pend.active || inquiry_active || name_pending) return;
    if (gap_inquiry_start(INQUIRY_UNITS) == 0) {
        inquiry_active = 1;
        printf("[scan] inquiry round (%d x 1.28 s)\n", INQUIRY_UNITS);
    }
}

static void scan_set(int on)
{
    if (on) {
        if (!scan_on) {
            found_count = 0;        // a new session starts with an empty list
            printf("[scan] start\n");
        }
        scan_on = 1;
        scan_until = now_s() + SCAN_LEASE_S;
        scan_kick();
    } else if (scan_on) {
        scan_on = 0;
        printf("[scan] stop\n");
        if (inquiry_active) gap_inquiry_stop();
    }
    write_state();
}

// One remote name request at a time, never during an inquiry: first devices found in this scan session,
// then bonded/known devices whose name we never learned.
static void next_name(void)
{
    if (!working || name_pending || inquiry_active) return;
    if (busy.active && busy.deferred) { run_busy_op(); return; }
    if (busy.active) return;
    for (int i = 0; i < found_count; i++) {
        found_t * d = &found[i];
        if (d->have_name || d->name_tried) continue;
        if (!scan_on || streaming) break;
        d->name_tried = 1;
        if (gap_remote_name_request(d->addr, d->psrm, d->clock_offset | 0x8000) == 0) {
            name_pending = 1;
            bd_addr_copy(name_addr, d->addr);
            return;
        }
    }
    for (int i = 0; i < known_count; i++) {
        known_t * k = &known[i];
        if (k->name[0] || k->name_tried || !find_conn(k->addr)) continue;
        k->name_tried = 1;
        if (gap_remote_name_request(k->addr, 1, 0) == 0) {
            name_pending = 1;
            bd_addr_copy(name_addr, k->addr);
            return;
        }
    }
    scan_kick();
}

static void on_inquiry_result(uint8_t * packet)
{
    bd_addr_t a;
    gap_event_inquiry_result_get_bd_addr(packet, a);
    found_t * d = find_found(a);
    if (!d) {
        if (found_count >= MAX_FOUND) return;
        d = &found[found_count++];
        memset(d, 0, sizeof *d);
        bd_addr_copy(d->addr, a);
        known_t * k = find_known(a);
        if (k && k->name[0]) {
            snprintf(d->name, sizeof d->name, "%s", k->name);
            d->have_name = 1;
        }
    }
    d->cod = gap_event_inquiry_result_get_class_of_device(packet);
    d->psrm = gap_event_inquiry_result_get_page_scan_repetition_mode(packet);
    d->clock_offset = gap_event_inquiry_result_get_clock_offset(packet);
    d->rssi = gap_event_inquiry_result_get_rssi_available(packet) ? (int8_t) gap_event_inquiry_result_get_rssi(packet) : 0;
    if (gap_event_inquiry_result_get_name_available(packet)) {
        int len = gap_event_inquiry_result_get_name_len(packet);
        if (len > 248) len = 248;
        memcpy(d->name, gap_event_inquiry_result_get_name(packet), (size_t) len);
        d->name[len] = 0;
        d->have_name = 1;
    }
    printf("[scan] found %s cod=0x%06x rssi=%d \"%s\"\n", bd_addr_to_str(a), (unsigned) d->cod, d->rssi, d->have_name ? d->name : "?");
    write_state();
}

// ---- pairing prompt ----

static void prompt(const bd_addr_t a, const char * kind, uint32_t code, int digits)
{
    if (pend.active && bd_addr_cmp(pend.addr, a) != 0) reject_pending("another request");
    pend.active = 1;
    bd_addr_copy(pend.addr, a);
    snprintf(pend.kind, sizeof pend.kind, "%s", kind);
    if (digits == 4) snprintf(pend.code, sizeof pend.code, "%04u", (unsigned) (code % 10000));
    else if (digits == 6) snprintf(pend.code, sizeof pend.code, "%06u", (unsigned) (code % 1000000));
    else pend.code[0] = 0;
    pend.expires = now_s() + PAIR_TIMEOUT_S;
    if (inquiry_active) gap_inquiry_stop();
    printf("[pair] prompt %s for %s \"%s\" code %s\n", kind, bd_addr_to_str(a), name_for(a), pend.code);
    write_state();
}

static void answer(const char * arg, int accept)
{
    bd_addr_t a;
    if (!pend.active) { printf("[pair] no pending request\n"); return; }
    if (arg && *arg && sscanf_bd_addr(arg, a) && bd_addr_cmp(a, pend.addr) != 0) {
        printf("[pair] answer for %s, but the pending request is from %s\n", arg, bd_addr_to_str(pend.addr));
        return;
    }
    if (!accept) { reject_pending("user"); write_state(); return; }
    if (!strcmp(pend.kind, "compare") || !strcmp(pend.kind, "confirm")) {
        printf("[pair] user accepted %s\n", bd_addr_to_str(pend.addr));
        gap_ssp_confirmation_response(pend.addr);
        // keep the prompt up ("Pairing...") until GAP_EVENT_PAIRING_COMPLETE; just stop the timeout
        pend.expires = now_s() + PAIR_TIMEOUT_S;
        snprintf(pend.kind, sizeof pend.kind, "accepted");
    }
    write_state();
}

// ---- outgoing operations ----

static void a2dp_connect_handler(btstack_timer_source_t * ts)
{
    (void) ts;
    uint16_t cid = 0;
    busy.active = 1;
    busy.started = 1;
    snprintf(busy.action, sizeof busy.action, "connecting");
    busy.since = now_s();
    uint8_t st = a2dp_sink_establish_stream(busy.addr, &cid);
    printf("[dev] a2dp connect %s: status 0x%02x\n", bd_addr_to_str(busy.addr), st);
    if (st) {
        set_result(busy.addr, "connect", 0, st);
        clear_busy();
        scan_kick();
    }
    write_state();
}

static int start_op(const char * arg, const char * action, bd_addr_t out, int connect_after)
{
    if (!working || !powered) { printf("[dev] %s ignored: bluetooth is off\n", action); return 0; }
    if (!arg || !sscanf_bd_addr(arg, out)) { printf("[dev] %s: bad address '%s'\n", action, arg ? arg : ""); return 0; }
    if (busy.active) { printf("[dev] %s ignored: busy with %s\n", action, busy.action); return 0; }
    busy.active = 1;
    bd_addr_copy(busy.addr, out);
    snprintf(busy.action, sizeof busy.action, "%s", action);
    busy.since = now_s();
    busy.connect_after = connect_after;
    busy.started = 0;
    busy.retried = 0;
    busy.deferred = inquiry_active || name_pending;
    // The scan yields to the connection: cancel the inquiry and any name request instead of waiting them out
    // (a name request to a device that went away takes the full page timeout, about 5 s).
    if (name_pending && !name_cancelled && hci_can_send_command_packet_now()) {
        name_cancelled = 1;
        hci_send_cmd(&hci_remote_name_request_cancel, name_addr);
    }
    if (inquiry_active) gap_inquiry_stop();   // may report INQUIRY_COMPLETE at once, which runs the operation
    if (busy.deferred) printf("[dev] %s %s: scan cancelled, starts when the radio is free\n", action, bd_addr_to_str(out));
    return 1;
}

static void op_pair(void)
{
    busy.started = 1;
    int r = gap_dedicated_bonding(busy.addr, pairing_code);
    printf("[pair] we initiate bonding with %s: %d\n", bd_addr_to_str(busy.addr), r);
    if (r) { set_result(busy.addr, "pair", 0, (unsigned) r); clear_busy(); }
    write_state();
}

// Start the pending outgoing operation once the radio is free (GAP_EVENT_INQUIRY_COMPLETE / name complete).
static void run_busy_op(void)
{
    if (!busy.active || !busy.deferred || inquiry_active || name_pending) return;
    busy.deferred = 0;
    if (!strcmp(busy.action, "pairing")) op_pair();
    else a2dp_connect_handler(NULL);
}

static void cmd_pair(const char * arg)
{
    bd_addr_t a;
    found_t * f = arg && sscanf_bd_addr(arg, a) ? find_found(a) : NULL;
    if (f) remember(a, f->cod, f->have_name ? f->name : NULL);
    if (!start_op(arg, "pairing", a, 1)) return;
    if (!busy.deferred && !busy.started) op_pair();
    write_state();
}

static void cmd_connect(const char * arg)
{
    bd_addr_t a;
    if (!start_op(arg, "connecting", a, 0)) return;
    if (!busy.deferred && !busy.started) a2dp_connect_handler(NULL);
    write_state();
}

static void cmd_disconnect(const char * arg)
{
    bd_addr_t a;
    if (!arg || !sscanf_bd_addr(arg, a)) return;
    conn_t * c = find_conn(a);
    printf("[dev] disconnect %s: %s\n", bd_addr_to_str(a), c ? "dropping link" : "not connected");
    if (c) gap_disconnect(c->handle);
}

static void cmd_forget(const char * arg)
{
    bd_addr_t a;
    if (!working || !arg || !sscanf_bd_addr(arg, a)) return;
    conn_t * c = find_conn(a);
    if (c) gap_disconnect(c->handle);
    gap_drop_link_key_for_bd_addr(a);
    for (int i = 0; i < known_count; i++) {
        if (bd_addr_cmp(known[i].addr, a)) continue;
        memmove(&known[i], &known[i + 1], (size_t) (known_count - i - 1) * sizeof known[0]);
        known_count--;
        break;
    }
    save_names();
    printf("[pair] forgot %s\n", bd_addr_to_str(a));
    write_state();
}

static void cmd_name(const char * arg)
{
    char n[64];
    int j = 0;
    for (const char * p = arg; p && *p && j < (int) sizeof n - 1; p++)
        if ((unsigned char) *p >= 0x20 && *p != '\t') n[j++] = *p;
    n[j] = 0;
    if (!j) return;
    snprintf(local_name, sizeof local_name, "%s", n);
    gap_set_local_name(local_name);   // keeps the pointer: local_name is static
    save_conf();
    printf("[dev] name \"%s\"\n", local_name);
    write_state();
}

static int on_off(const char * arg, int * out)
{
    if (!arg) return 0;
    if (!strcmp(arg, "on") || !strcmp(arg, "1")) { *out = 1; return 1; }
    if (!strcmp(arg, "off") || !strcmp(arg, "0")) { *out = 0; return 1; }
    return 0;
}

int device_ctl_command(char * line)
{
    char * arg = strchr(line, ' ');
    if (arg) { *arg++ = 0; while (*arg == ' ') arg++; }
    int v;
    if (!strcmp(line, "power")) {
        if (!on_off(arg, &v)) return 1;
        powered = v;
        save_conf();
        if (working) apply_power();
        write_state();
    } else if (!strcmp(line, "discoverable")) {
        if (!on_off(arg, &v)) return 1;
        discoverable = v;
        save_conf();
        if (working && powered) gap_discoverable_control((uint8_t) discoverable);
        printf("[dev] discoverable %s\n", discoverable ? "on" : "off");
        write_state();
    } else if (!strcmp(line, "pairing")) {
        if (!arg || (strcmp(arg, "code") && strcmp(arg, "auto"))) return 1;
        pairing_code = !strcmp(arg, "code");
        save_conf();
        apply_ssp();
        printf("[dev] pairing %s\n", arg);
        write_state();
    } else if (!strcmp(line, "name")) {
        cmd_name(arg);
    } else if (!strcmp(line, "scan")) {
        if (arg && !strcmp(arg, "start")) scan_set(1);
        else if (arg && !strcmp(arg, "stop")) scan_set(0);
    } else if (!strcmp(line, "pair")) {
        cmd_pair(arg);
    } else if (!strcmp(line, "connect")) {
        cmd_connect(arg);
    } else if (!strcmp(line, "disconnect")) {
        cmd_disconnect(arg);
    } else if (!strcmp(line, "forget")) {
        cmd_forget(arg);
    } else if (!strcmp(line, "pair-accept")) {
        answer(arg, 1);
    } else if (!strcmp(line, "pair-reject")) {
        answer(arg, 0);
    } else if (!strcmp(line, "state")) {
        write_state();
    } else {
        if (arg) arg[-1] = ' ';   // not ours: give media_ctl the line back unchanged
        return 0;
    }
    return 1;
}

// ---- events ----

static void bond_timer_handler(btstack_timer_source_t * ts)
{
    (void) ts;
    if (busy.active && busy.connect_after) a2dp_connect_handler(NULL);
}

static void retry_handler(btstack_timer_source_t * ts)
{
    (void) ts;
    busy.retry_pending = 0;
    if (busy.active && !strcmp(busy.action, "connecting")) a2dp_connect_handler(NULL);
}

// The first page of an idle Mac sometimes ends in 0x08 (connection timeout) a few seconds in, and the next
// attempt works (2026-12-21, 2 of 4 tries). One retry hides that from the user.
static int maybe_retry(uint8_t status)
{
    if (!busy.active || strcmp(busy.action, "connecting") || busy.retried) return 0;
    if (status != ERROR_CODE_PAGE_TIMEOUT && status != ERROR_CODE_CONNECTION_TIMEOUT) return 0;
    busy.retried = 1;
    busy.retry_pending = 1;
    busy.since = now_s();
    printf("[dev] connect %s failed 0x%02x, retrying once\n", bd_addr_to_str(busy.addr), status);
    btstack_run_loop_remove_timer(&retry_timer);
    btstack_run_loop_set_timer_handler(&retry_timer, &retry_handler);
    btstack_run_loop_set_timer(&retry_timer, 1500);
    btstack_run_loop_add_timer(&retry_timer);
    return 1;
}

void device_ctl_a2dp_signalling(bd_addr_t addr, uint8_t status)
{
    if (busy.active && bd_addr_cmp(busy.addr, addr) == 0) {
        if (busy.retry_pending || (status && maybe_retry(status))) return;
        set_result(addr, "connect", status == 0, status);
        clear_busy();
        scan_kick();
    }
    write_state();
}

static void tick_handler(btstack_timer_source_t * ts)
{
    double t = now_s();
    int changed = 0;
    if (scan_on && !scan_forever && t > scan_until) {
        printf("[scan] lease expired\n");
        scan_on = 0;
        if (inquiry_active) gap_inquiry_stop();
        changed = 1;
    }
    if (pend.active && t > pend.expires) {
        reject_pending("timeout");
        set_result(pend.addr, "pair", 0, ERROR_CODE_CONNECTION_REJECTED_DUE_TO_SECURITY_REASONS);
        changed = 1;
    }
    if (busy.active && t - busy.since > BUSY_TIMEOUT_S) {
        printf("[dev] %s %s timed out\n", busy.action, bd_addr_to_str(busy.addr));
        set_result(busy.addr, busy.action, 0, ERROR_CODE_CONNECTION_TIMEOUT);
        clear_busy();
        changed = 1;
    }
    if (changed) { write_state(); scan_kick(); }
    btstack_run_loop_set_timer(ts, 2000);
    btstack_run_loop_add_timer(ts);
}

static void hci_handler(uint8_t packet_type, uint16_t channel, uint8_t * packet, uint16_t size)
{
    (void) channel;
    (void) size;
    if (packet_type != HCI_EVENT_PACKET) return;
    bd_addr_t a;
    switch (hci_event_packet_get_type(packet)) {
    case GAP_EVENT_INQUIRY_RESULT:
        on_inquiry_result(packet);
        break;
    case GAP_EVENT_INQUIRY_COMPLETE:
        inquiry_active = 0;
        if (scan_on && !scan_forever && now_s() > scan_until) scan_on = 0;
        next_name();
        write_state();
        break;
    case HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE: {
        name_pending = 0;
        hci_event_remote_name_request_complete_get_bd_addr(packet, a);
        uint8_t st = hci_event_remote_name_request_complete_get_status(packet);
        if (name_cancelled && st) {            // we cancelled it for a connection: ask again later
            found_t * d = find_found(a);
            known_t * k = find_known(a);
            if (d) d->name_tried = 0;
            if (k) k->name_tried = 0;
        }
        name_cancelled = 0;
        if (st == 0) {
            const char * n = hci_event_remote_name_request_complete_get_remote_name(packet);
            found_t * d = find_found(a);
            if (d) { snprintf(d->name, sizeof d->name, "%s", n); d->have_name = 1; }
            if (find_known(a) || is_bonded(a)) remember(a, 0, n);
            printf("[scan] name %s \"%s\"\n", bd_addr_to_str(a), n);
            write_state();
        }
        next_name();
        break;
    }
    case HCI_EVENT_CONNECTION_REQUEST:
        hci_event_connection_request_get_bd_addr(packet, a);
        if (find_known(a) || is_bonded(a)) remember(a, hci_event_connection_request_get_class_of_device(packet), NULL);
        else {
            known_t * k = add_known(a);
            k->cod = hci_event_connection_request_get_class_of_device(packet);
        }
        break;
    case HCI_EVENT_CONNECTION_COMPLETE: {
        hci_event_connection_complete_get_bd_addr(packet, a);
        uint8_t st = hci_event_connection_complete_get_status(packet);
        if (st == 0) {
            for (int i = 0; i < MAX_CONNS; i++) {
                if (conns[i].used) continue;
                conns[i].used = 1;
                bd_addr_copy(conns[i].addr, a);
                conns[i].handle = hci_event_connection_complete_get_connection_handle(packet);
                break;
            }
            known_t * k = add_known(a);
            if (!k->name[0]) next_name();
        } else if (busy.active && bd_addr_cmp(busy.addr, a) == 0 && !busy.retry_pending && !maybe_retry(st)) {
            set_result(a, busy.action, 0, st);
            clear_busy();
            scan_kick();
        }
        write_state();
        break;
    }
    case HCI_EVENT_DISCONNECTION_COMPLETE: {
        hci_con_handle_t h = hci_event_disconnection_complete_get_connection_handle(packet);
        for (int i = 0; i < MAX_CONNS; i++) {
            if (!conns[i].used || conns[i].handle != h) continue;
            conns[i].used = 0;
            if (pend.active && bd_addr_cmp(pend.addr, conns[i].addr) == 0) pend.active = 0;
        }
        write_state();
        break;
    }
    case HCI_EVENT_IO_CAPABILITY_RESPONSE:
        hci_event_io_capability_response_get_bd_addr(packet, a);
        printf("[pair] %s io capability %u auth req 0x%02x\n", bd_addr_to_str(a), hci_event_io_capability_response_get_io_capability(packet),
               hci_event_io_capability_response_get_authentication_requirements(packet));
        break;
    case HCI_EVENT_USER_CONFIRMATION_REQUEST: {
        hci_event_user_confirmation_request_get_bd_addr(packet, a);
        uint32_t code = hci_event_user_confirmation_request_get_numeric_value(packet);
        if (!pairing_code) { printf("[pair] confirmation from %s auto-accepted\n", bd_addr_to_str(a)); break; }
        // numeric comparison if the peer can show the code, otherwise a plain yes/no (just works)
        hci_connection_t * c = hci_connection_for_bd_addr_and_type(a, BD_ADDR_TYPE_ACL);
        int peer_display = c && (c->io_cap_response_io == SSP_IO_CAPABILITY_DISPLAY_YES_NO ||
                                 c->io_cap_response_io == SSP_IO_CAPABILITY_DISPLAY_ONLY);
        prompt(a, peer_display ? "compare" : "confirm", code, peer_display ? 6 : 0);
        break;
    }
    case HCI_EVENT_USER_PASSKEY_NOTIFICATION:
        // peer has a keyboard only: show the passkey, the user types it on the peer
        hci_event_user_passkey_notification_get_bd_addr(packet, a);
        prompt(a, "passkey", hci_event_user_passkey_notification_get_numeric_value(packet), 6);
        break;
    case HCI_EVENT_USER_PASSKEY_REQUEST:
        // we would have to type the peer's code: not possible with DisplayYesNo, refuse
        reverse_bd_addr(&packet[2], a);
        printf("[pair] passkey request from %s: refused\n", bd_addr_to_str(a));
        hci_send_cmd(&hci_user_passkey_request_negative_reply, a);
        break;
    case HCI_EVENT_PIN_CODE_REQUEST: {
        hci_event_pin_code_request_get_bd_addr(packet, a);
        if (!pairing_code) {
            printf("[pair] PIN requested by %s, answering 0000\n", bd_addr_to_str(a));
            gap_pin_code_response(a, "0000");
            break;
        }
        // legacy pairing: random PIN, shown on the TV, typed on the peer
        uint32_t pin = arc4random_uniform(10000);
        prompt(a, "pin", pin, 4);
        gap_pin_code_response(a, pend.code);
        break;
    }
    case GAP_EVENT_PAIRING_COMPLETE: {
        gap_event_pairing_complete_get_bd_addr(packet, a);
        uint8_t st = gap_event_pairing_complete_get_status(packet);
        printf("[pair] complete %s status 0x%02x\n", bd_addr_to_str(a), st);
        if (pend.active && bd_addr_cmp(pend.addr, a) == 0) pend.active = 0;
        if (st == 0) {
            found_t * f = find_found(a);
            remember(a, f ? f->cod : 0, f && f->have_name ? f->name : NULL);
        }
        // the dedicated-bonding event below reports outgoing pairings
        if (!(busy.active && bd_addr_cmp(busy.addr, a) == 0)) set_result(a, "pair", st == 0, st);
        write_state();
        break;
    }
    case GAP_EVENT_DEDICATED_BONDING_COMPLETED: {
        gap_event_dedicated_bonding_completed_get_address(packet, a);
        uint8_t st = gap_event_dedicated_bonding_completed_get_status(packet);
        pend.active = 0;
        if (busy.active && bd_addr_cmp(busy.addr, a) == 0) {
            set_result(a, "pair", st == 0, st);
            if (st == 0 && busy.connect_after) {
                // BTstack drops the bonding link; open A2DP on a fresh one a moment later
                btstack_run_loop_remove_timer(&bond_timer);
                btstack_run_loop_set_timer_handler(&bond_timer, &bond_timer_handler);
                btstack_run_loop_set_timer(&bond_timer, 1500);
                btstack_run_loop_add_timer(&bond_timer);
            } else {
                clear_busy();
                scan_kick();
            }
        }
        write_state();
        break;
    }
    default:
        break;
    }
}

// ---- setup ----

void device_ctl_setup(const char * state_dir, const char * default_name)
{
    snprintf(dir_path, sizeof dir_path, "%s", state_dir);
    snprintf(json_path, sizeof json_path, "%s/bluetooth.json", state_dir);
    snprintf(conf_path, sizeof conf_path, "%s/btsink.conf", state_dir);
    snprintf(names_path, sizeof names_path, "%s/devices.tsv", state_dir);
    snprintf(local_name, sizeof local_name, "%s", default_name);
    load_conf();
    load_names();

    apply_ssp();
    gap_set_local_name(local_name);
    // before power on these only set the initial scan mode; device_ctl_working() applies the power setting
    gap_connectable_control((uint8_t) powered);
    gap_discoverable_control((uint8_t) (powered && discoverable));

    hci_cb.callback = &hci_handler;
    hci_add_event_handler(&hci_cb);

    btstack_run_loop_set_timer_handler(&tick_timer, &tick_handler);
    btstack_run_loop_set_timer(&tick_timer, 2000);
    btstack_run_loop_add_timer(&tick_timer);
    write_state();
    printf("[dev] settings %s, state %s\n", conf_path, json_path);
}

void device_ctl_working(void)
{
    gap_local_bd_addr(local_addr);
    if (!tlv_open) {
        static char tlv_path[260];
        snprintf(tlv_path, sizeof tlv_path, "%s/btsink_%s.tlv", dir_path, bd_addr_to_str_with_delimiter(local_addr, '-'));
        if (getenv("BTSINK_FORGET") && *getenv("BTSINK_FORGET") == '1')
            printf("[pair] BTSINK_FORGET=1: %s %s\n", tlv_path, unlink(tlv_path) == 0 ? "deleted" : "not present");
        tlv_impl = btstack_tlv_posix_init_instance(&tlv_context, tlv_path);
        btstack_tlv_set_instance(tlv_impl, &tlv_context);
        hci_set_link_key_db(btstack_link_key_db_tlv_get_instance(tlv_impl, &tlv_context));
        tlv_open = 1;
        printf("[pair] link key store %s\n", tlv_path);
    }
    working = 1;
    btstack_link_key_iterator_t it;
    bd_addr_t ka;
    link_key_t kk;
    link_key_type_t kt;
    int n = 0;
    if (gap_link_key_iterator_init(&it)) {
        while (gap_link_key_iterator_get_next(&it, ka, kk, &kt)) {
            printf("[pair] bonded: %s \"%s\" (key type %d)\n", bd_addr_to_str(ka), name_for(ka), (int) kt);
            n++;
        }
        gap_link_key_iterator_done(&it);
    }
    printf("[pair] %d bonded device(s)\n", n);
    apply_power();
    scan_kick();
    write_state();
}

void device_ctl_streaming(int on)
{
    if (streaming == on) return;
    streaming = on;
    if (on && inquiry_active) gap_inquiry_stop();
    if (scan_on) printf("[scan] %s\n", on ? "paused while audio plays" : "resumed, audio stopped");
    if (!on) next_name();           // ends in scan_kick()
    write_state();
}

void device_ctl_scan_forever(void)
{
    scan_forever = 1;
    scan_on = 1;
    scan_until = 1e18;
    scan_kick();
}

const char * device_ctl_local_name(void)
{
    return local_name;
}

void device_ctl_shutdown(void)
{
    reject_pending("shutdown");
    working = 0;
    if (json_path[0]) {
        // tell the UI the service is gone
        FILE * f = fopen(json_path, "w");
        if (f) {
            fprintf(f, "{ \"running\": false, \"power\": %s, \"updated_at\": %.3f }\n", powered ? "true" : "false", now_s());
            fclose(f);
            state_sock_publish_file("bluetooth", json_path);
        }
    }
    if (tlv_open) btstack_tlv_posix_deinit(&tlv_context);
    tlv_open = 0;
}
