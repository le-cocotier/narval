/**
 * @file lisp_impl.c
 * @brief The Lisp interpreter: the implementation half of the vendored lisp.h and lisp_lib.h.
 * @details Both are single-header libraries: the implementation is compiled
 * in whichever file defines LISP_IMPLEMENTATION before including them, and
 * that is this one, so the rest of the editor sees only the declarations.
 *
 * It lives alone for two reasons. The interpreter's code mixes declarations
 * and statements, which -Wdeclaration-after-statement (meson.build) would
 * flag a hundred times, so it is built as its own library, narval-lisp,
 * without that warning. And its implementation defines names (a TokenType
 * among them) that clash with the editor's own, which used to keep init.c
 * from including syntax_highlighter.h.
 */

// What the implementation uses from the C library, which lisp.h does not
// include itself (the editor's own files get these from their other headers).
#include <stdlib.h>
#include <string.h>

#define LISP_IMPLEMENTATION
#include "../include/lisp.h"
#include "../include/lisp_lib.h"
