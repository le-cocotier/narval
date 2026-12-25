/**
 * @file utf8.c
 * @brief UTF-8 characters and strings: Utf8Char arrays, conversion, comparison, formatting and display width.
 * @details A base-layer file: it uses nothing of the editor. Reading a key press, which also produces
 * Utf8Chars, is key_reader.c.
 */

#include "base/utf8.h"
#include "base/galloc.h"
#include "os/os.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

/**
 * @brief Compares two characters: by their bytes (which, for UTF-8, orders
 * them by codepoint), then by length.
 */
static int utf8CharCmp(const Utf8Char* a, const Utf8Char* b)
{
    const int n = a->length < b->length ? a->length : b->length;
    const int d = memcmp(a->character, b->character, (size_t) n);
    return d ? d : a->length - b->length;
}

/**
 * @brief Compares two Utf8Char strings.
 * @return 0 if equal, otherwise <0 / >0 like strcmp().
 * @note Replaces a version that, on a byte-length mismatch (e.g. "é" vs
 * "e"), stopped without advancing and returned the difference of the
 * previous — equal — characters: "café.c" and "cafe.c" compared equal, and
 * a mismatch on the very first character read before the start of the
 * array.
 */
int32_t utf8StringCmp(Utf8Char* first_string, Utf8Char* second_string)
{
    int d;
    for (;; first_string++, second_string++)
    {
        d = utf8CharCmp(first_string, second_string);
        if (d || first_string->character[0] == '\0')
            return d;
    }
}

/**
 * @brief Like utf8StringCmp(), but compares at most `n` characters.
 */
int32_t utf8StringNCmp(Utf8Char* first_string, Utf8Char* second_string, int n)
{
    int d;
    for (; n > 0; n--, first_string++, second_string++)
    {
        d = utf8CharCmp(first_string, second_string);
        if (d || first_string->character[0] == '\0')
            return d;
    }
    return 0;
}

int utf8StringLen(const Utf8Char* character)
{
    int i = 0;
    const Utf8Char* pFirst = (Utf8Char *) character;
    while (*pFirst->character)
    {
        pFirst++;
        ++i;
    }
    return ++i;
}

/**
 * @brief Consume string to fill the Utf8Char struct
 * @param string String to find char to create
 * @param new_char Already allocated character to store data
 * @return return the amount of char consumed
 */
int utf8CreateChar(const unsigned char* string, Utf8Char* new_char)
{
    int i;
    // Callers may hand us galloc'd (uninitialized) storage; keep the bytes
    // past `length` deterministic for anything that copies or compares the
    // whole 4-byte array.
    memset(new_char->character, 0, sizeof(new_char->character));
    new_char->character[0] = string[0];
    // Calculating the length of the character
    if (new_char->character[0] < 0x80) // only one
    {
        new_char->length = 1;
    }
    else if (new_char->character[0] < 0xE0) // 2
    {
        new_char->length = 2;
    }
    else if (new_char->character[0] < 0xF0) // 3
    {
        new_char->length = 3;
    }
    else // 4
    {
        new_char->length = 4;
    }

    if (new_char->length > 1 ) // Getting all the remaining bytes of the character
    {
        // Invalid UTF-8 (a stray continuation byte, or a sequence cut short
        // — by the string's terminator too): the lead byte stands alone.
        // Reading the full length regardless ran past the end of the
        // string, and swallowed the bytes that follow.
        if (new_char->character[0] < 0xC0)
            new_char->length = 1;
        for (i = 1; i < new_char->length; i++)
        {
            if ((string[i] & 0xC0) != 0x80)
            {
                new_char->length = 1;
                break;
            }
        }
        if (new_char->length > 1)
            memcpy(new_char->character + 1, string + 1, new_char->length - 1);
    }

    return new_char->length;
}

/**
 *
 * @param string utf8 string to convert
 * @return An allocated string (char*)
 */
unsigned char* utf8ToString(const Utf8Char* string)
{
    // Measured first, then copied into one allocation: growing the result
    // by a realloc per character made saving, autosaving or searching a
    // big file cost a realloc (and a galloc lookup) per character.
    const Utf8Char* c;
    unsigned char* new_string;
    size_t size = 0;
    size_t i = 0;
    for (c = string; *c->character != '\0'; c++)
        size += (size_t) c->length;
    new_string = galloc(size + 1);
    if (!new_string)
        return NULL;
    for (c = string; *c->character != '\0'; c++)
    {
        if (c->length == 1)
            new_string[i++] = c->character[0];
        else
        {
            memcpy(new_string + i, c->character, (size_t) c->length);
            i += (size_t) c->length;
        }
    }
    new_string[i] = '\0';
    return new_string;
}


unsigned char* utf8ToNString(const Utf8Char* string, int n) {
    unsigned char* new_string = gcalloc( (n * 4) + 1, sizeof(unsigned char));
    // Allocation is in most case. It's done to optimize memory access. One allocation for all string.
    int i = 0;
    while (*string->character != '\0' && n--)
    {
        memcpy(new_string + i, string->character, string->length);
        i += string->length;
        string++;
    }
    new_string[i] = '\0';
    return new_string;

}

/**
 *
 * @param string a char string to convert in utf8
 * @return An allocated utf8 string
 */
Utf8Char* stringToUtf8(unsigned char* string)
{
    // +1 for the END_OF_STRING terminator written after the loop.
    Utf8Char* new_string = gcalloc(strlen((char*)string) + 1, sizeof(Utf8Char));
    int i = 0;
    while (*string != '\0')
    {
        string += utf8CreateChar(string, new_string + i);
        ++i;
    }
    END_OF_STRING(new_string[i]);
    return new_string;
}

/**
 * @brief Return a pointer to the last slash of the given string or NULL if no slash is found
 */
const Utf8Char *lastSlashUtf8(const Utf8Char * string){
    const Utf8Char * last_slash = NULL;
    while (*string->character) { //Look at the entire string
        if (*string->character == '/')
            last_slash = string;
        string++;
    }
    return last_slash;
}

int utf8FilenameExtension(const Utf8Char *filename, char *out, const size_t out_size)
{
    int len;
    int dot;
    int i;
    size_t j;
    out[0] = '\0';
    if (!filename || out_size == 0)
        return 0;

    len = utf8StringLen(filename); // includes the terminator
    if (len < 3) return 0; // need at least "x.e" -> 3 real chars + terminator

    dot = -1;
    for (i = 0; i < len - 1; i++)
        if (filename[i].length == 1 && filename[i].character[0] == '.')
            dot = i;
    if (dot < 0) return 0;

    j = 0;
    for (i = dot + 1; i < len - 1 && j < out_size - 1; i++)
    {
        if (filename[i].length != 1) return 0; // non-ASCII: no registered extension can match
        out[j++] = (char) filename[i].character[0];
    }
    out[j] = '\0';
    return j > 0;
}

void utf8Cpy(Utf8Char * dest, const Utf8Char * src) {
    int i;
    while (*src->character != '\0') {
        dest->length = src->length;
        for (i = 0; i < dest->length; ++i)
            dest->character[i] = src->character[i];
        src++;
        dest++;
    }
    END_OF_STRING((*dest));
}

void utf8NCpy(Utf8Char * dest, const Utf8Char * src, int n) {
    int i;
    while (*src->character != '\0' && n > 0) {
        dest->length = src->length;
        for (i = 0; i < dest->length; ++i)
            dest->character[i] = src->character[i];
        src++;
        dest++;
        n--;
    }
    END_OF_STRING((*dest));
}

/**
 * @brief Print a formatted string into the destination Utf8Char buffer. the format can be %s, %d, %u (for utf8 strings)
 * @param dest The destination Utf8Char buffer
 * @param capacity The number of Utf8Char elements available at dest (including room for the terminator)
 * @param format The format string
 * @param ... The arguments to format
 * @return The number of characters printed
 */
int utf8Printf(Utf8Char * dest, const size_t capacity, const char * format, ...) {
    int format_len = 0;
    int written_len = 0;
    size_t used = 0;
    Utf8Char* string = NULL;
    char temp[40] = {0};
    //analyse the string for %s, %d, %u
    va_list ap;
    size_t remaining;
    Utf8Char* u_arg;
    va_start(ap, format);

    if (capacity == 0) {
        va_end(ap);
        return 0;
    }

    while (*format && used + 1 < capacity) {
        remaining = capacity - 1 - used;
        if (*format == '%') {
            format++;
            switch (*format) {
                case 's':
                    string = stringToUtf8((unsigned char *) va_arg(ap, char *));
                    written_len = utf8StringLen(string) - 1;
                    if ((size_t) written_len > remaining)
                        written_len = (int) remaining;
                    utf8NCpy(dest, string, written_len);
                    gfree(string);
                    string = NULL;
                    break;
                case 'd':
                    written_len = sprintf(temp,"%d", va_arg(ap, int));
                    string = stringToUtf8((unsigned char *) temp);
                    if ((size_t) written_len > remaining)
                        written_len = (int) remaining;
                    utf8NCpy(dest, string, written_len);
                    gfree(string);
                    string = NULL;
                    break;
                case 'u':
                    {
                        u_arg = va_arg(ap, Utf8Char*);
                        written_len = utf8StringLen(u_arg) - 1; // see Bug 2 for the -1
                        if ((size_t) written_len > remaining)
                            written_len = (int) remaining;
                        utf8NCpy(dest, u_arg, written_len);
                    }
                    break;
                default:
                    // Unrecognized specifier (a typo'd %x, a stray %%, ...):
                    // write nothing rather than reuse whatever written_len
                    // was left over from the previous substitution — that
                    // used to silently replay the last write's length here.
                    written_len = 0;
                    break;
            }
            dest += written_len;
            used += written_len;
            format_len += written_len;
            format++;
        } else {
            format += utf8CreateChar((const unsigned char *) format, dest);
            dest++;
            ++used;
            format_len++;
        }
    }
    va_end(ap);
    END_OF_STRING((*dest));

    return format_len;
}

/**
 * @brief Print a formatted string into the destination Utf8Char buffer. the format can be %s, %d, %u (for utf8 strings)
 * @param dest The destination Utf8Char buffer
 * @param capacity The number of Utf8Char elements available at dest (including room for the terminator)
 * @param format The format string
 * @param ap The arguments to format, as a va_list
 * @return The number of characters printed
 */
int utf8VaPrintf(Utf8Char * dest, size_t capacity, const char * format, va_list ap) {
    int format_len = 0;
    int written_len = 0;
    size_t used = 0;
    Utf8Char* string = NULL;
    char temp[40] = {0};
    size_t remaining;
    Utf8Char* u_arg;
    //analyse the string for %s, %d, %u

    if (capacity == 0)
        return 0;

    while (*format && used + 1 < capacity) {
        remaining = capacity - 1 - used;
        if (*format == '%') {
            format++;
            switch (*format) {
                case 's':
                    string = stringToUtf8((unsigned char *) va_arg(ap, char *));
                    written_len = utf8StringLen(string) - 1;
                    if ((size_t) written_len > remaining)
                        written_len = (int) remaining;
                    utf8NCpy(dest, string, written_len);
                    gfree(string);
                    string = NULL;
                    break;
                case 'd':
                    written_len = sprintf(temp,"%d", va_arg(ap, int));
                    string = stringToUtf8((unsigned char *) temp);
                    if ((size_t) written_len > remaining)
                        written_len = (int) remaining;
                    utf8NCpy(dest, string, written_len);
                    gfree(string);
                    string = NULL;
                    break;
                case 'u':
                    {
                        u_arg = va_arg(ap, Utf8Char*);
                        written_len = utf8StringLen(u_arg) - 1;
                        if ((size_t) written_len > remaining)
                            written_len = (int) remaining;
                        utf8NCpy(dest, u_arg, written_len);
                    }
                    break;
                default:
                    // Unrecognized specifier (a typo'd %x, a stray %%, ...):
                    // write nothing rather than reuse whatever written_len
                    // was left over from the previous substitution — that
                    // used to silently replay the last write's length here.
                    written_len = 0;
                    break;
            }
            dest += written_len;
            used += written_len;
            format_len += written_len;
            format++;
        } else {
            format += utf8CreateChar((const unsigned char*) format, dest);
            dest++;
            ++used;
            format_len++;
        }
    }
    END_OF_STRING((*dest));
    return format_len;
}

/**
 * @brief Determine whether a Utf8Char represents a printable, insertable
 * character — as opposed to a control code, a synthetic key sentinel
 * (arrows, page up/down, etc.), or a malformed/empty character.
 * @param c The character to check
 * @return 1 if printable, 0 otherwise
 */
int utf8IsPrintable(const Utf8Char* c)
{
    unsigned char ch;
    if (c == NULL || c->length < 1 || c->length > 4)
        return 0;

    if (c->length == 1)
    {
        ch = c->character[0];

        // ASCII control characters (0x00-0x1F) and DEL (0x7F) are never printable
        if (ch < 0x20 || ch == 0x7F)
            return 0;

        // Synthetic sentinel range reserved for ARROW_UP/PAGE_DOWN/F5/etc
        // (0x80-0xBF) — see define.h. These are never real printable text,
        // even though they're single-byte and >= 0x20.
        if (ch >= 0x80 && ch <= 0xBF)
            return 0;

        return 1; // plain printable ASCII
    }

    // Multi-byte (length 2-4): genuine UTF-8 sequences are printable text.
    // (Real terminal-emulation edge cases — combining marks, zero-width
    // joiners, etc. — aren't screened out here; add codepoint-range checks
    // via utf8CharCodepoint() if you need to exclude those later.)
    return 1;
}

/**
 * @brief Decode the Unicode codepoint stored in a Utf8Char.
 * @note Utf8Char already carries its own byte length, so this is a direct
 * decode of the 1-4 raw bytes — no lookahead into a byte stream needed.
 * @return the codepoint, or U+FFFD for a malformed length
 */
uint32_t utf8CharCodepoint(const Utf8Char *c)
{
    const unsigned char *b = c->character;
    switch (c->length)
    {
    case 1: return b[0];
    case 2: return ((uint32_t)(b[0] & 0x1F) << 6) | (b[1] & 0x3F);
    case 3: return ((uint32_t)(b[0] & 0x0F) << 12) | ((uint32_t)(b[1] & 0x3F) << 6) | (b[2] & 0x3F);
    case 4: return ((uint32_t)(b[0] & 0x07) << 18) | ((uint32_t)(b[1] & 0x3F) << 12) |
                   ((uint32_t)(b[2] & 0x3F) << 6) | (b[3] & 0x3F);
    default: return 0xFFFD;
    }
}

typedef struct { uint32_t first; uint32_t last; } CodepointRange;

static int inRanges(const uint32_t cp, const CodepointRange *ranges, const int n)
{
    int lo = 0;
    int hi = n - 1;
    int mid;
    if (cp < ranges[0].first || cp > ranges[n - 1].last)
        return 0;
    while (lo <= hi)
    {
        mid = (lo + hi) / 2;
        if (cp > ranges[mid].last) lo = mid + 1;
        else if (cp < ranges[mid].first) hi = mid - 1;
        else return 1;
    }
    return 0;
}

// Characters that take no column of their own: combining marks, which
// draw over the previous character, and invisible format characters.
static const CodepointRange zero_width[] = {
    {0x0300, 0x036F}, {0x0483, 0x0489}, {0x0591, 0x05BD}, {0x05BF, 0x05BF},
    {0x05C1, 0x05C2}, {0x05C4, 0x05C5}, {0x05C7, 0x05C7}, {0x0610, 0x061A},
    {0x064B, 0x065F}, {0x0670, 0x0670}, {0x06D6, 0x06DC}, {0x06DF, 0x06E4},
    {0x06E7, 0x06E8}, {0x06EA, 0x06ED}, {0x0900, 0x0902}, {0x093A, 0x093A},
    {0x093C, 0x093C}, {0x0941, 0x0948}, {0x094D, 0x094D}, {0x0951, 0x0957},
    {0x0962, 0x0963}, {0x0E31, 0x0E31}, {0x0E34, 0x0E3A}, {0x0E47, 0x0E4E},
    {0x1AB0, 0x1AFF}, {0x1DC0, 0x1DFF}, {0x200B, 0x200F}, {0x202A, 0x202E},
    {0x2060, 0x2064}, {0x20D0, 0x20FF}, {0x302A, 0x302D}, {0x3099, 0x309A},
    {0xFE00, 0xFE0F}, {0xFE20, 0xFE2F}, {0xFEFF, 0xFEFF}, {0x1F3FB, 0x1F3FF},
    {0xE0001, 0xE0001}, {0xE0020, 0xE007F}, {0xE0100, 0xE01EF},
};

// East Asian Wide and Fullwidth characters, and emoji drawn as pictures:
// two columns in every common terminal.
static const CodepointRange double_width[] = {
    {0x1100, 0x115F}, {0x231A, 0x231B}, {0x2329, 0x232A}, {0x23E9, 0x23EC},
    {0x23F0, 0x23F0}, {0x23F3, 0x23F3}, {0x25FD, 0x25FE}, {0x2614, 0x2615},
    {0x2648, 0x2653}, {0x267F, 0x267F}, {0x2693, 0x2693}, {0x26A1, 0x26A1},
    {0x26AA, 0x26AB}, {0x26BD, 0x26BE}, {0x26C4, 0x26C5}, {0x26CE, 0x26CE},
    {0x26D4, 0x26D4}, {0x26EA, 0x26EA}, {0x26F2, 0x26F3}, {0x26F5, 0x26F5},
    {0x26FA, 0x26FA}, {0x26FD, 0x26FD}, {0x2705, 0x2705}, {0x270A, 0x270B},
    {0x2728, 0x2728}, {0x274C, 0x274C}, {0x274E, 0x274E}, {0x2753, 0x2755},
    {0x2757, 0x2757}, {0x2795, 0x2797}, {0x27B0, 0x27B0}, {0x27BF, 0x27BF},
    {0x2B1B, 0x2B1C}, {0x2B50, 0x2B50}, {0x2B55, 0x2B55}, {0x2E80, 0x303E},
    {0x3041, 0x33FF}, {0x3400, 0x4DBF}, {0x4E00, 0x9FFF}, {0xA000, 0xA4CF},
    {0xA960, 0xA97F}, {0xAC00, 0xD7A3}, {0xF900, 0xFAFF}, {0xFE10, 0xFE19},
    {0xFE30, 0xFE6F}, {0xFF00, 0xFF60}, {0xFFE0, 0xFFE6}, {0x16FE0, 0x16FE4},
    {0x17000, 0x18CFF}, {0x1B000, 0x1B2FF}, {0x1F004, 0x1F004}, {0x1F0CF, 0x1F0CF},
    {0x1F18E, 0x1F18E}, {0x1F191, 0x1F19A}, {0x1F200, 0x1F251}, {0x1F300, 0x1F320},
    {0x1F32D, 0x1F335}, {0x1F337, 0x1F37C}, {0x1F37E, 0x1F393}, {0x1F3A0, 0x1F3CA},
    {0x1F3CF, 0x1F3D3}, {0x1F3E0, 0x1F3F0}, {0x1F3F4, 0x1F3F4}, {0x1F3F8, 0x1F3FA},
    {0x1F400, 0x1F43E}, {0x1F440, 0x1F440}, {0x1F442, 0x1F4FC}, {0x1F4FF, 0x1F53D},
    {0x1F54B, 0x1F54E}, {0x1F550, 0x1F567}, {0x1F57A, 0x1F57A}, {0x1F595, 0x1F596},
    {0x1F5A4, 0x1F5A4}, {0x1F5FB, 0x1F64F}, {0x1F680, 0x1F6C5}, {0x1F6CC, 0x1F6CC},
    {0x1F6D0, 0x1F6D2}, {0x1F6D5, 0x1F6D7}, {0x1F6DC, 0x1F6DF}, {0x1F6EB, 0x1F6EC},
    {0x1F6F4, 0x1F6FC}, {0x1F7E0, 0x1F7EB}, {0x1F7F0, 0x1F7F0}, {0x1F90C, 0x1F93A},
    {0x1F93C, 0x1F945}, {0x1F947, 0x1F9FF}, {0x1FA70, 0x1FAFF}, {0x20000, 0x2FFFD},
    {0x30000, 0x3FFFD},
};

int utf8CharWidth(const Utf8Char *c)
{
    const uint32_t cp = utf8CharCodepoint(c);
    if (cp < 0x300)
        return 1; // ASCII and Latin: the common case, no table lookup
    if (inRanges(cp, zero_width, (int)(sizeof(zero_width) / sizeof(zero_width[0]))))
        return 0;
    if (inRanges(cp, double_width, (int)(sizeof(double_width) / sizeof(double_width[0]))))
        return 2;
    return 1;
}

int utf8IsNul(const Utf8Char *c)
{
    return c->length == 2 && memcmp(c->character, UTF8_NUL, 2) == 0;
}

Utf8Char utf8Printable(const Utf8Char *c)
{
    Utf8Char picture = {.character = {0xE2, 0x90, 0x80}, .length = 3}; // U+2400
    if (utf8IsNul(c))
        return picture;
    if (c->length != 1 || utf8IsTab(c) || (c->character[0] >= 0x20 && c->character[0] != 0x7F))
        return *c;
    picture.character[2] = (unsigned char)(0x80 + (c->character[0] == 0x7F ? 0x21 : c->character[0]));
    return picture;
}

static int s_tab_width = 4;

int utf8IsTab(const Utf8Char *c)
{
    return c->length == 1 && c->character[0] == '\t';
}

void utf8SetTabWidth(const int width)
{
    s_tab_width = width > 0 ? width : 4;
}

int utf8TabWidth(const int column)
{
    return s_tab_width - column % s_tab_width;
}

// Columns `c` takes when it starts at `column`.
static int widthAt(const Utf8Char *c, const int column)
{
    return utf8IsTab(c) ? utf8TabWidth(column) : utf8CharWidth(c);
}

int utf8ColumnOf(const Utf8Char *chars, const int size, const int index)
{
    int col = 0;
    int i;
    for (i = 0; i < index && i < size; i++)
        col += widthAt(&chars[i], col);
    if (index > size)
        col += index - size; // past the end: one column per position
    return col;
}

int utf8IndexAtColumn(const Utf8Char *chars, const int size, const int column)
{
    int col = 0;
    int i;
    int w;
    for (i = 0; i < size; i++)
    {
        w = widthAt(&chars[i], col);
        if (col + w > column && w > 0)
            return i;
        col += w;
    }
    return size;
}

void utf8VisibleSpan(const Utf8Char *chars, const int size, const int x_offset, const int width,
                     Utf8Span *span)
{
    int col;
    int i;
    int w;
    memset(span, 0, sizeof(*span));
    span->start = utf8IndexAtColumn(chars, size, x_offset);
    col = utf8ColumnOf(chars, size, span->start);
    if (span->start < size && col < x_offset)
    {
        // A wide character or a tab cut by the left edge: what is left of it
        // is blank.
        span->lead_pad = col + widthAt(&chars[span->start], col) - x_offset;
        span->start++;
        col = x_offset + span->lead_pad;
    }
    // Combining marks of a character that scrolled out of view have
    // nothing left to draw on.
    while (span->start < size && utf8CharWidth(&chars[span->start]) == 0)
        span->start++;
    span->columns = span->lead_pad;
    for (i = span->start; i < size; i++)
    {
        w = widthAt(&chars[i], col);
        if (span->columns + w > width)
            break;
        span->columns += w;
        col += w;
    }
    span->end = i;
}
