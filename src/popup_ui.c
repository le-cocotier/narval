/**
 * @file popup_ui.c
 * @brief See popup_ui.h.
 */

#include "../include/popup_ui.h"
#include "../include/append_buffer.h"
#include "../include/galloc.h"
#include "../include/terminal.h"
#include "../include/utf8.h"
#include "../include/data.h"

#include <ctype.h>

#include <stdio.h>
#include <string.h>

extern EditorConfig E;

// ─── small private ANSI helpers, same shape every popup module used to
// keep a copy of for itself ────────────────────────────────────────────────

static void ab_move(struct abuf *ab, const int row, const int col) {
    char esc[32];
    const int n = snprintf(esc, sizeof(esc), "\x1b[%d;%dH", row, col);
    abAppend(ab, esc, n);
}

static void ab_sgr(struct abuf *ab, const char *codes) {
    char esc[48];
    int n = snprintf(esc, sizeof(esc), "\x1b[%sm", codes);
    if (n >= (int) sizeof(esc)) n = (int) sizeof(esc) - 1; // defensive: never over-read on truncation
    abAppend(ab, esc, n);
}

#define AB_RESET(ab) ab_sgr(ab, "0")

// ─── theme color plumbing ───────────────────────────────────────────────────

/**
 * @brief Pulls (R, G, B) back out of a theme color string.
 * @details Every E.theme.* field is always exactly "\x1b[38;2;R;G;Bm" (fg)
 * or "\x1b[48;2;R;G;Bm" (bg) — both editorSetThemeColor() and initEditor()'s
 * hardcoded fallback build them with the same ANSI_FG_RGB/ANSI_BG_RGB
 * macros, so this format is guaranteed rather than defensively assumed.
 */
static void parseThemeRgb(const char *ansi, int *r, int *g, int *b) {
    const char *p;
    int kind;
    int mode;
    *r = *g = *b = 0;
    if (!ansi) return;
    p = strchr(ansi, '[');
    if (!p) return;
    sscanf(p + 1, "%d;%d;%d;%d;%d", &kind, &mode, r, g, b);
}

static int clamp255(const int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

/** @brief Linear blend of `a` toward `b` by `t` percent (0-100). */
static int blend(const int a, const int b, const int t) { return clamp255(a + (b - a) * t / 100); }

void popupStyleInit(PopupStyle *style) {
    int bg_r, bg_g, bg_b, ac_r, ac_g, ac_b, fg_r, fg_g, fg_b;
    int sel_r;
    int sel_g;
    int sel_b;
    int selfg_r;
    int selfg_g;
    int selfg_b;
    int sh_r;
    int sh_g;
    int sh_b;
    parseThemeRgb(E.theme.BACKGROUND_COLOR, &bg_r, &bg_g, &bg_b);
    // The accent is the theme's keyword color — every theme picks one on
    // purpose as its most eye-catching hue, which is exactly what a border/
    // selection accent wants, without needing a dedicated theme role just
    // for popup chrome.
    parseThemeRgb(E.theme.COLOR_KEYWORD, &ac_r, &ac_g, &ac_b);
    parseThemeRgb(E.theme.COLOR_DEFAULT, &fg_r, &fg_g, &fg_b);

    snprintf(style->chrome, sizeof(style->chrome), "0;48;2;%d;%d;%d;38;2;%d;%d;%d",
            bg_r, bg_g, bg_b, ac_r, ac_g, ac_b);
    snprintf(style->title, sizeof(style->title), "1;48;2;%d;%d;%d;38;2;%d;%d;%d",
            bg_r, bg_g, bg_b, ac_r, ac_g, ac_b);
    snprintf(style->row, sizeof(style->row), "0;48;2;%d;%d;%d;38;2;%d;%d;%d",
            bg_r, bg_g, bg_b, fg_r, fg_g, fg_b);
    snprintf(style->accent_fg, sizeof(style->accent_fg), "38;2;%d;%d;%d", ac_r, ac_g, ac_b);

    // Selected row: background nudged 30% toward the accent (a tint, not a
    // full accent fill — legible without turning into a flat color block),
    // text pushed away from the background for contrast against that tint:
    // toward white on a dark theme, toward black on a light one.
    sel_r = blend(bg_r, ac_r, 30); sel_g = blend(bg_g, ac_g, 30); sel_b = blend(bg_b, ac_b, 30);
    {
        const int ink = (bg_r * 299 + bg_g * 587 + bg_b * 114) / 1000 > 128 ? 0 : 255;
        selfg_r = blend(fg_r, ink, 60); selfg_g = blend(fg_g, ink, 60); selfg_b = blend(fg_b, ink, 60);
    }
    snprintf(style->row_sel, sizeof(style->row_sel), "1;48;2;%d;%d;%d;38;2;%d;%d;%d",
            sel_r, sel_g, sel_b, selfg_r, selfg_g, selfg_b);

    snprintf(style->dim_fg, sizeof(style->dim_fg), "38;2;%d;%d;%d",
             blend(fg_r, bg_r, 45), blend(fg_g, bg_g, 45), blend(fg_b, bg_b, 45));
    // Matched characters: the theme's type color (blue in both bundled
    // themes) — distinct from the keyword-colored border and selection.
    {
        int m_r, m_g, m_b;
        parseThemeRgb(E.theme.COLOR_TYPE, &m_r, &m_g, &m_b);
        snprintf(style->match_fg, sizeof(style->match_fg), "38;2;%d;%d;%d", m_r, m_g, m_b);
    }

    // Shadow: background darkened toward black — a flat dark patch is all
    // a terminal can offer in place of a real soft/alpha-blended shadow.
    sh_r = blend(bg_r, 0, 55); sh_g = blend(bg_g, 0, 55); sh_b = blend(bg_b, 0, 55);
    snprintf(style->shadow, sizeof(style->shadow), "0;48;2;%d;%d;%d", sh_r, sh_g, sh_b);
}

void popupCenter(const int box_w, const int box_h, int *origin_x, int *origin_y) {
    *origin_x = (E.screencols - box_w) / 2;
    *origin_y = (E.screenrows - box_h) / 2;
    if (*origin_x < 1) *origin_x = 1;
    if (*origin_y < 1) *origin_y = 1;
}

// ─── chrome ─────────────────────────────────────────────────────────────────

void popupDrawTop(struct abuf *ab, const PopupStyle *style,
                  const int origin_x, const int row, const int box_w) {
    int i;
    ab_move(ab, row, origin_x);
    ab_sgr(ab, style->chrome);
    abAppend(ab, "╭", 3);
    for (i = 0; i < box_w - 2; i++) abAppend(ab, "─", 3);
    abAppend(ab, "╮", 3);
    AB_RESET(ab);
}

void popupDrawBottom(struct abuf *ab, const PopupStyle *style,
                     const int origin_x, const int row, const int box_w) {
    int i;
    ab_move(ab, row, origin_x);
    ab_sgr(ab, style->chrome);
    abAppend(ab, "╰", 3);
    for (i = 0; i < box_w - 2; i++) abAppend(ab, "─", 3);
    abAppend(ab, "╯", 3);
    AB_RESET(ab);
}

void popupDrawSeparator(struct abuf *ab, const PopupStyle *style,
                        const int origin_x, const int row, const int box_w) {
    int i;
    ab_move(ab, row, origin_x);
    ab_sgr(ab, style->chrome);
    abAppend(ab, "├", 3);
    for (i = 0; i < box_w - 2; i++) abAppend(ab, "─", 3);
    abAppend(ab, "┤", 3);
    AB_RESET(ab);
}

void popupDrawTitleRow(struct abuf *ab, const PopupStyle *style,
                       const int origin_x, const int row, int box_w,
                       const char *title, const int content_w) {
    char padded[128];
    int n;
    ab_move(ab, row, origin_x);
    ab_sgr(ab, style->chrome);
    abAppend(ab, "│ ", 4);
    ab_sgr(ab, style->title);
    n = snprintf(padded, sizeof(padded), "%-*.*s", content_w, content_w, title);
    if (n > content_w) n = content_w;
    abAppend(ab, padded, n);
    ab_sgr(ab, style->chrome);
    abAppend(ab, " │", 4);
    AB_RESET(ab);
}

void popupRowBegin(struct abuf *ab, const PopupStyle *style, const int origin_x,
                   const int row, const int is_selected) {
    ab_move(ab, row, origin_x);
    ab_sgr(ab, style->chrome);
    abAppend(ab, "│", 3);
    popupRowStyle(ab, style, is_selected);
    if (is_selected) {
        // A bare fg-only SGR param changes just the foreground, leaving
        // row_sel's tinted background (already active) untouched — the
        // marker reads as an accent flag sitting on the highlighted row,
        // not a separate box. Re-apply the full row style right after so
        // the rest of the row isn't left in the marker's fg color.
        ab_sgr(ab, style->accent_fg);
        abAppend(ab, "▎", 3);
        popupRowStyle(ab, style, is_selected);
    } else {
        abAppend(ab, " ", 1);
    }
}

void popupRowStyle(struct abuf *ab, const PopupStyle *style, const int is_selected) {
    ab_sgr(ab, is_selected ? style->row_sel : style->row);
}

void popupRowEnd(struct abuf *ab, const PopupStyle *style) {
    abAppend(ab, " ", 1);
    ab_sgr(ab, style->chrome);
    abAppend(ab, "│", 3);
    AB_RESET(ab);
}

void popupDrawShadow(struct abuf *ab, const PopupStyle *style,
                     const int origin_x, const int origin_y, const int box_w, const int box_h) {
    // Popups aren't always centered (completion opens next to the cursor,
    // which is often near a screen edge) — skip whatever part of the
    // shadow would land outside the terminal rather than writing a cell
    // past the last column/row, which some terminals wrap or otherwise
    // mishandle instead of just clipping.
    const int right_col = origin_x + box_w;
    const int bottom_row = origin_y + box_h;
    // +2: status bar and message bar both live below E.screenrows.
    const int max_row = E.screenrows + 2;
    int r;
    int row;
    int start_col;
    int cols;
    int c;

    if (screenDrawsShadows())
        return;  // narval-gui draws a soft one under the box's corners
    ab_sgr(ab, style->shadow);
    if (right_col <= E.screencols) {
        for (r = 1; r < box_h; r++) {
            row = origin_y + r;
            if (row > max_row) break;
            ab_move(ab, row, right_col);
            abAppend(ab, " ", 1);
        }
    }
    if (bottom_row <= max_row) {
        start_col = origin_x + 1;
        cols = box_w;
        if (start_col + cols - 1 > E.screencols)
            cols = E.screencols - start_col + 1;
        if (cols > 0) {
            ab_move(ab, bottom_row, start_col);
            for (c = 0; c < cols; c++) abAppend(ab, " ", 1);
        }
    }
    AB_RESET(ab);
}

// ─── labels ─────────────────────────────────────────────────────────────────

/**
 * @brief Marks in `mask` (one entry per byte of `label`) the bytes `query`
 * matched. Only ASCII bytes are compared, so a mark never lands inside a
 * multi-byte character.
 */
static int findSubstring(const char *label, const int len, const char *query,
                         const int qlen, const int last) {
    int i;
    int j;
    int found = -1;
    for (i = 0; i + qlen <= len; i++) {
        for (j = 0; j < qlen; j++)
            if (tolower((unsigned char) label[i + j]) != tolower((unsigned char) query[j]))
                break;
        if (j == qlen) {
            found = i;
            if (!last) break;
        }
    }
    return found;
}

static void markMatches(const char *label, const int len, const char *query,
                        const PopupMatch match, const int prefer_last, unsigned char *mask) {
    int i;
    int j;
    int qlen;
    memset(mask, 0, (size_t) len);
    if (!query || !query[0] || match == POPUP_MATCH_NONE) return;

    qlen = (int) strlen(query);
    // The query as one run first: the way a completion's typed prefix or a
    // file name typed whole reads best. In a path, its last occurrence (the
    // file name rather than a directory).
    i = findSubstring(label, len, query, qlen, prefer_last);
    if (i >= 0) {
        memset(mask + i, 1, (size_t) qlen);
        return;
    }
    if (match == POPUP_MATCH_FUZZY) {
        // Matched from the end backwards, so the marks land in the file
        // name rather than on the first matching letters of the directory
        // ("lspui" marks include/lsp_ui.h's "lsp_ui", not "incLude/sp_ui").
        j = qlen - 1;
        for (i = len - 1; i >= 0 && j >= 0; i--) {
            if ((unsigned char) label[i] < 0x80 &&
                tolower((unsigned char) label[i]) == tolower((unsigned char) query[j])) {
                mask[i] = 1;
                j--;
            }
        }
        if (j >= 0) memset(mask, 0, (size_t) len); // not a full match: mark nothing
        return;
    }
}

void popupAppendLabel(struct abuf *ab, const PopupStyle *style, const int is_selected,
                      const char *label, const int content_w, const char *query,
                      const PopupMatch match, const int flags) {
    const int is_path = (flags & POPUP_LABEL_PATH) != 0;
    const int all_dim = (flags & POPUP_LABEL_DIM) != 0 && !is_selected;
    const int len = (int) strlen(label);
    unsigned char *mask;
    int *col_at; // column where each byte's character starts
    int total = 0;
    int dir_end = -1; // byte just past the last '/' (dimmed before it)
    int from = 0;     // first byte drawn
    int to = len;     // byte drawn up to (exclusive)
    int used = 0;
    int state = -1;   // 0 plain, 1 dim, 2 match: avoids an SGR per character
    int want;
    int i;
    int n;
    Utf8Char c;

    if (content_w <= 0) return;
    mask = galloc((size_t) len + 1);
    col_at = galloc(sizeof(int) * ((size_t) len + 1));
    if (!mask || !col_at) {
        gfree(mask);
        gfree(col_at);
        return;
    }
    markMatches(label, len, query, match, is_path, mask);

    for (i = 0; i < len; i += n) {
        n = utf8CreateChar((const unsigned char *) label + i, &c);
        if (n <= 0) n = 1;
        col_at[i] = total;
        total += utf8CharWidth(&c);
        if (label[i] == '/') dir_end = i + 1;
    }
    col_at[len] = total;

    // Too wide: keep the tail of a path, the head of anything else, and
    // spend one column on "…" for the part left out.
    if (total > content_w) {
        if (is_path) {
            for (from = 0; from < len; from++)
                if (((unsigned char) label[from] & 0xC0) != 0x80 &&
                    total - col_at[from] <= content_w - 1)
                    break;
            popupRowStyle(ab, style, is_selected);
            ab_sgr(ab, style->dim_fg);
            abAppend(ab, "…", 3);
            used = 1;
            state = 1;
        } else {
            for (to = len; to > 0; to--)
                if (((unsigned char) label[to] & 0xC0) != 0x80 && col_at[to] <= content_w - 1)
                    break;
        }
    }

    for (i = from; i < to; i += n) {
        n = utf8CreateChar((const unsigned char *) label + i, &c);
        if (n <= 0) n = 1;
        if (i + n > to) break;
        // The selected row's tinted background is too close to the dimmed
        // color for it to stay legible, so it shows the directory plainly.
        want = mask[i] ? 2 : (all_dim || (is_path && !is_selected && i < dir_end)) ? 1 : 0;
        if (want != state) {
            popupRowStyle(ab, style, is_selected);
            if (want == 1) ab_sgr(ab, style->dim_fg);
            if (want == 2) {
                ab_sgr(ab, "1");
                ab_sgr(ab, style->match_fg);
            }
            state = want;
        }
        abAppend(ab, label + i, n);
        used += utf8CharWidth(&c);
    }
    if (state == -1 || to < len) popupRowStyle(ab, style, is_selected);
    if (to < len) {
        abAppend(ab, "…", 3);
        used++;
    }
    popupRowStyle(ab, style, is_selected);
    for (; used < content_w; used++) abAppend(ab, " ", 1);

    gfree(mask);
    gfree(col_at);
}

void popupRowEndScroll(struct abuf *ab, const PopupStyle *style, const int row,
                       const int visible, const int total, const int scroll) {
    int size;
    int start;
    if (total <= visible || visible <= 0) {
        popupRowEnd(ab, style);
        return;
    }
    // The thumb's length is the share of the list shown, its place how far
    // down the shown part is; at least one row so it never vanishes.
    size = visible * visible / total;
    if (size < 1) size = 1;
    start = (total - visible) > 0 ? scroll * (visible - size) / (total - visible) : 0;
    if (start > visible - size) start = visible - size;
    abAppend(ab, " ", 1);
    if (row >= start && row < start + size) {
        ab_sgr(ab, style->chrome);
        ab_sgr(ab, "1");
        abAppend(ab, "┃", 3);
    } else {
        // The track, dimmed so the thumb reads against it.
        ab_sgr(ab, style->chrome);
        ab_sgr(ab, style->dim_fg);
        abAppend(ab, "│", 3);
    }
    AB_RESET(ab);
}
