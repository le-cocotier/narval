#ifndef UTILS_H
#define UTILS_H

#include <stddef.h>
#include <stdlib.h>

void* recalloc(void* ptr, size_t old_size, size_t new_size);

// ─── Portable string helpers ────────────────────────────────────────────────
// The editor is plain C99 plus os.h: these stand in for the POSIX/GNU
// extensions it used (strdup, strndup, strtok_r, memmem, asprintf), which
// not every C library provides. All allocate with galloc (gfree() them).

char *utilStrdup(const char *s);
char *utilStrndup(const char *s, size_t n);
// Is `path` `dir` itself or inside it, lexically (os_path_equal's case
// rules)? Both absolute, '/'-separated; a trailing '/' on `dir` is fine.
int utilPathIsUnder(const char *path, const char *dir);
// Is `arg` a command-line line number, "+N" with N all digits ($EDITOR
// callers pass `+LINE file`)? 1 with *line set to N (1-based), else 0.
int utilParseLineArg(const char *arg, int *line);
// strtok_r(): splits `str` on `delim`, in place.
char *utilStrtok(char *str, const char *delim, char **saveptr);
void *utilMemmem(const void *haystack, size_t haystack_len, const void *needle, size_t needle_len);
// asprintf(): the formatted string, galloc'd; NULL on failure.
char *utilFormat(const char *fmt, ...);

// The directory part of a '/'-separated path, written into `out`
// ("a/b/c.txt" -> "a/b", "c.txt" -> ".", "/c.txt" -> "/", "C:/x" -> "C:/").
void utilDirname(const char *path, char *out, size_t out_size);

// (R, G, B) of a theme colour escape ("\x1b[38;2;R;G;Bm" or 48;2), 0s if
// it isn't one.
void utilThemeRgb(const char *ansi, int *r, int *g, int *b);

// getenv(name), else getenv(legacy_name) (the NARVAL_* variables were
// BELUGA_* before the rename; old setups keep working). NULL when neither
// is set or both are empty. legacy_name may be NULL.
const char *utilEnv(const char *name, const char *legacy_name);

// Where narval keeps its config, packages and logs: $NARVAL_HOME (or the
// old $BELUGA_HOME) when set (tests, a portable install), else ~/.narval,
// which the first call moves ~/.beluga to if only that one exists. Never
// NULL once HOME is.
const char *utilNarvalDir(void);

// Where an installed narval's own files are (config/, packages/, assets/
// as shipped): $NARVAL_DATA_DIR when set, else <prefix>/share/narval next
// to the real executable's bin/ (Homebrew, .deb, .rpm, AUR), else the
// executable's own folder (the Windows zip, winget), else ../Resources
// (Narval.app). NULL when none of them holds a config/init.lisp, as in a
// build directory.
const char *utilDataDir(void);

#endif
