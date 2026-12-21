#ifndef BTSINK_DEVICE_CTL_H
#define BTSINK_DEVICE_CTL_H

#include "bluetooth.h"

// S10: device management for the UI (BluetoothTV appliance).
//  - power on/off (soft: the controller stays up, but the box is neither connectable nor discoverable
//    and every link is dropped), discoverable on/off, local name, pairing mode
//  - scanning on demand with a lease: the UI sends `scan start` every few seconds while its device list is
//    on screen; without a renewal the inquiry stops by itself after SCAN_LEASE_S
//  - pair / connect / disconnect / forget
//  - pairing approval: incoming and outgoing pairings wait for `pair-accept`/`pair-reject` from the UI
//    (numeric comparison, or just-works confirmation); legacy PIN pairing uses a random PIN shown on the TV
// Files in <state_dir>:
//  - bluetooth.json  state for the UI, rewritten atomically on every change
//  - btsink.conf     persisted settings: power, discoverable, pairing, name
//  - devices.tsv     names and classes of devices we have seen (address, class, name)
// Commands arrive through the media_ctl FIFO (btsink.cmd); device_ctl_command() takes the ones it knows.

void        device_ctl_setup(const char * state_dir, const char * default_name);   // before power on
void        device_ctl_working(void);                     // HCI_STATE_WORKING: bonded list, apply power/scan settings
int         device_ctl_command(char * line);              // 1 if the command was ours
void        device_ctl_a2dp_signalling(bd_addr_t addr, uint8_t status);   // from a2dp.c, both directions
void        device_ctl_streaming(int on);                 // from a2dp.c: stream started (1) / suspended, stopped, released (0)
void        device_ctl_scan_forever(void);                // BTSINK_SCAN=1: scan without a lease (tests)
void        device_ctl_shutdown(void);
const char *device_ctl_local_name(void);

#endif
