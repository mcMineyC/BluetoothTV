/*
 * trace.dylib: tiny syscall tracer for BlueTool, loaded with DYLD_INSERT_LIBRARIES.
 *
 *   DYLD_INSERT_LIBRARIES=/var/mobile/bt/trace.dylib /usr/sbin/BlueTool -f script
 *
 * Logs open/socket/connect/close/ioctl/setsockopt/getsockopt/read/write/send/recv
 * (fd label, args, first 48 bytes of data, result, errno) to BT_TRACE_LOG
 * (default /var/mobile/bt/trace.log). Purpose: learn how `wake on` is driven
 * (/dev/btwake ioctl?), how baud is set on the ctl socket, and the exact bytes
 * and framing BlueTool uses for HCI over com.apple.uart.bluetooth.
 *
 * Passive: every call is forwarded unchanged. The dylib's own calls are not
 * interposed (dyld skips the image that holds the interpose table).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#ifdef __APPLE__
#define DYLD_INTERPOSE(_r, _o) \
    __attribute__((used)) static struct { const void *r; const void *o; } _ip_##_o \
    __attribute__((section("__DATA,__interpose"))) = { (const void *)(unsigned long)&_r, (const void *)(unsigned long)&_o };
#else
#define DYLD_INTERPOSE(_r, _o)
#endif

static int lf = -1;
static char lbl[256][64];

static void tr(const char *fmt, ...)
{
    int e = errno;
    if (lf < 0) {
        const char *p = getenv("BT_TRACE_LOG");
        lf = open(p ? p : "/var/mobile/bt/trace.log", O_WRONLY | O_CREAT | O_APPEND, 0666);
        if (lf < 0) { errno = e; return; }
    }
    char b[1024];
    struct timeval tv;
    gettimeofday(&tv, NULL);
    int n = snprintf(b, sizeof b, "%ld.%03d [%d] ", (long)(tv.tv_sec % 100000), (int)(tv.tv_usec / 1000), (int)getpid());
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(b + n, sizeof b - n - 2, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof b - 2) n = (int)sizeof b - 2;
    b[n++] = '\n';
    write(lf, b, n);
    errno = e;
}

static void hex(char *out, size_t cap, const void *p, size_t n)
{
    const unsigned char *b = p;
    size_t m = n > 48 ? 48 : n;
    size_t o = 0;
    out[0] = 0;
    for (size_t i = 0; i < m && o + 4 < cap; i++) o += snprintf(out + o, cap - o, "%02x ", b[i]);
    if (n > m && o + 8 < cap) snprintf(out + o, cap - o, "...(+%zu)", n - m);
}

static const char *L(int fd)
{
    return (fd >= 0 && fd < 256 && lbl[fd][0]) ? lbl[fd] : "?";
}

static void setl(int fd, const char *s)
{
    if (fd >= 0 && fd < 256) snprintf(lbl[fd], sizeof lbl[fd], "%s", s);
}

static int my_open(const char *path, int flags, ...)
{
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    int fd = open(path, flags, mode);
    int e = errno;
    tr("open(\"%s\", %#x) = %d errno=%d", path, flags, fd, fd < 0 ? e : 0);
    if (fd >= 0) setl(fd, path);
    errno = e;
    return fd;
}

static int my_socket(int d, int t, int p)
{
    int fd = socket(d, t, p);
    int e = errno;
    char s[64];
    snprintf(s, sizeof s, "socket(%d,%d,%d)", d, t, p);
    tr("%s = %d errno=%d", s, fd, fd < 0 ? e : 0);
    if (fd >= 0) setl(fd, s);
    errno = e;
    return fd;
}

static int my_connect(int fd, const struct sockaddr *sa, socklen_t len)
{
    char h[200];
    hex(h, sizeof h, sa, len > 48 ? 48 : len);
    int r = connect(fd, sa, len);
    int e = errno;
    tr("connect(fd=%d %s, sa=[%s] len=%u) = %d errno=%d", fd, L(fd), h, (unsigned)len, r, r < 0 ? e : 0);
    errno = e;
    return r;
}

static int my_close(int fd)
{
    tr("close(fd=%d %s)", fd, L(fd));
    if (fd >= 0 && fd < 256) lbl[fd][0] = 0;
    return close(fd);
}

static ssize_t my_read(int fd, void *buf, size_t n)
{
    ssize_t r = read(fd, buf, n);
    int e = errno;
    char h[200];
    h[0] = 0;
    if (r > 0) hex(h, sizeof h, buf, (size_t)r);
    tr("read(fd=%d %s, %zu) = %zd [%s] errno=%d", fd, L(fd), n, r, h, r < 0 ? e : 0);
    errno = e;
    return r;
}

static ssize_t my_write(int fd, const void *buf, size_t n)
{
    char h[200];
    hex(h, sizeof h, buf, n);
    ssize_t r = write(fd, buf, n);
    int e = errno;
    tr("write(fd=%d %s, %zu) [%s] = %zd errno=%d", fd, L(fd), n, h, r, r < 0 ? e : 0);
    errno = e;
    return r;
}

static ssize_t my_send(int fd, const void *buf, size_t n, int fl)
{
    char h[200];
    hex(h, sizeof h, buf, n);
    ssize_t r = send(fd, buf, n, fl);
    int e = errno;
    tr("send(fd=%d %s, %zu, %#x) [%s] = %zd errno=%d", fd, L(fd), n, fl, h, r, r < 0 ? e : 0);
    errno = e;
    return r;
}

static ssize_t my_recv(int fd, void *buf, size_t n, int fl)
{
    ssize_t r = recv(fd, buf, n, fl);
    int e = errno;
    char h[200];
    h[0] = 0;
    if (r > 0) hex(h, sizeof h, buf, (size_t)r);
    tr("recv(fd=%d %s, %zu, %#x) = %zd [%s] errno=%d", fd, L(fd), n, fl, r, h, r < 0 ? e : 0);
    errno = e;
    return r;
}

static int my_ioctl(int fd, unsigned long req, ...)
{
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    size_t len = (req >> 16) & 0x1fff;
    int in = (req & 0x80000000UL) != 0, out = (req & 0x40000000UL) != 0;
    char hb[200], ha[200];
    hb[0] = ha[0] = 0;
    if (in && arg && len) hex(hb, sizeof hb, arg, len);
    int r = ioctl(fd, req, arg);
    int e = errno;
    if (out && arg && len && r == 0) hex(ha, sizeof ha, arg, len);
    tr("ioctl(fd=%d %s, req=%#lx dir=%s%s len=%zu argval=%p) in=[%s] = %d errno=%d out=[%s]", fd, L(fd), req,
       in ? "IN" : "", out ? "OUT" : "", len, arg, hb, r, r < 0 ? e : 0, ha);
    errno = e;
    return r;
}

static int my_setsockopt(int fd, int lvl, int opt, const void *v, socklen_t len)
{
    char h[200];
    hex(h, sizeof h, v, len);
    int r = setsockopt(fd, lvl, opt, v, len);
    int e = errno;
    tr("setsockopt(fd=%d %s, level=%d, opt=%d, len=%u) [%s] = %d errno=%d", fd, L(fd), lvl, opt, (unsigned)len, h, r, r < 0 ? e : 0);
    errno = e;
    return r;
}

static int my_getsockopt(int fd, int lvl, int opt, void *v, socklen_t *len)
{
    int r = getsockopt(fd, lvl, opt, v, len);
    int e = errno;
    char h[200];
    h[0] = 0;
    if (r == 0 && len) hex(h, sizeof h, v, *len);
    tr("getsockopt(fd=%d %s, level=%d, opt=%d) = %d [%s] errno=%d", fd, L(fd), lvl, opt, r, h, r < 0 ? e : 0);
    errno = e;
    return r;
}

DYLD_INTERPOSE(my_open, open)
DYLD_INTERPOSE(my_socket, socket)
DYLD_INTERPOSE(my_connect, connect)
DYLD_INTERPOSE(my_close, close)
DYLD_INTERPOSE(my_read, read)
DYLD_INTERPOSE(my_write, write)
DYLD_INTERPOSE(my_send, send)
DYLD_INTERPOSE(my_recv, recv)
DYLD_INTERPOSE(my_ioctl, ioctl)
DYLD_INTERPOSE(my_setsockopt, setsockopt)
DYLD_INTERPOSE(my_getsockopt, getsockopt)
