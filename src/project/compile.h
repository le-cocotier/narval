#ifndef NARVAL_COMPILE_H_
#define NARVAL_COMPILE_H_

/**
 * @file compile.h
 * @brief The build and task runner: one command at a time, its output live in
 * *compilation*, the errors in it turned into places to jump to.
 * @details The Lisp side is packages/compile (the prompt, the task list, the keys);
 * this is what it calls: compile-run, compile-kill, compile-next-error and the
 * rest, registered by compileRegisterBuiltins().
 */

#include "buffer/buffer_types.h"
#include "os/os.h"

// Registers the compile-* builtins. Called from initBuiltins().
void compileRegisterBuiltins(void);

// Kills what is running and frees the errors. Called from deInitEditor().
void compileFree(void);

// The output stream of the running command (if it has not ended), for
// editorRunLoop() to wait on: returns how many were added to `streams`.
int compileStreams(OsStream **streams, int max);

// Reads what the command has written (a bounded amount: an endless one
// can't freeze the editor) and finishes it when it has ended. Called every
// loop iteration and every tick.
void compilePoll(void);

// The colour of row `row` of *compilation* (error, warning, note, the final
// line), or NULL for any other buffer or a row with nothing to say.
const char *compileRowColor(const Buffer *buf, int row);

// Lines were inserted (delta > 0) or removed (delta < 0) at `at` of `buf`:
// the errors in that file move with their lines. Called by
// splitScreenLinesShifted().
void compileLinesShifted(const Buffer *buf, int at, int delta);

// Runs `command` in the platform's shell from `dir` (NULL: the project's
// root), replacing a command already running. 0 if it couldn't start.
int compileRun(const char *command, const char *dir);

#endif // NARVAL_COMPILE_H_
