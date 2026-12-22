#ifndef PROJECT_FILES_H_
#define PROJECT_FILES_H_

#include <stddef.h>

// ─── Walking a project ──────────────────────────────────────────────────────
// Shared by the file finder and project search: is a directory in a git
// work tree, and every file under one that isn't. Both work the same way
// on every platform — git when it's a repository, this walker otherwise.

// Is `root` inside a git work tree? Asks git rather than looking for a
// .git directory, which would get worktrees and submodules wrong.
int projectIsGitRepo(const char *root);

// Called with each file's path relative to the root ("src/main.c") and
// its full path. Return 0 to go on, anything else to stop the walk.
typedef int (*ProjectFileVisitor)(const char *rel_path, const char *full_path, void *ctx);

// Visits every regular file under `root`, skipping the directories nobody
// wants in a project listing (.git, node_modules, build, dist, .narval).
// Returns what the visitor stopped with, or 0.
int projectWalkFiles(const char *root, ProjectFileVisitor visit, void *ctx);

// The same files, one step per call, for work spread over the run loop's
// ticks (the word index, the background search). projectWalkNext() returns
// 1 with a file's relative path in `rel`, 0 when this step found none (call
// again), -1 at the end.
typedef struct ProjectWalk ProjectWalk;
ProjectWalk *projectWalkOpen(const char *root);
int projectWalkNext(ProjectWalk *w, char *rel, size_t size);
void projectWalkClose(ProjectWalk *w);

#endif
