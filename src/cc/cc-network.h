/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gio/gio.h>

G_BEGIN_DECLS

GInetAddress *cc_network_parse (const gchar *address);
gboolean cc_network_matches (GInetAddress *address, const gchar *expected);
gboolean cc_network_validate (const gchar *local, const gchar *peer,
                              guint interface_index, GError **error);

G_END_DECLS
