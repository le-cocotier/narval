/**
 * @file gui_sdl.c
 * @brief narval-gui's window: a ScreenDriver (terminal.h) on SDL3.
 * @details The editor doesn't know it is in a window. editorRefreshScreen()
 * writes its frames as it would to a terminal; they go through the
 * terminal panes' ANSI parser (ansi_parser.c) into G.screen, a TermScreen
 * whose rows are the window's grid, and the grid is drawn when the run
 * loop next waits. Keys and mouse clicks go the other way, as the bytes a
 * terminal sends (keyEscapeSequence(), SGR mouse reports), into a queue
 * the editor's key reader (key_reader.c) reads through read_keys(). So every
 * command, key binding, prompt and theme is the terminal narval's.
 *
 * Text is drawn with SDL3_ttf, one texture per glyph and style, tinted to
 * each cell's colour; HiDPI screens get the font at their pixel scale.
 */

#include "gui/gui.h"
#include "gui/gui_draw.h"
#include "gui/gui_font.h"

#include "term/ansi_parser.h"
#include "buffer/buffer.h"
#include "builtins/builtins.h"
#include "core/data.h"
#include "base/debug_log.h"
#include "base/define.h"
#include "core/editor_op.h"
#include "core/input.h"
#include "base/galloc.h"
#include "lisp/lisp.h"
#include "os/os.h"
#include "ui/split_screen.h"
#include "base/subprocess.h"
#include "core/terminal.h"
#include "base/utf8.h"
#include "base/utils.h"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern EditorConfig E;

#define GUI_DEFAULT_FONT_SIZE 14
#define GUI_START_COLS 110
#define GUI_START_ROWS 34
#define GUI_PADDING 10         // logical pixels around the grid
#define GUI_LINE_SPACING 1.15f // the cell's height: the font's line, and a little air
#define GUI_MIN_FRAME_MS 12    // while keys are queued (a paste), at most ~80 frames a second
#define GUI_STREAM_SLICE_MS 8  // how often other streams are polled while waiting on the window
#define GUI_FONT_STYLES 4      // regular, bold, italic, bold italic
#define GUI_MAX_FALLBACKS 12   // fonts for the characters the font hasn't got
#define GUI_MAX_DROPPED 64     // files opened at once (dropped, or from Finder's Open With)
#define GUI_CURSOR_GLIDE_MS 70 // the cursor's glide to where it jumped
#define GUI_FRAME_MS 8         // between a glide's frames, at most (vsync paces them)

typedef struct
{
    Uint32 codepoint;  // 0: empty slot
    int style;
    SDL_Texture *texture;  // NULL: the font has nothing to draw for it
    int x;  // where it is drawn, from the top left of the font's line
    int y;
    int w;
    int h;
    int cell;   // drawn to fill the cell (gui_draw.c), not from the font
    int color;  // in its own colours (an emoji), not tinted
} Glyph;

typedef struct
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    TTF_Font *fonts[GUI_FONT_STYLES];
    char *font_path;     // galloc'd: what fonts[] were opened from
    int font_configured; // fonts[] are GUI-FONT's (not the default search's)
    // The system's fonts for what fonts[] haven't got (emoji, Chinese,
    // Japanese, Korean, symbols), as a terminal borrows them: opened at
    // fonts[]'s size when a character is first missing.
    TTF_Font *fallbacks[GUI_MAX_FALLBACKS];
    int fallback_kind[GUI_MAX_FALLBACKS];  // FALLBACK_TEXT, _EMOJI or _ICONS
    int n_fallbacks;
    int fallbacks_tried;
    int icons_noted;     // the log said private-use characters have no font
    float font_size;     // points, as asked (GUI-FONT-SIZE)
    float scale;         // pixels per logical pixel
    int cell_w;          // pixels
    int cell_h;          // the font's line and the spacing above and below it
    int text_y;          // where the font's line starts in the cell
    int text_h;          // the font's line
    int ascent;
    int pad;             // pixels
    int rows;
    int cols;

    // The grid: rows written by ansi_parser.c, which draws on it through
    // `screen` (see screenView()): no buffer of the editor's.
    Row *grid;
    int grid_rows;
    TermParserState grid_state;
    TermScreen screen;
    int dirty;
    Uint64 last_present;

    // Bytes for the key reader, as a terminal would send them.
    char *keys;
    size_t keys_len;
    size_t keys_cap;
    size_t keys_pos;
    // A whole key press was read: the next read with nothing queued says
    // "nothing" at once instead of waiting, so a lone ESC is ESC at once.
    int key_boundary;
    // A key press already sent as a key: the text SDL types for it next
    // (Option+x's "≈") isn't typed too.
    int drop_text;
    float wheel;  // trackpad scrolling, accumulated to whole notches
    int left_down;      // the left button is held: motion is reported (a drag)
    int drag_col, drag_row;  // the cell the last report was for

    Glyph *glyphs;
    int glyph_cap;
    int glyph_count;
    SDL_Texture *round_tex;   // a popup's rounded box (gui_draw.c), tinted
    SDL_Texture *shadow_tex;  // and its shadow

    // The cursor's x, y and width in pixels: where it is drawn, and the
    // glide it is on (from, to, since when).
    float cur_at[3];
    float cur_from[3];
    float cur_to[3];
    Uint64 cur_start;
    int gliding;
    int cur_shown;  // drawn in the last frame: the next move may glide

    long titlebar_rgb;  // the colour the title bar was given, -1 none yet

    // Files dropped on the window or opened with it from the Finder,
    // opened once the run loop is back at its wait (galloc'd paths).
    char *dropped[GUI_MAX_DROPPED];
    int n_dropped;
    char *cwd;  // E.cwd when started from a launcher in "/": the home folder

    int focused;
    int open;
} Gui;

static Gui G;

static void shapesClear(void);

/***********************************************************************************************************************
 *
 *                                                 Keys
 *
 **********************************************************************************************************************/

static int keysQueued(void)
{
    return G.keys_pos < G.keys_len;
}

static void queueBytes(const char *bytes, const size_t n)
{
    char *grown;
    size_t cap;

    if (n == 0)
        return;
    if (G.keys_pos == G.keys_len)
        G.keys_pos = G.keys_len = 0;
    if (G.keys_len + n > G.keys_cap)
    {
        cap = G.keys_cap ? G.keys_cap : 256;
        while (cap < G.keys_len + n)
            cap *= 2;
        grown = grealloc(G.keys, cap);
        if (!grown)
            return;
        G.keys = grown;
        G.keys_cap = cap;
    }
    memcpy(G.keys + G.keys_len, bytes, n);
    G.keys_len += n;
}

/**
 * @brief The narval key code for a key that types nothing (Enter, arrows,
 * F5, ...), or 0 for one that types a character.
 */
static unsigned char specialKey(const unsigned int keycode)
{
    switch (keycode)
    {
    case SDLK_RETURN:
    case SDLK_KP_ENTER:  return '\r';
    case SDLK_TAB:       return '\t';
    case SDLK_BACKSPACE: return BACKSPACE;
    case SDLK_ESCAPE:    return '\x1b';
    case SDLK_DELETE:    return DEL_KEY;
    case SDLK_HOME:      return BEG_LINE;
    case SDLK_END:       return END_LINE;
    case SDLK_PAGEUP:    return PAGE_UP;
    case SDLK_PAGEDOWN:  return PAGE_DOWN;
    case SDLK_UP:        return ARROW_UP;
    case SDLK_DOWN:      return ARROW_DOWN;
    case SDLK_LEFT:      return ARROW_LEFT;
    case SDLK_RIGHT:     return ARROW_RIGHT;
    default:
        break;
    }
    if (keycode >= SDLK_F1 && keycode <= SDLK_F12)
        return (unsigned char) (FUNCTION_KEY + (keycode - SDLK_F1));
    return 0;
}

// Both Option keys are Meta (ALT-x), as the Mac's Terminal.app and iTerm2
// can be set to (guiOpen() turns it on there). Elsewhere only the left Alt
// is, the right one being AltGr.
static int optionIsMeta = 0;

void guiSetOptionIsMeta(const int on)
{
    optionIsMeta = on;
}

// Whether `key` (ALT-x) runs something now: bound under the prefix that is
// pending, or under every one.
static int keyIsBound(const Utf8Char *key)
{
    const char *name = keyToString(key);
    int i;

    for (i = 0; i < E.number_of_keybinds; ++i)
    {
        if (strcmp(name, E.key_binds[i].key_sequence) != 0)
            continue;
        if (E.key_binds[i].prefix_id == starPrefixId() ||
            E.key_binds[i].prefix_id == E.prefix_state)
            return 1;
    }
    return 0;
}

// An Option+key that is no shortcut: nothing is bound to ALT-key, so what
// the key types (Option+( is "{" on a French Mac) is typed. Left to the
// text input, as a key press with no modifier is. A terminal pane takes
// ALT-letter for its shell (readline's M-b, M-f, M-d) whatever is bound.
static int altTypesText(const unsigned int keycode, const unsigned int shifted, int mods)
{
    const struct buffer_t *buf;
    const EditorPane *pane;
    unsigned char base;
    Utf8Char key, fallback;

    if (specialKey(keycode) || (mods & KEY_MOD_CTRL) || keycode <= ' ' || keycode >= 0x7F)
        return 0;
    base = (unsigned char) keycode;
    if (base >= 'A' && base <= 'Z')
        base = (unsigned char) (base | 0x20);
    if (!(base >= 'a' && base <= 'z') && (mods & KEY_MOD_SHIFT))
    {
        if (shifted >= ' ' && shifted < 0x7F)
            base = (unsigned char) shifted;
        mods &= ~KEY_MOD_SHIFT;
    }
    keyMake(&key, mods, base);
    if (!IS_MOD_KEY(&key) || keyIsBound(&key))
        return 0;
    // ALT-f and ALT-b act as ALT-ARROW-RIGHT and LEFT when those are bound.
    if (keyFallback(&key, &fallback) && IS_MOD_KEY(&fallback) && keyIsBound(&fallback))
        return 0;
    pane = splitScreenGetActivePane();
    buf = pane ? bufferFindById(pane->buffer_id) : NULL;
    if (buf && buf->type == TERMINAL_BUFF && base >= 'a' && base <= 'z' && !(mods & KEY_MOD_SHIFT))
        return 0;
    return 1;
}

// The key `keycode` with `mods` is, when it is one and not text the key
// types (SDL's text input does that): a special key, or a character with
// Ctrl, Alt or Super held. Shift+Space, SHIFT-SPACE, is one too.
static int keyOfPress(const unsigned int keycode, const unsigned int shifted, int mods, Utf8Char *key)
{
    unsigned char base = specialKey(keycode);

    if (!base)
    {
        if (keycode == ' ' && mods == KEY_MOD_SHIFT)
        {
            keyMake(key, mods, ' ');
            return 1;
        }
        if (!(mods & (KEY_MOD_CTRL | KEY_MOD_ALT | KEY_MOD_SUPER)) || keycode < ' ' || keycode >= 0x7F)
            return 0;
        base = (unsigned char) keycode;
        if (base >= 'A' && base <= 'Z')
            base = (unsigned char) (base | 0x20);
        // Not a letter: Shift is in the character (Ctrl+Shift+1 is Ctrl+!),
        // except on Space (CTRL-SHIFT-SPACE).
        if (!(base >= 'a' && base <= 'z') && base != ' ' && (mods & KEY_MOD_SHIFT))
        {
            if (shifted >= ' ' && shifted < 0x7F)
                base = (unsigned char) shifted;
            mods &= ~KEY_MOD_SHIFT;
        }
    }
    keyMake(key, mods, base);
    return 1;
}

int guiKeyBytes(const unsigned int keycode, const unsigned int shifted, const int mods, char *out,
                const size_t size)
{
    Utf8Char key;

    if (!keyOfPress(keycode, shifted, mods, &key))
        return 0;
    // A key with modifiers no control byte carries (Alt+[, Ctrl+Alt+i,
    // Shift+Space, Alt+Enter): as xterm's modifyOtherKeys reports it,
    // which says exactly which key it was. ESC + the key, a terminal's
    // way for Alt, reads as something else when the key is "[" or "O"
    // (the start of an escape sequence), ESC, TAB or ENTER. (Super has no
    // modifyOtherKeys bit: keyEscapeSequence() gives it kitty's CSI u.)
    if (IS_MOD_KEY(&key) && key.character[2] < 0x80 && !(key.character[1] & KEY_MOD_SUPER))
        return snprintf(out, size, "\x1b[27;%d;%d~", 1 + key.character[1], key.character[2]);
    return keyEscapeSequence(&key, out, size);
}

/**
 * @brief Pixels per unit of the window's coordinates (mouse positions,
 * window sizes): 2 on a Retina Mac. Not the display's scale, which sizes
 * the font: on a HiDPI Linux or Windows screen the window counts in
 * pixels already (1) while the display's scale is 1.5 or 2.
 */
static float density(void)
{
    const float d = G.window ? SDL_GetWindowPixelDensity(G.window) : 0.0f;
    return d > 0.0f ? d : 1.0f;
}

// The cell (0-based) under a pixel position, kept inside the grid. 0 if
// the grid isn't measured yet.
static int cellAt(const float x, const float y, int *col, int *row)
{
    if (G.cell_w <= 0 || G.cell_h <= 0)
        return 0;
    *col = (int) ((x * density() - (float) G.pad) / (float) G.cell_w);
    *row = (int) ((y * density() - (float) G.pad) / (float) G.cell_h);
    if (*col < 0) *col = 0;
    if (*row < 0) *row = 0;
    if (*col >= G.cols) *col = G.cols - 1;
    if (*row >= G.rows) *row = G.rows - 1;
    return 1;
}

// xterm's SGR mouse report for a press or release (or, with 32 added to
// the button, motion) at a pixel position, with the Shift key as it adds 4.
static void queueMouse(const int button, const float x, const float y, const int press)
{
    char report[48];
    int col;
    int row;
    int n;

    if (!E.constantes.MOUSE || !cellAt(x, y, &col, &row))
        return;
    n = snprintf(report, sizeof(report), "\x1b[<%d;%d;%d%c",
                 button | ((SDL_GetModState() & SDL_KMOD_SHIFT) ? 4 : 0), col + 1, row + 1,
                 press ? 'M' : 'm');
    queueBytes(report, (size_t) n);
    G.drag_col = col;
    G.drag_row = row;
}

// The left button went down or up: a drag follows the pointer while it is
// down, outside the window too.
static void leftButton(const int down, const float x, const float y)
{
    G.left_down = down && E.constantes.MOUSE;
    SDL_CaptureMouse(G.left_down != 0);
    queueMouse(0, x, y, down);
}

// The pointer moved: reported, as a terminal does in mode 1002, only with
// the left button down and once for each cell it enters.
static void pointerMoved(const float x, const float y)
{
    int col;
    int row;

    if (!G.left_down || !E.constantes.MOUSE || !cellAt(x, y, &col, &row))
        return;
    if (col != G.drag_col || row != G.drag_row)
        queueMouse(32, x, y, 1);
}

// Cmd/Super+V: the clipboard typed in, as a terminal pastes.
static void pasteClipboard(void)
{
    char *text = SDL_GetClipboardText();
    char *out;
    size_t i;
    size_t n = 0;

    if (!text)
        return;
    out = galloc(strlen(text) + 1);
    if (out)
    {
        for (i = 0; text[i]; i++)
        {
            if (text[i] == '\r' && text[i + 1] == '\n')
                continue;
            out[n++] = text[i] == '\n' ? '\r' : text[i];
        }
        // Bracketed, so it is inserted as it is.
        queueBytes("\x1b[200~", 6);
        queueBytes(out, n);
        queueBytes("\x1b[201~", 6);
        gfree(out);
    }
    SDL_free(text);
}

// The window's close button: what CTRL-x CTRL-c does (editorQuit()), with
// its warning about unsaved changes. Pressed again, it quits.
static void requestQuit(void)
{
    LispError error = LISP_ERROR_NONE;
    editorQuit(lisp_null(), &error, E.ctx);
}

static void handleKeyDown(const SDL_KeyboardEvent *k)
{
    const unsigned int plain = SDL_GetKeyFromScancode(k->scancode, SDL_KMOD_NONE, true);
    // Shift applied as typing applies it (Shift+1 is "!"): key events
    // otherwise get the unshifted key.
    const unsigned int shifted = SDL_GetKeyFromScancode(k->scancode, SDL_KMOD_SHIFT, false);
    unsigned int keycode = plain;
    char bytes[32];
    int mods = 0;
    int n;

    G.drop_text = 0;
    if (!plain || specialKey(k->key))
        keycode = k->key;
    if (k->mod & SDL_KMOD_SHIFT)
        mods |= KEY_MOD_SHIFT;
    if (k->mod & SDL_KMOD_CTRL)
        mods |= KEY_MOD_CTRL;
    // Left Alt is Meta; right Alt types characters (AltGr). AltGr also
    // holds Ctrl on Windows. On a Mac both Option keys are Meta, and an
    // Option combination nothing is bound to types its character.
    if (k->mod & SDL_KMOD_LALT)
        mods |= KEY_MOD_ALT;
    if (k->mod & SDL_KMOD_RALT)
    {
        if (optionIsMeta)
            mods |= KEY_MOD_ALT;
        else
            mods &= ~KEY_MOD_CTRL;
    }
    // Cmd (macOS) / the Windows key / Super is a modifier like the others:
    // SUPER-x goes to the editor, which does nothing with what isn't
    // bound, and it types nothing. Unbound, a few are the window's own:
    // Cmd+V pastes, Cmd+Q quits, and on a Mac Cmd+W (the menu's Close,
    // whose shortcut os_window_menu_keys_release() takes away) does too.
    if (k->mod & SDL_KMOD_GUI)
    {
        Utf8Char key;
        int bound;

        mods |= KEY_MOD_SUPER;
        bound = keyOfPress(keycode, shifted, mods, &key) && keyIsBound(&key);
        G.drop_text = 1;
        if (!bound && plain == SDLK_V)
            pasteClipboard();
        else if (!bound && (plain == SDLK_Q ||
                            (optionIsMeta && plain == SDLK_W && !(mods & (KEY_MOD_SHIFT | KEY_MOD_CTRL)))))
        {
            // Held down, the repeats would be the "quit anyway".
            if (!k->repeat)
                requestQuit();
        }
        else
        {
            n = guiKeyBytes(keycode, shifted, mods, bytes, sizeof(bytes));
            if (n > 0)
                queueBytes(bytes, (size_t) n);
        }
        return;
    }
    if (optionIsMeta && (mods & KEY_MOD_ALT) && altTypesText(keycode, shifted, mods))
        return;
    n = guiKeyBytes(keycode, shifted, mods, bytes, sizeof(bytes));
    if (n > 0)
    {
        queueBytes(bytes, (size_t) n);
        G.drop_text = 1;
    }
}

static void handleText(const char *text)
{
    if (G.drop_text)
    {
        G.drop_text = 0;
        return;
    }
    queueBytes(text, strlen(text));
}

/***********************************************************************************************************************
 *
 *                                                 Font and grid
 *
 **********************************************************************************************************************/

static void glyphCacheClear(void)
{
    int i;
    shapesClear();
    for (i = 0; i < G.glyph_cap; i++)
        if (G.glyphs[i].texture)
            SDL_DestroyTexture(G.glyphs[i].texture);
    gfree(G.glyphs);
    G.glyphs = NULL;
    G.glyph_cap = 0;
    G.glyph_count = 0;
}

static void fontsClose(void)
{
    int i;
    glyphCacheClear();
    for (i = 0; i < GUI_FONT_STYLES; i++)
    {
        if (G.fonts[i])
            TTF_CloseFont(G.fonts[i]);
        G.fonts[i] = NULL;
    }
    for (i = 0; i < G.n_fallbacks; i++)
        TTF_CloseFont(G.fallbacks[i]);
    G.n_fallbacks = 0;
    G.fallbacks_tried = 0;
}

/**
 * @brief One style's font: its own face when the family has one (`face`,
 * with `extra` drawn on top: a bold italic made from the italic), else
 * the `regular` face with `style` drawn by SDL_ttf.
 */
static TTF_Font *styleOpen(const GuiFace *regular, const GuiFace *face, const int extra, const int style,
                           const float px)
{
    const int own = face && face->path;
    TTF_Font *font = own ? guiOpenFace(face->path, face->index, px)
                         : guiOpenFace(regular->path, regular->index, px);

    if (!font)
        return NULL;
    TTF_SetFontStyle(font, own ? extra : style);
    TTF_SetFontHinting(font, TTF_HINTING_LIGHT_SUBPIXEL);
    return font;
}

/**
 * @brief Opens `path` at G.font_size for the window's pixel scale, in the
 * four styles, and measures the cell. Bold, italic and bold italic are
 * the family's own faces where it has them (gui_font.c: beside it, in its
 * collection, a variable font's instances), else drawn from the regular
 * one. @return 0, -1 if it can't be opened or isn't usable (no "M").
 */
static int fontsOpen(const char *path)
{
    TTF_Font *fonts[GUI_FONT_STYLES] = {NULL, NULL, NULL, NULL};
    GuiFace faces[GUI_FACES];  // regular (if not path's first), bold, italic, bold italic
    GuiFace first = {NULL, 0, 0};
    const GuiFace *regular;
    const float px = G.font_size * G.scale;
    int advance = 0;
    int minx;
    int maxx;
    int miny;
    int maxy;
    int i;

    if (!path || !path[0])
        return -1;
    first.path = (char *) path;
    fonts[0] = styleOpen(&first, NULL, 0, TTF_STYLE_NORMAL, px);
    if (!fonts[0])
        return -1;
    guiFindFaces(path, fonts[0], px, faces);
    regular = faces[0].path ? &faces[0] : &first;
    if (faces[0].path)
    {
        TTF_CloseFont(fonts[0]);
        fonts[0] = styleOpen(regular, NULL, 0, TTF_STYLE_NORMAL, px);
    }
    if (fonts[0] && TTF_GetGlyphMetrics(fonts[0], 'M', &minx, &maxx, &miny, &maxy, &advance) && advance > 0)
    {
        fonts[1] = styleOpen(regular, &faces[1], TTF_STYLE_NORMAL, TTF_STYLE_BOLD, px);
        fonts[2] = styleOpen(regular, &faces[2], TTF_STYLE_NORMAL, TTF_STYLE_ITALIC, px);
        // Bold italic: its own face, else the italic made bold (an
        // italic's design matters more than a bold's), else the bold
        // slanted.
        fonts[3] = styleOpen(regular, faces[3].path ? &faces[3] : faces[2].path ? &faces[2] : &faces[1],
                             faces[3].path ? TTF_STYLE_NORMAL : faces[2].path ? TTF_STYLE_BOLD : TTF_STYLE_ITALIC,
                             TTF_STYLE_BOLD | TTF_STYLE_ITALIC, px);
        logInfo("narval-gui font: %s %s; bold %s, italic %s, bold italic %s",
                TTF_GetFontFamilyName(fonts[0]), TTF_GetFontStyleName(fonts[0]),
                faces[1].path ? faces[1].path : "drawn", faces[2].path ? faces[2].path : "drawn",
                faces[3].path ? faces[3].path : faces[2].path ? "the italic, drawn bold" : "drawn");
    }
    guiFacesFree(faces);
    for (i = 0; i < GUI_FONT_STYLES && fonts[i]; i++)
        ;
    if (i < GUI_FONT_STYLES)
    {
        for (i = 0; i < GUI_FONT_STYLES; i++)
            if (fonts[i])
                TTF_CloseFont(fonts[i]);
        return -1;
    }
    fontsClose();
    memcpy(G.fonts, fonts, sizeof(fonts));
    G.cell_w = advance;
    G.text_h = TTF_GetFontLineSkip(fonts[0]);
    if (G.text_h < TTF_GetFontHeight(fonts[0]))
        G.text_h = TTF_GetFontHeight(fonts[0]);
    G.cell_h = (int) ((float) G.text_h * GUI_LINE_SPACING + 0.5f);
    G.text_y = (G.cell_h - G.text_h) / 2;
    G.ascent = TTF_GetFontAscent(fonts[0]);
    if (G.font_path != path)
    {
        gfree(G.font_path);
        G.font_path = gstrdup(path);
    }
    G.dirty = 1;
    return 0;
}

// `dir`/assets/fonts/DejaVuSansMono.ttf, if `dir` is set.
static int fontsOpenBundled(const char *dir)
{
    char path[OS_PATH_MAX];
    if (!dir)
        return -1;
    snprintf(path, sizeof(path), "%s/assets/fonts/DejaVuSansMono.ttf", dir);
    return fontsOpen(path);
}

/**
 * @brief The first font that opens: `first`, the bundled one (in
 * ~/.narval, then where narval is installed), the system's monospace one.
 */
static int fontsFind(const char *first)
{
    static const char *const system_fonts[] = {
        "/System/Library/Fonts/Menlo.ttc",
        "/System/Library/Fonts/Monaco.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
        "/usr/share/fonts/dejavu-sans-mono-fonts/DejaVuSansMono.ttf",
        "/usr/share/fonts/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
        "/usr/share/fonts/liberation-mono/LiberationMono-Regular.ttf",
        "/usr/share/fonts/noto/NotoSansMono-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
    };
    static const char *const windows_fonts[] = {"consola.ttf", "cour.ttf"};
    const char *windir = getenv("WINDIR");
    char path[OS_PATH_MAX];
    size_t i;

    if (first && fontsOpen(first) == 0)
        return 0;
    if (fontsOpenBundled(utilNarvalDir()) == 0 || fontsOpenBundled(utilDataDir()) == 0)
        return 0;
    for (i = 0; i < sizeof(system_fonts) / sizeof(system_fonts[0]); i++)
        if (fontsOpen(system_fonts[i]) == 0)
            return 0;
    for (i = 0; windir && i < sizeof(windows_fonts) / sizeof(windows_fonts[0]); i++)
    {
        snprintf(path, sizeof(path), "%s/Fonts/%s", windir, windows_fonts[i]);
        if (fontsOpen(path) == 0)
            return 0;
    }
    return -1;
}

// What a fallback font is for: the characters Unicode assigns (symbols,
// CJK), colour emoji, or the private-use icons of Nerd Fonts.
enum { FALLBACK_TEXT, FALLBACK_EMOJI, FALLBACK_ICONS };

/**
 * @brief Whether `codepoint` is in a private-use area: no font is
 * supposed to have it, but Nerd Fonts and Powerline put their icons there
 * (prompts draw them) and other fonts put whatever they like. Not
 * something a system font can be asked for: Windows' CJK and symbol fonts
 * draw unrelated shapes for these.
 */
static int isPrivateUse(const Uint32 codepoint)
{
    return (codepoint >= 0xE000 && codepoint <= 0xF8FF) || (codepoint >= 0xF0000 && codepoint <= 0xFFFFD) ||
           (codepoint >= 0x100000 && codepoint <= 0x10FFFD);
}

// @return 1 if `path` opened and was added.
static int fallbackAdd(const char *path, const int kind)
{
    TTF_Font *font;

    if (G.n_fallbacks >= GUI_MAX_FALLBACKS)
        return 0;
    font = TTF_OpenFont(path, G.font_size * G.scale);
    if (!font)
        return 0;
    TTF_SetFontHinting(font, TTF_HINTING_LIGHT_SUBPIXEL);
    G.fallback_kind[G.n_fallbacks] = kind;
    G.fallbacks[G.n_fallbacks++] = font;
    return 1;
}

// Adds the "Symbols Nerd Font" in `dir` (`dir` and `tail` joined by a
// "/"; skipped when `dir` is NULL), the Mono one first: it keeps its icons
// to a cell. @return 1 if there was one.
static int iconFallbackIn(const char *dir, const char *tail)
{
    static const char *const files[] = {"SymbolsNerdFontMono-Regular.ttf", "SymbolsNerdFont-Regular.ttf"};
    char path[OS_PATH_MAX];
    size_t i;

    if (!dir || !dir[0])
        return 0;
    for (i = 0; i < sizeof(files) / sizeof(files[0]); i++)
    {
        snprintf(path, sizeof(path), "%s%s%s/%s", dir, tail ? "/" : "", tail ? tail : "", files[i]);
        if (fallbackAdd(path, FALLBACK_ICONS))
            return 1;
    }
    return 0;
}

/**
 * @brief Opens a "Symbols Nerd Font" for the private-use characters
 * (Nerd Font and Powerline icons, which prompts and file trees draw), from
 * the first place that has one: beside GUI-FONT, narval's assets/fonts,
 * then where users and systems install fonts.
 */
static void iconFallbackOpen(void)
{
    static const char *const system_dirs[] = {"/Library/Fonts", "/usr/share/fonts/TTF",
                                              "/usr/share/fonts/truetype/nerd-fonts", "/usr/share/fonts/nerd-fonts"};
    const char *local = getenv("LOCALAPPDATA");
    const char *windir = getenv("WINDIR");
    char beside[OS_PATH_MAX];
    char *home = os_home_dir();
    const char *slash = G.font_path ? strrchr(G.font_path, '/') : NULL;
    size_t i;

    if (G.font_path && strrchr(G.font_path, '\\') > slash)
        slash = strrchr(G.font_path, '\\');
    snprintf(beside, sizeof(beside), "%.*s", slash ? (int) (slash - G.font_path) : 0, slash ? G.font_path : "");
    if (iconFallbackIn(beside, NULL) || iconFallbackIn(utilNarvalDir(), "assets/fonts") ||
        iconFallbackIn(utilDataDir(), "assets/fonts") || iconFallbackIn(local, "Microsoft/Windows/Fonts") ||
        iconFallbackIn(windir, "Fonts") || iconFallbackIn(home, "Library/Fonts") ||
        iconFallbackIn(home, ".local/share/fonts") || iconFallbackIn(home, ".fonts"))
    {
        gfree(home);
        return;
    }
    gfree(home);
    for (i = 0; i < sizeof(system_dirs) / sizeof(system_dirs[0]); i++)
        if (iconFallbackIn(system_dirs[i], NULL))
            return;
}

/**
 * @brief Opens the system's fonts that have what monospace fonts lack, in
 * the order they're asked: symbols, then emoji, then Chinese, Japanese
 * and Korean. The ones missing on this system are skipped. A "*" before a
 * name marks a colour emoji font.
 */
static void fallbacksOpen(void)
{
    static const char *const system_fonts[] = {
        // macOS
        "/System/Library/Fonts/Apple Symbols.ttf",
        "*/System/Library/Fonts/Apple Color Emoji.ttc",
        "/System/Library/Fonts/Hiragino Sans GB.ttc",
        "/System/Library/Fonts/\xe3\x83\x92\xe3\x83\xa9\xe3\x82\xae\xe3\x83\x8e\xe8\xa7\x92\xe3\x82\xb4"
        "\xe3\x82\xb7\xe3\x83\x83\xe3\x82\xaf W3.ttc",  // Hiragino Kaku Gothic, Japanese
        "/System/Library/Fonts/AppleSDGothicNeo.ttc",
        "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
        // Linux: DejaVu Sans (symbols), Noto Color Emoji, Noto Sans CJK or
        // WenQuanYi, Droid Sans Fallback; where Debian, Fedora and Arch
        // put them.
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "*/usr/share/fonts/truetype/noto/NotoColorEmoji.ttf",
        "*/usr/share/fonts/noto/NotoColorEmoji.ttf",
        "*/usr/share/fonts/google-noto-emoji/NotoColorEmoji.ttf",
        "*/usr/share/fonts/google-noto-color-emoji-fonts/NotoColorEmoji.ttf",
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
        "/usr/share/fonts/wenquanyi/wqy-zenhei/wqy-zenhei.ttc",
        "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
    };
    // Windows: Segoe UI Symbol and Emoji, Microsoft YaHei, Yu Gothic,
    // Malgun Gothic.
    static const char *const windows_fonts[] = {"seguisym.ttf", "*seguiemj.ttf", "msyh.ttc", "YuGothR.ttc",
                                                "malgun.ttf"};
    const char *windir = getenv("WINDIR");
    char path[OS_PATH_MAX];
    size_t i;

    G.fallbacks_tried = 1;
    iconFallbackOpen();
    for (i = 0; i < sizeof(system_fonts) / sizeof(system_fonts[0]); i++)
        fallbackAdd(system_fonts[i] + (system_fonts[i][0] == '*'),
                    system_fonts[i][0] == '*' ? FALLBACK_EMOJI : FALLBACK_TEXT);
    for (i = 0; windir && i < sizeof(windows_fonts) / sizeof(windows_fonts[0]); i++)
    {
        snprintf(path, sizeof(path), "%s/Fonts/%s", windir, windows_fonts[i] + (windows_fonts[i][0] == '*'));
        fallbackAdd(path, windows_fonts[i][0] == '*' ? FALLBACK_EMOJI : FALLBACK_TEXT);
    }
}

// Whether `codepoint` is shown as an emoji without a selector asking for it
// (Unicode's Emoji_Presentation): the pictographs from U+1F000, and these
// below it. Other symbols there (U+2600 sun, ...) are text.
static int isEmoji(const Uint32 codepoint)
{
    static const Uint32 ranges[][2] = {
        {0x231A, 0x231B}, {0x23E9, 0x23EC}, {0x23F0, 0x23F0}, {0x23F3, 0x23F3}, {0x25FD, 0x25FE},
        {0x2614, 0x2615}, {0x2648, 0x2653}, {0x267F, 0x267F}, {0x2693, 0x2693}, {0x26A1, 0x26A1},
        {0x26AA, 0x26AB}, {0x26BD, 0x26BE}, {0x26C4, 0x26C5}, {0x26CE, 0x26CE}, {0x26D4, 0x26D4},
        {0x26EA, 0x26EA}, {0x26F2, 0x26F3}, {0x26F5, 0x26F5}, {0x26FA, 0x26FA}, {0x26FD, 0x26FD},
        {0x2705, 0x2705}, {0x270A, 0x270B}, {0x2728, 0x2728}, {0x274C, 0x274C}, {0x274E, 0x274E},
        {0x2753, 0x2755}, {0x2757, 0x2757}, {0x2795, 0x2797}, {0x27B0, 0x27B0}, {0x27BF, 0x27BF},
        {0x2B1B, 0x2B1C}, {0x2B50, 0x2B50}, {0x2B55, 0x2B55},
    };
    size_t i;

    if (codepoint >= 0x1F000)
        return 1;
    for (i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++)
        if (codepoint >= ranges[i][0] && codepoint <= ranges[i][1])
            return 1;
    return 0;
}

// The font that draws `codepoint` in `style`: fonts[]'s, else the first
// fallback that has it (an emoji font first for emoji, which symbol fonts
// have in black and white), else fonts[]'s
// anyway (its box for "missing"). A private-use character (an icon) comes
// from a Nerd Font only: the system's symbol and CJK fonts have unrelated
// shapes at those codes.
static TTF_Font *glyphFont(const Uint32 codepoint, const int style)
{
    const int icon = isPrivateUse(codepoint);
    int i;

    if (TTF_FontHasGlyph(G.fonts[style], codepoint))
        return G.fonts[style];
    if (!G.fallbacks_tried)
        fallbacksOpen();
    for (i = 0; i < G.n_fallbacks; i++)
        if (icon && G.fallback_kind[i] == FALLBACK_ICONS && TTF_FontHasGlyph(G.fallbacks[i], codepoint))
            return G.fallbacks[i];
    if (icon)
    {
        if (!G.icons_noted)
            logInfo("narval-gui: no font has the private-use characters (icons of Nerd Font prompts, "
                    "U+%04X ...): install \"Symbols Nerd Font Mono\" or set GUI-FONT to a Nerd Font",
                    (unsigned) codepoint);
        G.icons_noted = 1;
        return G.fonts[style];
    }
    for (i = 0; isEmoji(codepoint) && i < G.n_fallbacks; i++)
        if (G.fallback_kind[i] == FALLBACK_EMOJI && TTF_FontHasGlyph(G.fallbacks[i], codepoint))
            return G.fallbacks[i];
    for (i = 0; i < G.n_fallbacks; i++)
        if (G.fallback_kind[i] != FALLBACK_ICONS && TTF_FontHasGlyph(G.fallbacks[i], codepoint))
            return G.fallbacks[i];
    return G.fonts[style];
}

/**
 * @brief Fits a fallback font's character to the `span` cells it covers:
 * on fonts[]'s baseline when it fits, else shrunk to fit and centred (an
 * emoji font's characters are 128 px bitmaps whatever the size asked).
 * @return The surface to draw, `surface` or its shrunk copy (`surface`
 * is then freed).
 */
static SDL_Surface *glyphFit(SDL_Surface *surface, TTF_Font *font, const int span, Glyph *glyph)
{
    const int box_w = span * G.cell_w;
    const int box_h = G.text_h;
    SDL_Surface *small;
    float k;
    int w;
    int h;

    glyph->color = guiHasColor(surface);
    if (surface->w <= box_w + box_w / 8 && surface->h <= box_h + box_h / 8)
    {
        glyph->y = G.ascent - TTF_GetFontAscent(font);
        return surface;
    }
    k = fminf((float) box_w / (float) surface->w, (float) box_h / (float) surface->h);
    w = (int) ((float) surface->w * k + 0.5f);
    h = (int) ((float) surface->h * k + 0.5f);
    small = guiShrink(surface, w > 0 ? w : 1, h > 0 ? h : 1);
    if (!small)
        return surface;
    SDL_DestroySurface(surface);
    glyph->x = (box_w - small->w) / 2;
    glyph->y = (box_h - small->h) / 2;
    return small;
}

// The grid as the parser sees it: its rows and state, and no owner to tell
// (the editor's buffers have breakpoints and panes to keep in step; the
// window's grid has none).
static TermScreen *screenView(void)
{
    G.screen.rows = &G.grid;
    G.screen.numrows = &G.grid_rows;
    G.screen.state = &G.grid_state;
    return &G.screen;
}

// Rows and columns that fit the window now; the parser wraps and clamps
// to them, as a terminal of that size would.
static void gridMeasure(void)
{
    int w = 0;
    int h = 0;

    if (!G.window || G.cell_w <= 0 || G.cell_h <= 0)
        return;
    SDL_GetWindowSizeInPixels(G.window, &w, &h);
    G.cols = (w - 2 * G.pad) / G.cell_w;
    G.rows = (h - 2 * G.pad) / G.cell_h;
    if (G.cols < 10) G.cols = 10;
    if (G.rows < 4) G.rows = 4;
    G.grid_state.pane_width = G.cols;
    G.grid_state.pane_height = G.rows;
    // Only the screen is ever drawn: a line narval's output scrolls off
    // its top isn't kept.
    G.grid_state.scrollback_max = 1;
}

// The window's scale changed (moved to another screen): same font, its
// size in the new pixels, same number of rows and columns if they fit.
static void scaleChanged(void)
{
    const float scale = SDL_GetWindowDisplayScale(G.window);
    char *path;

    if (scale <= 0.0f || scale == G.scale)
        return;
    G.scale = scale;
    G.pad = (int) (GUI_PADDING * G.scale + 0.5f);
    path = G.font_path ? gstrdup(G.font_path) : NULL;
    if (fontsFind(path) != 0)
        fprintf(stderr, "narval-gui: no font for the new display scale\n");
    gfree(path);
    gridMeasure();
}

/***********************************************************************************************************************
 *
 *                                                 Drawing
 *
 **********************************************************************************************************************/

// xterm's 256 colours: 16 named, a 6x6x6 cube, 24 greys.
static Uint32 paletteColor(const int index)
{
    static const Uint32 named[16] = {
        0x000000, 0xcd3131, 0x0dbc79, 0xe5e510, 0x2472c8, 0xbc3fbc, 0x11a8cd, 0xe5e5e5,
        0x666666, 0xf14c4c, 0x23d18b, 0xf5f543, 0x3b8eea, 0xd670d6, 0x29b8db, 0xffffff,
    };
    static const int levels[6] = {0, 95, 135, 175, 215, 255};
    int grey;

    if (index < 16)
        return named[index];
    if (index < 232)
        return (Uint32) (levels[(index - 16) / 36] << 16 | levels[(index - 16) / 6 % 6] << 8 |
                         levels[(index - 16) % 6]);
    grey = 8 + (index - 232) * 10;
    return (Uint32) (grey << 16 | grey << 8 | grey);
}

// A cell colour (TermCellAttr's encoding), `fallback` for the default.
static Uint32 cellColor(const unsigned int color, const Uint32 fallback)
{
    if (color == 0)
        return fallback;
    if (color & TERM_COLOR_RGB)
        return color & 0xFFFFFF;
    return paletteColor((int) (color - 1) & 0xFF);
}

static Uint32 themeColor(const char *ansi, const Uint32 fallback)
{
    int r;
    int g;
    int b;
    if (!ansi || !strstr(ansi, ";2;"))
        return fallback;
    utilThemeRgb(ansi, &r, &g, &b);
    return (Uint32) ((r & 0xFF) << 16 | (g & 0xFF) << 8 | (b & 0xFF));
}

static Uint32 blend(const Uint32 a, const Uint32 b)
{
    return (((a >> 16 & 0xFF) + (b >> 16 & 0xFF)) / 2) << 16 |
           (((a >> 8 & 0xFF) + (b >> 8 & 0xFF)) / 2) << 8 | ((a & 0xFF) + (b & 0xFF)) / 2;
}

static void setColor(const Uint32 rgb)
{
    SDL_SetRenderDrawColor(G.renderer, (Uint8) (rgb >> 16), (Uint8) (rgb >> 8), (Uint8) rgb, 255);
}

static void fillCells(const int row, const int col, const int width, const Uint32 rgb)
{
    SDL_FRect r;
    r.x = (float) (G.pad + col * G.cell_w);
    r.y = (float) (G.pad + row * G.cell_h);
    r.w = (float) (width * G.cell_w);
    r.h = (float) G.cell_h;
    setColor(rgb);
    SDL_RenderFillRect(G.renderer, &r);
}

static unsigned int glyphHash(const Uint32 codepoint, const int style)
{
    return (codepoint * 2654435761u) ^ (unsigned int) style;
}

static int glyphCacheGrow(void)
{
    Glyph *old = G.glyphs;
    const int old_cap = G.glyph_cap;
    const int cap = old_cap ? old_cap * 2 : 1024;
    Glyph *glyphs = gcalloc((size_t) cap, sizeof(Glyph));
    unsigned int slot;
    int i;

    if (!glyphs)
        return -1;
    for (i = 0; i < old_cap; i++)
    {
        if (!old[i].codepoint)
            continue;
        slot = glyphHash(old[i].codepoint, old[i].style) & (unsigned int) (cap - 1);
        while (glyphs[slot].codepoint)
            slot = (slot + 1) & (unsigned int) (cap - 1);
        glyphs[slot] = old[i];
    }
    gfree(old);
    G.glyphs = glyphs;
    G.glyph_cap = cap;
    return 0;
}

// The texture for a character in a style, over `span` cells, rendered
// white the first time.
static const Glyph *glyphGet(const Uint32 codepoint, const int style, const int span)
{
    static const SDL_Color white = {255, 255, 255, 255};
    unsigned int slot;
    SDL_Surface *surface;
    TTF_Font *font;
    Glyph *glyph;

    if ((G.glyph_count + 1) * 10 > G.glyph_cap * 7 && glyphCacheGrow() != 0)
        return NULL;
    slot = glyphHash(codepoint, style) & (unsigned int) (G.glyph_cap - 1);
    while (G.glyphs[slot].codepoint)
    {
        if (G.glyphs[slot].codepoint == codepoint && G.glyphs[slot].style == style)
            return &G.glyphs[slot];
        slot = (slot + 1) & (unsigned int) (G.glyph_cap - 1);
    }
    glyph = &G.glyphs[slot];
    glyph->codepoint = codepoint;
    glyph->style = style;
    G.glyph_count++;
    glyph->cell = guiIsCellGlyph(codepoint);
    if (glyph->cell)
        surface = guiCellGlyph(codepoint, G.cell_w, G.cell_h);
    else
    {
        font = glyphFont(codepoint, style);
        surface = TTF_RenderGlyph_Blended(font, codepoint, white);
        if (surface && font != G.fonts[style])
            surface = glyphFit(surface, font, span, glyph);
    }
    if (!surface)
        return glyph;
    glyph->texture = SDL_CreateTextureFromSurface(G.renderer, surface);
    glyph->w = surface->w;
    glyph->h = surface->h;
    SDL_DestroySurface(surface);
    if (glyph->texture)
        SDL_SetTextureBlendMode(glyph->texture, SDL_BLENDMODE_BLEND);
    return glyph;
}

static void drawGlyph(const Utf8Char *c, const int row, const int col, const int style,
                      const Uint32 rgb)
{
    const Uint32 codepoint = utf8CharCodepoint(c);
    const Glyph *glyph;
    SDL_FRect dst;

    if (codepoint <= ' ' || codepoint == 0x7F)
        return;
    glyph = glyphGet(codepoint, style, utf8CharWidth(c) > 1 ? 2 : 1);
    if (!glyph || !glyph->texture)
        return;
    dst.x = (float) (G.pad + col * G.cell_w + glyph->x);
    dst.y = (float) (G.pad + row * G.cell_h + (glyph->cell ? 0 : G.text_y + glyph->y));
    dst.w = (float) glyph->w;
    dst.h = (float) glyph->h;
    if (glyph->color)
        SDL_SetTextureColorMod(glyph->texture, 255, 255, 255);
    else
        SDL_SetTextureColorMod(glyph->texture, (Uint8) (rgb >> 16), (Uint8) (rgb >> 8), (Uint8) rgb);
    SDL_RenderTexture(G.renderer, glyph->texture, NULL, &dst);
}

// A cell's colours, its attributes applied: reverse, dim.
static void cellColors(const TermCellAttr *attr, const Uint32 fg0, const Uint32 bg0, Uint32 *fg, Uint32 *bg)
{
    *fg = cellColor(attr->fg, fg0);
    *bg = cellColor(attr->bg, bg0);
    if (attr->reverse)
    {
        *fg ^= *bg;
        *bg ^= *fg;
        *fg ^= *bg;
    }
    if (attr->dim)
        *fg = blend(*fg, *bg);
}

/**
 * @brief Draws the cells of one row from column `from` to `to`:
 * backgrounds, then characters (a wide one over two cells, a combining
 * mark over the cell before it), then underlines. Cells whose background
 * is `base` are left as they are: the clear's, or a popup's own.
 */
static void drawRowPart(const Row *line, const int row, const int from, const int to, const Uint32 fg0,
                        const Uint32 bg0, const Uint32 base)
{
    TermCellAttr attr;
    Uint32 fg;
    Uint32 bg;
    SDL_FRect underline;
    int col = 0;
    int last_col = -1;
    int width;
    int style;
    int i;

    for (i = 0; i < line->size && col < G.cols && col <= to; i++)
    {
        width = utf8CharWidth(&line->characters[i]);
        if (col < from)
        {
            col += width;
            continue;
        }
        attr = line->attrs ? line->attrs[i] : (TermCellAttr) {0};
        cellColors(&attr, fg0, bg0, &fg, &bg);
        style = (attr.bold ? 1 : 0) | (attr.italic ? 2 : 0);
        if (width == 0)
        {
            if (last_col >= 0)
                drawGlyph(&line->characters[i], row, last_col, style, fg);
            continue;
        }
        if (bg != base)
            fillCells(row, col, width, bg);
        drawGlyph(&line->characters[i], row, col, style, fg);
        if (attr.underline)
        {
            underline.x = (float) (G.pad + col * G.cell_w);
            underline.y = (float) (G.pad + row * G.cell_h + G.text_y + G.ascent + 1);
            underline.w = (float) (width * G.cell_w);
            underline.h = G.scale > 1.5f ? 2.0f : 1.0f;
            setColor(fg);
            SDL_RenderFillRect(G.renderer, &underline);
        }
        if (attr.strike)
        {
            underline.x = (float) (G.pad + col * G.cell_w);
            underline.y = (float) (G.pad + row * G.cell_h + G.cell_h / 2);
            underline.w = (float) (width * G.cell_w);
            underline.h = G.scale > 1.5f ? 2.0f : 1.0f;
            setColor(fg);
            SDL_RenderFillRect(G.renderer, &underline);
        }
        last_col = col;
        col += width;
    }
}

// The character at screen column `col` of `line`, its index (-1: past the
// end) and the column it starts at.
static int charAtColumn(const Row *line, const int col, int *start)
{
    int x = 0;
    int width;
    int i;

    for (i = 0; i < line->size; i++)
    {
        width = utf8CharWidth(&line->characters[i]);
        if (width > 0 && col < x + width)
        {
            *start = x;
            return i;
        }
        x += width;
    }
    *start = col;
    return -1;
}

// The screen's row `row` (0: the top one shown), NULL below the last.
static const Row *screenRow(const int row)
{
    const int at = G.grid_state.screen_top_row + row;
    return row >= 0 && row < G.rows && at < G.grid_rows ? &G.grid[at] : NULL;
}

// The character starting at (`row`, `col`), 0 if none does.
static Uint32 codepointAt(const int row, const int col)
{
    const Row *line = screenRow(row);
    int start;
    const int index = line ? charAtColumn(line, col, &start) : -1;
    return index >= 0 && start == col ? utf8CharCodepoint(&line->characters[index]) : 0;
}

// The background of the cell at (`row`, `col`) of the screen.
static Uint32 cellBackground(const int row, const int col, const Uint32 fg0, const Uint32 bg0)
{
    const Row *line = screenRow(row);
    Uint32 fg;
    Uint32 bg;
    int start;
    const int index = line ? charAtColumn(line, col, &start) : -1;

    if (index < 0 || !line->attrs)
        return bg0;
    cellColors(&line->attrs[index], fg0, bg0, &fg, &bg);
    return bg;
}

static void fillPixels(const float x, const float y, const float w, const float h, const Uint32 rgb)
{
    SDL_FRect r;
    if (w <= 0.0f || h <= 0.0f)
        return;
    r.x = x;
    r.y = y;
    r.w = w;
    r.h = h;
    setColor(rgb);
    SDL_RenderFillRect(G.renderer, &r);
}

/**
 * @brief If the cell at (`row`, `col`) holds a line (box drawing), draws
 * one edge of it stretched over `dw` x `dh` pixels at `dx`, `dy`: its
 * pixel row `edge` up or down into the margin above or below (`across`
 * 0), its pixel column `edge` sideways into the one beside it (1).
 */
static void stretchEdge(const int row, const int col, const int across, const int edge, const int dx,
                        const int dy, const int dw, const int dh, const Uint32 fg0, const Uint32 bg0)
{
    const Row *line = screenRow(row);
    const Glyph *glyph;
    TermCellAttr attr = {0};
    Uint32 fg;
    Uint32 bg;
    SDL_FRect src;
    SDL_FRect dst;
    int start;
    const int index = line ? charAtColumn(line, col, &start) : -1;
    Uint32 codepoint;

    if (index < 0 || start != col || dw <= 0 || dh <= 0)
        return;
    codepoint = utf8CharCodepoint(&line->characters[index]);
    if (codepoint < 0x2500 || codepoint > 0x257F)
        return;
    glyph = glyphGet(codepoint, 0, 1);
    if (!glyph || !glyph->texture)
        return;
    if (line->attrs)
        attr = line->attrs[index];
    cellColors(&attr, fg0, bg0, &fg, &bg);
    src.x = across ? (float) edge : 0.0f;
    src.y = across ? 0.0f : (float) edge;
    src.w = across ? 1.0f : (float) G.cell_w;
    src.h = across ? (float) G.cell_h : 1.0f;
    dst.x = (float) dx;
    dst.y = (float) dy;
    dst.w = (float) dw;
    dst.h = (float) dh;
    SDL_SetTextureColorMod(glyph->texture, (Uint8) (fg >> 16), (Uint8) (fg >> 8), (Uint8) fg);
    SDL_RenderTexture(G.renderer, glyph->texture, &src, &dst);
}

/**
 * @brief The margin around the grid takes the colour of the cells beside
 * it: a highlighted line, the status bar, a terminal pane run to the
 * window's left, right and bottom edges instead of stopping short of them.
 * The top margin stays the background, under the first row whatever it is.
 */
static void fillMargins(const Uint32 fg0, const Uint32 bg0)
{
    const int grid_r = G.pad + G.cols * G.cell_w;  // where the grid ends
    const int grid_b = G.pad + G.rows * G.cell_h;
    int w = 0;
    int h = 0;
    int row;
    int col;
    int y;
    int x;
    int cw;
    int c;

    SDL_GetWindowSizeInPixels(G.window, &w, &h);
    for (row = 0; row < G.rows; row++)
    {
        y = G.pad + row * G.cell_h;
        fillPixels(0.0f, (float) y, (float) G.pad, (float) G.cell_h, cellBackground(row, 0, fg0, bg0));
        fillPixels((float) grid_r, (float) y, (float) (w - grid_r), (float) G.cell_h,
                   cellBackground(row, G.cols - 1, fg0, bg0));
    }
    for (col = -1; col <= G.cols; col++)
    {
        x = col < 0 ? 0 : G.pad + col * G.cell_w;
        cw = col < 0 ? G.pad : col == G.cols ? w - grid_r : G.cell_w;
        c = col < 0 ? 0 : col == G.cols ? G.cols - 1 : col;
        fillPixels((float) x, (float) grid_b, (float) cw, (float) (h - grid_b),
                   cellBackground(G.rows - 1, c, fg0, bg0));
    }
    // Lines that reach the grid's edge go on to the window's: a pane
    // divider runs from the top of the window, a rule across it from side
    // to side. The edge row of pixels of the line's cell, stretched.
    for (col = 0; col < G.cols; col++)
    {
        x = G.pad + col * G.cell_w;
        stretchEdge(0, col, 0, 0, x, 0, G.cell_w, G.pad, fg0, bg0);
        stretchEdge(G.rows - 1, col, 0, G.cell_h - 1, x, grid_b, G.cell_w, h - grid_b, fg0, bg0);
    }
    for (row = 0; row < G.rows; row++)
    {
        y = G.pad + row * G.cell_h;
        stretchEdge(row, 0, 1, 0, 0, y, G.pad, G.cell_h, fg0, bg0);
        stretchEdge(row, G.cols - 1, 1, G.cell_w - 1, grid_r, y, w - grid_r, G.cell_h, fg0, bg0);
    }
}

/***********************************************************************************************************************
 *
 *                                                 Popups
 *
 **********************************************************************************************************************/

static SDL_Texture *textureFrom(SDL_Surface *surface)
{
    SDL_Texture *texture = surface ? SDL_CreateTextureFromSurface(G.renderer, surface) : NULL;
    if (surface)
        SDL_DestroySurface(surface);
    if (texture)
        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    return texture;
}

static void shapesClear(void)
{
    if (G.round_tex)
        SDL_DestroyTexture(G.round_tex);
    if (G.shadow_tex)
        SDL_DestroyTexture(G.shadow_tex);
    G.round_tex = NULL;
    G.shadow_tex = NULL;
}

// Whether `c` can be on a box's left (or, `right`, right) side.
static int boxSide(const Uint32 c, const int right)
{
    return c == 0x2502 || c == (right ? 0x2524u : 0x251Cu);
}

/**
 * @brief A popup's box (popup_ui.c's ╭─╮ │ │ ╰─╯) whose top left corner is
 * at (`row`, `col`): its far corner in `row2`, `col2`. @return 0 if there
 * is no whole box there.
 */
static int findBox(const int row, const int col, int *row2, int *col2)
{
    int r;
    int c = col + 1;

    while (codepointAt(row, c) == 0x2500)
        c++;
    if (c == col + 1 || codepointAt(row, c) != 0x256E)
        return 0;
    for (r = row + 1; r < G.rows; r++)
    {
        if (codepointAt(r, col) == 0x2570)
            break;
        if (!boxSide(codepointAt(r, col), 0) || !boxSide(codepointAt(r, c), 1))
            return 0;
    }
    if (r >= G.rows || r == row + 1 || codepointAt(r, c) != 0x256F)
        return 0;
    *row2 = r;
    *col2 = c;
    return 1;
}

/**
 * @brief Lifts a popup off the screen: a soft shadow around its box, the
 * box's background with rounded corners on it, and its cells drawn again
 * over both.
 */
static void floatBox(const int row, const int col, const int row2, const int col2, const Uint32 fg0,
                     const Uint32 bg0)
{
    const Uint32 box_bg = cellBackground(row, col, fg0, bg0);
    const int dark = ((box_bg >> 16 & 0xFF) * 299 + (box_bg >> 8 & 0xFF) * 587 + (box_bg & 0xFF) * 114) / 1000 < 128;
    const int blur = (int) (18.0f * G.scale + 0.5f);
    float lx;
    float ly;
    float t;
    float radius;
    int edge;
    SDL_FRect box;
    SDL_FRect dst;
    int r;

    guiCellLines(G.cell_w, G.cell_h, &lx, &ly, &t, &radius);
    edge = (int) (radius + t / 2.0f + 0.5f);
    box.x = (float) (G.pad + col * G.cell_w) + lx - t / 2.0f;
    box.y = (float) (G.pad + row * G.cell_h) + ly - t / 2.0f;
    box.w = (float) ((col2 - col) * G.cell_w) + t;
    box.h = (float) ((row2 - row) * G.cell_h) + t;
    if (!G.round_tex)
        G.round_tex = textureFrom(guiRoundedRect(edge));
    if (!G.shadow_tex)
        G.shadow_tex = textureFrom(guiShadow(edge, blur));
    if (G.shadow_tex)
    {
        dst.x = box.x - (float) blur;
        dst.y = box.y - (float) blur + (float) blur / 3.0f;
        dst.w = box.w + 2.0f * (float) blur;
        dst.h = box.h + 2.0f * (float) blur;
        SDL_SetTextureColorMod(G.shadow_tex, 0, 0, 0);
        SDL_SetTextureAlphaMod(G.shadow_tex, dark ? 150 : 70);
        SDL_RenderTexture9Grid(G.renderer, G.shadow_tex, NULL, (float) (edge + blur), (float) (edge + blur),
                               (float) (edge + blur), (float) (edge + blur), 1.0f, &dst);
    }
    if (G.round_tex)
    {
        SDL_SetTextureColorMod(G.round_tex, (Uint8) (box_bg >> 16), (Uint8) (box_bg >> 8), (Uint8) box_bg);
        SDL_RenderTexture9Grid(G.renderer, G.round_tex, NULL, (float) edge, (float) edge, (float) edge,
                               (float) edge, 1.0f, &box);
    }
    else
        fillPixels(box.x, box.y, box.w, box.h, box_bg);
    for (r = row; r <= row2; r++)
        drawRowPart(screenRow(r), r, col, col2, fg0, bg0, box_bg);
}

// Every popup box on the screen, floated (floatBox()).
static void floatBoxes(const Uint32 fg0, const Uint32 bg0)
{
    const Row *line;
    int boxes = 0;
    int row;
    int col;
    int row2;
    int col2;
    int i;

    for (row = 0; row < G.rows - 2 && boxes < 8; row++)
    {
        line = screenRow(row);
        for (i = 0, col = 0; line && i < line->size && boxes < 8; i++)
        {
            if (utf8CharCodepoint(&line->characters[i]) == 0x256D && findBox(row, col, &row2, &col2))
            {
                floatBox(row, col, row2, col2, fg0, bg0);
                boxes++;
            }
            col += utf8CharWidth(&line->characters[i]);
        }
    }
}

/***********************************************************************************************************************
 *
 *                                                 The cursor
 *
 **********************************************************************************************************************/

/**
 * @brief Where the cursor is drawn: on its cell, or on the way there. A
 * jump (another line, a word away, another pane) glides over
 * GUI_CURSOR_GLIDE_MS; typing, which moves it one column, doesn't.
 */
static void cursorPlace(const float x, const float y, const float w)
{
    const Uint64 now = SDL_GetTicks();
    const int typed = y == G.cur_to[1] && fabsf(x - G.cur_to[0]) <= (float) G.cell_w + 0.5f;
    float p;
    float e;

    if (x != G.cur_to[0] || y != G.cur_to[1] || w != G.cur_to[2])
    {
        G.cur_from[0] = G.cur_at[0];
        G.cur_from[1] = G.cur_at[1];
        G.cur_from[2] = G.cur_at[2];
        G.cur_to[0] = x;
        G.cur_to[1] = y;
        G.cur_to[2] = w;
        G.cur_start = now;
        G.gliding = G.cur_shown && !typed && !keysQueued();
    }
    G.cur_shown = 1;
    if (!G.gliding)
    {
        G.cur_at[0] = x;
        G.cur_at[1] = y;
        G.cur_at[2] = w;
        return;
    }
    p = (float) (now - G.cur_start) / (float) GUI_CURSOR_GLIDE_MS;
    if (p >= 1.0f)
    {
        p = 1.0f;
        G.gliding = 0;
    }
    e = 1.0f - (1.0f - p) * (1.0f - p) * (1.0f - p);  // ease out
    G.cur_at[0] = G.cur_from[0] + (x - G.cur_from[0]) * e;
    G.cur_at[1] = G.cur_from[1] + (y - G.cur_from[1]) * e;
    G.cur_at[2] = G.cur_from[2] + (w - G.cur_from[2]) * e;
}

// The cursor: a block in the text's colour, the character in the cell's
// colour over it; an outline while the window isn't focused.
static void drawCursor(const Uint32 fg0, const Uint32 bg0)
{
    const TermParserState *ts = &G.grid_state;
    const int row = ts->cursor_y - ts->screen_top_row;
    const Row *line = screenRow(row);
    TermCellAttr attr = {0};
    Uint32 fg;
    Uint32 bg;
    SDL_FRect box;
    int index = -1;
    int start = ts->cursor_x;
    int width = 1;

    if (ts->cursor_hidden || row < 0 || row >= G.rows || ts->cursor_x >= G.cols)
    {
        G.cur_shown = 0;
        G.gliding = 0;
        return;
    }
    if (line)
        index = charAtColumn(line, ts->cursor_x, &start);
    if (index >= 0)
    {
        width = utf8CharWidth(&line->characters[index]);
        if (line->attrs)
            attr = line->attrs[index];
    }
    cellColors(&attr, fg0, bg0, &fg, &bg);
    cursorPlace((float) (G.pad + start * G.cell_w), (float) (G.pad + row * G.cell_h),
                (float) (width * G.cell_w));
    box.x = G.cur_at[0];
    box.y = G.cur_at[1] + (float) G.text_y;
    box.w = G.cur_at[2];
    box.h = (float) G.text_h;
    setColor(fg);
    if (!G.focused)
    {
        SDL_RenderRect(G.renderer, &box);
        return;
    }
    SDL_RenderFillRect(G.renderer, &box);
    if (index >= 0 && !G.gliding)
        drawGlyph(&line->characters[index], row, start, (attr.bold ? 1 : 0) | (attr.italic ? 2 : 0), bg);
}

// The title bar in the theme's background (macOS, Windows; os_window.c),
// once more each time the theme changes it.
static void titlebarFollowTheme(const Uint32 bg0)
{
    SDL_PropertiesID props;
    void *native;

    if (G.titlebar_rgb == (long) bg0)
        return;
    G.titlebar_rgb = (long) bg0;
    props = SDL_GetWindowProperties(G.window);
    native = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
    if (!native)
        native = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    if (native)
        os_window_titlebar(native, bg0);
}

// Draws the grid into the renderer's back buffer (present() shows it).
static void render(void)
{
    const Uint32 fg0 = themeColor(E.theme.COLOR_DEFAULT, 0xabb2bf);
    const Uint32 bg0 = themeColor(E.theme.BACKGROUND_COLOR, 0x282c34);
    const Row *line;
    int row;

    if (!G.open)
        return;
    setColor(bg0);
    SDL_RenderClear(G.renderer);
    for (row = 0; row < G.rows; row++)
        if ((line = screenRow(row)) != NULL)
            drawRowPart(line, row, 0, G.cols - 1, fg0, bg0, bg0);
    fillMargins(fg0, bg0);
    floatBoxes(fg0, bg0);
    drawCursor(fg0, bg0);
    titlebarFollowTheme(bg0);
}

static void present(void)
{
    if (!G.open)
        return;
    render();
    SDL_RenderPresent(G.renderer);
    G.dirty = G.gliding;  // the next frame of the glide
    G.last_present = SDL_GetTicks();
}

/***********************************************************************************************************************
 *
 *                                                 Events
 *
 **********************************************************************************************************************/

static void handleEvent(const SDL_Event *ev)
{
    switch (ev->type)
    {
    case SDL_EVENT_QUIT:
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        requestQuit();
        break;
    case SDL_EVENT_KEY_DOWN:
        handleKeyDown(&ev->key);
        break;
    case SDL_EVENT_KEY_UP:
        G.drop_text = 0;  // the key's text, if any, came before
        break;
    case SDL_EVENT_TEXT_INPUT:
        handleText(ev->text.text);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (ev->button.button == SDL_BUTTON_LEFT)
            leftButton(ev->type == SDL_EVENT_MOUSE_BUTTON_DOWN, ev->button.x, ev->button.y);
        else if (ev->button.button >= SDL_BUTTON_LEFT && ev->button.button <= SDL_BUTTON_RIGHT)
            queueMouse(ev->button.button - SDL_BUTTON_LEFT, ev->button.x, ev->button.y,
                       ev->type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        pointerMoved(ev->motion.x, ev->motion.y);
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        // As the system is set to scroll: SDL's y already has macOS's
        // natural scrolling applied (FLIPPED only says so), as a
        // terminal's wheel reports do.
        G.wheel += ev->wheel.y;
        while (G.wheel >= 1.0f || G.wheel <= -1.0f)
        {
            queueMouse(G.wheel > 0 ? 64 : 65, ev->wheel.mouse_x, ev->wheel.mouse_y, 1);
            G.wheel += G.wheel > 0 ? -1.0f : 1.0f;
        }
        break;
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
        scaleChanged();
        break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        gridMeasure();
        G.dirty = 1;
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        G.focused = ev->type == SDL_EVENT_WINDOW_FOCUS_GAINED;
        G.dirty = 1;
        break;
    case SDL_EVENT_WINDOW_EXPOSED:
        G.dirty = 1;
        break;
    case SDL_EVENT_DROP_FILE:
        if (ev->drop.data && G.n_dropped < GUI_MAX_DROPPED)
            G.dropped[G.n_dropped++] = gstrdup(ev->drop.data);
        break;
    default:
        break;
    }
}

static void pumpEvents(void)
{
    SDL_Event ev;
    while (G.open && SDL_PollEvent(&ev))
        handleEvent(&ev);
}

// Draws what changed, but not every frame of a paste being typed in.
static void presentIfDirty(void)
{
    if (G.dirty && (!keysQueued() || SDL_GetTicks() - G.last_present >= GUI_MIN_FRAME_MS))
        present();
}

/***********************************************************************************************************************
 *
 *                                                 The ScreenDriver
 *
 **********************************************************************************************************************/

static void guiWrite(const void *buf, const size_t n)
{
    if (!G.open || n == 0)
        return;
    ansiParserFeed(screenView(), (const unsigned char *) buf, n);
    G.dirty = 1;
}

static long guiReadKeys(void *buf, const size_t n, const int timeout_ms)
{
    const Uint64 deadline = SDL_GetTicks() + (Uint64) (timeout_ms > 0 ? timeout_ms : 0);
    size_t take;
    Sint64 left;

    for (;;)
    {
        if (!G.open)
            return 0;
        pumpEvents();
        if (keysQueued())
        {
            take = G.keys_len - G.keys_pos;
            if (take > n)
                take = n;
            memcpy(buf, G.keys + G.keys_pos, take);
            G.keys_pos += take;
            G.key_boundary = !keysQueued();
            return (long) take;
        }
        // The rest of a key press is always queued with it: nothing more
        // is coming for this one.
        if (G.key_boundary)
        {
            G.key_boundary = 0;
            return 0;
        }
        presentIfDirty();
        left = timeout_ms < 0 ? -1 : (Sint64) (deadline - SDL_GetTicks());
        if (timeout_ms >= 0 && (left <= 0 || SDL_GetTicks() >= deadline))
            return 0;
        if (G.gliding && (left < 0 || left > GUI_FRAME_MS))
            left = GUI_FRAME_MS;
        SDL_WaitEventTimeout(NULL, (Sint32) left);
    }
}

static int guiSize(int *rows, int *cols)
{
    *rows = G.rows;
    *cols = G.cols;
    return 0;
}

/**
 * @brief The run loop's wait. The keys are the window's events; the other
 * streams (terminal panes, language servers) are polled between them,
 * every few milliseconds while there are any.
 */
// Opens the files dropped since the last call, each in the active pane as
// editor-open-file does; the last one is left showing.
static void openDropped(void)
{
    Utf8Char *path;
    int i;

    for (i = 0; i < G.n_dropped; i++)
    {
        path = stringToUtf8((unsigned char *) G.dropped[i]);
        if (path)
            splitScreenGetActivePane()->buffer_id = bufferCreate(path, READ_AND_WRITE, FILE_BUFF);
        gfree(path);
        gfree(G.dropped[i]);
        G.dropped[i] = NULL;
    }
    G.n_dropped = 0;
}

static int guiWait(OsStream *const *streams, const int n, const int timeout_ms, int *ready)
{
    const Uint64 deadline = SDL_GetTicks() + (Uint64) (timeout_ms > 0 ? timeout_ms : 0);
    Sint64 left;
    int count;
    int i;

    for (;;)
    {
        for (i = 0; i < n; i++)
            ready[i] = 0;
        pumpEvents();
        if (!G.open)
            return 0;
        // Here no prompt or Lisp code is running: a buffer can be opened.
        if (G.n_dropped)
        {
            openDropped();
            return 0;  // the run loop redraws
        }
        G.key_boundary = 0;
        count = n > 1 ? os_wait(streams + 1, n - 1, 0, ready + 1) : 0;
        if (count < 0)
            count = 0;
        if (keysQueued())
        {
            ready[0] = 1;
            count++;
        }
        presentIfDirty();
        if (count > 0 || E.exit_requested)
            return count;
        left = (Sint64) (deadline - SDL_GetTicks());
        if (SDL_GetTicks() >= deadline)
            return 0;
        if (n > 1 && left > GUI_STREAM_SLICE_MS)
            left = GUI_STREAM_SLICE_MS;
        if (G.gliding && left > GUI_FRAME_MS)
            left = GUI_FRAME_MS;
        SDL_WaitEventTimeout(NULL, (Sint32) left);
    }
}

static void freeScreenRows(void)
{
    int i;
    ansiParserRelease(screenView());
    for (i = 0; i < G.grid_rows; i++)
    {
        gfree(G.grid[i].characters);
        gfree(G.grid[i].attrs);
    }
    gfree(G.grid);
    G.grid = NULL;
    G.grid_rows = 0;
}

// terminalRestore(): the window closes, and everything it held is freed.
static void guiClose(void)
{
    int i;

    if (!G.open && !G.window)
        return;
    G.open = 0;
    for (i = 0; i < G.n_dropped; i++)
        gfree(G.dropped[i]);
    G.n_dropped = 0;
    if (E.cwd == G.cwd)
        E.cwd = NULL;
    gfree(G.cwd);
    G.cwd = NULL;
    fontsClose();
    gfree(G.font_path);
    G.font_path = NULL;
    if (G.window)
        SDL_StopTextInput(G.window);
    if (G.renderer)
        SDL_DestroyRenderer(G.renderer);
    if (G.window)
        SDL_DestroyWindow(G.window);
    G.renderer = NULL;
    G.window = NULL;
    TTF_Quit();
    SDL_Quit();
    freeScreenRows();
    gfree(G.keys);
    G.keys = NULL;
    G.keys_len = G.keys_cap = G.keys_pos = 0;
}

// Whether the app already shows an icon of its own, drawn at every size:
// narval-gui.exe carries one (windows/narval-gui.rc), and so does
// Narval.app (narval.icns). Setting the window's icon on macOS replaces
// the Dock's, so a bitmap there would blur the app's sharp one.
static int appHasIcon(void)
{
    const char *platform = SDL_GetPlatform();
    const char *base;

    if (strcmp(platform, "Windows") == 0)
        return 1;
    if (strcmp(platform, "macOS") != 0)
        return 0;
    base = SDL_GetBasePath();  // Narval.app/Contents/Resources/ in the app
    return base && strstr(base, ".app/Contents/") != NULL;
}

// The window's icon where the app has none (appHasIcon): the taskbar's on
// Linux, the Dock's for a narval-gui started outside Narval.app.
// assets/icons/narval.bmp in ~/.narval, else where narval is installed.
static void setWindowIcon(void)
{
    const char *dirs[2];
    char path[OS_PATH_MAX];
    SDL_Surface *icon = NULL;
    int i;

    if (appHasIcon())
        return;
    dirs[0] = utilNarvalDir();
    dirs[1] = utilDataDir();
    for (i = 0; i < 2 && !icon; i++)
    {
        if (!dirs[i])
            continue;
        snprintf(path, sizeof(path), "%s/assets/icons/narval.bmp", dirs[i]);
        icon = SDL_LoadBMP(path);
    }
    if (!icon)
        return;
    SDL_SetWindowIcon(G.window, icon);
    SDL_DestroySurface(icon);
}

/**
 * @brief Started from the Dock, Spotlight or the Finder, a macOS app gets
 * launchd's PATH (/usr/bin:/bin:/usr/sbin:/sbin): no Homebrew, so no
 * language servers, git or compilers from it. This takes the PATH your
 * login shell sets up instead, as a terminal would have given it. Not
 * when started from a terminal (TERM is set): that PATH is already right.
 */
static void importLoginShellPath(void)
{
    static const char begin[] = "__NARVAL_PATH__";
    static const char end[] = "__NARVAL_END__";
    const char *shell = getenv("SHELL");
    char *argv[5];
    char *out;
    char *from;
    char *to;
    int status = 0;

    if (strcmp(SDL_GetPlatform(), "macOS") != 0 || getenv("TERM"))
        return;
    argv[0] = (char *) (shell && shell[0] ? shell : "/bin/zsh");
    argv[1] = "-ilc";  // login and interactive: .zprofile and .zshrc
    argv[2] = "printf '__NARVAL_PATH__%s__NARVAL_END__' \"$PATH\"";
    argv[3] = NULL;
    out = runArgvCaptureQuiet(argv, 5000, 64 * 1024, &status);
    from = out ? strstr(out, begin) : NULL;
    to = from ? strstr(from, end) : NULL;
    if (to && to > from + sizeof(begin) - 1)
    {
        *to = '\0';
        SDL_setenv_unsafe("PATH", from + sizeof(begin) - 1, 1);
    }
    gfree(out);
}

// Started from a launcher, the working directory is "/": the open-file
// prompt and new terminal panes start in the home folder instead.
static void startInHome(void)
{
    char *cwd = os_getcwd();

    if (cwd && strcmp(cwd, "/") == 0 && !E.cwd)
    {
        G.cwd = os_home_dir();
        E.cwd = G.cwd;
    }
    gfree(cwd);
}

static const ScreenDriver s_gui_driver = {guiWrite, guiReadKeys, guiSize, guiWait, guiClose, 1};

// SDL's allocator, routed through galloc so the memory inspector and the
// exit report see what SDL and SDL_ttf hold (window, renderer, fonts, glyph
// surfaces), grouped under one "SDL" site. galloc is a macro that records
// the caller, hence the _impl calls with a fixed site. gutils' lock covers
// SDL's own threads. Anything SDL allocated before the switch (SDL_main's
// argument handling on some platforms) is not tracked, and gfree/grealloc
// hand such pointers to the C library's free/realloc, which allocated them.
static void *SDLCALL sdlMalloc(size_t size)
{
    return galloc_impl(size, "SDL", 0, "SDL_malloc");
}

static void *SDLCALL sdlCalloc(size_t num, size_t size)
{
    return gcalloc_impl(num, size, "SDL", 0, "SDL_calloc");
}

static void *SDLCALL sdlRealloc(void *mem, size_t size)
{
    return grealloc_impl(mem, size, "SDL", 0, "SDL_realloc");
}

static void SDLCALL sdlFree(void *mem)
{
    gfree(mem);
}

int guiOpen(const char *font_path)
{
    memset(&G, 0, sizeof(G));
    optionIsMeta = strcmp(SDL_GetPlatform(), "macOS") == 0;
    G.font_size = GUI_DEFAULT_FONT_SIZE;
    // Before anything else allocates through SDL. Fails only on NULL hooks.
    SDL_SetMemoryFunctions(sdlMalloc, sdlCalloc, sdlRealloc, sdlFree);
    SDL_SetAppMetadata("narval", NARVAL_VERSION, "dev.narval.editor");
    // Closing the window would also send SDL_EVENT_QUIT: two requests to
    // quit, and the second one is the "quit anyway" of unsaved changes.
    SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
    if (!SDL_Init(SDL_INIT_VIDEO))
    {
        fprintf(stderr, "narval-gui: can't open a window: %s\n", SDL_GetError());
        return -1;
    }
    if (!TTF_Init())
    {
        fprintf(stderr, "narval-gui: can't load fonts: %s\n", SDL_GetError());
        SDL_Quit();
        return -1;
    }
    G.window = SDL_CreateWindow("narval", 960, 640,
                                SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                    SDL_WINDOW_HIDDEN);
    G.renderer = G.window ? SDL_CreateRenderer(G.window, NULL) : NULL;
    if (!G.renderer)
    {
        fprintf(stderr, "narval-gui: can't open a window: %s\n", SDL_GetError());
        G.open = 1;
        guiClose();
        return -1;
    }
    G.open = 1;
    if (strcmp(SDL_GetCurrentVideoDriver(), "cocoa") == 0)
        os_window_menu_keys_release();
    G.titlebar_rgb = -1;
    SDL_SetRenderVSync(G.renderer, 1);
    // Metal's layer keeps three drawables by default, each a whole window
    // of pixels (~10 MB for a 110x34 window on a Retina screen). narval
    // draws one frame at a time and waits for vsync, so two are enough: one
    // shown, one being drawn.
    os_window_metal_drawables(SDL_GetRenderMetalLayer(G.renderer), 2);
    G.scale = SDL_GetWindowDisplayScale(G.window);
    if (G.scale <= 0.0f)
        G.scale = 1.0f;
    G.pad = (int) (GUI_PADDING * G.scale + 0.5f);
    if (fontsFind(font_path) != 0)
    {
        fprintf(stderr, "narval-gui: no monospace font found; set GUI-FONT in init.lisp\n");
        guiClose();
        return -1;
    }
    SDL_SetWindowSize(G.window,
                      (int) ((float) (GUI_START_COLS * G.cell_w + 2 * G.pad) / density() + 0.5f),
                      (int) ((float) (GUI_START_ROWS * G.cell_h + 2 * G.pad) / density() + 0.5f));
    SDL_SetWindowMinimumSize(G.window, 240, 120);
    setWindowIcon();
    importLoginShellPath();
    startInHome();
    gridMeasure();
    SDL_ShowWindow(G.window);
    SDL_StartTextInput(G.window);
    G.focused = 1;
    pumpEvents();
    gridMeasure();
    screenSetDriver(&s_gui_driver);
    return 0;
}

// GUI-FONT's path, "~/" read as the home folder (galloc'd), NULL if unset.
static char *configuredFont(void)
{
    int present = 0;
    Lisp font;
    const char *path;
    char *home;
    char *full;
    size_t len;

    font = lisp_env_lookup(lisp_env(E.ctx), lisp_make_symbol("GUI-FONT", E.ctx), &present);
    if (!present || lisp_type(font) != LISP_STRING || !lisp_string(font)[0])
        return NULL;
    path = lisp_string(font);
    if (path[0] != '~' || (path[1] != '/' && path[1] != '\\'))
        return gstrdup(path);
    home = os_home_dir();
    if (!home)
        return NULL;
    len = strlen(home) + strlen(path);
    full = galloc(len);
    if (full)
        snprintf(full, len, "%s%s", home, path + 1);
    gfree(home);
    return full;
}

void guiConfigure(void)
{
    const float size = (float) (E.constantes.GUI_FONT_SIZE > 0 ? E.constantes.GUI_FONT_SIZE
                                                                : GUI_DEFAULT_FONT_SIZE);
    char *wanted;
    char *path;
    int failed;

    if (!G.open)
        return;
    wanted = configuredFont();
    // Nothing to do when the size is the same and the font is GUI-FONT's
    // already, or there's no GUI-FONT and none was set before either. A
    // GUI-FONT taken out of the config (and reloaded) goes back to the
    // default font.
    if (size == G.font_size &&
        (wanted ? G.font_configured && G.font_path && !strcmp(wanted, G.font_path)
                : !G.font_configured))
    {
        gfree(wanted);
        return;
    }
    G.font_size = size;
    SDL_ClearError();
    if (wanted && fontsOpen(wanted) == 0)
    {
        G.font_configured = 1;
        gfree(wanted);
        gridMeasure();
        return;
    }
    if (wanted)
    {
        // The status line is replaced by the next key; the log keeps it.
        logWarn("narval-gui: GUI-FONT %s can't be opened (%s). On Windows write the path with \"/\" "
                "(\"C:/Users/me/...\") or doubled backslashes.",
                wanted, SDL_GetError());
        editorSetStatusMessage("GUI-FONT: can't open %s", wanted);
    }
    failed = wanted != NULL;
    gfree(wanted);
    // The font in use, at the new size: a GUI-FONT that can't be opened
    // leaves the one that could. When GUI-FONT is gone, the default
    // search's.
    path = G.font_path && (failed || !G.font_configured) ? gstrdup(G.font_path) : NULL;
    if (!failed)
        G.font_configured = 0;
    fontsFind(path);
    if (!path || !G.font_path || strcmp(path, G.font_path))
        G.font_configured = 0;  // it's gone too: the default search's
    gfree(path);
    gridMeasure();
}

long guiCellPixel(const int row, const int col)
{
    SDL_Rect at;
    SDL_Surface *pixels;
    Uint8 r = 0;
    Uint8 g = 0;
    Uint8 b = 0;
    Uint8 a = 0;

    if (!G.open)
        return -1;
    render();
    at.x = G.pad + col * G.cell_w + G.cell_w / 2;
    at.y = G.pad + row * G.cell_h + G.cell_h / 2;
    at.w = 1;
    at.h = 1;
    pixels = SDL_RenderReadPixels(G.renderer, &at);
    if (!pixels)
        return -1;
    if (!SDL_ReadSurfacePixel(pixels, 0, 0, &r, &g, &b, &a))
    {
        SDL_DestroySurface(pixels);
        return -1;
    }
    SDL_DestroySurface(pixels);
    return (long) r << 16 | (long) g << 8 | (long) b;
}
