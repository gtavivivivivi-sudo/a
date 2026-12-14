/*
 * iPad frame for the GTK display: bezel picture around the guest screen and the
 * Home / Power / Volume buttons, which become qemuvm-touch key events.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "ui/gtk-frame.h"
#include "hw/input/touch.h"
#include <math.h>

/* Same numbers as tools/qemu-frame.py (frame pixels of assets/ipad7-frame.png) */
#define FRAME_W 364
#define FRAME_H 528
#define SCREEN_X 15
#define SCREEN_Y 44
#define SCREEN_W 332
#define SCREEN_H 443

typedef struct FrameButton {
    const char *name;
    gboolean circle;        /* circle: cx, cy, r in a, b, c; rect: x, y, w, h in a..d */
    int a, b, c, d;
    int key;
} FrameButton;

static const FrameButton buttons[] = {
    { "home",    TRUE,  181, 511, 14, 0,  TOUCH_KEY_HOME },
    { "power",   FALSE, 300, 0,   50, 14, TOUCH_KEY_POWER },
    { "volup",   FALSE, 348, 36,  16, 28, TOUCH_KEY_VOLUP },
    { "voldown", FALSE, 348, 72,  16, 28, TOUCH_KEY_VOLDOWN },
};

static GdkPixbuf *frame_pb;
static double frame_k = 2.0;
static gboolean show_hitboxes;
static int pressed = -1;

static int frame_hit(double fx, double fy)
{
    for (int i = 0; i < (int)G_N_ELEMENTS(buttons); i++) {
        const FrameButton *b = &buttons[i];
        if (b->circle) {
            double dx = fx - b->a, dy = fy - b->b;
            if (dx * dx + dy * dy <= (double)b->c * b->c) {
                return i;
            }
        } else if (fx >= b->a && fx < b->a + b->c &&
                   fy >= b->b && fy < b->b + b->d) {
            return i;
        }
    }
    return -1;
}

static void frame_button_path(cairo_t *cr, const FrameButton *b)
{
    if (b->circle) {
        cairo_arc(cr, b->a, b->b, b->c, 0, 2 * G_PI);
    } else {
        cairo_rectangle(cr, b->a, b->b, b->c, b->d);
    }
}

static gboolean frame_draw(GtkWidget *w, cairo_t *cr, gpointer opaque)
{
    gdk_cairo_set_source_pixbuf(cr, frame_pb, 0, 0);
    cairo_paint(cr);

    cairo_scale(cr, frame_k, frame_k);
    if (pressed >= 0) {
        frame_button_path(cr, &buttons[pressed]);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.35);
        cairo_fill(cr);
    }
    if (show_hitboxes) {
        cairo_set_line_width(cr, 1.0);
        cairo_set_source_rgb(cr, 0, 1, 0);
        cairo_rectangle(cr, SCREEN_X, SCREEN_Y, SCREEN_W, SCREEN_H);
        cairo_stroke(cr);
        cairo_set_source_rgb(cr, 1, 0, 0);
        for (int i = 0; i < (int)G_N_ELEMENTS(buttons); i++) {
            frame_button_path(cr, &buttons[i]);
            cairo_stroke(cr);
        }
    }
    return FALSE;
}

static gboolean frame_button_event(GtkWidget *w, GdkEventButton *ev,
                                   gpointer opaque)
{
    if (ev->button != 1) {
        return TRUE;
    }
    if (ev->type == GDK_BUTTON_PRESS) {
        int i = frame_hit(ev->x / frame_k, ev->y / frame_k);
        if (i >= 0 && pressed < 0) {
            pressed = i;
            qemuvm_touch_key(buttons[i].key, true);
            gtk_widget_queue_draw(w);
        }
    } else if (ev->type == GDK_BUTTON_RELEASE && pressed >= 0) {
        qemuvm_touch_key(buttons[pressed].key, false);
        pressed = -1;
        gtk_widget_queue_draw(w);
    }
    return TRUE;
}

gboolean gd_frame_init(GtkWidget *vbox, GtkWidget *notebook)
{
    const char *path = g_getenv("QEMUVM_FRAME");
    const char *scale = g_getenv("QEMUVM_FRAME_SCALE");
    GdkPixbuf *src;
    GtkWidget *overlay, *bezel;
    GError *err = NULL;

    if (!path || !*path) {
        return FALSE;
    }
    if (scale) {
        frame_k = CLAMP(g_ascii_strtod(scale, NULL), 0.5, 4.0);
    }
    show_hitboxes = g_getenv("QEMUVM_FRAME_HITBOXES") != NULL;

    src = gdk_pixbuf_new_from_file(path, &err);
    if (!src) {
        g_printerr("gtk-frame: cannot load %s: %s\n", path,
                   err ? err->message : "?");
        g_clear_error(&err);
        return FALSE;
    }
    frame_pb = gdk_pixbuf_scale_simple(src, lround(FRAME_W * frame_k),
                                       lround(FRAME_H * frame_k),
                                       GDK_INTERP_BILINEAR);
    g_object_unref(src);

    bezel = gtk_drawing_area_new();
    gtk_widget_set_size_request(bezel, lround(FRAME_W * frame_k),
                                lround(FRAME_H * frame_k));
    gtk_widget_add_events(bezel, GDK_BUTTON_PRESS_MASK |
                                 GDK_BUTTON_RELEASE_MASK);
    g_signal_connect(bezel, "draw", G_CALLBACK(frame_draw), NULL);
    g_signal_connect(bezel, "button-press-event",
                     G_CALLBACK(frame_button_event), NULL);
    g_signal_connect(bezel, "button-release-event",
                     G_CALLBACK(frame_button_event), NULL);

    overlay = gtk_overlay_new();
    gtk_container_add(GTK_CONTAINER(overlay), bezel);

    /* the guest screen sits in the screen rectangle of the picture */
    gtk_widget_set_halign(notebook, GTK_ALIGN_START);
    gtk_widget_set_valign(notebook, GTK_ALIGN_START);
    gtk_widget_set_margin_start(notebook, lround(SCREEN_X * frame_k));
    gtk_widget_set_margin_top(notebook, lround(SCREEN_Y * frame_k));
    gtk_widget_set_size_request(notebook, lround(SCREEN_W * frame_k),
                                lround(SCREEN_H * frame_k));
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), notebook);

    gtk_widget_set_halign(overlay, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(vbox), overlay, FALSE, FALSE, 0);
    return TRUE;
}
