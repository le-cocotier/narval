/**
 * @file test_compile.c
 * @brief Unit tests for the build-output parser (compile_parse.c): the
 * locations the build/task runner turns into jump targets, their severity,
 * make's directory lines and the column mapping.
 * @details The file system is a list of pretend files, so the canned output
 * of gcc, rustc, node, eslint, go, python... can be fed as it was printed.
 */

#include "test.h"
#include "project/compile_parse.h"

#include <string.h>

// The pretend project: what exists, as /p/<name>.
static const char *FILES[] = {"main.c",      "src/util.c", "src/util.h", "Makefile",
                              "src/main.rs", "app.js",     "main_test.go",
                              "lib/app.py",  "web/index.php", "a b.c",    "x.pl",
                              "src/app.ts",  NULL};

static int resolve(const char *printed, const int allow_suffix, char *out,
                   const size_t out_size, void *ctx) {
  const char *name = printed;
  int i;
  (void)ctx;
  if (strncmp(name, "/p/", 3) == 0)
    name += 3;
  else if (strncmp(name, "./", 2) == 0)
    name += 2;
  else if (strncmp(name, "../src/", 7) == 0)
    name += 3;
  else if (strncmp(name, "C:\\p\\", 5) == 0)
    name += 5;
  else if (strncmp(name, "C:/p/", 5) == 0)
    name += 5;
  for (i = 0; FILES[i]; i++)
    if (strcmp(FILES[i], name) == 0 ||
        (allow_suffix && strchr(FILES[i], '/') && strrchr(FILES[i], '/') &&
         strcmp(strrchr(FILES[i], '/') + 1, name) == 0 && !strchr(name, '/'))) {
      snprintf(out, out_size, "/p/%s", FILES[i]);
      return 1;
    }
  return 0;
}

static CompileParser g_parser;

static CompileLine parse(const char *line) {
  CompileLine out;
  compileParseLine(&g_parser, line, resolve, NULL, &out);
  return out;
}

#define CHECK_LOC(text, file, row, column, sev)                                \
  do {                                                                         \
    CompileLine l_ = parse(text);                                              \
    CHECK(l_.has_location);                                                    \
    CHECK_STR(l_.path, file);                                                  \
    CHECK_INT(l_.line, row);                                                   \
    CHECK_INT(l_.col, column);                                                 \
    CHECK_INT(l_.severity, sev);                                               \
  } while (0)

static void testGnu(void) {
  CompileLine l;
  compileParserInit(&g_parser);
  CHECK_LOC("main.c:12:5: error: 'x' undeclared (first use in this function)", "/p/main.c", 12, 5,
            COMPILE_SEV_ERROR);
  CHECK_LOC("./src/util.c:7:1: warning: unused variable 'y' [-Wunused-variable]", "/p/src/util.c",
            7, 1, COMPILE_SEV_WARNING);
  CHECK_LOC("src/util.h:3:9: note: previous definition is here", "/p/src/util.h", 3, 9,
            COMPILE_SEV_NOTE);
  CHECK_LOC("main.c:9: fatal error: nope.h: No such file or directory", "/p/main.c", 9, 0,
            COMPILE_SEV_ERROR);
  // French gcc: "erreur :" and "attention :" (a no-break space before the colon).
  CHECK_LOC("main.c:12:5: erreur : « x » non déclaré", "/p/main.c", 12, 5, COMPILE_SEV_ERROR);
  CHECK_LOC("main.c:12:5: attention\xC2\xA0: variable inutilisée", "/p/main.c", 12, 5,
            COMPILE_SEV_WARNING);
  CHECK_LOC("main.c:12:5: erreur fatale : x.h : Aucun fichier", "/p/main.c", 12, 5,
            COMPILE_SEV_ERROR);
  // Without a word: an error (the linker, go test, pytest).
  CHECK_LOC("main.c:20: undefined reference to `foo'", "/p/main.c", 20, 0, COMPILE_SEV_ERROR);
  CHECK_LOC("main_test.go:14:2: undefined: x", "/p/main_test.go", 14, 2, COMPILE_SEV_ERROR);
  CHECK_LOC("lib/app.py:5: AssertionError", "/p/lib/app.py", 5, 0, COMPILE_SEV_ERROR);
  // The column is gcc's only with a severity word.
  l = parse("main.c:12:5: error: x");
  CHECK(l.tab8);
  CHECK(l.counted);
  l = parse("main_test.go:14:2: undefined: x");
  CHECK(!l.tab8);
  // gcc's include chain: notes.
  CHECK_LOC("In file included from main.c:3,", "/p/main.c", 3, 0, COMPILE_SEV_NOTE);
  CHECK_LOC("                 from src/util.c:9:", "/p/src/util.c", 9, 0, COMPILE_SEV_NOTE);
  l = parse("In file included from main.c:3,");
  CHECK(!l.counted);
  // ninja and make: the failing rule is a note.
  CHECK_LOC("make: *** [Makefile:3: all] Error 1", "/p/Makefile", 3, 0, COMPILE_SEV_NOTE);
  CHECK_LOC("make[2]: *** [Makefile:12: out/x.o] Error 2", "/p/Makefile", 12, 0, COMPILE_SEV_NOTE);
  CHECK_LOC("Makefile:5: *** missing separator.  Stop.", "/p/Makefile", 5, 0, COMPILE_SEV_ERROR);
  // A file that doesn't exist is no location.
  l = parse("nothere.c:12:5: error: x");
  CHECK(!l.has_location);
  CHECK_INT(l.severity, COMPILE_SEV_ERROR); // still an error line
  // A time of day is not one.
  l = parse("12:30:45: started");
  CHECK(!l.has_location);
}

static void testOtherTools(void) {
  CompileLine l;
  compileParserInit(&g_parser);
  // rustc: the header says what the arrow is.
  l = parse("error[E0308]: mismatched types");
  CHECK(!l.has_location);
  CHECK_INT(l.severity, COMPILE_SEV_ERROR);
  CHECK(l.counted);
  CHECK_LOC("  --> src/main.rs:4:5", "/p/src/main.rs", 4, 5, COMPILE_SEV_ERROR);
  l = parse("  --> src/main.rs:4:5");
  CHECK(!l.counted);
  CHECK(!l.tab8);
  l = parse("warning: unused variable: `x`");
  CHECK_INT(l.severity, COMPILE_SEV_WARNING);
  CHECK_LOC("   --> src/main.rs:9:9", "/p/src/main.rs", 9, 9, COMPILE_SEV_WARNING);
  l = parse("  = note: `#[warn(unused_variables)]` on by default");
  CHECK_INT(l.severity, COMPILE_SEV_NOTE);
  CHECK_LOC("thread 'main' panicked at src/main.rs:12:5:", "/p/src/main.rs", 12, 5,
            COMPILE_SEV_ERROR);
  // MSVC and tsc: path(line,col).
  CHECK_LOC("main.c(12): error C2065: 'x': undeclared identifier", "/p/main.c", 12, 0,
            COMPILE_SEV_ERROR);
  CHECK_LOC("src/app.ts(7,13): error TS2322: Type 'string' is not assignable.", "/p/src/app.ts",
            7, 13, COMPILE_SEV_ERROR);
  CHECK_LOC("C:\\p\\main.c(30): warning C4996: 'strcpy': deprecated", "/p/main.c", 30, 0,
            COMPILE_SEV_WARNING);
  CHECK_LOC("C:/p/src/util.c:8:3: error: x", "/p/src/util.c", 8, 3, COMPILE_SEV_ERROR);
  // Python.
  CHECK_LOC("  File \"lib/app.py\", line 12, in <module>", "/p/lib/app.py", 12, 0,
            COMPILE_SEV_ERROR);
  CHECK_LOC("\"main.c\", line 14: warning: x", "/p/main.c", 14, 0, COMPILE_SEV_WARNING);
  CHECK_LOC("  File \"a b.c\", line 3", "/p/a b.c", 3, 0, COMPILE_SEV_ERROR);
  // PHP and Perl.
  CHECK_LOC("PHP Parse error:  syntax error, unexpected '}' in /p/web/index.php on line 3",
            "/p/web/index.php", 3, 0, COMPILE_SEV_ERROR);
  CHECK_LOC("syntax error at x.pl line 4, near \"}\"", "/p/x.pl", 4, 0, COMPILE_SEV_ERROR);
  CHECK_LOC("#0 /p/web/index.php(12): foo()", "/p/web/index.php", 12, 0, COMPILE_SEV_ERROR);
  // Node: the header line, the frames (notes), a file:// URL.
  CHECK_LOC("/p/app.js:12", "/p/app.js", 12, 0, COMPILE_SEV_ERROR);
  CHECK_LOC("    at Object.<anonymous> (/p/app.js:12:5)", "/p/app.js", 12, 5, COMPILE_SEV_NOTE);
  CHECK_LOC("    at /p/app.js:3:9", "/p/app.js", 3, 9, COMPILE_SEV_NOTE);
  CHECK_LOC("    at file:///p/app.js:7:1", "/p/app.js", 7, 1, COMPILE_SEV_NOTE);
  l = parse("    at node:internal/modules/cjs/loader:1228:14");
  CHECK(!l.has_location);
  // eslint: the file on a line of its own, then its problems.
  compileParserInit(&g_parser);
  l = parse("/p/app.js");
  CHECK(!l.has_location);
  CHECK_LOC("  3:7  error  'x' is not defined  no-undef", "/p/app.js", 3, 7, COMPILE_SEV_ERROR);
  CHECK_LOC("  10:1  warning  Unexpected console statement  no-console", "/p/app.js", 10, 1,
            COMPILE_SEV_WARNING);
  l = parse("");
  l = parse("  3:7  error  'x' is not defined  no-undef");
  CHECK(!l.has_location); // the heading is forgotten after a blank line
  // go test names its files bare: the resolver matches the suffix.
  CHECK_LOC("    util.c:4: x", "/p/src/util.c", 4, 0, COMPILE_SEV_ERROR);
}

static void testPlainSeverity(void) {
  CompileLine l;
  compileParserInit(&g_parser);
  l = parse("ld: error: undefined symbol: foo");
  CHECK_INT(l.severity, COMPILE_SEV_ERROR);
  CHECK(l.counted);
  l = parse("clang: error: linker command failed with exit code 1 (use -v to see invocation)");
  CHECK_INT(l.severity, COMPILE_SEV_ERROR);
  l = parse("ld: warning: object file was built for newer macOS version");
  CHECK_INT(l.severity, COMPILE_SEV_WARNING);
  l = parse("make: *** [all] Error 2");
  CHECK_INT(l.severity, COMPILE_SEV_NOTE);
  CHECK(!l.counted);
  l = parse("Error 1");
  CHECK_INT(l.severity, COMPILE_SEV_NONE);
  l = parse("Compiling widgets v0.2.0");
  CHECK_INT(l.severity, COMPILE_SEV_NONE);
  l = parse("errors were found in the file");
  CHECK_INT(l.severity, COMPILE_SEV_NONE);
  l = parse("Warning: something odd");
  CHECK_INT(l.severity, COMPILE_SEV_WARNING);
  l = parse("PHP Fatal error:  Uncaught Exception");
  CHECK_INT(l.severity, COMPILE_SEV_ERROR);
  l = parse("note: expanded from macro 'X'");
  CHECK_INT(l.severity, COMPILE_SEV_NOTE);
  l = parse("gcc: erreur : x.c : Aucun fichier ou dossier de ce type");
  CHECK_INT(l.severity, COMPILE_SEV_ERROR);
}

static void testDirectories(void) {
  char dir[256];
  CHECK_INT(compileParseDirectory("make[1]: Entering directory '/home/me/proj/build'", dir, sizeof(dir)), 1);
  CHECK_STR(dir, "/home/me/proj/build");
  CHECK_INT(compileParseDirectory("make[1]: Leaving directory '/home/me/proj/build'", dir, sizeof(dir)), -1);
  CHECK_STR(dir, "/home/me/proj/build");
  CHECK_INT(compileParseDirectory("ninja: Entering directory `build'", dir, sizeof(dir)), 1);
  CHECK_STR(dir, "build");
  CHECK_INT(compileParseDirectory("make[1] : on entre dans le répertoire « /tmp/x y »", dir, sizeof(dir)), 1);
  CHECK_STR(dir, "/tmp/x y");
  CHECK_INT(compileParseDirectory("make[1] : on quitte le répertoire «\xC2\xA0/tmp/x\xC2\xA0»", dir, sizeof(dir)), -1);
  CHECK_STR(dir, "/tmp/x");
  CHECK_INT(compileParseDirectory("make: Entering directory \"/a b\"", dir, sizeof(dir)), 1);
  CHECK_STR(dir, "/a b");
  CHECK_INT(compileParseDirectory("main.c:3:1: error: Entering directory", dir, sizeof(dir)), 0);
  CHECK_INT(compileParseDirectory("nothing here", dir, sizeof(dir)), 0);
}

static void testColumns(void) {
  // No tab, no multi-byte character: the column minus one.
  CHECK_INT(compileColumnToIndex(NULL, 5, 1, 0, 4), 4);
  CHECK_INT(compileColumnToIndex(NULL, 0, 1, 0, 4), 0);
  CHECK_INT(compileColumnToIndex(NULL, 1, 1, 0, 4), 0);
  // "\tfoo(bar);" gcc says column 9 for 'f' (tab = columns 1..8), the
  // buffer expanded the tab to 4 spaces: 'f' is at index 4.
  CHECK_INT(compileColumnToIndex("\tfoo(bar);", 9, 1, 0, 4), 4);
  CHECK_INT(compileColumnToIndex("\tfoo(bar);", 12, 1, 0, 4), 7); // the '('
  // A tool that counts the tab as one column: column 2 is the 'f'.
  CHECK_INT(compileColumnToIndex("\tfoo(bar);", 2, 0, 0, 4), 4);
  CHECK_INT(compileColumnToIndex("\tfoo(bar);", 5, 0, 0, 4), 7);
  // Tab width 8 in the editor: the same index either way.
  CHECK_INT(compileColumnToIndex("\tfoo", 9, 1, 0, 8), 8);
  CHECK_INT(compileColumnToIndex("\tfoo", 2, 0, 0, 8), 8);
  // After text: "ab\tc": 'c' is gcc column 9, index 2 + (4 - 2) = 4 with tab 4.
  CHECK_INT(compileColumnToIndex("ab\tc", 9, 1, 0, 4), 4);
  // A column inside a tab's span can't be display columns: counted as characters.
  CHECK_INT(compileColumnToIndex("\t\tx", 3, 1, 0, 4), 8);
  // Multi-byte: é is 2 bytes. Characters: column 4 is the third character.
  CHECK_INT(compileColumnToIndex("\xC3\xA9\xC3\xA9x", 3, 0, 0, 4), 2);
  // As bytes (clang): column 5 is after two 2-byte characters.
  CHECK_INT(compileColumnToIndex("\xC3\xA9\xC3\xA9x", 5, 0, 1, 4), 2);
  // Past the end of the line: the column minus one anyway.
  CHECK_INT(compileColumnToIndex("ab", 9, 1, 0, 4), 8);
}

int main(void) {
  testInit();
  testGnu();
  testOtherTools();
  testPlainSeverity();
  testDirectories();
  testColumns();
  return testDone();
}
