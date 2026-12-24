/**
 * @file test_lsp_compile.c
 * @brief Unit tests for the compile commands sent to clangd (lsp_compile.c):
 * splitting flags, reading compile_commands.json, the command of each file.
 * The protocol side is the pty tests project-compile-flags*.
 */

#include "test.h"
#include "base/galloc.h"
#include "lsp/lsp_compile.h"
#include "os/os.h"

// The arguments joined with "|".
static const char *joinArgs(const CompileArgs *args) {
  static char out[1024];
  int i;
  out[0] = '\0';
  for (i = 0; i < args->count; i++) {
    if (i)
      strcat(out, "|");
    strcat(out, args->items[i]);
  }
  return out;
}

static void checkSplit(const char *line, const int windows, const char *expected) {
  CompileArgs args;
  CHECK(compileArgsSplit(line, windows, &args));
  CHECK_STR(joinArgs(&args), expected);
  compileArgsFree(&args);
}

static void testSplit(void) {
  checkSplit("", 0, "");
  checkSplit("  -Iinc \t-DX=1\n-Wall ", 0, "-Iinc|-DX=1|-Wall");
  checkSplit("\"-Imy dir\" '-DS=\"a b\"' -Ia\\ b", 0, "-Imy dir|-DS=\"a b\"|-Ia b");
  checkSplit("-DS=\\\"x\\\" -DT=\"\\\"y\\\"\" ''", 0, "-DS=\"x\"|-DT=\"y\"|");
  checkSplit("\"unclosed quote", 0, "unclosed quote");
  // Windows keeps its backslashes.
  checkSplit("C:\\gcc\\gcc.exe \"-IC:\\my dir\" -DS=\\\"x\\\"", 1, "C:\\gcc\\gcc.exe|-IC:\\my dir|-DS=\"x\"");
}

static void checkPath(const char *dir, const char *path, const char *expected) {
  char *made = compilePath(dir, path);
  CHECK_STR(made, expected);
  gfree(made);
}

static void testPaths(void) {
  CompileArgs args;
  checkPath("/p/build", "../src/a.c", "/p/src/a.c");
  checkPath("/p", "./a//b/./c.c", "/p/a/b/c.c");
  checkPath("/p", ".", "/p");
  checkPath("/p", "../../..", "/");
  checkPath("/p", "/q/../r/", "/r");

  CHECK(compileArgsSplit("-Iinc -I inc2 -isystem ../sys -isystemsys -I/abs -include cfg.h --sysroot=sr -I. "
                         "-DP=inc -std=c11 -I",
                         0, &args));
  compileArgsResolve(&args, "/p");
  CHECK_STR(joinArgs(&args), "-I/p/inc|-I|/p/inc2|-isystem|/sys|-isystem/p/sys|-I/abs|-include|/p/cfg.h|"
                             "--sysroot=/p/sr|-I/p|-DP=inc|-std=c11|-I");
  compileArgsFree(&args);
}

static void checkCommand(const CompileDb *db, const char *flags, const char *file, const int cxx,
                         const char *directory, const char *expected) {
  CompileArgs args;
  CompileArgs got = {NULL, 0};
  char *items[32];
  cJSON *json;
  const cJSON *item;
  CHECK(compileArgsSplit(flags, 0, &args));
  json = compileCommandJson(db ? compileDbFind(db, file) : NULL, &args, "/p", file, cxx);
  CHECK_STR(cJSON_GetObjectItem(json, "workingDirectory")->valuestring, directory);
  got.items = items;
  cJSON_ArrayForEach(item, cJSON_GetObjectItem(json, "compilationCommand")) items[got.count++] = item->valuestring;
  CHECK_STR(joinArgs(&got), expected);
  cJSON_Delete(json);
  compileArgsFree(&args);
}

static void testFlagsOnly(void) {
  checkCommand(NULL, "-I/p/inc -DX", "/p/a.c", 0, "/p", "clang|-I/p/inc|-DX|/p/a.c");
  checkCommand(NULL, "-DX", "/p/a.cpp", 0, "/p", "clang++|-DX|/p/a.cpp");
  // A header is C unless the project has C++, or the flags say what it is.
  checkCommand(NULL, "-DX", "/p/a.h", 0, "/p", "clang|-DX|-xc-header|/p/a.h");
  checkCommand(NULL, "-DX", "/p/a.h", 1, "/p", "clang|-DX|-xc++-header|/p/a.h");
  checkCommand(NULL, "-xobjective-c", "/p/a.h", 0, "/p", "clang|-xobjective-c|/p/a.h");
  checkCommand(NULL, "-DX", "/p/a.hpp", 0, "/p", "clang++|-DX|-xc++-header|/p/a.hpp");
  checkCommand(NULL, "arm-none-eabi-gcc -mthumb", "/p/a.c", 0, "/p", "arm-none-eabi-gcc|-mthumb|/p/a.c");
}

static void testDatabase(void) {
  // Meson's shape: relative to the build directory. The second a.c is another
  // program built from the same file; the last ones aren't usable.
  static const char *json =
      "[{\"directory\":\"/p/build\",\"command\":\"cc -I../inc -DS=\\\\\\\"v\\\\\\\" -o a.o -c ../src/a.c\","
      "\"file\":\"../src/a.c\"},"
      "{\"directory\":\"/p/build\",\"command\":\"cc -DSECOND -c ../src/a.c\",\"file\":\"../src/a.c\"},"
      "{\"directory\":\"/p/build\",\"arguments\":[\"c++\",\"-std=c++17\",\"--\",\"/p/gui/w.cpp\"],"
      "\"file\":\"/p/gui/w.cpp\"},"
      "{\"directory\":\"/p/build\",\"command\":\"cc -DLIB -c /p/lib/b.c\",\"file\":\"/p/lib/b.c\"},"
      "{\"directory\":\"/p/build\",\"command\":\"cc x.c\"},{\"file\":\"y.c\"},7]";
  CompileDb db;
  CHECK_INT(compileDbParse(json, "/p/build", 0, &db), 3);
  checkCommand(&db, "", "/p/src/a.c", 0, "/p/build", "cc|-I../inc|-DS=\"v\"|-o|a.o|-c|/p/src/a.c");
  checkCommand(&db, "-DX", "/p/gui/w.cpp", 0, "/p/build", "c++|-std=c++17|-DX|/p/gui/w.cpp");
  checkCommand(&db, "clang-18 -DX", "/p/lib/b.c", 0, "/p/build", "clang-18|-DLIB|-c|-DX|/p/lib/b.c");
  // Not listed: a header takes the command of the closest source (the same
  // name, else the same directory), a new file too.
  checkCommand(&db, "", "/p/inc/b.h", 0, "/p/build", "cc|-DLIB|-c|-xc-header|/p/inc/b.h");
  checkCommand(&db, "", "/p/lib/other.h", 0, "/p/build", "cc|-DLIB|-c|-xc-header|/p/lib/other.h");
  checkCommand(&db, "", "/p/gui/x.h", 0, "/p/build", "c++|-std=c++17|-xc++-header|/p/gui/x.h");
  checkCommand(&db, "", "/p/lib/new.c", 0, "/p/build", "cc|-DLIB|-c|/p/lib/new.c");
  compileDbFree(&db);

  CHECK_INT(compileDbParse("[]", "/p", 0, &db), 0);
  CHECK(compileDbFind(&db, "/p/a.c") == NULL);
  compileDbFree(&db);
  CHECK_INT(compileDbParse("{\"a\":1}", "/p", 0, &db), -1);
  CHECK_INT(compileDbParse("[{\"file\":", "/p", 0, &db), -1);
}

int main(void) {
  testInit();
  testSplit();
  testPaths();
  testFlagsOnly();
  testDatabase();
  return testDone();
}
