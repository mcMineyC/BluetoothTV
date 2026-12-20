/*
 * probe_ctl: connect-only probe of a kernel control socket (default
 * "com.apple.uart.bluetooth"), the thing BlueTool/BTServer both mention.
 *
 * It NEVER writes to the socket. It only: socket() -> ioctl(CTLIOCGINFO) ->
 * connect() -> passively wait for incoming data -> close().
 *
 *   probe_ctl [ctl-name] [listen-seconds]
 *
 * Tries SOCK_DGRAM then SOCK_STREAM, sc_unit 0 then 1, and stops at the first
 * successful connect. Everything is printed, errno included.
 *
 * Constants are defined locally so the build does not depend on the SDK
 * exposing <sys/kern_control.h> / <sys/sys_domain.h>.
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
#define CTLIOCGINFO_      0xc0644e03UL /* _IOWR('N', 3, struct ctl_info) */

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

static void hexdump(const unsigned char *b, int n)
{
    for (int i = 0; i < n; i++) {
        printf("%02x%s", b[i], (i % 16 == 15 || i == n - 1) ? "\n" : " ");
    }
}

static int try_one(const char *name, int type, uint32_t unit, int listen_s)
{
    printf("-- type=%s unit=%u\n", type == SOCK_DGRAM ? "DGRAM" : "STREAM", unit);
    int s = socket(PF_SYSTEM_, type, SYSPROTO_CONTROL_);
    if (s < 0) {
        printf("   socket: FAIL errno=%d (%s)\n", errno, strerror(errno));
        return -1;
    }
    struct ctl_info_ ci;
    memset(&ci, 0, sizeof ci);
    strncpy(ci.ctl_name, name, sizeof ci.ctl_name - 1);
    if (ioctl(s, CTLIOCGINFO_, &ci) < 0) {
        printf("   ioctl(CTLIOCGINFO \"%s\"): FAIL errno=%d (%s)\n", name, errno, strerror(errno));
        close(s);
        return -1;
    }
    printf("   ctl_id=%u\n", ci.ctl_id);

    struct sockaddr_ctl_ sc;
    memset(&sc, 0, sizeof sc);
    sc.sc_len = sizeof sc;
    sc.sc_family = AF_SYSTEM_;
    sc.ss_sysaddr = AF_SYS_CONTROL_;
    sc.sc_id = ci.ctl_id;
    sc.sc_unit = unit;
    if (connect(s, (struct sockaddr *)&sc, sizeof sc) < 0) {
        printf("   connect: FAIL errno=%d (%s)\n", errno, strerror(errno));
        close(s);
        return -1;
    }
    printf("   connect: OK, listening %d s (no writes)\n", listen_s);

    struct timeval end, now;
    gettimeofday(&end, NULL);
    end.tv_sec += listen_s;
    for (int pkts = 0; pkts < 20; pkts++) {
        gettimeofday(&now, NULL);
        struct timeval left;
        timersub(&end, &now, &left);
        if (left.tv_sec < 0) break;
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(s, &rf);
        int r = select(s + 1, &rf, NULL, NULL, &left);
        if (r <= 0) break;
        unsigned char buf[2048];
        ssize_t n = recv(s, buf, sizeof buf, 0);
        if (n <= 0) {
            printf("   recv: %zd errno=%d (%s)\n", n, errno, strerror(errno));
            break;
        }
        printf("   recv %zd bytes:\n", n);
        hexdump(buf, (int)n);
    }
    close(s);
    printf("   closed\n");
    return 0;
}

int main(int argc, char **argv)
{
    const char *name = argc > 1 ? argv[1] : "com.apple.uart.bluetooth";
    int listen_s = argc > 2 ? atoi(argv[2]) : 3;
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("probe_ctl: \"%s\"\n", name);
    int types[2] = { SOCK_DGRAM, SOCK_STREAM };
    for (int t = 0; t < 2; t++) {
        for (uint32_t unit = 0; unit < 2; unit++) {
            if (try_one(name, types[t], unit, listen_s) == 0) {
                printf("RESULT: connected (type=%s unit=%u)\n", types[t] == SOCK_DGRAM ? "DGRAM" : "STREAM", unit);
                return 0;
            }
        }
    }
    printf("RESULT: no connect succeeded\n");
    return 1;
}
