//
// Created by Giorgio on 01/05/2026.
//

#ifndef NARVAL_UTF8_H
#define NARVAL_UTF8_H
#include <stdarg.h>   // va_list, used by utf8VaPrintf below
#include <stdint.h>
#include <stddef.h>
#include "base/text_types.h"
#include <stddef.h>

// Turn a Utf8Char slot into the string terminator / end-of-file marker.
// These are functions (not multi-statement macros) so that they act as a
// single statement under an unbraced if/else/loop and evaluate their
// argument exactly once.
static inline void utf8SetEndOfString(Utf8Char *c)
{
    c->character[0] = 0;
    c->length = 1;
}

static inline void utf8SetEndOfFile(Utf8Char *c)
{
    c->character[0] = 255;
    c->length = 1;
}

#define END_OF_STRING(c) utf8SetEndOfString(&(c))
#define END_OF_FILE(c) utf8SetEndOfFile(&(c))

int32_t utf8StringCmp(Utf8Char* first_string, Utf8Char* second_string);
int32_t utf8StringNCmp(Utf8Char* first_string, Utf8Char* second_string, int n);

int utf8StringLen(const Utf8Char* character);
Utf8Char* stringToUtf8(unsigned char* string);
unsigned char* utf8ToString(const Utf8Char* string);
unsigned char* utf8ToNString(const Utf8Char* string, int n);
const Utf8Char *lastSlashUtf8(const Utf8Char * string);
void utf8Cpy(Utf8Char * dest, const Utf8Char * src);
void utf8NCpy(Utf8Char * dest, const Utf8Char * src, int n);

// How a row holds a NUL byte of its file, as rows and strings end at a real
// one: U+0000 in two bytes, which valid UTF-8 never contains. Saving turns
// it back into one byte (file_io.c).
#define UTF8_NUL "\xC0\x80"
int utf8IsNul(const Utf8Char *c);

/**
 * @brief How a character of a row is drawn: a control character (NUL, ESC,
 * ...) as its picture (U+2400 and on), which can't move the terminal's
 * cursor or change its colours; any other one, and a tab, as itself.
 */
Utf8Char utf8Printable(const Utf8Char *c);

// ── Display width ────────────────────────────────────────────────────────
// Terminal columns are not characters: CJK and most emoji take 2 columns,
// combining marks and zero-width format characters take 0.

uint32_t utf8CharCodepoint(const Utf8Char *c);
// Columns one character occupies on screen: 0, 1 or 2. A tab's depend on
// where it starts, which this can't know: 1 (see utf8TabWidth()).
int utf8CharWidth(const Utf8Char *c);
// A row keeps the tabs of its file. On screen one runs to the next multiple
// of the tab width, which the functions below take into account.
int utf8IsTab(const Utf8Char *c);
// Sets that width for all of them (the TAB-LENGTH setting).
void utf8SetTabWidth(int width);
// Columns a tab that starts at `column` takes.
int utf8TabWidth(int column);
// Screen column at which chars[index] starts (index may equal size).
int utf8ColumnOf(const Utf8Char *chars, int size, int index);
// Index of the character covering `column` (size if past the end).
int utf8IndexAtColumn(const Utf8Char *chars, int size, int column);

/**
 * @brief The characters of a row that fit in `width` columns starting at
 * column `x_offset`: chars[start, end). `lead_pad` blanks come first when a
 * wide character or a tab is cut by the left edge; `columns` counts them too.
 */
typedef struct {
    int start;
    int end;
    int lead_pad;
    int columns;
} Utf8Span;
void utf8VisibleSpan(const Utf8Char *chars, int size, int x_offset, int width, Utf8Span *span);

// Extracts the part of `filename` after its last '.' into `out` (plain C
// string, NUL-terminated, truncated to fit out_size). Returns 1 on success,
// 0 if filename is NULL (a scratch buffer's fullname legitimately is),
// there's no '.', the extension is empty, or it contains a non-ASCII byte
// (no registered extension can ever match one). Shared by the LSP-server
// lookup and the syntax-highlighter language lookup — both previously kept
// their own copy of this exact scan.
int utf8FilenameExtension(const Utf8Char *filename, char *out, size_t out_size);

int utf8Printf(Utf8Char * dest, size_t capacity, const char * format, ...);
int utf8VaPrintf(Utf8Char * dest, size_t capacity, const char * format, va_list ap);

int utf8IsPrintable(const Utf8Char* c);
int utf8CreateChar(const unsigned char* string, Utf8Char* new_char);
#endif //NARVAL_UTF8_H
