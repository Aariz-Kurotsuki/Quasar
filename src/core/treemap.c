#include "core/treemap.h"

#include <stdlib.h>
#include <string.h>

#define DISK_LAYOUT_MAX 40000
#define DISK_LAYOUT_MIN_AREA 1.0
#define DISK_LAYOUT_MAX_DEPTH 32

typedef struct {
    const DiskNode *node;
    double weight;
} Weighted;

typedef struct {
    DiskLayout *out;
    bool use_disk;
    bool oom;
    bool full;
} Builder;

static int weighted_cmp(const void *a, const void *b) {
    const Weighted *wa = a;
    const Weighted *wb = b;
    if (wa->weight != wb->weight) return wa->weight > wb->weight ? -1 : 1;
    const char *sa = wa->node->name ? wa->node->name : "";
    const char *sb = wb->node->name ? wb->node->name : "";
    return strcmp(sa, sb);
}

static bool layout_emit(Builder *b, const DiskNode *node, double x, double y,
                        double w, double h, int depth) {
    if (b->oom || b->full) return !b->oom;
    DiskLayout *l = b->out;
    if (l->count == l->cap) {
        if (l->count >= DISK_LAYOUT_MAX) {
            b->full = true;
            return true;
        }
        size_t ncap = l->cap ? l->cap * 2 : 64;
        if (ncap > DISK_LAYOUT_MAX) ncap = DISK_LAYOUT_MAX;
        DiskRect *ni = realloc(l->items, ncap * sizeof *ni);
        if (!ni) {
            b->oom = true;
            return false;
        }
        l->items = ni;
        l->cap = ncap;
    }
    DiskRect *r = &l->items[l->count++];
    r->node = node;
    r->x = x;
    r->y = y;
    r->w = w;
    r->h = h;
    r->depth = depth;
    return true;
}

static double worst_ratio(double sum, double max_a, double min_a,
                          double short_side) {
    if (sum <= 0 || short_side <= 0 || min_a <= 0) return 1e30;
    double thick = sum / short_side;
    if (thick <= 0) return 1e30;
    double long_side = max_a / thick;
    double short_len = min_a / thick;
    double r1 = long_side > thick ? long_side / thick : thick / long_side;
    double r2 = short_len > thick ? short_len / thick : thick / short_len;
    if (!(r1 > 0) || r1 > 1e300) return 1e30;
    if (!(r2 > 0) || r2 > 1e300) return 1e30;
    return r1 > r2 ? r1 : r2;
}

static void layout_children(Builder *b, const DiskNode *parent, double x,
                            double y, double w, double h, int depth);

static void layout_node_children(Builder *b, const DiskNode *node, double x,
                                 double y, double w, double h, int depth) {
    if (b->oom || b->full || depth >= DISK_LAYOUT_MAX_DEPTH) return;
    if (!node || node->nchildren == 0 || w <= 0 || h <= 0) return;
    if (w * h < DISK_LAYOUT_MIN_AREA) return;
    layout_children(b, node, x, y, w, h, depth + 1);
}

static void layout_children(Builder *b, const DiskNode *parent, double x,
                            double y, double w, double h, int depth) {
    size_t n = parent->nchildren;
    Weighted *items = calloc(n, sizeof *items);
    if (!items) {
        b->oom = true;
        return;
    }
    size_t m = 0;
    double total = 0.0;
    for (size_t i = 0; i < n; i++) {
        const DiskNode *c = parent->children[i];
        unsigned long long weight = disk_node_weight(c, b->use_disk);
        if (weight == 0) continue;
        items[m].node = c;
        items[m].weight = (double)weight;
        total += items[m].weight;
        m++;
    }
    if (m == 0 || total <= 0.0) {
        free(items);
        return;
    }
    qsort(items, m, sizeof *items, weighted_cmp);
    double scale = (w * h) / total;
    size_t i = 0;
    while (i < m && !b->oom && !b->full && w > 0 && h > 0) {
        bool vertical_strip = (w >= h);
        double short_side = vertical_strip ? h : w;
        if (short_side <= 0) break;
        size_t start = i;
        size_t end = i;
        double row_area = 0.0, max_a = 0.0, min_a = 0.0, best = 0.0;
        while (end < m) {
            double a = items[end].weight * scale;
            if (a <= 0) {
                end++;
                continue;
            }
            double new_sum = row_area + a;
            double new_max = end == start || a > max_a ? a : max_a;
            double new_min = end == start || a < min_a ? a : min_a;
            double ratio = worst_ratio(new_sum, new_max, new_min, short_side);
            if (end > start && ratio > best) break;
            row_area = new_sum;
            max_a = new_max;
            min_a = new_min;
            best = ratio;
            end++;
        }
        if (end == start) {
            i++;
            continue;
        }
        double thick = row_area / short_side;
        if (thick > (vertical_strip ? w : h))
            thick = vertical_strip ? w : h;
        double base = vertical_strip ? y : x;
        double limit = vertical_strip ? (y + h) : (x + w);
        double pos = base;
        for (size_t k = start; k < end && !b->oom && !b->full; k++) {
            double a = items[k].weight * scale;
            double len = row_area > 0 ? (a / row_area) * short_side : 0.0;
            if (k + 1 == end) len = limit - pos;
            if (len < 0) len = 0;
            if (pos + len > limit) len = limit - pos;
            double rx, ry, rw, rh;
            if (vertical_strip) {
                rx = x;
                ry = pos;
                rw = thick;
                rh = len;
            } else {
                rx = pos;
                ry = y;
                rw = len;
                rh = thick;
            }
            if (rw > 0 && rh > 0 && rw * rh >= DISK_LAYOUT_MIN_AREA) {
                if (!layout_emit(b, items[k].node, rx, ry, rw, rh, depth)) break;
                layout_node_children(b, items[k].node, rx, ry, rw, rh, depth);
            }
            pos += len;
        }
        if (vertical_strip) {
            x += thick;
            w -= thick;
            if (w < 0) w = 0;
        } else {
            y += thick;
            h -= thick;
            if (h < 0) h = 0;
        }
        i = end;
    }
    free(items);
}

bool disk_treemap_layout_ex(const DiskNode *root, double width, double height,
                            bool use_disk, DiskLayout *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    if (!root || width <= 0 || height <= 0) return true;
    out->width = width;
    out->height = height;
    out->use_disk = use_disk;
    Builder b = {.out = out, .use_disk = use_disk};
    if (!layout_emit(&b, root, 0, 0, width, height, 0) || b.oom) {
        disk_layout_free(out);
        return false;
    }
    if (root->nchildren > 0)
        layout_children(&b, root, 0, 0, width, height, 1);
    if (b.oom) {
        disk_layout_free(out);
        return false;
    }
    return true;
}

bool disk_treemap_layout(const DiskNode *root, double width, double height,
                         DiskLayout *out) {
    bool use_disk = root && root->disk > 0;
    return disk_treemap_layout_ex(root, width, height, use_disk, out);
}

void disk_layout_free(DiskLayout *layout) {
    if (!layout) return;
    free(layout->items);
    memset(layout, 0, sizeof *layout);
}

const DiskRect *disk_layout_hit(const DiskLayout *layout, double x, double y) {
    if (!layout) return NULL;
    for (size_t i = layout->count; i > 1; i--) {
        const DiskRect *r = &layout->items[i - 1];
        if (x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h)
            return r;
    }
    return NULL;
}
