#ifndef BTSINK_CHIP_FW_H
#define BTSINK_CHIP_FW_H

// The Broadcom patch-RAM firmware (HCD) for this unit's Bluetooth chip. It is not part of this repository or of
// the btsink binary: it is taken from Apple's BlueTool, which every Apple TV has in /usr/sbin (chip_fw.c).
typedef struct {
    char                  desc[96];     // the blob's own description: "BCM4334B1 37.4 MHz Monopoly OS"
    const unsigned char * data;         // HCI command records: opcode (le16), length, parameters
    unsigned int          len;
} chip_fw_t;

#define CHIP_FW_MAX 128

// Finds the distinct firmware blobs in a BlueTool image. Returns how many it stored in out (pointers into image).
int chip_fw_scan(const unsigned char * image, unsigned int size, chip_fw_t * out, int max);

// "btsink extract-fw": picks this unit's firmware from /usr/sbin/BlueTool (or $BTSINK_BLUETOOL) and saves it as
// <dir>/firmware.hcd. Does not touch the chip. 0 = saved, -1 = failed (details printed, an older file is kept).
int chip_fw_install(const char * dir);

// Firmware to load at boot: $BTSINK_HCD, else <dir>/firmware.hcd, else straight from BlueTool. NULL = none.
// *forced is set when it came from BTSINK_HCD (skip the chip check).
const chip_fw_t * chip_fw_get(const char * dir, int * forced);

#endif
