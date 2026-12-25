#include "core/mesh.h"
#include "core/report.h"
#include "core/scan.h"
#include "core/status.h"
#include "ui/disk_ui.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef DISK_VERSION
#define DISK_VERSION "0.4.0"
#endif

static DiskProgress *g_progress;

static void on_signal(int sig) {
    (void)sig;
    if (g_progress) g_progress->cancel = 1;
}

static unsigned long long now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (unsigned long long)ts.tv_sec * 1000ULL +
           (unsigned long long)(ts.tv_nsec / 1000000L);
}

static void print_help(const char *prog) {
    printf("Quasar (atlas-disk) %s — disk-usage treemap for the ATLAS desktop\n"
           "Usage: %s [options] [path]\n\n"
           "Options:\n"
           "  --ui               open the window (no path shows the location\n"
           "                     chooser; a path scans it directly)\n"
           "  --json             print the report as JSON\n"
           "  --depth N          report depth (default 2, 0 = summary only)\n"
           "  --top N            children per directory (default 12, 0 = all)\n"
           "  --status [--json]  print the published ATLAS status JSON\n"
           "  --mesh [--json]    print sibling ATLAS constellation nodes\n"
           "  --version          print version\n"
           "  --help             show this help\n",
           DISK_VERSION, prog);
}

int main(int argc, char **argv) {
    const char *path = NULL;
    bool path_given = false;
    bool json = false;
    bool ui = false;
    bool status = false;
    bool mesh = false;
    bool version = false;
    bool help = false;
    int depth = 2;
    size_t top = 12;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--ui") == 0) {
            ui = true;
        } else if (strcmp(a, "--json") == 0) {
            json = true;
        } else if (strcmp(a, "--status") == 0) {
            status = true;
        } else if (strcmp(a, "--mesh") == 0) {
            mesh = true;
        } else if (strcmp(a, "--version") == 0) {
            version = true;
        } else if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            help = true;
        } else if (strcmp(a, "--depth") == 0 || strcmp(a, "--top") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "atlas-disk: %s needs a value\n", a);
                return 2;
            }
            char *end = NULL;
            long v = strtol(argv[++i], &end, 10);
            if (!end || *end || v < 0 || v > 64) {
                fprintf(stderr, "atlas-disk: invalid value for %s\n", a);
                return 2;
            }
            if (strcmp(a, "--depth") == 0)
                depth = (int)v;
            else
                top = (size_t)v;
        } else if (a[0] == '-' && a[1] != '\0') {
            fprintf(stderr, "atlas-disk: unknown option %s\n", a);
            return 2;
        } else if (!path) {
            path = a;
            path_given = true;
        } else {
            fprintf(stderr, "atlas-disk: only one path may be given\n");
            return 2;
        }
    }

    if (help) {
        print_help(argv[0]);
        return 0;
    }
    if (version) {
        printf("Quasar %s (atlas-disk)\n", DISK_VERSION);
        return 0;
    }
    if (status) {
        if (json) return disk_status_print_json();
        return disk_status_print_json();
    }
    if (mesh) return disk_mesh_print(json);

    if (ui) {
        if (json) {
            fprintf(stderr, "atlas-disk: --ui and --json cannot be combined\n");
            return 2;
        }
        return disk_ui_run(path_given ? path : NULL);
    }
    if (!path || !path[0]) path = ".";

    DiskProgress prog;
    disk_progress_init(&prog);
    g_progress = &prog;
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    unsigned long long start = now_ms();
    char err[512] = "";
    DiskNode *tree = disk_scan(path, &prog, err, sizeof err);
    unsigned long long elapsed = now_ms() - start;
    g_progress = NULL;
    disk_progress_destroy(&prog);

    if (!tree) {
        fprintf(stderr, "atlas-disk: %s\n", err[0] ? err : "scan failed");
        return 1;
    }
    if (json)
        disk_report_json(tree, stdout, depth, top, elapsed);
    else
        disk_report_text(tree, stdout, depth, top);
    disk_node_free(tree);
    return 0;
}
