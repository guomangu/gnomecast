/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "nd-sink.h"

G_BEGIN_DECLS

typedef struct
{
  gchar *protocol;
  gchar *device;
  gchar *interface;
  gchar *location;
  gchar *name;
  gboolean audio_only;
  gboolean airplay1;
  gboolean airplay1_hls;
} NdRoute;

gboolean nd_route_supports_desktop (const NdRoute *route);
NdRoute *nd_route_copy (const NdRoute *route);
void nd_route_free (NdRoute *route);
G_DEFINE_AUTOPTR_CLEANUP_FUNC (NdRoute, nd_route_free)

/* Main-context snapshots. Unknown port = 0, unknown interface = NULL.
 * The caller owns the returned interface name. */
guint nd_route_sink_listening_port (NdSink *sink);
gchar *nd_route_sink_interface_name (NdSink *sink);

gboolean nd_route_matches_sink (const NdRoute *route, NdSink *sink);
gboolean nd_route_p2p_interface_matches (const gchar *device, const gchar *selected);
gboolean nd_route_sink_on_interface (NdSink *sink, const gchar *interface);

#define ND_TYPE_ROUTE_STORE (nd_route_store_get_type ())
G_DECLARE_FINAL_TYPE (NdRouteStore, nd_route_store, ND, ROUTE_STORE, GObject)

NdRouteStore *nd_route_store_new (void);
/* TRUE only if the model changed. */
gboolean nd_route_store_apply (NdRouteStore *self, const gchar *json);
void nd_route_store_clear (NdRouteStore *self);
/* Borrowed until the next mutation. Copy selected routes before use. */
GPtrArray *nd_route_store_list (NdRouteStore *self);

G_END_DECLS
