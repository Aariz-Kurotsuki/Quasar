#ifndef ATLAS_DISK_MESH_H
#define ATLAS_DISK_MESH_H

#include <stdbool.h>
#include <stddef.h>

/* Passive, read-only view of sibling ATLAS constellation nodes read from
 * their contract-v1 status.json files. Nothing is polled or spawned. */

typedef enum {
    DISK_MESH_TERMINAL = 0,
    DISK_MESH_ATEX,
    DISK_MESH_ATFIND,
    DISK_MESH_EDIT,
    DISK_MESH_MONITOR,
    DISK_MESH_COUNT
} DiskMeshKind;

typedef struct {
    bool present;
    long pid;
    long updated;
    char version[32];
    char path[512];
    char theme[32];
    char branch[128];
    char lang[32];
    char state[16];
    double cpu;
    double mem_pct;
    unsigned long long entries;
} DiskMeshNode;

typedef struct {
    DiskMeshNode node[DISK_MESH_COUNT];
} DiskMesh;

const char *disk_mesh_node_id(DiskMeshKind kind);
const char *disk_mesh_node_label(DiskMeshKind kind);
char *disk_mesh_cache_root(void);
void disk_mesh_load(DiskMesh *mesh);
void disk_mesh_load_root(DiskMesh *mesh, const char *cache_root);
char *disk_mesh_summary(const DiskMesh *mesh);
char *disk_mesh_details(const DiskMesh *mesh);
char *disk_mesh_json(const DiskMesh *mesh);
int disk_mesh_print(bool json);

#endif
