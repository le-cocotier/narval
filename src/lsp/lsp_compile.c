/**
 * @file lsp_compile.c
 * @brief A project's compile commands, from its settings to clangd (see lsp_compile.h).
 * @details The commands are sent per file, not as server options (--compile-commands-dir, fallbackFlags), because
 * one clangd serves every project of the session, and because per-file commands can change while it runs. clangd
 * also indexes each file it is given a command for, so "go to definition" crosses files in a project that has no
 * compile_commands.json at all.
 *
 * Where a file's command comes from:
 *  - the database: COMPILE-COMMANDS, else, when COMPILE-FLAGS is set, the compile_commands.json clangd would have
 *    found itself (the root, then build/): a command sent hides the one clangd finds, so the flags have to be
 *    added to it here;
 *  - without one, "clang FLAGS file", for every C or C++ file of the project.
 *
 * A cross compiler (arm-none-eabi-gcc) has headers of its own, and flags clang refuses: the first are asked from
 * it once and added, the second left out. clangd would do the first itself, but only with --query-driver, since it
 * runs a program the project names; here the project is trusted already.
 *
 * With neither setting nothing is sent, and clangd does what it always did.
 */

#include "lsp/lsp_compile.h"
#include "base/galloc.h"
#include "base/debug_log.h"
#include "base/project_files.h"
#include "base/subprocess.h"
#include "base/utf8.h"
#include "base/utils.h"
#include "buffer/buffer.h"
#include "core/data.h"
#include "lsp/lsp_internal.h"
#include "os/os.h"
#include "project/project.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern EditorConfig E;

#define DB_NAME "compile_commands.json"
#define DB_MAX_BYTES (64LL * 1024 * 1024)
// Files listed for a project without a database: past that only the files
// opened get a command.
#define MAX_LISTED_FILES 10000
#define BATCH_FILES 100       // per tick and message
#define WALK_SLICE_MS 5       // per tick
#define ASK_TIMEOUT_MS 2000   // for a compiler to list its directories
#define ASK_MAX 16            // compilers (or sets of -m flags) asked per project
#define RSP_MAX_BYTES (1024 * 1024)
#define CHECK_INTERVAL_MS 1000 // how often the settings are looked at again

/***********************************************************************************************************************
 *
 *                                                 arguments and paths
 *
 **********************************************************************************************************************/

void compileArgsFree(CompileArgs *args) {
  int i;
  for (i = 0; i < args->count; i++)
    gfree(args->items[i]);
  gfree(args->items);
  args->items = NULL;
  args->count = 0;
}

/** @brief Appends `item` (galloc'd, taken over even on failure). 0 on OOM. */
static int argsTake(CompileArgs *args, char *item) {
  char **grown;
  if (!item)
    return 0;
  // Grown at each power of two.
  if ((args->count & (args->count - 1)) == 0) {
    grown = (char **)grealloc(args->items, (size_t)(args->count ? args->count * 2 : 1) * sizeof(char *));
    if (!grown) {
      gfree(item);
      return 0;
    }
    args->items = grown;
  }
  args->items[args->count++] = item;
  return 1;
}

/** @brief Puts the NULL that ends an argv after the last item, not counted. 0 on OOM. */
static int argsEnd(CompileArgs *args) {
  char **grown = (char **)grealloc(args->items, (size_t)(args->count + 1) * sizeof(char *));
  if (!grown)
    return 0;
  args->items = grown;
  grown[args->count] = NULL;
  return 1;
}

static int isBlank(const char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

int compileArgsSplit(const char *line, const int windows, CompileArgs *out) {
  char *word;
  size_t n;
  char quote;
  int started;
  memset(out, 0, sizeof(*out));
  while (*line) {
    while (isBlank(*line))
      line++;
    if (!*line)
      break;
    word = (char *)galloc(strlen(line) + 1);
    if (!word)
      return 0;
    n = 0;
    quote = 0;
    started = 0;
    for (; *line && (quote || !isBlank(*line)); line++) {
      started = 1;
      if (*line == '\\' && line[1] &&
          (windows ? line[1] == '"' : quote == '"' ? strchr("\\\"$`", line[1]) != NULL : !quote))
        word[n++] = *++line;
      else if (quote ? *line == quote : *line == '"' || (*line == '\'' && !windows))
        quote = quote ? 0 : *line;
      else
        word[n++] = *line;
    }
    word[n] = '\0';
    if (!started)
      gfree(word);
    else if (!argsTake(out, word)) {
      compileArgsFree(out);
      return 0;
    }
  }
  return 1;
}

char *compilePath(const char *dir, const char *path) {
  char *home;
  char *joined;
  char *read;
  char *write;
  char *base;
  size_t n;
  int last = 0;
  if (path[0] == '~' && path[1] == '/') {
    home = os_home_dir();
    joined = utilFormat("%s/%s", home ? home : "", path + 2);
    gfree(home);
  } else if (os_path_is_absolute(path))
    joined = gstrdup(path);
  else
    joined = utilFormat("%s/%s", dir, path);
  if (!joined)
    return NULL;
  os_path_to_slashes(joined);

  // "a/./b/../c" -> "a/c", in place. `base` is after the root's "/".
  base = joined + os_path_drive_length(joined);
  if (*base == '/')
    base++;
  if (*base == '/' && strcmp(os_name(), "windows") == 0)
    base++; // "//server/share"
  read = base;
  write = base;
  while (!last && *read) {
    n = strcspn(read, "/");
    last = !read[n];
    if (n == 2 && read[0] == '.' && read[1] == '.') {
      if (write > base) {
        write--; // the "/" after the last component
        while (write > base && write[-1] != '/')
          write--;
      }
    } else if (n > 0 && !(n == 1 && read[0] == '.')) {
      memmove(write, read, n);
      write += n;
      *write++ = '/'; // at most over read's own separator, or the final NUL
    }
    read += n + 1;
  }
  if (write > base)
    write--;
  *write = '\0';
  return joined;
}

void compileArgsResolve(CompileArgs *args, const char *root) {
  // Longest first where one begins another ("-isystem-after" isn't "-isystem").
  static const char *const joined[] = {"--sysroot=", "-isystem", "-iquote", "-idirafter", "-I", "-F", NULL};
  static const char *const separate[] = {"-isystem", "-iquote", "-idirafter", "-I",         "-F",
                                         "-include", "-imacros", "-isysroot",  "--sysroot", NULL};
  char *arg;
  char *path;
  char *made;
  size_t n;
  int i;
  int k;
  for (i = 0; i < args->count; i++) {
    arg = args->items[i];
    for (k = 0; separate[k] && strcmp(arg, separate[k]) != 0; k++)
      ;
    if (separate[k]) {
      if (++i < args->count) {
        path = compilePath(root, args->items[i]);
        if (path) {
          gfree(args->items[i]);
          args->items[i] = path;
        }
      }
      continue;
    }
    for (k = 0; joined[k] && strncmp(arg, joined[k], strlen(joined[k])) != 0; k++)
      ;
    if (!joined[k])
      continue;
    n = strlen(joined[k]);
    path = compilePath(root, arg + n);
    made = path ? utilFormat("%s%s", joined[k], path) : NULL;
    gfree(path);
    if (made) {
      gfree(arg);
      args->items[i] = made;
    }
  }
}

typedef enum { FILE_OTHER, FILE_C, FILE_CXX, FILE_H, FILE_HXX } FileKind;

static FileKind fileKind(const char *path) {
  static const struct {
    const char *ext;
    FileKind kind;
  } kinds[] = {{"c", FILE_C},     {"m", FILE_C},     {"cc", FILE_CXX},  {"cpp", FILE_CXX}, {"cxx", FILE_CXX},
               {"c++", FILE_CXX}, {"C", FILE_CXX},   {"mm", FILE_CXX},  {"h", FILE_H},     {"hh", FILE_HXX},
               {"hpp", FILE_HXX}, {"hxx", FILE_HXX}, {"h++", FILE_HXX}, {"ipp", FILE_HXX}, {"inl", FILE_HXX},
               {"tpp", FILE_HXX}};
  const char *slash = strrchr(path, '/');
  const char *dot = strrchr(slash ? slash : path, '.');
  size_t i;
  if (dot)
    for (i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
      if (strcmp(dot + 1, kinds[i].ext) == 0)
        return kinds[i].kind;
  return FILE_OTHER;
}

/***********************************************************************************************************************
 *
 *                                                 compile_commands.json
 *
 **********************************************************************************************************************/

static void entryFree(CompileEntry *e) {
  gfree(e->file);
  gfree(e->directory);
  compileArgsFree(&e->args);
}

void compileDbFree(CompileDb *db) {
  int i;
  for (i = 0; i < db->count; i++)
    entryFree(&db->entries[i]);
  gfree(db->entries);
  db->entries = NULL;
  db->count = 0;
}

/** @brief A path's last component, whichever separators it has. */
static const char *nameOf(const char *path) {
  const char *name = path;
  for (; *path; path++)
    if (*path == '/' || *path == '\\')
      name = path + 1;
  return name;
}

/** @brief "ccache arm-none-eabi-gcc ...": the compiler is the second word. */
static void dropLauncher(CompileArgs *args) {
  static const char *const launchers[] = {"ccache", "sccache", "distcc", "gomacc", NULL};
  const char *name;
  size_t n;
  int i;
  if (args->count < 2 || args->items[1][0] == '-')
    return;
  name = nameOf(args->items[0]);
  for (i = 0; launchers[i]; i++) {
    n = strlen(launchers[i]);
    if (strncmp(name, launchers[i], n) == 0 && (!name[n] || strcmp(name + n, ".exe") == 0)) {
      gfree(args->items[0]);
      args->count--;
      memmove(args->items, args->items + 1, (size_t)args->count * sizeof(char *));
      return;
    }
  }
}

/** @brief The text of a small file, galloc'd, or NULL. */
static char *readText(const char *path, const long long max) {
  OsFileInfo info;
  char *text;
  FILE *f;
  if (os_file_info(path, &info) != 0 || info.is_dir || info.size <= 0 || info.size > max)
    return NULL;
  text = (char *)galloc((size_t)info.size + 1);
  f = text ? fopen(path, "rb") : NULL;
  if (!f) {
    gfree(text);
    return NULL;
  }
  text[fread(text, 1, (size_t)info.size, f)] = '\0';
  fclose(f);
  return text;
}

/**
 * @brief Puts the arguments "@includes.rsp" holds in its place.
 * @details How CMake passes a long list of include directories on Windows.
 */
static void expandResponseFiles(CompileEntry *e, const int windows) {
  CompileArgs all = {NULL, 0};
  CompileArgs inside;
  char *path;
  char *text;
  int i;
  int k;
  for (i = 0; i < e->args.count && e->args.items[i][0] != '@'; i++)
    ;
  if (i == e->args.count)
    return;
  for (i = 0; i < e->args.count; i++) {
    path = e->args.items[i][0] == '@' ? compilePath(e->directory, e->args.items[i] + 1) : NULL;
    text = path ? readText(path, RSP_MAX_BYTES) : NULL;
    gfree(path);
    if (text && compileArgsSplit(text, windows, &inside)) {
      for (k = 0; k < inside.count; k++)
        argsTake(&all, inside.items[k]);
      gfree(inside.items);
      gfree(e->args.items[i]);
    } else
      argsTake(&all, e->args.items[i]);
    gfree(text);
  }
  gfree(e->args.items);
  e->args = all;
}

/** @brief Takes the file itself out of the command (and what follows "--"): it's added back last. */
static void dropFile(CompileEntry *e, const char *raw_file) {
  char *arg;
  char *path;
  int is_file;
  int kept = 0;
  int ended = 0;
  int i;
  for (i = 0; i < e->args.count; i++) {
    arg = e->args.items[i];
    is_file = 0;
    if (i > 0 && strcmp(arg, "--") == 0)
      ended = 1;
    // The argument of -o, -MF, ... can't be the source, so no need to skip it.
    else if (i > 0 && !ended && arg[0] != '-') {
      path = strcmp(arg, raw_file) == 0 ? NULL : compilePath(e->directory, arg);
      is_file = !path || os_path_equal(path, e->file);
      gfree(path);
    }
    if (ended || is_file)
      gfree(arg);
    else
      e->args.items[kept++] = arg;
  }
  e->args.count = kept;
}

static int isAssembly(const char *path) {
  const char *dot = strrchr(path, '.');
  return dot && (strcmp(dot, ".s") == 0 || strcmp(dot, ".S") == 0 || strcmp(dot, ".asm") == 0);
}

/** @brief One element of the array. 0 when it isn't a compile command clangd has a use for. */
static int entryRead(const cJSON *obj, const char *dir, const int windows, CompileEntry *e) {
  const cJSON *directory = cJSON_GetObjectItem(obj, "directory");
  const cJSON *file = cJSON_GetObjectItem(obj, "file");
  const cJSON *command = cJSON_GetObjectItem(obj, "command");
  const cJSON *arguments = cJSON_GetObjectItem(obj, "arguments");
  const cJSON *item;
  memset(e, 0, sizeof(*e));
  if (!cJSON_IsString(file))
    return 0;
  e->directory = compilePath(dir, cJSON_IsString(directory) ? directory->valuestring : ".");
  e->file = e->directory ? compilePath(e->directory, file->valuestring) : NULL;
  if (cJSON_IsArray(arguments)) {
    cJSON_ArrayForEach(item, arguments) {
      if (cJSON_IsString(item))
        argsTake(&e->args, gstrdup(item->valuestring));
    }
  } else if (cJSON_IsString(command))
    compileArgsSplit(command->valuestring, windows, &e->args);
  if (!e->file || e->args.count == 0 || isAssembly(e->file)) {
    entryFree(e);
    return 0;
  }
  dropLauncher(&e->args);
  expandResponseFiles(e, windows);
  dropFile(e, file->valuestring);
  return 1;
}

static int compareEntries(const void *a, const void *b) {
  const CompileEntry *x = (const CompileEntry *)a;
  const CompileEntry *y = (const CompileEntry *)b;
  const int c = strcmp(x->file, y->file);
  return c ? c : x->order - y->order;
}

int compileDbParse(const char *json, const char *dir, const int windows, CompileDb *out) {
  cJSON *root = cJSON_Parse(json);
  const cJSON *obj;
  int size;
  int kept = 0;
  int i;
  memset(out, 0, sizeof(*out));
  if (!cJSON_IsArray(root)) {
    cJSON_Delete(root);
    return -1;
  }
  size = cJSON_GetArraySize(root);
  out->entries = size ? (CompileEntry *)gcalloc((size_t)size, sizeof(CompileEntry)) : NULL;
  if (out->entries)
    cJSON_ArrayForEach(obj, root) {
      if (entryRead(obj, dir, windows, &out->entries[out->count])) {
        out->entries[out->count].order = out->count;
        out->count++;
      }
    }
  cJSON_Delete(root);

  // A file built into two programs is listed twice: the first counts, as it
  // does for clangd.
  if (out->count > 1)
    qsort(out->entries, (size_t)out->count, sizeof(CompileEntry), compareEntries);
  for (i = 0; i < out->count; i++) {
    if (kept > 0 && strcmp(out->entries[kept - 1].file, out->entries[i].file) == 0)
      entryFree(&out->entries[i]);
    else
      out->entries[kept++] = out->entries[i];
  }
  out->count = kept;
  return out->count;
}

/** @brief How well `candidate`'s command suits `file`: same name, then most directories in common. */
static int closeness(const char *file, const FileKind kind, const char *candidate) {
  const FileKind other = fileKind(candidate);
  const char *file_name = strrchr(file, '/');
  const char *other_name = strrchr(candidate, '/');
  size_t n;
  int score = 0;
  int i;
  for (i = 0; file[i] && file[i] == candidate[i]; i++)
    if (file[i] == '/')
      score++;
  if (file_name && other_name) {
    n = strcspn(file_name, ".");
    if (n == strcspn(other_name, ".") && strncmp(file_name, other_name, n) == 0)
      score += 1000;
  }
  // A C++ file or header wants a C++ command, a C file a C one.
  if (((kind == FILE_CXX || kind == FILE_HXX) && other == FILE_CXX) || (kind == FILE_C && other == FILE_C))
    score += 10000;
  return score;
}

const CompileEntry *compileDbFind(const CompileDb *db, const char *file) {
  const CompileEntry *best = NULL;
  const FileKind kind = fileKind(file);
  int best_score = -1;
  int score;
  int i;
  for (i = 0; i < db->count; i++)
    if (os_path_equal(db->entries[i].file, file))
      return &db->entries[i];
  for (i = 0; i < db->count; i++) {
    score = closeness(file, kind, db->entries[i].file);
    if (score > best_score) {
      best_score = score;
      best = &db->entries[i];
    }
  }
  return best;
}

/** @brief A gcc option clang stops at ("unknown argument"), which says nothing about how the code reads. */
static int isGccOnly(const char *arg) {
  static const char *const exact[] = {"-fcyclomatic-complexity",
                                      "-fno-tree-loop-distribute-patterns",
                                      "-fanalyzer",
                                      "-fconserve-stack",
                                      "-fipa-pta",
                                      "-fno-ipa-sra",
                                      "-fno-reorder-functions",
                                      "-mthumb-interwork",
                                      "-mno-thumb-interwork",
                                      "-mslow-flash-data",
                                      "-mno-sched-prolog",
                                      "-mapcs-frame",
                                      "-mtpcs-frame",
                                      "-mword-relocations",
                                      "-mpoke-function-name",
                                      "-mlongcalls",
                                      NULL};
  static const char *const begins[] = {"-fcallgraph-info", "-specs=", "--specs=", "-mfp16-format=", NULL};
  int i;
  for (i = 0; exact[i]; i++)
    if (strcmp(arg, exact[i]) == 0)
      return 1;
  for (i = 0; begins[i]; i++)
    if (strncmp(arg, begins[i], strlen(begins[i])) == 0)
      return 1;
  return 0;
}

int compileIsCross(const char *compiler) {
  const char *name = nameOf(compiler);
  return (strstr(name, "-gcc") || strstr(name, "-g++") || strstr(name, "-cc") || strstr(name, "-c++")) &&
         !strstr(name, "clang");
}

void compileIncludesParse(const char *output, CompileArgs *out) {
  OsFileInfo info;
  const char *line;
  char *dir;
  char *path;
  size_t n;
  memset(out, 0, sizeof(*out));
  // Each directory is on a line of its own, after a space. The lines around
  // the list are translated, so they aren't looked for.
  for (line = output; *line; line += n + (line[n] != '\0')) {
    n = strcspn(line, "\n");
    if (line[0] != ' ' || n < 2)
      continue;
    dir = (char *)galloc(n);
    if (!dir)
      return;
    memcpy(dir, line + 1, n - 1);
    dir[n - 1] = '\0';
    if (n > 2 && dir[n - 2] == '\r')
      dir[n - 2] = '\0';
    if (os_path_is_absolute(dir) && os_file_info(dir, &info) == 0 && info.is_dir) {
      // gcc's own stddef.h and intrinsics: clang has its own, and can't
      // read gcc's.
      path = utilFormat("%s/stddef.h", dir);
      if (path && os_file_info(path, &info) != 0)
        argsTake(out, utilFormat("-isystem%s", dir));
      gfree(path);
    }
    gfree(dir);
  }
}

cJSON *compileCommandJson(const CompileEntry *entry, const CompileArgs *flags, const CompileArgs *includes,
                          const char *root, const char *file, int cxx) {
  cJSON *out = cJSON_CreateObject();
  cJSON *argv = cJSON_CreateArray();
  const FileKind kind = fileKind(file);
  const int has_compiler = flags->count > 0 && flags->items[0][0] != '-';
  int typed = 0;
  int i;
  if (entry)
    cxx = fileKind(entry->file) == FILE_CXX;
  cJSON_AddStringToObject(out, "workingDirectory", entry ? entry->directory : root);
  cJSON_AddItemToArray(argv, cJSON_CreateString(has_compiler ? flags->items[0]
                                                : entry      ? entry->args.items[0]
                                                : kind == FILE_CXX || kind == FILE_HXX ? "clang++"
                                                                                       : "clang"));
  for (i = 1; entry && i < entry->args.count; i++)
    if (!isGccOnly(entry->args.items[i]))
      cJSON_AddItemToArray(argv, cJSON_CreateString(entry->args.items[i]));
  for (i = has_compiler; i < flags->count; i++) {
    if (strncmp(flags->items[i], "-x", 2) == 0)
      typed = 1;
    if (!isGccOnly(flags->items[i]))
      cJSON_AddItemToArray(argv, cJSON_CreateString(flags->items[i]));
  }
  for (i = 0; includes && i < includes->count; i++)
    cJSON_AddItemToArray(argv, cJSON_CreateString(includes->items[i]));
  // Last, so it wins over an -x of the source this command was made for.
  if (!typed && (kind == FILE_H || kind == FILE_HXX))
    cJSON_AddItemToArray(argv, cJSON_CreateString(cxx || kind == FILE_HXX ? "-xc++-header" : "-xc-header"));
  cJSON_AddItemToArray(argv, cJSON_CreateString(file));
  cJSON_AddItemToObject(out, "compilationCommand", argv);
  return out;
}

/***********************************************************************************************************************
 *
 *                                                 one project, one clangd
 *
 **********************************************************************************************************************/

// What a cross compiler answered.
typedef struct {
  char *question; // its command line
  CompileArgs includes;
} CompilerAnswer;

typedef struct {
  const LspClient *lsp;
  int project; // index into E.projects
  char *key;   // the settings `flags` was made from
  char *stamp; // the database `db` was read from: path, date, size
  int active;  // commands are sent; stays 1 once some were (clangd can't unlearn one)
  CompileArgs flags;
  CompileDb db;
  int next_entry;    // the next of db to send in the background
  ProjectWalk *walk; // without a database: the project's files, being listed
  int listed;
  int cxx; // it has C++ files, so a .h is C++
  CompilerAnswer answers[ASK_MAX];
  int answer_count;
} ProjectCommands;

static ProjectCommands *s_projects = NULL;
static int s_project_count = 0;
static long long s_next_check = 0;

static void clearCommands(ProjectCommands *p) {
  int i;
  for (i = 0; i < p->answer_count; i++) {
    gfree(p->answers[i].question);
    compileArgsFree(&p->answers[i].includes);
  }
  p->answer_count = 0;
  compileArgsFree(&p->flags);
  compileDbFree(&p->db);
  projectWalkClose(p->walk);
  p->walk = NULL;
  p->next_entry = 0;
  p->listed = 0;
}

void lspCompileForget(const LspClient *lsp) {
  int kept = 0;
  int i;
  for (i = 0; i < s_project_count; i++) {
    if (s_projects[i].lsp == lsp) {
      clearCommands(&s_projects[i]);
      gfree(s_projects[i].key);
      gfree(s_projects[i].stamp);
    } else
      s_projects[kept++] = s_projects[i];
  }
  s_project_count = kept;
  if (kept == 0) {
    gfree(s_projects);
    s_projects = NULL;
  }
}

/** @brief clangd under any name: a path to it, clangd-18, xc8-clangd. Only it knows compilationDatabaseChanges. */
static int isClangd(const LspClient *lsp) {
  const char *slash = strrchr(lsp->command, '/');
  return strstr(slash ? slash : lsp->command, "clangd") != NULL;
}

/** @brief COMPILE-FLAGS as arguments: a string is split, a list is taken as it is. 0 when it's neither. */
static int readFlags(const int project, CompileArgs *out) {
  Lisp val;
  memset(out, 0, sizeof(*out));
  if (!projectSettingValue(project, "COMPILE-FLAGS", &val) || !lisp_is_true(val))
    return 1;
  if (lisp_type(val) == LISP_STRING)
    compileArgsSplit(lisp_string(val), 0, out);
  else {
    for (; lisp_is_pair(val) && lisp_type(lisp_car(val)) == LISP_STRING; val = lisp_cdr(val))
      argsTake(out, gstrdup(lisp_string(lisp_car(val))));
    if (!lisp_is_null(val)) {
      compileArgsFree(out);
      return 0;
    }
  }
  compileArgsResolve(out, E.projects[project].root);
  return 1;
}

/**
 * @brief The compile_commands.json to read, in `info` its size and date. NULL: none.
 * @details `*missing` is set to where COMPILE-COMMANDS said it was when it isn't (galloc'd).
 */
static char *findDb(const int project, const int with_flags, OsFileInfo *info, char **missing) {
  static const char *const places[] = {DB_NAME, "build/" DB_NAME, NULL};
  const char *root = E.projects[project].root;
  Lisp val;
  char *path;
  char *inside;
  int i;
  *missing = NULL;
  if (projectSettingValue(project, "COMPILE-COMMANDS", &val) && lisp_type(val) == LISP_STRING) {
    path = compilePath(root, lisp_string(val));
    if (path && os_file_info(path, info) == 0 && info->is_dir) {
      inside = utilFormat("%s/%s", path, DB_NAME);
      gfree(path);
      path = inside;
    }
    if (path && os_file_info(path, info) == 0 && !info->is_dir)
      return path;
    *missing = path;
    return NULL;
  }
  for (i = 0; with_flags && places[i]; i++) {
    path = utilFormat("%s/%s", root, places[i]);
    if (path && os_file_info(path, info) == 0 && !info->is_dir)
      return path;
    gfree(path);
  }
  return NULL;
}

/** @brief Reads the database at `path`. 0 when it can't be. */
static int loadDb(const char *path, CompileDb *out) {
  char *text = readText(path, DB_MAX_BYTES);
  char *dir = gstrdup(path);
  int count = -1;
  memset(out, 0, sizeof(*out));
  if (text && dir) {
    *strrchr(dir, '/') = '\0';
    count = compileDbParse(text, dir, strcmp(os_name(), "windows") == 0, out);
  }
  gfree(dir);
  gfree(text);
  if (count >= 0)
    logInfo("[lsp] %d compile commands from %s", count, path);
  return count >= 0;
}

/** @brief `flags` and what COMPILE-COMMANDS says, as one string to compare. */
static char *settingsKey(const int project, const CompileArgs *flags, const int valid) {
  Lisp val;
  char *key;
  char *grown;
  int i;
  key = utilFormat("%d %s", valid,
                   projectSettingValue(project, "COMPILE-COMMANDS", &val) && lisp_type(val) == LISP_STRING
                       ? lisp_string(val)
                       : "");
  for (i = 0; key && i < flags->count; i++) {
    grown = utilFormat("%s\n%s", key, flags->items[i]);
    gfree(key);
    key = grown;
  }
  return key;
}

/**
 * @brief Reads the project's settings again if they, or the database, changed.
 * @details A database that is gone or half written while the settings are the
 * same is a build directory being configured again: the commands read before
 * stay until there is a new one.
 * @return 1 when there are new commands to send.
 */
static int refresh(ProjectCommands *p) {
  CompileArgs flags;
  CompileDb db;
  OsFileInfo info;
  char *missing;
  char *path;
  char *key;
  char *stamp;
  int same_settings;
  int loaded;
  int changed = 0;
  const int valid = readFlags(p->project, &flags);
  memset(&db, 0, sizeof(db));
  path = findDb(p->project, flags.count > 0 || p->active, &info, &missing);
  key = settingsKey(p->project, &flags, valid);
  stamp = path ? utilFormat("%s %lld %lld", path, (long long)info.mtime, (long long)info.size) : gstrdup("");
  same_settings = p->key && key && strcmp(p->key, key) == 0;
  if (key && stamp && !(same_settings && strcmp(p->stamp, stamp) == 0)) {
    loaded = path && loadDb(path, &db);
    if (loaded || !same_settings || p->db.count == 0) {
      clearCommands(p);
      p->flags = flags;
      p->db = db;
      memset(&flags, 0, sizeof(flags)); // p's now
      if (!valid)
        projectNotice("COMPILE-FLAGS must be a string or a list of strings");
      else if (missing)
        projectNotice("COMPILE-COMMANDS: no %s", missing);
      else if (path && !loaded)
        projectNotice("Can't read compile commands from %s", path);
      // Without a setting, or with only a database that isn't there yet,
      // clangd is left to find its own, unless it was already told otherwise.
      if (p->flags.count > 0 || p->db.count > 0)
        p->active = 1;
      if (p->active && p->db.count == 0) {
        p->walk = projectWalkOpen(E.projects[p->project].root);
        p->cxx = 0;
      }
      changed = p->active;
    }
    gfree(p->key);
    gfree(p->stamp);
    p->key = key;
    p->stamp = stamp;
    key = NULL;
    stamp = NULL;
  }
  compileArgsFree(&flags);
  gfree(key);
  gfree(stamp);
  gfree(path);
  gfree(missing);
  return changed;
}

/** @brief Sends `changes` (path -> command), taking it over. Nothing when it's empty. */
static void sendChanges(const LspClient *lsp, cJSON *changes) {
  cJSON *root;
  cJSON *params;
  cJSON *settings;
  char *msg;
  if (!changes->child) {
    cJSON_Delete(changes);
    return;
  }
  root = cJSON_CreateObject();
  params = cJSON_CreateObject();
  settings = cJSON_CreateObject();
  cJSON_AddStringToObject(root, "jsonrpc", "2.0");
  cJSON_AddStringToObject(root, "method", "workspace/didChangeConfiguration");
  cJSON_AddItemToObject(settings, "compilationDatabaseChanges", changes);
  cJSON_AddItemToObject(params, "settings", settings);
  cJSON_AddItemToObject(root, "params", params);
  msg = cJSON_PrintUnformatted(root);
  if (msg)
    lsp_send(lsp, msg);
  gfree(msg);
  cJSON_Delete(root);
}

/** @brief The options that change which directories gcc searches. */
static int changesIncludes(const char *arg) {
  return strncmp(arg, "-m", 2) == 0 || strncmp(arg, "--sysroot=", 10) == 0 || strncmp(arg, "-specs=", 7) == 0 ||
         strncmp(arg, "--specs=", 8) == 0 || strncmp(arg, "-nostdinc", 9) == 0;
}

/**
 * @brief The directories of the cross compiler `file` is built with, as -isystem flags. NULL: none to add.
 * @details Asked once per compiler and set of machine flags (a libstdc++ has headers per CPU). This waits for the
 * compiler, some 20 ms: without the answer the file would be parsed twice, the first time full of errors.
 */
static const CompileArgs *compilerIncludes(ProjectCommands *p, const CompileEntry *entry, const char *file) {
  const char *compiler = p->flags.count > 0 && p->flags.items[0][0] != '-' ? p->flags.items[0]
                         : entry                                          ? entry->args.items[0]
                                                                          : "";
  const FileKind kind = fileKind(entry ? entry->file : file);
  const char *dir = entry ? entry->directory : E.projects[p->project].root;
  CompileArgs argv = {NULL, 0};
  CompilerAnswer *a;
  OsFileInfo info;
  char *question = NULL;
  char *output;
  char *grown;
  int exit_status = -1;
  int i;
  // Only for a trusted project: its files name the program run here.
  if (!compileIsCross(compiler) || !E.projects[p->project].trusted)
    return NULL;
  argsTake(&argv, strpbrk(compiler, "/\\") ? compilePath(dir, compiler) : gstrdup(compiler));
  for (i = 1; entry && i < entry->args.count; i++)
    if (changesIncludes(entry->args.items[i]))
      argsTake(&argv, gstrdup(entry->args.items[i]));
  for (i = 0; i < p->flags.count; i++)
    if (changesIncludes(p->flags.items[i]))
      argsTake(&argv, gstrdup(p->flags.items[i]));
  argsTake(&argv, gstrdup(kind == FILE_CXX || kind == FILE_HXX || (kind == FILE_H && p->cxx) ? "-xc++" : "-xc"));
  argsTake(&argv, gstrdup("-E"));
  argsTake(&argv, gstrdup("-v"));
  argsTake(&argv, gstrdup("-"));
  question = gstrdup("");
  for (i = 0; question && i < argv.count; i++) {
    grown = utilFormat("%s%s ", question, argv.items[i]);
    gfree(question);
    question = grown;
  }
  for (i = 0; question && i < p->answer_count && strcmp(p->answers[i].question, question) != 0; i++)
    ;
  if (!question || (i == p->answer_count && i == ASK_MAX)) {
    gfree(question);
    compileArgsFree(&argv);
    return NULL;
  }
  a = &p->answers[i];
  if (i < p->answer_count) {
    gfree(question);
    compileArgsFree(&argv);
    return &a->includes;
  }

  p->answer_count++;
  a->question = question;
  memset(&a->includes, 0, sizeof(a->includes));
  if (os_file_info(dir, &info) != 0 || !info.is_dir)
    dir = NULL;
  if (argsEnd(&argv)) {
    output = runArgvCaptureIn(argv.items, dir, ASK_TIMEOUT_MS, 256 * 1024, &exit_status);
    if (output)
      compileIncludesParse(output, &a->includes);
    gfree(output);
  }
  compileArgsFree(&argv);
  if (exit_status != 0)
    projectNotice("%s doesn't run: clangd won't find its headers", compiler);
  else
    logInfo("[lsp] %d include directories from %s", a->includes.count, question);
  return &a->includes;
}

static void addEntry(ProjectCommands *p, cJSON *changes, const CompileEntry *entry, const char *file) {
  cJSON_AddItemToObject(changes, file,
                        compileCommandJson(entry, &p->flags, compilerIncludes(p, entry, file),
                                           E.projects[p->project].root, file, p->cxx));
}

static void addFile(ProjectCommands *p, cJSON *changes, const char *file) {
  addEntry(p, changes, compileDbFind(&p->db, file), file);
}

static void addBuffer(ProjectCommands *p, cJSON *changes, const struct buffer_t *buf) {
  char uri[OS_PATH_MAX + 8];
  char path[OS_PATH_MAX];
  // The path as clangd will read it from the URI.
  if (lspBufferUri(buf, uri, sizeof(uri)) && lspUriToPath(uri, path, sizeof(path)))
    addFile(p, changes, path);
}

/** @brief The project's files clangd already has open: they're reparsed with their new command. */
static void sendOpenBuffers(ProjectCommands *p) {
  cJSON *changes = cJSON_CreateObject();
  const struct buffer_t *b = E.buffers;
  int first;
  if (b) {
    first = b->buffer_id;
    do {
      if (b->type == FILE_BUFF && b->b_lsp_open && b->project == p->project + 1 &&
          lspClientForBuffer((struct buffer_t *)b) == p->lsp)
        addBuffer(p, changes, b);
      b = b->next;
    } while (b->buffer_id != first);
  }
  sendChanges(p->lsp, changes);
}

static ProjectCommands *commandsFor(const LspClient *lsp, const int project) {
  ProjectCommands *grown;
  int i;
  for (i = 0; i < s_project_count; i++)
    if (s_projects[i].lsp == lsp && s_projects[i].project == project)
      return &s_projects[i];
  grown = (ProjectCommands *)grealloc(s_projects, (size_t)(s_project_count + 1) * sizeof(ProjectCommands));
  if (!grown)
    return NULL;
  s_projects = grown;
  memset(&grown[s_project_count], 0, sizeof(ProjectCommands));
  grown[s_project_count].lsp = lsp;
  grown[s_project_count].project = project;
  return &grown[s_project_count++];
}

void lspCompileBeforeOpen(LspClient *lsp, const struct buffer_t *buf) {
  ProjectCommands *p;
  cJSON *changes;
  if (!isClangd(lsp) || buf->project <= 0 || E.projects[buf->project - 1].removed)
    return;
  p = commandsFor(lsp, buf->project - 1);
  if (!p)
    return;
  if (refresh(p))
    sendOpenBuffers(p);
  if (!p->active)
    return;
  changes = cJSON_CreateObject();
  addBuffer(p, changes, buf);
  sendChanges(lsp, changes);
}

/** @brief The next few files nobody opened, for clangd to index. */
static void sendSome(ProjectCommands *p) {
  const long long deadline = os_monotonic_ms() + WALK_SLICE_MS;
  const char *root = E.projects[p->project].root;
  const CompileEntry *e;
  cJSON *changes;
  char rel[OS_PATH_MAX];
  char *path;
  FileKind kind;
  int found;
  int n = 0;
  if (!p->walk && p->next_entry >= p->db.count)
    return;
  changes = cJSON_CreateObject();
  for (; p->next_entry < p->db.count && n < BATCH_FILES; n++) {
    e = &p->db.entries[p->next_entry++];
    addEntry(p, changes, e, e->file);
  }
  while (p->walk && n < BATCH_FILES && os_monotonic_ms() < deadline) {
    found = projectWalkNext(p->walk, rel, sizeof(rel));
    if (found < 0 || p->listed >= MAX_LISTED_FILES) {
      projectWalkClose(p->walk);
      p->walk = NULL;
      logInfo("[lsp] compile flags for %d files of %s", p->listed, root);
      if (p->cxx) // the headers opened before that was known
        sendOpenBuffers(p);
      break;
    }
    // Headers are indexed through the files that include them.
    kind = found ? fileKind(rel) : FILE_OTHER;
    if (kind != FILE_C && kind != FILE_CXX)
      continue;
    p->cxx |= kind == FILE_CXX;
    path = utilFormat("%s/%s", root, rel);
    if (path)
      addFile(p, changes, path);
    gfree(path);
    p->listed++;
    n++;
  }
  sendChanges(p->lsp, changes);
}

void lspCompileTick(void) {
  const long long now = os_monotonic_ms();
  const int check = now >= s_next_check;
  int i;
  if (check)
    s_next_check = now + CHECK_INTERVAL_MS;
  for (i = 0; i < s_project_count; i++) {
    if (s_projects[i].lsp->state != LSP_READY || E.projects[s_projects[i].project].removed)
      continue;
    if (check && refresh(&s_projects[i]))
      sendOpenBuffers(&s_projects[i]);
    sendSome(&s_projects[i]);
  }
}
