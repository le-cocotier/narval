/**
 * @file project_files.c
 * @brief Walking a project's files, for the file finder and project search.
 */

#include "base/project_files.h"
#include "base/galloc.h"
#include "os/os.h"
#include "base/subprocess.h"

#include <stdio.h>
#include <string.h>

int projectIsGitRepo(const char *root)
{
    char *argv[] = {"git", "-C", (char *)root, "rev-parse", "--is-inside-work-tree", NULL};
    char *out = runArgvCaptureQuiet(argv, 1000, 64, NULL);
    int yes;
    if (!out)
        return 0;
    yes = strncmp(out, "true", 4) == 0;
    gfree(out);
    return yes;
}

static int isPruned(const char *name)
{
    static const char *const pruned[] = {".git", "node_modules", "build", "dist", ".narval",
                                         ".beluga", NULL};
    int i;
    for (i = 0; pruned[i]; i++)
        if (strcmp(name, pruned[i]) == 0)
            return 1;
    return 0;
}

static int walk(const char *root, const char *rel, ProjectFileVisitor visit, void *ctx)
{
    char dir_path[OS_PATH_MAX];
    char child_rel[OS_PATH_MAX];
    char child_path[OS_PATH_MAX];
    OsDirEntry *entries;
    OsFileInfo info;
    int count = 0;
    int stop = 0;
    int i;

    snprintf(dir_path, sizeof(dir_path), "%s%s%s", root, *rel ? "/" : "", rel);
    entries = os_list_dir(dir_path, &count);
    if (!entries)
        return 0;
    for (i = 0; i < count && !stop; i++)
    {
        snprintf(child_rel, sizeof(child_rel), "%s%s%s", rel, *rel ? "/" : "", entries[i].name);
        snprintf(child_path, sizeof(child_path), "%s/%s", root, child_rel);
        if (entries[i].is_dir)
        {
            // Not into symbolic links to directories: they can loop.
            if (!isPruned(entries[i].name) && os_file_info(child_path, &info) == 0 && !info.is_link)
                stop = walk(root, child_rel, visit, ctx);
        }
        else
            stop = visit(child_rel, child_path, ctx);
    }
    os_free_dir(entries, count);
    return stop;
}

int projectWalkFiles(const char *root, const ProjectFileVisitor visit, void *ctx)
{
    return walk(root, "", visit, ctx);
}

// ─── The same walk, a step at a time ────────────────────────────────────────

struct ProjectWalk
{
    char *root;
    char **dirs; // relative paths of the directories still to read, a stack
    int n_dirs;
    int cap_dirs;
    char *dir; // the one being read
    OsDirEntry *entries;
    int count;
    int next;
};

static int walkPush(ProjectWalk *w, char *rel)
{
    char **grown;
    if (!rel)
        return 0;
    if (w->n_dirs == w->cap_dirs)
    {
        grown = grealloc(w->dirs, (size_t) (w->cap_dirs ? w->cap_dirs * 2 : 64) * sizeof(char *));
        if (!grown)
        {
            gfree(rel);
            return 0;
        }
        w->dirs = grown;
        w->cap_dirs = w->cap_dirs ? w->cap_dirs * 2 : 64;
    }
    w->dirs[w->n_dirs++] = rel;
    return 1;
}

ProjectWalk *projectWalkOpen(const char *root)
{
    ProjectWalk *w = gcalloc(1, sizeof(*w));
    if (!w)
        return NULL;
    w->root = gstrdup(root);
    if (!w->root || !walkPush(w, gstrdup("")))
    {
        projectWalkClose(w);
        return NULL;
    }
    return w;
}

int projectWalkNext(ProjectWalk *w, char *rel, const size_t size)
{
    char path[OS_PATH_MAX];
    OsFileInfo info;
    const OsDirEntry *e;

    if (!w->entries)
    {
        if (w->n_dirs == 0)
            return -1;
        gfree(w->dir);
        w->dir = w->dirs[--w->n_dirs];
        snprintf(path, sizeof(path), "%s%s%s", w->root, *w->dir ? "/" : "", w->dir);
        w->count = 0;
        w->next = 0;
        w->entries = os_list_dir(path, &w->count);
        return 0;
    }
    if (w->next >= w->count)
    {
        os_free_dir(w->entries, w->count);
        w->entries = NULL;
        return 0;
    }
    e = &w->entries[w->next++];
    snprintf(rel, size, "%s%s%s", w->dir, *w->dir ? "/" : "", e->name);
    if (!e->is_dir)
        return 1;
    snprintf(path, sizeof(path), "%s/%s", w->root, rel);
    // Not into symbolic links to directories: they can loop.
    if (!isPruned(e->name) && os_file_info(path, &info) == 0 && !info.is_link)
        walkPush(w, gstrdup(rel));
    return 0;
}

void projectWalkClose(ProjectWalk *w)
{
    int i;
    if (!w)
        return;
    if (w->entries)
        os_free_dir(w->entries, w->count);
    for (i = 0; i < w->n_dirs; i++)
        gfree(w->dirs[i]);
    gfree(w->dirs);
    gfree(w->dir);
    gfree(w->root);
    gfree(w);
}
