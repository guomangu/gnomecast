/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-route.h"

#include <json-glib/json-glib.h>
#include <net/if.h>
#include <string.h>
#include "nd-cc-sink.h"
#include "nd-meta-sink.h"
#include "nd-dummy-wfd-sink.h"
#include "nd-dummy-cc-sink.h"
#include "nd-wfd-mice-sink.h"
#include "nd-wfd-p2p-sink.h"

struct _NdRouteStore
{
  GObject parent_instance;
  GPtrArray *routes;
};

G_DEFINE_TYPE (NdRouteStore, nd_route_store, G_TYPE_OBJECT)

NdRoute *
nd_route_copy (const NdRoute *route)
{
  NdRoute *copy = g_new0 (NdRoute, 1);

  copy->protocol = g_strdup (route->protocol);
  copy->device = g_strdup (route->device);
  copy->interface = g_strdup (route->interface);
  copy->name = g_strdup (route->name);
  copy->location = g_strdup (route->location);
  copy->audio_only = route->audio_only;
  copy->airplay1 = route->airplay1;
  copy->airplay1_hls = route->airplay1_hls;
  return copy;
}

void
nd_route_free (NdRoute *route)
{
  if (!route)
    return;
  g_free (route->protocol);
  g_free (route->device);
  g_free (route->interface);
  g_free (route->name);
  g_free (route->location);
  g_free (route);
}

static void
nd_route_store_finalize (GObject *object)
{
  g_ptr_array_unref (ND_ROUTE_STORE (object)->routes);
  G_OBJECT_CLASS (nd_route_store_parent_class)->finalize (object);
}

static void
nd_route_store_class_init (NdRouteStoreClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_route_store_finalize;
}

static void
nd_route_store_init (NdRouteStore *self)
{
  self->routes = g_ptr_array_new_with_free_func ((GDestroyNotify) nd_route_free);
}

NdRouteStore *
nd_route_store_new (void)
{
  return g_object_new (ND_TYPE_ROUTE_STORE, NULL);
}

void
nd_route_store_clear (NdRouteStore *self)
{
  g_ptr_array_set_size (self->routes, 0);
}

GPtrArray *
nd_route_store_list (NdRouteStore *self)
{
  return self->routes;
}

static gchar *
field (JsonObject *obj, const gchar *name, gsize max)
{
  JsonNode *node = json_object_get_member (obj, name);
  const gchar *value;

  if (!node || json_node_get_value_type (node) != G_TYPE_STRING)
    return NULL;
  value = json_node_get_string (node);
  if (!value || !*value || strlen (value) > max)
    return NULL;
  for (const gchar *s = value; *s; s = g_utf8_next_char (s))
    if (g_unichar_iscntrl (g_utf8_get_char (s)))
      return NULL;
  return g_strdup (value);
}

static gboolean
same_identity (const NdRoute *a, const NdRoute *b)
{
  return g_str_equal (a->protocol, b->protocol) &&
         g_str_equal (a->interface, b->interface) &&
         g_str_equal (a->device, b->device);
}

gboolean
nd_route_store_apply (NdRouteStore *self, const gchar *json)
{
  g_autoptr(JsonParser) parser = json_parser_new ();
  g_autoptr(NdRoute) route = g_new0 (NdRoute, 1);
  g_autofree gchar *event = NULL;
  JsonObject *obj;
  JsonNode *node;
  gboolean remove;

  if (!json || strlen (json) > 256 * 1024 ||
      !json_parser_load_from_data (parser, json, -1, NULL))
    return FALSE;
  node = json_parser_get_root (parser);
  if (!node || !JSON_NODE_HOLDS_OBJECT (node))
    return FALSE;
  obj = json_node_get_object (node);
  node = json_object_get_member (obj, "v");
  if (!node || json_node_get_value_type (node) != G_TYPE_INT64 || json_node_get_int (node) != 1)
    return FALSE;
  event = field (obj, "event", 32);
  remove = g_strcmp0 (event, "device_removed") == 0;
  if (!remove && g_strcmp0 (event, "device_added") && g_strcmp0 (event, "device_changed"))
    return FALSE;
  node = json_object_get_member (obj, "route");
  if (!node || !JSON_NODE_HOLDS_OBJECT (node))
    return FALSE;
  obj = json_node_get_object (node);
  route->protocol = field (obj, "protocol", 16);
  route->device = field (obj, "device", 256);
  route->interface = field (obj, "interface", IF_NAMESIZE - 1);
  if (!route->device || !route->interface ||
      (g_strcmp0 (route->protocol, "cast") && g_strcmp0 (route->protocol, "dlna") &&
       g_strcmp0 (route->protocol, "airplay")))
    return FALSE;
  if (g_str_equal (route->protocol, "cast"))
    {
      gchar *canonical = nd_cc_normalize_id (route->device);
      if (canonical)
        {
          g_free (route->device);
          route->device = canonical;
        }
    }
  if (!remove)
    {
      route->location = field (obj, "location", 4096);
      route->name = field (obj, "name", 512);
      node = json_object_get_member (obj, "audio_only");
      if (!route->location || !route->name ||
          (node && json_node_get_value_type (node) != G_TYPE_BOOLEAN))
        return FALSE;
      route->audio_only = node && json_node_get_boolean (node);
      node = json_object_get_member (obj, "airplay1");
      if (node && json_node_get_value_type (node) != G_TYPE_BOOLEAN)
        return FALSE;
      route->airplay1 = node && json_node_get_boolean (node);
      node = json_object_get_member (obj, "airplay1_hls");
      if (node && json_node_get_value_type (node) != G_TYPE_BOOLEAN)
        return FALSE;
      route->airplay1_hls = node && json_node_get_boolean (node);
      if ((route->airplay1 && (route->audio_only || !g_str_equal (route->protocol, "airplay"))) ||
          (route->airplay1_hls && !route->airplay1))
        return FALSE;
    }

  for (guint i = 0; i < self->routes->len; i++)
    {
      NdRoute *old = g_ptr_array_index (self->routes, i);
      if (!same_identity (route, old))
        continue;
      if (remove)
        g_ptr_array_remove_index (self->routes, i);
      else
        {
          if (g_str_equal (route->name, old->name) &&
              g_str_equal (route->location, old->location) &&
              route->audio_only == old->audio_only &&
              route->airplay1 == old->airplay1 &&
              route->airplay1_hls == old->airplay1_hls)
            return FALSE;
          g_ptr_array_index (self->routes, i) = g_steal_pointer (&route);
          nd_route_free (old);
        }
      return TRUE;
    }
  if (remove || self->routes->len >= 512)
    return FALSE;
  g_ptr_array_add (self->routes, g_steal_pointer (&route));
  return TRUE;
}

static NdSink *
effective_sink (NdSink *sink)
{
  return ND_IS_META_SINK (sink) ? nd_meta_sink_get_sink (ND_META_SINK (sink)) : sink;
}

gboolean
nd_route_p2p_interface_matches (const gchar *device, const gchar *selected)
{
  const gchar prefix[] = "p2p-dev-";

  if (!device || !*device || !selected || !*selected)
    return FALSE;
  return g_str_equal (device, selected) ||
         (g_str_has_prefix (device, prefix) &&
          g_str_equal (device + sizeof (prefix) - 1, selected));
}

gboolean
nd_route_sink_on_interface (NdSink *sink, const gchar *interface)
{
  gint index = 0;
  if (!interface || !*interface)
    return TRUE;
  sink = effective_sink (sink);
  if (!sink)
    return FALSE;
  if (ND_IS_WFD_P2P_SINK (sink))
    {
      NMDevice *device = nd_wfd_p2p_sink_get_device (ND_WFD_P2P_SINK (sink));
      return device && nd_route_p2p_interface_matches (nm_device_get_iface (device), interface);
    }
  if (g_object_class_find_property (G_OBJECT_GET_CLASS (sink), "interface"))
    g_object_get (sink, "interface", &index, NULL);
  return index > 0 && (guint) index == if_nametoindex (interface);
}

gboolean
nd_route_matches_sink (const NdRoute *route, NdSink *sink)
{
  g_autofree gchar *id = NULL;
  g_autofree gchar *device = NULL;
  sink = effective_sink (sink);
  if (!ND_IS_CC_SINK (sink) || g_strcmp0 (route->protocol, "cast") ||
      !route->interface || !*route->interface ||
      !nd_route_sink_on_interface (sink, route->interface))
    return FALSE;
  id = nd_cc_normalize_id (g_object_get_data (G_OBJECT (sink), "nd-cast-id"));
  device = nd_cc_normalize_id (route->device);
  return id && device && g_str_equal (device, id);
}

gchar *
nd_route_sink_interface_name (NdSink *sink)
{
  gint index = 0;
  char name[IF_NAMESIZE];

  sink = effective_sink (sink);
  if (!sink)
    return NULL;
  if (ND_IS_WFD_P2P_SINK (sink))
    {
      NMDevice *device = nd_wfd_p2p_sink_get_device (ND_WFD_P2P_SINK (sink));
      if (!device)
        return NULL;
      const char *iface = nm_device_get_ip_iface (device);
      if (!iface || !*iface)
        iface = nm_device_get_iface (device);
      return iface && *iface ? g_strdup (iface) : NULL;
    }
  if (ND_IS_CC_SINK (sink) || ND_IS_WFD_MICE_SINK (sink))
    g_object_get (sink, "interface", &index, NULL);
  return index > 0 && if_indextoname (index, name) ? g_strdup (name) : NULL;
}

guint
nd_route_sink_listening_port (NdSink *sink)
{
  sink = effective_sink (sink);
  if (ND_IS_WFD_P2P_SINK (sink))
    return nd_wfd_p2p_sink_listening_port (ND_WFD_P2P_SINK (sink));
  if (ND_IS_WFD_MICE_SINK (sink))
    return nd_wfd_mice_sink_listening_port (ND_WFD_MICE_SINK (sink));
  if (ND_IS_DUMMY_WFD_SINK (sink))
    return nd_dummy_wfd_sink_listening_port (ND_DUMMY_WFD_SINK (sink));
  if (ND_IS_CC_SINK (sink))
    return nd_cc_sink_listening_port (ND_CC_SINK (sink));
  if (ND_IS_DUMMY_CC_SINK (sink))
    return nd_dummy_cc_sink_listening_port (ND_DUMMY_CC_SINK (sink));
  return 0;
}

gboolean
nd_route_supports_desktop (const NdRoute *route)
{
  return !route->audio_only && (!route->airplay1 || route->airplay1_hls);
}
