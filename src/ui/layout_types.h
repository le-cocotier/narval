#ifndef NARVAL_LAYOUT_TYPES_H_
#define NARVAL_LAYOUT_TYPES_H_

/**
 * @file layout_types.h
 * @brief How the screen is divided: SplitMode, EditorPane and ScreenLayout.
 * @details No include of its own: panes are rectangles that name a buffer by id.
 * Split out of data.h, which includes it.
 */

/**
 * @brief Split modes for screen layout
 */
typedef enum
{
    SPLIT_NONE = 0, // Single buffer fullscreen
    SPLIT_VERTICAL, // Left-right split
    SPLIT_HORIZONTAL // Top-bottom split
} SplitMode;

/**
 * @brief Represents an editor viewport/pane
 */
typedef struct editor_pane_t
{
    int buffer_id; // Which buffer this pane displays
    int height; // Height of this pane
    int width; // Width of this pane
    int origin_x, origin_y;
    int cursor_x; // Local cursor x in this pane
    int cursor_y; // Local cursor y in this pane
    int x_offset, y_offset;
    // The buffer the four fields above were last fitted to. When buffer_id
    // no longer matches (any buffer switch, however it happened), the view
    // is recomputed around the new buffer's own cursor instead of keeping
    // the scroll position of whatever the pane showed before — see
    // paneFitShownBuffer() in output.c. -1 forces a fit.
    int shown_buffer_id;
    int is_active; // Is this pane currently active
    // Each pane has its own cursor: a buffer's x/y is the cursor of the
    // pane that has focus, and the others keep theirs here, for the buffer
    // saved_buffer_id (-1: none) — see splitScreenSyncCursor(). `id` tells
    // panes apart across layouts (0 until it is first given one).
    int id;
    int saved_x, saved_y;
    int saved_buffer_id;
} EditorPane;

/**
 * @brief Screen layout manager
 */
typedef struct
{
    SplitMode mode;
    EditorPane* panes;
    int num_panes;
    int active_pane; // Index of active pane
} ScreenLayout;

#endif // NARVAL_LAYOUT_TYPES_H_
