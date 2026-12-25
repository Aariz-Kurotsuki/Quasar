#include "core/status.h"

#include "core/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef DISK_VERSION
#define DISK_VERSION "0.3.0"
#endif

static char *dup_str(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n + 1);
    return p;
}

static char *join_path(const char *a, const char *b) {
    if (!a || !b) return NULL;
    size_t la = strlen(a), lb = strlen(b);
    bool slash = la > 0 && a[la - 1] != '/';
    char *p = malloc(la + (slash ? 1 : 0) + lb + 1);
    if (!p) return NULL;
    memcpy(p, a, la);
    size_t pos = la;
    if (slash) p[pos++] = '/';
    memcpy(p + pos, b, lb);
    p[pos + lb] = '\0';
    return p;
}

static char *cache_root(void) {
    const char *v = getenv("ATLAS_CACHE_DIR");
    if (v && v[0]) return dup_str(v);
    v = getenv("XDG_CACHE_HOME");
    if (v && v[0]) return dup_str(v);
    const char *home = getenv("HOME");
    if (!home || !home[0]) return NULL;
    return join_path(home, ".cache");
}

char *disk_status_path(void) {
    char *root = cache_root();
    if (!root) return NULL;
    char *dir = join_path(root, "atlas-disk");
    free(root);
    if (!dir) return NULL;
    char *path = join_path(dir, "status.json");
    free(dir);
    return path;
}

int disk_status_write(const DiskStatus *st) {
    if (!st) return -1;
    char *path = disk_status_path();
    if (!path) return -1;
    char *dir = dup_str(path);
    if (!dir) {
        free(path);
        return -1;
    }
    char *slash = strrchr(dir, '/');
    if (slash) *slash = '\0';
    if (slash && disk_mkdir_p(dir, 0700) != 0) {
        free(dir);
        free(path);
        return -1;
    }
    free(dir);
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) {
        free(path);
        return -1;
    }
    fputs("{\"node\":\"atlas-disk\",\"contract\":1,\"version\":\""
          DISK_VERSION "\",\"present\":true,\"pid\":", f);
    fprintf(f, "%ld", (long)getpid());
    fputs(",\"updated\":", f);
    fprintf(f, "%ld", (long)time(NULL));
    fputs(",\"root\":", f);
    disk_json_string(f, st->root ? st->root : "");
    fputs(",\"state\":", f);
    disk_json_string(f, st->state ? st->state : "idle");
    fputs(",\"files\":", f);
    fprintf(f, "%llu", st->files);
    fputs(",\"dirs\":", f);
    fprintf(f, "%llu", st->dirs);
    fputs(",\"disk\":", f);
    fprintf(f, "%llu", st->disk);
    fputs(",\"size\":", f);
    fprintf(f, "%llu", st->size);
    fputs(",\"errors\":", f);
    fprintf(f, "%llu", st->errors);
    fputs(",\"elapsed_ms\":", f);
    fprintf(f, "%llu", st->elapsed_ms);
    fputs("}\n", f);
    if (fclose(f) != 0) {
        free(buf);
        free(path);
        return -1;
    }
    int rc = disk_write_atomic(path, buf, len, NULL, 0);
    free(buf);
    free(path);
    return rc;
}

void disk_status_remove(void) {
    char *path = disk_status_path();
    if (!path) return;
    unlink(path);
    free(path);
}

static void print_absent(void) {
    fputs("{\"node\":\"atlas-disk\",\"contract\":1,\"version\":\""
          DISK_VERSION "\",\"present\":false}\n",
          stdout);
}

int disk_status_print_json(void) {
    char *path = disk_status_path();
    if (!path) {
        print_absent();
        return 0;
    }
    char *data = NULL;
    size_t len = 0;
    if (disk_read_small_file(path, 64 * 1024, &data, &len, NULL, 0) == 0) {
        fwrite(data, 1, len, stdout);
        if (len == 0 || data[len - 1] != '\n') fputc('\n', stdout);
        free(data);
        free(path);
        return 0;
    }
    free(path);
    print_absent();
    return 0;
}
