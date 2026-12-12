#ifndef SCREEN_DRIVER_H_
#define SCREEN_DRIVER_H_

#include <stddef.h>

#include "os/os.h"

/**
 * @brief Where the editor's screen is. Standalone, that is the terminal
 * narval runs in. In daemon mode (daemon.c) it is the client window being
 * served at the moment: drawing, key reads and the window size all go
 * through these three, never to os_term_*() directly.
 * With narval-gui (src/gui/) it is a window of its own.
 */
typedef struct
{
    void (*write)(const void *buf, size_t n);
    // os_stream_read() semantics: >0 bytes, 0 nothing in time, -1 never.
    long (*read_keys)(void *buf, size_t n, int timeout_ms);
    int (*size)(int *rows, int *cols);
    // Optional (NULL: the terminal's way). The run loop's wait, os_wait()
    // semantics, where streams[0] stands for the keys: a window's keys come
    // from its event queue, not from a stream.
    int (*wait)(OsStream *const *streams, int n, int timeout_ms, int *ready);
    // Optional: what terminalRestore() does instead (closing a window).
    void (*restore)(void);
    // 1: a window (narval-gui), which draws popups' shadows itself, soft
    // ones, where a terminal gets a band of dark cells (popup_ui.c).
    int draws_shadows;
} ScreenDriver;

// NULL: back to the real terminal.
void screenSetDriver(const ScreenDriver *driver);
void screenWrite(const void *buf, size_t n);
long screenReadKeys(void *buf, size_t n, int timeout_ms);
// The run loop's wait: keys (streams[0]) and every other stream.
int screenWait(OsStream *const *streams, int n, int timeout_ms, int *ready);
// The screen's draws_shadows.
int screenDrawsShadows(void);
// The screen's size (the driver's size()).
int screenSize(int *rows, int *cols);
// Runs the driver's restore() and returns 1, or returns 0 when it has none
// (the terminal: terminalRestore() then does it).
int screenRestore(void);

#endif // SCREEN_DRIVER_H_
