#include "core/json.h"
#include "core/mesh.h"
#include "core/report.h"
#include "core/scan.h"
#include "core/status.h"
#include "core/treemap.h"
#include "core/util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int checks = 0;
static int failures = 0;

static void check(bool ok, const char *what) {
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "FAIL: %s\n", what);
    }
}

static void join(char *out, size_t outsz, const char *a, const char *b) {
    snprintf(out, outsz, "%s/%s", a, b);
}

static bool write_file(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, len, f) == len;
    if (fclose(f) != 0) ok = false;
    return ok;
}

static bool write_text(const char *path, const char *s) {
    return write_file(path, s, strlen(s));
}

static void rm_rf(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        chmod(path, 0700);
        DIR *d = opendir(path);
        if (d) {
            struct dirent *de;
            while ((de = readdir(d))) {
                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                    continue;
                char child[PATH_MAX];
                join(child, sizeof child, path, de->d_name);
                rm_rf(child);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}

static const DiskNode *find_name(const DiskNode *n, const char *name) {
    if (!n) return NULL;
    if (n->name && strcmp(n->name, name) == 0) return n;
    for (size_t i = 0; i < n->nchildren; i++) {
        const DiskNode *r = find_name(n->children[i], name);
        if (r) return r;
    }
    return NULL;
}

static void test_util(void) {
    char b[64];
    disk_format_bytes(0, b, sizeof b);
    check(strcmp(b, "0 B") == 0, "format bytes 0");
    disk_format_bytes(1023, b, sizeof b);
    check(strcmp(b, "1023 B") == 0, "format bytes 1023");
    disk_format_bytes(1024, b, sizeof b);
    check(strcmp(b, "1.00 KiB") == 0, "format bytes 1 KiB");
    disk_format_bytes(10240, b, sizeof b);
    check(strcmp(b, "10.0 KiB") == 0, "format bytes 10 KiB");
    disk_format_bytes(102400, b, sizeof b);
    check(strcmp(b, "100 KiB") == 0, "format bytes 100 KiB");
    disk_format_bytes(1024ULL * 1024ULL * 1024ULL, b, sizeof b);
    check(strcmp(b, "1.00 GiB") == 0, "format bytes 1 GiB");
    disk_format_number(0, b, sizeof b);
    check(strcmp(b, "0") == 0, "format number 0");
    disk_format_number(999, b, sizeof b);
    check(strcmp(b, "999") == 0, "format number 999");
    disk_format_number(1000, b, sizeof b);
    check(strcmp(b, "1,000") == 0, "format number 1000");
    disk_format_number(1234567, b, sizeof b);
    check(strcmp(b, "1,234,567") == 0, "format number 1.2m");

    check(disk_utf8_valid("", 0), "utf8 empty");
    check(disk_utf8_valid("hello", 5), "utf8 ascii");
    check(disk_utf8_valid("caf\xc3\xa9", 5), "utf8 2-byte");
    check(disk_utf8_valid("\xe2\x98\x83", 3), "utf8 3-byte");
    check(disk_utf8_valid("\xf0\x9f\x8c\xb8", 4), "utf8 4-byte");
    check(!disk_utf8_valid("\x80", 1), "utf8 lone continuation");
    check(!disk_utf8_valid("\xc3", 1), "utf8 truncated 2-byte");
    check(!disk_utf8_valid("\xc0\x80", 2), "utf8 overlong");
    check(!disk_utf8_valid("\xed\xa0\x80", 3), "utf8 surrogate");
    check(!disk_utf8_valid("\xf4\x90\x80\x80", 4), "utf8 out of range");

    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    check(f != NULL, "open_memstream for json string");
    if (f) {
        /* "a\b" + control 0x01 + invalid byte 0xff */
        char raw[] = {'a', '"', '\\', '\n', 0x01, (char)0xff, 0};
        disk_json_string(f, raw);
        fclose(f);
        check(strcmp(buf, "\"a\\\"\\\\\\n\\u0001\\ufffd\"") == 0,
              "json string escaping");
        free(buf);
    }

    f = open_memstream(&buf, &len);
    if (f) {
        disk_write_utf8(f, "ok\x01\xff!");
        fclose(f);
        check(strcmp(buf, "ok?\?!") == 0, "write_utf8 replaces invalid bytes");
        free(buf);
    }
}

static void test_fileio(const char *base) {
    char dir[PATH_MAX], nested[PATH_MAX], file[PATH_MAX];
    join(dir, sizeof dir, base, "io");
    join(nested, sizeof nested, dir, "a/b/c");
    check(disk_mkdir_p(nested, 0700) == 0, "mkdir_p nested");
    struct stat st;
    check(stat(nested, &st) == 0 && S_ISDIR(st.st_mode), "nested dir exists");

    join(file, sizeof file, nested, "f.txt");
    check(disk_write_atomic(file, "hello", 5, NULL, 0) == 0,
          "atomic write new file");
    check(stat(file, &st) == 0 && (st.st_mode & 07777) == 0644,
          "atomic write default mode");
    check(chmod(file, 0600) == 0, "chmod 0600");
    check(disk_write_atomic(file, "world!", 6, NULL, 0) == 0,
          "atomic write existing");
    check(stat(file, &st) == 0 && (st.st_mode & 07777) == 0600,
          "atomic write preserves mode");
    char *data = NULL;
    size_t len = 0;
    char err[256] = "";
    check(disk_read_small_file(file, 64, &data, &len, err, sizeof err) == 0,
          "read small file");
    check(data && len == 6 && memcmp(data, "world!", 6) == 0,
          "read small content");
    free(data);

    check(disk_read_small_file(file, 3, &data, &len, err, sizeof err) != 0,
          "bounded read rejects oversized");
    check(strstr(err, "too large") != NULL, "bounded read error message");

    char nulfile[PATH_MAX];
    join(nulfile, sizeof nulfile, nested, "nul.bin");
    const char raw[] = {'a', '\0', 'b'};
    check(write_file(nulfile, raw, sizeof raw), "write NUL file");
    check(disk_read_small_file(nulfile, 64, &data, &len, NULL, 0) != 0,
          "bounded read rejects NUL bytes");
    check(disk_read_small_file(nested, 64, &data, &len, NULL, 0) != 0,
          "bounded read rejects directory");
    check(disk_read_small_file("/tmp/atlas-disk-no-such-file-xyz", 64, &data,
                               &len, NULL, 0) != 0,
          "bounded read rejects missing file");
}

static void test_json(void) {
    const char *doc =
        " {\"a\":\"hello\",\"b\":12,\"c\":true,"
        "\"nested\":{\"x\":[1,2,{\"z\":\"q\"}]},"
        "\"arr\":[1,2,3],\"s\":\"a\\\"b\\n\\u0041\",\"trail\":\"end\"} ";
    char out[64];
    check(disk_json_get_field(doc, "a", out, sizeof out) &&
              strcmp(out, "hello") == 0,
          "json field string");
    check(disk_json_get_field(doc, "b", out, sizeof out) &&
              strcmp(out, "12") == 0,
          "json field number");
    check(disk_json_get_field(doc, "c", out, sizeof out) &&
              strcmp(out, "true") == 0,
          "json field bool");
    check(disk_json_get_field(doc, "s", out, sizeof out) &&
              strcmp(out, "a\"b\nA") == 0,
          "json string escapes");
    check(disk_json_get_field(doc, "trail", out, sizeof out) &&
              strcmp(out, "end") == 0,
          "json field after nested values");
    check(!disk_json_get_field(doc, "missing", out, sizeof out),
          "json missing field");

    char exact[8];
    check(disk_json_get_field_exact(doc, "a", exact, sizeof exact) &&
              strcmp(exact, "hello") == 0,
          "json exact fits");
    char tiny[4];
    check(!disk_json_get_field_exact(doc, "a", tiny, sizeof tiny),
          "json exact rejects truncation");
    check(disk_json_get_field(doc, "a", tiny, sizeof tiny) &&
              strcmp(tiny, "hel") == 0,
          "json truncating variant truncates");

    const char *utf = "{\"p\":\"\\u00e9x\"}";
    char u[8];
    check(disk_json_get_field(utf, "p", u, sizeof u) &&
              strcmp(u, "?x") == 0,
          "json unicode fallback");
    const char *trunc_utf = "{\"p\":\"\xc3\xa9x\"}";
    char u2[3];
    check(disk_json_get_field(trunc_utf, "p", u2, sizeof u2) &&
              strcmp(u2, "\xc3\xa9") == 0,
          "json truncation respects utf8 boundary");

    check(!disk_json_get_field("{\"a\":\"x\"}garbage", "a", out, sizeof out),
          "json rejects trailing garbage");
    check(!disk_json_get_field("{\"a\":\"x\"", "a", out, sizeof out),
          "json rejects truncated object");
    check(!disk_json_get_field("[\"a\"]", "a", out, sizeof out),
          "json rejects non-object");
    check(!disk_json_get_field("{\"a\":\"unterminated}", "a", out, sizeof out),
          "json rejects unterminated string");
    check(!disk_json_get_field(NULL, "a", out, sizeof out),
          "json rejects NULL");

    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (f) {
        disk_json_write_string(f, "x\"\\\x01\xff");
        fclose(f);
        check(strcmp(buf, "\"x\\\"\\\\\\u0001\\ufffd\"") == 0,
              "json writer escapes control/invalid utf8");
        free(buf);
    }
}

static void test_scan(const char *base) {
    char root[PATH_MAX], p[PATH_MAX];
    join(root, sizeof root, base, "tree");
    check(disk_mkdir_p(root, 0755) == 0, "scan mkdir root");
    char d1[PATH_MAX], d2[PATH_MAX], hard[PATH_MAX], unread[PATH_MAX];
    join(d1, sizeof d1, root, "alpha");
    join(d2, sizeof d2, root, "beta");
    join(hard, sizeof hard, root, "hard");
    join(unread, sizeof unread, root, "unread");
    check(disk_mkdir_p(d1, 0755) == 0 && disk_mkdir_p(d2, 0755) == 0 &&
              disk_mkdir_p(hard, 0755) == 0 && disk_mkdir_p(unread, 0755) == 0,
          "scan mkdir children");

    char big[PATH_MAX], smallf[PATH_MAX], linkf[PATH_MAX];
    join(big, sizeof big, d1, "big.bin");
    join(smallf, sizeof smallf, d2, "small.bin");
    join(linkf, sizeof linkf, d1, "link");
    char *payload = calloc(1, 50000);
    check(payload != NULL, "alloc payload");
    if (payload) {
        memset(payload, 'x', 49999);
        check(write_file(big, payload, 49999), "write big file");
        free(payload);
    }
    check(write_text(smallf, "tiny"), "write small file");

    char hf[PATH_MAX], hg[PATH_MAX];
    join(hf, sizeof hf, hard, "f");
    join(hg, sizeof hg, hard, "g");
    check(write_file(hf, "hardlink-data", 13), "write hardlink orig");
    check(link(hf, hg) == 0, "create hardlink");
    check(symlink("/etc/hosts", linkf) == 0, "create symlink");

    /* 40 equal files to exercise the top-file cap. */
    char many[PATH_MAX];
    join(many, sizeof many, root, "many");
    check(disk_mkdir_p(many, 0755) == 0, "mkdir many");
    for (int i = 0; i < 40; i++) {
        char name[32], fp[PATH_MAX];
        snprintf(name, sizeof name, "f%02d", i);
        join(fp, sizeof fp, many, name);
        char data[1024];
        memset(data, 'a' + (i % 26), sizeof data);
        if (!write_file(fp, data, sizeof data)) {
            check(false, "write many file");
            break;
        }
    }

    DiskProgress prog;
    disk_progress_init(&prog);
    char err[256] = "";
    DiskNode *tree = disk_scan(root, &prog, err, sizeof err);
    check(tree != NULL, "scan succeeds");
    if (!tree) return;
    check(tree->name && strcmp(tree->name, root) == 0, "scan root name");
    check(tree->files == 45, "scan file count includes links");
    check(tree->dirs == 6, "scan dir count includes root");
    check(tree->errors == 0, "scan no errors");
    check(tree->disk >= tree->size || tree->disk > 0, "scan disk populated");

    const DiskNode *nbig = find_name(tree, "big.bin");
    check(nbig && nbig->size == 49999 && nbig->files == 1 &&
              nbig->kind == DISK_NODE_FILE,
          "scan file size and kind");
    const DiskNode *nalpha = find_name(tree, "alpha");
    check(nalpha && nalpha->kind == DISK_NODE_DIR && nalpha->files == 2 &&
              nalpha->dirs == 1,
          "scan directory node");
    const DiskNode *nlink = find_name(tree, "link");
    check(nlink && nlink->kind == DISK_NODE_FILE && nlink->size == 10,
          "scan does not follow symlinks");

    const DiskNode *nf = find_name(tree, "f");
    const DiskNode *ng = find_name(tree, "g");
    check(nf && ng, "hardlink nodes present");
    if (nf && ng)
        check(nf->size + ng->size == 13, "hardlink counted once");

    const DiskNode *nmany = find_name(tree, "many");
    check(nmany && nmany->nchildren == 33, "top-file cap adds other node");
    const DiskNode *nother = nmany ? disk_node_find_child(nmany, "other files")
                                   : NULL;
    check(nother && nother->kind == DISK_NODE_OTHER && nother->files == 8 &&
              nother->size == 8 * 1024,
          "other node aggregates remainder");

    for (size_t i = 0; nmany && i + 1 < nmany->nchildren; i++)
        check(nmany->children[i]->disk >= nmany->children[i + 1]->disk,
              "children sorted by disk");

    char *npath = disk_node_path(nlink);
    char expect[PATH_MAX * 2];
    snprintf(expect, sizeof expect, "%s/alpha/link", root);
    check(npath && strcmp(npath, expect) == 0, "node path chain");
    free(npath);
    check(disk_node_find_child(nalpha, "big.bin") == nbig,
          "find child by name");
    check(disk_node_find_child(nalpha, "nope") == NULL,
          "find missing child");

    DiskProgressSnapshot snap;
    disk_progress_snapshot(&prog, &snap);
    check(snap.files == 45 && snap.dirs == 6,
          "progress snapshot matches tree totals");

    disk_node_free(tree);
    disk_progress_destroy(&prog);

    /* Missing/non-directory roots fail with a message. */
    tree = disk_scan("/tmp/atlas-disk-no-such-root-xyz", NULL, err, sizeof err);
    check(tree == NULL && strstr(err, "No such file") != NULL,
          "scan missing root fails");
    tree = disk_scan(smallf, NULL, err, sizeof err);
    check(tree == NULL && strstr(err, "not a directory") != NULL,
          "scan file root fails");
    check(disk_scan("", NULL, err, sizeof err) == NULL,
          "scan empty path fails");

    /* Cancellation. */
    disk_progress_init(&prog);
    disk_progress_cancel(&prog);
    tree = disk_scan(root, &prog, err, sizeof err);
    check(tree == NULL && strstr(err, "cancelled") != NULL,
          "scan cancellation");
    disk_progress_destroy(&prog);

    /* Unreadable subtree records an error but still scans siblings. */
    if (geteuid() != 0) {
        char ur[PATH_MAX], inner[PATH_MAX];
        join(ur, sizeof ur, base, "errroot");
        disk_mkdir_p(ur, 0755);
        join(inner, sizeof inner, ur, "unread");
        disk_mkdir_p(inner, 0755);
        chmod(inner, 0);
        disk_progress_init(&prog);
        tree = disk_scan(ur, &prog, err, sizeof err);
        check(tree && tree->errors >= 1, "unreadable dir recorded as error");
        const DiskNode *nu = find_name(tree, "unread");
        check(nu && nu->errors >= 1, "unreadable node error flag");
        disk_node_free(tree);
        disk_progress_destroy(&prog);
        chmod(inner, 0755);
    }

    /* Empty directory yields zero sizes. */
    char empty[PATH_MAX];
    join(empty, sizeof empty, base, "empty");
    disk_mkdir_p(empty, 0755);
    tree = disk_scan(empty, NULL, err, sizeof err);
    check(tree && tree->files == 0 && tree->dirs == 1 && tree->nchildren == 0,
          "scan empty directory");
    disk_node_free(tree);
    (void)p;
}

static void test_treemap(void) {
    DiskNode *root = disk_node_new("root", DISK_NODE_DIR);
    DiskNode *a = disk_node_new("a", DISK_NODE_DIR);
    DiskNode *a1 = disk_node_new("a1", DISK_NODE_FILE);
    DiskNode *a2 = disk_node_new("a2", DISK_NODE_FILE);
    DiskNode *b = disk_node_new("b", DISK_NODE_FILE);
    DiskNode *c = disk_node_new("c", DISK_NODE_FILE);
    a1->disk = 30;
    a1->size = 4;
    a1->files = 1;
    a2->disk = 20;
    a2->size = 6;
    a2->files = 1;
    b->disk = 30;
    b->size = 40;
    b->files = 1;
    c->disk = 20;
    c->size = 50;
    c->files = 1;
    check(disk_node_add_child(a, a1) && disk_node_add_child(a, a2),
          "add nested treemap nodes");
    check(disk_node_add_child(root, a) && disk_node_add_child(root, b) &&
              disk_node_add_child(root, c),
          "add treemap children");
    check(root->disk == 100 && root->size == 100 && root->files == 4,
          "parent totals folded");

    DiskLayout l;
    check(disk_treemap_layout(root, 100, 100, &l), "layout succeeds");
    check(l.count == 6, "layout emits root and all nodes");
    check(l.width == 100 && l.height == 100 && l.use_disk,
          "layout metadata");
    double area_depth1 = 0;
    for (size_t i = 0; i < l.count; i++) {
        const DiskRect *r = &l.items[i];
        check(r->x >= -1e-6 && r->y >= -1e-6 && r->w > 0 && r->h > 0 &&
                  r->x + r->w <= 100 + 1e-6 && r->y + r->h <= 100 + 1e-6,
              "layout rect inside bounds");
        if (r->depth == 1) area_depth1 += r->w * r->h;
    }
    check(area_depth1 > 9999.0 && area_depth1 < 10001.0,
          "depth-1 rects partition area");
    const DiskRect *ra = NULL;
    for (size_t i = 0; i < l.count; i++)
        if (l.items[i].node == a) ra = &l.items[i];
    check(ra != NULL, "layout contains dir rect");
    if (ra) {
        const DiskRect *hit = disk_layout_hit(&l, ra->x + ra->w / 2,
                                             ra->y + ra->h / 2);
        check(hit && (hit->node == a1 || hit->node == a2),
              "hit test returns deepest child");
    }
    check(disk_layout_hit(&l, -5, -5) == NULL, "hit test outside returns NULL");
    check(disk_layout_hit(&l, 500, 500) == NULL, "hit test far outside NULL");
    check(disk_layout_hit(NULL, 1, 1) == NULL, "hit test NULL layout");

    DiskLayout la;
    check(disk_treemap_layout_ex(root, 100, 100, false, &la),
          "layout apparent succeeds");
    double area_b = 0;
    for (size_t i = 0; i < la.count; i++)
        if (la.items[i].node == b) area_b = la.items[i].w * la.items[i].h;
    check(area_b > 3950.0 && area_b < 4050.0,
          "apparent layout uses size weights");
    disk_layout_free(&la);
    disk_layout_free(&l);

    /* Zero-weight children are ignored; tiny rectangles are dropped. */
    DiskNode *root2 = disk_node_new("root2", DISK_NODE_DIR);
    DiskNode *zero = disk_node_new("zero", DISK_NODE_FILE);
    DiskNode *large = disk_node_new("large", DISK_NODE_FILE);
    DiskNode *tiny = disk_node_new("tiny", DISK_NODE_FILE);
    root2->disk = 100;
    zero->disk = 0;
    large->disk = 9999;
    tiny->disk = 1;
    disk_node_add_child(root2, zero);
    disk_node_add_child(root2, large);
    disk_node_add_child(root2, tiny);
    check(disk_treemap_layout(root2, 10, 10, &l), "tiny layout succeeds");
    check(l.count == 2, "zero and sub-pixel nodes omitted");
    const DiskRect *rl = NULL;
    for (size_t i = 0; i < l.count; i++)
        if (l.items[i].node == large) rl = &l.items[i];
    check(rl && rl->x >= 0 && rl->y >= 0 && rl->w > 0 && rl->h > 0,
          "large node present in tiny layout");
    disk_layout_free(&l);

    /* Degenerate inputs. */
    check(disk_treemap_layout(NULL, 100, 100, &l) && l.count == 0,
          "layout NULL root is empty");
    check(disk_treemap_layout(root2, 0, 100, &l) && l.count == 0,
          "layout zero width is empty");
    disk_layout_free(&l);

    /* Direct node helpers and synthetic sorting. */
    DiskNode *parent = disk_node_new("p", DISK_NODE_DIR);
    DiskNode *s1 = disk_node_new("s1", DISK_NODE_FILE);
    DiskNode *s2 = disk_node_new("s2", DISK_NODE_FILE);
    s1->disk = 1;
    s1->size = 5;
    s2->disk = 9;
    s2->size = 2;
    disk_node_add_child(parent, s1);
    disk_node_add_child(parent, s2);
    disk_node_sort(parent);
    check(parent->children[0] == s2, "node sort by weight descending");
    check(disk_node_weight(s1, true) == 1 && disk_node_weight(s1, false) == 5,
          "node weight mode");
    check(disk_node_weight(NULL, true) == 0, "node weight NULL");
    check(disk_node_add_child(NULL, s1) == false, "add child NULL parent");
    disk_node_free(parent);
    disk_node_free(root);
    disk_node_free(root2);
}

static void test_extras(const char *base) {
    /* Top items: best-first over the subtree, skipping OTHER aggregates and
     * ordering by weight descending with name order on ties. */
    DiskNode *root = disk_node_new("root", DISK_NODE_DIR);
    DiskNode *dir = disk_node_new("a", DISK_NODE_DIR);
    DiskNode *a1 = disk_node_new("a1", DISK_NODE_FILE);
    DiskNode *a2 = disk_node_new("a2", DISK_NODE_FILE);
    DiskNode *b = disk_node_new("b", DISK_NODE_FILE);
    DiskNode *c = disk_node_new("c", DISK_NODE_FILE);
    DiskNode *other = disk_node_new("other files (9)", DISK_NODE_OTHER);
    a1->disk = 30; a1->size = 4; a1->files = 1;
    a2->disk = 20; a2->size = 6; a2->files = 1;
    b->disk = 30; b->size = 40; b->files = 1;
    c->disk = 20; c->size = 50; c->files = 1;
    other->disk = 500; other->size = 500; other->files = 9;
    disk_node_add_child(dir, a1);
    disk_node_add_child(dir, a2);
    disk_node_add_child(root, b);
    disk_node_add_child(root, c);
    disk_node_add_child(root, dir);
    disk_node_add_child(root, other);

    const DiskNode *top[8];
    size_t n = disk_collect_top(root, true, 8, top);
    check(n == 5, "top items count excludes OTHER");
    check(n == 5 && top[0] == dir, "top items starts with largest dir");
    check(n == 5 && top[1] == a1 && top[2] == b,
          "top items tie-break by name");
    check(n == 5 && top[3] == a2 && top[4] == c,
          "top items includes nested files in order");
    bool has_other = false;
    for (size_t i = 0; i < n; i++)
        if (top[i]->kind == DISK_NODE_OTHER) has_other = true;
    check(!has_other, "top items never contains OTHER");
    n = disk_collect_top(root, true, 2, top);
    check(n == 2 && top[0] == dir && top[1] == a1,
          "top items honours max");
    n = disk_collect_top(root, false, 8, top);
    check(n == 5 && top[0] == c && top[1] == b && top[2] == dir,
          "top items apparent weights");
    check(disk_collect_top(root, true, 0, top) == 0, "top items max 0");
    check(disk_collect_top(NULL, true, 8, top) == 0, "top items NULL root");
    check(disk_collect_top(root, true, 8, NULL) == 0, "top items NULL out");
    DiskNode *empty = disk_node_new("empty", DISK_NODE_DIR);
    check(disk_collect_top(empty, true, 8, top) == 0, "top items empty root");
    disk_node_free(empty);
    disk_node_free(root);

    /* Filesystem usage helper. */
    DiskFsInfo fs;
    disk_fs_info(base, &fs);
    check(fs.ok && fs.total > 0, "fs info reports total");
    check(fs.used <= fs.total && fs.avail <= fs.total, "fs info sane ranges");
    disk_fs_info(NULL, &fs);
    check(!fs.ok && fs.total == 0, "fs info NULL path");
    disk_fs_info("/definitely/not/here/atlas-disk", &fs);
    check(!fs.ok, "fs info missing path");
}

static void test_report(const char *base) {
    char root[PATH_MAX];
    join(root, sizeof root, base, "tree");
    DiskNode *tree = disk_scan(root, NULL, NULL, 0);
    check(tree != NULL, "report scan");
    if (!tree) return;

    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (f) {
        disk_report_text(tree, f, 2, 3);
        fclose(f);
        check(strstr(buf, "alpha/") != NULL, "text report dir trailing slash");
        check(strstr(buf, "on disk") != NULL, "text report header");
        check(strchr(buf, '\n') != NULL, "text report newline");
        free(buf);
    }
    f = open_memstream(&buf, &len);
    if (f) {
        disk_report_json(tree, f, 2, 3, 42);
        fclose(f);
        char out[64];
        check(disk_json_get_field(buf, "node", out, sizeof out) &&
                  strcmp(out, "atlas-disk") == 0,
              "report json node");
        check(disk_json_get_field(buf, "contract", out, sizeof out) &&
                  strcmp(out, "1") == 0,
              "report json contract");
        check(disk_json_get_field(buf, "present", out, sizeof out) &&
                  strcmp(out, "true") == 0,
              "report json present");
#ifndef DISK_VERSION
#define DISK_VERSION "0.4.0"
#endif
        check(disk_json_get_field(buf, "version", out, sizeof out) &&
                  strcmp(out, DISK_VERSION) == 0,
              "report json version");
        check(disk_json_get_field(buf, "elapsed_ms", out, sizeof out) &&
                  strcmp(out, "42") == 0,
              "report json elapsed");
        check(buf[0] == '{' && buf[len - 1] == '\n' && buf[len - 2] == '}',
              "report json closes object");
        free(buf);
    }
    f = open_memstream(&buf, &len);
    if (f) {
        disk_report_json(NULL, f, 2, 3, 0);
        fclose(f);
        check(strstr(buf, "\"present\":false") != NULL,
              "report json absent object");
        free(buf);
    }
    disk_node_free(tree);
}

static void test_status(const char *base) {
    char cache[PATH_MAX], expect[PATH_MAX];
    join(cache, sizeof cache, base, "statuscache");
    setenv("ATLAS_CACHE_DIR", cache, 1);
    setenv("XDG_CACHE_HOME", cache, 1);
    char *path = disk_status_path();
    snprintf(expect, sizeof expect, "%s/atlas-disk/status.json", cache);
    check(path && strcmp(path, expect) == 0, "status path resolution");
    free(path);

    DiskStatus st;
    memset(&st, 0, sizeof st);
    st.root = "/some/root";
    st.state = "idle";
    st.files = 10;
    st.dirs = 3;
    st.disk = 4096;
    st.size = 1234;
    st.errors = 1;
    st.elapsed_ms = 55;
    check(disk_status_write(&st) == 0, "status write");

    char *data = NULL;
    size_t len = 0;
    check(disk_read_small_file(expect, 4096, &data, &len, NULL, 0) == 0,
          "status file readable");
    if (data) {
        char out[64];
        check(disk_json_get_field(data, "node", out, sizeof out) &&
                  strcmp(out, "atlas-disk") == 0,
              "status node field");
        check(disk_json_get_field(data, "contract", out, sizeof out) &&
                  strcmp(out, "1") == 0,
              "status contract field");
        check(disk_json_get_field(data, "present", out, sizeof out) &&
                  strcmp(out, "true") == 0,
              "status present field");
        check(disk_json_get_field(data, "state", out, sizeof out) &&
                  strcmp(out, "idle") == 0,
              "status state field");
        check(disk_json_get_field(data, "files", out, sizeof out) &&
                  strcmp(out, "10") == 0,
              "status files field");
        check(disk_json_get_field(data, "root", out, sizeof out) &&
                  strcmp(out, "/some/root") == 0,
              "status root field");
        free(data);
    }
    disk_status_remove();
    check(access(expect, F_OK) != 0, "status removal");
    disk_status_remove(); /* no-op when absent */
}

static void test_mesh(const char *base) {
    char cache[PATH_MAX], d[PATH_MAX], p[PATH_MAX];
    join(cache, sizeof cache, base, "meshcache");
    setenv("ATLAS_CACHE_DIR", cache, 1);
    setenv("XDG_CACHE_HOME", cache, 1);

    DiskMesh mesh;
    disk_mesh_load(&mesh);
    for (int i = 0; i < DISK_MESH_COUNT; i++)
        check(!mesh.node[i].present, "mesh empty nodes absent");
    check(disk_mesh_summary(&mesh) == NULL, "mesh empty summary NULL");
    check(disk_mesh_details(&mesh) == NULL, "mesh empty details NULL");

    char term[PATH_MAX], find[PATH_MAX], edit[PATH_MAX], atex[PATH_MAX];
    join(d, sizeof d, cache, "atlas-terminal");
    disk_mkdir_p(d, 0700);
    join(term, sizeof term, d, "status.json");
    char body[512];
    snprintf(body, sizeof body,
             "{\"node\":\"atlas-terminal\",\"contract\":1,\"version\":\"0.4.0\","
             "\"present\":true,\"pid\":%ld,\"updated\":1700000000,"
             "\"cwd\":\"/home/tester/project\",\"theme\":\"blue-rose\","
             "\"branch\":\"main\"}\n",
             (long)getpid());
    check(write_text(term, body), "mesh write terminal status");

    join(d, sizeof d, cache, "atfind");
    disk_mkdir_p(d, 0700);
    join(find, sizeof find, d, "status.json");
    check(write_text(find,
                     "{\"node\":\"atfind\",\"contract\":1,\"present\":true,"
                     "\"version\":\"1.2.0\",\"root\":\"/home/tester\","
                     "\"entries\":12345}\n"),
          "mesh write atfind status");

    join(d, sizeof d, cache, "atlas-edit");
    disk_mkdir_p(d, 0700);
    join(edit, sizeof edit, d, "status.json");
    check(write_text(edit,
                     "{\"node\":\"atlas-edit\",\"contract\":1,"
                     "\"present\":true,\"pid\":99999999,"
                     "\"path\":\"/home/tester/notes.c\",\"lang\":\"C\"}\n"),
          "mesh write dead-pid edit status");

    join(d, sizeof d, cache, "atex");
    disk_mkdir_p(d, 0700);
    join(atex, sizeof atex, d, "status.json");
    check(write_text(atex, "{\"node\":\"atex\",\"present\":true} trailing"),
          "mesh write malformed atex status");

    char mon[PATH_MAX];
    join(d, sizeof d, cache, "atlas-monitor");
    disk_mkdir_p(d, 0700);
    join(mon, sizeof mon, d, "status.json");
    snprintf(body, sizeof body,
             "{\"node\":\"atlas-monitor\",\"contract\":1,\"version\":\"0.1.0\","
             "\"present\":true,\"pid\":%ld,\"state\":\"live\",\"cpu\":12.5,"
             "\"mem_pct\":31.8}\n",
             (long)getpid());
    check(write_text(mon, body), "mesh write monitor status");

    disk_mesh_load(&mesh);
    check(mesh.node[DISK_MESH_TERMINAL].present, "mesh terminal present");
    check(strcmp(mesh.node[DISK_MESH_TERMINAL].path, "/home/tester/project") == 0,
          "mesh terminal cwd");
    check(mesh.node[DISK_MESH_ATFIND].present, "mesh atfind present without pid");
    check(mesh.node[DISK_MESH_ATFIND].entries == 12345, "mesh atfind entries");
    check(!mesh.node[DISK_MESH_EDIT].present, "mesh dead pid is absent");
    check(!mesh.node[DISK_MESH_ATEX].present, "mesh malformed json absent");
    check(mesh.node[DISK_MESH_MONITOR].present, "mesh monitor present");
    check(strcmp(mesh.node[DISK_MESH_MONITOR].state, "live") == 0,
          "mesh monitor state");
    check(mesh.node[DISK_MESH_MONITOR].cpu > 12.49 &&
              mesh.node[DISK_MESH_MONITOR].cpu < 12.51,
          "mesh monitor cpu");
    check(mesh.node[DISK_MESH_MONITOR].mem_pct > 31.79 &&
              mesh.node[DISK_MESH_MONITOR].mem_pct < 31.81,
          "mesh monitor memory");

    char *summary = disk_mesh_summary(&mesh);
    check(summary && strstr(summary, "Terminal") != NULL &&
              strstr(summary, "AT-Find") != NULL &&
              strstr(summary, "Orion 12% CPU") != NULL,
          "mesh summary content");
    free(summary);
    char *details = disk_mesh_details(&mesh);
    check(details && strstr(details, "ATLAS Terminal") != NULL &&
              strstr(details, "AT-Find") != NULL &&
              strstr(details, "Orion — 12.5% CPU, 31.8% memory, live") !=
                  NULL,
          "mesh details content");
    free(details);
    char *json = disk_mesh_json(&mesh);
    check(json && strstr(json, "\"node\":\"atlas-disk\"") != NULL &&
              strstr(json, "\"atlas-terminal\":{\"present\":true") != NULL &&
              strstr(json, "\"atex\":{\"present\":false}") != NULL,
          "mesh json content");
    if (json) {
        char out[64];
        check(disk_json_get_field(json, "node", out, sizeof out) &&
                  strcmp(out, "atlas-disk") == 0,
              "mesh json node field");
        check(disk_json_get_field(json, "contract", out, sizeof out) &&
                  strcmp(out, "1") == 0,
              "mesh json contract field");
        free(json);
    }
    check(strcmp(disk_mesh_node_id(DISK_MESH_MONITOR), "atlas-monitor") == 0,
          "mesh monitor node id");
    check(strcmp(disk_mesh_node_label(DISK_MESH_MONITOR), "Orion") == 0,
          "mesh monitor node label");
    /* Invalid or negative percentages decode as zero; paused is kept. */
    snprintf(body, sizeof body,
             "{\"node\":\"atlas-monitor\",\"present\":true,"
             "\"pid\":%ld,\"state\":\"paused\",\"cpu\":-4,"
             "\"mem_pct\":999}\n",
             (long)getpid());
    check(write_text(mon, body), "mesh write paused monitor status");
    disk_mesh_load_root(&mesh, cache);
    check(mesh.node[DISK_MESH_MONITOR].present &&
              strcmp(mesh.node[DISK_MESH_MONITOR].state, "paused") == 0,
          "mesh monitor paused state");
    check(mesh.node[DISK_MESH_MONITOR].cpu == 0.0 &&
              mesh.node[DISK_MESH_MONITOR].mem_pct == 0.0,
          "mesh monitor invalid percentages zero");
    summary = disk_mesh_summary(&mesh);
    check(summary && strstr(summary, "Orion paused") != NULL,
          "mesh paused monitor summary");
    free(summary);
    char *mjson = disk_mesh_json(&mesh);
    check(mjson && strstr(mjson, "\"atlas-monitor\":{\"present\":true") != NULL &&
              strstr(mjson, "\"state\":\"paused\"") != NULL,
          "mesh monitor json");
    free(mjson);
    check(write_text(mon,
                     "{\"node\":\"atlas-monitor\",\"present\":true,"
                     "\"pid\":99999999}\n"),
          "mesh overwrite with dead monitor");
    disk_mesh_load_root(&mesh, cache);
    check(!mesh.node[DISK_MESH_MONITOR].present,
          "mesh dead monitor pid absent");
    check(write_text(mon, "{\"node\":\"atlas-monitor\",\"present\":true}\n"),
          "mesh overwrite with pidless monitor");
    disk_mesh_load_root(&mesh, cache);
    check(!mesh.node[DISK_MESH_MONITOR].present,
          "mesh pidless monitor absent");
    check(strcmp(disk_mesh_node_id(DISK_MESH_ATFIND), "atfind") == 0,
          "mesh node id");
    check(strcmp(disk_mesh_node_label(DISK_MESH_ATFIND), "AT-Find") == 0,
          "mesh node label");

    /* Wrong node id in a status file is rejected. */
    check(write_text(term,
                     "{\"node\":\"not-terminal\",\"present\":true,"
                     "\"pid\":1}\n"),
          "mesh overwrite terminal with wrong node");
    disk_mesh_load_root(&mesh, cache);
    check(!mesh.node[DISK_MESH_TERMINAL].present,
          "mesh rejects mismatched node id");
    (void)p;
}

int main(void) {
    char tmpl[] = "/tmp/atlas-disk-test-XXXXXX";
    char *base = mkdtemp(tmpl);
    if (!base) {
        fprintf(stderr, "could not create temp dir: %s\n", strerror(errno));
        return 1;
    }
    test_util();
    test_fileio(base);
    test_json();
    test_scan(base);
    test_treemap();
    test_extras(base);
    test_report(base);
    test_status(base);
    test_mesh(base);
    rm_rf(base);
    printf("atlas-disk core tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
