/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <gtk/gtk.h>

G_BEGIN_DECLS

#define ND_QR_MAX_SIZE 57 /* Version 10 = 17 + 4*10 = 57 modules */

/* Pure ISO/IEC 18004 QR encoder (Byte mode, EC Level M, Versions 1..10).
 * out_modules must hold at least ND_QR_MAX_SIZE * ND_QR_MAX_SIZE bytes (1 = dark, 0 = light).
 * Returns TRUE on success and sets *out_size to the matrix dimension. */
gboolean nd_qr_encode (const gchar *text,
                       guint8      *out_modules,
                       gint        *out_size);

#define ND_TYPE_QR_WIDGET (nd_qr_widget_get_type ())
G_DECLARE_FINAL_TYPE (NdQrWidget, nd_qr_widget, ND, QR_WIDGET, GtkDrawingArea)

GtkWidget   *nd_qr_widget_new      (void);
void         nd_qr_widget_set_text (NdQrWidget  *self,
                                    const gchar *text);
const gchar *nd_qr_widget_get_text (NdQrWidget  *self);

G_END_DECLS
