/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <gst/gst.h>
#include <net/if.h>
#include "nd-route.h"
#include "nd-dummy-provider.h"
#include "app/nd-sink-list-model.h"
#include "nd-cc-sink.h"
#include "nd-meta-sink.h"

#define CAST_ID "0123456789abcdef0123456789abcdef"
#define FRAME(event, protocol, id, iface, name, audio) \
  "{\"v\":1,\"event\":\"device_" event "\",\"route\":{\"protocol\":\"" protocol \
  "\",\"device\":\"" id "\",\"interface\":\"" iface "\",\"name\":\"" name \
  "\",\"location\":\"127.0.0.1\",\"audio_only\":" audio "}}"
#define ADD(protocol, id, iface) FRAME ("added", protocol, id, iface, "Salon", "false")

static void
test_identity (void)
{
  g_autoptr(NdRouteStore) store = nd_route_store_new ();
  const char *first = ADD ("cast", CAST_ID, "lo");
  const char *changed = FRAME ("changed", "cast", CAST_ID, "lo", "Radio", "true");
  const char *removed = FRAME ("removed", "cast", CAST_ID, "lo", "Salon", "false");

  g_assert_true (nd_route_store_apply (store, first));
  g_assert_false (nd_route_store_apply (store, first));
  g_autoptr(NdRoute) selected = nd_route_copy (g_ptr_array_index (nd_route_store_list (store), 0));
  g_assert_true (nd_route_store_apply (store, ADD ("cast", "2", "lo")));
  g_assert_true (nd_route_store_apply (store, ADD ("cast", CAST_ID, "test0")));
  g_assert_true (nd_route_store_apply (store, ADD ("dlna", CAST_ID, "lo")));
  g_assert_true (nd_route_store_apply (store, ADD ("airplay", CAST_ID, "lo")));
  g_assert_cmpuint (nd_route_store_list (store)->len, ==, 5);
  g_assert_true (nd_route_store_apply (store, changed));
  g_assert_false (nd_route_store_apply (store, changed));
  NdRoute *updated = g_ptr_array_index (nd_route_store_list (store), 0);
  g_assert_cmpstr (updated->name, ==, "Radio");
  g_assert_true (updated->audio_only);
  g_assert_true (nd_route_store_apply (store, removed));
  g_assert_false (nd_route_store_apply (store, removed));
  g_assert_cmpuint (nd_route_store_list (store)->len, ==, 4);
  nd_route_store_clear (store);
  g_assert_cmpuint (nd_route_store_list (store)->len, ==, 0);
  g_assert_cmpstr (selected->name, ==, "Salon");
  g_assert_cmpstr (selected->interface, ==, "lo");
  g_assert_cmpstr (selected->protocol, ==, "cast");
  g_assert_cmpstr (selected->device, ==, CAST_ID);
  g_assert_cmpstr (selected->location, ==, "127.0.0.1");
  g_assert_false (selected->audio_only);
}

static void
test_airplay1 (void)
{
  g_autoptr(NdRouteStore) store = nd_route_store_new ();
  const char *legacy = FRAME ("changed", "airplay", "tv", "lo", "Salon",
                              "false,\"airplay1\":true");
  const char *live = FRAME ("changed", "airplay", "tv", "lo", "Salon",
                            "false,\"airplay1\":true,\"airplay1_hls\":true");
  const char *invalid = FRAME ("changed", "airplay", "tv", "lo", "Salon",
                               "false,\"airplay1_hls\":1");
  g_assert_true (nd_route_store_apply (store, ADD ("airplay", "tv", "lo")));
  GPtrArray *routes = nd_route_store_list (store);
  g_assert_true (nd_route_supports_desktop (g_ptr_array_index (routes, 0)));
  g_assert_true (nd_route_store_apply (store, legacy));
  g_assert_false (nd_route_supports_desktop (g_ptr_array_index (routes, 0)));
  g_assert_true (nd_route_store_apply (store, live));
  g_assert_false (nd_route_store_apply (store, live));
  g_assert_false (nd_route_store_apply (store, invalid));
  g_assert_false (nd_route_store_apply (store, FRAME ("changed", "airplay", "tv", "lo", "Salon",
                                                       "false,\"airplay1_hls\":true")));
  g_assert_false (nd_route_store_apply (store, FRAME ("changed", "airplay", "tv", "lo", "Salon",
                                                       "true,\"airplay1\":true")));
  g_autoptr(NdRoute) selected = nd_route_copy (g_ptr_array_index (routes, 0));
  g_assert_true (selected->airplay1);
  g_assert_true (selected->airplay1_hls);
  g_assert_true (nd_route_supports_desktop (selected));
  selected->audio_only = TRUE;
  g_assert_false (nd_route_supports_desktop (selected));
}

static void
test_invalid (void)
{
  g_autoptr(NdRouteStore) store = nd_route_store_new ();
  const char *frames[] = {
    NULL, "{", "[]", "{\"v\":1,\"event\":\"device_added\",\"route\":false}",
    ADD ("unknown", "id", "lo"), ADD ("cast", "", "lo"), ADD ("cast", "id", ""),
    ADD ("cast", "id", "1234567890123456"),
    FRAME ("added", "cast", "id", "lo", "bad\\nname", "true"),
    FRAME ("added", "cast", "id", "lo", "Name", "1"),
    FRAME ("other", "cast", "id", "lo", "Name", "false")
  };
  for (guint i = 0; i < G_N_ELEMENTS (frames); i++)
    g_assert_false (nd_route_store_apply (store, frames[i]));
  g_assert_cmpuint (nd_route_store_list (store)->len, ==, 0);
}

static void
test_cast (void)
{
  guint index = if_nametoindex ("lo");
  g_assert_cmpuint (index, >, 0);
  g_autoptr(GSocketClient) client = g_socket_client_new ();
  g_autoptr(NdCCSink) cc = nd_cc_sink_new (client, "Salon", "127.0.0.1", "Salon", index);
  g_autoptr(NdMetaSink) meta = nd_meta_sink_new (ND_SINK (cc));
  g_autofree gchar *iface = nd_route_sink_interface_name (ND_SINK (meta));
  g_assert_cmpstr (iface, ==, "lo");
  g_assert_cmpuint (nd_route_sink_listening_port (ND_SINK (meta)), ==, 0);
  NdRoute route = { "cast", CAST_ID, "lo", "127.0.0.1", "Salon", FALSE };
  g_autofree gchar *id = nd_cc_normalize_id ("01234567-89AB-CDEF-0123-456789ABCDEF");

  g_assert_cmpstr (id, ==, CAST_ID);
  g_assert_null (nd_cc_normalize_id ("00000000000000000000000000000000"));
  g_assert_null (nd_cc_normalize_id ("127.0.0.1"));
  g_assert_false (nd_route_matches_sink (&route, ND_SINK (meta)));
  g_object_set_data_full (G_OBJECT (cc), "nd-cast-id", g_strdup (id), g_free);
  g_assert_true (nd_route_matches_sink (&route, ND_SINK (cc)));
  g_assert_true (nd_route_matches_sink (&route, ND_SINK (meta)));
  route.device = "127.0.0.1";
  g_assert_false (nd_route_matches_sink (&route, ND_SINK (meta)));
  route.device = CAST_ID;
  route.interface = "test0";
  g_assert_false (nd_route_sink_on_interface (ND_SINK (meta), route.interface));
  g_assert_false (nd_route_matches_sink (&route, ND_SINK (meta)));
  route.interface = "lo";
  route.protocol = "dlna";
  g_assert_false (nd_route_matches_sink (&route, ND_SINK (meta)));
}

static void
test_p2p_interface (void)
{
  g_assert_true (nd_route_p2p_interface_matches ("p2p-dev-wlo1", "wlo1"));
  g_assert_true (nd_route_p2p_interface_matches ("p2p-dev-wlo1", "p2p-dev-wlo1"));
  g_assert_true (nd_route_p2p_interface_matches ("wlo1", "wlo1"));
  g_assert_false (nd_route_p2p_interface_matches ("p2p-dev-wlo10", "wlo1"));
  g_assert_false (nd_route_p2p_interface_matches ("other-p2p-dev-wlo1", "wlo1"));
  g_assert_false (nd_route_p2p_interface_matches ("p2p-dev-wlo1", "lo1"));
  g_assert_false (nd_route_p2p_interface_matches ("p2p-dev-", ""));
  g_assert_false (nd_route_p2p_interface_matches (NULL, "wlo1"));
  g_assert_false (nd_route_p2p_interface_matches ("wlo1", NULL));
}

static void
test_sink_model (void)
{
  g_autoptr(NdDummyProvider) first = nd_dummy_provider_new ();
  g_autoptr(NdDummyProvider) second = nd_dummy_provider_new_pattern ();
  g_autoptr(NdSinkListModel) model = nd_sink_list_model_new (ND_PROVIDER (first));
  GListModel *list = G_LIST_MODEL (model);
  g_autoptr(NdSink) sink = g_list_model_get_item (list, 0);
  g_autoptr(NdSink) other = g_list_model_get_item (list, 1);

  g_assert_cmpuint (g_list_model_get_n_items (list), ==, 2);
  g_assert_true (ND_IS_SINK (sink) && ND_IS_SINK (other) && sink != other);
  g_assert_null (g_list_model_get_item (list, 2));
  g_signal_emit_by_name (first, "sink-removed", sink);
  g_signal_emit_by_name (first, "sink-removed", sink);
  g_assert_cmpuint (g_list_model_get_n_items (list), ==, 1);
  g_autoptr(NdSink) remaining = g_list_model_get_item (list, 0);
  g_assert_true (remaining == other);
  g_signal_emit_by_name (first, "sink-added", sink);
  g_signal_emit_by_name (first, "sink-added", sink);
  g_assert_cmpuint (g_list_model_get_n_items (list), ==, 2);
  nd_sink_list_model_set_provider (model, ND_PROVIDER (second));
  g_signal_emit_by_name (first, "sink-added", sink);
  g_assert_cmpuint (g_list_model_get_n_items (list), ==, 1);
  g_autoptr(NdSink) replacement = g_list_model_get_item (list, 0);
  g_assert_true (replacement != sink && replacement != other);
  g_signal_emit_by_name (second, "sink-removed", replacement);
  g_assert_cmpuint (g_list_model_get_n_items (list), ==, 0);
  nd_sink_list_model_set_provider (model, NULL);
  g_signal_emit_by_name (second, "sink-added", replacement);
  g_assert_cmpuint (g_list_model_get_n_items (list), ==, 0);
}

static void
test_wfd_port (void)
{
  g_autoptr(NdDummyProvider) provider = nd_dummy_provider_new_pattern ();
  g_autoptr(GList) sinks = nd_provider_get_sinks (ND_PROVIDER (provider));
  NdSink *sink = sinks->data;
  g_assert_cmpuint (nd_route_sink_listening_port (sink), ==, 0);
  if (g_strcmp0 (g_getenv ("GND_TEST_WFD_PORT"), "1") != 0)
    {
      g_test_skip ("Requires isolated loopback with WFD encoders and port 7236 free");
      return;
    }
  for (guint i = 0; i < 2; i++)
    {
      g_autoptr(NdSink) active = nd_sink_start_stream (sink);
      g_assert_nonnull (active);
      g_assert_cmpuint (nd_route_sink_listening_port (active), ==, 7236);
      nd_sink_stop_stream (active);
      g_assert_cmpuint (nd_route_sink_listening_port (active), ==, 0);
    }
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  gst_init (&argc, &argv);
  g_test_add_func ("/route/wfd-port", test_wfd_port);
  g_test_add_func ("/route/airplay1", test_airplay1);
  g_test_add_func ("/route/identity", test_identity);
  g_test_add_func ("/route/invalid", test_invalid);
  g_test_add_func ("/route/cast", test_cast);
  g_test_add_func ("/route/p2p-interface", test_p2p_interface);
  g_test_add_func ("/route/sink-model", test_sink_model);
  return g_test_run ();
}
