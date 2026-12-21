/*
 * state_sock.c: push channel for a UI over a Unix stream socket (see state_sock.h).
 *
 * Everything runs on the BTstack run loop (posix select loop): the listening socket and each client are data sources.
 * Sends are non-blocking; a client whose buffer is full is dropped rather than stalling the audio path.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "btstack_run_loop.h"
#include "state_sock.h"

#define MAX_CLIENTS   8
#define MAX_TOPICS    2
#define LINE_MAX_LEN  160

typedef struct {
    int fd;                             // -1 = free slot
    btstack_data_source_t ds;
    char line[LINE_MAX_LEN];
    int len;
} client_t;

static int listen_fd = -1;
static btstack_data_source_t listen_ds;
static char sock_path[256];
static client_t clients[MAX_CLIENTS];
static void (*command_handler)(char * line);

// latest message per topic, ready to send (one line, '\n' terminated)
static struct { char name[16]; char * msg; size_t len; } topics[MAX_TOPICS];

static void client_close(client_t * c)
{
    if (c->fd < 0) return;
    btstack_run_loop_remove_data_source(&c->ds);
    close(c->fd);
    c->fd = -1;
    printf("[sock] client left\n");
}

// 0 = sent whole, -1 = client dropped
static int client_send(client_t * c, const char * buf, size_t len)
{
    while (len) {
        ssize_t n = send(c->fd, buf, len, 0);
        if (n > 0) { buf += n; len -= (size_t) n; continue; }
        if (n < 0 && errno == EINTR) continue;
        // EAGAIN: the client is not reading. A half-sent line cannot be resumed cleanly: drop it, it reconnects.
        printf("[sock] dropping client: %s\n", n < 0 ? strerror(errno) : "closed");
        client_close(c);
        return -1;
    }
    return 0;
}

static void client_read(btstack_data_source_t * ds, btstack_data_source_callback_type_t type)
{
    (void) type;
    client_t * c = NULL;
    for (int i = 0; i < MAX_CLIENTS; i++) if (&clients[i].ds == ds) c = &clients[i];
    if (!c || c->fd < 0) return;
    char buf[256];
    ssize_t r = recv(c->fd, buf, sizeof buf, 0);
    if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) { client_close(c); return; }
    for (ssize_t i = 0; i < r; i++) {
        if (buf[i] == '\n') {
            c->line[c->len] = 0;
            c->len = 0;
            if (command_handler) command_handler(c->line);   // may publish, and so may drop this client
            if (c->fd < 0) return;
        } else if (c->len < LINE_MAX_LEN - 1) {
            c->line[c->len++] = buf[i];
        }
    }
}

static void accept_client(btstack_data_source_t * ds, btstack_data_source_callback_type_t type)
{
    (void) type;
    int fd = accept(ds->source.fd, NULL, NULL);
    if (fd < 0) return;
    client_t * c = NULL;
    for (int i = 0; i < MAX_CLIENTS; i++) if (clients[i].fd < 0) { c = &clients[i]; break; }
    if (!c) { printf("[sock] too many clients\n"); close(fd); return; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    int on = 1, size = 256 * 1024;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &size, sizeof size);
    c->fd = fd;
    c->len = 0;
    btstack_run_loop_set_data_source_fd(&c->ds, fd);
    btstack_run_loop_set_data_source_handler(&c->ds, &client_read);
    btstack_run_loop_enable_data_source_callbacks(&c->ds, DATA_SOURCE_CALLBACK_READ);
    btstack_run_loop_add_data_source(&c->ds);
    printf("[sock] client connected\n");
    for (int t = 0; t < MAX_TOPICS; t++)                    // snapshot first
        if (topics[t].msg && client_send(c, topics[t].msg, topics[t].len) < 0) return;
}

void state_sock_open(const char * state_dir, void (*on_command)(char * line))
{
    for (int i = 0; i < MAX_CLIENTS; i++) clients[i].fd = -1;
    command_handler = on_command;
    snprintf(sock_path, sizeof sock_path, "%s/btsink.sock", state_dir);
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    if (strlen(sock_path) >= sizeof a.sun_path) { printf("[sock] path too long: %s\n", sock_path); return; }
    strcpy(a.sun_path, sock_path);
    unlink(sock_path);
    listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listen_fd < 0 || bind(listen_fd, (struct sockaddr *) &a, sizeof a) != 0 || listen(listen_fd, 4) != 0) {
        printf("[sock] %s: %s\n", sock_path, strerror(errno));
        if (listen_fd >= 0) close(listen_fd);
        listen_fd = -1;
        return;
    }
    chmod(sock_path, 0666);             // the app runs as mobile
    fcntl(listen_fd, F_SETFL, fcntl(listen_fd, F_GETFL) | O_NONBLOCK);
    btstack_run_loop_set_data_source_fd(&listen_ds, listen_fd);
    btstack_run_loop_set_data_source_handler(&listen_ds, &accept_client);
    btstack_run_loop_enable_data_source_callbacks(&listen_ds, DATA_SOURCE_CALLBACK_READ);
    btstack_run_loop_add_data_source(&listen_ds);
    printf("[sock] state + commands: %s\n", sock_path);
}

void state_sock_publish_file(const char * topic, const char * path)
{
    int t;
    for (t = 0; t < MAX_TOPICS && topics[t].name[0] && strcmp(topics[t].name, topic); t++) {}
    if (t == MAX_TOPICS) return;
    FILE * f = fopen(path, "r");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    size_t head = strlen(topic) + 32;
    char * msg = size > 0 ? malloc(head + (size_t) size + 4) : NULL;
    if (!msg) { fclose(f); return; }
    int n = snprintf(msg, head, "{\"topic\": \"%s\", \"state\": ", topic);
    size_t got = fread(msg + n, 1, (size_t) size, f);
    fclose(f);
    // the files are pretty-printed; JSON strings escape their newlines, so raw newlines are formatting only
    for (size_t i = 0; i < got; i++) if (msg[n + i] == '\n' || msg[n + i] == '\r') msg[n + i] = ' ';
    size_t len = (size_t) n + got;
    msg[len++] = '}';
    msg[len++] = '\n';
    free(topics[t].msg);
    snprintf(topics[t].name, sizeof topics[t].name, "%s", topic);
    topics[t].msg = msg;
    topics[t].len = len;
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (clients[i].fd >= 0) client_send(&clients[i], msg, len);
}

void state_sock_close(void)
{
    for (int i = 0; i < MAX_CLIENTS; i++) client_close(&clients[i]);
    if (listen_fd >= 0) {
        btstack_run_loop_remove_data_source(&listen_ds);
        close(listen_fd);
        listen_fd = -1;
    }
    if (sock_path[0]) unlink(sock_path);
}
