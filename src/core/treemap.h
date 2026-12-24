#ifndef ATLAS_DISK_TREEMAP_H
#define ATLAS_DISK_TREEMAP_H

#include <stdbool.h>
#include <stddef.h>

#include "core/scan.h"

/* Display-free squarified treemap layout. Rectangles partition tightly inside
 * the requested width/height; tiny/overflowing nodes are omitted while the
 * remaining partition stays inside bounds. */

typedef struct {
    const DiskNode *node;
    double x, y, w, h;
    int depth;
} DiskRect;

typedef struct {
    DiskRect *items;
    size_t count;
    size_t cap;
    double width, height;
    bool use_disk;
} DiskLayout;

bool disk_treemap_layout(const DiskNode *root, double width, double height,
                         DiskLayout *out);
/* Like disk_treemap_layout but allows choosing allocated (true) or apparent
 * (false) bytes as the weight. */
bool disk_treemap_layout_ex(const DiskNode *root, double width, double height,
                            bool use_disk, DiskLayout *out);
void disk_layout_free(DiskLayout *layout);
/* Returns the deepest non-root rectangle containing (x,y), or NULL. */
const DiskRect *disk_layout_hit(const DiskLayout *layout, double x, double y);

#endif
