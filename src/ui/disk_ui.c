#include "ui/disk_ui.h"

#ifndef DISK_VERSION
#define DISK_VERSION "0.4.0"
#endif

#include "core/report.h"
#include "core/scan.h"
#include "core/status.h"
#include "core/treemap.h"
#include "core/util.h"

#include <gtk/gtk.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef GDK_WINDOWING_X11
#include <gdk/gdkx.h>
#include <X11/Xatom.h>
#endif

#define DISK_PI 3.14159265358979323846
#define TOP_MAX 12
#define TM_OUT 8.0
#define TM_IN 5.0
#define TM_INSET (TM_OUT + TM_IN)

#define HOME_MAX_TARGETS 32

typedef struct {
    DiskProgress prog;
    DiskNode *tree;
    char **roots;
    size_t nroots;
    bool multi_root;
    char err[512];
    unsigned long long elapsed_ms;
} ScanJob;

typedef struct {
    char *label;
    char *path;
    GtkWidget *check;
    bool standard;
} HomeTarget;

typedef struct {
    const char *id;
    const char *name;
    const char *bg;
    const char *panel;
    const char *card;
    const char *border;
    const char *text;
    const char *dim;
    const char *accent;
    const char *accent2;
} UiTheme;

/* Main surfaces stay pure black or white; accent variants tint only tiles,
 * highlights, meters and the logo. */
static const UiTheme themes[] = {
    {"black", "Black",
     "#050505", "#0d0d0d", "#141414", "#2a2a2a", "#f5f5f5", "#8c8c8c",
     "#ffffff", "#b8b8b8"},
    {"black-blue", "Black · Blue",
     "#050505", "#0d0d0d", "#141414", "#2a2a2a", "#f5f5f5", "#8c8c8c",
     "#60a5fa", "#38bdf8"},
    {"black-gold", "Black · Gold",
     "#050505", "#0d0d0d", "#141414", "#2a2a2a", "#f5f5f5", "#8c8c8c",
     "#fbbf24", "#f59e0b"},
    {"black-rose", "Black · Rose",
     "#050505", "#0d0d0d", "#141414", "#2a2a2a", "#f5f5f5", "#8c8c8c",
     "#f472b6", "#fb7185"},
    {"white", "White",
     "#f0f0f0", "#ffffff", "#ffffff", "#d4d4d4", "#101010", "#6a6a6a",
     "#101010", "#4a4a4a"},
    {"white-blue", "White · Blue",
     "#f0f0f0", "#ffffff", "#ffffff", "#d4d4d4", "#101010", "#6a6a6a",
     "#2563eb", "#0284c7"},
    {"white-gold", "White · Gold",
     "#f0f0f0", "#ffffff", "#ffffff", "#d4d4d4", "#101010", "#6a6a6a",
     "#b45309", "#ca8a04"},
    {"white-rose", "White · Rose",
     "#f0f0f0", "#ffffff", "#ffffff", "#d4d4d4", "#101010", "#6a6a6a",
     "#db2777", "#e11d48"},
};
#define THEME_COUNT ((int)(sizeof themes / sizeof themes[0]))

/* HUD stat tile indices. */
enum { TILE_DISK = 0, TILE_SIZE, TILE_FILES, TILE_DIRS, TILE_ERRORS, TILE_TIME,
       TILE_COUNT };

typedef struct {
    GtkWidget *window;
    GtkWidget *header;
    GtkWidget *hud;        /* top chrome strip: crumbs + stat tiles */
    GtkWidget *body;       /* opaque content area under the HUD */
    GtkWidget *logo;
    GtkWidget *title;      /* header subtitle: current folder name */
    GtkWidget *page_pill;
    GtkWidget *content;    /* stack: home chooser or treemap result */
    GtkWidget *home_page;
    GtkWidget *result_page;
    GtkWidget *home_logo;
    GtkWidget *home_grid;
    GtkWidget *home_check_all;
    GtkWidget *home_analyze;
    GtkWidget *home_other_btn;
    GtkWidget *home_hint;
    GtkWidget *area;       /* treemap */
    GtkWidget *top_area;   /* largest items panel */
    GtkWidget *volume_area;
    GtkWidget *status;
    GtkWidget *hint;
    GtkWidget *spinner_bar;
    GtkWidget *home_btn;
    GtkWidget *back_btn;
    GtkWidget *up_btn;
    GtkWidget *mode_btn;
    GtkWidget *rescan_btn;
    GtkWidget *term_btn;
    GtkWidget *prefs_btn;
    GtkWidget *crumb_scroll;
    GtkWidget *crumb_box;
    GtkWidget *tile_val[TILE_COUNT];
    GtkWidget *tile_val_warn; /* unused placeholder for layout stability */
    GtkWidget *popover;
    GtkWidget *theme_btns[THEME_COUNT];
    GtkWidget *panel_check;
    GtkCssProvider *css;

    char root_path[1024];
    char **roots;          /* last analyzed locations */
    size_t nroots;
    bool multi_root;
    bool on_home;
    HomeTarget home_targets[HOME_MAX_TARGETS];
    int n_home_targets;
    bool home_suppress;
    DiskNode *tree;
    const DiskNode *current;
    const DiskNode **history;
    size_t nhistory;
    size_t cap_history;
    const DiskNode **crumb_nodes;
    size_t ncrumb_nodes;

    DiskLayout layout;
    bool layout_valid;
    int layout_w;
    int layout_h;
    unsigned layout_epoch;
    bool use_disk;

    /* Cached static treemap layer (tiles + labels). Hover and selection are
     * drawn as cheap overlays so pointer movement never re-renders the map. */
    cairo_surface_t *tm_cache;
    int tm_cache_w;
    int tm_cache_h;
    unsigned tm_cache_epoch;
    int tm_cache_theme;
    bool tm_cache_use_disk;
    const DiskNode *tm_cache_current;
    unsigned long long tm_cache_view_weight;
    bool tm_cache_valid;
    guint hover_id;

    const DiskNode *hover;
    int hover_source; /* 0 none, 1 treemap, 2 panel */
    const DiskNode *selected;
    double mouse_x, mouse_y;
    int hover_top;
    char *hover_path;

    unsigned long long elapsed_ms;
    const DiskNode *top_items[TOP_MAX];
    int top_count;
    unsigned long long view_weight;

    DiskFsInfo fs;
    int theme_idx;
    const UiTheme *theme;
    bool show_panel;
    int header_transparency; /* percent 0..80, default 0 (opaque) */
    bool header_blur;        /* ask compositor to blur behind header + HUD */
    bool glass;              /* RGBA visual available (composited or forced) */
    bool blur_region_set;
    GtkWidget *prefs_trans_scale;
    GtkWidget *prefs_trans_value;
    GtkWidget *prefs_blur_check;

    GHashTable *icon_cache;
    GdkCursor *hand_cursor;
    GdkCursor *arrow_cursor;
    bool cursor_hand_area;
    bool cursor_hand_top;

    ScanJob *job;
    guint tick_id;
    gint64 scan_started;
    gint64 last_status_write;
    bool destroyed;
} App;

static App g_app;

static void show_error(App *app, const char *msg);
static const UiTheme *theme_at(int idx);
static int theme_index(const char *id);
static void refresh_view(App *app);
static void set_hover(App *app, const DiskNode *node, int source);
static void apply_theme_css(App *app);
static void mode_toggled(GtkToggleButton *btn, gpointer data);
static void show_home(App *app);

static unsigned long long now_ms(void) {
    return (unsigned long long)(g_get_monotonic_time() / 1000);
}

/* ---------- small Cairo / Pango helpers ---------- */

static bool parse_hex(const char *hex, double *r, double *g, double *b) {
    if (!hex || hex[0] != '#' || strlen(hex) < 7) return false;
    unsigned v = 0;
    for (int i = 1; i <= 6; i++) {
        char c = hex[i];
        unsigned d;
        if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
        else return false;
        v = (v << 4) | d;
    }
    *r = ((v >> 16) & 0xFF) / 255.0;
    *g = ((v >> 8) & 0xFF) / 255.0;
    *b = (v & 0xFF) / 255.0;
    return true;
}

static void set_color(cairo_t *cr, const char *hex, double alpha) {
    double r = 0.8, g = 0.8, b = 0.8;
    parse_hex(hex, &r, &g, &b);
    cairo_set_source_rgba(cr, r, g, b, alpha);
}

static void hex_rgba(const char *hex, double alpha, char *out, size_t outsz) {
    double r = 0.8, g = 0.8, b = 0.8;
    parse_hex(hex, &r, &g, &b);
    snprintf(out, outsz, "rgba(%d,%d,%d,%.2f)", (int)(r * 255.0 + 0.5),
             (int)(g * 255.0 + 0.5), (int)(b * 255.0 + 0.5), alpha);
}

static void rounded_rect(cairo_t *cr, double x, double y, double w, double h,
                         double r) {
    if (w <= 0 || h <= 0) return;
    if (r > w / 2.0) r = w / 2.0;
    if (r > h / 2.0) r = h / 2.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -DISK_PI / 2.0, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, DISK_PI / 2.0);
    cairo_arc(cr, x + r, y + h - r, r, DISK_PI / 2.0, DISK_PI);
    cairo_arc(cr, x + r, y + r, r, DISK_PI, 3.0 * DISK_PI / 2.0);
    cairo_close_path(cr);
}

static bool theme_is_dark(const UiTheme *t) {
    double r = 0, g = 0, b = 0;
    parse_hex(t->bg, &r, &g, &b);
    return (0.299 * r + 0.587 * g + 0.114 * b) < 0.5;
}

static double hue2rgb(double p, double q, double t) {
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.0 / 6.0) return p + (q - p) * 6.0 * t;
    if (t < 1.0 / 2.0) return q;
    if (t < 2.0 / 3.0) return p + (q - p) * (2.0 / 3.0 - t) * 6.0;
    return p;
}

static void hsl_to_rgb(double h, double s, double l, double *r, double *g,
                       double *b) {
    h = fmod(h, 360.0);
    if (h < 0) h += 360.0;
    h /= 360.0;
    if (s <= 0.0) {
        *r = *g = *b = l;
        return;
    }
    double q = l < 0.5 ? l * (1 + s) : l + s - l * s;
    double p = 2 * l - q;
    *r = hue2rgb(p, q, h + 1.0 / 3.0);
    *g = hue2rgb(p, q, h);
    *b = hue2rgb(p, q, h - 1.0 / 3.0);
}

static void rgb_to_hsl(double r, double g, double b, double *h, double *s,
                       double *l) {
    double max = fmax(r, fmax(g, b)), min = fmin(r, fmin(g, b));
    *l = (max + min) / 2.0;
    if (max - min < 1e-9) {
        *h = 0.0;
        *s = 0.0;
        return;
    }
    double d = max - min;
    *s = *l > 0.5 ? d / (2.0 - max - min) : d / (max + min);
    if (max == r)
        *h = (g - b) / d + (g < b ? 6.0 : 0.0);
    else if (max == g)
        *h = (b - r) / d + 2.0;
    else
        *h = (r - g) / d + 4.0;
    *h *= 60.0;
}

static unsigned int name_hash(const char *s) {
    unsigned int h = 2166136261u;
    if (!s) return h;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

/* Tile colour: monochrome families use depth-shaded greys; accent variants
 * keep the canvas black/white but tint tiles from the accent hue. */
static void node_color(App *app, const DiskNode *n, int depth, double *r,
                       double *g, double *b) {
    const UiTheme *t = app->theme;
    bool dark = theme_is_dark(t);
    double jitter = ((double)(name_hash(n->name) % 100u) / 100.0) - 0.5;
    int d = depth < 1 ? 1 : depth;
    if (d > 8) d = 8;
    bool is_file = n->kind == DISK_NODE_FILE;
    if (n->kind == DISK_NODE_OTHER) {
        double l = dark ? 0.30 : 0.80;
        *r = *g = *b = l;
        return;
    }
    /* A monochrome accent (zero saturation, e.g. #ffffff / #101010) means
     * the pure Black/White theme: tint nothing. */
    double ar0 = 0, ag0 = 0, ab0 = 0, ah0 = 0, as0 = 0, al0 = 0;
    parse_hex(t->accent, &ar0, &ag0, &ab0);
    rgb_to_hsl(ar0, ag0, ab0, &ah0, &as0, &al0);
    (void)ah0;
    (void)al0;
    bool accent = as0 > 0.05;
    if (!accent) {
        double l;
        if (dark)
            l = 0.24 + 0.045 * d + jitter * 0.05 - (is_file ? 0.035 : 0.0);
        else
            l = 0.86 - 0.045 * d + jitter * 0.04 + (is_file ? 0.03 : 0.0);
        if (l < (dark ? 0.12 : 0.55)) l = dark ? 0.12 : 0.55;
        if (l > (dark ? 0.50 : 0.93)) l = dark ? 0.50 : 0.93;
        *r = *g = *b = l;
        return;
    }
    double ar = 0, ag = 0, ab = 0;
    parse_hex(t->accent, &ar, &ag, &ab);
    double h = 0, s = 0, l0 = 0;
    rgb_to_hsl(ar, ag, ab, &h, &s, &l0);
    double hue = h + jitter * 24.0 + (depth % 3) * 6.0;
    double light;
    if (dark)
        light = 0.40 - 0.035 * d + jitter * 0.06 - (is_file ? 0.035 : 0.0);
    else
        light = 0.82 - 0.04 * d + jitter * 0.05 + (is_file ? 0.025 : 0.0);
    if (light < (dark ? 0.17 : 0.58)) light = dark ? 0.17 : 0.58;
    if (light > (dark ? 0.47 : 0.92)) light = dark ? 0.47 : 0.92;
    double sat = dark ? 0.46 : 0.52;
    hsl_to_rgb(hue, sat, light, r, g, b);
}

/* ---------- theme lookup / config ---------- */

static const UiTheme *theme_at(int idx) {
    if (idx < 0 || idx >= THEME_COUNT) idx = 0;
    return &themes[idx];
}

static int theme_index(const char *id) {
    if (id) {
        for (int i = 0; i < THEME_COUNT; i++)
            if (strcmp(id, themes[i].id) == 0) return i;
        /* Legacy names from other ATLAS tools. */
        if (strcmp(id, "ice") == 0) return 5;
        if (strcmp(id, "blue") == 0 || strcmp(id, "aurora") == 0) return 1;
        if (strcmp(id, "gold") == 0 || strcmp(id, "amber") == 0) return 2;
        if (strcmp(id, "rose") == 0) return 3;
    }
    return 0;
}

static char *config_path(void) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0])
        return g_strdup_printf("%s/atlas-disk/disk.conf", xdg);
    const char *home = getenv("HOME");
    if (!home || !home[0]) return NULL;
    return g_strdup_printf("%s/.config/atlas-disk/disk.conf", home);
}

static int clamp_transparency(int v) {
    if (v < 0) return 0;
    if (v > 80) return 80;
    return v;
}

static int parse_transparency(const char *v, int fallback) {
    if (!v) return fallback;
    char *end = NULL;
    long n = strtol(v, &end, 10);
    if (end == v) return fallback;
    if (end && *end == '%') end++;
    if (!end || *end != 0) return fallback;
    if (n < 0) n = 0;
    if (n > 80) n = 80;
    return (int)n;
}

static bool parse_flag(const char *v) {
    if (!v) return false;
    return strcmp(v, "1") == 0 || strcmp(v, "true") == 0 ||
           strcmp(v, "yes") == 0 || strcmp(v, "on") == 0;
}

static void load_config(App *app) {
    app->theme_idx = 0;
    app->show_panel = true;
    app->header_transparency = 0;
    app->header_blur = false;
    char *path = config_path();
    if (!path) return;
    char *data = NULL;
    size_t len = 0;
    if (disk_read_small_file(path, 8192, &data, &len, NULL, 0) != 0) {
        free(path);
        return;
    }
    char *p = data;
    while (p && *p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        size_t l = strlen(p);
        if (l && p[l - 1] == '\r') p[l - 1] = '\0';
        if (strncmp(p, "theme=", 6) == 0) {
            app->theme_idx = theme_index(p + 6);
        } else if (strncmp(p, "panel=", 6) == 0) {
            app->show_panel = strcmp(p + 6, "0") != 0;
        } else if (strncmp(p, "header_transparency=", 20) == 0) {
            app->header_transparency =
                parse_transparency(p + 20, app->header_transparency);
        } else if (strncmp(p, "header_blur=", 12) == 0) {
            app->header_blur = parse_flag(p + 12);
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(data);
    free(path);
}

static void save_config(const App *app) {
    char *path = config_path();
    if (!path) return;
    char *dir = g_strdup(path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        disk_mkdir_p(dir, 0700);
    }
    g_free(dir);
    char *text = g_strdup_printf(
        "theme=%s\npanel=%d\nheader_transparency=%d\nheader_blur=%d\n",
        themes[app->theme_idx].id, app->show_panel ? 1 : 0,
        clamp_transparency(app->header_transparency),
        app->header_blur ? 1 : 0);
    disk_write_atomic(path, text, strlen(text), NULL, 0);
    g_free(text);
    free(path);
}

/* ---------- theme icons for the Cairo panels ---------- */

static const char *icon_name_for_node(const DiskNode *n) {
    if (!n) return "text-x-generic-symbolic";
    if (n->kind == DISK_NODE_DIR) return "folder-symbolic";
    if (n->kind == DISK_NODE_OTHER) return "text-x-generic-symbolic";
    const char *name = n->name ? n->name : "";
    const char *dot = strrchr(name, '.');
    if (!dot || !dot[1]) return "text-x-generic-symbolic";
    const char *e = dot + 1;
    char ext[12];
    size_t el = strlen(e);
    if (el >= sizeof ext) return "text-x-generic-symbolic";
    for (size_t i = 0; i < el; i++) {
        char c = e[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        ext[i] = c;
    }
    ext[el] = '\0';
    static const char *images[] = {"png", "jpg", "jpeg", "gif", "webp",
                                   "bmp", "svg", "ico", "heic", "tiff", NULL};
    static const char *videos[] = {"mp4", "mkv", "avi", "mov", "webm", "flv",
                                   "wmv", "m4v", "mpg", "mpeg", NULL};
    static const char *audio[] = {"mp3", "flac", "wav", "ogg", "m4a", "opus",
                                  "aac", "wma", "mid", NULL};
    static const char *archives[] = {"zip", "tar", "gz", "xz", "bz2", "7z",
                                     "rar", "zst", "lz4", "tgz", NULL};
    for (int i = 0; images[i]; i++)
        if (strcmp(ext, images[i]) == 0) return "image-x-generic-symbolic";
    for (int i = 0; videos[i]; i++)
        if (strcmp(ext, videos[i]) == 0) return "video-x-generic-symbolic";
    for (int i = 0; audio[i]; i++)
        if (strcmp(ext, audio[i]) == 0) return "audio-x-generic-symbolic";
    for (int i = 0; archives[i]; i++)
        if (strcmp(ext, archives[i]) == 0) return "package-x-generic-symbolic";
    return "text-x-generic-symbolic";
}

static GdkPixbuf *load_symbolic_icon(App *app, const char *name, bool accent,
                                     int size) {
    GtkIconTheme *it = gtk_icon_theme_get_default();
    const char *color = accent ? app->theme->accent : app->theme->text;
    GdkRGBA fg;
    fg.red = fg.green = fg.blue = 0.8;
    fg.alpha = 1.0;
    double r = 0, g = 0, b = 0;
    if (parse_hex(color, &r, &g, &b)) {
        fg.red = r;
        fg.green = g;
        fg.blue = b;
    }
    GdkPixbuf *pb = NULL;
    GtkIconInfo *info = gtk_icon_theme_lookup_icon(
        it, name, size, GTK_ICON_LOOKUP_FORCE_SIZE);
    if (info) {
        pb = gtk_icon_info_load_symbolic(info, &fg, NULL, NULL, NULL, NULL, NULL);
        g_object_unref(info);
    }
    if (!pb) {
        GError *err = NULL;
        pb = gtk_icon_theme_load_icon(it, name, size, GTK_ICON_LOOKUP_FORCE_SIZE,
                                      &err);
        if (err) g_error_free(err);
    }
    return pb;
}

/* Returns a cached pixbuf, or NULL when the icon theme has nothing (callers
 * draw a small vector fallback). */
static GdkPixbuf *node_icon(App *app, const DiskNode *node, bool accent,
                            int size) {
    if (!app->icon_cache) return NULL;
    const char *iname = icon_name_for_node(node);
    char key[96];
    g_snprintf(key, sizeof key, "%c:%d:%s", accent ? 'a' : 't', size, iname);
    gpointer v = g_hash_table_lookup(app->icon_cache, key);
    if (v == GINT_TO_POINTER(1)) return NULL;
    if (v) return GDK_PIXBUF(v);
    GdkPixbuf *pb = load_symbolic_icon(app, iname, accent, size);
    if (!pb) {
        g_hash_table_insert(app->icon_cache, g_strdup(key),
                            GINT_TO_POINTER(1));
        return NULL;
    }
    g_hash_table_insert(app->icon_cache, g_strdup(key), pb);
    return pb;
}

static void draw_fallback_icon(cairo_t *cr, const DiskNode *n, double x,
                               double y, double s, const char *color,
                               double alpha) {
    if (n && n->kind == DISK_NODE_DIR) {
        rounded_rect(cr, x + s * 0.08, y + s * 0.24, s * 0.84, s * 0.58,
                     s * 0.12);
        set_color(cr, color, alpha);
        cairo_fill(cr);
        rounded_rect(cr, x + s * 0.16, y + s * 0.12, s * 0.36, s * 0.24,
                     s * 0.08);
        cairo_fill(cr);
    } else {
        rounded_rect(cr, x + s * 0.18, y + s * 0.08, s * 0.64, s * 0.84,
                     s * 0.10);
        set_color(cr, color, alpha);
        cairo_fill(cr);
        cairo_rectangle(cr, x + s * 0.32, y + s * 0.34, s * 0.36, s * 0.07);
        set_color(cr, "black", 0.35);
        cairo_fill(cr);
        cairo_rectangle(cr, x + s * 0.32, y + s * 0.50, s * 0.36, s * 0.07);
        cairo_fill(cr);
    }
}

static void draw_node_icon(App *app, cairo_t *cr, const DiskNode *node,
                           double x, double y, int size, bool accent) {
    GdkPixbuf *pb = node_icon(app, node, accent, size);
    double alpha = accent ? 1.0 : 0.82;
    if (pb) {
        cairo_save(cr);
        cairo_push_group(cr);
        gdk_cairo_set_source_pixbuf(cr, pb, x, y);
        cairo_paint(cr);
        cairo_pop_group_to_source(cr);
        if (alpha < 0.999) cairo_paint_with_alpha(cr, alpha);
        else cairo_paint(cr);
        cairo_restore(cr);
        return;
    }
    draw_fallback_icon(cr, node, x, y, size,
                       accent ? app->theme->accent : app->theme->text, alpha);
}

/* Ask a compositor to blur only the top chrome (title bar and HUD strip)
 * via the widely supported _KDE_NET_WM_BLUR_BEHIND_REGION hint. Unsupported
 * compositors simply ignore the property. */
static void update_blur_region(App *app) {
#ifdef GDK_WINDOWING_X11
    if (!app || !app->window) return;
    GdkWindow *gw = gtk_widget_get_window(app->window);
    if (!gw || !GDK_IS_X11_WINDOW(gw)) return;
    Display *dpy = GDK_WINDOW_XDISPLAY(gw);
    Window xid = GDK_WINDOW_XID(gw);
    Atom atom = XInternAtom(dpy, "_KDE_NET_WM_BLUR_BEHIND_REGION", False);
    if (!atom) return;
    bool hdr = app->glass && app->header_blur &&
               clamp_transparency(app->header_transparency) > 0;
    GtkWidget *widgets[2] = {app->header, app->hud};
    unsigned long rects[8];
    int n = 0;
    if (hdr) {
        for (int i = 0; i < 2; i++) {
            GtkWidget *w = widgets[i];
            if (!w || !gtk_widget_get_visible(w) ||
                !gtk_widget_get_mapped(w))
                continue;
            int width = gtk_widget_get_allocated_width(w);
            int height = gtk_widget_get_allocated_height(w);
            if (width < 2 || height < 2) continue;
            int x = 0, y = 0;
            if (!gtk_widget_translate_coordinates(w, app->window, 0, 0, &x,
                                                  &y))
                continue;
            if (x < 0) {
                width += x;
                x = 0;
            }
            if (y < 0) {
                height += y;
                y = 0;
            }
            if (width < 2 || height < 2) continue;
            rects[n * 4 + 0] = (unsigned long)x;
            rects[n * 4 + 1] = (unsigned long)y;
            rects[n * 4 + 2] = (unsigned long)width;
            rects[n * 4 + 3] = (unsigned long)height;
            n++;
        }
    }
    if (n <= 0) {
        if (app->blur_region_set) {
            XDeleteProperty(dpy, xid, atom);
            XFlush(dpy);
            app->blur_region_set = false;
        }
        return;
    }
    XChangeProperty(dpy, xid, atom, XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char *)rects, n * 4);
    XFlush(dpy);
    app->blur_region_set = true;
#else
    (void)app;
#endif
}

static gboolean on_window_size_allocate(GtkWidget *widget,
                                        GdkRectangle *allocation,
                                        gpointer data) {
    (void)widget;
    (void)allocation;
    update_blur_region(data);
    return FALSE;
}

static void on_visible_child_notify(GObject *obj, GParamSpec *pspec,
                                    gpointer data) {
    (void)obj;
    (void)pspec;
    update_blur_region(data);
}

/* ---------- CSS ---------- */

static void apply_theme_css(App *app) {
    const UiTheme *t = app->theme;
    if (app->icon_cache) g_hash_table_remove_all(app->icon_cache);
    char accent_soft[48], accent_line[48], card_hover[48], bg_faint[48];
    char border_soft[48], text_soft[48], pop_bg[48], text_on_accent[48];
    hex_rgba(t->accent, 0.16, accent_soft, sizeof accent_soft);
    hex_rgba(t->accent, 0.08, accent_line, sizeof accent_line);
    hex_rgba(t->border, 0.45, card_hover, sizeof card_hover);
    hex_rgba(t->bg, 0.35, bg_faint, sizeof bg_faint);
    hex_rgba(t->border, 0.60, border_soft, sizeof border_soft);
    hex_rgba(t->text, 0.06, text_soft, sizeof text_soft);
    hex_rgba(t->panel, 1.0, pop_bg, sizeof pop_bg);
    hex_rgba(t->bg, 1.0, text_on_accent, sizeof text_on_accent);

    int ht = clamp_transparency(app->header_transparency);
    bool glass = app->glass && ht > 0;
    double ga = (100.0 - (double)ht) / 100.0;
    char hdr_top[48], hdr_bot[48], hdr_bg[48];
    hex_rgba(t->panel, ga, hdr_top, sizeof hdr_top);
    hex_rgba(t->bg, ga, hdr_bot, sizeof hdr_bot);
    hex_rgba(t->panel, ga, hdr_bg, sizeof hdr_bg);

    GString *s = g_string_new(NULL);
    if (glass) {
        g_string_append_printf(s,
            "window.disk-window, window.disk-window > box,"
            " .disk-result { background-color: transparent; color: %s; }\n",
            t->text);
    } else {
        g_string_append_printf(s,
            "window.disk-window { background-color: %s; color: %s; }\n",
            t->bg, t->text);
    }
    if (glass) {
        g_string_append_printf(s,
            "headerbar.disk-header { background-image: linear-gradient(to bottom, %s, %s);"
            " background-color: %s; color: %s; border-bottom: 1px solid %s;"
            " box-shadow: none; min-height: 52px; padding: 0 8px; }\n",
            hdr_top, hdr_bot, hdr_bg, t->text, border_soft);
    } else {
        g_string_append_printf(s,
            "headerbar.disk-header { background-image: linear-gradient(to bottom, %s, %s);"
            " background-color: %s; color: %s; border-bottom: 1px solid %s;"
            " box-shadow: none; min-height: 52px; padding: 0 8px; }\n",
            t->panel, t->bg, t->panel, t->text, border_soft);
    }
    g_string_append_printf(s,
        "headerbar.disk-header windowcontrols button { background: none;"
        " border: none; box-shadow: none; min-height: 0; min-width: 0;"
        " padding: 4px; color: %s; }\n", t->dim);
    g_string_append_printf(s,
        ".disk-brand { font-weight: 800; font-size: 11pt; color: %s; }\n"
        ".disk-brand-sub { font-size: 8pt; color: %s; }\n",
        t->text, t->dim);
    g_string_append_printf(s,
        ".disk-page-pill { font-size: 7.5pt; font-weight: 700; color: %s;"
        " background-color: %s; border-radius: 9px; padding: 3px 12px; }\n",
        t->accent, accent_soft);
    g_string_append_printf(s,
        "button.disk-icon { background-image: none; background-color: transparent;"
        " color: %s; border: 1px solid transparent; border-radius: 8px;"
        " box-shadow: none; padding: 6px; min-height: 0; min-width: 0; }\n"
        "button.disk-icon:hover { background-color: %s; color: %s;"
        " border-color: %s; }\n"
        "button.disk-icon:active { background-color: %s; }\n"
        "button.disk-icon image { color: %s; }\n"
        "button.disk-icon:hover image { color: %s; }\n",
        t->dim, t->card, t->text, t->border, t->border, t->dim, t->text);
    g_string_append_printf(s,
        "button.disk-btn { background-image: none; background-color: %s;"
        " color: %s; border: 1px solid %s; border-radius: 9px;"
        " box-shadow: none; padding: 5px 12px; min-height: 0; min-width: 0;"
        " font-weight: 600; }\n"
        "button.disk-btn:hover { background-color: %s; border-color: %s; }\n"
        "button.disk-btn:checked { background-color: %s; color: %s;"
        " border-color: %s; }\n",
        t->card, t->text, t->border, t->card, t->accent, accent_soft,
        t->accent, t->accent);
    g_string_append_printf(s,
        ".disk-hud { background-color: %s; border-bottom: 1px solid %s; }\n"
        "scrolledwindow.disk-crumbs-scroll, scrolledwindow.disk-crumbs-scroll viewport,"
        " .disk-crumbs { background-color: transparent; border: none; }\n"
        ".disk-crumbs { padding: 2px 4px; }\n"
        ".disk-body { background-color: %s; padding: 10px 10px 8px 10px; }\n",
        glass ? hdr_bg : t->panel, border_soft, t->bg);
    g_string_append_printf(s,
        "button.disk-crumb { background-image: none; background-color: transparent;"
        " color: %s; border: 1px solid transparent; border-radius: 7px;"
        " box-shadow: none; padding: 4px 8px; min-height: 0; min-width: 0;"
        " font-weight: 600; font-size: 9pt; }\n"
        "button.disk-crumb:hover { background-color: %s; color: %s; }\n"
        "button.disk-crumb.active { background-color: %s; color: %s;"
        " border-color: %s; }\n"
        ".disk-crumb-sep { color: %s; font-size: 9pt; padding: 0 1px; }\n",
        t->dim, t->card, t->text, accent_soft, t->accent, accent_line, t->dim);
    g_string_append_printf(s,
        ".disk-tile { background-color: %s; border: 1px solid %s;"
        " border-radius: 10px; padding: 7px 11px; }\n"
        ".disk-tile-cap { font-size: 7pt; font-weight: 700; color: %s; }\n"
        ".disk-tile-val { font-size: 11pt; font-weight: 700; color: %s; }\n"
        ".disk-tile-val.accent { color: %s; }\n",
        t->card, t->border, t->dim, t->text, t->accent);
    g_string_append_printf(s,
        ".disk-statusbar { background-color: %s; border-top: 1px solid %s;"
        " padding: 4px 10px; }\n"
        ".disk-status { font-family: monospace; font-size: 8.5pt; color: %s; }\n"
        ".disk-hint { font-size: 8pt; color: %s; }\n"
        "progressbar trough { background-color: %s; border: none;"
        " border-radius: 4px; min-height: 6px; }\n"
        "progressbar progress { background-color: %s; border: none;"
        " border-radius: 4px; min-height: 6px; }\n",
        t->panel, border_soft, t->dim, t->dim, t->border, t->accent);
    g_string_append_printf(s,
        "popover.disk-pop, popover.disk-pop.background { background-color: %s;"
        " color: %s; border: 1px solid %s; border-radius: 12px;"
        " box-shadow: none; }\n"
        "popover.disk-pop contents { background-color: %s;"
        " border-radius: 12px; }\n"
        "popover.disk-pop .disk-pop-panel { background-color: %s;"
        " border-radius: 12px; }\n"
        "popover.disk-pop label { color: %s; }\n"
        ".disk-pop-title { font-weight: 700; font-size: 11pt; }\n"
        ".disk-pop-dim { font-size: 8.5pt; color: %s; }\n",
        pop_bg, t->text, t->border, pop_bg, pop_bg, t->text, t->dim);
    g_string_append_printf(s,
        "button.disk-theme { background-image: none; background-color: %s;"
        " color: %s; border: 1px solid %s; border-radius: 8px;"
        " box-shadow: none; padding: 6px 8px; min-height: 0; min-width: 0;"
        " font-weight: 600; font-size: 9pt; }\n"
        "button.disk-theme:hover { border-color: %s; }\n"
        "button.disk-theme.active { background-color: %s; border-color: %s;"
        " color: %s; }\n"
        "popover.disk-pop checkbutton { color: %s; }\n"
        "popover.disk-pop checkbutton check { background-color: %s;"
        " border: 1px solid %s; color: %s; }\n",
        t->card, t->text, t->border, t->accent, accent_soft, t->accent,
        t->accent, t->text, t->card, t->border, t->accent);
    g_string_append_printf(s,
        "menu, .menu { background-color: %s; color: %s; border: 1px solid %s;"
        " border-radius: 8px; padding: 4px; }\n"
        "menu menuitem { color: %s; padding: 5px 10px; border-radius: 6px; }\n"
        "menu menuitem:hover { background-color: %s; color: %s; }\n"
        "tooltip, tooltip.background { background-color: %s; color: %s;"
        " border: 1px solid %s; border-radius: 6px; }\n"
        "tooltip label { color: %s; }\n",
        pop_bg, t->text, t->border, t->text, accent_soft, t->accent, pop_bg,
        t->text, t->border, t->text);
    g_string_append_printf(s,
        ".disk-home { background-color: %s; }\n"
        ".disk-home-card { background-color: %s; border: 1px solid %s;"
        " border-radius: 16px; padding: 24px 26px; }\n"
        ".disk-home-title { font-size: 17pt; font-weight: 800; color: %s; }\n"
        ".disk-home-sub { font-size: 9.5pt; color: %s; }\n"
        ".disk-home-section { font-size: 7.5pt; font-weight: 700; color: %s; }\n"
        ".disk-home-counter { font-size: 8.5pt; color: %s; }\n"
        ".disk-home checkbutton { color: %s; padding: 6px 8px;"
        " border-radius: 8px; }\n"
        ".disk-home checkbutton:hover { background-color: %s; }\n"
        ".disk-home checkbutton check { background-color: %s;"
        " border: 1px solid %s; color: %s; }\n"
        ".disk-home checkbutton check:checked { background-color: %s;"
        " border-color: %s; }\n"
        "button.disk-primary { background-image: none; background-color: %s;"
        " color: %s; border: 1px solid %s; border-radius: 10px;"
        " box-shadow: none; padding: 9px 24px; min-height: 0;"
        " font-weight: 800; font-size: 10pt; }\n"
        "button.disk-primary:hover { background-color: %s;"
        " border-color: %s; }\n"
        "button.disk-primary:disabled { opacity: 0.4; }\n",
        t->bg, t->card, t->border, t->text, t->dim, t->dim, t->dim, t->text,
        card_hover, t->panel, t->border, t->accent, accent_soft, t->accent,
        t->accent, text_on_accent, t->accent, t->accent2, t->accent2);
    (void)text_soft;
    (void)bg_faint;

    const char *dump_path = getenv("ATLAS_DISK_DUMP_CSS");
    if (dump_path && dump_path[0])
        disk_write_atomic(dump_path, s->str, s->len, NULL, 0);
    if (!app->css) {
        app->css = gtk_css_provider_new();
        gtk_style_context_add_provider_for_screen(
            gdk_screen_get_default(), GTK_STYLE_PROVIDER(app->css),
            GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }
    GError *err = NULL;
    if (!gtk_css_provider_load_from_data(app->css, s->str, -1, &err)) {
        fprintf(stderr, "atlas-disk: CSS warning: %s\n",
                err ? err->message : "unknown");
        if (err) g_error_free(err);
    }
    g_string_free(s, TRUE);
    update_blur_region(app);
}

static gboolean draw_logo_cb(GtkWidget *w, cairo_t *cr, gpointer data) {
    App *app = data;
    const UiTheme *t = app->theme;
    int width = gtk_widget_get_allocated_width(w);
    int height = gtk_widget_get_allocated_height(w);
    double s = width < height ? width : height;
    double x = (width - s) / 2.0, y = (height - s) / 2.0;
    rounded_rect(cr, x, y, s, s, s * 0.30);
    set_color(cr, t->accent, 1.0);
    cairo_fill(cr);
    /* Mini treemap cut-out, the Quasar mark. */
    set_color(cr, t->bg, 1.0);
    rounded_rect(cr, x + s * 0.16, y + s * 0.16, s * 0.30, s * 0.42,
                 s * 0.06);
    cairo_fill(cr);
    rounded_rect(cr, x + s * 0.50, y + s * 0.16, s * 0.34, s * 0.24,
                 s * 0.06);
    cairo_fill(cr);
    rounded_rect(cr, x + s * 0.50, y + s * 0.44, s * 0.20, s * 0.40,
                 s * 0.06);
    cairo_fill(cr);
    rounded_rect(cr, x + s * 0.74, y + s * 0.44, s * 0.10, s * 0.40,
                 s * 0.05);
    cairo_fill(cr);
    rounded_rect(cr, x + s * 0.16, y + s * 0.62, s * 0.30, s * 0.22,
                 s * 0.06);
    cairo_fill(cr);
    return FALSE;
}

/* ---------- status and labels ---------- */

static void add_class(GtkWidget *w, const char *cls) {
    if (w) gtk_style_context_add_class(gtk_widget_get_style_context(w), cls);
}

static void set_class(GtkWidget *w, const char *cls, bool on) {
    if (!w) return;
    GtkStyleContext *ctx = gtk_widget_get_style_context(w);
    if (on) gtk_style_context_add_class(ctx, cls);
    else gtk_style_context_remove_class(ctx, cls);
}

static void write_status(const App *app, const char *state,
                         unsigned long long files, unsigned long long dirs,
                         unsigned long long disk, unsigned long long size,
                         unsigned long long errors,
                         unsigned long long elapsed_ms) {
    DiskStatus st;
    memset(&st, 0, sizeof st);
    st.root = app->root_path;
    st.state = state;
    st.files = files;
    st.dirs = dirs;
    st.disk = disk;
    st.size = size;
    st.errors = errors;
    st.elapsed_ms = elapsed_ms;
    disk_status_write(&st);
}

static void update_status_label(App *app) {
    if (!app->status) return;
    if (app->job) return; /* tick updates while scanning */
    if (app->hover) {
        const DiskNode *n = app->hover;
        char disk[32], size[32], pct[32];
        disk_format_bytes(n->disk, disk, sizeof disk);
        disk_format_bytes(n->size, size, sizeof size);
        unsigned long long w = disk_node_weight(n, app->use_disk);
        double p = app->view_weight > 0
                       ? 100.0 * (double)w / (double)app->view_weight
                       : 0.0;
        g_snprintf(pct, sizeof pct, "%.1f%%", p);
        const char *path = app->hover_path ? app->hover_path : "?";
        char *line = g_strdup_printf(
            "%s — %s on disk (%s apparent) · %llu file%s · %llu dir%s · %s of view",
            path, disk, size, n->files, n->files == 1 ? "" : "s", n->dirs,
            n->dirs == 1 ? "" : "s", pct);
        gtk_label_set_text(GTK_LABEL(app->status), line);
        g_free(line);
        return;
    }
    if (app->current) {
        char disk[32], size[32], files[48], dirs[48], errors[32];
        disk_format_bytes(app->current->disk, disk, sizeof disk);
        disk_format_bytes(app->current->size, size, sizeof size);
        disk_format_number(app->current->files, files, sizeof files);
        disk_format_number(app->current->dirs, dirs, sizeof dirs);
        disk_format_number(app->current->errors, errors, sizeof errors);
        char *line = g_strdup_printf(
            "%s file%s · %s dir%s · %s on disk (%s apparent) · %s errors — "
            "click a folder to zoom, Backspace to go up",
            files, app->current->files == 1 ? "" : "s", dirs,
            app->current->dirs == 1 ? "" : "s", disk, size, errors);
        gtk_label_set_text(GTK_LABEL(app->status), line);
        g_free(line);
        return;
    }
    gtk_label_set_text(GTK_LABEL(app->status), "No data");
}

/* Filesystem path for a node. A multi-location scan has a synthetic root
 * with no single path; its top-level children are named by their real root
 * path, so descendants are resolved beneath that. Caller frees. */
static char *node_fs_path(App *app, const DiskNode *node) {
    if (!node) return NULL;
    if (!app->multi_root || !app->tree) return disk_node_path(node);
    if (node == app->tree) return NULL;
    const DiskNode *top = node;
    while (top->parent && top->parent != app->tree) top = top->parent;
    if (!top->parent) return disk_node_path(node);
    GString *s = g_string_new(top->name ? top->name : "");
    const DiskNode *chain[256];
    size_t n = 0;
    for (const DiskNode *p = node; p && p != top && n < 256; p = p->parent)
        chain[n++] = p;
    for (size_t i = n; i > 0; i--) {
        const char *nm = chain[i - 1]->name;
        if (s->len > 0 && s->str[s->len - 1] != '/') g_string_append_c(s, '/');
        g_string_append(s, nm ? nm : "?");
    }
    return g_string_free(s, FALSE);
}

static const char *node_short_name(const DiskNode *node) {
    if (!node || !node->name) return "?";
    const char *slash = strrchr(node->name, '/');
    if (slash && slash[1]) return slash + 1;
    return node->name;
}

static void set_hover(App *app, const DiskNode *node, int source) {
    if (node == app->hover && (node == NULL || source == app->hover_source))
        return;
    app->hover = node;
    app->hover_source = node ? source : 0;
    free(app->hover_path);
    app->hover_path = NULL;
    if (node) {
        if (node->kind == DISK_NODE_OTHER && node->parent) {
            char *pp = node_fs_path(app, node->parent);
            app->hover_path = pp
                ? g_strdup_printf("%s (small files grouped)", pp)
                : g_strdup("Small files grouped");
            free(pp);
        } else {
            app->hover_path = node_fs_path(app, node);
            if (!app->hover_path && node == app->tree)
                app->hover_path = g_strdup("Selected locations (combined scan)");
        }
    }
    if (app->hover_id) {
        g_source_remove(app->hover_id);
        app->hover_id = 0;
    }
    bool top_dirty = app->hover_top >= 0 || source == 2;
    if (source != 2) app->hover_top = -1;
    update_status_label(app);
    if (app->area) gtk_widget_queue_draw(app->area);
    if (app->top_area && top_dirty) gtk_widget_queue_draw(app->top_area);
}

/* ---------- zoom history ---------- */

static void history_push(App *app, const DiskNode *node) {
    if (!node) return;
    if (app->nhistory == app->cap_history) {
        size_t ncap = app->cap_history ? app->cap_history * 2 : 16;
        const DiskNode **nh = realloc(app->history, ncap * sizeof *nh);
        if (!nh) return;
        app->history = nh;
        app->cap_history = ncap;
    }
    app->history[app->nhistory++] = node;
}

static void invalidate_layout(App *app) {
    disk_layout_free(&app->layout);
    app->layout_valid = false;
    app->layout_epoch++;
    app->tm_cache_valid = false;
}

static void set_view(App *app, const DiskNode *node) {
    app->current = node;
    app->selected = NULL;
    set_hover(app, NULL, 0);
    app->hover_top = -1;
    invalidate_layout(app);
    refresh_view(app);
}

static void zoom_to(App *app, const DiskNode *node) {
    if (!node || node == app->current) return;
    history_push(app, app->current);
    set_view(app, node);
}

static void go_back(App *app) {
    if (app->nhistory == 0) return;
    const DiskNode *node = app->history[--app->nhistory];
    set_view(app, node);
}

static void go_up(App *app) {
    if (!app->current || !app->current->parent) return;
    history_push(app, app->current);
    set_view(app, app->current->parent);
}

static void update_title(App *app) {
    if (app->on_home) return;
    char *name = NULL;
    if (app->multi_root && app->tree) {
        if (!app->current || app->current == app->tree)
            name = g_strdup(app->tree->name ? app->tree->name
                                            : "Selected locations");
        else if (app->current->parent == app->tree)
            name = g_strdup(node_short_name(app->current));
        else
            name = g_strdup(app->current->name ? app->current->name : "?");
    } else if (app->current && app->current->parent) {
        name = g_strdup(app->current->name ? app->current->name : "?");
    } else {
        name = g_path_get_basename(app->root_path);
    }
    char *title = g_strdup_printf("Quasar — %s", name);
    gtk_window_set_title(GTK_WINDOW(app->window), title);
    gtk_label_set_text(GTK_LABEL(app->title), name);
    g_free(title);
    g_free(name);
    gtk_widget_set_sensitive(app->back_btn, app->nhistory > 0);
    gtk_widget_set_sensitive(app->up_btn,
                             app->current && app->current->parent != NULL);
}

static void refresh_hud(App *app) {
    const DiskNode *n = app->current;
    char disk[32] = "—", size[32] = "—", files[48] = "—", dirs[48] = "—",
         errs[32] = "—", timebuf[32] = "—";
    if (n) {
        disk_format_bytes(app->view_weight, disk, sizeof disk);
        disk_format_bytes(n->size, size, sizeof size);
        disk_format_number(n->files, files, sizeof files);
        disk_format_number(n->dirs, dirs, sizeof dirs);
        disk_format_number(n->errors, errs, sizeof errs);
    }
    if (app->tree) {
        if (app->elapsed_ms < 10)
            g_strlcpy(timebuf, "<0.01 s", sizeof timebuf);
        else if (app->elapsed_ms >= 60000)
            g_snprintf(timebuf, sizeof timebuf, "%.1f min",
                       app->elapsed_ms / 60000.0);
        else
            g_snprintf(timebuf, sizeof timebuf, "%.2f s",
                       app->elapsed_ms / 1000.0);
    }
    const char *vals[TILE_COUNT] = {disk, size, files, dirs, errs, timebuf};
    for (int i = 0; i < TILE_COUNT; i++)
        if (app->tile_val[i])
            gtk_label_set_text(GTK_LABEL(app->tile_val[i]), vals[i]);
    set_class(app->tile_val[TILE_ERRORS], "accent", n && n->errors > 0);
}

/* ---------- breadcrumbs ---------- */

static gboolean scroll_crumbs_idle(gpointer data) {
    App *app = data;
    if (app->destroyed || !app->crumb_scroll) return G_SOURCE_REMOVE;
    GtkAdjustment *adj = gtk_scrolled_window_get_hadjustment(
        GTK_SCROLLED_WINDOW(app->crumb_scroll));
    if (adj) {
        double v = gtk_adjustment_get_upper(adj) -
                   gtk_adjustment_get_page_size(adj);
        if (v > 0) gtk_adjustment_set_value(adj, v);
    }
    return G_SOURCE_REMOVE;
}

static void crumb_clicked(GtkButton *btn, gpointer data) {
    App *app = data;
    int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "crumb-index"));
    if (app->job) return;
    if (idx < 0 || (size_t)idx >= app->ncrumb_nodes) return;
    const DiskNode *node = app->crumb_nodes[idx];
    if (node && node != app->current) zoom_to(app, node);
}

static void rebuild_breadcrumbs(App *app) {
    if (!app->crumb_box) return;
    GList *children =
        gtk_container_get_children(GTK_CONTAINER(app->crumb_box));
    for (GList *l = children; l; l = l->next)
        gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(children);
    free(app->crumb_nodes);
    app->crumb_nodes = NULL;
    app->ncrumb_nodes = 0;
    if (!app->current) return;
    size_t n = 0;
    for (const DiskNode *p = app->current; p; p = p->parent) n++;
    if (n == 0) return;
    app->crumb_nodes = calloc(n, sizeof *app->crumb_nodes);
    if (!app->crumb_nodes) return;
    size_t i = n;
    for (const DiskNode *p = app->current; p; p = p->parent)
        app->crumb_nodes[--i] = p;
    app->ncrumb_nodes = n;

    char *rootname =
        app->multi_root
            ? g_strdup(app->tree && app->tree->name ? app->tree->name
                                                    : "Selected locations")
            : g_path_get_basename(app->root_path);
    for (size_t k = 0; k < n; k++) {
        const DiskNode *node = app->crumb_nodes[k];
        const char *label;
        char *short_child = NULL;
        if (k == 0)
            label = rootname && rootname[0] ? rootname : app->root_path;
        else if (app->multi_root && node->parent == app->tree) {
            short_child = g_strdup(node_short_name(node));
            label = short_child;
        } else
            label = node->name ? node->name : "?";
        GtkWidget *b = gtk_button_new_with_label(label);
        g_free(short_child);
        add_class(b, "disk-crumb");
        if (k + 1 == n) add_class(b, "active");
        char *tip = node_fs_path(app, node);
        if (!tip && node->name) tip = g_strdup(node->name);
        if (tip) {
            gtk_widget_set_tooltip_text(b, tip);
            free(tip);
        }
        g_object_set_data(G_OBJECT(b), "crumb-index", GINT_TO_POINTER((int)k));
        g_signal_connect(b, "clicked", G_CALLBACK(crumb_clicked), app);
        gtk_box_pack_start(GTK_BOX(app->crumb_box), b, FALSE, FALSE, 0);
        if (k + 1 < n) {
            GtkWidget *sep = gtk_label_new("›");
            add_class(sep, "disk-crumb-sep");
            gtk_box_pack_start(GTK_BOX(app->crumb_box), sep, FALSE, FALSE, 0);
        }
    }
    g_free(rootname);
    gtk_widget_show_all(app->crumb_box);
    if (n > 0) g_idle_add(scroll_crumbs_idle, app);
}

static void refresh_view(App *app) {
    if (!app->current) {
        app->top_count = 0;
        app->view_weight = 0;
    } else {
        app->view_weight = disk_node_weight(app->current, app->use_disk);
        app->top_count = (int)disk_collect_top(
            app->current, app->use_disk, TOP_MAX, app->top_items);
    }
    update_title(app);
    rebuild_breadcrumbs(app);
    refresh_hud(app);
    update_status_label(app);
    if (app->area) gtk_widget_queue_draw(app->area);
    if (app->top_area) gtk_widget_queue_draw(app->top_area);
    if (app->volume_area) gtk_widget_queue_draw(app->volume_area);
}

/* ---------- scan lifecycle ---------- */

static gboolean tick_cb(gpointer data);

static void reset_view_tree(App *app, DiskNode *tree) {
    disk_node_free(app->tree);
    app->tree = tree;
    app->current = tree;
    app->nhistory = 0;
    app->selected = NULL;
    app->hover_top = -1;
    set_hover(app, NULL, 0);
    app->use_disk = tree && tree->disk > 0;
    if (app->mode_btn) {
        g_signal_handlers_block_by_func(app->mode_btn, G_CALLBACK(mode_toggled),
                                        app);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->mode_btn),
                                     !app->use_disk);
        g_signal_handlers_unblock_by_func(app->mode_btn,
                                          G_CALLBACK(mode_toggled), app);
        gtk_button_set_label(GTK_BUTTON(app->mode_btn),
                             app->use_disk ? "Allocated" : "Apparent");
    }
    disk_fs_info(app->root_path, &app->fs);
    if (app->volume_area) {
        char tip[160];
        if (app->fs.ok) {
            char tot[32], used[32], avail[32];
            disk_format_bytes(app->fs.total, tot, sizeof tot);
            disk_format_bytes(app->fs.used, used, sizeof used);
            disk_format_bytes(app->fs.avail, avail, sizeof avail);
            g_snprintf(tip, sizeof tip, "%s total · %s used · %s available",
                       tot, used, avail);
        } else {
            g_snprintf(tip, sizeof tip, "Volume usage unavailable");
        }
        gtk_widget_set_tooltip_text(app->volume_area, tip);
    }
    invalidate_layout(app);
    refresh_view(app);
}

static void free_paths(char **paths, size_t n) {
    if (!paths) return;
    for (size_t i = 0; i < n; i++) g_free(paths[i]);
    g_free(paths);
}

static char **dup_paths(const char *const *paths, size_t n) {
    if (!paths || n == 0) return NULL;
    char **out = g_new0(char *, n);
    if (!out) return NULL;
    for (size_t i = 0; i < n; i++) {
        out[i] = g_strdup(paths[i]);
        if (!out[i]) {
            free_paths(out, i);
            return NULL;
        }
    }
    return out;
}

static void free_job(ScanJob *job) {
    if (!job) return;
    disk_node_free(job->tree);
    free_paths(job->roots, job->nroots);
    disk_progress_destroy(&job->prog);
    free(job);
}

static gboolean scan_done_idle(gpointer data) {
    ScanJob *job = data;
    App *app = &g_app;
    if (app->destroyed || app->job != job) {
        free_job(job);
        return G_SOURCE_REMOVE;
    }
    app->job = NULL;
    if (app->tick_id) {
        g_source_remove(app->tick_id);
        app->tick_id = 0;
    }
    gtk_widget_set_visible(app->spinner_bar, FALSE);
    if (!job->tree) {
        char *msg = g_strdup_printf("Scan failed: %s",
                                    job->err[0] ? job->err : "unknown error");
        gtk_label_set_text(GTK_LABEL(app->status), msg);
        show_error(app, msg);
        g_free(msg);
        app->elapsed_ms = job->elapsed_ms;
        app->multi_root = false;
        free_job(job);
        if (!app->tree) show_home(app);
        else refresh_view(app);
        return G_SOURCE_REMOVE;
    }
    app->elapsed_ms = job->elapsed_ms;
    app->multi_root = job->multi_root;
    reset_view_tree(app, job->tree);
    job->tree = NULL;
    write_status(app, "idle", app->tree->files, app->tree->dirs,
                 app->tree->disk, app->tree->size, app->tree->errors,
                 app->elapsed_ms);
    app->last_status_write = g_get_monotonic_time();
    free_job(job);
    return G_SOURCE_REMOVE;
}

static void *scan_thread(void *arg) {
    ScanJob *job = arg;
    unsigned long long start = now_ms();
    if (job->nroots <= 1) {
        job->tree = disk_scan(job->nroots == 1 ? job->roots[0] : "",
                              &job->prog, job->err, sizeof job->err);
    } else {
        char first_err[512] = "";
        size_t ok_count = 0;
        DiskNode *synth = disk_node_new("Selected locations", DISK_NODE_DIR);
        if (!synth) {
            snprintf(job->err, sizeof job->err, "out of memory");
        } else {
            for (size_t i = 0; i < job->nroots && synth; i++) {
                if (job->prog.cancel) break;
                char err[512] = "";
                DiskNode *t = disk_scan(job->roots[i], &job->prog, err,
                                        sizeof err);
                if (!t) {
                    if (!first_err[0] && err[0])
                        snprintf(first_err, sizeof first_err, "%s", err);
                    if (job->prog.cancel) break;
                    DiskNode *stub =
                        disk_node_new(job->roots[i], DISK_NODE_DIR);
                    if (stub) {
                        stub->dirs = 1;
                        stub->errors = 1;
                        if (!disk_node_add_child(synth, stub))
                            disk_node_free(stub);
                    }
                    continue;
                }
                ok_count++;
                if (!disk_node_add_child(synth, t)) {
                    disk_node_free(t);
                    disk_node_free(synth);
                    synth = NULL;
                    snprintf(job->err, sizeof job->err, "out of memory");
                    break;
                }
            }
            if (synth) {
                if (job->prog.cancel) {
                    disk_node_free(synth);
                    synth = NULL;
                    snprintf(job->err, sizeof job->err, "scan cancelled");
                } else if (ok_count == 0) {
                    disk_node_free(synth);
                    synth = NULL;
                    snprintf(job->err, sizeof job->err, "%s",
                             first_err[0] ? first_err : "scan failed");
                } else {
                    disk_node_sort(synth);
                    job->tree = synth;
                }
            }
        }
    }
    job->elapsed_ms = now_ms() - start;
    g_idle_add(scan_done_idle, job);
    return NULL;
}

static gboolean tick_cb(gpointer data) {
    (void)data;
    App *app = &g_app;
    if (!app->job) {
        app->tick_id = 0;
        return G_SOURCE_REMOVE;
    }
    DiskProgressSnapshot snap;
    disk_progress_snapshot(&app->job->prog, &snap);
    char disk[32], size[32], files[48], dirs[48];
    disk_format_bytes(snap.disk, disk, sizeof disk);
    disk_format_bytes(snap.size, size, sizeof size);
    disk_format_number(snap.files, files, sizeof files);
    disk_format_number(snap.dirs, dirs, sizeof dirs);
    char *line = g_strdup_printf("Scanning… %s files · %s dirs · %s — %s",
                                 files, dirs, disk,
                                 snap.current[0] ? snap.current : "");
    gtk_label_set_text(GTK_LABEL(app->status), line);
    g_free(line);
    /* Determinate marquee: keeps the bar lively without GTK's activity-mode
     * tick callback, which keeps the frame clock running even after the bar
     * is hidden again. */
    {
        double phase =
            fmod((double)(g_get_monotonic_time() - app->scan_started) / 1200000.0,
                 1.0);
        double frac = phase < 0.5 ? phase * 2.0 : (1.0 - phase) * 2.0;
        gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(app->spinner_bar), frac);
    }
    gint64 now = g_get_monotonic_time();
    if (now - app->last_status_write >= 250000) {
        app->last_status_write = now;
        write_status(app, "scanning", snap.files, snap.dirs, snap.disk,
                     snap.size, snap.errors,
                     (unsigned long long)((now - app->scan_started) / 1000));
    }
    return G_SOURCE_CONTINUE;
}

static void show_result_chrome(App *app) {
    app->on_home = false;
    if (app->content && app->result_page)
        gtk_stack_set_visible_child(GTK_STACK(app->content), app->result_page);
    if (app->back_btn) gtk_widget_set_visible(app->back_btn, TRUE);
    if (app->up_btn) gtk_widget_set_visible(app->up_btn, TRUE);
    if (app->home_btn) gtk_widget_set_visible(app->home_btn, TRUE);
    if (app->mode_btn) gtk_widget_set_visible(app->mode_btn, TRUE);
    if (app->rescan_btn) gtk_widget_set_visible(app->rescan_btn, TRUE);
    if (app->term_btn) gtk_widget_set_visible(app->term_btn, TRUE);
    if (app->page_pill)
        gtk_label_set_text(GTK_LABEL(app->page_pill), "TREEMAP");
    if (app->hint)
        gtk_label_set_text(GTK_LABEL(app->hint),
                           "F9 panel · F5 rescan · H home · Ctrl+T terminal");
}

static void start_scan_paths(App *app, const char *const *paths, size_t n) {
    if (!app || !paths || n == 0) return;
    if (app->job) {
        disk_progress_cancel(&app->job->prog);
        app->job = NULL; /* old job frees itself in scan_done_idle */
    }
    if (app->tick_id) {
        g_source_remove(app->tick_id);
        app->tick_id = 0;
    }
    ScanJob *job = calloc(1, sizeof *job);
    if (!job) return;
    job->roots = dup_paths(paths, n);
    if (!job->roots) {
        free(job);
        return;
    }
    job->nroots = n;
    job->multi_root = n > 1;
    /* paths may alias app->roots (e.g. F5 rescan), so copy the first path
     * before replacing and freeing the stored roots. */
    char first_path[sizeof app->root_path];
    g_strlcpy(first_path, paths[0], sizeof first_path);
    char **app_roots = dup_paths(paths, n);
    if (app_roots) {
        free_paths(app->roots, app->nroots);
        app->roots = app_roots;
        app->nroots = n;
    }
    g_strlcpy(app->root_path, first_path, sizeof app->root_path);
    app->multi_root = job->multi_root;
    disk_progress_init(&job->prog);
    app->job = job;
    app->scan_started = g_get_monotonic_time();
    app->last_status_write = 0;
    app->elapsed_ms = 0;
    set_hover(app, NULL, 0);
    app->hover_top = -1;
    app->selected = NULL;
    disk_fs_info(first_path, &app->fs);
    show_result_chrome(app);
    gtk_label_set_text(GTK_LABEL(app->title), "Scanning…");
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(app->spinner_bar), 0.0);
    gtk_widget_set_visible(app->spinner_bar, TRUE);
    gtk_label_set_text(GTK_LABEL(app->status), "Scanning…");
    gtk_widget_set_sensitive(app->back_btn, FALSE);
    gtk_widget_set_sensitive(app->up_btn, FALSE);
    refresh_hud(app);
    gtk_widget_queue_draw(app->area);
    gtk_widget_queue_draw(app->top_area);
    gtk_widget_queue_draw(app->volume_area);

    pthread_t th;
    if (pthread_create(&th, NULL, scan_thread, job) != 0) {
        app->job = NULL;
        free_job(job);
        gtk_label_set_text(GTK_LABEL(app->status),
                           "Could not start scan thread");
        gtk_widget_set_visible(app->spinner_bar, FALSE);
        return;
    }
    pthread_detach(th);
    app->tick_id = g_timeout_add(100, tick_cb, NULL);
    tick_cb(NULL);
}

static void start_scan(App *app, const char *path) {
    if (!path || !path[0]) return;
    const char *p = path;
    start_scan_paths(app, &p, 1);
}

/* ---------- cursors ---------- */

static void set_area_cursor(App *app, GtkWidget *w, bool hand, bool *state) {
    if (*state == hand) return;
    *state = hand;
    GdkDisplay *dpy = gdk_display_get_default();
    if (!app->hand_cursor && dpy)
        app->hand_cursor = gdk_cursor_new_from_name(dpy, "pointer");
    if (!app->arrow_cursor && dpy)
        app->arrow_cursor = gdk_cursor_new_from_name(dpy, "default");
    GdkWindow *win = gtk_widget_get_window(w);
    if (win)
        gdk_window_set_cursor(win, hand ? app->hand_cursor : app->arrow_cursor);
}

/* ---------- treemap ---------- */

static bool ensure_layout(App *app, int w, int h) {
    double tw = (double)w - 2.0 * TM_INSET;
    double th = (double)h - 2.0 * TM_INSET;
    if (tw < 16.0 || th < 16.0) return false;
    if (app->layout_valid && app->layout_w == w && app->layout_h == h)
        return true;
    invalidate_layout(app);
    if (!app->current) return false;
    if (!disk_treemap_layout_ex(app->current, tw, th, app->use_disk,
                                &app->layout)) {
        app->layout_valid = false;
        return false;
    }
    app->layout_valid = true;
    app->layout_w = w;
    app->layout_h = h;
    return true;
}

static void set_layout_text(PangoLayout *layout, PangoFontDescription *fd,
                            const char *text, double width, bool ellipsize) {
    pango_layout_set_font_description(layout, fd);
    pango_layout_set_text(layout, text ? text : "", -1);
    if (width > 0)
        pango_layout_set_width(layout, (int)(width * PANGO_SCALE));
    else
        pango_layout_set_width(layout, -1);
    pango_layout_set_ellipsize(layout,
                               ellipsize ? PANGO_ELLIPSIZE_END
                                         : PANGO_ELLIPSIZE_NONE);
}

static void draw_centered_message(App *app, cairo_t *cr, int w, int h,
                                  const char *msg) {
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *fd =
        pango_font_description_from_string("Sans 10");
    set_layout_text(layout, fd, msg, w - 80 > 10 ? w - 80 : 100, true);
    pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    set_color(cr, app->theme->dim, 0.9);
    cairo_move_to(cr, (w - tw) / 2.0, (h - th) / 2.0);
    pango_cairo_show_layout(cr, layout);
    pango_font_description_free(fd);
    g_object_unref(layout);
}

static void draw_hover_card(App *app, cairo_t *cr, int w, int h) {
    const DiskNode *n = app->hover;
    if (!n) return;
    const UiTheme *t = app->theme;
    const double cw = 312.0, ch = 114.0;
    double cx = app->mouse_x + 20.0;
    double cy = app->mouse_y + 22.0;
    if (cx + cw > w - 10.0) cx = app->mouse_x - cw - 16.0;
    if (cy + ch > h - 10.0) cy = app->mouse_y - ch - 16.0;
    if (cx < 10.0) cx = 10.0;
    if (cy < 10.0) cy = 10.0;
    if (cx + cw > w - 10.0) cx = w - 10.0 - cw;
    if (cy + ch > h - 10.0) cy = h - 10.0 - ch;

    rounded_rect(cr, cx + 2.0, cy + 3.0, cw, ch, 12.0);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.35);
    cairo_fill(cr);
    rounded_rect(cr, cx, cy, cw, ch, 12.0);
    set_color(cr, t->panel, 0.98);
    cairo_fill_preserve(cr);
    set_color(cr, t->accent, 0.60);
    cairo_set_line_width(cr, 1.2);
    cairo_stroke(cr);
    cairo_save(cr);
    rounded_rect(cr, cx, cy, cw, ch, 12.0);
    cairo_clip(cr);
    cairo_rectangle(cr, cx, cy, 4.0, ch);
    set_color(cr, t->accent, 0.90);
    cairo_fill(cr);
    cairo_restore(cr);

    /* The hover card is drawn on every pointer frame, so keep its layout
     * and font descriptions alive instead of re-parsing them each time. */
    static PangoLayout *card_layout;
    static PangoFontDescription *fd_name, *fd_path, *fd_size;
    if (!card_layout) {
        card_layout = pango_cairo_create_layout(cr);
        fd_name = pango_font_description_from_string("Sans Bold 10");
        fd_path = pango_font_description_from_string("Sans 8");
        fd_size = pango_font_description_from_string("Sans Bold 8.5");
    } else {
        pango_cairo_update_layout(cr, card_layout);
    }
    PangoLayout *layout = card_layout;
    double px = cx + 16.0;
    double maxw = cw - 32.0;
    char namebuf[256];
    const char *name = n->name ? n->name : "?";
    if (n->kind == DISK_NODE_OTHER)
        g_snprintf(namebuf, sizeof namebuf, "other files (%llu)", n->files);
    else
        g_snprintf(namebuf, sizeof namebuf, "%s", name);
    set_layout_text(layout, fd_name, namebuf, maxw, true);
    set_color(cr, t->text, 0.96);
    cairo_move_to(cr, px, cy + 10.0);
    pango_cairo_show_layout(cr, layout);

    set_layout_text(layout, fd_path, app->hover_path ? app->hover_path : "?",
                    maxw, true);
    set_color(cr, t->dim, 0.95);
    cairo_move_to(cr, px, cy + 30.0);
    pango_cairo_show_layout(cr, layout);

    char disk[32], size[32], line[160];
    disk_format_bytes(n->disk, disk, sizeof disk);
    disk_format_bytes(n->size, size, sizeof size);
    g_snprintf(line, sizeof line, "%s on disk · %s apparent", disk, size);
    set_layout_text(layout, fd_size, line, maxw, true);
    set_color(cr, t->text, 0.92);
    cairo_move_to(cr, px, cy + 48.0);
    pango_cairo_show_layout(cr, layout);

    g_snprintf(line, sizeof line, "%llu file%s · %llu dir%s", n->files,
               n->files == 1 ? "" : "s", n->dirs, n->dirs == 1 ? "" : "s");
    set_layout_text(layout, fd_path, line, maxw - 90.0, true);
    set_color(cr, t->dim, 0.95);
    cairo_move_to(cr, px, cy + 65.0);
    pango_cairo_show_layout(cr, layout);

    unsigned long long wnode = disk_node_weight(n, app->use_disk);
    double frac = app->view_weight > 0
                      ? (double)wnode / (double)app->view_weight
                      : 0.0;
    if (frac < 0) frac = 0;
    if (frac > 1) frac = 1;
    char pct[32];
    g_snprintf(pct, sizeof pct, "%.1f%% of view", frac * 100.0);
    set_layout_text(layout, fd_size, pct, -1, false);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    (void)ph;
    set_color(cr, t->accent, 0.95);
    cairo_move_to(cr, cx + cw - 14.0 - pw, cy + 64.0);
    pango_cairo_show_layout(cr, layout);

    double bx = px, by = cy + 92.0, bw = cw - 32.0, bh = 4.0;
    rounded_rect(cr, bx, by, bw, bh, 2.0);
    set_color(cr, t->border, 0.8);
    cairo_fill(cr);
    if (frac > 0.001) {
        cairo_save(cr);
        rounded_rect(cr, bx, by, bw, bh, 2.0);
        cairo_clip(cr);
        cairo_rectangle(cr, bx, by, bw * frac, bh);
        set_color(cr, t->accent, 0.95);
        cairo_fill(cr);
        cairo_restore(cr);
    }
}

static void draw_treemap_shell(App *app, cairo_t *cr, int w, int h) {
    const UiTheme *t = app->theme;
    cairo_set_source_rgb(cr, 0.0, 0.0, 0.0);
    set_color(cr, t->bg, 1.0);
    cairo_paint(cr);

    rounded_rect(cr, TM_OUT, TM_OUT, w - 2.0 * TM_OUT, h - 2.0 * TM_OUT,
                 12.0);
    set_color(cr, t->card, 1.0);
    cairo_fill_preserve(cr);
    set_color(cr, t->border, 0.75);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
}

/* Static treemap content: shell, tiles, hatching and labels. Hover/selection
 * overlays and the hover card are intentionally excluded so this can live in
 * a cached surface between pointer moves. */
static void draw_treemap_static(App *app, cairo_t *cr, int w, int h) {
    const UiTheme *t = app->theme;
    draw_treemap_shell(app, cr, w, h);
    if (!ensure_layout(app, w, h) || !app->current) return;
    if (app->layout.count <= 1 || app->current->nchildren == 0) return;

    const char *label_hex = t->text;
    const double ox = TM_INSET, oy = TM_INSET;
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *fd_name =
        pango_font_description_from_string("Sans Bold 9");
    PangoFontDescription *fd_size =
        pango_font_description_from_string("Sans 8");

    cairo_save(cr);
    rounded_rect(cr, TM_OUT + 1.0, TM_OUT + 1.0, w - 2.0 * TM_OUT - 2.0,
                 h - 2.0 * TM_OUT - 2.0, 11.0);
    cairo_clip(cr);

    for (size_t i = 1; i < app->layout.count; i++) {
        const DiskRect *r = &app->layout.items[i];
        double x = ox + r->x + 0.5, y = oy + r->y + 0.5;
        double tw = r->w - 1.0, th = r->h - 1.0;
        if (tw < 1.5 || th < 1.5) continue;
        double rr = 0, gg = 0, bb = 0;
        node_color(app, r->node, r->depth, &rr, &gg, &bb);
        double rad = fmin(tw, th) * 0.06;
        if (rad > 5.0) rad = 5.0;
        if (tw < 6.0 || th < 6.0) rad = 0.0;
        cairo_pattern_t *pat = NULL;
        if (rad > 0.0 && tw * th >= 600.0) {
            pat = cairo_pattern_create_linear(0, y, 0, y + th);
            cairo_pattern_add_color_stop_rgb(
                pat, 0.0, fmin(1.0, rr * 1.10 + 0.012),
                fmin(1.0, gg * 1.10 + 0.012), fmin(1.0, bb * 1.10 + 0.012));
            cairo_pattern_add_color_stop_rgb(pat, 1.0, rr, gg, bb);
            cairo_set_source(cr, pat);
        } else {
            cairo_set_source_rgb(cr, rr, gg, bb);
        }
        if (rad > 0.4) rounded_rect(cr, x, y, tw, th, rad);
        else cairo_rectangle(cr, x, y, tw, th);
        cairo_fill(cr);
        if (pat) cairo_pattern_destroy(pat);

        /* Aggregated small files get a quiet diagonal hatch so they read as
         * a group rather than a single large file. */
        if (r->node->kind == DISK_NODE_OTHER && tw >= 12.0 && th >= 12.0) {
            cairo_save(cr);
            if (rad > 0.4) rounded_rect(cr, x, y, tw, th, rad);
            else cairo_rectangle(cr, x, y, tw, th);
            cairo_clip(cr);
            set_color(cr, t->bg, 0.30);
            cairo_set_line_width(cr, 1.0);
            for (double d = -th; d < tw; d += 7.0) {
                cairo_move_to(cr, x + d, y + th);
                cairo_line_to(cr, x + d + th, y);
            }
            cairo_stroke(cr);
            cairo_restore(cr);
        }

        if (tw >= 5.0 && th >= 5.0) {
            if (rad > 0.4) rounded_rect(cr, x, y, tw, th, rad);
            else cairo_rectangle(cr, x, y, tw, th);
            set_color(cr, t->bg, 0.78);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        }

        char *other_label = NULL;
        const char *label = r->node->name;
        if (r->node->kind == DISK_NODE_OTHER) {
            other_label =
                g_strdup_printf("other files (%llu)", r->node->files);
            label = other_label;
        }
        if (label && label[0] && tw >= 40.0 && th >= 22.0) {
            cairo_save(cr);
            rounded_rect(cr, x + 1.0, y + 1.0, tw - 2.0, th - 2.0,
                         rad > 1.0 ? rad - 1.0 : 0.0);
            cairo_clip(cr);
            set_layout_text(layout, fd_name, label, tw - 10.0, true);
            set_color(cr, label_hex, 0.95);
            cairo_move_to(cr, x + 5.0, y + 5.0);
            pango_cairo_show_layout(cr, layout);
            if (th >= 44.0 && tw >= 64.0) {
                char capt[96], sz[32];
                disk_format_bytes(disk_node_weight(r->node, app->use_disk),
                                  sz, sizeof sz);
                unsigned long long wn =
                    disk_node_weight(r->node, app->use_disk);
                double p = app->view_weight > 0
                               ? 100.0 * (double)wn /
                                     (double)app->view_weight
                               : 0.0;
                if (p >= 10.0)
                    g_snprintf(capt, sizeof capt, "%s · %.0f%%", sz, p);
                else
                    g_snprintf(capt, sizeof capt, "%s · %.1f%%", sz, p);
                set_layout_text(layout, fd_size, capt, tw - 10.0, true);
                set_color(cr, label_hex, 0.66);
                cairo_move_to(cr, x + 5.0, y + 21.0);
                pango_cairo_show_layout(cr, layout);
            }
            cairo_restore(cr);
        }
        g_free(other_label);

    }
    cairo_restore(cr);
    pango_font_description_free(fd_name);
    pango_font_description_free(fd_size);
    g_object_unref(layout);
}

/* Draw selection and hover outlines on top of the cached treemap surface. */
static void draw_treemap_overlays(App *app, cairo_t *cr) {
    const UiTheme *t = app->theme;
    const double ox = TM_INSET, oy = TM_INSET;
    for (size_t i = 1; i < app->layout.count; i++) {
        const DiskRect *r = &app->layout.items[i];
        if (r->node != app->selected && r->node != app->hover) continue;
        double x = ox + r->x + 0.5, y = oy + r->y + 0.5;
        double tw = r->w - 1.0, th = r->h - 1.0;
        if (tw < 1.5 || th < 1.5) continue;
        double rad = fmin(tw, th) * 0.06;
        if (rad > 5.0) rad = 5.0;
        if (tw < 6.0 || th < 6.0) rad = 0.0;
        if (r->node == app->selected) {
            rounded_rect(cr, x + 0.75, y + 0.75, tw - 1.5, th - 1.5, rad);
            set_color(cr, t->accent, 0.92);
            cairo_set_line_width(cr, 1.6);
            cairo_stroke(cr);
        }
        if (r->node == app->hover) {
            rounded_rect(cr, x + 1.0, y + 1.0, tw - 2.0, th - 2.0, rad);
            set_color(cr, t->accent, app->hover_source == 2 ? 0.06 : 0.09);
            cairo_fill_preserve(cr);
            set_color(cr, t->accent, 1.0);
            cairo_set_line_width(cr, 2.0);
            cairo_stroke(cr);
        }
        cairo_set_line_width(cr, 1.0);
    }
}

static void rebuild_treemap_cache(App *app, int w, int h) {
    if (app->tm_cache) {
        cairo_surface_destroy(app->tm_cache);
        app->tm_cache = NULL;
    }
    app->tm_cache = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(app->tm_cache) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(app->tm_cache);
        app->tm_cache = NULL;
        app->tm_cache_valid = false;
        return;
    }
    cairo_t *scr = cairo_create(app->tm_cache);
    draw_treemap_static(app, scr, w, h);
    cairo_destroy(scr);
    app->tm_cache_w = w;
    app->tm_cache_h = h;
    app->tm_cache_epoch = app->layout_epoch;
    app->tm_cache_theme = app->theme_idx;
    app->tm_cache_use_disk = app->use_disk;
    app->tm_cache_current = app->current;
    app->tm_cache_view_weight = app->view_weight;
    app->tm_cache_valid = true;
}

static void draw_treemap(App *app, cairo_t *cr, int w, int h) {
    if (!ensure_layout(app, w, h) || !app->current) {
        draw_treemap_shell(app, cr, w, h);
        draw_centered_message(app, cr, w, h,
                              app->job ? "Scanning…" : "No data");
        return;
    }
    if (app->layout.count <= 1 || app->current->nchildren == 0) {
        draw_treemap_shell(app, cr, w, h);
        draw_centered_message(app, cr, w, h, "This folder has no entries");
        return;
    }
    bool fresh = app->tm_cache_valid && app->tm_cache &&
                 app->tm_cache_w == w && app->tm_cache_h == h &&
                 app->tm_cache_epoch == app->layout_epoch &&
                 app->tm_cache_theme == app->theme_idx &&
                 app->tm_cache_use_disk == app->use_disk &&
                 app->tm_cache_current == app->current &&
                 app->tm_cache_view_weight == app->view_weight;
    if (!fresh) rebuild_treemap_cache(app, w, h);
    if (app->tm_cache) {
        cairo_set_source_surface(cr, app->tm_cache, 0.0, 0.0);
        cairo_paint(cr);
        draw_treemap_overlays(app, cr);
    } else {
        draw_treemap_static(app, cr, w, h);
        draw_treemap_overlays(app, cr);
    }
    if (app->hover_source == 1 && app->hover)
        draw_hover_card(app, cr, w, h);
}

static gboolean draw_cb(GtkWidget *widget, cairo_t *cr, gpointer data) {
    App *app = data;
    int w = gtk_widget_get_allocated_width(widget);
    int h = gtk_widget_get_allocated_height(widget);
    draw_treemap(app, cr, w, h);
    return FALSE;
}

static const DiskRect *hit_at(App *app, double x, double y) {
    int w = gtk_widget_get_allocated_width(app->area);
    int h = gtk_widget_get_allocated_height(app->area);
    if (!ensure_layout(app, w, h)) return NULL;
    const DiskRect *r =
        disk_layout_hit(&app->layout, x - TM_INSET, y - TM_INSET);
    if (r && r->depth < 1) return NULL;
    return r;
}

static gboolean hover_tick_cb(gpointer data) {
    App *app = data;
    app->hover_id = 0;
    if (app->destroyed) return G_SOURCE_REMOVE;
    if (app->area && app->hover_source == 1) gtk_widget_queue_draw(app->area);
    return G_SOURCE_REMOVE;
}

/* Coalesce pointer-move redraws to one per frame while the hover card
 * follows the cursor; the card always uses the latest mouse position. */
static void schedule_hover_redraw(App *app) {
    if (!app->hover_id)
        app->hover_id = g_timeout_add(16, hover_tick_cb, app);
}

static void update_hover(App *app, double x, double y) {
    const DiskRect *r = hit_at(app, x, y);
    const DiskNode *node = r ? r->node : NULL;
    app->mouse_x = x;
    app->mouse_y = y;
    if (node != app->hover || (node && app->hover_source != 1)) {
        set_hover(app, node, 1);
    } else if (node) {
        schedule_hover_redraw(app);
    }
    set_area_cursor(app, app->area, node != NULL, &app->cursor_hand_area);
}

static gboolean motion_cb(GtkWidget *widget, GdkEventMotion *ev,
                          gpointer data) {
    App *app = data;
    (void)widget;
    if (app->job) return FALSE;
    update_hover(app, ev->x, ev->y);
    return FALSE;
}

static gboolean leave_cb(GtkWidget *widget, GdkEventCrossing *ev,
                         gpointer data) {
    App *app = data;
    (void)widget;
    (void)ev;
    if (app->hover_source == 1) {
        set_hover(app, NULL, 0);
        set_area_cursor(app, app->area, false, &app->cursor_hand_area);
    }
    return FALSE;
}

static gboolean press_cb(GtkWidget *widget, GdkEventButton *ev,
                         gpointer data) {
    App *app = data;
    (void)widget;
    if (app->job || ev->type != GDK_BUTTON_PRESS) return FALSE;
    if (ev->button == 8) { /* back */
        go_back(app);
        return TRUE;
    }
    if (ev->button != 1) return FALSE;
    const DiskRect *r = hit_at(app, ev->x, ev->y);
    if (!r || !r->node) {
        if (app->selected) {
            app->selected = NULL;
            gtk_widget_queue_draw(app->area);
            gtk_widget_queue_draw(app->top_area);
        }
        return FALSE;
    }
    const DiskNode *node = r->node;
    const DiskNode *target = node->kind == DISK_NODE_DIR ? node : node->parent;
    const DiskNode *newsel = node->kind == DISK_NODE_DIR ? NULL : node;
    if (target && target->nchildren > 0 && target != app->current) {
        zoom_to(app, target);
        app->selected = newsel;
    } else {
        app->selected = newsel;
    }
    if (app->selected) {
        gtk_widget_queue_draw(app->area);
        gtk_widget_queue_draw(app->top_area);
    }
    return TRUE;
}

/* ---------- largest-items panel ---------- */

#define TOP_HEADER_H 54.0

static double top_row_height(App *app, int h) {
    if (app->top_count <= 0) return 0.0;
    double avail = (double)h - TOP_HEADER_H - 6.0;
    double rowh = avail / app->top_count;
    if (rowh > 50.0) rowh = 50.0;
    if (rowh < 30.0) rowh = 30.0;
    return rowh;
}

static void draw_top_panel(App *app, cairo_t *cr, int w, int h) {
    const UiTheme *t = app->theme;
    set_color(cr, t->bg, 1.0);
    cairo_paint(cr);
    rounded_rect(cr, 0.5, 0.5, w - 1.0, h - 1.0, 12.0);
    set_color(cr, t->card, 1.0);
    cairo_fill_preserve(cr);
    set_color(cr, t->border, 0.85);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *fd_cap =
        pango_font_description_from_string("Sans Bold 8");
    PangoFontDescription *fd_sub =
        pango_font_description_from_string("Sans 7.5");
    PangoFontDescription *fd_name =
        pango_font_description_from_string("Sans Bold 9");
    PangoFontDescription *fd_size =
        pango_font_description_from_string("Monospace Bold 8.5");

    /* Header */
    rounded_rect(cr, 14.0, 12.0, 3.0, 11.0, 1.5);
    set_color(cr, t->accent, 0.95);
    cairo_fill(cr);
    set_layout_text(layout, fd_cap, "LARGEST ITEMS", -1, false);
    set_color(cr, t->dim, 1.0);
    cairo_move_to(cr, 24.0, 10.0);
    pango_cairo_show_layout(cr, layout);
    set_layout_text(layout, fd_cap, "SIZE", -1, false);
    int sw = 0, sh = 0;
    pango_layout_get_pixel_size(layout, &sw, &sh);
    (void)sh;
    cairo_move_to(cr, w - 14.0 - sw, 10.0);
    pango_cairo_show_layout(cr, layout);

    const char *sub = app->job ? "scanning — showing previous view"
                               : "in this view · click to zoom";
    set_layout_text(layout, fd_sub, sub, w - 36.0, true);
    set_color(cr, t->dim, 0.85);
    cairo_move_to(cr, 24.0, 26.0);
    pango_cairo_show_layout(cr, layout);

    cairo_rectangle(cr, 14.0, 46.5, w - 28.0, 1.0);
    set_color(cr, t->border, 0.7);
    cairo_fill(cr);

    if (app->top_count <= 0) {
        set_layout_text(layout, fd_sub, "No entries in this view",
                        w - 40.0, true);
        pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(layout, &tw, &th);
        set_color(cr, t->dim, 0.9);
        cairo_move_to(cr, (w - tw) / 2.0, TOP_HEADER_H + 24.0);
        pango_cairo_show_layout(cr, layout);
        pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
    } else {
        double rowh = top_row_height(app, h);
        bool tall = rowh >= 40.0;
        for (int i = 0; i < app->top_count; i++) {
            double ry = TOP_HEADER_H + i * rowh;
            if (ry + rowh > h - 1.0) break;
            const DiskNode *node = app->top_items[i];
            if (!node) break;
            bool hovered = (i == app->hover_top);
            bool selected = (node == app->selected);
            if (hovered || selected) {
                rounded_rect(cr, 6.0, ry + 1.0, w - 12.0, rowh - 2.0, 8.0);
                if (selected) {
                    set_color(cr, t->accent, 0.10);
                    cairo_fill_preserve(cr);
                    set_color(cr, t->accent, 0.45);
                    cairo_set_line_width(cr, 1.0);
                    cairo_stroke(cr);
                } else {
                    set_color(cr, t->text, 0.06);
                    cairo_fill(cr);
                }
            }
            double cy = ry + rowh / 2.0;
            draw_node_icon(app, cr, node, 14.0, cy - 8.0, 16,
                           node->kind == DISK_NODE_DIR);

            unsigned long long wn = disk_node_weight(node, app->use_disk);
            double frac = app->view_weight > 0
                              ? (double)wn / (double)app->view_weight
                              : 0.0;
            if (frac < 0) frac = 0;
            if (frac > 1) frac = 1;
            double name_y = tall ? ry + 6.0 : ry + (rowh - 15.0) / 2.0;
            double text_x = 40.0;
            double maxw = (double)w - text_x - 14.0 - 72.0;
            if (maxw < 20.0) maxw = 20.0;

            char *display = NULL;
            const char *label = node->name;
            if (node->kind == DISK_NODE_OTHER) {
                display = g_strdup_printf("other files (%llu)", node->files);
                label = display;
            }
            set_layout_text(layout, fd_name, label ? label : "?", maxw, true);
            set_color(cr, hovered ? t->accent : t->text, hovered ? 1.0 : 0.93);
            cairo_move_to(cr, text_x, name_y);
            pango_cairo_show_layout(cr, layout);
            g_free(display);

            char sz[32];
            disk_format_bytes(wn, sz, sizeof sz);
            set_layout_text(layout, fd_size, sz, -1, false);
            int zw = 0, zh = 0;
            pango_layout_get_pixel_size(layout, &zw, &zh);
            (void)zh;
            set_color(cr, t->text, hovered ? 1.0 : 0.85);
            cairo_move_to(cr, w - 14.0 - zw, name_y);
            pango_cairo_show_layout(cr, layout);

            if (tall) {
                char subline[96];
                const char *kindword = node->kind == DISK_NODE_DIR
                                           ? "folder"
                                           : node->kind == DISK_NODE_FILE
                                                 ? "file"
                                                 : "group";
                if (frac * 100.0 >= 10.0)
                    g_snprintf(subline, sizeof subline,
                               "%s · %.0f%% of view", kindword, frac * 100.0);
                else
                    g_snprintf(subline, sizeof subline,
                               "%s · %.1f%% of view", kindword, frac * 100.0);
                set_layout_text(layout, fd_sub, subline, maxw, true);
                set_color(cr, t->dim, 0.9);
                cairo_move_to(cr, text_x, ry + 22.0);
                pango_cairo_show_layout(cr, layout);
            }

            double bx = text_x, bw = (double)w - text_x - 14.0;
            double by = ry + rowh - 5.5;
            double bh = 3.0;
            rounded_rect(cr, bx, by, bw, bh, 1.5);
            set_color(cr, t->text, 0.08);
            cairo_fill(cr);
            if (frac > 0.001) {
                cairo_save(cr);
                rounded_rect(cr, bx, by, bw, bh, 1.5);
                cairo_clip(cr);
                cairo_rectangle(cr, bx, by, bw * frac, bh);
                set_color(cr, t->accent,
                          (hovered || selected) ? 1.0 : 0.82);
                cairo_fill(cr);
                cairo_restore(cr);
            }
        }
    }
    pango_font_description_free(fd_cap);
    pango_font_description_free(fd_sub);
    pango_font_description_free(fd_name);
    pango_font_description_free(fd_size);
    g_object_unref(layout);
}

static gboolean draw_top_cb(GtkWidget *widget, cairo_t *cr, gpointer data) {
    App *app = data;
    int w = gtk_widget_get_allocated_width(widget);
    int h = gtk_widget_get_allocated_height(widget);
    draw_top_panel(app, cr, w, h);
    return FALSE;
}

static int top_row_at(App *app, double y, int h) {
    if (app->top_count <= 0) return -1;
    double rowh = top_row_height(app, h);
    if (rowh <= 0.0 || y < TOP_HEADER_H) return -1;
    int idx = (int)((y - TOP_HEADER_H) / rowh);
    if (idx < 0 || idx >= app->top_count) return -1;
    if (TOP_HEADER_H + (idx + 1) * rowh > h + 0.5) return -1;
    return idx;
}

static gboolean top_motion_cb(GtkWidget *widget, GdkEventMotion *ev,
                              gpointer data) {
    App *app = data;
    if (app->job) return FALSE;
    int h = gtk_widget_get_allocated_height(widget);
    int idx = top_row_at(app, ev->y, h);
    if (idx != app->hover_top) {
        app->hover_top = idx;
        if (idx >= 0) {
            set_hover(app, app->top_items[idx], 2);
        } else if (app->hover_source == 2) {
            set_hover(app, NULL, 0);
        }
        gtk_widget_queue_draw(app->top_area);
    }
    set_area_cursor(app, widget, idx >= 0, &app->cursor_hand_top);
    return FALSE;
}

static gboolean top_leave_cb(GtkWidget *widget, GdkEventCrossing *ev,
                             gpointer data) {
    App *app = data;
    (void)widget;
    (void)ev;
    if (app->hover_top != -1) app->hover_top = -1;
    if (app->hover_source == 2) set_hover(app, NULL, 0);
    gtk_widget_queue_draw(app->top_area);
    set_area_cursor(app, app->top_area, false, &app->cursor_hand_top);
    return FALSE;
}

static gboolean top_press_cb(GtkWidget *widget, GdkEventButton *ev,
                             gpointer data) {
    App *app = data;
    if (app->job || ev->type != GDK_BUTTON_PRESS || ev->button != 1)
        return FALSE;
    int h = gtk_widget_get_allocated_height(widget);
    int idx = top_row_at(app, ev->y, h);
    if (idx < 0) return FALSE;
    const DiskNode *node = app->top_items[idx];
    if (!node) return FALSE;
    app->hover_top = -1;
    if (node->kind == DISK_NODE_DIR) {
        if (node->nchildren > 0) zoom_to(app, node);
    } else {
        const DiskNode *parent = node->parent;
        if (parent && parent != app->current) {
            zoom_to(app, parent);
            app->selected = node;
        } else {
            app->selected = node;
        }
        gtk_widget_queue_draw(app->area);
        gtk_widget_queue_draw(app->top_area);
    }
    return TRUE;
}

/* ---------- volume meter ---------- */

static void draw_volume(App *app, cairo_t *cr, int w, int h) {
    const UiTheme *t = app->theme;
    rounded_rect(cr, 0.5, 0.5, w - 1.0, h - 1.0, 10.0);
    set_color(cr, t->card, 1.0);
    cairo_fill_preserve(cr);
    set_color(cr, t->border, 0.9);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *fd_cap =
        pango_font_description_from_string("Sans Bold 7");
    PangoFontDescription *fd_val =
        pango_font_description_from_string("Sans Bold 8.5");
    PangoFontDescription *fd_sub =
        pango_font_description_from_string("Sans 7.5");

    set_layout_text(layout, fd_cap, "VOLUME", -1, false);
    set_color(cr, t->dim, 1.0);
    cairo_move_to(cr, 12.0, 7.0);
    pango_cairo_show_layout(cr, layout);

    double used_pct = 0.0;
    if (app->fs.ok) {
        unsigned long long denom = app->fs.used + app->fs.avail;
        used_pct = denom > 0
                       ? 100.0 * (double)app->fs.used / (double)denom
                       : 0.0;
    }
    char pctbuf[32];
    if (app->fs.ok)
        g_snprintf(pctbuf, sizeof pctbuf, "%.0f%% used", used_pct);
    else
        g_snprintf(pctbuf, sizeof pctbuf, "—");
    set_layout_text(layout, fd_val, pctbuf, -1, false);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    (void)ph;
    set_color(cr, app->fs.ok && used_pct >= 90.0 ? t->accent : t->text,
              app->fs.ok && used_pct >= 90.0 ? 1.0 : 0.85);
    cairo_move_to(cr, w - 12.0 - pw, 6.0);
    pango_cairo_show_layout(cr, layout);

    double bx = 12.0, by = 24.0, bw = (double)w - 24.0, bh = 8.0;
    if (bw < 20.0) bw = 20.0;
    rounded_rect(cr, bx, by, bw, bh, 4.0);
    set_color(cr, t->border, 0.85);
    cairo_fill(cr);

    unsigned long long scanned =
        app->tree ? disk_node_weight(app->tree, app->use_disk) : 0;
    if (app->fs.ok && app->fs.total > 0) {
        double uf = (double)app->fs.used / (double)app->fs.total;
        double sf = (double)scanned / (double)app->fs.total;
        if (uf > 1.0) uf = 1.0;
        if (uf < 0.0) uf = 0.0;
        if (sf > uf) sf = uf;
        if (sf < 0.0) sf = 0.0;
        cairo_save(cr);
        rounded_rect(cr, bx, by, bw, bh, 4.0);
        cairo_clip(cr);
        if (uf > 0.0) {
            cairo_rectangle(cr, bx, by, bw * uf, bh);
            set_color(cr, t->text, 0.22);
            cairo_fill(cr);
        }
        if (sf > 0.0) {
            cairo_pattern_t *pat = cairo_pattern_create_linear(bx, 0, bx + bw,
                                                               0);
            double ar = 0, ag = 0, ab = 0, br = 0, bg = 0, bb = 0;
            parse_hex(t->accent2, &ar, &ag, &ab);
            parse_hex(t->accent, &br, &bg, &bb);
            cairo_pattern_add_color_stop_rgb(pat, 0.0, ar, ag, ab);
            cairo_pattern_add_color_stop_rgb(pat, 1.0, br, bg, bb);
            cairo_set_source(cr, pat);
            cairo_rectangle(cr, bx, by, bw * sf, bh);
            cairo_fill(cr);
            cairo_pattern_destroy(pat);
        }
        cairo_restore(cr);
    }

    char subline[160], sc[32], av[32], tot[32];
    if (app->tree)
        disk_format_bytes(scanned, sc, sizeof sc);
    else
        g_strlcpy(sc, "—", sizeof sc);
    if (app->fs.ok) {
        disk_format_bytes(app->fs.avail, av, sizeof av);
        disk_format_bytes(app->fs.total, tot, sizeof tot);
        g_snprintf(subline, sizeof subline,
                   "scanned %s · %s free of %s", sc, av, tot);
    } else {
        g_snprintf(subline, sizeof subline,
                   "scanned %s · volume info unavailable", sc);
    }
    set_layout_text(layout, fd_sub, subline, bw, true);
    set_color(cr, t->dim, 0.95);
    cairo_move_to(cr, 12.0, 38.0);
    pango_cairo_show_layout(cr, layout);

    pango_font_description_free(fd_cap);
    pango_font_description_free(fd_val);
    pango_font_description_free(fd_sub);
    g_object_unref(layout);
}

static gboolean draw_volume_cb(GtkWidget *widget, cairo_t *cr,
                               gpointer data) {
    App *app = data;
    int w = gtk_widget_get_allocated_width(widget);
    int h = gtk_widget_get_allocated_height(widget);
    draw_volume(app, cr, w, h);
    return FALSE;
}

/* ---------- dialogs and external actions ---------- */

static void show_error(App *app, const char *msg) {
    GtkWidget *dlg = gtk_message_dialog_new(
        GTK_WINDOW(app->window), GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", msg);
    gtk_window_set_title(GTK_WINDOW(dlg), "Quasar");
    g_signal_connect(dlg, "response", G_CALLBACK(gtk_widget_destroy), NULL);
    gtk_widget_show_all(dlg);
}

static void open_terminal_view(App *app) {
    if (!app->current) return;
    if (app->current == app->tree && app->multi_root) {
        show_error(app,
                   "The combined scan has no single folder.\n"
                   "Zoom into a location first to open it in ATLAS Terminal.");
        return;
    }
    if (app->current->kind != DISK_NODE_DIR) {
        show_error(app, "Select a folder to open in ATLAS Terminal.");
        return;
    }
    char *path = node_fs_path(app, app->current);
    if (!path || !path[0]) {
        free(path);
        show_error(app, "Could not resolve the current folder path.");
        return;
    }
    char *prog = g_find_program_in_path("atlas-terminal");
    if (!prog) {
        free(path);
        show_error(app,
                   "atlas-terminal was not found in PATH.\n"
                   "Install ATLAS Terminal to open folders from Quasar.");
        return;
    }
    GError *err = NULL;
    gchar *argv[] = {prog, NULL};
    if (!g_spawn_async(path, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL,
                       &err)) {
        char *msg = g_strdup_printf("Could not start atlas-terminal:\n%s",
                                    err ? err->message : "unknown error");
        show_error(app, msg);
        g_free(msg);
        if (err) g_error_free(err);
    }
    free(prog);
    free(path);
}

/* ---------- settings popover ---------- */

static void panel_toggled_cb(GtkToggleButton *btn, gpointer data);
static void set_panel_visible(App *app, bool show, bool save) {
    app->show_panel = show;
    if (app->top_area) gtk_widget_set_visible(app->top_area, show);
    if (app->panel_check) {
        g_signal_handlers_block_by_func(app->panel_check,
                                        G_CALLBACK(panel_toggled_cb), app);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->panel_check),
                                     show);
        g_signal_handlers_unblock_by_func(app->panel_check,
                                          G_CALLBACK(panel_toggled_cb), app);
    }
    if (save) save_config(app);
}

static void panel_toggled_cb(GtkToggleButton *btn, gpointer data) {
    App *app = data;
    set_panel_visible(app, gtk_toggle_button_get_active(btn), true);
}

static void update_theme_buttons(App *app) {
    for (int i = 0; i < THEME_COUNT; i++)
        set_class(app->theme_btns[i], "active", i == app->theme_idx);
}

static void set_theme(App *app, int idx) {
    if (idx < 0 || idx >= THEME_COUNT) return;
    app->theme_idx = idx;
    app->theme = theme_at(idx);
    app->tm_cache_valid = false;
    apply_theme_css(app);
    update_theme_buttons(app);
    if (app->logo) gtk_widget_queue_draw(app->logo);
    if (app->area) gtk_widget_queue_draw(app->area);
    if (app->top_area) gtk_widget_queue_draw(app->top_area);
    if (app->volume_area) gtk_widget_queue_draw(app->volume_area);
    save_config(app);
}

static void theme_clicked(GtkButton *btn, gpointer data) {
    App *app = data;
    int idx = GPOINTER_TO_INT(
        g_object_get_data(G_OBJECT(btn), "theme-index"));
    set_theme(app, idx);
}

static void trans_changed_cb(GtkRange *range, gpointer data) {
    App *app = data;
    app->header_transparency =
        clamp_transparency((int)(gtk_range_get_value(range) + 0.5));
    if (app->prefs_trans_value) {
        char buf[16];
        snprintf(buf, sizeof buf, "%d%%", app->header_transparency);
        gtk_label_set_text(GTK_LABEL(app->prefs_trans_value), buf);
    }
    apply_theme_css(app);
    save_config(app);
}

static void blur_toggled_cb(GtkToggleButton *btn, gpointer data) {
    App *app = data;
    app->header_blur = gtk_toggle_button_get_active(btn);
    apply_theme_css(app);
    save_config(app);
}

static GtkWidget *build_prefs_popover(App *app) {
    GtkWidget *pop = gtk_popover_new(NULL);
    add_class(pop, "disk-pop");
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    add_class(box, "disk-pop-panel");
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);
    gtk_widget_set_size_request(box, 286, -1);

    GtkWidget *title = gtk_label_new("Appearance");
    gtk_label_set_xalign(GTK_LABEL(title), 0.0f);
    add_class(title, "disk-pop-title");
    gtk_box_pack_start(GTK_BOX(box), title, FALSE, FALSE, 0);

    GtkWidget *dim = gtk_label_new(
        "Main surfaces stay black or white; accents tint tiles, meters "
        "and highlights.");
    gtk_label_set_line_wrap(GTK_LABEL(dim), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(dim), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(dim), 38);
    gtk_label_set_xalign(GTK_LABEL(dim), 0.0f);
    add_class(dim, "disk-pop-dim");
    gtk_box_pack_start(GTK_BOX(box), dim, FALSE, FALSE, 0);

    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);
    for (int i = 0; i < THEME_COUNT; i++) {
        GtkWidget *b = gtk_button_new_with_label(themes[i].name);
        add_class(b, "disk-theme");
        g_object_set_data(G_OBJECT(b), "theme-index", GINT_TO_POINTER(i));
        g_signal_connect(b, "clicked", G_CALLBACK(theme_clicked), app);
        gtk_grid_attach(GTK_GRID(grid), b, i % 2, i / 2, 1, 1);
        app->theme_btns[i] = b;
    }
    gtk_box_pack_start(GTK_BOX(box), grid, FALSE, FALSE, 0);

    app->panel_check =
        gtk_check_button_new_with_label("Show largest-items panel");
    g_signal_connect(app->panel_check, "toggled",
                     G_CALLBACK(panel_toggled_cb), app);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->panel_check),
                                 app->show_panel);
    gtk_box_pack_start(GTK_BOX(box), app->panel_check, FALSE, FALSE, 0);

    GtkWidget *gtitle = gtk_label_new("HEADER GLASS");
    gtk_label_set_xalign(GTK_LABEL(gtitle), 0.0f);
    add_class(gtitle, "disk-home-section");
    gtk_box_pack_start(GTK_BOX(box), gtitle, FALSE, FALSE, 0);

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    app->prefs_trans_scale = gtk_scale_new_with_range(
        GTK_ORIENTATION_HORIZONTAL, 0, 80, 5);
    gtk_scale_set_draw_value(GTK_SCALE(app->prefs_trans_scale), FALSE);
    gtk_range_set_value(GTK_RANGE(app->prefs_trans_scale),
                        clamp_transparency(app->header_transparency));
    gtk_widget_set_hexpand(app->prefs_trans_scale, TRUE);
    gtk_widget_set_valign(app->prefs_trans_scale, GTK_ALIGN_CENTER);
    g_signal_connect(app->prefs_trans_scale, "value-changed",
                     G_CALLBACK(trans_changed_cb), app);
    gtk_box_pack_start(GTK_BOX(row), app->prefs_trans_scale, TRUE, TRUE, 0);
    app->prefs_trans_value = gtk_label_new("");
    {
        char buf[16];
        snprintf(buf, sizeof buf, "%d%%",
                 clamp_transparency(app->header_transparency));
        gtk_label_set_text(GTK_LABEL(app->prefs_trans_value), buf);
    }
    gtk_label_set_width_chars(GTK_LABEL(app->prefs_trans_value), 4);
    gtk_label_set_xalign(GTK_LABEL(app->prefs_trans_value), 1.0f);
    add_class(app->prefs_trans_value, "disk-pop-dim");
    gtk_box_pack_start(GTK_BOX(row), app->prefs_trans_value, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);

    app->prefs_blur_check =
        gtk_check_button_new_with_label("Blur behind header bars");
    g_signal_connect(app->prefs_blur_check, "toggled",
                     G_CALLBACK(blur_toggled_cb), app);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->prefs_blur_check),
                                 app->header_blur);
    gtk_box_pack_start(GTK_BOX(box), app->prefs_blur_check, FALSE, FALSE, 0);

    GtkWidget *glass_note = gtk_label_new(
        "Only the title bar and HUD strip turn translucent; the treemap, "
        "largest-items panel, home page and status bar stay solid. Without "
        "a compositor, panels stay opaque.");
    gtk_label_set_line_wrap(GTK_LABEL(glass_note), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(glass_note),
                                 PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(glass_note), 38);
    gtk_label_set_xalign(GTK_LABEL(glass_note), 0.0f);
    add_class(glass_note, "disk-pop-dim");
    gtk_box_pack_start(GTK_BOX(box), glass_note, FALSE, FALSE, 0);

    GtkWidget *hint = gtk_label_new(
        "F9 toggles the panel · Ctrl+T opens this folder in ATLAS Terminal");
    gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(hint), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(hint), 38);
    gtk_label_set_xalign(GTK_LABEL(hint), 0.0f);
    add_class(hint, "disk-pop-dim");
    gtk_box_pack_start(GTK_BOX(box), hint, FALSE, FALSE, 0);

    gtk_container_add(GTK_CONTAINER(pop), box);
    gtk_widget_show_all(box);
    gtk_popover_set_position(GTK_POPOVER(pop), GTK_POS_BOTTOM);
    return pop;
}

static void prefs_clicked(GtkButton *btn, gpointer data) {
    App *app = data;
    GtkWidget *pop = app->popover;
    if (!pop) return;
    if (gtk_widget_get_visible(pop)) {
        gtk_popover_popdown(GTK_POPOVER(pop));
        return;
    }
    update_theme_buttons(app);
    g_signal_handlers_block_by_func(app->panel_check,
                                    G_CALLBACK(panel_toggled_cb), app);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->panel_check),
                                 app->show_panel);
    g_signal_handlers_unblock_by_func(app->panel_check,
                                      G_CALLBACK(panel_toggled_cb), app);
    if (app->prefs_trans_scale) {
        g_signal_handlers_block_by_func(app->prefs_trans_scale,
                                        G_CALLBACK(trans_changed_cb), app);
        gtk_range_set_value(GTK_RANGE(app->prefs_trans_scale),
                            clamp_transparency(app->header_transparency));
        g_signal_handlers_unblock_by_func(app->prefs_trans_scale,
                                          G_CALLBACK(trans_changed_cb), app);
    }
    if (app->prefs_trans_value) {
        char buf[16];
        snprintf(buf, sizeof buf, "%d%%",
                 clamp_transparency(app->header_transparency));
        gtk_label_set_text(GTK_LABEL(app->prefs_trans_value), buf);
    }
    if (app->prefs_blur_check) {
        g_signal_handlers_block_by_func(app->prefs_blur_check,
                                        G_CALLBACK(blur_toggled_cb), app);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->prefs_blur_check),
                                     app->header_blur);
        g_signal_handlers_unblock_by_func(app->prefs_blur_check,
                                          G_CALLBACK(blur_toggled_cb), app);
    }
    gtk_popover_set_relative_to(GTK_POPOVER(pop), GTK_WIDGET(btn));
    gtk_popover_popup(GTK_POPOVER(pop));
}

/* ---------- home: choose locations to scan ---------- */

static char *home_display_path(const char *path) {
    if (!path) return g_strdup("");
    const char *home = g_getenv("HOME");
    if (!home || !home[0]) home = g_get_home_dir();
    if (home && home[0] && strncmp(path, home, strlen(home)) == 0) {
        const char *rest = path + strlen(home);
        if (*rest == '\0') return g_strdup("~");
        if (*rest == '/') return g_strconcat("~", rest, NULL);
    }
    return g_strdup(path);
}

static void home_update_controls(App *app) {
    int checked = 0;
    for (int i = 0; i < app->n_home_targets; i++) {
        HomeTarget *t = &app->home_targets[i];
        if (t->check &&
            gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(t->check)))
            checked++;
    }
    bool all = app->n_home_targets > 0 && checked == app->n_home_targets;
    if (app->home_check_all) {
        app->home_suppress = true;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->home_check_all),
                                     all);
        gtk_toggle_button_set_inconsistent(GTK_TOGGLE_BUTTON(app->home_check_all),
                                           checked > 0 && !all);
        app->home_suppress = false;
    }
    if (app->home_analyze)
        gtk_widget_set_sensitive(app->home_analyze, checked > 0);
    if (app->home_hint) {
        char buf[96];
        if (checked == 0)
            snprintf(buf, sizeof buf, "No locations selected");
        else if (checked == 1)
            snprintf(buf, sizeof buf, "1 location selected");
        else
            snprintf(buf, sizeof buf, "%d locations selected", checked);
        gtk_label_set_text(GTK_LABEL(app->home_hint), buf);
    }
}

static void home_target_toggled(GtkToggleButton *btn, gpointer data) {
    (void)btn;
    App *app = data;
    if (app->home_suppress) return;
    home_update_controls(app);
}

static void home_check_all_toggled(GtkToggleButton *btn, gpointer data) {
    App *app = data;
    if (app->home_suppress) return;
    bool on = gtk_toggle_button_get_active(btn);
    app->home_suppress = true;
    for (int i = 0; i < app->n_home_targets; i++) {
        HomeTarget *t = &app->home_targets[i];
        if (t->check)
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(t->check), on);
    }
    app->home_suppress = false;
    home_update_controls(app);
}

static void home_add_target_row(App *app, const char *label, const char *path,
                                bool checked, bool standard) {
    if (!app->home_grid || !label || !path || !path[0] ||
        app->n_home_targets >= HOME_MAX_TARGETS)
        return;
    GtkWidget *cb = gtk_check_button_new_with_label(label);
    gtk_widget_set_hexpand(cb, TRUE);
    gtk_widget_set_tooltip_text(cb, path);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(cb), checked);
    int idx = app->n_home_targets;
    HomeTarget *t = &app->home_targets[idx];
    t->label = g_strdup(label);
    t->path = g_strdup(path);
    t->check = cb;
    t->standard = standard;
    g_signal_connect(cb, "toggled", G_CALLBACK(home_target_toggled), app);
    gtk_grid_attach(GTK_GRID(app->home_grid), cb, idx % 2, idx / 2, 1, 1);
    app->n_home_targets++;
    if (app->window && gtk_widget_get_visible(app->window))
        gtk_widget_show_all(cb);
}

static void home_populate_targets(App *app) {
    const char *home = g_getenv("HOME");
    if (!home || !home[0]) home = g_get_home_dir();
    if (home && home[0] && g_file_test(home, G_FILE_TEST_IS_DIR)) {
        home_add_target_row(app, "Home", home, TRUE, TRUE);
        static const char *subs[] = {"Desktop",  "Documents", "Downloads",
                                     "Pictures", "Music",     "Videos",
                                     "Projects"};
        for (size_t i = 0; i < sizeof subs / sizeof subs[0]; i++) {
            char *p = g_build_filename(home, subs[i], NULL);
            if (p && g_file_test(p, G_FILE_TEST_IS_DIR))
                home_add_target_row(app, subs[i], p, FALSE, TRUE);
            g_free(p);
        }
    }
    if (g_file_test("/", G_FILE_TEST_IS_DIR))
        home_add_target_row(app, "Root (/)", "/", FALSE, TRUE);
    if (app->n_home_targets == 0)
        home_add_target_row(app, "Current folder", ".", TRUE, TRUE);
}

static void home_start_analyze(App *app) {
    const char *paths[HOME_MAX_TARGETS];
    size_t n = 0;
    for (int i = 0; i < app->n_home_targets; i++) {
        HomeTarget *t = &app->home_targets[i];
        if (t->check &&
            gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(t->check)) &&
            t->path)
            paths[n++] = t->path;
    }
    if (n == 0) return;
    start_scan_paths(app, paths, n);
}

static void home_analyze_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    home_start_analyze(data);
}

static void home_add_other_path(App *app, const char *path) {
    char *canon = g_canonicalize_filename(path, NULL);
    if (!canon) return;
    if (!g_file_test(canon, G_FILE_TEST_IS_DIR)) {
        show_error(app, "That folder could not be found.");
        g_free(canon);
        return;
    }
    for (int i = 0; i < app->n_home_targets; i++) {
        HomeTarget *t = &app->home_targets[i];
        if (t->path && strcmp(t->path, canon) == 0) {
            if (t->check)
                gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(t->check),
                                             TRUE);
            g_free(canon);
            home_update_controls(app);
            return;
        }
    }
    char *disp = home_display_path(canon);
    char *label = NULL;
    if (disp && strlen(disp) > 34) {
        const char *base = strrchr(canon, '/');
        base = (base && base[1]) ? base + 1 : canon;
        label = g_strdup_printf("Other: %s", base);
    } else {
        label = g_strdup_printf("Other: %s", disp ? disp : canon);
    }
    home_add_target_row(app, label, canon, TRUE, FALSE);
    g_free(label);
    g_free(disp);
    g_free(canon);
    home_update_controls(app);
}

static void home_other_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    App *app = data;
    GtkWidget *d = gtk_file_chooser_dialog_new(
        "Add Folder", GTK_WINDOW(app->window),
        GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "_Cancel", GTK_RESPONSE_CANCEL,
        "_Add", GTK_RESPONSE_ACCEPT, NULL);
    gtk_window_set_modal(GTK_WINDOW(d), TRUE);
    char *chosen = NULL;
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT)
        chosen = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
    gtk_widget_destroy(d);
    if (chosen) {
        home_add_other_path(app, chosen);
        g_free(chosen);
    }
}

static GtkWidget *build_home_page(App *app) {
    GtkWidget *home = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    add_class(home, "disk-home");
    GtkWidget *center = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_halign(center, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(center, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(center, TRUE);
    gtk_widget_set_vexpand(center, TRUE);
    gtk_box_pack_start(GTK_BOX(home), center, TRUE, TRUE, 0);

    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
    add_class(card, "disk-home-card");
    gtk_widget_set_size_request(card, 620, -1);
    gtk_box_pack_start(GTK_BOX(center), card, FALSE, FALSE, 0);

    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
    app->home_logo = gtk_drawing_area_new();
    gtk_widget_set_size_request(app->home_logo, 42, 42);
    gtk_widget_set_valign(app->home_logo, GTK_ALIGN_CENTER);
    g_signal_connect(app->home_logo, "draw", G_CALLBACK(draw_logo_cb), app);
    gtk_box_pack_start(GTK_BOX(head), app->home_logo, FALSE, FALSE, 0);
    GtkWidget *htext = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    GtkWidget *htitle = gtk_label_new("What would you like to check?");
    gtk_label_set_xalign(GTK_LABEL(htitle), 0.0f);
    add_class(htitle, "disk-home-title");
    GtkWidget *hsub = gtk_label_new(
        "Pick folders or whole locations. Quasar scans only what you tick "
        "and combines the results into one treemap.");
    gtk_label_set_line_wrap(GTK_LABEL(hsub), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(hsub), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(hsub), 54);
    gtk_label_set_xalign(GTK_LABEL(hsub), 0.0f);
    add_class(hsub, "disk-home-sub");
    gtk_box_pack_start(GTK_BOX(htext), htitle, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(htext), hsub, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(head), htext, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(card), head, FALSE, FALSE, 0);

    GtkWidget *secrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *sec = gtk_label_new("LOCATIONS");
    gtk_label_set_xalign(GTK_LABEL(sec), 0.0f);
    add_class(sec, "disk-home-section");
    app->home_check_all = gtk_check_button_new_with_label("Check all");
    gtk_widget_set_tooltip_text(app->home_check_all,
                                "Tick or untick every location");
    g_signal_connect(app->home_check_all, "toggled",
                     G_CALLBACK(home_check_all_toggled), app);
    gtk_box_pack_start(GTK_BOX(secrow), sec, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(secrow), app->home_check_all, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), secrow, FALSE, FALSE, 0);

    app->home_grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(app->home_grid), 4);
    gtk_grid_set_column_spacing(GTK_GRID(app->home_grid), 20);
    gtk_grid_set_column_homogeneous(GTK_GRID(app->home_grid), TRUE);
    gtk_box_pack_start(GTK_BOX(card), app->home_grid, FALSE, FALSE, 0);
    home_populate_targets(app);

    GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    app->home_other_btn = gtk_button_new_with_label("Other folder…");
    add_class(app->home_other_btn, "disk-btn");
    gtk_widget_set_tooltip_text(app->home_other_btn,
                                "Choose any folder to add to the list");
    g_signal_connect(app->home_other_btn, "clicked",
                     G_CALLBACK(home_other_clicked), app);
    app->home_hint = gtk_label_new("");
    add_class(app->home_hint, "disk-home-counter");
    gtk_label_set_xalign(GTK_LABEL(app->home_hint), 0.0f);
    gtk_widget_set_hexpand(app->home_hint, TRUE);
    app->home_analyze = gtk_button_new_with_label("Analyze");
    add_class(app->home_analyze, "disk-primary");
    gtk_widget_set_tooltip_text(app->home_analyze,
                                "Scan the selected locations (Enter)");
    g_signal_connect(app->home_analyze, "clicked",
                     G_CALLBACK(home_analyze_clicked), app);
    gtk_box_pack_start(GTK_BOX(foot), app->home_other_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(foot), app->home_hint, TRUE, TRUE, 0);
    gtk_box_pack_end(GTK_BOX(foot), app->home_analyze, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(card), foot, FALSE, FALSE, 0);

    home_update_controls(app);
    return home;
}

static void show_home(App *app) {
    if (!app) return;
    if (app->job) {
        disk_progress_cancel(&app->job->prog);
        app->job = NULL;
    }
    if (app->tick_id) {
        g_source_remove(app->tick_id);
        app->tick_id = 0;
    }
    app->on_home = true;
    set_hover(app, NULL, 0);
    app->selected = NULL;
    app->hover_top = -1;
    if (app->content && app->home_page)
        gtk_stack_set_visible_child(GTK_STACK(app->content), app->home_page);
    if (app->spinner_bar) gtk_widget_set_visible(app->spinner_bar, FALSE);
    if (app->back_btn) gtk_widget_set_visible(app->back_btn, FALSE);
    if (app->up_btn) gtk_widget_set_visible(app->up_btn, FALSE);
    if (app->home_btn) gtk_widget_set_visible(app->home_btn, FALSE);
    if (app->mode_btn) gtk_widget_set_visible(app->mode_btn, FALSE);
    if (app->rescan_btn) gtk_widget_set_visible(app->rescan_btn, FALSE);
    if (app->term_btn) gtk_widget_set_visible(app->term_btn, FALSE);
    if (app->page_pill) gtk_label_set_text(GTK_LABEL(app->page_pill), "HOME");
    if (app->title)
        gtk_label_set_text(GTK_LABEL(app->title), "Choose locations");
    if (app->window)
        gtk_window_set_title(GTK_WINDOW(app->window), "Quasar — Home");
    if (app->status)
        gtk_label_set_text(GTK_LABEL(app->status),
                           "Choose locations to scan, then press Analyze.");
    if (app->hint)
        gtk_label_set_text(GTK_LABEL(app->hint),
                           "Space toggles · Enter analyzes · Check all scans everything");
    home_update_controls(app);
}

/* ---------- header callbacks and keys ---------- */

static void home_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    App *app = data;
    if (!app->on_home) show_home(app);
}

static void back_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    App *app = data;
    if (!app->job) go_back(app);
}

static void up_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    App *app = data;
    if (!app->job) go_up(app);
}

static void rescan_current(App *app) {
    if (app->nroots > 0 && app->roots)
        start_scan_paths(app, (const char *const *)app->roots, app->nroots);
    else if (app->root_path[0])
        start_scan(app, app->root_path);
}

static void rescan_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    App *app = data;
    rescan_current(app);
}

static void terminal_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    App *app = data;
    if (app->job) return;
    open_terminal_view(app);
}

static void mode_toggled(GtkToggleButton *btn, gpointer data) {
    App *app = data;
    bool apparent = gtk_toggle_button_get_active(btn);
    app->use_disk = !apparent;
    gtk_button_set_label(GTK_BUTTON(btn),
                         app->use_disk ? "Allocated" : "Apparent");
    invalidate_layout(app);
    app->hover_top = -1;
    refresh_view(app);
}

static gboolean key_cb(GtkWidget *widget, GdkEventKey *ev, gpointer data) {
    App *app = data;
    (void)widget;
    if (ev->state & GDK_CONTROL_MASK) {
        if (ev->keyval == GDK_KEY_q || ev->keyval == GDK_KEY_Q) {
            gtk_widget_destroy(app->window);
            return TRUE;
        }
        if (ev->keyval == GDK_KEY_t || ev->keyval == GDK_KEY_T) {
            if (!app->job && !app->on_home) open_terminal_view(app);
            return TRUE;
        }
        if (ev->keyval == GDK_KEY_h || ev->keyval == GDK_KEY_H) {
            if (!app->on_home) show_home(app);
            return TRUE;
        }
        return FALSE;
    }
    if (app->on_home) {
        if (ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter) {
            home_start_analyze(app);
            return TRUE;
        }
        return FALSE;
    }
    if (ev->state & GDK_MOD1_MASK) {
        if (ev->keyval == GDK_KEY_Left) {
            if (!app->job) go_back(app);
            return TRUE;
        }
        return FALSE;
    }
    switch (ev->keyval) {
    case GDK_KEY_Escape:
    case GDK_KEY_BackSpace:
        if (!app->job) go_up(app);
        return TRUE;
    case GDK_KEY_Home:
        if (!app->job && app->tree && app->current != app->tree) {
            history_push(app, app->current);
            set_view(app, app->tree);
        }
        return TRUE;
    case GDK_KEY_h:
    case GDK_KEY_H:
        show_home(app);
        return TRUE;
    case GDK_KEY_F5:
    case GDK_KEY_r:
        rescan_current(app);
        return TRUE;
    case GDK_KEY_F9:
        set_panel_visible(app, !app->show_panel, true);
        return TRUE;
    case GDK_KEY_q:
        gtk_widget_destroy(app->window);
        return TRUE;
    default:
        return FALSE;
    }
}

/* ---------- shutdown and startup ---------- */

static void icon_cache_free(gpointer value) {
    if (value && value != GINT_TO_POINTER(1)) g_object_unref(value);
}

static void on_destroy(GtkWidget *widget, gpointer data) {
    (void)widget;
    App *app = data;
    app->destroyed = true;
    if (app->job) {
        disk_progress_cancel(&app->job->prog);
        app->job = NULL;
    }
    if (app->tick_id) {
        g_source_remove(app->tick_id);
        app->tick_id = 0;
    }
    if (app->hover_id) {
        g_source_remove(app->hover_id);
        app->hover_id = 0;
    }
    if (app->tm_cache) {
        cairo_surface_destroy(app->tm_cache);
        app->tm_cache = NULL;
    }
    app->tm_cache_valid = false;
    invalidate_layout(app);
    disk_node_free(app->tree);
    app->tree = NULL;
    free_paths(app->roots, app->nroots);
    app->roots = NULL;
    app->nroots = 0;
    for (int i = 0; i < app->n_home_targets; i++) {
        g_free(app->home_targets[i].label);
        g_free(app->home_targets[i].path);
        app->home_targets[i].label = NULL;
        app->home_targets[i].path = NULL;
        app->home_targets[i].check = NULL;
    }
    app->n_home_targets = 0;
    free(app->history);
    app->history = NULL;
    free(app->crumb_nodes);
    app->crumb_nodes = NULL;
    free(app->hover_path);
    app->hover_path = NULL;
    if (app->icon_cache) {
        g_hash_table_destroy(app->icon_cache);
        app->icon_cache = NULL;
    }
    if (app->hand_cursor) {
        g_object_unref(app->hand_cursor);
        app->hand_cursor = NULL;
    }
    if (app->arrow_cursor) {
        g_object_unref(app->arrow_cursor);
        app->arrow_cursor = NULL;
    }
    disk_status_remove();
    gtk_main_quit();
}

int disk_ui_run(const char *path) {
    if (path && !path[0]) path = NULL;
    if (!gtk_init_check(NULL, NULL)) {
        fprintf(stderr, "atlas-disk: could not open display\n");
        return 1;
    }
    App *app = &g_app;
    memset(app, 0, sizeof *app);
    app->use_disk = true;
    app->hover_top = -1;
    app->show_panel = true;
    app->theme_idx = 0;
    if (path) g_strlcpy(app->root_path, path, sizeof app->root_path);
    load_config(app);
    app->theme = theme_at(app->theme_idx);
    app->icon_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                            icon_cache_free);

    app->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    {
        GdkScreen *scr = gtk_widget_get_screen(app->window);
        GdkVisual *rgba = scr ? gdk_screen_get_rgba_visual(scr) : NULL;
        const char *force = getenv("ATLAS_DISK_GLASS");
        bool force_glass = force && force[0] == '1';
        bool composited = scr && rgba && gdk_screen_is_composited(scr);
        app->glass = (composited != 0) || force_glass;
        if (app->glass && rgba) {
            gtk_widget_set_visual(app->window, rgba);
            gtk_widget_set_app_paintable(app->window, TRUE);
        }
    }
    g_signal_connect(app->window, "size-allocate",
                     G_CALLBACK(on_window_size_allocate), app);
    gtk_window_set_default_size(GTK_WINDOW(app->window), 1200, 780);
    gtk_window_set_title(GTK_WINDOW(app->window), "Quasar");
    gtk_window_set_icon_name(GTK_WINDOW(app->window), "atlas-disk");
    add_class(app->window, "disk-window");
    g_signal_connect(app->window, "destroy", G_CALLBACK(on_destroy), app);
    g_signal_connect(app->window, "key-press-event", G_CALLBACK(key_cb), app);

    GtkWidget *header = gtk_header_bar_new();
    gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(header), TRUE);
    add_class(header, "disk-header");
    app->header = header;

    app->home_btn = gtk_button_new_from_icon_name("go-home-symbolic",
                                                  GTK_ICON_SIZE_BUTTON);
    add_class(app->home_btn, "disk-icon");
    gtk_widget_set_valign(app->home_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(app->home_btn,
                                "Choose locations to scan (H)");
    g_signal_connect(app->home_btn, "clicked", G_CALLBACK(home_clicked), app);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), app->home_btn);

    app->back_btn = gtk_button_new_from_icon_name("go-previous-symbolic",
                                                  GTK_ICON_SIZE_BUTTON);
    add_class(app->back_btn, "disk-icon");
    gtk_widget_set_valign(app->back_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(app->back_btn, "Previous view (Alt+Left)");
    g_signal_connect(app->back_btn, "clicked", G_CALLBACK(back_clicked), app);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), app->back_btn);

    app->up_btn = gtk_button_new_from_icon_name("go-up-symbolic",
                                                GTK_ICON_SIZE_BUTTON);
    add_class(app->up_btn, "disk-icon");
    gtk_widget_set_valign(app->up_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(app->up_btn, "Parent folder (Backspace)");
    g_signal_connect(app->up_btn, "clicked", G_CALLBACK(up_clicked), app);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), app->up_btn);

    GtkWidget *brand = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 9);
    gtk_widget_set_valign(brand, GTK_ALIGN_CENTER);
    app->logo = gtk_drawing_area_new();
    gtk_widget_set_size_request(app->logo, 26, 26);
    gtk_widget_set_valign(app->logo, GTK_ALIGN_CENTER);
    g_signal_connect(app->logo, "draw", G_CALLBACK(draw_logo_cb), app);
    gtk_box_pack_start(GTK_BOX(brand), app->logo, FALSE, FALSE, 0);
    GtkWidget *btext = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_valign(btext, GTK_ALIGN_CENTER);
    GtkWidget *blabel = gtk_label_new("Quasar");
    gtk_label_set_xalign(GTK_LABEL(blabel), 0.0f);
    add_class(blabel, "disk-brand");
    app->title = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(app->title), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(app->title), 32);
    gtk_label_set_xalign(GTK_LABEL(app->title), 0.0f);
    add_class(app->title, "disk-brand-sub");
    gtk_box_pack_start(GTK_BOX(btext), blabel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(btext), app->title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(brand), btext, FALSE, FALSE, 0);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), brand);

    app->page_pill = gtk_label_new("TREEMAP");
    add_class(app->page_pill, "disk-page-pill");
    gtk_widget_set_valign(app->page_pill, GTK_ALIGN_CENTER);
    gtk_header_bar_set_custom_title(GTK_HEADER_BAR(header), app->page_pill);

    app->prefs_btn = gtk_button_new_from_icon_name(
        "preferences-system-symbolic", GTK_ICON_SIZE_BUTTON);
    add_class(app->prefs_btn, "disk-icon");
    gtk_widget_set_valign(app->prefs_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(app->prefs_btn,
                                "Appearance and panel settings");
    g_signal_connect(app->prefs_btn, "clicked", G_CALLBACK(prefs_clicked),
                     app);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header), app->prefs_btn);

    app->term_btn = gtk_button_new_from_icon_name("utilities-terminal-symbolic",
                                                  GTK_ICON_SIZE_BUTTON);
    add_class(app->term_btn, "disk-icon");
    gtk_widget_set_valign(app->term_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(
        app->term_btn, "Open this folder in ATLAS Terminal (Ctrl+T)");
    g_signal_connect(app->term_btn, "clicked", G_CALLBACK(terminal_clicked),
                     app);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header), app->term_btn);

    app->rescan_btn = gtk_button_new_from_icon_name("view-refresh-symbolic",
                                                    GTK_ICON_SIZE_BUTTON);
    add_class(app->rescan_btn, "disk-icon");
    gtk_widget_set_valign(app->rescan_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(app->rescan_btn, "Rescan (F5)");
    g_signal_connect(app->rescan_btn, "clicked", G_CALLBACK(rescan_clicked),
                     app);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header), app->rescan_btn);

    app->mode_btn = gtk_toggle_button_new_with_label("Allocated");
    add_class(app->mode_btn, "disk-btn");
    gtk_widget_set_valign(app->mode_btn, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(
        app->mode_btn, "Toggle between allocated and apparent size");
    g_signal_connect(app->mode_btn, "toggled", G_CALLBACK(mode_toggled), app);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header), app->mode_btn);

    gtk_window_set_titlebar(GTK_WINDOW(app->window), header);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    app->result_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    add_class(app->result_page, "disk-result");
    GtkWidget *topwrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    add_class(topwrap, "disk-hud");
    app->hud = topwrap;

    app->crumb_scroll = gtk_scrolled_window_new(NULL, NULL);
    add_class(app->crumb_scroll, "disk-crumbs-scroll");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(app->crumb_scroll),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(app->crumb_scroll),
                                        GTK_SHADOW_NONE);
    gtk_scrolled_window_set_overlay_scrolling(
        GTK_SCROLLED_WINDOW(app->crumb_scroll), TRUE);
    gtk_widget_set_size_request(app->crumb_scroll, -1, 38);
    gtk_widget_set_margin_start(app->crumb_scroll, 8);
    gtk_widget_set_margin_end(app->crumb_scroll, 8);
    gtk_widget_set_margin_top(app->crumb_scroll, 6);
    app->crumb_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    add_class(app->crumb_box, "disk-crumbs");
    gtk_container_add(GTK_CONTAINER(app->crumb_scroll), app->crumb_box);
    gtk_box_pack_start(GTK_BOX(topwrap), app->crumb_scroll, FALSE, FALSE, 0);

    GtkWidget *hud = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_margin_start(hud, 10);
    gtk_widget_set_margin_end(hud, 10);
    gtk_widget_set_margin_top(hud, 2);
    gtk_widget_set_margin_bottom(hud, 9);
    static const char *caps[TILE_COUNT] = {"ON DISK", "APPARENT", "FILES",
                                           "FOLDERS", "ERRORS", "SCAN TIME"};
    for (int i = 0; i < TILE_COUNT; i++) {
        GtkWidget *tile = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        add_class(tile, "disk-tile");
        gtk_widget_set_hexpand(tile, TRUE);
        GtkWidget *cap = gtk_label_new(caps[i]);
        gtk_label_set_xalign(GTK_LABEL(cap), 0.0f);
        add_class(cap, "disk-tile-cap");
        GtkWidget *val = gtk_label_new("—");
        gtk_label_set_xalign(GTK_LABEL(val), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(val), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(val), 12);
        add_class(val, "disk-tile-val");
        app->tile_val[i] = val;
        gtk_box_pack_start(GTK_BOX(tile), cap, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(tile), val, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(hud), tile, TRUE, TRUE, 0);
    }
    app->volume_area = gtk_drawing_area_new();
    gtk_widget_set_size_request(app->volume_area, 310, 58);
    gtk_widget_set_valign(app->volume_area, GTK_ALIGN_CENTER);
    g_signal_connect(app->volume_area, "draw", G_CALLBACK(draw_volume_cb),
                     app);
    gtk_box_pack_end(GTK_BOX(hud), app->volume_area, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(topwrap), hud, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(app->result_page), topwrap, FALSE, FALSE, 0);

    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    add_class(body, "disk-body");
    app->body = body;
    gtk_widget_set_vexpand(body, TRUE);

    app->area = gtk_drawing_area_new();
    gtk_widget_set_size_request(app->area, 320, 240);
    gtk_widget_set_hexpand(app->area, TRUE);
    gtk_widget_set_vexpand(app->area, TRUE);
    gtk_widget_add_events(app->area, GDK_POINTER_MOTION_MASK |
                                         GDK_BUTTON_PRESS_MASK |
                                         GDK_LEAVE_NOTIFY_MASK);
    g_signal_connect(app->area, "draw", G_CALLBACK(draw_cb), app);
    g_signal_connect(app->area, "motion-notify-event", G_CALLBACK(motion_cb),
                     app);
    g_signal_connect(app->area, "leave-notify-event", G_CALLBACK(leave_cb),
                     app);
    g_signal_connect(app->area, "button-press-event", G_CALLBACK(press_cb),
                     app);
    gtk_box_pack_start(GTK_BOX(body), app->area, TRUE, TRUE, 0);

    app->top_area = gtk_drawing_area_new();
    gtk_widget_set_size_request(app->top_area, 310, 240);
    gtk_widget_set_valign(app->top_area, GTK_ALIGN_FILL);
    gtk_widget_add_events(app->top_area, GDK_POINTER_MOTION_MASK |
                                             GDK_BUTTON_PRESS_MASK |
                                             GDK_LEAVE_NOTIFY_MASK);
    g_signal_connect(app->top_area, "draw", G_CALLBACK(draw_top_cb), app);
    g_signal_connect(app->top_area, "motion-notify-event",
                     G_CALLBACK(top_motion_cb), app);
    g_signal_connect(app->top_area, "leave-notify-event",
                     G_CALLBACK(top_leave_cb), app);
    g_signal_connect(app->top_area, "button-press-event",
                     G_CALLBACK(top_press_cb), app);
    gtk_box_pack_start(GTK_BOX(body), app->top_area, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(app->result_page), body, TRUE, TRUE, 0);

    app->content = gtk_stack_new();
    g_signal_connect(app->content, "notify::visible-child",
                     G_CALLBACK(on_visible_child_notify), app);
    gtk_stack_set_transition_type(GTK_STACK(app->content),
                                  GTK_STACK_TRANSITION_TYPE_NONE);
    gtk_stack_set_homogeneous(GTK_STACK(app->content), FALSE);
    gtk_widget_set_vexpand(app->content, TRUE);
    gtk_widget_set_hexpand(app->content, TRUE);
    app->home_page = build_home_page(app);
    gtk_stack_add_named(GTK_STACK(app->content), app->result_page, "result");
    gtk_stack_add_named(GTK_STACK(app->content), app->home_page, "home");
    gtk_box_pack_start(GTK_BOX(vbox), app->content, TRUE, TRUE, 0);

    GtkWidget *bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    add_class(bottom, "disk-statusbar");
    app->status = gtk_label_new("Ready");
    gtk_label_set_ellipsize(GTK_LABEL(app->status), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_xalign(GTK_LABEL(app->status), 0.0f);
    gtk_widget_set_hexpand(app->status, TRUE);
    add_class(app->status, "disk-status");
    gtk_box_pack_start(GTK_BOX(bottom), app->status, TRUE, TRUE, 0);
    app->spinner_bar = gtk_progress_bar_new();
    gtk_widget_set_size_request(app->spinner_bar, 110, -1);
    gtk_widget_set_valign(app->spinner_bar, GTK_ALIGN_CENTER);
    gtk_widget_set_no_show_all(app->spinner_bar, TRUE);
    gtk_box_pack_end(GTK_BOX(bottom), app->spinner_bar, FALSE, FALSE, 0);
    GtkWidget *hint =
        gtk_label_new("F9 panel · F5 rescan · H home · Ctrl+T terminal");
    add_class(hint, "disk-hint");
    app->hint = hint;
    gtk_box_pack_end(GTK_BOX(bottom), hint, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), bottom, FALSE, FALSE, 0);

    gtk_container_add(GTK_CONTAINER(app->window), vbox);

    app->popover = build_prefs_popover(app);
    apply_theme_css(app);
    refresh_view(app);
    gtk_widget_show_all(app->window);
    set_panel_visible(app, app->show_panel, false);
    gtk_widget_set_visible(app->spinner_bar, FALSE);
    gtk_widget_set_sensitive(app->back_btn, FALSE);
    gtk_widget_set_sensitive(app->up_btn, FALSE);
    if (path) {
        start_scan(app, path);
        gtk_widget_grab_focus(app->area);
    } else {
        show_home(app);
    }
    gtk_main();
    return 0;
}
