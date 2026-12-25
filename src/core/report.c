#include "core/report.h"

#include "core/util.h"

#include <stdio.h>
#include <string.h>

#ifndef DISK_VERSION
#define DISK_VERSION "0.3.0"
#endif

static void text_row(const DiskNode *node, int depth, FILE *out) {
    char disk[32], size[32], files[48], dirs[48], errors[32];
    disk_format_bytes(node->disk, disk, sizeof disk);
    disk_format_bytes(node->size, size, sizeof size);
    disk_format_number(node->files, files, sizeof files);
    disk_format_number(node->dirs, dirs, sizeof dirs);
    disk_format_number(node->errors, errors, sizeof errors);
    for (int i = 0; i < depth; i++) fputs("  ", out);
    fprintf(out, "%10s %10s %14s %10s %9s  ", disk, size, files, dirs, errors);
    if (!node->parent) {
        disk_write_utf8(out, node->name ? node->name : "");
    } else if (node->kind == DISK_NODE_DIR) {
        disk_write_utf8(out, node->name ? node->name : "");
        fputc('/', out);
    } else if (node->kind == DISK_NODE_OTHER) {
        fprintf(out, "other files (%llu)", node->files);
    } else {
        disk_write_utf8(out, node->name ? node->name : "");
    }
    fputc('\n', out);
}

static void text_walk(const DiskNode *node, int depth, int max_depth,
                      size_t top, FILE *out) {
    text_row(node, depth, out);
    if (depth >= max_depth) return;
    size_t limit = node->nchildren;
    if (top > 0 && limit > top) limit = top;
    for (size_t i = 0; i < limit; i++)
        text_walk(node->children[i], depth + 1, max_depth, top, out);
    if (limit < node->nchildren) {
        for (int i = 0; i < depth + 1; i++) fputs("  ", out);
        fprintf(out, "... %zu more entries\n", node->nchildren - limit);
    }
}

void disk_report_text(const DiskNode *root, FILE *out, int depth, size_t top) {
    if (!out) return;
    if (!root) {
        fputs("(no data)\n", out);
        return;
    }
    if (depth < 0) depth = 0;
    if (depth > 64) depth = 64;
    fputs("    on disk   apparent            files       dirs    errors  name\n",
          out);
    text_walk(root, 0, depth, top, out);
}

static void json_node(const DiskNode *node, FILE *out, int depth, int max_depth,
                      size_t top, bool root) {
    fputc('{', out);
    if (root) {
        fputs("\"node\":\"atlas-disk\",\"contract\":1,\"version\":\""
              DISK_VERSION "\",\"root\":", out);
        disk_json_string(out, node->name ? node->name : "");
        fputs(",\"disk\":", out);
        fprintf(out, "%llu", node->disk);
        fputs(",\"size\":", out);
        fprintf(out, "%llu", node->size);
        fputs(",\"files\":", out);
        fprintf(out, "%llu", node->files);
        fputs(",\"dirs\":", out);
        fprintf(out, "%llu", node->dirs);
        fputs(",\"errors\":", out);
        fprintf(out, "%llu", node->errors);
        fputc('}', out);
        return;
    }
    fputs("\"name\":", out);
    disk_json_string(out, node->name ? node->name : "");
    fputs(",\"kind\":", out);
    if (node->kind == DISK_NODE_DIR)
        fputs("\"dir\"", out);
    else if (node->kind == DISK_NODE_OTHER)
        fputs("\"other\"", out);
    else
        fputs("\"file\"", out);
    fputs(",\"disk\":", out);
    fprintf(out, "%llu", node->disk);
    fputs(",\"size\":", out);
    fprintf(out, "%llu", node->size);
    fputs(",\"files\":", out);
    fprintf(out, "%llu", node->files);
    fputs(",\"dirs\":", out);
    fprintf(out, "%llu", node->dirs);
    fputs(",\"errors\":", out);
    fprintf(out, "%llu", node->errors);
    if (depth < max_depth && node->nchildren > 0) {
        size_t limit = node->nchildren;
        if (top > 0 && limit > top) limit = top;
        fputs(",\"children\":[", out);
        for (size_t i = 0; i < limit; i++) {
            if (i) fputc(',', out);
            json_node(node->children[i], out, depth + 1, max_depth, top,
                      false);
        }
        fputc(']', out);
    }
    fputc('}', out);
}

void disk_report_json(const DiskNode *root, FILE *out, int depth, size_t top,
                      unsigned long long elapsed_ms) {
    if (!out) return;
    if (depth < 0) depth = 0;
    if (depth > 64) depth = 64;
    if (!root) {
        fputs("{\"node\":\"atlas-disk\",\"contract\":1,\"version\":\""
              DISK_VERSION "\",\"present\":false}\n",
              out);
        return;
    }
    fputs("{\"node\":\"atlas-disk\",\"contract\":1,\"version\":\""
          DISK_VERSION "\",\"present\":true,\"root\":",
          out);
    disk_json_string(out, root->name ? root->name : "");
    fputs(",\"disk\":", out);
    fprintf(out, "%llu", root->disk);
    fputs(",\"size\":", out);
    fprintf(out, "%llu", root->size);
    fputs(",\"files\":", out);
    fprintf(out, "%llu", root->files);
    fputs(",\"dirs\":", out);
    fprintf(out, "%llu", root->dirs);
    fputs(",\"errors\":", out);
    fprintf(out, "%llu", root->errors);
    fputs(",\"elapsed_ms\":", out);
    fprintf(out, "%llu", elapsed_ms);
    if (depth >= 0 && root->nchildren > 0) {
        size_t limit = root->nchildren;
        if (top > 0 && limit > top) limit = top;
        fputs(",\"children\":[", out);
        for (size_t i = 0; i < limit; i++) {
            if (i) fputc(',', out);
            json_node(root->children[i], out, 1, depth, top, false);
        }
        fputc(']', out);
    }
    fputs("}\n", out);
}
