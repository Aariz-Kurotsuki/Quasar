#include "core/scan.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define DISK_TOP_FILES 32
#define DISK_MAX_DEPTH 256

static unsigned long long sadd(unsigned long long a, unsigned long long b) {
    if (ULLONG_MAX - a < b) return ULLONG_MAX;
    return a + b;
}

static char *dup_str(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n + 1);
    return p;
}

DiskNode *disk_node_new(const char *name, DiskNodeKind kind) {
    DiskNode *n = calloc(1, sizeof *n);
    if (!n) return NULL;
    if (name) {
        n->name = dup_str(name);
        if (!n->name) {
            free(n);
            return NULL;
        }
    }
    n->kind = kind;
    return n;
}

bool disk_node_add_child(DiskNode *parent, DiskNode *child) {
    if (!parent || !child) return false;
    if (parent->nchildren == parent->cap_children) {
        size_t ncap = parent->cap_children ? parent->cap_children * 2 : 8;
        DiskNode **nc = realloc(parent->children, ncap * sizeof *nc);
        if (!nc) return false;
        parent->children = nc;
        parent->cap_children = ncap;
    }
    parent->children[parent->nchildren++] = child;
    child->parent = parent;
    parent->disk = sadd(parent->disk, child->disk);
    parent->size = sadd(parent->size, child->size);
    parent->files = sadd(parent->files, child->files);
    parent->dirs = sadd(parent->dirs, child->dirs);
    parent->errors = sadd(parent->errors, child->errors);
    return true;
}

void disk_node_free(DiskNode *node) {
    if (!node) return;
    for (size_t i = 0; i < node->nchildren; i++)
        disk_node_free(node->children[i]);
    free(node->children);
    free(node->name);
    free(node);
}

unsigned long long disk_node_weight(const DiskNode *node, bool use_disk) {
    if (!node) return 0;
    return use_disk ? node->disk : node->size;
}

char *disk_node_path(const DiskNode *node) {
    if (!node) return NULL;
    if (!node->parent) return dup_str(node->name ? node->name : "");
    size_t n = 0;
    for (const DiskNode *p = node; p; p = p->parent) {
        if (p->name) n += strlen(p->name);
        if (p->parent) n += 1;
    }
    char *out = malloc(n + 1);
    if (!out) return NULL;
    out[n] = '\0';
    size_t pos = n;
    for (const DiskNode *p = node; p; p = p->parent) {
        size_t l = p->name ? strlen(p->name) : 0;
        pos -= l;
        if (l) memcpy(out + pos, p->name, l);
        if (p->parent) out[--pos] = '/';
    }
    return out;
}

const DiskNode *disk_node_find_child(const DiskNode *node, const char *name) {
    if (!node || !name) return NULL;
    for (size_t i = 0; i < node->nchildren; i++) {
        const DiskNode *c = node->children[i];
        if (c->name && strcmp(c->name, name) == 0) return c;
    }
    return NULL;
}

static int child_cmp(const void *a, const void *b) {
    const DiskNode *na = *(const DiskNode *const *)a;
    const DiskNode *nb = *(const DiskNode *const *)b;
    if (na->disk != nb->disk) return na->disk > nb->disk ? -1 : 1;
    if (na->size != nb->size) return na->size > nb->size ? -1 : 1;
    const char *sa = na->name ? na->name : "";
    const char *sb = nb->name ? nb->name : "";
    int c = strcmp(sa, sb);
    return c;
}

void disk_node_sort(DiskNode *node) {
    if (!node || node->nchildren < 2) return;
    qsort(node->children, node->nchildren, sizeof *node->children, child_cmp);
}

void disk_progress_init(DiskProgress *p) {
    if (!p) return;
    memset(p, 0, sizeof *p);
    pthread_mutex_init(&p->lock, NULL);
}

void disk_progress_destroy(DiskProgress *p) {
    if (!p) return;
    pthread_mutex_destroy(&p->lock);
}

void disk_progress_cancel(DiskProgress *p) {
    if (!p) return;
    p->cancel = 1;
}

void disk_progress_snapshot(DiskProgress *p, DiskProgressSnapshot *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!p) return;
    pthread_mutex_lock(&p->lock);
    out->files = p->files;
    out->dirs = p->dirs;
    out->disk = p->disk;
    out->size = p->size;
    out->errors = p->errors;
    memcpy(out->current, p->current, sizeof out->current);
    pthread_mutex_unlock(&p->lock);
}

typedef struct {
    dev_t dev;
    ino_t ino;
    bool used;
} HlSlot;

typedef struct {
    HlSlot *slots;
    size_t cap;
    size_t count;
} HlSet;

static size_t hl_hash(dev_t dev, ino_t ino) {
    unsigned long long a = (unsigned long long)dev;
    unsigned long long b = (unsigned long long)ino;
    unsigned long long h =
        a * 0x9e3779b97f4a7c15ULL ^ (b + 0x9e3779b97f4a7c15ULL + (a << 6) + (a >> 2));
    return (size_t)h;
}

static bool hl_grow(HlSet *set) {
    size_t ncap = set->cap ? set->cap * 2 : 1024;
    HlSlot *ns = calloc(ncap, sizeof *ns);
    if (!ns) return false;
    for (size_t i = 0; i < set->cap; i++) {
        if (!set->slots[i].used) continue;
        size_t mask = ncap - 1;
        size_t idx = hl_hash(set->slots[i].dev, set->slots[i].ino) & mask;
        while (ns[idx].used) idx = (idx + 1) & mask;
        ns[idx] = set->slots[i];
    }
    free(set->slots);
    set->slots = ns;
    set->cap = ncap;
    return true;
}

/* Returns true when this (dev, ino) pair was already recorded. If insertion
 * fails due to memory, returns false so the file is simply counted normally. */
static bool hl_seen(HlSet *set, dev_t dev, ino_t ino) {
    if (!set->cap && !hl_grow(set)) return false;
    if ((set->count + 1) * 10 >= set->cap * 7) {
        if (hl_grow(set)) {
            /* grown */
        }
    }
    size_t mask = set->cap - 1;
    size_t idx = hl_hash(dev, ino) & mask;
    for (;;) {
        if (!set->slots[idx].used) {
            set->slots[idx].dev = dev;
            set->slots[idx].ino = ino;
            set->slots[idx].used = true;
            set->count++;
            return false;
        }
        if (set->slots[idx].dev == dev && set->slots[idx].ino == ino)
            return true;
        idx = (idx + 1) & mask;
    }
}

static void hl_free(HlSet *set) {
    free(set->slots);
    set->slots = NULL;
    set->cap = set->count = 0;
}

typedef struct {
    char *name;
    unsigned long long disk;
    unsigned long long size;
} TopFile;

typedef struct {
    DiskProgress *prog;
    HlSet hl;
    bool cancelled;
    bool oom;
} ScanCtx;

static void prog_error(ScanCtx *ctx) {
    if (!ctx->prog) return;
    pthread_mutex_lock(&ctx->prog->lock);
    ctx->prog->errors = sadd(ctx->prog->errors, 1);
    pthread_mutex_unlock(&ctx->prog->lock);
}

static void prog_enter_dir(ScanCtx *ctx, const char *path,
                           unsigned long long disk, unsigned long long size) {
    if (!ctx->prog) return;
    pthread_mutex_lock(&ctx->prog->lock);
    ctx->prog->dirs = sadd(ctx->prog->dirs, 1);
    ctx->prog->disk = sadd(ctx->prog->disk, disk);
    ctx->prog->size = sadd(ctx->prog->size, size);
    if (path) {
        size_t n = strlen(path);
        if (n >= sizeof ctx->prog->current) n = sizeof ctx->prog->current - 1;
        memcpy(ctx->prog->current, path, n);
        ctx->prog->current[n] = '\0';
    }
    pthread_mutex_unlock(&ctx->prog->lock);
}

static void prog_file(ScanCtx *ctx, unsigned long long disk,
                      unsigned long long size) {
    if (!ctx->prog) return;
    pthread_mutex_lock(&ctx->prog->lock);
    ctx->prog->files = sadd(ctx->prog->files, 1);
    ctx->prog->disk = sadd(ctx->prog->disk, disk);
    ctx->prog->size = sadd(ctx->prog->size, size);
    pthread_mutex_unlock(&ctx->prog->lock);
}

static bool check_cancel(ScanCtx *ctx) {
    if (ctx->prog && ctx->prog->cancel) ctx->cancelled = true;
    return ctx->cancelled;
}

static void top_free(TopFile *top, size_t n) {
    if (!top) return;
    for (size_t i = 0; i < n; i++) free(top[i].name);
}

static bool add_subdir(char ***list, size_t *count, size_t *cap,
                       const char *name) {
    if (*count == *cap) {
        size_t ncap = *cap ? *cap * 2 : 8;
        char **nl = realloc(*list, ncap * sizeof *nl);
        if (!nl) return false;
        *list = nl;
        *cap = ncap;
    }
    char *dup = dup_str(name);
    if (!dup) return false;
    (*list)[(*count)++] = dup;
    return true;
}

static void free_subdirs(char **list, size_t count) {
    if (!list) return;
    for (size_t i = 0; i < count; i++) free(list[i]);
    free(list);
}

static char *join_child(const char *dir, const char *name) {
    size_t ld = strlen(dir), ln = strlen(name);
    bool slash = ld > 0 && dir[ld - 1] != '/';
    char *p = malloc(ld + (slash ? 1 : 0) + ln + 1);
    if (!p) return NULL;
    memcpy(p, dir, ld);
    size_t pos = ld;
    if (slash) p[pos++] = '/';
    memcpy(p + pos, name, ln);
    p[pos + ln] = '\0';
    return p;
}

static DiskNode *scan_dir(ScanCtx *ctx, const char *path, const char *name,
                          int depth) {
    if (check_cancel(ctx)) return NULL;
    if (depth > DISK_MAX_DEPTH) {
        DiskNode *n = disk_node_new(name, DISK_NODE_DIR);
        if (!n) {
            ctx->oom = true;
            return NULL;
        }
        n->dirs = 1;
        n->errors = 1;
        prog_error(ctx);
        return n;
    }
    int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
    if (depth > 0) flags |= O_NOFOLLOW;
    int fd;
    do {
        fd = open(path, flags);
    } while (fd < 0 && errno == EINTR);
    DiskNode *node = disk_node_new(name, DISK_NODE_DIR);
    if (!node) {
        if (fd >= 0) close(fd);
        ctx->oom = true;
        return NULL;
    }
    if (fd < 0) {
        node->dirs = 1;
        node->errors = 1;
        prog_error(ctx);
        return node;
    }
    struct stat dst;
    if (fstat(fd, &dst) != 0) {
        close(fd);
        node->dirs = 1;
        node->errors = 1;
        prog_error(ctx);
        return node;
    }
    node->disk = (unsigned long long)dst.st_blocks * 512ULL;
    node->size = (unsigned long long)dst.st_size;
    node->dirs = 1;
    prog_enter_dir(ctx, path, node->disk, node->size);

    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        node->errors = sadd(node->errors, 1);
        prog_error(ctx);
        return node;
    }

    TopFile *top = calloc(DISK_TOP_FILES, sizeof *top);
    if (!top) {
        closedir(dir);
        disk_node_free(node);
        ctx->oom = true;
        return NULL;
    }
    char **subdirs = NULL;
    size_t nsubdirs = 0, capsubdirs = 0;
    size_t ntop = 0;
    unsigned long long other_disk = 0, other_size = 0, other_files = 0;

    for (;;) {
        if (check_cancel(ctx)) break;
        errno = 0;
        struct dirent *de = readdir(dir);
        if (!de) {
            if (errno != 0) {
                node->errors = sadd(node->errors, 1);
                prog_error(ctx);
            }
            break;
        }
        const char *en = de->d_name;
        if (!strcmp(en, ".") || !strcmp(en, "..")) continue;
        struct stat st;
        if (fstatat(dirfd(dir), en, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            node->errors = sadd(node->errors, 1);
            prog_error(ctx);
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (!add_subdir(&subdirs, &nsubdirs, &capsubdirs, en)) {
                ctx->oom = true;
                break;
            }
            continue;
        }
        unsigned long long disk = (unsigned long long)st.st_blocks * 512ULL;
        unsigned long long size = (unsigned long long)st.st_size;
        if (S_ISREG(st.st_mode) && st.st_nlink > 1) {
            if (hl_seen(&ctx->hl, st.st_dev, st.st_ino)) {
                disk = 0;
                size = 0;
            }
        }
        prog_file(ctx, disk, size);
        if (ntop < DISK_TOP_FILES) {
            top[ntop].name = dup_str(en);
            if (!top[ntop].name) {
                ctx->oom = true;
                break;
            }
            top[ntop].disk = disk;
            top[ntop].size = size;
            ntop++;
        } else {
            size_t mini = 0;
            for (size_t i = 1; i < ntop; i++) {
                if (top[i].disk < top[mini].disk ||
                    (top[i].disk == top[mini].disk &&
                     top[i].size < top[mini].size))
                    mini = i;
            }
            if (disk > top[mini].disk ||
                (disk == top[mini].disk && size > top[mini].size)) {
                other_disk = sadd(other_disk, top[mini].disk);
                other_size = sadd(other_size, top[mini].size);
                other_files++;
                free(top[mini].name);
                top[mini].name = dup_str(en);
                if (!top[mini].name) {
                    top[mini].name = NULL;
                    ctx->oom = true;
                    break;
                }
                top[mini].disk = disk;
                top[mini].size = size;
            } else {
                other_disk = sadd(other_disk, disk);
                other_size = sadd(other_size, size);
                other_files++;
            }
        }
    }
    closedir(dir);

    if (ctx->oom || ctx->cancelled) {
        top_free(top, ntop);
        free(top);
        free_subdirs(subdirs, nsubdirs);
        disk_node_free(node);
        return NULL;
    }

    /* Add the largest files as children. */
    for (size_t i = 0; i < ntop; i++) {
        DiskNode *f = disk_node_new(top[i].name, DISK_NODE_FILE);
        if (!f) {
            ctx->oom = true;
            break;
        }
        f->disk = top[i].disk;
        f->size = top[i].size;
        f->files = 1;
        if (!disk_node_add_child(node, f)) {
            disk_node_free(f);
            ctx->oom = true;
            break;
        }
    }
    top_free(top, ntop);
    free(top);
    if (ctx->oom) {
        free_subdirs(subdirs, nsubdirs);
        disk_node_free(node);
        return NULL;
    }
    if (other_files > 0) {
        DiskNode *o = disk_node_new("other files", DISK_NODE_OTHER);
        if (!o) {
            ctx->oom = true;
        } else {
            o->disk = other_disk;
            o->size = other_size;
            o->files = other_files;
            if (!disk_node_add_child(node, o)) {
                disk_node_free(o);
                ctx->oom = true;
            }
        }
        if (ctx->oom) {
            free_subdirs(subdirs, nsubdirs);
            disk_node_free(node);
            return NULL;
        }
    }

    for (size_t i = 0; i < nsubdirs; i++) {
        if (check_cancel(ctx)) break;
        char *childpath = join_child(path, subdirs[i]);
        if (!childpath) {
            ctx->oom = true;
            break;
        }
        DiskNode *child = scan_dir(ctx, childpath, subdirs[i], depth + 1);
        free(childpath);
        if (!child) {
            if (!ctx->oom && !ctx->cancelled) ctx->oom = true;
            break;
        }
        if (!disk_node_add_child(node, child)) {
            disk_node_free(child);
            ctx->oom = true;
            break;
        }
    }
    free_subdirs(subdirs, nsubdirs);
    if (ctx->oom || ctx->cancelled) {
        disk_node_free(node);
        return NULL;
    }
    disk_node_sort(node);
    return node;
}

DiskNode *disk_scan(const char *root, DiskProgress *prog, char *err,
                    size_t errsz) {
    if (err && errsz) err[0] = '\0';
    if (!root || !root[0]) {
        if (err && errsz) snprintf(err, errsz, "empty path");
        return NULL;
    }
    struct stat rst;
    if (stat(root, &rst) != 0) {
        if (err && errsz) snprintf(err, errsz, "%s: %s", root, strerror(errno));
        return NULL;
    }
    if (!S_ISDIR(rst.st_mode)) {
        if (err && errsz) snprintf(err, errsz, "%s: not a directory", root);
        return NULL;
    }
    ScanCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.prog = prog;
    DiskNode *tree = scan_dir(&ctx, root, root, 0);
    hl_free(&ctx.hl);
    if (!tree) {
        if (err && errsz) {
            if (ctx.cancelled)
                snprintf(err, errsz, "scan cancelled");
            else if (ctx.oom)
                snprintf(err, errsz, "out of memory");
            else
                snprintf(err, errsz, "%s: could not scan", root);
        }
        return NULL;
    }
    return tree;
}

typedef struct {
    const DiskNode *node;
    unsigned long long weight;
} TopEntry;

static int top_entry_cmp(const void *a, const void *b) {
    const TopEntry *ea = a;
    const TopEntry *eb = b;
    if (ea->weight != eb->weight) return ea->weight > eb->weight ? -1 : 1;
    const char *sa = ea->node->name ? ea->node->name : "";
    const char *sb = eb->node->name ? eb->node->name : "";
    return strcmp(sa, sb);
}

/* Max-heap helpers for the best-first frontier. */
static void top_heap_push(TopEntry **heap, size_t *count, size_t *cap,
                          TopEntry e) {
    if (*count == *cap) {
        size_t ncap = *cap ? *cap * 2 : 32;
        TopEntry *nh = realloc(*heap, ncap * sizeof *nh);
        if (!nh) return;
        *heap = nh;
        *cap = ncap;
    }
    size_t i = (*count)++;
    (*heap)[i] = e;
    while (i > 0) {
        size_t parent = (i - 1) / 2;
        /* Higher weight first; ties pop the alphabetically earlier name. */
        if ((*heap)[parent].weight > (*heap)[i].weight ||
            ((*heap)[parent].weight == (*heap)[i].weight &&
             strcmp((*heap)[parent].node->name ? (*heap)[parent].node->name : "",
                    (*heap)[i].node->name ? (*heap)[i].node->name : "") <= 0))
            break;
        TopEntry tmp = (*heap)[parent];
        (*heap)[parent] = (*heap)[i];
        (*heap)[i] = tmp;
        i = parent;
    }
}

static TopEntry top_heap_pop(TopEntry *heap, size_t *count) {
    TopEntry top = heap[0];
    size_t n = --(*count);
    if (n > 0) {
        heap[0] = heap[n];
        size_t i = 0;
        for (;;) {
            size_t l = i * 2 + 1, r = l + 1, best = i;
            if (l < n &&
                (heap[l].weight > heap[best].weight ||
                 (heap[l].weight == heap[best].weight &&
                  strcmp(heap[l].node->name ? heap[l].node->name : "",
                         heap[best].node->name ? heap[best].node->name : "") <
                      0)))
                best = l;
            if (r < n &&
                (heap[r].weight > heap[best].weight ||
                 (heap[r].weight == heap[best].weight &&
                  strcmp(heap[r].node->name ? heap[r].node->name : "",
                         heap[best].node->name ? heap[best].node->name : "") <
                      0)))
                best = r;
            if (best == i) break;
            TopEntry tmp = heap[best];
            heap[best] = heap[i];
            heap[i] = tmp;
            i = best;
        }
    }
    return top;
}

size_t disk_collect_top(const DiskNode *root, bool use_disk, size_t max,
                        const DiskNode **out) {
    if (!root || !out || max == 0) return 0;
    TopEntry *heap = NULL;
    size_t heap_n = 0, heap_cap = 0;
    TopEntry *res = calloc(max, sizeof *res);
    if (!res) return 0;
    size_t nres = 0;
    for (size_t i = 0; i < root->nchildren; i++) {
        const DiskNode *c = root->children[i];
        if (!c || c->kind == DISK_NODE_OTHER) continue;
        unsigned long long w = disk_node_weight(c, use_disk);
        if (w == 0) continue;
        TopEntry e = {c, w};
        top_heap_push(&heap, &heap_n, &heap_cap, e);
    }
    while (heap_n > 0 && nres < max) {
        TopEntry top = top_heap_pop(heap, &heap_n);
        res[nres++] = top;
        if (top.node->kind == DISK_NODE_DIR) {
            for (size_t i = 0; i < top.node->nchildren; i++) {
                const DiskNode *c = top.node->children[i];
                if (!c || c->kind == DISK_NODE_OTHER) continue;
                unsigned long long w = disk_node_weight(c, use_disk);
                if (w == 0) continue;
                TopEntry e = {c, w};
                top_heap_push(&heap, &heap_n, &heap_cap, e);
            }
        }
    }
    free(heap);
    if (nres > 1) qsort(res, nres, sizeof *res, top_entry_cmp);
    for (size_t i = 0; i < nres; i++) out[i] = res[i].node;
    free(res);
    return nres;
}
