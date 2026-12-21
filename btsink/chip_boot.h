#ifndef BTSINK_CHIP_BOOT_H
#define BTSINK_CHIP_BOOT_H

// Power-cycle the BCM4334 and load its firmware patch (replaces "BlueTool -F boot", see chip_boot.c).
// Call before hci_init(); BTServer must not hold the ctl. 0 = booted, -1 = failed (details printed).
// dir: where firmware.hcd is (chip_fw.h).
int chip_boot(const char * dir);

#endif
