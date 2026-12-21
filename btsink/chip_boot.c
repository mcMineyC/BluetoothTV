/*
 * chip_boot.c: boot the BCM4334 ourselves, in place of "BlueTool -F boot" (S8).
 *
 * The sequence is the one BlueTool runs on this Apple TV, traced with tools/trace.c on 2026-12-21
 * (out/recon/60-bluetool-boot-trace.txt):
 *
 *   ctl socket at 115200 baud, /dev/btwake held
 *   power cycle: /dev/btpoweroff held open 225 ms (open = power off, close = power on), then ~190 ms
 *   HCI_Reset                                  at 115200
 *   0xFC18 Update_UART_Baud_Rate 3000000       then the host to 3 Mbaud
 *   Read_Local_Version
 *   0xFC2E Download_Minidriver
 *   n x 0xFC4C Write_RAM, 0xFC4E Launch_RAM    the patch RAM records of the HCD (435 + 1 on this unit, 73 kB)
 *   host back to 115200 (the patched firmware restarts at 115200), ~280 ms
 *   0xFC18 3000000                             then the host to 3 Mbaud
 *   0xFC01 Write_BD_ADDR                       from the device tree (IODeviceTree "local-mac-address")
 *   0xFC27 Set_Sleep_Mode                      BlueTool's parameters, kept so the chip state matches
 *
 * BlueTool also writes the local name "Apple-TV"; BTstack sets our own name, so that step is left out.
 *
 * Which HCD, and where it comes from: chip_fw.c.
 * Every command waits for its Command Complete. Then the socket and wake are closed and BTstack opens the
 * ctl again at 3 Mbaud (btstack_uart_ctl.c) and starts with its own HCI_Reset, which keeps patch RAM and address.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "chip_boot.h"
#include "chip_fw.h"

#define CTL_SYSPROTO_CONTROL  2
#define CTL_CTLIOCGINFO       0xc0644e03UL
#define CTL_TIOCSETA          0x802c7414UL
#define BAUD_ROM              115200
#define BAUD_RUN              3000000


// IOKit (no headers in the SDK): only what the device-tree lookup needs.
typedef mach_port_t io_object_t;
extern CFMutableDictionaryRef IOServiceNameMatching(const char * name);
extern io_object_t IOServiceGetMatchingService(mach_port_t master, CFDictionaryRef matching);   // consumes matching
extern CFTypeRef IORegistryEntrySearchCFProperty(io_object_t entry, const char * plane, CFStringRef key,
                                                 CFAllocatorRef allocator, uint32_t options);
extern kern_return_t IOObjectRelease(io_object_t object);

static int fd = -1, wake_fd = -1;

static void msleep(int ms) { usleep((useconds_t) ms * 1000); }

static int set_baud(uint32_t baud)
{
    uint32_t t[11] = { 5 /* IGNBRK|IGNPAR */, 0, 0x38b00 /* CS8|CREAD|CLOCAL|CRTSCTS */, 0, 0, 0, 0, 0, 1 /* VMIN */, baud, baud };
    if (setsockopt(fd, CTL_SYSPROTO_CONTROL, CTL_TIOCSETA, t, sizeof t) == 0) return 0;
    printf("[boot] set baud %u: %s\n", (unsigned) baud, strerror(errno));
    return -1;
}

static int open_ctl(void)
{
    struct { uint32_t id; char name[96]; } ci;
    struct { uint8_t len, family; uint16_t sysaddr; uint32_t id, unit, reserved[5]; } sc;
    fd = socket(32 /* PF_SYSTEM */, SOCK_STREAM, CTL_SYSPROTO_CONTROL);
    if (fd < 0) { printf("[boot] socket: %s\n", strerror(errno)); return -1; }
    memset(&ci, 0, sizeof ci);
    strcpy(ci.name, "com.apple.uart.bluetooth");
    memset(&sc, 0, sizeof sc);
    if (ioctl(fd, CTL_CTLIOCGINFO, &ci) != 0) { printf("[boot] CTLIOCGINFO: %s\n", strerror(errno)); return -1; }
    sc.len = sizeof sc; sc.family = 32; sc.sysaddr = 2; sc.id = ci.id; sc.unit = 0;
    if (connect(fd, (struct sockaddr *) &sc, sizeof sc) != 0) {
        printf("[boot] connect: %s%s\n", strerror(errno), errno == EBUSY ? " (BTServer still loaded?)" : "");
        return -1;
    }
    return set_baud(BAUD_ROM);
}

static int read_byte(uint8_t * b, int timeout_ms)
{
    fd_set rs;
    FD_ZERO(&rs);
    FD_SET(fd, &rs);
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    if (select(fd + 1, &rs, NULL, NULL, &tv) <= 0) return -1;
    return read(fd, b, 1) == 1 ? 0 : -1;
}

static int read_n(uint8_t * p, int n, int timeout_ms)
{
    for (int i = 0; i < n; i++) if (read_byte(p + i, timeout_ms) < 0) return -1;
    return 0;
}

// Sends one HCI command (opcode + params) and waits for its Command Complete (or a failing Command Status).
// Returns the status byte, or -1 on timeout. ret/ret_len: return parameters after the status, if wanted.
static int command(uint16_t opcode, const uint8_t * params, uint8_t plen, int timeout_ms, uint8_t * ret, int ret_len)
{
    uint8_t pkt[260] = { 0x01, (uint8_t) opcode, (uint8_t) (opcode >> 8), plen };
    memcpy(pkt + 4, params, plen);
    for (int off = 0, len = 4 + plen; off < len;) {
        ssize_t n = write(fd, pkt + off, len - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { printf("[boot] write 0x%04x: %s\n", opcode, strerror(errno)); return -1; }
        off += n;
    }
    for (;;) {
        uint8_t h[3], ev[255];
        if (read_n(h, 1, timeout_ms) < 0) break;
        if (h[0] != 0x04) continue;                                  // not an event: skip
        if (read_n(h + 1, 2, timeout_ms) < 0 || read_n(ev, h[2], timeout_ms) < 0) break;
        if (h[1] == 0x0e && h[2] >= 4 && (ev[1] | ev[2] << 8) == opcode) {          // Command Complete
            if (ret) memcpy(ret, ev + 4, ret_len < h[2] - 4 ? ret_len : h[2] - 4);
            return ev[3];
        }
        if (h[1] == 0x0f && h[2] >= 4 && (ev[2] | ev[3] << 8) == opcode && ev[0]) return ev[0];   // Command Status error
    }
    printf("[boot] no answer to 0x%04x\n", opcode);
    return -1;
}

static int ok(const char * what, int st)
{
    if (st == 0) return 1;
    printf("[boot] %s failed: %s %d\n", what, st < 0 ? "timeout" : "status", st);
    return 0;
}

// BD_ADDR from the device tree, as BlueTool's "bcm -A" does. In the order it is printed (6C:94:...).
static int devicetree_bd_addr(uint8_t out[6])
{
    io_object_t s = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceNameMatching("bluetooth"));
    if (!s) return -1;
    CFTypeRef v = IORegistryEntrySearchCFProperty(s, "IODeviceTree", CFSTR("local-mac-address"), kCFAllocatorDefault, 0);
    IOObjectRelease(s);
    int r = -1;
    if (v && CFGetTypeID(v) == CFDataGetTypeID() && CFDataGetLength(v) >= 6) {
        CFDataGetBytes(v, CFRangeMake(0, 6), out);
        r = 0;
    }
    if (v) CFRelease(v);
    return r;
}

// ROM LMP subversion -> chip, for a sanity check against the chosen blob. Only values seen on real units.
static const struct { uint16_t lmp_subversion; const char * chip; } rom_chips[] = {
    { 0x410d, "BCM4334B1" },                // Apple TV 3 (J33iAP), 2026-12-21
};

static int baud_up(void)
{
    static const uint8_t p[] = { 0x00, 0x00, BAUD_RUN & 0xff, (BAUD_RUN >> 8) & 0xff, (BAUD_RUN >> 16) & 0xff, BAUD_RUN >> 24 };
    if (!ok("baud 3000000", command(0xfc18, p, sizeof p, 1000, NULL, 0))) return -1;
    if (set_baud(BAUD_RUN) < 0) return -1;
    msleep(300);                        // BlueTool waits ~300 ms before the first command at the new rate
    return 0;
}

static int boot(const char * dir)
{
    int forced = 0;
    const chip_fw_t * fw = chip_fw_get(dir, &forced);
    if (!fw) return -1;

    // power cycle
    int pfd = open("/dev/btpoweroff", O_RDONLY);
    if (pfd < 0) { printf("[boot] open /dev/btpoweroff: %s\n", strerror(errno)); return -1; }
    msleep(225);
    close(pfd);
    msleep(200);

    if (!ok("HCI_Reset", command(0x0c03, NULL, 0, 2000, NULL, 0))) return -1;
    if (baud_up() < 0) return -1;
    uint8_t ver[8] = { 0 };
    if (!ok("Read_Local_Version", command(0x1001, NULL, 0, 1000, ver, sizeof ver))) return -1;
    uint16_t sub = ver[6] | ver[7] << 8;
    printf("[boot] ROM: HCI %u rev 0x%02x%02x LMP subversion 0x%04x\n", ver[0], ver[2], ver[1], sub);
    for (unsigned i = 0; i < sizeof rom_chips / sizeof rom_chips[0]; i++) {
        size_t cl = strlen(rom_chips[i].chip);
        if (rom_chips[i].lmp_subversion == sub && !forced && strncmp(fw->desc, rom_chips[i].chip, cl) != 0) {
            printf("[boot] chip is %s but the firmware is for \"%s\": not loading it\n", rom_chips[i].chip, fw->desc);
            return -1;
        }
    }

    if (!ok("Download_Minidriver", command(0xfc2e, NULL, 0, 1000, NULL, 0))) return -1;
    msleep(50);
    // the HCD is a list of HCI commands: opcode (le16), length, parameters. The last one is Launch_RAM.
    unsigned int off = 0, records = 0;
    const unsigned char * hcd = fw->data;
    while (off + 3 <= fw->len) {
        uint16_t op = hcd[off] | hcd[off + 1] << 8;
        uint8_t len = hcd[off + 2];
        if (off + 3 + len > fw->len) { printf("[boot] HCD truncated at %u\n", off); return -1; }
        int st = command(op, hcd + off + 3, len, 1000, NULL, 0);
        if (st != 0) { printf("[boot] HCD record %u (0x%04x) failed: %d\n", records, op, st); return -1; }
        off += 3 + len;
        records++;
        if (op == 0xfc4e) break;
    }
    printf("[boot] firmware loaded: %u records, %u bytes\n", records, off);
    msleep(280);                        // the patched firmware restarts at the ROM baud rate
    if (set_baud(BAUD_ROM) < 0) return -1;
    msleep(280);
    if (baud_up() < 0) return -1;

    uint8_t a[6];
    if (devicetree_bd_addr(a) == 0) {
        uint8_t le[6] = { a[5], a[4], a[3], a[2], a[1], a[0] };
        if (!ok("Write_BD_ADDR", command(0xfc01, le, 6, 1000, NULL, 0))) return -1;
        printf("[boot] address %02X:%02X:%02X:%02X:%02X:%02X (device tree)\n", a[0], a[1], a[2], a[3], a[4], a[5]);
    } else {
        printf("[boot] no local-mac-address in the device tree: keeping the chip's own address\n");
    }
    static const uint8_t sleep_mode[] = { 0x01, 0x00, 0x00, 0x01, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01 };
    if (!ok("Set_Sleep_Mode", command(0xfc27, sleep_mode, sizeof sleep_mode, 1000, NULL, 0))) return -1;
    return 0;
}

int chip_boot(const char * dir)
{
    struct timeval t0, t1;
    gettimeofday(&t0, NULL);
    int r = open_ctl();
    if (r == 0) {
        wake_fd = open("/dev/btwake", O_RDONLY);         // held for the whole boot (open = BT_WAKE asserted)
        r = boot(dir);
    }
    if (wake_fd >= 0) close(wake_fd);
    if (fd >= 0) close(fd);
    wake_fd = fd = -1;
    gettimeofday(&t1, NULL);
    printf("[boot] %s in %ld ms\n", r == 0 ? "chip booted" : "chip boot FAILED",
           (long) ((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_usec - t0.tv_usec) / 1000));
    return r;
}
