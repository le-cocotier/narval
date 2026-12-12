#ifndef APPEND_BUFFER_H_
#define APPEND_BUFFER_H_

#include <stdlib.h>
#include <string.h>

/**
 * \struct abuf
 * \brief Contains text to add before writing to screen.
 * */
struct abuf
{
    char* b; /**< Text that will be printed */
    int len; /**< Length of the text */
    int bf_size; /**< Total length of buffer */
};

void abAppend(struct abuf *ab, const char *s, int len);

void abFree(struct abuf *ab);

#endif // APPEND_BUFFER_H_
