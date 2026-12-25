#ifndef NARVAL_SETTINGS_H
#define NARVAL_SETTINGS_H
#include "core/config_types.h"
#include "lisp/lisp.h"
#include <stdio.h>
#include <stddef.h>

#include <stddef.h>
#include <stdio.h>

// The settings init.lisp can (define ...), in one table (settings.c):
// name, type, default and what each does. Adding a setting is one entry
// there and a field in struct const_t.

// Reads every setting from the Lisp environment into E.constantes, after
// init.lisp has loaded. A missing setting takes its default; one of the
// wrong type (or out of range) takes it too.
void settingsLoad(void);
// The same, from `env` into `out`: a project's env (project.c) gives its
// .narval/init.lisp's values, and init.lisp's for anything it doesn't
// define. Names of invalid settings are appended to `invalid` if not NULL.
void settingsRead(Lisp env, struct const_t *out, char *invalid, size_t invalid_size);
// Makes `settings` (a project's, a window's) the current ones.
void settingsUse(const struct const_t *settings);
// Says in the status bar which settings were invalid, if any (main.c,
// once the startup message is up).
void settingsReportProblems(void);

// Writes every setting to `f` as a commented-out (define NAME value)
// under its doc, with init.lisp's value: the placeholders a new
// .narval/init.lisp starts with (project-open-config).
void settingsWriteTemplate(FILE *f);

// (describe-variable "NAME"): lines describing a setting (or any variable).
Lisp describeVariable(Lisp args, LispError *e, LispContext ctx);
// (settings): one line per setting — name, current value, default, doc.
Lisp settingsList(Lisp args, LispError *e, LispContext ctx);

#endif // NARVAL_SETTINGS_H
