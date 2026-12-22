#ifndef NARVAL_TEXT_TYPES_H_
#define NARVAL_TEXT_TYPES_H_

/**
 * @file text_types.h
 * @brief Text as the editor stores it: characters, rows and per-character terminal attributes.
 * @details The lowest layer of types: no include of its own. A row is an array of Utf8Char, so an x position is a
 * character index, not a byte offset or a screen column.
 * Split out of data.h, which includes it.
 */

/***********************************************************************************************************************
 *
 *                                                   utf8 data
 *
 **********************************************************************************************************************/

/**
 * @struct Utf8Char
 * @brief Contains a single utf8 character.
 */
typedef struct utf8_char_t
{
    unsigned char character[4];
    char length; // must be between 1 and 4
} Utf8Char;

/**
 * @brief Per-character terminal rendering attributes (color/style),
 * only populated for rows belonging to a TERMINAL_BUFF buffer.
 */
typedef struct term_cell_attr_t
{
    // 0 = default; 1-256 = palette entry n-1 (so 1-8 are ANSI 30-37, 9-16
    // bright 90-97, 17-256 the rest of the 256 colours, 38;5;n);
    // TERM_COLOR_RGB | 0xRRGGBB = truecolour (38;2;r;g;b).
    unsigned int fg;
    unsigned int bg;         // same encoding as fg, for 40-47 / 100-107 / 48;...
    unsigned char bold : 1;
    unsigned char underline : 1;
    unsigned char reverse : 1;
    unsigned char italic : 1;
    unsigned char dim : 1;
    unsigned char strike : 1; // struck through (SGR 9): a deprecated name
} TermCellAttr;

#define TERM_COLOR_RGB 0x1000000u

/**
 * \struct Row
 * \brief Store one editor row
 * */
typedef struct row_t
{
    int size; /**< Size of the line */
    Utf8Char* characters;
    TermCellAttr* attrs;
} Row;

typedef struct context_buffer_t
{
    int editor_x, editor_y;
    int width, height;
    Row* rows;
} ContextBuffer;

#endif // NARVAL_TEXT_TYPES_H_
