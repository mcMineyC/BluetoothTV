#ifndef BTSINK_CHIP_FW_H
#define BTSINK_CHIP_FW_H

// Broadcom patch-RAM firmware set, generated at build time by tools/hcd_table.py from out/hcd/ (BlueTool's blobs).
typedef struct {
    const char *          desc;     // the blob's own description: "BCM4334B1 37.4 MHz Monopoly OS"
    const unsigned char * data;     // HCI command records: opcode (le16), length, parameters
    unsigned int          len;
} chip_fw_t;

extern const chip_fw_t    chip_fw[];
extern const unsigned int chip_fw_count;

#endif
