#ifndef NARVAL_POPUP_TYPES_H_
#define NARVAL_POPUP_TYPES_H_

/**
 * @file popup_types.h
 * @brief The state of the modal popups: buffer switcher, generic list picker and project file finder.
 * @details ListPopup keeps raw Lisp values that lisp_gc.c visits.
 * Split out of data.h, which includes it.
 */

#include "lisp/lisp.h"

/**
 * @brief State for the CTRL-x b buffer switcher popup.
 * @note Deliberately holds no snapshot array of buffers — E.buffers is a
 * circular doubly-linked list with no fixed capacity, so navigation just
 * walks it live via ->next/->prev from current_buffer_id, and the popup
 * is rendered by walking it fresh every frame. No static buffer count.
 */
typedef struct
{
    int visible;
    int current_buffer_id; // the buffer currently highlighted
} BufferSwitcherPopup;

/**
 * @brief State for the generic (editor-list-popup ...) builtin — a
 * single-instance modal picker any Lisp package can drive: pass a title,
 * a list of (label . value) pairs, and an on-select/on-cancel callback.
 * @note items/all_items/on_select/on_cancel are raw Lisp values, kept
 * alive and updated by the collector like E.hooks[]/E.key_binds[]: see
 * lisp_gc.c, which also clears them while the popup isn't visible.
 */
typedef struct
{
    int visible;
    char title[128];
    Lisp items;      // the list currently shown/navigated — all of all_items
                       // when not filterable, a live subset of it when filterable
    int count;        // cached length of items
    int selected;      // 0-based index into items
    Lisp on_select;    // (lambda (value) ...), called with the chosen pair's cdr
    Lisp on_cancel;    // (lambda () ...) or lisp_null() — called on ESC
    Lisp on_move;      // (lambda (value) ...) or lisp_null() — called when the highlight moves

    // ── optional live filtering (5th arg to editor-list-popup) ──────────
    // all_items is the complete, never-mutated list passed in; items above
    // is rebuilt from it (case-insensitive substring match on each pair's
    // label) every time query changes. Rebuilding a Lisp list per
    // keystroke is fine at the scale this popup is meant for (a file's
    // outline, a handful of environments, buffer names, ...) — a picker
    // over thousands of items (find-file's project-wide file list) wants
    // its own C-side snapshot instead, same reasoning file_finder.c
    // already documents for why it isn't built on this popup.
    int filterable;
    Lisp all_items;
    char query[128];
    int query_len;
} ListPopup;

/**
 * @brief State for the (find-file) fuzzy project-file picker — a modal
 * popup that snapshots every file in the project once on open, then
 * narrows the list live as you type and opens the highlighted one on
 * ENTER. Its own module (file_finder.c) rather than a mode on the generic
 * list picker: the snapshot is a flat char* array so filtering every
 * keystroke is a plain C scan, not a walk of a Lisp list.
 */
typedef struct
{
    int visible;
    char **paths;      // every project file, root-relative, owned
    int path_count;
    int *match;         // indices into paths[] passing the current query, best first
    int match_count;
    char query[256];    // what's been typed so far
    int query_len;      // bytes in query (never splits a UTF-8 char)
    int selected;       // index into match[] (0-based)
    char *root;         // the directory paths[] are relative to, owned
} FileFinder;

#endif // NARVAL_POPUP_TYPES_H_
