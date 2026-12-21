/*
 * btsink_main.c: Apple TV 3 Bluetooth sink daemon.
 *
 * Stages S2-S7 (scan, pairing, A2DP sink, AVRCP, audio out) and S10 (device control for the UI, device_ctl.c).
 * See HANDOFF.md and docs/stages/.
 *
 *   btsink [seconds=60]
 *   btsink extract-fw      save this unit's Bluetooth firmware from BlueTool (chip_fw.c), then exit; run at install
 *
 * env: BTSINK_NAME     default local name (default "Apple TV (BT sink)"); a name set from the UI (btsink.conf) wins
 *      BTSINK_SCAN=1   inquiry loop without a lease (tests). Default: scan only while the UI asks for it
 *      BTSINK_UNTIL_REQUEST=1  passive, run until an incoming connection request, then exit 15 s later
 *                              (argv[1] = safety cap, default 600 s; BTSINK_SCAN=1 re-enables scanning)
 *      BTSINK_HCIDUMP=1  dump every HCI packet to stdout
 *      BTSINK_BAUD     UART baud (default 3000000)
 *
 * BTServer must be unloaded first (bt.sh btsink does that).
 */
#include <signal.h>
#include <stdint.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
#include "a2dp.h"
#include "media_ctl.h"
#include "state_sock.h"
#include "chip_boot.h"
#include "chip_fw.h"
#include "btstack_util.h"
#include "device_ctl.h"

// Class of Device: service class Rendering (0x20000) + Audio (0x200000), major Audio/Video (0x0400), minor Loudspeaker (0x14)
#define COD_AUDIO_SINK 0x200414u

static btstack_packet_callback_registration_t hci_event_callback_registration;
static btstack_timer_source_t                 quit_timer;
static btstack_timer_source_t                 grace_timer;
static int                                    until_request;
static int                                    grace_armed;
static const char *                           local_name = "Apple TV (BT sink)";

// pairing (S3 sink side, S4 source side). Link keys live in a TLV file (device_ctl.c) so bonds survive restarts.
static const char *                           state_dir = "/var/mobile/bt";
static bd_addr_t                              pair_target;
static int                                    pair_requested;
static btstack_timer_source_t                 bond_exit_timer;

static hci_transport_config_uart_t transport_config = {
    .type          = HCI_TRANSPORT_CONFIG_UART,
    .device_name   = "com.apple.uart.bluetooth", // informational only, the ctl driver ignores it
    .baudrate_init = 3000000,
    .baudrate_main = 0,
    .flowcontrol   = BTSTACK_UART_FLOWCONTROL_ON,
    .parity        = BTSTACK_UART_PARITY_OFF,
};

static void quit_handler(btstack_timer_source_t * ts);

// Bring-up watchdog (S8): if HCI does not come up after chip_boot(), BTstack would wait forever.
// Exit instead, so launchd restarts us and the chip is booted again.
static btstack_timer_source_t bringup_timer;
static int hci_up;
static void bringup_handler(btstack_timer_source_t * ts)
{
    (void) ts;
    if (hci_up) return;
    printf("HCI did not come up within 20 s, exiting (chip not booted?)\n");
    exit(3);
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
            hci_up = 1;
            printf("[gap] name=\"%s\" cod=0x%06x\n", device_ctl_local_name(), COD_AUDIO_SINK);
            device_ctl_working();
            if (pair_requested) {
                printf("[pair] we initiate: dedicated bonding with %s (put it in pairing mode)\n", bd_addr_to_str(pair_target));
                int r = gap_dedicated_bonding(pair_target, 0);
                if (r) printf("[pair] gap_dedicated_bonding returned %d\n", r);
            }
            break;
        }
        case HCI_STATE_OFF:
            printf("HCI off, bye\n");
            media_ctl_shutdown();
            device_ctl_shutdown();
            state_sock_close();
            exit(0);
            break;
        default:
            break;
        }
        break;
    case HCI_EVENT_CONNECTION_REQUEST: {
        bd_addr_t addr;
        hci_event_connection_request_get_bd_addr(packet, addr);
        printf("[conn] incoming request from %s cod=0x%06x\n", bd_addr_to_str(addr), (unsigned) hci_event_connection_request_get_class_of_device(packet));
        if (until_request && !grace_armed) {
            // got what we waited for; linger so the rest of the attempt (pairing, SDP) shows in the log, then exit
            grace_armed = 1;
            printf("[conn] request seen, exiting in 30 s (time to finish pairing)\n");
            btstack_run_loop_set_timer_handler(&grace_timer, &quit_handler);
            btstack_run_loop_set_timer(&grace_timer, 30000);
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
    case GAP_EVENT_PAIRING_STARTED: {
        bd_addr_t addr;
        gap_event_pairing_started_get_bd_addr(packet, addr);
        printf("[pair] started with %s ssp=%u initiator=%u\n", bd_addr_to_str(addr), gap_event_pairing_started_get_ssp(packet),
               gap_event_pairing_started_get_initiator(packet));
        break;
    }
    case GAP_EVENT_PAIRING_COMPLETE: {
        bd_addr_t addr;
        gap_event_pairing_complete_get_bd_addr(packet, addr);
        printf("[pair] complete with %s status=0x%02x%s\n", bd_addr_to_str(addr), gap_event_pairing_complete_get_status(packet),
               gap_event_pairing_complete_get_status(packet) == 0 ? " (BONDED)" : " (FAILED)");
        break;
    }
    case HCI_EVENT_LINK_KEY_NOTIFICATION: {
        bd_addr_t addr;
        reverse_bd_addr(&packet[2], addr); // event layout: type, len, bd_addr(6, little endian), key(16), key type
        printf("[pair] link key issued for %s (stored in TLV)\n", bd_addr_to_str(addr));
        break;
    }
    case GAP_EVENT_DEDICATED_BONDING_COMPLETED: {
        bd_addr_t addr;
        gap_event_dedicated_bonding_completed_get_address(packet, addr);
        uint8_t st = gap_event_dedicated_bonding_completed_get_status(packet);
        printf("[pair] dedicated bonding with %s status=0x%02x%s\n", bd_addr_to_str(addr), st, st == 0 ? " (BONDED)" : " (FAILED)");
        if (!pair_requested) break;   // BTSINK_PAIR test mode exits after bonding; the UI's `pair` does not
        btstack_run_loop_set_timer_handler(&bond_exit_timer, &quit_handler);
        btstack_run_loop_set_timer(&bond_exit_timer, 3000);
        btstack_run_loop_add_timer(&bond_exit_timer);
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
    hci_power_control(HCI_POWER_OFF);
}

static void on_sigint(void)
{
    printf("SIGINT, powering off\n");
    hci_power_control(HCI_POWER_OFF);
}

int main(int argc, const char * argv[])
{
    if (argc > 1 && !strcmp(argv[1], "extract-fw")) {
        const char * dir = getenv("BTSINK_DIR");
        return chip_fw_install(dir && *dir ? dir : state_dir) == 0 ? 0 : 5;
    }
    // 0 = service mode: run until SIGINT/SIGTERM
    int seconds = argc > 1 ? atoi(argv[1]) : 60;
    if (seconds != 0 && seconds < 5) seconds = 5;
    const char * e;
    if ((e = getenv("BTSINK_NAME")) && *e) local_name = e;
    if ((e = getenv("BTSINK_UNTIL_REQUEST")) && *e == '1') {
        // stay passive (own inquiry hurts discoverability) and wait for someone to connect; argv[1] is the safety cap
        until_request = 1;
        if (argc <= 1) seconds = 600;
    }
    int scan_forever = (e = getenv("BTSINK_SCAN")) && *e == '1';
    if ((e = getenv("BTSINK_DIR")) && *e) state_dir = e;
    if ((e = getenv("BTSINK_PAIR")) && *e) {
        // S4: we initiate pairing with this BD_ADDR (xx:xx:xx:xx:xx:xx), then exit
        if (!sscanf_bd_addr(e, pair_target)) { printf("bad BTSINK_PAIR address '%s'\n", e); return 1; }
        pair_requested = 1;
        scan_forever = 0;
        until_request = 0;
    }
    if ((e = getenv("BTSINK_BAUD")) && atoi(e) > 0) transport_config.baudrate_init = (uint32_t) atoi(e);
    setvbuf(stdout, NULL, _IOLBF, 0);

    btstack_memory_init();
    btstack_run_loop_init(btstack_run_loop_posix_get_instance());
    if ((e = getenv("BTSINK_HCIDUMP")) && *e == '1') hci_dump_init(hci_dump_posix_stdout_get_instance());

    // Power-cycle the chip and load its firmware patch (was "BlueTool -F boot"). BTSINK_NOBOOT=1 skips it,
    // for a chip that is already up.
    if (!((e = getenv("BTSINK_NOBOOT")) && *e == '1') && chip_boot(state_dir) != 0) {
        printf("chip boot failed, exiting\n");
        return 4;
    }

    hci_init(hci_transport_h4_instance_for_uart(btstack_uart_ctl_instance()), &transport_config);
    l2cap_init();
    a2dp_setup();
    media_ctl_setup(state_dir);
    device_ctl_setup(state_dir, local_name);   // SSP/pairing policy, name, scan mode (persisted in btsink.conf)
    if (scan_forever) device_ctl_scan_forever();

    hci_event_callback_registration.callback = &packet_handler;
    hci_add_event_handler(&hci_event_callback_registration);

    gap_set_class_of_device(COD_AUDIO_SINK);

    signal(SIGINT, (void (*)(int)) on_sigint);
    signal(SIGTERM, (void (*)(int)) on_sigint);
    signal(SIGPIPE, SIG_IGN);

    if (seconds > 0) {
        btstack_run_loop_set_timer_handler(&quit_timer, &quit_handler);
        btstack_run_loop_set_timer(&quit_timer, (uint32_t) seconds * 1000);
        btstack_run_loop_add_timer(&quit_timer);
    } else {
        printf("service mode: running until SIGINT/SIGTERM\n");
    }

    btstack_run_loop_set_timer_handler(&bringup_timer, &bringup_handler);
    btstack_run_loop_set_timer(&bringup_timer, 20000);
    btstack_run_loop_add_timer(&bringup_timer);

    hci_power_control(HCI_POWER_ON);
    btstack_run_loop_execute();
    return 0;
}
