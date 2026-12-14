/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef UI_GTK_POWER_H
#define UI_GTK_POWER_H

#include <gtk/gtk.h>

/* Wraps the guest screen widget in an overlay that dims it; returns the new top widget */
GtkWidget *gd_power_wrap_screen(GtkWidget *screen);

/* Adds the "Устройство" menu to the menu bar (nothing if the machine has no virt-power) */
void gd_power_init(GtkWidget *menu_bar);

#endif
