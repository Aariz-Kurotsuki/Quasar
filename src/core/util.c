#include "core/util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <limits.h>

static const char *const units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB"};

void disk_format_bytes(unsigned long long bytes, char *out, size_t outsz) {
    if (!out || outsz == 0) return;
    if (bytes < 1024) {
        snprintf(out, outsz, "%llu B", bytes);
        return;
    }
    double v = (double)bytes;
    size_t u = 0;
    while (v >= 1024.0 && u + 1 < sizeof units / sizeof units[0]) {
        v /= 1024.0;
        u++;
    }
    if (v >= 100.0)
        snprintf(out, outsz, "%.0f %s", v, units[u]);
    else if (v >= 10.0)
        snprintf(out, outsz, "%.1f %s", v, units[u]);
    else
        snprintf(out, outsz, "%.2f %s", v, units[u]);
}

void disk_format_number(unsigned long long n, char *out, size_t outsz) {
    if (!out || outsz == 0) return;
    char raw[32];
    int len = snprintf(raw, sizeof raw, "%llu", n);
    if (len <= 0 || (size_t)len >= sizeof raw) {
        out[0] = '\0';
        return;
    }
    size_t commas = (size_t)((len - 1) / 3);
    size_t need = (size_t)len + commas + 1;
    if (need > outsz) {
        snprintf(out, outsz, "%s", raw);
        return;
    }
    size_t o = 0;
    for (int i = 0; i < len; i++) {
        if (i > 0 && (len - i) % 3 == 0) out[o++] = ',';
        out[o++] = raw[i];
    }
    out[o] = '\0';
}

/* Returns the length of a valid UTF-8 sequence at s (1..4), or 0 if invalid. */
static size_t utf8_seq(const unsigned char *s, size_t len) {
    if (len == 0) return 0;
    unsigned char c = s[0];
    if (c < 0x80) return 1;
    size_t need;
    unsigned min;
    unsigned v;
    if ((c & 0xE0) == 0xC0) {
        need = 2;
        min = 0x80;
        v = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
        need = 3;
        min = 0x800;
        v = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
        need = 4;
        min = 0x10000;
        v = c & 0x07;
    } else {
        return 0;
    }
    if (len < need) return 0;
    for (size_t i = 1; i < need; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        v = (v << 6) | (s[i] & 0x3F);
    }
    if (v < min || v > 0x10FFFF) return 0;
    if (v >= 0xD800 && v <= 0xDFFF) return 0;
    return need;
}

bool disk_utf8_valid(const char *s, size_t len) {
    if (!s) return len == 0;
    size_t i = 0;
    while (i < len) {
        size_t n = utf8_seq((const unsigned char *)s + i, len - i);
        if (!n) return false;
        i += n;
    }
    return true;
}

void disk_write_utf8(FILE *f, const char *s) {
    if (!f) return;
    if (!s) return;
    size_t len = strlen(s);
    size_t i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f) {
            fputc('?', f);
            i++;
            continue;
        }
        size_t n = utf8_seq((const unsigned char *)s + i, len - i);
        if (n == 0) {
            fputc('?', f);
            i++;
        } else {
            fwrite(s + i, 1, n, f);
            i += n;
        }
    }
}

void disk_json_string(FILE *f, const char *s) {
    if (!f) return;
    fputc('"', f);
    if (s) {
        size_t len = strlen(s);
        size_t i = 0;
        while (i < len) {
            unsigned char c = (unsigned char)s[i];
            if (c == '"') {
                fputs("\\\"", f);
                i++;
            } else if (c == '\\') {
                fputs("\\\\", f);
                i++;
            } else if (c == '\n') {
                fputs("\\n", f);
                i++;
            } else if (c == '\r') {
                fputs("\\r", f);
                i++;
            } else if (c == '\t') {
                fputs("\\t", f);
                i++;
            } else if (c < 0x20 || c == 0x7f) {
                fprintf(f, "\\u%04x", c);
                i++;
            } else if (c < 0x80) {
                fputc(c, f);
                i++;
            } else {
                size_t n = utf8_seq((const unsigned char *)s + i, len - i);
                if (n == 0) {
                    fputs("\\ufffd", f);
                    i++;
                } else {
                    fwrite(s + i, 1, n, f);
                    i += n;
                }
            }
        }
    }
    fputc('"', f);
}

int disk_read_small_file(const char *path, size_t max, char **out,
                         size_t *out_len, char *err, size_t errsz) {
    if (out_len) *out_len = 0;
    if (err && errsz) err[0] = '\0';
    if (!path || !out) return -1;
    *out = NULL;
    int fd;
    do {
        fd = open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        if (err && errsz) snprintf(err, errsz, "%s: %s", path, strerror(errno));
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        int e = errno;
        close(fd);
        if (err && errsz) {
            if (e)
                snprintf(err, errsz, "%s: %s", path, strerror(e));
            else
                snprintf(err, errsz, "%s: not a regular file", path);
        }
        return -1;
    }
    if (st.st_size > 0 && (unsigned long long)st.st_size > max) {
        close(fd);
        if (err && errsz) snprintf(err, errsz, "%s: file too large", path);
        return -1;
    }
    char *buf = malloc(max + 1);
    if (!buf) {
        close(fd);
        if (err && errsz) snprintf(err, errsz, "out of memory");
        return -1;
    }
    size_t len = 0;
    for (;;) {
        if (len >= max) {
            char extra;
            ssize_t n = read(fd, &extra, 1);
            if (n < 0 && errno == EINTR) continue;
            if (n > 0) {
                free(buf);
                close(fd);
                if (err && errsz) snprintf(err, errsz, "%s: file too large", path);
                return -1;
            }
            break;
        }
        ssize_t n = read(fd, buf + len, max - len);
        if (n < 0) {
            if (errno == EINTR) continue;
            int e = errno;
            free(buf);
            close(fd);
            if (err && errsz)
                snprintf(err, errsz, "%s: %s", path, strerror(e));
            return -1;
        }
        if (n == 0) break;
        len += (size_t)n;
    }
    close(fd);
    buf[len] = '\0';
    if (memchr(buf, '\0', len)) {
        free(buf);
        if (err && errsz) snprintf(err, errsz, "%s: contains NUL bytes", path);
        return -1;
    }
    *out = buf;
    if (out_len) *out_len = len;
    return 0;
}

int disk_mkdir_p(const char *path, int mode) {
    if (!path || !path[0]) return -1;
    char *tmp = malloc(strlen(path) + 1);
    if (!tmp) return -1;
    strcpy(tmp, path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(tmp, (mode_t)mode) != 0 && errno != EEXIST) {
            int e = errno;
            free(tmp);
            errno = e;
            return -1;
        }
        *p = '/';
    }
    if (mkdir(tmp, (mode_t)mode) != 0 && errno != EEXIST) {
        int e = errno;
        free(tmp);
        errno = e;
        return -1;
    }
    free(tmp);
    return 0;
}

int disk_write_atomic(const char *path, const char *data, size_t len,
                      char *err, size_t errsz) {
    if (err && errsz) err[0] = '\0';
    if (!path || !path[0] || (!data && len > 0)) {
        if (err && errsz) snprintf(err, errsz, "invalid arguments");
        return -1;
    }
    struct stat st;
    mode_t mode = 0644;
    if (stat(path, &st) == 0) {
        if (S_ISDIR(st.st_mode)) {
            if (err && errsz) snprintf(err, errsz, "%s: is a directory", path);
            return -1;
        }
        mode = st.st_mode & 07777;
    } else if (errno != ENOENT) {
        if (err && errsz) snprintf(err, errsz, "%s: %s", path, strerror(errno));
        return -1;
    }
    const char *slash = strrchr(path, '/');
    char *dir = NULL;
    if (!slash)
        dir = strdup(".");
    else if (slash == path)
        dir = strdup("/");
    else {
        size_t n = (size_t)(slash - path);
        dir = malloc(n + 1);
        if (dir) {
            memcpy(dir, path, n);
            dir[n] = '\0';
        }
    }
    if (!dir) {
        if (err && errsz) snprintf(err, errsz, "out of memory");
        return -1;
    }
    size_t dlen = strlen(dir);
    const char *suffix = ".atlas-disk.tmp.XXXXXX";
    size_t tlen = strlen(suffix);
    char *tmp = malloc(dlen + 1 + tlen + 1);
    if (!tmp) {
        free(dir);
        if (err && errsz) snprintf(err, errsz, "out of memory");
        return -1;
    }
    if (strcmp(dir, "/") == 0)
        snprintf(tmp, dlen + 1 + tlen + 1, "/%s", suffix);
    else
        snprintf(tmp, dlen + 1 + tlen + 1, "%s/%s", dir, suffix);
    free(dir);
    int fd = mkstemp(tmp);
    if (fd < 0) {
        int e = errno;
        free(tmp);
        if (err && errsz) snprintf(err, errsz, "%s: %s", path, strerror(e));
        return -1;
    }
    if (fchmod(fd, mode) != 0) {
        int e = errno;
        close(fd);
        unlink(tmp);
        free(tmp);
        if (err && errsz) snprintf(err, errsz, "%s: %s", path, strerror(e));
        return -1;
    }
    size_t off = 0;
    int werr = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            werr = errno;
            break;
        }
        if (n == 0) {
            werr = EIO;
            break;
        }
        off += (size_t)n;
    }
    if (werr != 0) {
        close(fd);
        unlink(tmp);
        free(tmp);
        if (err && errsz) snprintf(err, errsz, "%s: %s", path, strerror(werr));
        return -1;
    }
    if (fsync(fd) != 0) {
        int e = errno;
        close(fd);
        unlink(tmp);
        free(tmp);
        if (err && errsz) snprintf(err, errsz, "%s: %s", path, strerror(e));
        return -1;
    }
    if (close(fd) != 0) {
        int e = errno;
        unlink(tmp);
        free(tmp);
        if (err && errsz) snprintf(err, errsz, "%s: %s", path, strerror(e));
        return -1;
    }
    if (rename(tmp, path) != 0) {
        int e = errno;
        unlink(tmp);
        free(tmp);
        if (err && errsz) snprintf(err, errsz, "%s: %s", path, strerror(e));
        return -1;
    }
    free(tmp);
    return 0;
}

static unsigned long long sat_mul(unsigned long long a, unsigned long long b) {
    if (a == 0 || b == 0) return 0;
    if (a > ULLONG_MAX / b) return ULLONG_MAX;
    return a * b;
}

void disk_fs_info(const char *path, DiskFsInfo *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!path || !path[0]) return;
    struct statvfs vfs;
    if (statvfs(path, &vfs) != 0) return;
    unsigned long long fr = vfs.f_frsize ? (unsigned long long)vfs.f_frsize
                                          : (unsigned long long)vfs.f_bsize;
    unsigned long long total = sat_mul((unsigned long long)vfs.f_blocks, fr);
    unsigned long long freeb = sat_mul((unsigned long long)vfs.f_bfree, fr);
    unsigned long long avail = sat_mul((unsigned long long)vfs.f_bavail, fr);
    out->ok = true;
    out->total = total;
    out->used = total > freeb ? total - freeb : 0;
    out->avail = avail > total ? total : avail;
}
