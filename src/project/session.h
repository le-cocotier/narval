#ifndef NARVAL_SESSION_H_
#define NARVAL_SESSION_H_

// ─── Sessions ────────────────────────────────────────────────────────────────
// A project's session is what was open in it: its files, each one's cursor,
// and the panes that showed them. It is kept in
// ~/.narval/sessions/<project>-<hash>.session, saved every few seconds when
// it changed and once more on exit, and reopened when narval starts in the
// project without a file (SESSION-RESTORE). Breakpoints aren't in it: they
// already outlive the editor on their own (breakpoints.c).
//
// One project at a time is followed: the one narval started in, then the one
// picked with project-switch (which reopens its session too), or the current
// one when session-save or session-restore is called. Visiting a file of
// another project doesn't change it, nor touch that project's session.
//
// Only the project's own files are kept: a pane showing anything else (a
// terminal, the explorer, another project's file) is closed when the session
// is restored, its neighbours growing over it. A session with no file is
// never written, so opening narval and quitting right away keeps the one
// saved before.
//
// `narval file` neither restores nor saves (a quick edit isn't the project's
// session) until session-save or session-restore is called. Nor does the
// daemon, whose buffers outlive its windows anyway.

typedef struct
{
    char *path; // absolute
    int row;    // the buffer's cursor, 0-based; col in characters
    int col;
} SessionFile;

typedef struct
{
    int file; // index into Session.files, -1: it showed something else
    int origin_x, origin_y, width, height;
    int row, col; // this pane's own cursor
    int y_offset; // the row at its top
} SessionPane;

typedef struct
{
    char *root; // the project's
    // What the panes were laid out for (E.screenrows x E.screencols): they
    // are fitted to the screen's size when restored.
    int screen_rows, screen_cols;
    int mode;   // SplitMode
    int active; // index into panes
    SessionFile *files; // oldest first, as they were opened
    int file_count;
    SessionPane *panes;
    int pane_count;
} Session;

// More than these are not saved, nor reopened. (bufferCreate() allows as
// many buffers.)
#define SESSION_MAX_FILES 64
#define SESSION_MAX_PANES 16

// ── The file format, on its own (what the unit test checks) ─────────────────

// `session` as the text of its file, galloc'd. NULL when out of memory.
char *sessionFormat(const Session *session);
// Reads what sessionFormat() wrote into `session` (sessionFree() it, even
// after a failure). Whatever doesn't make sense is dropped: a pane layout
// that doesn't fit its own screen leaves no pane. @return 0, or -1 when
// it isn't a session file this narval can read.
int sessionParse(const char *text, Session *session);
void sessionFree(Session *session);
// Where the session of the project at `root` is kept, galloc'd.
char *sessionFilePath(const char *root);

// ── The editor's ────────────────────────────────────────────────────────────

// Registers session-save, session-restore and session-forget.
void sessionRegisterBuiltins(void);

// narval started without a file: reopens the current project's session, and
// saves it from now on. Not with SESSION-RESTORE off.
// @return how many files were reopened (0: no session).
int sessionStart(void);

// project-switch made another project current: saves the session of the one
// before, and reopens this one's. Does nothing unless sessionStart() ran.
// @return how many files it shows (0: no session, nothing changed on screen).
int sessionProjectSwitched(void);

// Every run-loop tick: saves the session if it changed, every few seconds.
void sessionTick(void);

// Before the editor shuts down: saves it one last time and frees everything.
void sessionStop(void);

#endif // NARVAL_SESSION_H_
