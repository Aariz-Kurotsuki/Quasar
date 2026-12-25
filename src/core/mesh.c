#include "core/mesh.h"

#include "core/json.h"
#include "core/util.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef DISK_VERSION
#define DISK_VERSION "0.4.0"
#endif

#define DISK_MESH_STATUS_MAX (64 * 1024)
#define DISK_MESH_PATH_MAX 1024

static const char *const node_ids[DISK_MESH_COUNT] = {
    "atlas-terminal", "atex", "atfind", "atlas-edit", "atlas-monitor"};
static const char *const node_labels[DISK_MESH_COUNT] = {
    "Terminal", "ATEX", "AT-Find", "Edit", "Monitor"};

const char *disk_mesh_node_id(DiskMeshKind kind) {
    if (kind < 0 || kind >= DISK_MESH_COUNT) return "";
    return node_ids[kind];
}

const char *disk_mesh_node_label(DiskMeshKind kind) {
    if (kind < 0 || kind >= DISK_MESH_COUNT) return "";
    return node_labels[kind];
}

static char *dup_str(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n + 1);
    return p;
}

char *disk_mesh_cache_root(void) {
    const char *v = getenv("ATLAS_CACHE_DIR");
    if (v && v[0]) return dup_str(v);
    v = getenv("XDG_CACHE_HOME");
    if (v && v[0]) return dup_str(v);
    const char *home = getenv("HOME");
    if (!home || !home[0]) return NULL;
    size_t n = strlen(home);
    char *p = malloc(n + 8);
    if (!p) return NULL;
    memcpy(p, home, n);
    memcpy(p + n, "/.cache", 8);
    return p;
}

static bool parse_json_long(const char *tok, long *out) {
    if (!tok || !tok[0]) return false;
    char *end = NULL;
    errno = 0;
    long v = strtol(tok, &end, 10);
    if (errno || !end || *end) return false;
    *out = v;
    return true;
}

static bool parse_json_ull(const char *tok, unsigned long long *out) {
    if (!tok || !tok[0] || tok[0] == '-') return false;
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(tok, &end, 10);
    if (errno || !end || *end) return false;
    *out = v;
    return true;
}

static bool parse_json_pct(const char *tok, double *out) {
    if (!tok || !tok[0]) return false;
    char *end = NULL;
    errno = 0;
    double v = strtod(tok, &end);
    if (errno || !end || *end || !(v >= 0.0) || v > 100.0) return false;
    *out = v;
    return true;
}

static bool pid_alive(long pid) {
    if (pid <= 0 || pid > 2147483647L) return false;
    if (kill((pid_t)pid, 0) == 0) return true;
    return errno == EPERM;
}

static void mesh_load_node(DiskMeshNode *n, const char *cache_root,
                           DiskMeshKind kind) {
    memset(n, 0, sizeof *n);
    if (!cache_root || !cache_root[0]) return;
    char path[DISK_MESH_PATH_MAX];
    int written = snprintf(path, sizeof path, "%s/%s/status.json", cache_root,
                           disk_mesh_node_id(kind));
    if (written < 0 || (size_t)written >= sizeof path) return;
    char *data = NULL;
    if (disk_read_small_file(path, DISK_MESH_STATUS_MAX, &data, NULL, NULL, 0) != 0)
        return;

    char node_id[40] = "";
    char present[16] = "";
    if (!disk_json_get_field(data, "node", node_id, sizeof node_id) ||
        strcmp(node_id, disk_mesh_node_id(kind)) != 0 ||
        !disk_json_get_field(data, "present", present, sizeof present) ||
        strcmp(present, "true") != 0) {
        free(data);
        return;
    }

    char tok[64] = "";
    long pid = 0;
    bool has_pid = disk_json_get_field(data, "pid", tok, sizeof tok) &&
                   parse_json_long(tok, &pid);
    if (has_pid && !pid_alive(pid)) {
        free(data);
        return;
    }
    /* Interactive nodes hold a live pid; AT-Find publishes index state and
     * normally has no pid field at all. */
    if (kind != DISK_MESH_ATFIND && !has_pid) {
        free(data);
        return;
    }

    n->present = true;
    n->pid = has_pid ? pid : 0;
    disk_json_get_field(data, "version", n->version, sizeof n->version);
    if (disk_json_get_field(data, "updated", tok, sizeof tok)) {
        long u = 0;
        if (parse_json_long(tok, &u)) n->updated = u;
    }
    if (kind == DISK_MESH_TERMINAL) {
        disk_json_get_field(data, "cwd", n->path, sizeof n->path);
        disk_json_get_field(data, "theme", n->theme, sizeof n->theme);
        disk_json_get_field(data, "branch", n->branch, sizeof n->branch);
    } else if (kind == DISK_MESH_ATEX) {
        disk_json_get_field(data, "cwd", n->path, sizeof n->path);
    } else if (kind == DISK_MESH_ATFIND) {
        disk_json_get_field(data, "root", n->path, sizeof n->path);
        if (disk_json_get_field(data, "entries", tok, sizeof tok)) {
            unsigned long long entries = 0;
            if (parse_json_ull(tok, &entries)) n->entries = entries;
        }
    } else if (kind == DISK_MESH_EDIT) {
        disk_json_get_field(data, "path", n->path, sizeof n->path);
        disk_json_get_field(data, "lang", n->lang, sizeof n->lang);
        disk_json_get_field(data, "theme", n->theme, sizeof n->theme);
    } else if (kind == DISK_MESH_MONITOR) {
        snprintf(n->state, sizeof n->state, "live");
        if (disk_json_get_field(data, "state", tok, sizeof tok)) {
            if (strcmp(tok, "paused") == 0)
                snprintf(n->state, sizeof n->state, "paused");
            else if (strcmp(tok, "live") == 0)
                snprintf(n->state, sizeof n->state, "live");
        }
        if (disk_json_get_field(data, "cpu", tok, sizeof tok))
            parse_json_pct(tok, &n->cpu);
        if (disk_json_get_field(data, "mem_pct", tok, sizeof tok))
            parse_json_pct(tok, &n->mem_pct);
    }
    free(data);
}

void disk_mesh_load_root(DiskMesh *mesh, const char *cache_root) {
    if (!mesh) return;
    memset(mesh, 0, sizeof *mesh);
    for (int k = 0; k < DISK_MESH_COUNT; k++)
        mesh_load_node(&mesh->node[k], cache_root, (DiskMeshKind)k);
}

void disk_mesh_load(DiskMesh *mesh) {
    if (!mesh) return;
    char *root = disk_mesh_cache_root();
    disk_mesh_load_root(mesh, root);
    free(root);
}

static void format_count(char *out, size_t outsz, unsigned long long v) {
    if (v < 1000ULL)
        snprintf(out, outsz, "%llu", v);
    else if (v < 1000000ULL)
        snprintf(out, outsz, "%.1fK", (double)v / 1000.0);
    else if (v < 1000000000ULL)
        snprintf(out, outsz, "%.1fM", (double)v / 1000000.0);
    else
        snprintf(out, outsz, "%.1fB", (double)v / 1000000000.0);
}

static void short_path(char *out, size_t outsz, const char *path) {
    if (!out || outsz == 0) return;
    out[0] = '\0';
    if (!path || !path[0]) return;
    char tmp[DISK_MESH_PATH_MAX];
    const char *home = getenv("HOME");
    if (home && home[0]) {
        size_t hl = strlen(home);
        if (strncmp(path, home, hl) == 0 &&
            (path[hl] == '/' || path[hl] == '\0'))
            snprintf(tmp, sizeof tmp, "~%s", path + hl);
        else
            snprintf(tmp, sizeof tmp, "%s", path);
    } else {
        snprintf(tmp, sizeof tmp, "%s", path);
    }
    if (strlen(tmp) > 26) {
        const char *slash = strrchr(tmp, '/');
        if (slash && slash[1])
            snprintf(out, outsz, "…/%s", slash + 1);
        else
            snprintf(out, outsz, "%.25s…", tmp);
        return;
    }
    snprintf(out, outsz, "%s", tmp);
}

char *disk_mesh_summary(const DiskMesh *mesh) {
    if (!mesh) return NULL;
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) return NULL;
    int shown = 0;
    for (int k = 0; k < DISK_MESH_COUNT; k++) {
        const DiskMeshNode *n = &mesh->node[k];
        if (!n->present) continue;
        if (shown++) fputs("   ", f);
        fputs("● ", f);
        if (k == DISK_MESH_TERMINAL) {
            char p[64];
            short_path(p, sizeof p, n->path);
            fputs("Terminal ", f);
            if (p[0]) fputs(p, f);
            if (n->theme[0]) fprintf(f, " (%s)", n->theme);
        } else if (k == DISK_MESH_ATEX) {
            char p[64];
            short_path(p, sizeof p, n->path);
            fputs("ATEX ", f);
            if (p[0])
                fputs(p, f);
            else
                fputs("running", f);
        } else if (k == DISK_MESH_ATFIND) {
            char cnt[32];
            format_count(cnt, sizeof cnt, n->entries);
            fprintf(f, "AT-Find %s files", cnt);
        } else if (k == DISK_MESH_EDIT) {
            const char *base = n->path[0] ? strrchr(n->path, '/') : NULL;
            base = base && base[1] ? base + 1 : n->path;
            fprintf(f, "Edit %s", base[0] ? base : "idle");
        } else if (k == DISK_MESH_MONITOR) {
            if (strcmp(n->state, "paused") == 0)
                fputs("Monitor paused", f);
            else
                fprintf(f, "Monitor %.0f%% CPU", n->cpu);
        }
    }
    if (fclose(f) != 0) {
        free(buf);
        return NULL;
    }
    if (!shown) {
        free(buf);
        return NULL;
    }
    return buf;
}

char *disk_mesh_details(const DiskMesh *mesh) {
    if (!mesh) return NULL;
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) return NULL;
    int shown = 0;
    for (int k = 0; k < DISK_MESH_COUNT; k++) {
        const DiskMeshNode *n = &mesh->node[k];
        if (!n->present) continue;
        shown++;
        if (k == DISK_MESH_TERMINAL) {
            fprintf(f, "ATLAS Terminal — %s", n->path[0] ? n->path : "?");
            if (n->theme[0]) fprintf(f, " (theme %s", n->theme);
            if (n->branch[0])
                fprintf(f, "%sbranch %s", n->theme[0] ? ", " : " (",
                        n->branch);
            if (n->theme[0] || n->branch[0]) fputs(")", f);
            if (n->version[0]) fprintf(f, " v%s", n->version);
        } else if (k == DISK_MESH_ATEX) {
            fprintf(f, "ATEX — %s", n->path[0] ? n->path : "?");
            if (n->version[0]) fprintf(f, " (v%s)", n->version);
        } else if (k == DISK_MESH_ATFIND) {
            fprintf(f, "AT-Find — %llu files indexed", n->entries);
            if (n->path[0]) fprintf(f, " at %s", n->path);
            if (n->version[0]) fprintf(f, " (v%s)", n->version);
        } else if (k == DISK_MESH_EDIT) {
            fprintf(f, "ATLAS Edit — %s", n->path[0] ? n->path : "untitled");
            if (n->lang[0]) fprintf(f, " (%s)", n->lang);
            if (n->theme[0]) fprintf(f, ", theme %s", n->theme);
            if (n->version[0]) fprintf(f, " v%s", n->version);
        } else if (k == DISK_MESH_MONITOR) {
            fprintf(f, "ATLAS Monitor — %.1f%% CPU, %.1f%% memory, %s",
                    n->cpu, n->mem_pct, n->state[0] ? n->state : "live");
            if (n->version[0]) fprintf(f, " (v%s)", n->version);
        }
        fputc('\n', f);
    }
    if (fclose(f) != 0) {
        free(buf);
        return NULL;
    }
    if (!shown) {
        free(buf);
        return NULL;
    }
    return buf;
}

char *disk_mesh_json(const DiskMesh *mesh) {
    if (!mesh) return NULL;
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) return NULL;
    fputs("{\"node\":\"atlas-disk\",\"contract\":1,\"version\":\""
          DISK_VERSION "\",\"mesh\":{",
          f);
    for (int k = 0; k < DISK_MESH_COUNT; k++) {
        const DiskMeshNode *n = &mesh->node[k];
        if (k) fputc(',', f);
        disk_json_string(f, disk_mesh_node_id((DiskMeshKind)k));
        fputc(':', f);
        if (!n->present) {
            fputs("{\"present\":false}", f);
            continue;
        }
        fputs("{\"present\":true", f);
        if (n->pid) fprintf(f, ",\"pid\":%ld", n->pid);
        if (n->updated) fprintf(f, ",\"updated\":%ld", n->updated);
        fputs(",\"version\":", f);
        disk_json_string(f, n->version);
        if (k == DISK_MESH_TERMINAL) {
            fputs(",\"cwd\":", f);
            disk_json_string(f, n->path);
            fputs(",\"theme\":", f);
            disk_json_string(f, n->theme);
            fputs(",\"branch\":", f);
            disk_json_string(f, n->branch);
        } else if (k == DISK_MESH_ATEX) {
            fputs(",\"cwd\":", f);
            disk_json_string(f, n->path);
        } else if (k == DISK_MESH_ATFIND) {
            fprintf(f, ",\"entries\":%llu", n->entries);
            fputs(",\"root\":", f);
            disk_json_string(f, n->path);
        } else if (k == DISK_MESH_EDIT) {
            fputs(",\"path\":", f);
            disk_json_string(f, n->path);
            fputs(",\"lang\":", f);
            disk_json_string(f, n->lang);
            fputs(",\"theme\":", f);
            disk_json_string(f, n->theme);
        } else if (k == DISK_MESH_MONITOR) {
            fprintf(f, ",\"cpu\":%.2f,\"mem_pct\":%.2f,\"state\":", n->cpu,
                    n->mem_pct);
            disk_json_string(f, n->state[0] ? n->state : "live");
        }
        fputc('}', f);
    }
    fputs("}}\n", f);
    if (fclose(f) != 0) {
        free(buf);
        return NULL;
    }
    return buf;
}

int disk_mesh_print(bool json) {
    DiskMesh mesh;
    disk_mesh_load(&mesh);
    if (json) {
        char *out = disk_mesh_json(&mesh);
        if (!out) return 1;
        fputs(out, stdout);
        free(out);
        return 0;
    }
    for (int k = 0; k < DISK_MESH_COUNT; k++) {
        const DiskMeshNode *n = &mesh.node[k];
        printf("%s\t%s", disk_mesh_node_id((DiskMeshKind)k),
               n->present ? "present" : "absent");
        if (n->present) {
            if (n->version[0]) printf("\tversion=%s", n->version);
            if (k == DISK_MESH_TERMINAL) {
                if (n->path[0]) printf("\tcwd=%s", n->path);
                if (n->theme[0]) printf("\ttheme=%s", n->theme);
                if (n->branch[0]) printf("\tbranch=%s", n->branch);
            } else if (k == DISK_MESH_ATEX) {
                if (n->path[0]) printf("\tcwd=%s", n->path);
            } else if (k == DISK_MESH_ATFIND) {
                printf("\tentries=%llu", n->entries);
                if (n->path[0]) printf("\troot=%s", n->path);
            } else if (k == DISK_MESH_EDIT) {
                if (n->path[0]) printf("\tpath=%s", n->path);
                if (n->lang[0]) printf("\tlang=%s", n->lang);
                if (n->theme[0]) printf("\ttheme=%s", n->theme);
            } else if (k == DISK_MESH_MONITOR) {
                printf("\tcpu=%.2f\tmem_pct=%.2f", n->cpu, n->mem_pct);
                if (n->state[0]) printf("\tstate=%s", n->state);
            }
        }
        putchar('\n');
    }
    return 0;
}
