/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <adwaita.h>

G_BEGIN_DECLS

#define ND_TYPE_LOCAL_PLAYER (nd_local_player_get_type ())
G_DECLARE_FINAL_TYPE (NdLocalPlayer, nd_local_player, ND, LOCAL_PLAYER, GtkBox)

/* Modular GStreamer-backed local display & live preview widget for Fedora 44.
 * Renders incoming cast streams (AirPlay, DLNA, Cast, Miracast, Web) inline
 * and/or in a dedicated fullscreen-capable receiver window, even while the
 * same stream is being relayed to external targets. */
GtkWidget *nd_local_player_new       (void);
void       nd_local_player_play      (NdLocalPlayer *self,
                                      const gchar   *uri,
                                      const gchar   *title,
                                      gboolean       live,
                                      gboolean       muted);
void       nd_local_player_set_muted (NdLocalPlayer *self,
                                      gboolean       muted);
gboolean   nd_local_player_get_muted (NdLocalPlayer *self);
void       nd_local_player_stop      (NdLocalPlayer *self);

void nd_local_player_control (NdLocalPlayer *self, const gchar *uri,
                              const gchar *action, double value);
G_END_DECLS
