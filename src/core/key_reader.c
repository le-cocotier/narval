/**
 * @file key_reader.c
 * @brief Reads one key press from the screen driver and names it.
 * @details Turns the bytes of the terminal's input (or the GUI window's, which sends the same ones) into a
 * Utf8Char: a plain character, or a key name such as ARROW-UP or CTRL-x in the encoding keyToString() reads
 * (see src/base/define.h). Understands the escape sequences of xterm, including the modifyOtherKeys and SGR mouse
 * forms, and records the position of a mouse report in E.mouse_row and E.mouse_col.
 */

#include "core/key_reader.h"
#include "core/data.h"
#include "base/define.h"
#include "base/galloc.h"
#include "core/terminal.h"
#include "base/utf8.h"

#include <stdio.h>
#include <string.h>

extern EditorConfig E;

// How long a paste may stall before it is taken to be over, should the
// terminal never say so.
#define PASTE_WAIT_MS 3000

static int s_paste_started; // ESC [ 200 ~ was just read
static int s_in_paste;      // inside a paste: its end hasn't been read
static int s_was_pasted;    // the key returned last was pasted
static char s_held[8];      // bytes read ahead, to look for the paste's end
static int s_held_len;
static int s_held_pos;

/**
 * @brief Reads one byte of a paste: what was read ahead first.
 * @return 1, or 0 when nothing came in time.
 */
static int pasteByte(char *byte)
{
    if (s_held_pos < s_held_len)
    {
        *byte = s_held[s_held_pos++];
        return 1;
    }
    return screenReadKeys(byte, 1, PASTE_WAIT_MS) == 1;
}

/**
 * @brief Puts `n` bytes back, ahead of any still held.
 */
static void unreadPasteBytes(const char *bytes, const int n)
{
    const int rest = s_held_len - s_held_pos;

    memmove(s_held + n, s_held + s_held_pos, (size_t) rest);
    memcpy(s_held, bytes, (size_t) n);
    s_held_len = n + rest;
    s_held_pos = 0;
}

/**
 * @brief Reads past ESC [ 201 ~ if it comes next.
 * @return 1 when the paste is over, 0 when more of it follows (nothing is
 * consumed then).
 */
static int pasteEndFollows(void)
{
    static const char end[] = "\x1b[201~";
    char got[6];
    int n = 0;

    while (n < 6)
    {
        if (!pasteByte(&got[n]))
        {
            if (n == 0)
                return 1; // stalled
            break;
        }
        n++;
        if (got[n - 1] != end[n - 1])
            break;
    }
    if (n == 6 && memcmp(got, end, 6) == 0)
        return 1;
    unreadPasteBytes(got, n);
    return 0;
}

/**
 * @brief Reads the next pasted character into `key`, as it is: nothing in
 * a paste is a key sequence.
 */
static void readPastedChar(Utf8Char *key)
{
    char byte;
    int length;
    int i;

    memset(key, 0, sizeof(*key));
    if (!pasteByte(&byte))
    {
        s_in_paste = 0; // stalled, or the window is gone
        return;
    }
    key->character[0] = (unsigned char) byte;
    length = key->character[0] < 0xC0 ? 1 : key->character[0] < 0xE0 ? 2 :
             key->character[0] < 0xF0 ? 3 : 4;
    for (i = 1; i < length && pasteByte(&byte); i++)
    {
        if (((unsigned char) byte & 0xC0) != 0x80)
        {
            unreadPasteBytes(&byte, 1); // not UTF-8: leave it its own turn
            break;
        }
        key->character[i] = (unsigned char) byte;
    }
    key->length = (char) i;
    s_in_paste = !pasteEndFollows();
    s_was_pasted = 1;
}

int keyReaderWasPasted(void)
{
    return s_was_pasted;
}

int keyReaderPasteContinues(void)
{
    return s_in_paste;
}

/**
 * @brief Reads `n` key bytes, waiting up to 100ms for each — the timing
 * raw mode's VTIME=1 gave read(): enough for the rest of an escape
 * sequence to arrive, short enough that a lone ESC still reads as ESC.
 * @return How many bytes were read (fewer than `n` if input stopped).
 */
static int readKeyBytes(void *buf, const int n)
{
    int got = 0;
    long r;
    while (got < n)
    {
        r = screenReadKeys((char *) buf + got, (size_t) (n - got), 100);
        if (r <= 0)
            break;
        got += (int) r;
    }
    return got;
}

/**
 * @brief Which function key (0 for F1 ... 11 for F12) sends CSI <number> ~,
 * or -1 for none.
 */
static int functionKeyFromTilde(const int number)
{
    if (number >= 11 && number <= 15) return number - 11;      // F1-F5
    if (number >= 17 && number <= 21) return number - 17 + 5;  // F6-F10
    if (number == 23 || number == 24) return number - 23 + 10; // F11, F12
    return -1;
}

/**
 * @brief Shift+F5-F12 as Terminal.app sends them: the VT220's F13-F20
 * codes (25, 26, 28, 29, 31-34), with no modifier. -1 for any other.
 */
static int shiftedFunctionKeyFromTilde(const int number)
{
    if (number == 25 || number == 26) return number - 25 + 4;  // S-F5, S-F6
    if (number == 28 || number == 29) return number - 28 + 6;  // S-F7, S-F8
    if (number >= 31 && number <= 34) return number - 31 + 8;  // S-F9-S-F12
    return -1;
}

/**
 * @brief Turns a mouse report's button code into a key, and remembers
 * where the pointer was.
 * @param button xterm's button byte: 0-2 left/middle/right, +4 Shift,
 * +8 Alt, +16 Ctrl, +32 motion (32: left button held), +64 wheel (64 up, 65 down; the other way
 * round with MOUSE-REVERSE-SCROLL)
 * @param col, row 1-based screen cell
 * @param press 0 for a release (SGR's final 'm')
 */
static unsigned char mouseKey(const int button, const int col, const int row, const int press)
{
    const int b = button & ~(4 | 8 | 16); // modifiers aren't part of the key's name

    E.mouse_col = col - 1;
    E.mouse_row = row - 1;
    E.mouse_mods = ((button & 4) ? KEY_MOD_SHIFT : 0) | ((button & 8) ? KEY_MOD_ALT : 0) |
                   ((button & 16) ? KEY_MOD_CTRL : 0);
    if (b == 64 || b == 65)
        return (b == 64) != (E.constantes.MOUSE_REVERSE_SCROLL != 0) ? WHEEL_UP : WHEEL_DOWN;
    if (b == 0 && press)
        return MOUSE_LEFT;
    if (b == 32)
        return MOUSE_DRAG; // motion with the left button down (1002)
    return MOUSE_OTHER;
}

/**
 * @brief Reads the rest of an SGR (1006) mouse report, ESC [ < b ; x ; y M
 * (press) or ...m (release), after the '<'.
 */
static unsigned char readSgrMouse(void)
{
    int values[3] = {0, 0, 0};
    int n = 0;
    int seq_len = 0;
    char c;

    for (;;)
    {
        if (readKeyBytes(&c, 1) != 1 || ++seq_len > 16)
            return MOUSE_OTHER; // truncated or runaway: drop it
        if (c >= '0' && c <= '9')
            values[n] = values[n] * 10 + (c - '0');
        else if (c == ';' && n < 2)
            n++;
        else
            break;
    }
    if (n != 2 || (c != 'M' && c != 'm'))
        return MOUSE_OTHER;
    return mouseKey(values[0], values[1], values[2], c == 'M');
}

/**
 * @brief Reads the rest of a legacy X10 mouse report, ESC [ M b x y, each
 * byte offset by 32 — what a terminal without SGR mode support sends.
 * Columns past 223 can't be encoded in it; those clicks land on the edge.
 */
static unsigned char readX10Mouse(void)
{
    unsigned char bytes[3];
    if (readKeyBytes(bytes, 3) != 3)
        return MOUSE_OTHER;
    // Release is button 3 here: which button went up isn't reported.
    return mouseKey(bytes[0] - 32, bytes[1] - 32, bytes[2] - 32, (bytes[0] & 3) != 3);
}

/**
 * @brief xterm's modifier parameter (1 + 1 Shift, 2 Alt, 4 Ctrl, 8 Meta)
 * as KEY_MOD_* bits; Meta counts as Alt. Caps and Num Lock are dropped.
 * @details Super: 16 in any sequence (kitty's Hyper, which nothing here
 * uses; narval-gui's way of sending the arrows and F-keys with Cmd), and 8
 * in kitty's CSI u (`kitty`), where 32 is Meta. Elsewhere 8 stays Meta.
 */
static int modsFromXterm(const long param, const int kitty)
{
    const long bits = param - 1;
    int mods = 0;

    if (bits <= 0)
        return 0;
    if (bits & 1)
        mods |= KEY_MOD_SHIFT;
    if (bits & (kitty ? 2 | 32 : 2 | 8))
        mods |= KEY_MOD_ALT;
    if (bits & (kitty ? 8 | 16 : 16))
        mods |= KEY_MOD_SUPER;
    if (bits & 4)
        mods |= KEY_MOD_CTRL;
    return mods;
}

/**
 * @brief The key a CSI or SS3 sequence's final letter names (arrows,
 * Home/End, F1-F4), or 0.
 */
static unsigned char keyFromFinal(const char final)
{
    switch (final)
    {
        case 'A': return ARROW_UP;
        case 'B': return ARROW_DOWN;
        case 'C': return ARROW_RIGHT;
        case 'D': return ARROW_LEFT;
        case 'H': return BEG_LINE;
        case 'F': return END_LINE;
        case 'P': case 'Q': case 'R': case 'S':
            return (unsigned char) (FUNCTION_KEY + (final - 'P'));
        default:  return 0;
    }
}

/**
 * @brief The key for a character reported by its codepoint, as
 * modifyOtherKeys (CSI 27 ; m ; c ~) and CSI u (CSI c ; m u) do.
 * Modifiers on a non-ASCII character are dropped: it's typed.
 */
static void keyFromCodepoint(Utf8Char *key, const long cp, const int mods)
{
    if (cp > 0 && cp < 0x80)
        keyMake(key, mods, (unsigned char) cp);
    else if (cp >= 0x80 && cp < 0x110000 && !(cp >= 0xE000 && cp < 0xF900))
    {
        // (The private use area is where kitty puts its functional keys.)
        memset(key, 0, sizeof(*key));
        if (cp < 0x800)
        {
            key->character[0] = (unsigned char) (0xC0 | (cp >> 6));
            key->character[1] = (unsigned char) (0x80 | (cp & 0x3F));
            key->length = 2;
        }
        else if (cp < 0x10000)
        {
            key->character[0] = (unsigned char) (0xE0 | (cp >> 12));
            key->character[1] = (unsigned char) (0x80 | ((cp >> 6) & 0x3F));
            key->character[2] = (unsigned char) (0x80 | (cp & 0x3F));
            key->length = 3;
        }
        else
        {
            key->character[0] = (unsigned char) (0xF0 | (cp >> 18));
            key->character[1] = (unsigned char) (0x80 | ((cp >> 12) & 0x3F));
            key->character[2] = (unsigned char) (0x80 | ((cp >> 6) & 0x3F));
            key->character[3] = (unsigned char) (0x80 | (cp & 0x3F));
            key->length = 4;
        }
    }
    else
        keyMake(key, 0, UNKNOWN_KEY);
}

/**
 * @brief The key a CSI <number> ~ sequence names, without its modifiers
 * (which it adds to `mods`): Home, Delete, Page Up, F5..., or UNKNOWN_KEY.
 */
static unsigned char keyFromTilde(const long number, int *mods)
{
    int fkey;

    switch (number)
    {
        case 1: case 7: return BEG_LINE;
        case 3:         return DEL_KEY;
        case 4: case 8: return END_LINE;
        case 5:         return PAGE_UP;
        case 6:         return PAGE_DOWN;
        default:
            break;
    }
    // F1-F12: 11-15, 17-21, 23, 24 (the gaps are history); Shift+F5-F12
    // on Terminal.app: 25-34; Insert (2) and the rest are unbound.
    fkey = functionKeyFromTilde((int) number);
    if (fkey < 0 && (fkey = shiftedFunctionKeyFromTilde((int) number)) >= 0)
        *mods |= KEY_MOD_SHIFT;
    return fkey >= 0 ? (unsigned char) (FUNCTION_KEY + fkey) : UNKNOWN_KEY;
}

/**
 * @brief Reads a CSI sequence's parameters up to its final byte, after
 * ESC [ and its first byte `first` (a digit or ';').
 * @details Read to the final byte however long the sequence is: stopping
 * early left the rest in the input to be typed as text (Ctrl+Delete used
 * to insert "5~"). Sub-parameters after ':' (kitty's) are skipped.
 * @return the final byte, 0 for a truncated or runaway sequence
 */
static char readCsiParams(const char first, long *params, int *count)
{
    int n = 0;
    int in_sub = 0;
    int seq_len = 0;
    char c = first;

    params[0] = params[1] = params[2] = params[3] = 0;
    for (;;)
    {
        if (c >= '0' && c <= '9')
        {
            if (!in_sub && params[n] < 0x1000000)
                params[n] = params[n] * 10 + (c - '0');
        }
        else if (c == ':')
            in_sub = 1;
        else if (c == ';')
        {
            if (n < 3)
                n++;
            in_sub = 0;
        }
        else
            break;
        if (readKeyBytes(&c, 1) != 1 || ++seq_len > 32)
            return 0;
    }
    *count = n + 1;
    return c;
}

/**
 * @brief Decodes the rest of a CSI (ESC [) or SS3 (ESC O) sequence into
 * `key`, after ESC and `intro`.
 */
static void readEscapeSequence(Utf8Char *key, const char intro)
{
    char seq1;
    char final;
    long params[4];
    int count;
    int mods;
    unsigned char base;

    if (readKeyBytes(&seq1, 1) != 1)
    {
        keyMake(key, 0, '\x1b'); // incomplete sequence, treat as lone ESC
        return;
    }

    if (intro == 'O')
    {
        // ESC O 5 P: Ctrl+F1 on some terminals.
        mods = 0;
        if (seq1 >= '2' && seq1 <= '9')
        {
            mods = modsFromXterm(seq1 - '0', 0);
            if (readKeyBytes(&seq1, 1) != 1)
                seq1 = 0;
        }
        if ((base = keyFromFinal(seq1)) != 0)
            // \x1bOP-\x1bOS: F1-F4 on xterm and most terminals; \x1bOA:
            // the arrows in application cursor mode.
            keyMake(key, mods, base);
        else if (seq1 >= 'a' && seq1 <= 'd')
            // rxvt's Ctrl+arrows.
            keyMake(key, KEY_MOD_CTRL, keyFromFinal((char) (seq1 - 'a' + 'A')));
        else
            keyMake(key, 0, '\x1b');
        return;
    }

    if (seq1 == '<')
        keyMake(key, 0, readSgrMouse());
    else if (seq1 == 'M')
        keyMake(key, 0, readX10Mouse());
    else if ((seq1 >= '0' && seq1 <= '9') || seq1 == ';')
    {
        // CSI <number> [; <modifier> [; <code>]] <final>: \x1b[3~ (Delete),
        // \x1b[15~ (F5), \x1b[3;5~ (Ctrl+Delete), \x1b[1;3C (Alt+Right),
        // \x1b[27;5;49~ (Ctrl+1, modifyOtherKeys), \x1b[49;5u (CSI u).
        final = readCsiParams(seq1, params, &count);
        mods = count > 1 ? modsFromXterm(params[1], final == 'u') : 0;
        if (final == '~' && params[0] == 27 && count > 2)
            keyFromCodepoint(key, params[2], mods);
        else if (final == 'u')
            keyFromCodepoint(key, params[0], mods);
        else if (final == '~' && params[0] == 200)
        {
            s_paste_started = 1;
            keyMake(key, 0, UNKNOWN_KEY);
        }
        else if (final == '~' || final == '^' || final == '$' || final == '@')
        {
            // rxvt marks Ctrl with ^, Shift with $, both with @.
            if (final == '^' || final == '@')
                mods |= KEY_MOD_CTRL;
            if (final == '$' || final == '@')
                mods |= KEY_MOD_SHIFT;
            base = keyFromTilde(params[0], &mods);
            keyMake(key, base == UNKNOWN_KEY ? 0 : mods, base);
        }
        else if (final == 'Z')
            keyMake(key, mods | KEY_MOD_SHIFT, '\t');
        else if ((base = keyFromFinal(final)) != 0)
            keyMake(key, mods, base);
        else
            keyMake(key, 0, UNKNOWN_KEY);
    }
    else if ((base = keyFromFinal(seq1)) != 0)
        keyMake(key, 0, base);
    else if (seq1 == 'Z')
        keyMake(key, KEY_MOD_SHIFT, '\t'); // Shift+Tab
    else if (seq1 >= 'a' && seq1 <= 'd')
        // rxvt's Shift+arrows.
        keyMake(key, KEY_MOD_SHIFT, keyFromFinal((char) (seq1 - 'a' + 'A')));
    else
        keyMake(key, 0, '\x1b');
}

/**
 * @brief Adds Alt to `key`, unless it's ESC itself or a key Alt can't
 * modify (mouse reports, UNKNOWN_KEY).
 */
static void addAlt(Utf8Char *key)
{
    unsigned char base;
    const int mods = keySplit(key, &base);

    if (key->length != 1 || base == '\x1b' || IS_MOUSE_KEY(base) || base == UNKNOWN_KEY)
        return;
    keyMake(key, mods | KEY_MOD_ALT, base);
}

/**
 * @fn readUtf8Char
 * @brief get an utf8 char in keyboard input.
 *
 * @note Allocate memory of the character
 *
 * @return utf8 char
 */
Utf8Char* readUtf8Char(void) {
    Utf8Char* new_char = gcalloc(1, sizeof(Utf8Char));
    char seq0;
    char m1;

    s_was_pasted = 0;
    if (s_in_paste)
    {
        readPastedChar(new_char);
        return new_char;
    }
    readKeyBytes(&new_char->character[0], 1);

    if (new_char->character[0]) {
        appTrace("%c", *new_char->character);
    }

    // Escape sequence handling
    if (new_char->character[0] == '\x1b')
    {
        new_char->length = 1;
        if (readKeyBytes(&seq0, 1) != 1)
            return new_char; // lone ESC, nothing followed in time

        if (seq0 == '[' || seq0 == 'O')
        {
            readEscapeSequence(new_char, seq0);
            if (s_paste_started)
            {
                s_paste_started = 0;
                s_in_paste = 1;
                if (pasteEndFollows())
                    s_in_paste = 0; // an empty paste stays no key
                else
                    readPastedChar(new_char);
            }
        }
        else if (seq0 == '\x1b')
        {
            // ESC ESC [ C  /  ESC ESC O C — a whole sequence behind a
            // Meta prefix, the form a terminal in "Option as Meta key"
            // mode uses for Option+arrow.
            if (readKeyBytes(&m1, 1) == 1 && (m1 == '[' || m1 == 'O'))
            {
                readEscapeSequence(new_char, m1);
                addAlt(new_char);
            }
        }
        else if ((unsigned char) seq0 >= 0x80)
        {
            // ESC + a non-ASCII character: Option+é and the like have no
            // name, so it's typed, as before Alt was decoded.
            new_char->character[0] = (unsigned char) seq0;
            new_char->length = (unsigned char) seq0 < 0xC0 ? 1 : (unsigned char) seq0 < 0xE0 ? 2 :
                               (unsigned char) seq0 < 0xF0 ? 3 : 4;
            if (new_char->length > 1)
                readKeyBytes(&new_char->character[1], new_char->length - 1);
        }
        else
        {
            // Anything else following ESC directly is a terminal's usual
            // way of sending an Alt/Option-modified key: ESC x is ALT-x,
            // ESC CTRL-a CTRL-ALT-a, ESC DEL ALT-BACKSPACE. If it isn't
            // bound, the key without Alt is tried (keyFallback()): on
            // layouts such as French AZERTY, "{" needs Option, and with
            // "Option as Meta" it arrives as ESC {.
            new_char->character[0] = (unsigned char) seq0;
            addAlt(new_char);
        }
        return new_char;
    }

    // Calculating the length of the character (unchanged, for real UTF-8 input)
    if (new_char->character[0] < 0x80)
        new_char->length = 1;
    else if (new_char->character[0] < 0xE0)
        new_char->length = 2;
    else if (new_char->character[0] < 0xF0)
        new_char->length = 3;
    else
        new_char->length = 4;

    if (new_char->length > 1)
        readKeyBytes(&new_char->character[1], new_char->length - 1);

    return new_char;
}
