/*
 * GTK window for the virt-wifi device: create and delete networks, change
 * their security, channel and signal level, switch the radio on and off.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qom/object.h"

#include <gtk/gtk.h>

#include "gtk-wifi.h"

enum { COL_SSID, COL_SEC, COL_CH, COL_RSSI, COL_N };

static const char *const sec_names[] = { "Открытая", "WEP", "WPA2", "WPA3" };

static Object *wifi;
static GtkWidget *window, *view, *radio_check, *ssid_entry, *sec_combo,
                 *ch_spin, *signal_scale, *signal_label;
static GtkListStore *store;
static gboolean updating;

static void push_list(void)
{
    GString *out = g_string_new("");
    GtkTreeIter it;
    gboolean ok = gtk_tree_model_get_iter_first(GTK_TREE_MODEL(store), &it);

    while (ok) {
        char *ssid;
        int sec, ch, rssi;

        gtk_tree_model_get(GTK_TREE_MODEL(store), &it, COL_SSID, &ssid,
                           COL_SEC, &sec, COL_CH, &ch, COL_RSSI, &rssi, -1);
        g_string_append_printf(out, "%s\t%d\t%d\t%d\n", ssid, sec, ch, rssi);
        g_free(ssid);
        ok = gtk_tree_model_iter_next(GTK_TREE_MODEL(store), &it);
    }
    object_property_set_str(wifi, "networks", out->str, NULL);
    g_string_free(out, TRUE);
}

static void pull_list(void)
{
    char *text = object_property_get_str(wifi, "networks", NULL);
    g_auto(GStrv) lines = g_strsplit(text ? text : "", "\n", -1);
    unsigned i;

    g_free(text);
    updating = TRUE;
    gtk_list_store_clear(store);
    for (i = 0; lines[i]; i++) {
        g_auto(GStrv) f = g_strsplit(lines[i], "\t", 4);
        GtkTreeIter it;

        if (g_strv_length(f) != 4) {
            continue;
        }
        gtk_list_store_append(store, &it);
        gtk_list_store_set(store, &it, COL_SSID, f[0], COL_SEC, atoi(f[1]),
                           COL_CH, atoi(f[2]), COL_RSSI, atoi(f[3]), -1);
    }
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(radio_check),
                                 object_property_get_bool(wifi, "radio", NULL));
    updating = FALSE;
}

static gboolean selected(GtkTreeIter *it)
{
    return gtk_tree_selection_get_selected(
        gtk_tree_view_get_selection(GTK_TREE_VIEW(view)), NULL, it);
}

static void sec_cell(GtkTreeViewColumn *col, GtkCellRenderer *r,
                     GtkTreeModel *m, GtkTreeIter *it, gpointer d)
{
    int sec;

    gtk_tree_model_get(m, it, COL_SEC, &sec, -1);
    g_object_set(r, "text", sec_names[sec & 3], NULL);
}

static void rssi_cell(GtkTreeViewColumn *col, GtkCellRenderer *r,
                      GtkTreeModel *m, GtkTreeIter *it, gpointer d)
{
    int rssi;
    char *t;

    gtk_tree_model_get(m, it, COL_RSSI, &rssi, -1);
    t = g_strdup_printf("%d дБм", rssi);
    g_object_set(r, "text", t, NULL);
    g_free(t);
}

static void selection_changed(GtkTreeSelection *sel, gpointer opaque)
{
    GtkTreeIter it;
    int rssi;

    updating = TRUE;
    if (selected(&it)) {
        gtk_tree_model_get(GTK_TREE_MODEL(store), &it, COL_RSSI, &rssi, -1);
        gtk_range_set_value(GTK_RANGE(signal_scale), rssi);
    }
    gtk_widget_set_sensitive(signal_scale, selected(&it));
    updating = FALSE;
}

static void signal_changed(GtkRange *range, gpointer opaque)
{
    GtkTreeIter it;

    if (updating || !selected(&it)) {
        return;
    }
    gtk_list_store_set(store, &it, COL_RSSI, (int)gtk_range_get_value(range),
                       -1);
    push_list();
}

static void add_clicked(GtkButton *b, gpointer opaque)
{
    const char *ssid = gtk_entry_get_text(GTK_ENTRY(ssid_entry));
    GtkTreeIter it;

    if (!*ssid || strlen(ssid) > 32 || strchr(ssid, '\t') ||
        strchr(ssid, '\n')) {
        return;
    }
    gtk_list_store_append(store, &it);
    gtk_list_store_set(store, &it, COL_SSID, ssid,
                       COL_SEC, gtk_combo_box_get_active(GTK_COMBO_BOX(sec_combo)),
                       COL_CH, gtk_spin_button_get_value_as_int(
                                   GTK_SPIN_BUTTON(ch_spin)),
                       COL_RSSI, -50, -1);
    gtk_entry_set_text(GTK_ENTRY(ssid_entry), "");
    gtk_tree_selection_select_iter(
        gtk_tree_view_get_selection(GTK_TREE_VIEW(view)), &it);
    push_list();
}

static void delete_clicked(GtkButton *b, gpointer opaque)
{
    GtkTreeIter it;

    if (selected(&it)) {
        gtk_list_store_remove(store, &it);
        push_list();
    }
}

static void radio_toggled(GtkToggleButton *b, gpointer opaque)
{
    if (!updating) {
        object_property_set_bool(wifi, "radio", gtk_toggle_button_get_active(b),
                                 NULL);
    }
}

static void window_destroyed(GtkWidget *w, gpointer opaque)
{
    window = NULL;
}

static void open_window(GtkMenuItem *item, gpointer opaque)
{
    GtkWidget *grid, *scroll, *btn, *label, *box;
    GtkTreeViewColumn *col;
    GtkCellRenderer *r;
    unsigned i;

    if (window) {
        pull_list();
        gtk_window_present(GTK_WINDOW(window));
        return;
    }
    window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window), "Wi-Fi сети");
    gtk_window_set_default_size(GTK_WINDOW(window), 460, 420);
    g_signal_connect(window, "destroy", G_CALLBACK(window_destroyed), NULL);

    grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
    gtk_container_add(GTK_CONTAINER(window), grid);

    radio_check = gtk_check_button_new_with_label("Wi-Fi включён");
    g_signal_connect(radio_check, "toggled", G_CALLBACK(radio_toggled), NULL);
    gtk_grid_attach(GTK_GRID(grid), radio_check, 0, 0, 3, 1);

    store = gtk_list_store_new(COL_N, G_TYPE_STRING, G_TYPE_INT, G_TYPE_INT,
                               G_TYPE_INT);
    view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
    r = gtk_cell_renderer_text_new();
    col = gtk_tree_view_column_new_with_attributes("Сеть", r, "text",
                                                   COL_SSID, NULL);
    gtk_tree_view_column_set_expand(col, TRUE);
    gtk_tree_view_append_column(GTK_TREE_VIEW(view), col);
    r = gtk_cell_renderer_text_new();
    col = gtk_tree_view_column_new_with_attributes("Защита", r, NULL);
    gtk_tree_view_column_set_cell_data_func(col, r, sec_cell, NULL, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(view), col);
    r = gtk_cell_renderer_text_new();
    col = gtk_tree_view_column_new_with_attributes("Канал", r, "text",
                                                   COL_CH, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(view), col);
    r = gtk_cell_renderer_text_new();
    col = gtk_tree_view_column_new_with_attributes("Сигнал", r, NULL);
    gtk_tree_view_column_set_cell_data_func(col, r, rssi_cell, NULL, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(view), col);
    g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(view)),
                     "changed", G_CALLBACK(selection_changed), NULL);

    scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_widget_set_hexpand(scroll, TRUE);
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    gtk_grid_attach(GTK_GRID(grid), scroll, 0, 1, 3, 1);

    signal_label = gtk_label_new("Уровень сигнала выбранной сети (дБм)");
    gtk_widget_set_halign(signal_label, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), signal_label, 0, 2, 3, 1);
    signal_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL,
                                            -100, -20, 1);
    gtk_scale_set_value_pos(GTK_SCALE(signal_scale), GTK_POS_RIGHT);
    gtk_widget_set_sensitive(signal_scale, FALSE);
    g_signal_connect(signal_scale, "value-changed",
                     G_CALLBACK(signal_changed), NULL);
    gtk_grid_attach(GTK_GRID(grid), signal_scale, 0, 3, 3, 1);

    label = gtk_label_new("Новая сеть");
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), label, 0, 4, 3, 1);
    ssid_entry = gtk_entry_new();
    gtk_entry_set_max_length(GTK_ENTRY(ssid_entry), 32);
    gtk_entry_set_placeholder_text(GTK_ENTRY(ssid_entry), "SSID");
    gtk_widget_set_hexpand(ssid_entry, TRUE);
    gtk_grid_attach(GTK_GRID(grid), ssid_entry, 0, 5, 1, 1);
    sec_combo = gtk_combo_box_text_new();
    for (i = 0; i < G_N_ELEMENTS(sec_names); i++) {
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(sec_combo),
                                       sec_names[i]);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(sec_combo), 2);
    gtk_grid_attach(GTK_GRID(grid), sec_combo, 1, 5, 1, 1);
    ch_spin = gtk_spin_button_new_with_range(1, 165, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(ch_spin), 6);
    gtk_grid_attach(GTK_GRID(grid), ch_spin, 2, 5, 1, 1);

    box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    btn = gtk_button_new_with_label("Добавить");
    g_signal_connect(btn, "clicked", G_CALLBACK(add_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(box), btn, TRUE, TRUE, 0);
    btn = gtk_button_new_with_label("Удалить выбранную");
    g_signal_connect(btn, "clicked", G_CALLBACK(delete_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(box), btn, TRUE, TRUE, 0);
    gtk_grid_attach(GTK_GRID(grid), box, 0, 6, 3, 1);

    pull_list();
    gtk_widget_show_all(window);
}

void gd_wifi_init(GtkWidget *menu_bar)
{
    GtkWidget *menu, *item, *top;

    wifi = object_resolve_path_type("", "virt-wifi", NULL);
    if (!wifi) {
        return;
    }
    menu = gtk_menu_new();
    item = gtk_menu_item_new_with_label("Сети...");
    g_signal_connect(item, "activate", G_CALLBACK(open_window), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    top = gtk_menu_item_new_with_label("Wi-Fi");
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(top), menu);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu_bar), top);
    gtk_widget_show_all(top);
}
