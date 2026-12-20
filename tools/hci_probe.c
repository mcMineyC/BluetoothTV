/*
 * hci_probe: open the BT UART kernel control the way BlueTool and BTServer do,
 * then send two read-only HCI commands and print what comes back.
 *
 * What the disassembly says both Apple binaries do:
 *   socket(PF_SYSTEM=32, SOCK_STREAM=1, SYSPROTO_CONTROL=2)
 *   ioctl(CTLIOCGINFO 0xc0644e03, "com.apple.uart.bluetooth")
 *   connect(sockaddr_ctl{len 0x20, family 32, sysaddr 2, id, unit = 2})
 * The control is exclusive, so whoever holds unit 2 (BTServer, presumably) must
 * be stopped first. bt.sh `hci` does that and restores it afterwards.
 *
 *   hci_probe [unit=2] [listen-seconds=2]
 *
 * Writes only: 01 01 10 00 (Read_Local_Version_Information)
 *              01 09 10 00 (Read_BD_ADDR)
 * No HCI_Reset, no config. H4 framing is an assumption; the output shows if it holds.
 */
#include <errno.h>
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

static void hexdump(const char *tag, const unsigned char *b, int n)
{
    printf("%s (%d bytes):", tag, n);
    for (int i = 0; i < n; i++) printf(" %02x", b[i]);
    printf("\n");
}

/* read whatever arrives for up to `secs`, append to buf, return total length */
static int collect(int s, unsigned char *buf, int cap, int secs)
{
    int total = 0;
    struct timeval end, now;
    gettimeofday(&end, NULL);
    end.tv_sec += secs;
    for (;;) {
        gettimeofday(&now, NULL);
        struct timeval left;
        timersub(&end, &now, &left);
        if (left.tv_sec < 0) break;
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(s, &rf);
        if (select(s + 1, &rf, NULL, NULL, &left) <= 0) break;
        ssize_t n = recv(s, buf + total, cap - total, 0);
        if (n <= 0) {
            printf("recv: %zd errno=%d (%s)\n", n, errno, strerror(errno));
            break;
        }
        total += (int)n;
        if (total >= cap) break;
    }
    return total;
}

static void decode(const unsigned char *b, int n)
{
    for (int i = 0; i + 6 <= n; i++) {
        if (b[i] == 0x04 && b[i + 1] == 0x0e && b[i + 3] == 0x01) {
            uint16_t op = b[i + 4] | (b[i + 5] << 8);
            if (op == 0x1001 && i + 3 + b[i + 2] <= n && b[i + 2] >= 12) {
                const unsigned char *p = b + i + 6;
                printf("  Read_Local_Version: status=%d hci_ver=%d hci_rev=0x%04x lmp_ver=%d manuf=0x%04x (15=Broadcom) lmp_subver=0x%04x\n",
                       p[0], p[1], p[2] | (p[3] << 8), p[4], p[5] | (p[6] << 8), p[7] | (p[8] << 8));
            } else if (op == 0x1009 && b[i + 2] >= 10) {
                const unsigned char *p = b + i + 6;
                printf("  Read_BD_ADDR: status=%d addr=%02x:%02x:%02x:%02x:%02x:%02x\n", p[0], p[6], p[5], p[4], p[3], p[2], p[1]);
            }
        }
    }
}

int main(int argc, char **argv)
{
    uint32_t unit = argc > 1 ? (uint32_t)atoi(argv[1]) : 2;
    int listen_s = argc > 2 ? atoi(argv[2]) : 2;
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
        printf("connect(ctl_id=%u unit=%u) FAIL errno=%d (%s)\n", ci.ctl_id, unit, errno, strerror(errno));
        return 2;
    }
    printf("connected ctl_id=%u unit=%u\n", ci.ctl_id, unit);

    unsigned char buf[2048];
    int n = collect(s, buf, sizeof buf, 1);
    if (n) hexdump("unsolicited", buf, n); else printf("nothing unsolicited\n");

    static const unsigned char cmds[2][4] = {
        { 0x01, 0x01, 0x10, 0x00 }, /* Read_Local_Version_Information */
        { 0x01, 0x09, 0x10, 0x00 }, /* Read_BD_ADDR */
    };
    for (int i = 0; i < 2; i++) {
        hexdump("send", cmds[i], 4);
        ssize_t w = send(s, cmds[i], 4, 0);
        if (w != 4) { printf("send: %zd errno=%d (%s)\n", w, errno, strerror(errno)); break; }
        n = collect(s, buf, sizeof buf, listen_s);
        if (n) { hexdump("recv", buf, n); decode(buf, n); } else printf("no reply in %d s\n", listen_s);
    }
    close(s);
    printf("closed\n");
    return 0;
}
