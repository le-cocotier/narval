#ifndef NARVAL_COMPILE_PARSE_H_
#define NARVAL_COMPILE_PARSE_H_

/**
 * @file compile_parse.h
 * @brief Finding "file:line:col" locations and error/warning/note severity in
 * the output of a build or task, line by line.
 * @details Pure text work with no editor state: the file system is reached only
 * through a callback, so the unit test feeds canned output from gcc, clang,
 * rustc, node, eslint, go, python... and a list of pretend files. compile.c
 * resolves paths for real (current directory, make's "Entering directory",
 * a unique match among the project's files).
 */

#include <stddef.h>

typedef enum {
  COMPILE_SEV_NONE = 0,
  COMPILE_SEV_ERROR,
  COMPILE_SEV_WARNING,
  COMPILE_SEV_NOTE,
} CompileSeverity;

#define COMPILE_PATH_MAX 4096

/**
 * @brief Turns the path as a tool printed it into the file it names.
 * @details Called with candidate paths while a line is searched, so it must be
 * cheap for the ones that aren't files. `allow_suffix` is 0 for a guess that
 * is only a path by its looks (an eslint heading) and 1 for a location
 * written as "name:12": the resolver may then look for a unique file of the
 * project that ends with the name.
 * @return 1 and the file's absolute path in `out`; 0 if there is no such file.
 */
typedef int (*CompileResolve)(const char *printed, int allow_suffix, char *out,
                              size_t out_size, void *ctx);

typedef struct {
  // eslint-style output: a file's name on a line of its own, its problems
  // ("  12:5  error  msg") below it.
  char heading[COMPILE_PATH_MAX];
  // rustc: "error[E0308]: ..." says what the "--> src/main.rs:4:5" under it is.
  CompileSeverity header_severity;
} CompileParser;

typedef struct {
  // The line holds a location of a file that exists.
  int has_location;
  char path[COMPILE_PATH_MAX]; // absolute, as the resolver answered
  int line;                    // 1-based
  int col;                     // 1-based as printed; 0: none
  // "path:line:col: severity:", the form gcc prints, whose column counts a
  // tab as up to the next multiple of 8 (clang's and most tools' count it as one).
  int tab8;
  // Of the line: what colours it, and what the error and warning totals count.
  CompileSeverity severity;
  // An error or warning that adds to the totals (not a note, not a rustc
  // "-->" line whose "error[...]" header above it was counted already).
  int counted;
  // Where the message starts in the line (past the location and its colon).
  int message;
} CompileLine;

void compileParserInit(CompileParser *p);

/**
 * @brief Reads one line of output (no newline, no escape sequences, no tabs).
 * @return 1 if it holds a location of an existing file (`out->has_location`).
 * `out->severity` is filled either way: a line saying "error: ..." with no
 * location, or "make: *** [..] Error 1", is classified too.
 */
int compileParseLine(CompileParser *p, const char *line, CompileResolve resolve,
                     void *ctx, CompileLine *out);

/**
 * @brief make's and ninja's "Entering directory 'x'" / "Leaving directory 'x'",
 * also in French ("on entre dans le répertoire « x »").
 * @return +1 entering, -1 leaving, 0 not such a line; the directory in `dir`.
 */
int compileParseDirectory(const char *line, char *dir, size_t dir_size);

/**
 * @brief How `col` (1-based, as a tool printed it) becomes a character index
 * in the buffer's row, whose tabs were expanded to `tab_length` columns.
 * @param raw The source line before tab expansion (or its start, at least up
 * to the column); NULL when it holds no tab and no multi-byte character.
 * @param tab8 The tool counts a tab as up to the next multiple of 8 columns
 * (gcc); otherwise it counts characters, or bytes with `bytes`.
 * @return the index; 0 for no column.
 */
int compileColumnToIndex(const char *raw, int col, int tab8, int bytes, int tab_length);

#endif // NARVAL_COMPILE_PARSE_H_
