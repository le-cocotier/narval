#ifndef NARVAL_KEY_READER_H_
#define NARVAL_KEY_READER_H_

/**
 * @file key_reader.h
 * @brief Reading one key press (key_reader.c).
 */

#include "base/text_types.h"

/**
 * @brief Reads one key press, waiting for it, and returns it as a Utf8Char: a plain character, or the
 * encoding of a key and its modifiers (see keyToString() and src/base/define.h).
 * @return A newly allocated character: the caller frees it with gfree().
 */
Utf8Char* readUtf8Char(void);

#endif // NARVAL_KEY_READER_H_
