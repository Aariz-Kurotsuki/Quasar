#define _DEFAULT_SOURCE
#include "core/scan.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/sysmacros.h>
#endif
#if defined(__linux__) && defined(SYS_ioprio_set)
#include <sys/syscall.h>
extern long syscall(long number, ...);
#endif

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
    /* Name bytes live in the same allocation as the node: one malloc/free per
     * entry instead of two, and no allocator header per name. calloc leaves
     * the trailing byte as the NUL terminator. */
    size_t len = name ? strlen(name) : 0;
    DiskNode *n = calloc(1, sizeof *n + len + 1);
    if (!n) return NULL;
    if (name) {
        n->name = (char *)(n + 1);
        memcpy(n->name, name, len);
    }
    n->kind = kind;
    return n;
}

bool disk_node_add_child(DiskNode *parent, DiskNode *child) {
    if (!parent || !child) return false;
    if (parent->nchildren == parent->cap_children) {
        size_t ncap = parent->cap_children ? (size_t)parent->cap_children * 2 : 8;
        if (ncap > UINT32_MAX) return false;
        DiskNode **nc = realloc(parent->children, ncap * sizeof *nc);
        if (!nc) return false;
        parent->children = nc;
        parent->cap_children = (uint32_t)ncap;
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

typedef struct ScanTask ScanTask;
typedef struct ScanPool ScanPool;
typedef struct Worker Worker;

struct ScanTask {
    char *path;
    char *name;
    int depth;
    ScanTask *parent;
    DiskNode *node;      /* live once the directory has been read */
    size_t pending;      /* child tasks not yet completed */
    ScanTask *qnext;     /* work queue link */
    ScanTask *anext;     /* all-tasks list link */
};

struct Worker {
    ScanPool *pool;
    unsigned long long files, dirs, disk, size, errors;
    char current[512];
};

struct ScanPool {
    DiskProgress *prog;
    HlSet hl;
    pthread_mutex_t hl_lock;

    pthread_mutex_t lock;
    pthread_cond_t work_cv;
    ScanTask *qhead, *qtail;
    ScanTask *all;
    ScanTask *root_task;
    DiskNode *root;
    bool aborted;
    bool oom;
    bool cancelled;
    volatile sig_atomic_t stop;
};

/* ---------- progress batching ---------- */

static void local_flush(ScanPool *p, Worker *w) {
    if (!p->prog) return;
    if (w->files == 0 && w->dirs == 0 && w->disk == 0 && w->size == 0 &&
        w->errors == 0)
        return;
    pthread_mutex_lock(&p->prog->lock);
    p->prog->files = sadd(p->prog->files, w->files);
    p->prog->dirs = sadd(p->prog->dirs, w->dirs);
    p->prog->disk = sadd(p->prog->disk, w->disk);
    p->prog->size = sadd(p->prog->size, w->size);
    p->prog->errors = sadd(p->prog->errors, w->errors);
    if (w->current[0]) {
        size_t n = strlen(w->current);
        if (n >= sizeof p->prog->current) n = sizeof p->prog->current - 1;
        memcpy(p->prog->current, w->current, n);
        p->prog->current[n] = '\0';
    }
    pthread_mutex_unlock(&p->prog->lock);
    w->files = w->dirs = w->disk = w->size = w->errors = 0;
}

static void local_error(Worker *w) {
    w->errors = sadd(w->errors, 1);
}

static void pool_abort(ScanPool *p, bool cancelled, bool oom) {
    /* caller holds p->lock */
    if (cancelled) p->cancelled = true;
    if (oom) p->oom = true;
    if (!p->aborted) {
        p->stop = 1;
        p->aborted = true;
        pthread_cond_broadcast(&p->work_cv);
    }
}

static void abort_pool(ScanPool *p, bool cancelled, bool oom) {
    pthread_mutex_lock(&p->lock);
    pool_abort(p, cancelled, oom);
    pthread_mutex_unlock(&p->lock);
}

static bool check_cancelled(Worker *w) {
    ScanPool *p = w->pool;
    if (p->stop) return true;
    if (p->prog && p->prog->cancel) {
        local_flush(p, w);
        abort_pool(p, true, false);
        return true;
    }
    return false;
}

/* ---------- small helpers ---------- */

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

static void free_task_kids(ScanTask **kids, size_t n) {
    if (!kids) return;
    for (size_t i = 0; i < n; i++) {
        if (!kids[i]) continue;
        free(kids[i]->path);
        free(kids[i]->name);
        free(kids[i]);
    }
    free(kids);
}

/* ---------- completion (pool->lock held) ---------- */

static void finalize_task_locked(ScanPool *p, ScanTask *task) {
    for (;;) {
        if (p->aborted) return;
        DiskNode *node = task->node;
        if (node && node->nchildren > 1) disk_node_sort(node);
        ScanTask *parent = task->parent;
        if (!parent) {
            p->root = node;
            pthread_cond_broadcast(&p->work_cv);
            return;
        }
        if (node && !disk_node_add_child(parent->node, node)) {
            task->node = NULL;
            disk_node_free(node);
            pool_abort(p, false, true);
            return;
        }
        /* The parent now owns this node; make sure cleanup on abort cannot
         * free it a second time through the task. */
        task->node = NULL;
        if (parent->pending == 0) return; /* defensive */
        parent->pending--;
        if (parent->pending > 0) return;
        task = parent;
    }
}

/* ---------- directory scan ---------- */

static void scan_task(Worker *w, ScanTask *task) {
    ScanPool *p = w->pool;
    if (p->stop) return;

    DiskNode *node = NULL;
    char **subdirs = NULL;
    size_t nsubdirs = 0, capsubdirs = 0;
    bool failed = false;
    bool oom = false;

    if (task->depth > DISK_MAX_DEPTH) {
        node = disk_node_new(task->name, DISK_NODE_DIR);
        if (!node) {
            abort_pool(p, false, true);
            return;
        }
        node->dirs = 1;
        node->errors = 1;
        local_error(w);
        goto dispatch;
    }

    int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
    if (task->depth > 0) flags |= O_NOFOLLOW;
    int fd;
    do {
        fd = open(task->path, flags);
    } while (fd < 0 && errno == EINTR);
    node = disk_node_new(task->name, DISK_NODE_DIR);
    if (!node) {
        if (fd >= 0) close(fd);
        abort_pool(p, false, true);
        return;
    }
    if (fd < 0) {
        node->dirs = 1;
        node->errors = 1;
        local_error(w);
        goto dispatch;
    }
    struct stat dst;
    if (fstat(fd, &dst) != 0) {
        close(fd);
        node->dirs = 1;
        node->errors = 1;
        local_error(w);
        goto dispatch;
    }
    node->disk = (unsigned long long)dst.st_blocks * 512ULL;
    node->size = (unsigned long long)dst.st_size;
    node->dirs = 1;
    w->dirs = sadd(w->dirs, 1);
    w->disk = sadd(w->disk, node->disk);
    w->size = sadd(w->size, node->size);
    snprintf(w->current, sizeof w->current, "%.*s",
             (int)(sizeof w->current - 1), task->path);

    DIR *dir = fdopendir(fd);
    if (!dir) {
        close(fd);
        node->errors = sadd(node->errors, 1);
        local_error(w);
        goto dispatch;
    }

    TopFile *top = calloc(DISK_TOP_FILES, sizeof *top);
    if (!top) {
        closedir(dir);
        disk_node_free(node);
        abort_pool(p, false, true);
        return;
    }
    size_t ntop = 0;
    unsigned long long other_disk = 0, other_size = 0, other_files = 0;
    size_t since_flush = 0;

    for (;;) {
        if (check_cancelled(w)) {
            failed = true;
            break;
        }
        errno = 0;
        struct dirent *de = readdir(dir);
        if (!de) {
            if (errno != 0) {
                node->errors = sadd(node->errors, 1);
                local_error(w);
            }
            break;
        }
        const char *en = de->d_name;
        if (!strcmp(en, ".") || !strcmp(en, "..")) continue;
        bool isdir = (de->d_type == DT_DIR);
        struct stat st;
        memset(&st, 0, sizeof st);
        if (!isdir) {
            if (fstatat(dirfd(dir), en, &st, AT_SYMLINK_NOFOLLOW) != 0) {
                node->errors = sadd(node->errors, 1);
                local_error(w);
                continue;
            }
            isdir = S_ISDIR(st.st_mode);
        }
        if (isdir) {
            if (!add_subdir(&subdirs, &nsubdirs, &capsubdirs, en)) {
                oom = true;
                failed = true;
                break;
            }
            continue;
        }
        unsigned long long disk = (unsigned long long)st.st_blocks * 512ULL;
        unsigned long long size = (unsigned long long)st.st_size;
        if (S_ISREG(st.st_mode) && st.st_nlink > 1) {
            pthread_mutex_lock(&p->hl_lock);
            bool seen = hl_seen(&p->hl, st.st_dev, st.st_ino);
            pthread_mutex_unlock(&p->hl_lock);
            if (seen) {
                disk = 0;
                size = 0;
            }
        }
        w->files = sadd(w->files, 1);
        w->disk = sadd(w->disk, disk);
        w->size = sadd(w->size, size);
        if (++since_flush >= 512) {
            since_flush = 0;
            local_flush(p, w);
        }
        if (ntop < DISK_TOP_FILES) {
            top[ntop].name = dup_str(en);
            if (!top[ntop].name) {
                oom = true;
                failed = true;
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
                    oom = true;
                    failed = true;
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

    if (failed || p->stop) {
        if (oom) abort_pool(p, false, true);
        top_free(top, ntop);
        free(top);
        free_subdirs(subdirs, nsubdirs);
        disk_node_free(node);
        return;
    }

    /* Reserve the exact final child count (files, aggregate and queued
     * subdirectories) once, avoiding realloc growth slack per directory. */
    size_t nreserve = ntop + (other_files > 0 ? 1 : 0) + nsubdirs;
    if (nreserve > 0 && nreserve <= UINT32_MAX) {
        DiskNode **nc = realloc(node->children, nreserve * sizeof *nc);
        if (!nc) {
            top_free(top, ntop);
            free(top);
            free_subdirs(subdirs, nsubdirs);
            disk_node_free(node);
            abort_pool(p, false, true);
            return;
        }
        node->children = nc;
        node->cap_children = (uint32_t)nreserve;
    }
    for (size_t i = 0; i < ntop; i++) {
        DiskNode *f = disk_node_new(top[i].name, DISK_NODE_FILE);
        if (!f) {
            oom = true;
            break;
        }
        f->disk = top[i].disk;
        f->size = top[i].size;
        f->files = 1;
        if (!disk_node_add_child(node, f)) {
            disk_node_free(f);
            oom = true;
            break;
        }
    }
    top_free(top, ntop);
    free(top);
    if (oom) {
        abort_pool(p, false, true);
        free_subdirs(subdirs, nsubdirs);
        disk_node_free(node);
        return;
    }
    if (other_files > 0) {
        DiskNode *o = disk_node_new("other files", DISK_NODE_OTHER);
        if (!o) {
            oom = true;
        } else {
            o->disk = other_disk;
            o->size = other_size;
            o->files = other_files;
            if (!disk_node_add_child(node, o)) {
                disk_node_free(o);
                oom = true;
            }
        }
        if (oom) {
            abort_pool(p, false, true);
            free_subdirs(subdirs, nsubdirs);
            disk_node_free(node);
            return;
        }
    }

dispatch:
    local_flush(p, w);
    {
        ScanTask **kids = NULL;
        size_t nkids = 0;
        if (nsubdirs > 0) {
            kids = calloc(nsubdirs, sizeof *kids);
            if (!kids) {
                abort_pool(p, false, true);
                free_subdirs(subdirs, nsubdirs);
                disk_node_free(node);
                return;
            }
            for (size_t i = 0; i < nsubdirs; i++) {
                ScanTask *k = calloc(1, sizeof *k);
                if (!k) {
                    oom = true;
                    break;
                }
                k->path = join_child(task->path, subdirs[i]);
                k->name = dup_str(subdirs[i]);
                k->depth = task->depth + 1;
                k->parent = task;
                if (!k->path || !k->name) {
                    free(k->path);
                    free(k->name);
                    free(k);
                    oom = true;
                    break;
                }
                kids[nkids++] = k;
            }
            free_subdirs(subdirs, nsubdirs);
            subdirs = NULL;
            nsubdirs = 0;
            if (oom) {
                abort_pool(p, false, true);
                free_task_kids(kids, nkids);
                free(kids);
                disk_node_free(node);
                return;
            }
        }
        pthread_mutex_lock(&p->lock);
        if (p->aborted) {
            pthread_mutex_unlock(&p->lock);
            free_task_kids(kids, nkids);
            free(kids);
            if (node) disk_node_free(node);
            return;
        }
        task->node = node;
        task->pending = nkids;
        for (size_t i = 0; i < nkids; i++) {
            ScanTask *k = kids[i];
            k->qnext = NULL;
            k->anext = p->all;
            p->all = k;
            if (p->qtail) p->qtail->qnext = k;
            else p->qhead = k;
            p->qtail = k;
        }
        free(kids);
        if (nkids == 0) {
            finalize_task_locked(p, task);
        } else {
            pthread_cond_broadcast(&p->work_cv);
        }
        pthread_mutex_unlock(&p->lock);
    }
}

static void *worker_main(void *arg) {
    Worker *w = arg;
    ScanPool *p = w->pool;
#if defined(__linux__) && defined(SYS_ioprio_set)
    /* Lowest best-effort I/O priority: scanning should not starve other
     * applications that are using the same disk. */
    (void)syscall(SYS_ioprio_set, 1 /* IOPRIO_WHO_PROCESS */, 0,
                  (2 << 13) | 7 /* IOPRIO_CLASS_BE, level 7 */);
#endif
    for (;;) {
        ScanTask *task = NULL;
        pthread_mutex_lock(&p->lock);
        for (;;) {
            if (p->aborted || p->root) {
                pthread_mutex_unlock(&p->lock);
                local_flush(p, w);
                return NULL;
            }
            if (p->qhead) {
                task = p->qhead;
                p->qhead = task->qnext;
                if (!p->qhead) p->qtail = NULL;
                task->qnext = NULL;
                break;
            }
            pthread_cond_wait(&p->work_cv, &p->lock);
        }
        pthread_mutex_unlock(&p->lock);
        scan_task(w, task);
        local_flush(p, w);
    }
}

/* ---------- worker sizing ---------- */

#if defined(__linux__)
/* Reads a single small text file that is expected to contain an integer.
 * Returns -1 when the file is missing, unreadable or not an integer. Every
 * probe is best-effort: sysfs and cgroup files may not exist in containers,
 * on other init systems or under sandboxed filesystems. */
static long read_small_long(const char *path) {
    FILE *f = fopen(path, "re");
    if (!f) return -1;
    char buf[64];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    if (n == 0) return -1;
    buf[n] = '\0';
    char *end = NULL;
    long v = strtol(buf, &end, 10);
    if (end == buf) return -1;
    return v;
}

/* 1 = rotational, 0 = non-rotational, -1 = unknown (not a block device in
 * sysfs, e.g. tmpfs, network mounts or non-sysfs systems). Partitions have no
 * queue directory of their own; the queue lives on the parent whole disk, so
 * a missing direct probe retries one level up. */
static int rotational_for_dev(dev_t dev) {
    char link[64];
    snprintf(link, sizeof link, "/sys/dev/block/%u:%u",
             (unsigned)major(dev), (unsigned)minor(dev));
    char real[PATH_MAX];
    if (!realpath(link, real)) return -1;
    char path[PATH_MAX];
    int n = snprintf(path, sizeof path, "%s/queue/rotational", real);
    long v = (n > 0 && (size_t)n < sizeof path) ? read_small_long(path) : -1;
    if (v != 0 && v != 1) {
        char *slash = strrchr(real, '/');
        if (slash && slash != real) {
            *slash = '\0';
            n = snprintf(path, sizeof path, "%s/queue/rotational", real);
            v = (n > 0 && (size_t)n < sizeof path) ? read_small_long(path) : -1;
        }
    }
    if (v == 0) return 0;
    if (v == 1) return 1;
    return -1;
}

/* Decodes the octal escapes used for spaces and special characters in
 * mountinfo mountpoints and sources. */
static void mountinfo_unescape(char *s) {
    char *r = s, *w = s;
    while (*r) {
        if (r[0] == '\\' && r[1] >= '0' && r[1] <= '7' &&
            r[2] >= '0' && r[2] <= '7' && r[3] >= '0' && r[3] <= '7') {
            *w++ = (char)(((r[1] - '0') << 6) | ((r[2] - '0') << 3) |
                          (r[3] - '0'));
            r += 4;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

/* Resolves the root path's mount source from mountinfo and maps it to a block
 * device. Needed for btrfs subvolumes whose st_dev is an anonymous device with
 * no sysfs entry, and for overlay/bind mounts. Best-effort: returns -1 when
 * the filesystem has no block device (tmpfs, network) or files are missing. */
static int rotational_from_mountinfo(const char *root) {
    char *rp = realpath(root, NULL);
    if (!rp) return -1;
    FILE *f = fopen("/proc/self/mountinfo", "re");
    if (!f) {
        free(rp);
        return -1;
    }
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;
    char best_src[PATH_MAX] = "";
    size_t best_len = 0;
    while ((len = getline(&line, &cap, f)) > 0) {
        if (len > 0 && line[len - 1] == '\n') line[len - 1] = '\0';
        /* id parent major:minor root mountpoint options ... - fstype source */
        char *save = NULL;
        char *tok = strtok_r(line, " ", &save);
        for (int i = 0; i < 3 && tok; i++) tok = strtok_r(NULL, " ", &save);
        char *mp = strtok_r(NULL, " ", &save); /* field 5: mountpoint */
        if (!mp) continue;
        mountinfo_unescape(mp);
        char *dash = NULL;
        while ((tok = strtok_r(NULL, " ", &save))) {
            if (strcmp(tok, "-") == 0) {
                dash = tok;
                break;
            }
        }
        if (!dash) continue;
        tok = strtok_r(NULL, " ", &save); /* fstype */
        char *src = tok ? strtok_r(NULL, " ", &save) : NULL;
        if (!src) continue;
        mountinfo_unescape(src);
        size_t mplen = strlen(mp);
        if (mplen == 0) continue;
        int match = (mplen == 1 && mp[0] == '/') ||
                    (strncmp(rp, mp, mplen) == 0 &&
                     (rp[mplen] == '\0' || rp[mplen] == '/'));
        if (match && (best_len == 0 || mplen > best_len)) {
            best_len = mplen;
            if (snprintf(best_src, sizeof best_src, "%s", src) >=
                (int)sizeof best_src)
                best_len = 0;
        }
    }
    free(line);
    fclose(f);
    free(rp);
    if (best_len == 0 || best_src[0] != '/') return -1;
    struct stat st;
    if (stat(best_src, &st) != 0 || !S_ISBLK(st.st_mode)) return -1;
    return rotational_for_dev(st.st_rdev);
}

static int device_is_rotational(dev_t dev, const char *root) {
    int v = rotational_for_dev(dev);
    if (v >= 0) return v;
    return rotational_from_mountinfo(root);
}

/* Parses a cgroup v2 cpu.max file. Returns the rounded-up CPU allowance, or 0
 * for "max", a malformed file or a missing file. */
static int parse_cpu_max(const char *path) {
    FILE *f = fopen(path, "re");
    if (!f) return 0;
    char quota[32], period[32];
    int got = fscanf(f, "%31s %31s", quota, period);
    fclose(f);
    if (got != 2 || strcmp(quota, "max") == 0) return 0;
    char *e1 = NULL, *e2 = NULL;
    long q = strtol(quota, &e1, 10);
    long p = strtol(period, &e2, 10);
    if (e1 == quota || e2 == period || q <= 0 || p <= 0) return 0;
    long lim = (q + p - 1) / p;
    if (lim < 1) lim = 1;
    if (lim > 1024) lim = 1024;
    return (int)lim;
}

/* cgroup v1 stores quota and period in two files. */
static int parse_cgroup_v1_dir(const char *dir) {
    char quota[PATH_MAX], period[PATH_MAX];
    if (snprintf(quota, sizeof quota, "%s/cpu.cfs_quota_us", dir) >=
            (int)sizeof quota ||
        snprintf(period, sizeof period, "%s/cpu.cfs_period_us", dir) >=
            (int)sizeof period)
        return 0;
    long q = read_small_long(quota);
    long p = read_small_long(period);
    if (q <= 0 || p <= 0) return 0;
    long lim = (q + p - 1) / p;
    if (lim < 1) lim = 1;
    if (lim > 1024) lim = 1024;
    return (int)lim;
}

/* Walks a cgroup path and its ancestors, returning the tightest CPU limit.
 * Reads the controller hierarchy because the limit may sit on a parent slice
 * while the leaf reports "max". */
static int cgroup_walk_limit(const char *base, const char *rel, int v2) {
    if (!rel || rel[0] != '/' || strstr(rel, "..")) return 0;
    char dir[PATH_MAX];
    int n = snprintf(dir, sizeof dir, "%s%s", base, rel);
    if (n <= 0 || (size_t)n >= sizeof dir) return 0;
    size_t baselen = strlen(base);
    int best = 0;
    for (;;) {
        char file[PATH_MAX];
        int lim = 0;
        if (v2) {
            int fn = snprintf(file, sizeof file, "%s/cpu.max", dir);
            if (fn > 0 && (size_t)fn < sizeof file)
                lim = parse_cpu_max(file);
        } else {
            lim = parse_cgroup_v1_dir(dir);
        }
        if (lim > 0 && (best == 0 || lim < best)) best = lim;
        if (strlen(dir) <= baselen) break;
        char *slash = strrchr(dir, '/');
        if (!slash || (size_t)(slash - dir) < baselen) break;
        *slash = '\0';
    }
    return best;
}

/* Rounded-up CPU allowance from cgroup v2 (cpu.max) or v1, or 0 if unlimited
 * / unavailable. */
static int cgroup_cpu_limit(void) {
    FILE *f = fopen("/proc/self/cgroup", "re");
    if (!f) return parse_cpu_max("/sys/fs/cgroup/cpu.max");
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;
    int limit = 0;
    while ((len = getline(&line, &cap, f)) > 0) {
        if (len > 0 && line[len - 1] == '\n') line[len - 1] = '\0';
        if (strncmp(line, "0::", 3) == 0) {
            int v = cgroup_walk_limit("/sys/fs/cgroup", line + 3, 1);
            if (v > 0 && (limit == 0 || v < limit)) limit = v;
            continue;
        }
        char *save = NULL;
        char *id = strtok_r(line, ":", &save);
        char *ctrls = strtok_r(NULL, ":", &save);
        char *path = strtok_r(NULL, ":", &save);
        (void)id;
        if (!ctrls || !path) continue;
        int has_cpu = 0;
        char *c = ctrls;
        while (c && *c) {
            char *comma = strchr(c, ',');
            if (comma) *comma = '\0';
            if (strcmp(c, "cpu") == 0) has_cpu = 1;
            c = comma ? comma + 1 : NULL;
        }
        if (!has_cpu) continue;
        const char *bases[2] = {"/sys/fs/cgroup/cpu,cpuacct",
                                "/sys/fs/cgroup/cpu"};
        for (int i = 0; i < 2; i++) {
            int v = cgroup_walk_limit(bases[i], path, 0);
            if (v > 0) {
                if (limit == 0 || v < limit) limit = v;
                break;
            }
        }
    }
    free(line);
    fclose(f);
    if (limit == 0) limit = parse_cpu_max("/sys/fs/cgroup/cpu.max");
    return limit;
}
#endif

/* Picks the scan worker count from the online CPUs, cgroup CPU allowance and
 * the target device's seek profile. Parallel metadata reads help on SSDs,
 * RAM-backed and network filesystems, while a rotational disk gains less and
 * loses throughput to seek thrashing, so it is capped at two workers. */
static int choose_scan_workers(dev_t dev, const char *root) {
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    int nw = ncpu > 1 ? (int)ncpu : 1;
    if (nw > 4) nw = 4;
#if defined(__linux__)
    int cg = cgroup_cpu_limit();
    if (cg > 0 && cg < nw) nw = cg;
    if (device_is_rotational(dev, root) == 1 && nw > 2) nw = 2;
#else
    (void)dev;
    (void)root;
#endif
    const char *ev = getenv("ATLAS_DISK_THREADS");
    if (ev && *ev) {
        char *end = NULL;
        long v = strtol(ev, &end, 10);
        if (end && *end == '\0' && v >= 1 && v <= 8) nw = (int)v;
    }
    if (nw < 1) nw = 1;
    if (nw > 8) nw = 8;
    return nw;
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

    ScanPool pool;
    memset(&pool, 0, sizeof pool);
    pool.prog = prog;
    pthread_mutex_init(&pool.hl_lock, NULL);
    pthread_mutex_init(&pool.lock, NULL);
    pthread_cond_init(&pool.work_cv, NULL);

    ScanTask *root_task = calloc(1, sizeof *root_task);
    if (!root_task) {
        pthread_cond_destroy(&pool.work_cv);
        pthread_mutex_destroy(&pool.lock);
        pthread_mutex_destroy(&pool.hl_lock);
        if (err && errsz) snprintf(err, errsz, "out of memory");
        return NULL;
    }
    root_task->path = dup_str(root);
    root_task->name = dup_str(root);
    root_task->depth = 0;
    root_task->parent = NULL;
    if (!root_task->path || !root_task->name) {
        free(root_task->path);
        free(root_task->name);
        free(root_task);
        pthread_cond_destroy(&pool.work_cv);
        pthread_mutex_destroy(&pool.lock);
        pthread_mutex_destroy(&pool.hl_lock);
        if (err && errsz) snprintf(err, errsz, "out of memory");
        return NULL;
    }
    pool.root_task = root_task;
    pool.all = root_task;
    pool.qhead = pool.qtail = root_task;

    Worker workers[8];
    pthread_t tids[8];
    int nw = choose_scan_workers(rst.st_dev, root);
    for (int i = 0; i < nw; i++) memset(&workers[i], 0, sizeof workers[i]);

    int started = 0;
    for (int i = 1; i < nw; i++) {
        workers[i].pool = &pool;
        if (pthread_create(&tids[i], NULL, worker_main, &workers[i]) == 0)
            started++;
        else
            workers[i].pool = NULL;
    }
    if (started == 0) {
        /* Could not spawn helpers: scan on this thread. */
        workers[0].pool = &pool;
        worker_main(&workers[0]);
    } else {
        workers[0].pool = &pool;
        /* The main thread also works as a scanner. */
        worker_main(&workers[0]);
    }
    for (int i = 1; i < nw; i++) {
        if (workers[i].pool) pthread_join(tids[i], NULL);
    }
    for (int i = 0; i < nw; i++) {
        if (workers[i].pool) local_flush(&pool, &workers[i]);
    }

    /* Wait for completion: workers leave when root is set or aborted. Since
     * every worker (including this thread) only exits after root/abort, the
     * pool is settled here. */
    DiskNode *tree = pool.root;
    bool cancelled = pool.cancelled;
    bool oom = pool.oom;
    if (tree && cancelled) {
        /* Cancellation won the race; discard the partial tree. */
        disk_node_free(tree);
        tree = NULL;
        pool.root = NULL;
        pool.root_task->node = NULL;
    }
    if (!tree) {
        if (pool.root_task && pool.root_task->node) {
            disk_node_free(pool.root_task->node);
            pool.root_task->node = NULL;
        }
        if (err && errsz) {
            if (cancelled) snprintf(err, errsz, "scan cancelled");
            else if (oom) snprintf(err, errsz, "out of memory");
            else snprintf(err, errsz, "%s: could not scan", root);
        }
    }

    for (ScanTask *t = pool.all; t;) {
        ScanTask *next = t->anext;
        /* Tasks that never merged into their parent still own a partial
         * node after an abort or OOM; drop it here so nothing leaks. */
        if (t != pool.root_task && t->node) {
            disk_node_free(t->node);
            t->node = NULL;
        }
        free(t->path);
        free(t->name);
        free(t);
        t = next;
    }
    hl_free(&pool.hl);
    pthread_cond_destroy(&pool.work_cv);
    pthread_mutex_destroy(&pool.lock);
    pthread_mutex_destroy(&pool.hl_lock);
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
