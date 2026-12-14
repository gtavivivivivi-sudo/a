/*
 * GTK settings window and screen dimming for the virt-power device.
 * Same functions as ui/cocoa-power.m: battery percent, health, design
 * capacity, brightness (dimming overlay), status, charger, realistic mode.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "qom/object.h"

#include <gtk/gtk.h>

#include "gtk-power.h"

/* Darkest overlay, so the screen stays barely visible at 0% */
#define MAX_DIM    0.9
#define NROWS      4
#define MAX_DIMS   8
#define TICK_MS    200

typedef struct {
    const char *prop;
    const char *label;
    int min, max, step;
} PowerRow;

static const PowerRow rows[NROWS] = {
    { "percent",    "Заряд, %",                0, 100,    1 },
    { "health",     "Ёмкость от заводской, %", 1, 100,    1 },
    { "design-mah", "Заводская ёмкость, мА·ч", 1, 100000, 100 },
    { "brightness", "Яркость, %",              0, 100,    1 },
};

static const char *const states[] = {
    "Разряжается", "Заряжается", "Заряжен", "Не заряжается",
};

static Object *power;
static GtkWidget *dims[MAX_DIMS];
static int n_dims;
static double dim_opacity;

static GtkWidget *window;
static GtkWidget *spins[NROWS];
static GtkWidget *status_combo;
static GtkWidget *charger_box;
static GtkWidget *realistic_box;
static GtkWidget *mah_label;
static gboolean syncing;
static guint tick_id;

/* GTK runs in the main thread, which normally holds the BQL; be safe anyway */
static unsigned power_get(const char *prop)
{
    bool locked = bql_locked();
    unsigned value;

    if (!locked) {
        bql_lock();
    }
    value = object_property_get_uint(power, prop, &error_abort);
    if (!locked) {
        bql_unlock();
    }
    return value;
}

static void power_set(const char *prop, unsigned value)
{
    bool locked = bql_locked();
    Error *err = NULL;

    if (!locked) {
        bql_lock();
    }
    if (!object_property_set_uint(power, prop, value, &err)) {
        warn_report_err(err);
    }
    if (!locked) {
        bql_unlock();
    }
}

static bool power_get_bool(const char *prop)
{
    bool locked = bql_locked();
    bool value;

    if (!locked) {
        bql_lock();
    }
    value = object_property_get_bool(power, prop, &error_abort);
    if (!locked) {
        bql_unlock();
    }
    return value;
}

static void power_set_bool(const char *prop, bool value)
{
    bool locked = bql_locked();
    Error *err = NULL;

    if (!locked) {
        bql_lock();
    }
    if (!object_property_set_bool(power, prop, value, &err)) {
        warn_report_err(err);
    }
    if (!locked) {
        bql_unlock();
    }
}

/* Dimming: a transparent widget above the screen that paints black with alpha */
static gboolean dim_draw(GtkWidget *widget, cairo_t *cr, gpointer opaque)
{
    if (dim_opacity <= 0.0) {
        return FALSE;
    }
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_set_source_rgba(cr, 0, 0, 0, dim_opacity);
    cairo_paint(cr);
    return FALSE;
}

static void apply_dim(unsigned brightness)
{
    double opacity;
    int i;

    if (brightness > 100) {
        brightness = 100;
    }
    opacity = (100 - brightness) / 100.0 * MAX_DIM;
    if (opacity == dim_opacity) {
        return;
    }
    dim_opacity = opacity;
    for (i = 0; i < n_dims; i++) {
        gtk_widget_queue_draw(dims[i]);
    }
}

GtkWidget *gd_power_wrap_screen(GtkWidget *screen)
{
    GtkWidget *overlay, *dim;

    if (n_dims >= MAX_DIMS) {
        return screen;
    }
    overlay = gtk_overlay_new();
    gtk_container_add(GTK_CONTAINER(overlay), screen);

    dim = gtk_drawing_area_new();
    /* without its own GdkWindow, else it takes the clicks despite pass-through */
    gtk_widget_set_has_window(dim, FALSE);
    gtk_widget_set_hexpand(dim, TRUE);
    gtk_widget_set_vexpand(dim, TRUE);
    /* Mouse, touch and keyboard go to the screen below */
    gtk_widget_set_can_focus(dim, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), dim);
    gtk_widget_set_has_window(dim, FALSE); /* its own GdkWindow would eat the clicks */
    gtk_overlay_set_overlay_pass_through(GTK_OVERLAY(overlay), dim, TRUE);
    g_signal_connect(dim, "draw", G_CALLBACK(dim_draw), NULL);

    dims[n_dims++] = dim;
    return overlay;
}

static void sync_widgets(void)
{
    unsigned full, now, i;
    char text[96];

    if (!window || !gtk_widget_get_visible(window)) {
        return;
    }
    syncing = TRUE;
    for (i = 0; i < NROWS; i++) {
        /* Do not overwrite a value the user is typing */
        if (!gtk_widget_has_focus(spins[i])) {
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(spins[i]),
                                      power_get(rows[i].prop));
        }
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(status_combo),
                             power_get("status"));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(charger_box),
                                 power_get_bool("charger"));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(realistic_box),
                                 power_get_bool("realistic"));
    syncing = FALSE;

    full = (uint64_t)power_get("design-mah") * power_get("health") / 100;
    now = (uint64_t)full * power_get("percent") / 100;
    snprintf(text, sizeof(text), "Сейчас %u из %u мА·ч", now, full);
    gtk_label_set_text(GTK_LABEL(mah_label), text);
}

/* Polls the device: the guest and QMP can change values at any time */
static gboolean tick(gpointer opaque)
{
    apply_dim(power_get("brightness"));
    sync_widgets();
    return G_SOURCE_CONTINUE;
}

static void value_changed(GtkSpinButton *spin, gpointer opaque)
{
    int i = GPOINTER_TO_INT(opaque);

    if (syncing) {
        return;
    }
    power_set(rows[i].prop, gtk_spin_button_get_value_as_int(spin));
    apply_dim(power_get("brightness"));
    sync_widgets();
}

static void status_changed(GtkComboBox *combo, gpointer opaque)
{
    int active = gtk_combo_box_get_active(combo);

    if (!syncing && active >= 0) {
        power_set("status", active);
    }
}

static void charger_changed(GtkToggleButton *button, gpointer opaque)
{
    if (!syncing) {
        power_set_bool("charger", gtk_toggle_button_get_active(button));
        sync_widgets();
    }
}

static void realistic_changed(GtkToggleButton *button, gpointer opaque)
{
    if (!syncing) {
        power_set_bool("realistic", gtk_toggle_button_get_active(button));
    }
}

static void window_destroyed(GtkWidget *widget, gpointer opaque)
{
    window = NULL;
}

static void open_settings(GtkMenuItem *item, gpointer opaque)
{
    GtkWidget *grid, *label;
    unsigned i;

    if (window) {
        sync_widgets();
        gtk_window_present(GTK_WINDOW(window));
        return;
    }

    window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window), "Настройки устройства");
    gtk_window_set_resizable(GTK_WINDOW(window), FALSE);
    gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER);
    g_signal_connect(window, "destroy", G_CALLBACK(window_destroyed), NULL);

    grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 10);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 16);
    gtk_container_add(GTK_CONTAINER(window), grid);

    for (i = 0; i < NROWS; i++) {
        label = gtk_label_new(rows[i].label);
        gtk_widget_set_halign(label, GTK_ALIGN_START);
        gtk_grid_attach(GTK_GRID(grid), label, 0, i, 1, 1);

        spins[i] = gtk_spin_button_new_with_range(rows[i].min, rows[i].max,
                                                  rows[i].step);
        gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(spins[i]), TRUE);
        gtk_entry_set_alignment(GTK_ENTRY(spins[i]), 1.0);
        g_signal_connect(spins[i], "value-changed",
                         G_CALLBACK(value_changed), GINT_TO_POINTER(i));
        gtk_grid_attach(GTK_GRID(grid), spins[i], 1, i, 1, 1);
    }

    label = gtk_label_new("Статус");
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), label, 0, NROWS, 1, 1);
    status_combo = gtk_combo_box_text_new();
    for (i = 0; i < ARRAY_SIZE(states); i++) {
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(status_combo),
                                       states[i]);
    }
    g_signal_connect(status_combo, "changed",
                     G_CALLBACK(status_changed), NULL);
    gtk_grid_attach(GTK_GRID(grid), status_combo, 1, NROWS, 1, 1);

    charger_box = gtk_check_button_new_with_label("Зарядка подключена");
    g_signal_connect(charger_box, "toggled",
                     G_CALLBACK(charger_changed), NULL);
    gtk_grid_attach(GTK_GRID(grid), charger_box, 0, NROWS + 1, 2, 1);

    realistic_box = gtk_check_button_new_with_label(
        "Реалистичная батарея (заряд меняется сам)");
    g_signal_connect(realistic_box, "toggled",
                     G_CALLBACK(realistic_changed), NULL);
    gtk_grid_attach(GTK_GRID(grid), realistic_box, 0, NROWS + 2, 2, 1);

    mah_label = gtk_label_new("");
    gtk_widget_set_halign(mah_label, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), mah_label, 0, NROWS + 3, 2, 1);

    gtk_widget_show_all(window);
    sync_widgets();
    gtk_window_present(GTK_WINDOW(window));
}

void gd_power_init(GtkWidget *menu_bar)
{
    GtkWidget *menu, *item, *top;

    power = object_resolve_path_type("", "virt-power", NULL);
    if (!power) {
        return; /* machine without the device: no menu, no dimming */
    }

    menu = gtk_menu_new();
    item = gtk_menu_item_new_with_label("Батарея и яркость...");
    g_signal_connect(item, "activate", G_CALLBACK(open_settings), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);

    top = gtk_menu_item_new_with_label("Устройство");
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(top), menu);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu_bar), top);
    gtk_widget_show_all(top);

    apply_dim(power_get("brightness"));
    if (!tick_id) {
        tick_id = g_timeout_add(TICK_MS, tick, NULL);
    }
}
