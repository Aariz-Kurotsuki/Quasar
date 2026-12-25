#ifndef ATLAS_DISK_UTIL_H
#define ATLAS_DISK_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

/* Small shared helpers: formatting, UTF-8 safety, bounded reads and atomic
 * writes for state files. */

void disk_format_bytes(unsigned long long bytes, char *out, size_t outsz);
void disk_format_number(unsigned long long n, char *out, size_t outsz);

bool disk_utf8_valid(const char *s, size_t len);
/* Writes a valid UTF-8 rendering of s to f (invalid bytes become '?'). */
void disk_write_utf8(FILE *f, const char *s);
/* Writes a JSON string literal; invalid UTF-8 bytes become \ufffd. */
void disk_json_string(FILE *f, const char *s);

/* Reads a regular file up to max bytes, rejecting NUL bytes. */
int disk_read_small_file(const char *path, size_t max, char **out,
                         size_t *out_len, char *err, size_t errsz);
typedef struct {
    bool ok;
    unsigned long long total; /* filesystem size in bytes */
    unsigned long long used;  /* total minus free blocks */
    unsigned long long avail; /* free bytes available to unprivileged users */
} DiskFsInfo;

/* Reads filesystem usage for path with statvfs; on failure out->ok is false
 * and the other fields are zero. Saturating arithmetic. */
void disk_fs_info(const char *path, DiskFsInfo *out);
int disk_mkdir_p(const char *path, int mode);
int disk_write_atomic(const char *path, const char *data, size_t len,
                      char *err, size_t errsz);

#endif
