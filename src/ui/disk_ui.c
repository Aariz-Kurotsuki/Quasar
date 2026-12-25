#include "ui/disk_ui.h"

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

typedef struct {
    DiskProgress prog;
    DiskNode *tree;
    char root[1024];
    char err[512];
    unsigned long long elapsed_ms;
} ScanJob;

typedef struct {
    GtkWidget *window;
    GtkWidget *area;
    GtkWidget *title;
    GtkWidget *status;
    GtkWidget *spinner_bar;
    GtkWidget *back_btn;
    GtkWidget *up_btn;
    GtkWidget *mode_btn;
    GtkWidget *term_btn;

    char root_path[1024];
    DiskNode *tree;
    const DiskNode *current;
    const DiskNode **history;
    size_t nhistory;
    size_t cap_history;

    DiskLayout layout;
    bool layout_valid;
    int layout_w;
    int layout_h;
    bool use_disk;
    const DiskNode *hover;
    unsigned long long elapsed_ms;

    ScanJob *job;
    guint tick_id;
    gint64 scan_started;
    gint64 last_status_write;
    bool destroyed;
} App;

static App g_app;

static void show_error(App *app, const char *msg);

static unsigned long long now_ms(void) {
    return (unsigned long long)(g_get_monotonic_time() / 1000);
}

/* ---------- status ---------- */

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

/* ---------- layout helpers ---------- */

static void invalidate_layout(App *app) {
    disk_layout_free(&app->layout);
    app->layout_valid = false;
}

static bool ensure_layout(App *app, int w, int h) {
    if (w <= 0 || h <= 0) return false;
    if (app->layout_valid && app->layout_w == w && app->layout_h == h)
        return true;
    invalidate_layout(app);
    if (!app->current) return false;
    if (!disk_treemap_layout_ex(app->current, (double)w, (double)h,
                                app->use_disk, &app->layout)) {
        app->layout_valid = false;
        return false;
    }
    app->layout_valid = true;
    app->layout_w = w;
    app->layout_h = h;
    return true;
}

static void update_title(App *app) {
    char *name = app->current && app->current->name
                     ? g_strdup(app->current->name)
                     : g_strdup(app->root_path);
    char *title = g_strdup_printf("ATLAS Disk — %s", name);
    gtk_window_set_title(GTK_WINDOW(app->window), title);
    gtk_label_set_text(GTK_LABEL(app->title), name);
    g_free(title);
    g_free(name);
    gtk_widget_set_sensitive(app->back_btn, app->nhistory > 0);
    gtk_widget_set_sensitive(app->up_btn,
                             app->current && app->current->parent != NULL);
}

static void update_status_label(App *app) {
    if (app->job) return; /* tick updates while scanning */
    if (app->hover) {
        const DiskNode *n = app->hover;
        char disk[32], size[32], files[48], dirs[48], pct[32];
        disk_format_bytes(n->disk, disk, sizeof disk);
        disk_format_bytes(n->size, size, sizeof size);
        disk_format_number(n->files, files, sizeof files);
        disk_format_number(n->dirs, dirs, sizeof dirs);
        unsigned long long base = 0;
        if (app->current)
            base = app->use_disk ? app->current->disk : app->current->size;
        double p = base > 0 ? 100.0 * (double)(app->use_disk ? n->disk : n->size) /
                                  (double)base
                            : 0.0;
        g_snprintf(pct, sizeof pct, "%.1f%%", p);
        char *path = disk_node_path(n);
        char *line = g_strdup_printf(
            "%s — %s on disk (%s apparent) · %s files · %s dirs · %s of view",
            path ? path : "?", disk, size, files, dirs, pct);
        gtk_label_set_text(GTK_LABEL(app->status), line);
        g_free(line);
        g_free(path);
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
            "%s files · %s dirs · %s on disk (%s apparent) · %s errors — "
            "click a folder to zoom, Backspace to go up",
            files, dirs, disk, size, errors);
        gtk_label_set_text(GTK_LABEL(app->status), line);
        g_free(line);
        return;
    }
    gtk_label_set_text(GTK_LABEL(app->status), "No data");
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

static void set_view(App *app, const DiskNode *node) {
    app->current = node;
    app->hover = NULL;
    invalidate_layout(app);
    update_title(app);
    update_status_label(app);
    gtk_widget_queue_draw(app->area);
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

/* ---------- scan lifecycle ---------- */

static gboolean tick_cb(gpointer data);

static void reset_view_tree(App *app, DiskNode *tree) {
    disk_node_free(app->tree);
    app->tree = tree;
    app->current = tree;
    app->nhistory = 0;
    app->hover = NULL;
    app->use_disk = tree && tree->disk > 0;
    if (app->mode_btn)
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(app->mode_btn),
                                     !app->use_disk);
    invalidate_layout(app);
    update_title(app);
    update_status_label(app);
    gtk_widget_queue_draw(app->area);
}

static gboolean scan_done_idle(gpointer data) {
    ScanJob *job = data;
    App *app = &g_app;
    if (app->destroyed || app->job != job) {
        disk_node_free(job->tree);
        disk_progress_destroy(&job->prog);
        free(job);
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
        free(job);
        return G_SOURCE_REMOVE;
    }
    app->elapsed_ms = job->elapsed_ms;
    reset_view_tree(app, job->tree);
    job->tree = NULL;
    write_status(app, "idle", app->tree->files, app->tree->dirs,
                 app->tree->disk, app->tree->size, app->tree->errors,
                 app->elapsed_ms);
    app->last_status_write = g_get_monotonic_time();
    disk_progress_destroy(&job->prog);
    free(job);
    return G_SOURCE_REMOVE;
}

static void *scan_thread(void *arg) {
    ScanJob *job = arg;
    unsigned long long start = now_ms();
    job->tree = disk_scan(job->root, &job->prog, job->err,
                          sizeof job->err);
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
    gtk_progress_bar_pulse(GTK_PROGRESS_BAR(app->spinner_bar));
    gint64 now = g_get_monotonic_time();
    if (now - app->last_status_write >= 250000) {
        app->last_status_write = now;
        write_status(app, "scanning", snap.files, snap.dirs, snap.disk,
                     snap.size, snap.errors,
                     (unsigned long long)((now - app->scan_started) / 1000));
    }
    return G_SOURCE_CONTINUE;
}

static void start_scan(App *app, const char *path) {
    if (app->job) {
        disk_progress_cancel(&app->job->prog);
        app->job = NULL; /* old job frees itself in scan_done_idle */
    }
    if (app->tick_id) {
        g_source_remove(app->tick_id);
        app->tick_id = 0;
    }
    g_strlcpy(app->root_path, path, sizeof app->root_path);
    ScanJob *job = calloc(1, sizeof *job);
    if (!job) return;
    g_strlcpy(job->root, path, sizeof job->root);
    disk_progress_init(&job->prog);
    app->job = job;
    app->scan_started = g_get_monotonic_time();
    app->last_status_write = 0;
    app->hover = NULL;
    gtk_widget_set_visible(app->spinner_bar, TRUE);
    gtk_label_set_text(GTK_LABEL(app->status), "Scanning…");
    gtk_widget_set_sensitive(app->back_btn, FALSE);
    gtk_widget_set_sensitive(app->up_btn, FALSE);

    pthread_t th;
    if (pthread_create(&th, NULL, scan_thread, job) != 0) {
        app->job = NULL;
        disk_progress_destroy(&job->prog);
        free(job);
        gtk_label_set_text(GTK_LABEL(app->status),
                           "Could not start scan thread");
        gtk_widget_set_visible(app->spinner_bar, FALSE);
        return;
    }
    pthread_detach(th);
    app->tick_id = g_timeout_add(100, tick_cb, NULL);
    tick_cb(NULL);
}

/* ---------- rendering ---------- */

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

static unsigned int name_hash(const char *s) {
    unsigned int h = 2166136261u;
    if (!s) return h;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

static void node_color(const DiskNode *n, int depth, double *r, double *g,
                       double *b) {
    if (n->kind == DISK_NODE_OTHER) {
        *r = 0.40;
        *g = 0.42;
        *b = 0.47;
        return;
    }
    double hue = (double)(name_hash(n->name) % 360u) + depth * 17.0;
    double sat = n->kind == DISK_NODE_DIR ? 0.54 : 0.40;
    double light = n->kind == DISK_NODE_DIR ? 0.67 : 0.78;
    int d = depth > 1 ? depth - 1 : 0;
    if (d > 4) d = 4;
    light -= d * 0.025;
    hsl_to_rgb(hue, sat, light, r, g, b);
}

static void draw_label(cairo_t *cr, double x, double y, double w, double h,
                       const char *name, const DiskNode *n) {
    if (!name || !name[0] || w < 30 || h < 18) return;
    cairo_save(cr);
    cairo_rectangle(cr, x + 1, y + 1, w - 2, h - 2);
    cairo_clip(cr);
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_from_string("Sans 9");
    pango_layout_set_font_description(layout, fd);
    pango_font_description_free(fd);
    int tw = (int)((w - 8) * PANGO_SCALE);
    if (tw < 1) tw = 1;
    pango_layout_set_width(layout, tw);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    pango_layout_set_text(layout, name, -1);
    cairo_set_source_rgb(cr, 0.07, 0.08, 0.11);
    cairo_move_to(cr, x + 4, y + 3);
    pango_cairo_show_layout(cr, layout);
    if (h >= 40 && n) {
        char sz[32], detail[80];
        disk_format_bytes(n->disk, sz, sizeof sz);
        if (n->kind == DISK_NODE_OTHER)
            g_snprintf(detail, sizeof detail, "%s · %llu files", sz,
                       n->files);
        else
            g_snprintf(detail, sizeof detail, "%s", sz);
        pango_layout_set_text(layout, detail, -1);
        cairo_set_source_rgb(cr, 0.14, 0.15, 0.19);
        cairo_move_to(cr, x + 4, y + 3 + 14);
        pango_cairo_show_layout(cr, layout);
    }
    g_object_unref(layout);
    cairo_restore(cr);
}

static gboolean draw_cb(GtkWidget *widget, cairo_t *cr, gpointer data) {
    App *app = data;
    (void)widget;
    int w = gtk_widget_get_allocated_width(app->area);
    int h = gtk_widget_get_allocated_height(app->area);
    /* Dark background. */
    cairo_set_source_rgb(cr, 0.078, 0.086, 0.114);
    cairo_paint(cr);
    if (!ensure_layout(app, w, h)) return FALSE;

    cairo_set_line_width(cr, 1.0);
    for (size_t i = 1; i < app->layout.count; i++) {
        const DiskRect *r = &app->layout.items[i];
        double cr_ = 0, cg = 0, cb = 0;
        node_color(r->node, r->depth, &cr_, &cg, &cb);
        cairo_set_source_rgb(cr, cr_, cg, cb);
        cairo_rectangle(cr, r->x + 0.5, r->y + 0.5, r->w - 1.0, r->h - 1.0);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 0.078, 0.086, 0.114, 0.85);
        cairo_set_line_width(cr, 1.0);
        cairo_rectangle(cr, r->x + 0.5, r->y + 0.5, r->w - 1.0, r->h - 1.0);
        cairo_stroke(cr);
        const char *label = r->node->name;
        char *other_label = NULL;
        if (r->node->kind == DISK_NODE_OTHER) {
            other_label = g_strdup_printf("other files (%llu)", r->node->files);
            label = other_label;
        }
        draw_label(cr, r->x, r->y, r->w, r->h, label ? label : "", r->node);
        g_free(other_label);
        if (r->node == app->hover) {
            cairo_set_source_rgb(cr, 1, 1, 1);
            cairo_set_line_width(cr, 2.0);
            cairo_rectangle(cr, r->x + 1, r->y + 1, r->w - 2, r->h - 2);
            cairo_stroke(cr);
            cairo_set_line_width(cr, 1.0);
        }
    }
    return FALSE;
}

static const DiskRect *hit_at(App *app, double x, double y) {
    int w = gtk_widget_get_allocated_width(app->area);
    int h = gtk_widget_get_allocated_height(app->area);
    if (!ensure_layout(app, w, h)) return NULL;
    const DiskRect *r = disk_layout_hit(&app->layout, x, y);
    if (r && r->depth < 1) return NULL;
    return r;
}

static void update_hover(App *app, double x, double y) {
    const DiskRect *r = hit_at(app, x, y);
    const DiskNode *node = r ? r->node : NULL;
    if (node != app->hover) {
        app->hover = node;
        update_status_label(app);
        gtk_widget_queue_draw(app->area);
    }
}

static gboolean motion_cb(GtkWidget *widget, GdkEventMotion *ev, gpointer data) {
    App *app = data;
    (void)widget;
    if (app->job) return FALSE;
    update_hover(app, ev->x, ev->y);
    return FALSE;
}

static gboolean leave_cb(GtkWidget *widget, GdkEventCrossing *ev, gpointer data) {
    App *app = data;
    (void)widget;
    (void)ev;
    if (app->hover) {
        app->hover = NULL;
        update_status_label(app);
        gtk_widget_queue_draw(app->area);
    }
    return FALSE;
}

static gboolean press_cb(GtkWidget *widget, GdkEventButton *ev, gpointer data) {
    App *app = data;
    (void)widget;
    if (app->job || ev->type != GDK_BUTTON_PRESS) return FALSE;
    if (ev->button == 8) { /* back */
        go_back(app);
        return TRUE;
    }
    const DiskRect *r = hit_at(app, ev->x, ev->y);
    if (!r || !r->node) return FALSE;
    if (ev->button == 1) {
        const DiskNode *target = r->node;
        if (target->kind != DISK_NODE_DIR) target = target->parent;
        if (target && target->nchildren > 0 && target != app->current)
            zoom_to(app, target);
        return TRUE;
    }
    return FALSE;
}

static void show_error(App *app, const char *msg) {
    GtkWidget *dlg = gtk_message_dialog_new(
        GTK_WINDOW(app->window), GTK_DIALOG_DESTROY_WITH_PARENT,
        GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", msg);
    gtk_window_set_title(GTK_WINDOW(dlg), "ATLAS Disk");
    g_signal_connect(dlg, "response", G_CALLBACK(gtk_widget_destroy), NULL);
    gtk_widget_show_all(dlg);
}

static void open_terminal_view(App *app) {
    if (!app->current) return;
    if (app->current->kind != DISK_NODE_DIR) {
        show_error(app, "Select a folder to open in ATLAS Terminal.");
        return;
    }
    char *path = disk_node_path(app->current);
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
                   "Install ATLAS Terminal to open folders from ATLAS Disk.");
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

static gboolean key_cb(GtkWidget *widget, GdkEventKey *ev, gpointer data) {
    App *app = data;
    (void)widget;
    if (ev->state & GDK_CONTROL_MASK) {
        if (ev->keyval == GDK_KEY_q || ev->keyval == GDK_KEY_Q) {
            gtk_widget_destroy(app->window);
            return TRUE;
        }
        if (ev->keyval == GDK_KEY_t || ev->keyval == GDK_KEY_T) {
            if (!app->job) open_terminal_view(app);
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
    case GDK_KEY_F5:
    case GDK_KEY_r:
        start_scan(app, app->root_path);
        return TRUE;
    case GDK_KEY_q:
        gtk_widget_destroy(app->window);
        return TRUE;
    default:
        return FALSE;
    }
}

/* ---------- header bar ---------- */

static void back_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    go_back(data);
}

static void up_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    go_up(data);
}

static void rescan_clicked(GtkButton *btn, gpointer data) {
    (void)btn;
    App *app = data;
    start_scan(app, app->root_path);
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
    update_status_label(app);
    gtk_widget_queue_draw(app->area);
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
    invalidate_layout(app);
    disk_node_free(app->tree);
    app->tree = NULL;
    free(app->history);
    app->history = NULL;
    disk_status_remove();
    gtk_main_quit();
}

int disk_ui_run(const char *path) {
    if (!path || !path[0]) path = ".";
    if (!gtk_init_check(NULL, NULL)) {
        fprintf(stderr, "atlas-disk: could not open display\n");
        return 1;
    }
    App *app = &g_app;
    memset(app, 0, sizeof *app);
    app->use_disk = true;
    g_strlcpy(app->root_path, path, sizeof app->root_path);

    app->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(GTK_WINDOW(app->window), 980, 700);
    gtk_window_set_title(GTK_WINDOW(app->window), "ATLAS Disk");
    gtk_window_set_icon_name(GTK_WINDOW(app->window), "atlas-disk");
    g_signal_connect(app->window, "destroy", G_CALLBACK(on_destroy), app);
    g_signal_connect(app->window, "key-press-event", G_CALLBACK(key_cb), app);

    GtkWidget *header = gtk_header_bar_new();
    gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(header), TRUE);
    gtk_header_bar_set_title(GTK_HEADER_BAR(header), "ATLAS Disk");
    gtk_header_bar_set_subtitle(GTK_HEADER_BAR(header), path);
    app->title = gtk_label_new(path);
    gtk_label_set_ellipsize(GTK_LABEL(app->title), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(app->title), 40);
    gtk_header_bar_set_custom_title(GTK_HEADER_BAR(header), app->title);

    app->back_btn = gtk_button_new_with_label("Back");
    gtk_widget_set_tooltip_text(app->back_btn, "Previous view (Alt+Left)");
    g_signal_connect(app->back_btn, "clicked", G_CALLBACK(back_clicked), app);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), app->back_btn);

    app->up_btn = gtk_button_new_with_label("Up");
    gtk_widget_set_tooltip_text(app->up_btn, "Parent folder (Backspace)");
    g_signal_connect(app->up_btn, "clicked", G_CALLBACK(up_clicked), app);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), app->up_btn);

    app->mode_btn = gtk_toggle_button_new_with_label("Allocated");
    gtk_widget_set_tooltip_text(app->mode_btn,
                                "Toggle between allocated and apparent size");
    g_signal_connect(app->mode_btn, "toggled", G_CALLBACK(mode_toggled), app);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header), app->mode_btn);

    GtkWidget *rescan_btn = gtk_button_new_with_label("Rescan");
    gtk_widget_set_tooltip_text(rescan_btn, "Scan again (F5)");
    g_signal_connect(rescan_btn, "clicked", G_CALLBACK(rescan_clicked), app);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header), rescan_btn);

    app->term_btn = gtk_button_new_with_label("Terminal");
    gtk_widget_set_tooltip_text(app->term_btn,
                                "Open this folder in ATLAS Terminal (Ctrl+T)");
    g_signal_connect(app->term_btn, "clicked", G_CALLBACK(terminal_clicked),
                     app);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(header), app->term_btn);
    gtk_window_set_titlebar(GTK_WINDOW(app->window), header);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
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
    gtk_box_pack_start(GTK_BOX(vbox), app->area, TRUE, TRUE, 0);

    GtkWidget *bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_margin_start(bottom, 8);
    gtk_widget_set_margin_end(bottom, 8);
    gtk_widget_set_margin_top(bottom, 5);
    gtk_widget_set_margin_bottom(bottom, 5);
    app->status = gtk_label_new("Ready");
    gtk_label_set_ellipsize(GTK_LABEL(app->status), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_xalign(GTK_LABEL(app->status), 0.0f);
    gtk_widget_set_hexpand(app->status, TRUE);
    gtk_box_pack_start(GTK_BOX(bottom), app->status, TRUE, TRUE, 0);
    app->spinner_bar = gtk_progress_bar_new();
    gtk_widget_set_size_request(app->spinner_bar, 120, -1);
    gtk_widget_set_valign(app->spinner_bar, GTK_ALIGN_CENTER);
    gtk_widget_set_no_show_all(app->spinner_bar, TRUE);
    gtk_box_pack_end(GTK_BOX(bottom), app->spinner_bar, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), bottom, FALSE, FALSE, 0);

    gtk_container_add(GTK_CONTAINER(app->window), vbox);
    update_title(app);
    gtk_widget_show_all(app->window);
    gtk_widget_set_visible(app->spinner_bar, FALSE);
    gtk_widget_set_sensitive(app->back_btn, FALSE);
    gtk_widget_set_sensitive(app->up_btn, FALSE);
    gtk_widget_grab_focus(app->area);

    start_scan(app, path);
    gtk_main();
    return 0;
}
