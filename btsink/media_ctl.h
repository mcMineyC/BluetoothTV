#ifndef BTSINK_MEDIA_CTL_H
#define BTSINK_MEDIA_CTL_H

#include "bluetooth.h"

// S6: AVRCP for the A2DP sink.
//  - controller (we -> phone): play/pause/next/prev, now-playing metadata, play status/position
//  - target (phone -> us): absolute volume, mapped to the AudioQueue gain
// Metadata channel for a UI (an app on the box, or anything over ssh):
//  - <state_dir>/nowplaying.json   rewritten atomically (tmp + rename) on every change, see write_state()
//  - <state_dir>/btsink.sock       socket: the same state pushed on change + the same commands (state_sock.h)
//  - <state_dir>/btsink.cmd        FIFO, one command per line:
//        play | pause | toggle | stop | next | prev | vol <0..127> | refresh
//        and the device commands of device_ctl.h (power, discoverable, pairing, name, scan, pair, connect,
//        disconnect, forget, pair-accept, pair-reject, state)
// Call media_ctl_setup() after a2dp_setup() (it registers SDP records), before power on.

void media_ctl_setup(const char * state_dir);
void media_ctl_a2dp_connected(bd_addr_t addr);    // from a2dp.c: connect AVRCP if the peer does not
void media_ctl_shutdown(void);                    // remove the FIFO, mark state disconnected

#endif
