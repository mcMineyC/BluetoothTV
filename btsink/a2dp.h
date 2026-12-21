#ifndef BTSINK_A2DP_H
#define BTSINK_A2DP_H

// Registers SDP + A2DP sink (SBC) + AVDTP. Call after l2cap_init() and before hci_power_control(ON).
void a2dp_setup(void);

#endif
