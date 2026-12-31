
#include "base/utils.h"
#include "base/galloc.h"
#include "os/os.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * @brief realloc that zero-initializes newly added memory (like calloc does)
 * @param ptr       Existing allocation (or NULL for a fresh allocation)
 * @param old_size  Size in bytes of the existing allocation (0 if ptr is NULL)
 * @param new_size  Desired new size in bytes
 * @return New pointer on success, NULL on failure (original ptr untouched, per realloc semantics)
 */
void* recalloc(void* ptr, const size_t old_size, const size_t new_size)
{
    void* new_ptr = grealloc(ptr, new_size);
    if (new_ptr == NULL)
        return NULL;

    if (new_size > old_size)
        memset((char*)new_ptr + old_size, 0, new_size - old_size);

    return new_ptr;
}

char *utilStrdup(const char *s)
{
    return utilStrndup(s, strlen(s));
}

char *utilStrndup(const char *s, const size_t n)
{
    size_t len = 0;
    char *copy;
    while (len < n && s[len])
        len++;
    copy = galloc(len + 1);
    if (!copy)
        return NULL;
    memcpy(copy, s, len);
    copy[len] = '\0';
    return copy;
}

char *utilStrtok(char *str, const char *delim, char **saveptr)
{
    char *start = str ? str : *saveptr;
    char *end;
    if (!start)
        return NULL;
    start += strspn(start, delim);
    if (*start == '\0')
    {
        *saveptr = start;
        return NULL;
    }
    end = start + strcspn(start, delim);
    if (*end)
        *end++ = '\0';
    *saveptr = end;
    return start;
}

void *utilMemmem(const void *haystack, const size_t haystack_len, const void *needle,
                 const size_t needle_len)
{
    const unsigned char *h = haystack;
    const unsigned char first = needle_len ? *(const unsigned char *) needle : 0;
    size_t i;
    if (needle_len == 0)
        return (void *) haystack;
    for (i = 0; i + needle_len <= haystack_len; i++)
        if (h[i] == first && memcmp(h + i, needle, needle_len) == 0)
            return (void *) (h + i);
    return NULL;
}

void utilThemeRgb(const char *ansi, int *r, int *g, int *b)
{
    const char *p = ansi ? strchr(ansi, '[') : NULL;
    int kind;
    int mode;
    *r = *g = *b = 0;
    if (p) sscanf(p + 1, "%d;%d;%d;%d;%d", &kind, &mode, r, g, b);
}

char *utilFormat(const char *fmt, ...)
{
    va_list ap;
    int len;
    char *out;

    va_start(ap, fmt);
    len = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (len < 0)
        return NULL;
    out = galloc((size_t) len + 1);
    if (!out)
        return NULL;
    va_start(ap, fmt);
    vsnprintf(out, (size_t) len + 1, fmt, ap);
    va_end(ap);
    return out;
}

void utilDirname(const char *path, char *out, const size_t out_size)
{
    const int drive = os_path_drive_length(path);
    size_t len = strlen(path);

    while (len > (size_t) drive + 1 && path[len - 1] == '/') // trailing slashes
        len--;
    while (len > (size_t) drive && path[len - 1] != '/')     // the last component
        len--;
    if (len == (size_t) drive) // no directory part
    {
        snprintf(out, out_size, "%.*s.", drive, path);
        return;
    }
    while (len > (size_t) drive + 1 && path[len - 1] == '/') // its separator(s)
        len--;
    snprintf(out, out_size, "%.*s", (int) len, path);
}

const char *utilEnv(const char *name, const char *legacy_name)
{
    const char *value = getenv(name);
    if (value && value[0])
        return value;
    value = legacy_name ? getenv(legacy_name) : NULL;
    return (value && value[0]) ? value : NULL;
}

/**
 * @brief The editor was called beluga and kept its things in ~/.beluga
 * (%USERPROFILE%\.beluga on Windows): the first start after the rename
 * moves that directory to ~/.narval, so config, packages and projects
 * carry over. Does nothing once ~/.narval exists.
 */
static void migrateLegacyDir(const char *home, const char *dir)
{
    OsFileInfo info;
    char legacy[OS_PATH_MAX];
    char err[256];
    const char *sources[1];

    if (os_file_info(dir, &info) == 0)
        return;
    snprintf(legacy, sizeof(legacy), "%s/.beluga", home);
    if (os_file_info(legacy, &info) != 0 || !info.is_dir)
        return;
    sources[0] = legacy;
    if (os_move(sources, 1, dir, err, sizeof(err)) != 0)
        fprintf(stderr, "narval: could not move %s to %s: %s\n", legacy, dir, err);
}

const char *utilNarvalDir(void)
{
    static char dir[OS_PATH_MAX];
    const char *env;
    char *home;

    if (dir[0])
        return dir;
    env = utilEnv("NARVAL_HOME", "BELUGA_HOME");
    if (env)
        snprintf(dir, sizeof(dir), "%s", env);
    else
    {
        home = os_home_dir();
        if (!home)
            return NULL;
        os_path_to_slashes(home);
        snprintf(dir, sizeof(dir), "%s/.narval", home);
        migrateLegacyDir(home, dir);
        gfree(home);
    }
    os_path_to_slashes(dir);
    return dir;
}

static int hasDefaultConfig(const char *dir) {
  OsFileInfo info;
  char *path = utilFormat("%s/config/init.lisp", dir);
  int found;
  if (!path)
    return 0;
  found = os_file_info(path, &info) == 0;
  gfree(path);
  return found;
}

const char *utilDataDir(void) {
  static char dir[OS_PATH_MAX];
  static int looked;
  const char *env;
  char *exe;
  char *real;
  char bin[OS_PATH_MAX];
  char *candidate;

  if (looked)
    return dir[0] ? dir : NULL;
  looked = 1;
  env = utilEnv("NARVAL_DATA_DIR", "BELUGA_DATA_DIR");
  if (env) {
    snprintf(dir, sizeof(dir), "%s", env);
    os_path_to_slashes(dir);
    return dir;
  }
  exe = os_exe_path();
  if (!exe)
    return NULL;
  // Through any link (Homebrew's bin/narval, winget's Links\narval.exe)
  // to the file itself, whose folder the data is installed next to.
  real = os_realpath(exe);
  if (real) {
    gfree(exe);
    exe = real;
  }
  os_path_to_slashes(exe);
  utilDirname(exe, bin, sizeof(bin));
  gfree(exe);

  candidate = utilFormat("%s/../share/narval", bin);
  if (candidate && hasDefaultConfig(candidate)) {
    real = os_realpath(candidate);
    snprintf(dir, sizeof(dir), "%s", real ? real : candidate);
    gfree(real);
  } else if (hasDefaultConfig(bin)) {
    snprintf(dir, sizeof(dir), "%s", bin);
  } else {
    // Narval.app: the binary is in Contents/MacOS, its data in Resources.
    gfree(candidate);
    candidate = utilFormat("%s/../Resources", bin);
    if (candidate && hasDefaultConfig(candidate)) {
      real = os_realpath(candidate);
      snprintf(dir, sizeof(dir), "%s", real ? real : candidate);
      gfree(real);
    }
  }
  gfree(candidate);
  os_path_to_slashes(dir);
  return dir[0] ? dir : NULL;
}

int utilParseLineArg(const char *arg, int *line) {
  long n = 0;
  const char *p;
  if (!arg || arg[0] != '+' || arg[1] < '0' || arg[1] > '9')
    return 0;
  for (p = arg + 1; *p; p++) {
    if (*p < '0' || *p > '9')
      return 0;
    n = n * 10 + (*p - '0');
    if (n > 100000000L)
      n = 100000000L; // far past any file: keeps the sum from overflowing
  }
  *line = (int)n;
  return 1;
}

int utilPathIsUnder(const char *path, const char *dir) {
  char head[OS_PATH_MAX];
  char root[OS_PATH_MAX];
  size_t len;
  if (!path || !dir)
    return 0;
  len = strlen(dir);
  while (len > 0 && dir[len - 1] == '/')
    len--; // "/" and "C:/" become "" and "C:": every path goes on with '/'
  if (len >= sizeof(head) || strlen(path) < len)
    return 0;
  if (path[len] != '\0' && path[len] != '/')
    return 0;
  memcpy(head, path, len);
  head[len] = '\0';
  memcpy(root, dir, len);
  root[len] = '\0';
  return os_path_equal(head, root);
}
