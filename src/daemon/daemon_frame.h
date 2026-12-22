/**
 * @file daemon_frame.h
 * @brief The messages between the narval daemon and its clients.
 * @details Each frame is one type byte, the payload length as 4 bytes
 * (big-endian), then the payload:
 *
 *   'H' hello   client -> daemon  "narval-daemon 1\n<rows> <cols>\n<cwd>\n"
 *                                 then one line per file to open
 *   'I' input   client -> daemon  key bytes, as the terminal sent them
 *   'R' resize  client -> daemon  "<rows> <cols>"
 *   'O' output  daemon -> client  bytes for the terminal (VT sequences)
 *   'K' kill    client -> daemon  "force" or "": stop the daemon (refused
 *                                 with unsaved buffers unless forced)
 *   'X' exit    daemon -> client  a message to print once the terminal is
 *                                 restored (may be empty); the daemon then
 *                                 closes the connection
 *   'W' wait    client -> daemon  (after the hello) this window is a
 *                                 `narval -w`: a program waits for it, so the
 *                                 daemon closes its buffers with it and
 *                                 reports how it ended
 *   'S' status  daemon -> client  (before 'X') the exit status of a waiting
 *                                 window, in decimal: 0 saved and done, 1
 *                                 abandoned (editor-abort) or interrupted
 *
 * Both are new, not a protocol change: a daemon without 'W' ignores it, and
 * a client without 'S' ignores it, so the window just behaves as `narval -c`.
 */
#ifndef DAEMON_FRAME_H_
#define DAEMON_FRAME_H_

#include <stddef.h>

#include "os/os.h"

#define FRAME_HELLO 'H'
#define FRAME_INPUT 'I'
#define FRAME_RESIZE 'R'
#define FRAME_OUTPUT 'O'
#define FRAME_KILL 'K'
#define FRAME_EXIT 'X'
#define FRAME_WAIT 'W'
#define FRAME_STATUS 'S'

#define DAEMON_PROTOCOL "narval-daemon 1"

// A frame larger than this is a broken peer, not a big screen.
#define FRAME_MAX_PAYLOAD (16 * 1024 * 1024)

// Sends one frame. 0, or -1 if the connection is gone.
int frameSend(OsConn *conn, char type, const void *payload, size_t len);

// Collects bytes as they arrive and cuts them into frames.
typedef struct
{
    unsigned char *buf;
    size_t len;
    size_t cap;
    size_t used; // bytes at the front already handed out by frameNext()
} FrameReader;

/**
 * @brief Reads what `conn` has (waiting at most `timeout_ms`) into `r`.
 * @return >0 bytes read, 0 nothing in time, -1 the connection has ended.
 */
long frameRead(FrameReader *r, OsConn *conn, int timeout_ms);

/**
 * @brief The next complete frame, if one has arrived.
 * @return 1 with *type, *payload and *len set (payload valid until the
 * next frameRead()), 0 if none yet, -1 if the stream is malformed.
 */
int frameNext(FrameReader *r, char *type, const unsigned char **payload, size_t *len);

void frameReaderFree(FrameReader *r);

#endif // DAEMON_FRAME_H_
