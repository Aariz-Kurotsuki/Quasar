#ifndef ATLAS_DISK_STATUS_H
#define ATLAS_DISK_STATUS_H

#include <stdbool.h>
#include <stddef.h>

/* Contract-v1 status publishing under <cache>/atlas-disk/status.json. */

typedef struct {
    const char *root;
    const char *state; /* "scanning" or "idle" */
    unsigned long long files;
    unsigned long long dirs;
    unsigned long long disk;
    unsigned long long size;
    unsigned long long errors;
    unsigned long long elapsed_ms;
} DiskStatus;

char *disk_status_path(void);
int disk_status_write(const DiskStatus *st);
void disk_status_remove(void);
/* Prints the status file, or a present:false object when absent. */
int disk_status_print_json(void);

#endif
