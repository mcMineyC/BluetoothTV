/*
 * btsink_main.c: Apple TV 3 Bluetooth sink daemon.
 *
 * Stage S2 (scan + discoverable). Later stages add pairing (S3/S4), A2DP sink (S5), audio (S7).
 * See A2DP_SINK_PROGRESS.md.
 *
 *   btsink [seconds=60]
 *
 * env: BTSINK_NAME     local name (default "Apple TV (BT sink)")
 *      BTSINK_SCAN=0   do not run our own inquiry loop (stay passive)
 *      BTSINK_UNTIL_REQUEST=1  passive, run until an incoming connection request, then exit 15 s later
 *                              (argv[1] = safety cap, default 600 s; BTSINK_SCAN=1 re-enables scanning)
 *      BTSINK_HCIDUMP=1  dump every HCI packet to stdout
 *      BTSINK_BAUD     UART baud (default 3000000)
 *
 * BTServer must be unloaded first (bt.sh btsink does that).
 */
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "btstack_config.h"

#include "bluetooth.h"
#include "btstack_event.h"
#include "gap.h"
#include "btstack_memory.h"
#include "btstack_run_loop.h"
#include "btstack_run_loop_posix.h"
#include "btstack_uart.h"
#include "btstack_uart_ctl.h"
#include "hci.h"
#include "hci_dump.h"
#include "hci_dump_posix_stdout.h"
#include "hci_transport.h"
#include "hci_transport_h4.h"
#include "l2cap.h"

// Class of Device: service class Rendering (0x20000) + Audio (0x200000), major Audio/Video (0x0400), minor Loudspeaker (0x14)
#define COD_AUDIO_SINK 0x200414u

#define MAX_DEVICES 32
#define INQUIRY_UNITS 8 // x 1.28 s

typedef struct {
    bd_addr_t addr;
    uint32_t  cod;
    int8_t    rssi;
    uint8_t   have_name;
    uint8_t   name_done;
    uint8_t   page_scan_repetition_mode;
    uint16_t  clock_offset;
    char      name[249];
} found_t;

static found_t found[MAX_DEVICES];
static int     found_count;
static int     scan_enabled = 1;
static int     name_index = -1;

static btstack_packet_callback_registration_t hci_event_callback_registration;
static btstack_timer_source_t                 quit_timer;
static btstack_timer_source_t                 grace_timer;
static int                                    until_request;
static int                                    grace_armed;
static const char *                           local_name = "Apple TV (BT sink)";

static hci_transport_config_uart_t transport_config = {
    .type          = HCI_TRANSPORT_CONFIG_UART,
    .device_name   = "com.apple.uart.bluetooth", // informational only, the ctl driver ignores it
    .baudrate_init = 3000000,
    .baudrate_main = 0,
    .flowcontrol   = BTSTACK_UART_FLOWCONTROL_ON,
    .parity        = BTSTACK_UART_PARITY_OFF,
};

static void quit_handler(btstack_timer_source_t * ts);

static found_t * find_dev(const bd_addr_t addr)
{
    for (int i = 0; i < found_count; i++)
        if (bd_addr_cmp(found[i].addr, addr) == 0) return &found[i];
    return NULL;
}

static void start_inquiry(void)
{
    found_count = 0;
    name_index = -1;
    printf("[scan] inquiry start (%d x 1.28 s)\n", INQUIRY_UNITS);
    gap_inquiry_start(INQUIRY_UNITS);
}

static void request_next_name(void)
{
    while (++name_index < found_count) {
        found_t * d = &found[name_index];
        if (d->have_name || d->name_done) continue;
        printf("[scan] name request %s\n", bd_addr_to_str(d->addr));
        gap_remote_name_request(d->addr, d->page_scan_repetition_mode, d->clock_offset | 0x8000);
        return;
    }
    printf("[scan] round done: %d device(s)\n", found_count);
    if (scan_enabled) start_inquiry();
}

static void handle_inquiry_result(uint8_t * packet)
{
    bd_addr_t addr;
    gap_event_inquiry_result_get_bd_addr(packet, addr);
    found_t * d = find_dev(addr);
    if (!d) {
        if (found_count >= MAX_DEVICES) return;
        d = &found[found_count++];
        memset(d, 0, sizeof *d);
        bd_addr_copy(d->addr, addr);
    }
    d->cod = gap_event_inquiry_result_get_class_of_device(packet);
    d->page_scan_repetition_mode = gap_event_inquiry_result_get_page_scan_repetition_mode(packet);
    d->clock_offset = gap_event_inquiry_result_get_clock_offset(packet);
    d->rssi = gap_event_inquiry_result_get_rssi_available(packet) ? gap_event_inquiry_result_get_rssi(packet) : 0;
    if (gap_event_inquiry_result_get_name_available(packet)) {
        int len = gap_event_inquiry_result_get_name_len(packet);
        if (len > 248) len = 248;
        memcpy(d->name, gap_event_inquiry_result_get_name(packet), (size_t) len);
        d->name[len] = 0;
        d->have_name = 1;
    }
    printf("[scan] found %s cod=0x%06x rssi=%d name=\"%s\"\n", bd_addr_to_str(d->addr), (unsigned) d->cod, d->rssi, d->have_name ? d->name : "?");
}

static void packet_handler(uint8_t packet_type, uint16_t channel, uint8_t * packet, uint16_t size)
{
    (void) channel;
    (void) size;
    if (packet_type != HCI_EVENT_PACKET) return;

    switch (hci_event_packet_get_type(packet)) {
    case BTSTACK_EVENT_POWERON_FAILED:
        printf("POWERON FAILED: HCI did not come up. Is BTServer still loaded?\n");
        exit(2);
        break;
    case BTSTACK_EVENT_STATE:
        switch (btstack_event_state_get_state(packet)) {
        case HCI_STATE_WORKING: {
            bd_addr_t addr;
            gap_local_bd_addr(addr);
            printf("BTstack up and running on %s\n", bd_addr_to_str(addr));
            printf("[gap] name=\"%s\" cod=0x%06x discoverable+connectable\n", local_name, COD_AUDIO_SINK);
            if (scan_enabled) start_inquiry();
            break;
        }
        case HCI_STATE_OFF:
            printf("HCI off, bye\n");
            exit(0);
            break;
        default:
            break;
        }
        break;
    case GAP_EVENT_INQUIRY_RESULT:
        handle_inquiry_result(packet);
        break;
    case GAP_EVENT_INQUIRY_COMPLETE:
        printf("[scan] inquiry complete status=%u\n", gap_event_inquiry_complete_get_status(packet));
        request_next_name();
        break;
    case HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE: {
        bd_addr_t addr;
        hci_event_remote_name_request_complete_get_bd_addr(packet, addr);
        found_t * d = find_dev(addr);
        uint8_t status = hci_event_remote_name_request_complete_get_status(packet);
        if (d) {
            d->name_done = 1;
            if (status == 0) {
                strncpy(d->name, hci_event_remote_name_request_complete_get_remote_name(packet), sizeof d->name - 1);
                d->name[sizeof d->name - 1] = 0;
                d->have_name = 1;
            }
            printf("[scan] name %s status=%u \"%s\"\n", bd_addr_to_str(addr), status, d->have_name ? d->name : "?");
        }
        request_next_name();
        break;
    }
    case HCI_EVENT_CONNECTION_REQUEST: {
        bd_addr_t addr;
        hci_event_connection_request_get_bd_addr(packet, addr);
        printf("[conn] incoming request from %s cod=0x%06x\n", bd_addr_to_str(addr), (unsigned) hci_event_connection_request_get_class_of_device(packet));
        if (until_request && !grace_armed) {
            // got what we waited for; linger so the rest of the attempt (pairing, SDP) shows in the log, then exit
            grace_armed = 1;
            printf("[conn] request seen, exiting in 15 s\n");
            btstack_run_loop_set_timer_handler(&grace_timer, &quit_handler);
            btstack_run_loop_set_timer(&grace_timer, 15000);
            btstack_run_loop_add_timer(&grace_timer);
        }
        break;
    }
    case HCI_EVENT_CONNECTION_COMPLETE: {
        bd_addr_t addr;
        hci_event_connection_complete_get_bd_addr(packet, addr);
        printf("[conn] complete %s status=%u handle=0x%04x\n", bd_addr_to_str(addr), hci_event_connection_complete_get_status(packet),
               hci_event_connection_complete_get_connection_handle(packet));
        break;
    }
    case HCI_EVENT_DISCONNECTION_COMPLETE:
        printf("[conn] disconnect handle=0x%04x reason=0x%02x\n", hci_event_disconnection_complete_get_connection_handle(packet),
               hci_event_disconnection_complete_get_reason(packet));
        break;
    default:
        break;
    }
}

static void quit_handler(btstack_timer_source_t * ts)
{
    (void) ts;
    printf("time up, powering off\n");
    scan_enabled = 0;
    hci_power_control(HCI_POWER_OFF);
}

static void on_sigint(void)
{
    printf("SIGINT, powering off\n");
    scan_enabled = 0;
    hci_power_control(HCI_POWER_OFF);
}

int main(int argc, const char * argv[])
{
    int seconds = argc > 1 ? atoi(argv[1]) : 60;
    if (seconds < 5) seconds = 5;
    const char * e;
    if ((e = getenv("BTSINK_NAME")) && *e) local_name = e;
    if ((e = getenv("BTSINK_SCAN")) && *e == '0') scan_enabled = 0;
    if ((e = getenv("BTSINK_UNTIL_REQUEST")) && *e == '1') {
        // stay passive (own inquiry hurts discoverability) and wait for someone to connect; argv[1] is the safety cap
        until_request = 1;
        scan_enabled = 0;
        if (argc <= 1) seconds = 600;
    }
    if ((e = getenv("BTSINK_SCAN")) && *e == '1') scan_enabled = 1;
    if ((e = getenv("BTSINK_BAUD")) && atoi(e) > 0) transport_config.baudrate_init = (uint32_t) atoi(e);
    setvbuf(stdout, NULL, _IOLBF, 0);

    btstack_memory_init();
    btstack_run_loop_init(btstack_run_loop_posix_get_instance());
    if ((e = getenv("BTSINK_HCIDUMP")) && *e == '1') hci_dump_init(hci_dump_posix_stdout_get_instance());

    hci_init(hci_transport_h4_instance_for_uart(btstack_uart_ctl_instance()), &transport_config);
    l2cap_init();

    hci_event_callback_registration.callback = &packet_handler;
    hci_add_event_handler(&hci_event_callback_registration);

    gap_set_local_name(local_name);
    gap_set_class_of_device(COD_AUDIO_SINK);
    gap_discoverable_control(1);
    gap_connectable_control(1);

    signal(SIGINT, (void (*)(int)) on_sigint);

    btstack_run_loop_set_timer_handler(&quit_timer, &quit_handler);
    btstack_run_loop_set_timer(&quit_timer, (uint32_t) seconds * 1000);
    btstack_run_loop_add_timer(&quit_timer);

    hci_power_control(HCI_POWER_ON);
    btstack_run_loop_execute();
    return 0;
}
