/*
 * chip_fw.c: gets the Bluetooth firmware out of Apple's BlueTool, on the box (S8).
 *
 * BlueTool carries the patch-RAM files of every module Apple used (86 blobs, 55 distinct, in the 8.4.x one). Each is
 * a chain of HCI commands, [opcode lo] [0xFC] [length] [parameters], that ends with 0xFC4E Launch_RAM (4 bytes),
 * and describes itself in plain text: "BCM4334B1 37.4 MHz Monopoly OS" (chip, crystal, module, module vendor).
 *
 * BlueTool chooses by board and module vendor; the same facts are published by the Wi-Fi driver of the combo module:
 * AppleBCMWLANCore "module-instance" ("monopoly") and "vendor-id" ("USI"). We take the blob whose description names
 * that module (and that vendor, when the module has several). On this unit that is the one a trace showed BlueTool
 * loading (73221 bytes at file offset 0x1aa411).
 *
 * "make -C app install" runs "btsink extract-fw" once; chip_boot.c loads the saved file on every start. If the file
 * is missing or damaged, the firmware is read from BlueTool directly.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "chip_fw.h"

#define BLUETOOL        "/usr/sbin/BlueTool"
#define FW_NAME         "firmware.hcd"
#define FW_MAX_SIZE     (512 * 1024)
#define MIN_RECORDS     5

// IOKit (no headers in the SDK): only what the module lookup needs.
typedef mach_port_t io_object_t;
extern CFMutableDictionaryRef IOServiceMatching(const char * class_name);
extern io_object_t IOServiceGetMatchingService(mach_port_t master, CFDictionaryRef matching);   // consumes matching
extern CFTypeRef IORegistryEntrySearchCFProperty(io_object_t entry, const char * plane, CFStringRef key,
                                                 CFAllocatorRef allocator, uint32_t options);
extern kern_return_t IOObjectRelease(io_object_t object);

// ---- finding the blobs ----

// Length of the record chain that starts at p, or 0 if it is not a complete firmware.
static unsigned int chain_len(const unsigned char * p, unsigned int avail)
{
    unsigned int off = 0, records = 0;
    while (off + 3 <= avail && p[off + 1] == 0xfc) {
        unsigned int len = p[off + 2];
        int last = p[off] == 0x4e;
        if (off + 3 + len > avail) return 0;
        off += 3 + len;
        records++;
        if (last) return len == 4 && records >= MIN_RECORDS ? off : 0;
    }
    return 0;
}

// The first run of "BCM" plus at least 9 printable characters.
static void describe(chip_fw_t * fw)
{
    fw->desc[0] = 0;
    for (unsigned int i = 0; i + 12 <= fw->len; i++) {
        if (memcmp(fw->data + i, "BCM", 3) != 0) continue;
        unsigned int n = 3;
        while (i + n < fw->len && fw->data[i + n] >= 0x20 && fw->data[i + n] <= 0x7e) n++;
        if (n < 12) continue;
        while (n > 0 && fw->data[i + n - 1] == ' ') n--;
        if (n > sizeof fw->desc - 1) n = sizeof fw->desc - 1;
        memcpy(fw->desc, fw->data + i, n);
        fw->desc[n] = 0;
        return;
    }
}

int chip_fw_scan(const unsigned char * image, unsigned int size, chip_fw_t * out, int max)
{
    int n = 0;
    for (unsigned int i = 0; i + 3 <= size && n < max;) {
        unsigned int len = image[i + 1] == 0xfc && (image[i] == 0x2e || image[i] == 0x4c) ? chain_len(image + i, size - i) : 0;
        if (!len) { i++; continue; }
        int dup = 0;
        for (int k = 0; k < n && !dup; k++) dup = out[k].len == len && memcmp(out[k].data, image + i, len) == 0;
        if (!dup) {
            out[n].data = image + i;
            out[n].len = len;
            describe(&out[n++]);
        }
        i += len;
    }
    return n;
}

// ---- which firmware ----

// A string property of the Wi-Fi driver (the BT and Wi-Fi share one module). CFString or NUL-terminated CFData.
static int wlan_property(const char * key, char * out, size_t cap)
{
    static const char * classes[] = { "AppleBCMWLANCore", "AppleBCMWLANBusInterfaceHSIC", "AppleBCMWLANBusInterfaceSDIO" };
    CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
    int r = -1;
    for (unsigned i = 0; i < sizeof classes / sizeof classes[0] && r < 0; i++) {
        io_object_t w = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching(classes[i]));
        if (!w) continue;
        CFTypeRef v = IORegistryEntrySearchCFProperty(w, "IOService", k, kCFAllocatorDefault, 3 /* recursively, parents */);
        IOObjectRelease(w);
        if (!v) continue;
        if (CFGetTypeID(v) == CFStringGetTypeID() && CFStringGetCString(v, out, (CFIndex) cap, kCFStringEncodingUTF8)) r = 0;
        else if (CFGetTypeID(v) == CFDataGetTypeID() && CFDataGetLength(v) > 0) {
            size_t n = (size_t) CFDataGetLength(v) < cap - 1 ? (size_t) CFDataGetLength(v) : cap - 1;
            CFDataGetBytes(v, CFRangeMake(0, (CFIndex) n), (UInt8 *) out);
            out[n] = 0;
            r = 0;
        }
        CFRelease(v);
    }
    CFRelease(k);
    return r;
}

static void lower(char * s) { for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s += 32; }

// Vendor spellings: the driver says "USI", "Murata", "Taiyo", ...; the blobs say "USI", "Murata", "MUR", "TY", ...
static const char * vendor_key(const char * v)
{
    if (!strcmp(v, "murata") || !strcmp(v, "mur")) return "mur";
    if (!strcmp(v, "taiyo") || !strcmp(v, "ty")) return "ty";
    return v;
}

// 1 if the description has a word equal to w, or (4+ letters) one is a prefix of the other ("cent"/"centennial")
static int desc_has(const char * desc, const char * w, int vendor)
{
    char buf[96], * save = NULL;
    snprintf(buf, sizeof buf, "%s", desc);
    lower(buf);
    for (char * t = strtok_r(buf, " _", &save); t; t = strtok_r(NULL, " _", &save)) {
        if (vendor) { if (!strcmp(vendor_key(t), vendor_key(w))) return 1; continue; }
        size_t a = strlen(t), b = strlen(w);
        if (!strcmp(t, w) || (a >= 4 && b >= 4 && !strncmp(t, w, a < b ? a : b))) return 1;
    }
    return 0;
}

// The blob for this unit's module, or NULL.
static const chip_fw_t * choose(const chip_fw_t * fw, int count)
{
    char module[64] = "", vendor[64] = "";
    if (wlan_property("module-instance", module, sizeof module) < 0) {
        printf("[fw] no module-instance from the Wi-Fi driver: cannot choose firmware (set BTSINK_HCD)\n");
        return NULL;
    }
    wlan_property("vendor-id", vendor, sizeof vendor);
    lower(module);
    lower(vendor);
    const chip_fw_t * hit[8];
    int n = 0, nv = 0;
    for (int i = 0; i < count && n < 8; i++) if (desc_has(fw[i].desc, module, 0)) hit[n++] = &fw[i];
    if (n > 1 && vendor[0]) {               // several variants of the module: keep the one from this vendor
        for (int i = 0; i < n; i++) if (desc_has(hit[i]->desc, vendor, 1)) hit[nv++] = hit[i];
        n = nv;
    }
    printf("[fw] module \"%s\", vendor \"%s\": %d matching firmware(s)\n", module, vendor, n);
    if (n == 1) return hit[0];
    for (int i = 0; i < count; i++) if (desc_has(fw[i].desc, module, 0)) printf("[fw]   candidate: %s\n", fw[i].desc);
    printf("[fw] cannot choose firmware (set BTSINK_HCD=<file.hcd>)\n");
    return NULL;
}

// ---- where it comes from ----

static const chip_fw_t * from_bluetool(void)
{
    static chip_fw_t blobs[CHIP_FW_MAX];
    const char * path = getenv("BTSINK_BLUETOOL");
    if (!path || !*path) path = BLUETOOL;
    int f = open(path, O_RDONLY);
    struct stat st;
    if (f < 0 || fstat(f, &st) != 0 || st.st_size <= 0) {
        printf("[fw] %s: %s\n", path, strerror(errno));
        if (f >= 0) close(f);
        return NULL;
    }
    // stays mapped: the result points into it
    const unsigned char * image = mmap(NULL, (size_t) st.st_size, PROT_READ, MAP_PRIVATE, f, 0);
    close(f);
    if (image == MAP_FAILED) { printf("[fw] mmap %s: %s\n", path, strerror(errno)); return NULL; }
    int n = chip_fw_scan(image, (unsigned int) st.st_size, blobs, CHIP_FW_MAX);
    printf("[fw] %s: %d distinct firmwares\n", path, n);
    return n ? choose(blobs, n) : NULL;
}

static const chip_fw_t * from_file(const char * path, int whole_chain)
{
    static unsigned char buf[FW_MAX_SIZE];
    static chip_fw_t fw;
    FILE * f = fopen(path, "rb");
    if (!f) { printf("[fw] %s: %s\n", path, strerror(errno)); return NULL; }
    fw.len = (unsigned int) fread(buf, 1, sizeof buf, f);
    fclose(f);
    fw.data = buf;
    if (whole_chain && (fw.len == 0 || chain_len(buf, fw.len) != fw.len)) {
        printf("[fw] %s is not a complete firmware (%u bytes)\n", path, fw.len);
        return NULL;
    }
    describe(&fw);
    printf("[fw] %s: %s (%u bytes)\n", path, fw.desc, fw.len);
    return &fw;
}

int chip_fw_install(const char * dir)
{
    const chip_fw_t * fw = from_bluetool();
    if (!fw) return -1;
    char path[512], tmp[520];
    snprintf(path, sizeof path, "%s/" FW_NAME, dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE * f = fopen(tmp, "wb");
    if (!f) { printf("[fw] %s: %s\n", tmp, strerror(errno)); return -1; }
    int good = fwrite(fw->data, 1, fw->len, f) == fw->len;
    good = fclose(f) == 0 && good;
    if (!good || rename(tmp, path) != 0) {
        printf("[fw] writing %s: %s\n", path, strerror(errno));
        unlink(tmp);
        return -1;
    }
    printf("[fw] saved %s: %s (%u bytes)\n", path, fw->desc, fw->len);
    return 0;
}

const chip_fw_t * chip_fw_get(const char * dir, int * forced)
{
    const char * hcd = getenv("BTSINK_HCD");
    *forced = hcd && *hcd;
    if (*forced) return from_file(hcd, 0);
    char path[512];
    snprintf(path, sizeof path, "%s/" FW_NAME, dir);
    const chip_fw_t * fw = from_file(path, 1);
    return fw ? fw : from_bluetool();
}
