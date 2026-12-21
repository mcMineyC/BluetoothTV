/*
 * btstack_uart_ctl.c
 *
 * See btstack_uart_ctl.h. Block-mode btstack_uart_t over the kernel control
 * "com.apple.uart.bluetooth". Modelled on platform/posix/btstack_uart_posix.c, with the open()
 * replaced by the BlueTool recipe from HANDOFF.md section 4:
 *
 *   1. socket(PF_SYSTEM=32, SOCK_STREAM, SYSPROTO_CONTROL=2)
 *   2. ioctl(CTLIOCGINFO 0xc0644e03) -> ctl_id
 *   3. connect(sockaddr_ctl, unit 0)
 *   4. setsockopt(level 2, TIOCSETA 0x802c7414) with 44 termios bytes: raw 8N1 + CRTSCTS, baud, VMIN=1
 *   5. open("/dev/btwake") and hold it (BT_WAKE asserted) until close
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include "btstack_config.h"
#include "btstack_debug.h"
#include "btstack_run_loop.h"
#include "btstack_uart.h"
#include "btstack_uart_ctl.h"

#define CTL_PF_SYSTEM         32
#define CTL_AF_SYSTEM         32
#define CTL_SYSPROTO_CONTROL  2
#define CTL_AF_SYS_CONTROL    2
#define CTL_CTLIOCGINFO       0xc0644e03UL
#define CTL_TIOCGETA          0x402c7413UL
#define CTL_TIOCSETA          0x802c7414UL
#define CTL_NAME              "com.apple.uart.bluetooth"
#define CTL_WAKE_DEV          "/dev/btwake"

struct ctl_info_ {
    uint32_t ctl_id;
    char     ctl_name[96];
};

struct sockaddr_ctl_ {
    uint8_t  sc_len;
    uint8_t  sc_family;
    uint16_t ss_sysaddr;
    uint32_t sc_id;
    uint32_t sc_unit;
    uint32_t sc_reserved[5];
};

static const btstack_uart_config_t * uart_config;
static btstack_data_source_t         transport_data_source;
static int                           wake_fd = -1;

// block write
static int             write_len;
static const uint8_t * write_data;
// block read
static uint16_t        read_len;
static uint8_t *       read_data;

static void (*block_sent)(void);
static void (*block_received)(void);

static void ctl_process(btstack_data_source_t * ds, btstack_data_source_callback_type_t callback_type);

static int fail_with_message(const char * msg)
{
    printf("btstack_uart_ctl: %s (errno=%d %s)\n", msg, errno, strerror(errno));
    log_error("%s", msg);
    btstack_run_loop_disable_data_source_callbacks(&transport_data_source, DATA_SOURCE_CALLBACK_WRITE | DATA_SOURCE_CALLBACK_READ);
    return -1;
}

// 44-byte termios as 11 little-endian words (same layout BlueTool uses)
static int ctl_set_termios(int fd, uint32_t baud)
{
    uint32_t t[11] = { 5 /* IGNBRK|IGNPAR */, 0, 0x38b00 /* CS8|CREAD|CLOCAL|CRTSCTS */, 0, 0, 0, 0, 0, 1 /* VMIN */, baud, baud };
    if (setsockopt(fd, CTL_SYSPROTO_CONTROL, CTL_TIOCSETA, t, sizeof t) != 0) {
        return fail_with_message("setsockopt(TIOCSETA) failed");
    }
    return 0;
}

static int ctl_init(const btstack_uart_config_t * config)
{
    uart_config = config;
    return 0;
}

static void ctl_process_write(btstack_data_source_t * ds)
{
    if (write_len == 0) return;
    ssize_t n = send(ds->source.fd, write_data, (size_t) write_len, 0);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
        btstack_run_loop_enable_data_source_callbacks(ds, DATA_SOURCE_CALLBACK_WRITE);
        return;
    }
    if (n <= 0) {
        fail_with_message("send failed");
        return;
    }
    write_data += n;
    write_len -= (int) n;
    if (write_len) {
        btstack_run_loop_enable_data_source_callbacks(ds, DATA_SOURCE_CALLBACK_WRITE);
        return;
    }
    btstack_run_loop_disable_data_source_callbacks(ds, DATA_SOURCE_CALLBACK_WRITE);
    if (block_sent) block_sent();
}

static void ctl_process_read(btstack_data_source_t * ds)
{
    if (read_len == 0) {
        btstack_run_loop_disable_data_source_callbacks(ds, DATA_SOURCE_CALLBACK_READ);
        return;
    }
    ssize_t n = recv(ds->source.fd, read_data, read_len, 0);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) {
        fail_with_message("recv failed or link closed");
        return;
    }
    read_len = (uint16_t)(read_len - n);
    read_data += n;
    if (read_len > 0) return;
    btstack_run_loop_disable_data_source_callbacks(ds, DATA_SOURCE_CALLBACK_READ);
    if (block_received) block_received();
}

static void ctl_process(btstack_data_source_t * ds, btstack_data_source_callback_type_t callback_type)
{
    switch (callback_type) {
    case DATA_SOURCE_CALLBACK_READ:
        ctl_process_read(ds);
        break;
    case DATA_SOURCE_CALLBACK_WRITE:
        ctl_process_write(ds);
        break;
    default:
        break;
    }
}

static int ctl_open(void)
{
    int fd = socket(CTL_PF_SYSTEM, SOCK_STREAM, CTL_SYSPROTO_CONTROL);
    if (fd < 0) return fail_with_message("socket(PF_SYSTEM) failed");

    struct ctl_info_ ci;
    memset(&ci, 0, sizeof ci);
    strncpy(ci.ctl_name, CTL_NAME, sizeof ci.ctl_name - 1);
    if (ioctl(fd, CTL_CTLIOCGINFO, &ci) < 0) {
        close(fd);
        return fail_with_message("CTLIOCGINFO failed (no com.apple.uart.bluetooth?)");
    }

    struct sockaddr_ctl_ sc;
    memset(&sc, 0, sizeof sc);
    sc.sc_len = sizeof sc;
    sc.sc_family = CTL_AF_SYSTEM;
    sc.ss_sysaddr = CTL_AF_SYS_CONTROL;
    sc.sc_id = ci.ctl_id;
    sc.sc_unit = 0;
    if (connect(fd, (struct sockaddr *) &sc, sizeof sc) < 0) {
        int e = errno;
        close(fd);
        errno = e;
        return fail_with_message(e == EBUSY ? "connect failed: EBUSY, is com.apple.BTServer still loaded?" : "connect(ctl) failed");
    }

    if (ctl_set_termios(fd, uart_config->baudrate) < 0) {
        close(fd);
        return -1;
    }

    // hold BT_WAKE asserted for the whole session (open = assert, close = release)
    wake_fd = open(CTL_WAKE_DEV, O_RDONLY);
    if (wake_fd < 0) printf("btstack_uart_ctl: open(" CTL_WAKE_DEV ") failed (errno=%d), continuing; chip may sleep\n", errno);

    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);

    transport_data_source.source.fd = fd;
    btstack_run_loop_set_data_source_fd(&transport_data_source, fd);
    btstack_run_loop_set_data_source_handler(&transport_data_source, &ctl_process);
    btstack_run_loop_add_data_source(&transport_data_source);

    log_info("btstack_uart_ctl: open ctl_id=%u baud=%u", ci.ctl_id, (unsigned) uart_config->baudrate);
    return 0;
}

static int ctl_close(void)
{
    btstack_run_loop_remove_data_source(&transport_data_source);
    read_len = 0;
    write_len = 0;
    if (transport_data_source.source.fd >= 0) close(transport_data_source.source.fd);
    transport_data_source.source.fd = -1;
    if (wake_fd >= 0) close(wake_fd);
    wake_fd = -1;
    return 0;
}

static void ctl_set_block_received(void (*handler)(void))
{
    read_len = 0;
    block_received = handler;
}

static void ctl_set_block_sent(void (*handler)(void))
{
    write_len = 0;
    block_sent = handler;
}

static int ctl_set_baudrate(uint32_t baud)
{
    // link is already at the right speed; re-apply for completeness
    return ctl_set_termios(transport_data_source.source.fd, baud);
}

static int ctl_set_parity(int parity)
{
    return parity == BTSTACK_UART_PARITY_OFF ? 0 : -1;
}

static int ctl_set_flowcontrol(int flowcontrol)
{
    (void) flowcontrol; // CRTSCTS is always on
    return 0;
}

static void ctl_receive_block(uint8_t * buffer, uint16_t len)
{
    btstack_assert(read_len == 0);
    read_data = buffer;
    read_len = len;
    btstack_run_loop_enable_data_source_callbacks(&transport_data_source, DATA_SOURCE_CALLBACK_READ);
}

static void ctl_send_block(const uint8_t * data, uint16_t size)
{
    btstack_assert(write_len == 0);
    write_data = data;
    write_len = size;
    btstack_run_loop_enable_data_source_callbacks(&transport_data_source, DATA_SOURCE_CALLBACK_WRITE);
}

static const btstack_uart_t btstack_uart_ctl = {
    .init                      = &ctl_init,
    .open                      = &ctl_open,
    .close                     = &ctl_close,
    .set_block_received        = &ctl_set_block_received,
    .set_block_sent            = &ctl_set_block_sent,
    .set_baudrate              = &ctl_set_baudrate,
    .set_parity                = &ctl_set_parity,
    .set_flowcontrol           = &ctl_set_flowcontrol,
    .receive_block             = &ctl_receive_block,
    .send_block                = &ctl_send_block,
    .get_supported_sleep_modes = NULL,
    .set_sleep                 = NULL,
    .set_wakeup_handler        = NULL,
    .set_frame_received        = NULL,
    .set_frame_sent            = NULL,
    .receive_frame             = NULL,
    .send_frame                = NULL,
};

const btstack_uart_t * btstack_uart_ctl_instance(void)
{
    return &btstack_uart_ctl;
}
