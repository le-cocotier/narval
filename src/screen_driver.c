/**
 * @file screen_driver.c
 * @brief Where the editor's screen is: the real terminal, a daemon client's window or narval-gui's window.
 * @details The driver in use, and the functions everything that draws or reads keys goes through. Part of
 * the terminal layer: it knows the OS layer (os.h) and nothing of the editor.
 */

#include "../include/screen_driver.h"

#include "../include/os.h"

static long termReadKeys(void *buf, const size_t n, const int timeout_ms)
{
    return os_stream_read(os_term_input(), buf, n, timeout_ms);
}

static const ScreenDriver s_terminal_driver = {os_term_write, termReadKeys, os_term_size, NULL, NULL, 0};
static const ScreenDriver *s_screen = &s_terminal_driver;

void screenSetDriver(const ScreenDriver *driver)
{
    s_screen = driver ? driver : &s_terminal_driver;
}

void screenWrite(const void *buf, const size_t n)
{
    s_screen->write(buf, n);
}

long screenReadKeys(void *buf, const size_t n, const int timeout_ms)
{
    return s_screen->read_keys(buf, n, timeout_ms);
}

int screenWait(OsStream *const *streams, const int n, const int timeout_ms, int *ready)
{
    if (s_screen->wait)
        return s_screen->wait(streams, n, timeout_ms, ready);
    return os_wait(streams, n, timeout_ms, ready);
}

int screenDrawsShadows(void)
{
    return s_screen->draws_shadows;
}

int screenSize(int *rows, int *cols)
{
    return s_screen->size(rows, cols);
}

int screenRestore(void)
{
    if (s_screen->restore)
    {
        s_screen->restore();
        return 1;
    }
    return 0;
}
