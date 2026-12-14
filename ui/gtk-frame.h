/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef UI_GTK_FRAME_H
#define UI_GTK_FRAME_H

#include <gtk/gtk.h>

/*
 * iPad frame around the guest screen (replaces tools/qemu-frame.py).
 * Active when the environment variable QEMUVM_FRAME names the frame PNG
 * (assets/ipad7-frame.png, 364x528); QEMUVM_FRAME_SCALE (default 2) sets the
 * zoom and QEMUVM_FRAME_HITBOXES=1 outlines the screen and the button zones.
 * Packs the notebook inside the frame and returns TRUE, or returns FALSE and
 * packs nothing (the caller then packs the notebook as usual).
 */
gboolean gd_frame_init(GtkWidget *vbox, GtkWidget *notebook);

#endif
