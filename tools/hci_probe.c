/*
 * hci_probe: talk HCI to the BCM4334 over the kernel control "com.apple.uart.bluetooth",
 * replicating exactly what BlueTool does (from out/recon/33-trace.txt):
 *
 *   1. socket(PF_SYSTEM=32, SOCK_STREAM, SYSPROTO_CONTROL=2)
 *   2. ioctl(CTLIOCGINFO 0xc0644e03, "com.apple.uart.bluetooth")        -> ctl_id 14
 *   3. connect(sockaddr_ctl{len 0x20, family 32, sysaddr 2, id, unit 0})
 *   4. getsockopt(level 2, TIOCGETA 0x402c7413) -> termios (9600 8N1 at connect)
 *      setsockopt(level 2, TIOCSETA 0x802c7414) -> raw, 8N1, CRTSCTS, 3,000,000 baud, VMIN=1
 *   5. open("/dev/btwake", O_RDONLY) and KEEP IT OPEN while talking (BT_WAKE asserted;
 *      closing it releases it). No ioctl/write was seen on that fd.
 *   6. H4 packets over the socket: 01 <opcode lo> <opcode hi> <len> <params>;
 *      replies 04 0e <len> 01 <opcode> <status> ... (HCI Command Complete)
 *
 * Only READ-ONLY HCI commands are sent (version, bd_addr, buffer size, features,
 * supported commands, local name). No HCI_Reset, no config writes.
 *
 *   hci_probe [unit=0] [reply-timeout-s=3] [baud=3000000]
 *
 * The control is exclusive: com.apple.BTServer must be unloaded first (bt.sh link does it).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#define PF_SYSTEM_        32
#define AF_SYSTEM_        32
#define SYSPROTO_CONTROL_ 2
#define AF_SYS_CONTROL_   2
#define CTLIOCGINFO_      0xc0644e03UL
#define TIOCGETA_         0x402c7413UL /* _IOR('t', 19, struct termios[44]) */
#define TIOCSETA_         0x802c7414UL /* _IOW('t', 20, struct termios[44]) */

struct ctl_info_ {
    uint32_t ctl_id;
    char ctl_name[96];
};

struct sockaddr_ctl_ {
    uint8_t sc_len;
    uint8_t sc_family;
    uint16_t ss_sysaddr;
    uint32_t sc_id;
    uint32_t sc_unit;
    uint32_t sc_reserved[5];
};

static void hexline(const char *tag, const uint8_t *b, int n)
{
    printf("%s(%d):", tag, n);
    for (int i = 0; i < n; i++) printf(" %02x", b[i]);
    printf("\n");
}

/* read exactly n bytes or give up after ms; returns bytes read */
static int rd(int s, uint8_t *p, int n, int ms)
{
    int got = 0;
    struct timeval end, now;
    gettimeofday(&end, NULL);
    end.tv_sec += ms / 1000;
    end.tv_usec += (ms % 1000) * 1000;
    if (end.tv_usec >= 1000000) { end.tv_sec++; end.tv_usec -= 1000000; }
    while (got < n) {
        gettimeofday(&now, NULL);
        struct timeval left;
        timersub(&end, &now, &left);
        if (left.tv_sec < 0) return got;
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(s, &rf);
        if (select(s + 1, &rf, NULL, NULL, &left) <= 0) return got;
        ssize_t k = recv(s, p + got, n - got, 0);
        if (k <= 0) {
            printf("  recv: %zd errno=%d (%s)\n", k, errno, strerror(errno));
            return got;
        }
        got += (int)k;
    }
    return got;
}

/* one H4 packet (type byte included); returns length, 0 on timeout */
static int read_packet(int s, uint8_t *b, int cap, int ms)
{
    if (rd(s, b, 1, ms) != 1) return 0;
    int hdr, plen;
    switch (b[0]) {
    case 0x04: hdr = 2; break; /* event: evt, len */
    case 0x02: hdr = 4; break; /* ACL: handle(2), len(2) */
    case 0x03: hdr = 3; break; /* SCO: handle(2), len(1) */
    default: return 1;         /* unknown type: report just the byte */
    }
    if (rd(s, b + 1, hdr, 500) != hdr) return 1 + hdr;
    plen = b[0] == 0x04 ? b[2] : b[0] == 0x02 ? (b[3] | (b[4] << 8)) : b[3];
    if (1 + hdr + plen > cap) plen = cap - 1 - hdr;
    int got = rd(s, b + 1 + hdr, plen, 500);
    return 1 + hdr + got;
}

static void decode(uint16_t op, const uint8_t *p, int n)
{
    if (n < 1) return;
    printf("    status=0x%02x\n", p[0]);
    if (p[0] != 0) return;
    switch (op) {
    case 0x1001:
        if (n >= 9)
            printf("    hci_ver=%d hci_rev=0x%04x lmp_ver=%d manuf=0x%04x%s lmp_subver=0x%04x\n", p[1], p[2] | (p[3] << 8), p[4],
                   p[5] | (p[6] << 8), (p[5] | (p[6] << 8)) == 15 ? " (Broadcom)" : "", p[7] | (p[8] << 8));
        break;
    case 0x1009:
        if (n >= 7) printf("    bd_addr=%02x:%02x:%02x:%02x:%02x:%02x\n", p[6], p[5], p[4], p[3], p[2], p[1]);
        break;
    case 0x1005:
        if (n >= 8)
            printf("    acl_max_len=%d sco_max_len=%d acl_packets=%d sco_packets=%d\n", p[1] | (p[2] << 8), p[3], p[4] | (p[5] << 8), p[6] | (p[7] << 8));
        break;
    case 0x1003:
        if (n >= 9) hexline("    features", p + 1, 8);
        break;
    case 0x1002:
        if (n >= 65) hexline("    supported_commands", p + 1, 64);
        break;
    case 0x0c14:
        printf("    local_name=\"%.*s\"\n", n - 1 > 248 ? 248 : n - 1, (const char *)p + 1);
        break;
    }
}

static int do_cmd(int s, uint16_t op, const char *name, int timeout_s)
{
    uint8_t cmd[4] = { 0x01, (uint8_t)(op & 0xff), (uint8_t)(op >> 8), 0x00 };
    printf("-> %s (opcode 0x%04x)\n", name, op);
    hexline("   send", cmd, 4);
    if (send(s, cmd, 4, 0) != 4) {
        printf("   send FAIL errno=%d (%s)\n", errno, strerror(errno));
        return -1;
    }
    for (int i = 0; i < 8; i++) {
        uint8_t b[600];
        int n = read_packet(s, b, sizeof b, timeout_s * 1000);
        if (n == 0) { printf("   no reply in %d s\n", timeout_s); return -1; }
        if (n > 48) { hexline("   recv", b, 48); printf("   ... (%d bytes total)\n", n); }
        else hexline("   recv", b, n);
        if (b[0] == 0x04 && b[1] == 0x0e && n >= 7 && (b[4] | (b[5] << 8)) == op) {
            decode(op, b + 6, n - 6);
            return 0;
        }
        if (b[0] == 0x04 && b[1] == 0x0f && n >= 7 && (b[5] | (b[6] << 8)) == op) {
            printf("    command status=0x%02x\n", b[3]);
            return b[3] ? -1 : 0;
        }
    }
    return -1;
}

static void show_termios(const char *tag, const uint32_t *t)
{
    printf("%s: iflag=%#x oflag=%#x cflag=%#x lflag=%#x vmin=%u ispeed=%u ospeed=%u\n", tag, t[0], t[1], t[2], t[3], t[8], t[9], t[10]);
}

int main(int argc, char **argv)
{
    uint32_t unit = argc > 1 ? (uint32_t)atoi(argv[1]) : 0;
    int tmo = argc > 2 ? atoi(argv[2]) : 3;
    uint32_t baud = argc > 3 ? (uint32_t)atoi(argv[3]) : 3000000;
    if (tmo < 1) tmo = 1;
    setvbuf(stdout, NULL, _IOLBF, 0);

    int s = socket(PF_SYSTEM_, SOCK_STREAM, SYSPROTO_CONTROL_);
    if (s < 0) { printf("socket FAIL errno=%d (%s)\n", errno, strerror(errno)); return 1; }
    struct ctl_info_ ci;
    memset(&ci, 0, sizeof ci);
    strncpy(ci.ctl_name, "com.apple.uart.bluetooth", sizeof ci.ctl_name - 1);
    if (ioctl(s, CTLIOCGINFO_, &ci) < 0) { printf("CTLIOCGINFO FAIL errno=%d (%s)\n", errno, strerror(errno)); return 1; }
    struct sockaddr_ctl_ sc;
    memset(&sc, 0, sizeof sc);
    sc.sc_len = sizeof sc;
    sc.sc_family = AF_SYSTEM_;
    sc.ss_sysaddr = AF_SYS_CONTROL_;
    sc.sc_id = ci.ctl_id;
    sc.sc_unit = unit;
    if (connect(s, (struct sockaddr *)&sc, sizeof sc) < 0) {
        printf("connect(ctl_id=%u unit=%u) FAIL errno=%d (%s)%s\n", ci.ctl_id, unit, errno, strerror(errno),
               errno == EBUSY ? "  <- BTServer still loaded? launchctl unload it" : "");
        return 2;
    }
    printf("connected ctl_id=%u unit=%u\n", ci.ctl_id, unit);

    uint32_t t[11];
    socklen_t tl = sizeof t;
    memset(t, 0, sizeof t);
    if (getsockopt(s, SYSPROTO_CONTROL_, TIOCGETA_, t, &tl) == 0) show_termios("termios at connect", t);
    else printf("getsockopt(TIOCGETA) FAIL errno=%d (%s)\n", errno, strerror(errno));

    /* exactly the 44 bytes BlueTool sends: IGNBRK|IGNPAR, raw, CS8|CREAD|CLOCAL|CRTSCTS, VMIN=1 */
    uint32_t want[11] = { 5, 0, 0x38b00, 0, 0, 0, 0, 0, 1, baud, baud };
    if (setsockopt(s, SYSPROTO_CONTROL_, TIOCSETA_, want, sizeof want) != 0) {
        printf("setsockopt(TIOCSETA) FAIL errno=%d (%s)\n", errno, strerror(errno));
        return 3;
    }
    tl = sizeof t;
    if (getsockopt(s, SYSPROTO_CONTROL_, TIOCGETA_, t, &tl) == 0) show_termios("termios after set", t);

    int wake = open("/dev/btwake", O_RDONLY);
    if (wake < 0) printf("open(/dev/btwake) FAIL errno=%d (%s) (continuing)\n", errno, strerror(errno));
    else printf("/dev/btwake held open (BT_WAKE asserted)\n");

    static const struct { uint16_t op; const char *name; } cmds[] = {
        { 0x1001, "Read_Local_Version_Information" },
        { 0x1009, "Read_BD_ADDR" },
        { 0x1005, "Read_Buffer_Size" },
        { 0x1003, "Read_Local_Supported_Features" },
        { 0x1002, "Read_Local_Supported_Commands" },
        { 0x0c14, "Read_Local_Name" },
    };
    int ok = 0;
    for (unsigned i = 0; i < sizeof cmds / sizeof cmds[0]; i++) {
        if (do_cmd(s, cmds[i].op, cmds[i].name, tmo) == 0) ok++;
        else if (i == 0) { printf("first command failed; stopping\n"); break; }
    }
    printf("RESULT: %d commands OK\n", ok);
    if (wake >= 0) close(wake);
    close(s);
    return ok ? 0 : 4;
}
