#ifndef ATLAS_DISK_REPORT_H
#define ATLAS_DISK_REPORT_H

#include <stddef.h>
#include <stdio.h>

#include "core/scan.h"

/* Human text and JSON reports for CLI output and status snapshots. */

/* Prints root and up to depth child levels (0 = summary line only), limiting
 * each directory to top children (0 = all, tiny negative treated as 0). */
void disk_report_text(const DiskNode *root, FILE *out, int depth, size_t top);
void disk_report_json(const DiskNode *root, FILE *out, int depth, size_t top,
                      unsigned long long elapsed_ms);

#endif
