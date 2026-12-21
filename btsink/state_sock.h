#ifndef BTSINK_STATE_SOCK_H
#define BTSINK_STATE_SOCK_H

// Push channel for a UI: a Unix stream socket <state_dir>/btsink.sock (mode 0666, so the mobile-user app can use it).
//
// Daemon -> client: one JSON object per line,
//     {"topic": "bluetooth", "state": {...bluetooth.json...}}
//     {"topic": "nowplaying", "state": {...nowplaying.json...}}
//   A new client first gets the latest state of both topics, then every change as it happens.
//   A client that stops reading (its socket buffer fills up) is dropped; it reconnects and gets a fresh snapshot.
//   EOF means the daemon is gone.
// Client -> daemon: command lines, the same as the FIFO btsink.cmd (see media_ctl.h).
//
// The JSON files and the FIFO stay: they are what shell tools and tests use.

void state_sock_open(const char * state_dir, void (*on_command)(char * line));
void state_sock_publish_file(const char * topic, const char * path);   // send the (just written) JSON file to all clients
void state_sock_close(void);

#endif
