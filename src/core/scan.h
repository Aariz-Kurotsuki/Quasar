#ifndef ATLAS_DISK_SCAN_H
#define ATLAS_DISK_SCAN_H

#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Directory scanner for Quasar. Builds a compact tree in memory using
 * open/readdir/fstatat without following symlinks below the root. Hardlinked
 * regular files are counted in disk/apparent size once; per-directory file
 * children are capped and the remainder aggregated into an OTHER node so
 * huge folders stay bounded. */

typedef enum {
    DISK_NODE_DIR = 0,
    DISK_NODE_FILE,
    DISK_NODE_OTHER
} DiskNodeKind;

typedef struct DiskNode {
    char *name;                /* points into this allocation, or NULL */
    struct DiskNode *parent;
    struct DiskNode **children;
    unsigned long long disk;   /* allocated bytes (st_blocks * 512), saturated */
    unsigned long long size;   /* apparent bytes (st_size), saturated */
    unsigned long long files;  /* non-directory entries in subtree */
    unsigned long long dirs;   /* directories in subtree, including this one */
    unsigned long long errors; /* unreadable/stat failures in subtree */
    uint32_t nchildren;
    uint32_t cap_children;
    DiskNodeKind kind;
} DiskNode;

/* Live scan progress, safe to read from another thread. */
typedef struct {
    pthread_mutex_t lock;
    volatile sig_atomic_t cancel;
    unsigned long long files;
    unsigned long long dirs;
    unsigned long long disk;
    unsigned long long size;
    unsigned long long errors;
    char current[512];
} DiskProgress;

typedef struct {
    unsigned long long files;
    unsigned long long dirs;
    unsigned long long disk;
    unsigned long long size;
    unsigned long long errors;
    char current[512];
} DiskProgressSnapshot;

void disk_progress_init(DiskProgress *p);
void disk_progress_destroy(DiskProgress *p);
void disk_progress_cancel(DiskProgress *p);
void disk_progress_snapshot(DiskProgress *p, DiskProgressSnapshot *out);

/* Scans root (a directory, or a symlink to one). prog may be NULL. Returns a
 * tree whose root name is root, or NULL on error/cancellation (err describes
 * the reason). On success the caller frees the tree with disk_node_free. */
DiskNode *disk_scan(const char *root, DiskProgress *prog, char *err,
                    size_t errsz);
void disk_node_free(DiskNode *node);

/* Effective area weight used for layouts and sorting: allocated bytes, or
 * apparent bytes when the whole tree has no allocated bytes. */
unsigned long long disk_node_weight(const DiskNode *node, bool use_disk);
/* Builds an absolute-looking path from the node chain (caller frees). */
char *disk_node_path(const DiskNode *node);
/* Finds the first child with the given name, or NULL. */
const DiskNode *disk_node_find_child(const DiskNode *node, const char *name);
/* Sorts children by weight descending; scan already does this, exposed for
 * callers constructing synthetic trees. */
void disk_node_sort(DiskNode *node);
/* Appends a child and folds its totals into the parent. Takes ownership. */
bool disk_node_add_child(DiskNode *parent, DiskNode *child);
/* Allocates a node with a copied name (NULL on failure). */
DiskNode *disk_node_new(const char *name, DiskNodeKind kind);
/* Collects up to max largest real entries (directories and files; never the
 * root or an OTHER aggregate) inside root's subtree, ordered by weight
 * descending (name ascending on ties). Uses a small best-first frontier, so
 * cost is proportional to the branching of the visited paths, not the size of
 * the subtree. Writes at most max pointers to out and returns the count. */
size_t disk_collect_top(const DiskNode *root, bool use_disk, size_t max,
                        const DiskNode **out);

#endif
