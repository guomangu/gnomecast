/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Drive the private activation callbacks with real libnm profile objects.
 * The radio, activation and RTSP attachment never leave the process. */
#include <NetworkManager.h>
#include <gst/rtsp-server/rtsp-server.h>
#include "nd-firewalld.h"
#include "nd-p2p-interface.h"

static gboolean group_visible;
static struct if_nameindex before_group[] = {
  { 1, "wlo1" }, { 2, "p2p-dev-wlo1" }, { 3, "p2p-wlo1-0" }, { 0, NULL }
};
static struct if_nameindex after_group[] = {
  { 1, "wlo1" }, { 2, "p2p-dev-wlo1" }, { 3, "p2p-wlo1-0" },
  { 4, "p2p-wlo1-2" }, { 0, NULL }
};
#define nm_device_get_iface(dev) "p2p-dev-wlo1"
#define nm_device_get_ip_iface(dev) (group_visible ? "p2p-wlo1-2" : "p2p-dev-wlo1")
#define if_nameindex() (group_visible ? after_group : before_group)
#define if_freenameindex(list) ((void) (list))

static NMDeviceState device_state;
static NMDeviceStateReason device_reason = NM_DEVICE_STATE_REASON_NONE;
#define nm_device_get_state_reason(dev) device_reason
static NMActiveConnectionState ac_state;
static NMActiveConnection *active_link;
static GPtrArray *mock_addresses;
static guint attached, removed, requested;
static gboolean expect_manual;

static void
check_profile (NMConnection *connection, GVariant *options)
{
  NMSettingConnection *setting = nm_connection_get_setting_connection (connection);
  NMSettingIPConfig *ip4 = nm_connection_get_setting_ip4_config (connection);
  NMSettingIPConfig *ip6 = nm_connection_get_setting_ip6_config (connection);
  const char *persist, *bind;
  g_assert_true (g_variant_lookup (options, "persist", "&s", &persist));
  g_assert_cmpstr (persist, ==, "volatile");
  g_assert_true (g_variant_lookup (options, "bind-activation", "&s", &bind));
  g_assert_cmpstr (bind, ==, "dbus-client");
  g_assert_cmpuint (nm_setting_connection_get_num_permissions (setting), ==, 1);
  g_assert_true (nm_setting_connection_permissions_user_allowed (setting, g_get_user_name ()));
  g_assert_false (nm_setting_connection_get_autoconnect (setting));
  g_assert_cmpstr (nm_setting_connection_get_zone (setting), ==, ND_WFD_ZONE);
  g_autoptr(GError) error = NULL;
  gboolean valid = nm_setting_verify (NM_SETTING (ip4), connection, &error);
  g_assert_no_error (error);
  g_assert_true (valid);
  valid = nm_setting_verify (NM_SETTING (ip6), connection, &error);
  g_assert_no_error (error);
  g_assert_true (valid);
  g_assert_false (nm_setting_ip_config_get_may_fail (ip4));
  g_assert_true (nm_setting_ip_config_get_never_default (ip4));
  g_assert_true (nm_setting_ip_config_get_never_default (ip6));
  g_assert_null (nm_setting_connection_get_id (setting));
  g_assert_null (nm_setting_connection_get_interface_name (setting));
  g_assert_null (nm_setting_ip_config_get_gateway (ip4));
  g_assert_null (nm_setting_ip_config_get_gateway (ip6));
  g_assert_cmpuint (nm_setting_ip_config_get_num_routes (ip4), ==, 0);
  g_assert_cmpuint (nm_setting_ip_config_get_num_routes (ip6), ==, 0);
  g_assert_cmpuint (nm_setting_ip_config_get_num_dns (ip4), ==, 0);
  g_assert_cmpuint (nm_setting_ip_config_get_num_dns (ip6), ==, 0);
  if (expect_manual)
    {
      g_assert_cmpstr (nm_setting_ip_config_get_method (ip4), ==, NM_SETTING_IP4_CONFIG_METHOD_MANUAL);
      g_assert_cmpstr (nm_setting_ip_config_get_method (ip6), ==, NM_SETTING_IP6_CONFIG_METHOD_DISABLED);
      g_assert_true (nm_setting_ip_config_get_ignore_auto_dns (ip4));
      g_assert_true (nm_setting_ip_config_get_ignore_auto_routes (ip4));
      g_assert_cmpuint (nm_setting_ip_config_get_num_addresses (ip4), ==, 1);
      NMIPAddress *address = nm_setting_ip_config_get_address (ip4, 0);
      g_assert_cmpint (nm_ip_address_get_family (address), ==, AF_INET);
      g_assert_cmpstr (nm_ip_address_get_address (address), ==, "192.168.49.2");
      g_assert_cmpuint (nm_ip_address_get_prefix (address), ==, 24);
    }
  else
    {
      g_assert_cmpstr (nm_setting_ip_config_get_method (ip4), ==, NM_SETTING_IP4_CONFIG_METHOD_AUTO);
      g_assert_cmpstr (nm_setting_ip_config_get_method (ip6), ==, NM_SETTING_IP6_CONFIG_METHOD_AUTO);
      g_assert_cmpuint (nm_setting_ip_config_get_num_addresses (ip4), ==, 0);
      g_assert_false (nm_setting_ip_config_get_ignore_auto_dns (ip4));
      g_assert_false (nm_setting_ip_config_get_ignore_auto_routes (ip4));
    }
  requested++;
}

static guint
check_attach (GstRTSPServer *server)
{
  g_autofree char *address = gst_rtsp_server_get_address (server);
  g_assert_cmpstr (address, ==, "192.0.2.1");
  attached++;
  return 0; /* Simulate a failed bind without opening a socket. */
}

static NMDevice *current_device;
static NMWifiP2PPeer *current_peer;
static const char *mock_peer_path;
static const char *mock_peer_address;
static GBytes *mock_peer_ies;

#undef NM_IS_DEVICE_WIFI_P2P
#define NM_IS_DEVICE_WIFI_P2P(device) ((device) != NULL)
#define nm_object_get_path(obj) ((gpointer) (obj) == (gpointer) current_device ? "/synthetic/device" : mock_peer_path)
#define nm_client_get_device_by_path(client, path) ((void) (path), current_device)
#define nm_device_wifi_p2p_get_peer_by_path(dev, path) ((void) (path), current_peer)
#define nm_wifi_p2p_peer_get_hw_address(peer) mock_peer_address
#define nm_wifi_p2p_peer_get_wfd_ies(peer) mock_peer_ies
#define nm_client_add_and_activate_connection2(client, profile, dev, path, options, cancel, cb, data) \
  G_STMT_START { check_profile (profile, options); attempt_free (data); (void) cb; } G_STMT_END
#define nm_device_get_active_connection(dev) active_link
#define nm_device_get_state(dev) device_state
#define nm_active_connection_get_state(ac) ac_state
#define nm_active_connection_get_ip4_config(ac) ((NMIPConfig *) (ac))
#define nm_ip_config_get_addresses(config) mock_addresses
#define nm_client_deactivate_connection_async(client, ac, ...) \
  G_STMT_START { g_assert_true (active_link == (ac)); removed++; } G_STMT_END
#define gst_rtsp_server_attach(server, context) check_attach (server)
#include "../src/nd-wfd-p2p-sink.c"

gchar *nd_uri_helpers_generate_uri (GHashTable *params) { g_assert_not_reached (); }
GHashTable *nd_uri_helpers_parse_uri (gchar *uri) { g_assert_not_reached (); }

static void
prepare_peer (NdWFDP2PSink *sink, GBytes *ies)
{
  sink->nm_client = g_object_new (G_TYPE_OBJECT, NULL);
  sink->nm_peer = g_object_new (G_TYPE_OBJECT, NULL);
  sink->nm_device = g_object_new (G_TYPE_OBJECT, NULL);
  current_device = sink->nm_device;
  current_peer = sink->nm_peer;
  mock_peer_path = "/synthetic/peer";
  mock_peer_address = "02:11:22:33:44:55";
  mock_peer_ies = ies;
  remember_peer (sink);
}

static void
finish_firewall (NdWFDP2PSink *sink)
{
  g_autoptr(NdFirewalld) firewall = nd_firewalld_new ();
  sink->state = ND_SINK_STATE_ENSURE_FIREWALL;
  g_autoptr(GTask) task = g_task_new (firewall, NULL, firewall_ready, attempt_new (sink));
  g_task_return_boolean (task, TRUE);
  while (g_main_context_iteration (NULL, FALSE))
    ;
}

static void
test_manual_ipv4 (void)
{
  static const char *valid[] = {
    "10.0.0.1/8", "10.255.255.254/8", "172.16.0.1/12", "172.31.255.254/12",
    "192.168.0.1/16", "192.168.255.254/16", "192.168.49.1/30", "10.1.2.6/30",
    "10.0.1.0/16", "172.20.0.255/16"
  };
  static const char *invalid[] = {
    "", "10.1.2.3", "10.0.0.1/7", "172.16.0.1/11", "192.168.0.1/15",
    "172.15.0.1/24", "172.32.0.1/24", "192.169.0.1/24", "100.64.0.1/24",
    "127.0.0.1/8", "169.254.1.2/16", "192.0.2.1/24", "::ffff:10.0.0.1/24",
    "10.0.0.0/8", "10.255.255.255/8", "172.16.0.0/12", "172.31.255.255/12",
    "192.168.49.4/30", "192.168.49.7/30", "192.168.49.2/31", "10.1.2.3/32",
    "10.1.2.3/0", "10.1.2.3/024", "10.1.2.3/+24", "10.1.2.3/24 ",
    " 10.1.2.3/24", "10.1.2.3/24/24", "10.01.2.3/24", "10.256.2.3/24",
    "10.1.2.3/4294967320", "10.1.2.3/24x", "10.1.2.3/"
  };
  g_autoptr(NdWFDP2PSink) sink = g_object_new (ND_TYPE_WFD_P2P_SINK, NULL);
  g_autoptr(NdWFDP2PSink) other = g_object_new (ND_TYPE_WFD_P2P_SINK, NULL);
  g_autoptr(GBytes) fire = g_bytes_new_static ("\x00\x11\x1c\x44\x00\x32", 6);
  char cidr[] = "192.168.49.2/24";
  prepare_peer (sink, fire);
  g_assert_false (nd_wfd_p2p_ipv4_valid (NULL));
  g_assert_null (nd_wfd_p2p_sink_get_ipv4 (sink));
  for (guint i = 0; i < G_N_ELEMENTS (valid); i++)
    g_assert_true (nd_wfd_p2p_ipv4_valid (valid[i]));
  g_assert_true (nd_wfd_p2p_sink_set_ipv4 (sink, cidr));
  cidr[0] = '0';
  for (guint i = 0; i < G_N_ELEMENTS (invalid); i++)
    {
      g_assert_false (nd_wfd_p2p_ipv4_valid (invalid[i]));
      g_assert_false (nd_wfd_p2p_sink_set_ipv4 (sink, invalid[i]));
    }
  g_assert_cmpstr (nd_wfd_p2p_sink_get_ipv4 (sink), ==, "192.168.49.2/24");
  g_assert_null (nd_wfd_p2p_sink_get_ipv4 (other));
  g_assert_true (nd_wfd_p2p_sink_set_ipv4 (other, "10.0.0.1/8"));
  requested = 0;
  expect_manual = TRUE;
  finish_firewall (sink);
  g_assert_cmpuint (requested, ==, 1);
  g_assert_cmpint (sink->state, ==, ND_SINK_STATE_WAIT_P2P);
  g_assert_false (nd_wfd_p2p_sink_set_ipv4 (sink, NULL));
  g_assert_false (nd_wfd_p2p_sink_set_ipv4 (sink, "10.0.0.2/8"));
  g_assert_cmpstr (nd_wfd_p2p_sink_get_ipv4 (sink), ==, "192.168.49.2/24");
  nd_sink_stop_stream (ND_SINK (sink));
  g_assert_true (nd_wfd_p2p_sink_set_ipv4 (sink, NULL));
  g_assert_null (nd_wfd_p2p_sink_get_ipv4 (sink));
  g_assert_cmpstr (nd_wfd_p2p_sink_get_ipv4 (other), ==, "10.0.0.1/8");
  expect_manual = FALSE;
  finish_firewall (sink);
  g_assert_cmpuint (requested, ==, 2);
  nd_sink_stop_stream (ND_SINK (sink));
}

static void
exercise (void)
{
  g_autoptr(NdWFDP2PSink) sink = g_object_new (ND_TYPE_WFD_P2P_SINK, NULL);
  g_autoptr(GBytes) fire = g_bytes_new_static ("\x00\x11\x1c\x44\x00\x32", 6);
  group_visible = FALSE;
  requested = attached = removed = 0;
  prepare_peer (sink, fire);
  finish_firewall (sink);
  g_assert_cmpuint (requested, ==, 1);
  g_assert_cmpint (sink->state, ==, ND_SINK_STATE_WAIT_P2P);
  g_assert_cmpstr (sink->p2p_pattern, ==, "p2p-wlo1-*");
  g_assert_null (sink->p2p_group);
  g_assert_nonnull (sink->interfaces_before);
  g_assert_true (g_hash_table_contains (sink->interfaces_before, "p2p-wlo1-0"));
  group_visible = TRUE;
  active_link = sink->nm_ac = g_object_new (G_TYPE_OBJECT, NULL);
  ac_state = NM_ACTIVE_CONNECTION_STATE_ACTIVATING;
  device_state = NM_DEVICE_STATE_CONFIG;
  activation_changed (sink, NULL, G_OBJECT (active_link));
  g_assert_cmpstr (sink->p2p_phase, ==, "config");
  g_assert_cmpstr (sink->p2p_group, ==, "p2p-wlo1-2");
  group_visible = FALSE;
  observe_group (sink);
  g_assert_cmpstr (sink->p2p_group, ==, "p2p-wlo1-2");
  device_state = NM_DEVICE_STATE_IP_CONFIG;
  activation_changed (sink, NULL, G_OBJECT (sink->nm_device));
  g_assert_cmpstr (sink->p2p_phase, ==, "ip-config");
  device_state = NM_DEVICE_STATE_ACTIVATED;
  mock_addresses = g_ptr_array_new_with_free_func ((GDestroyNotify) nm_ip_address_unref);
  activation_changed (sink, NULL, G_OBJECT (active_link));
  ac_state = NM_ACTIVE_CONNECTION_STATE_ACTIVATED;
  activation_changed (sink, NULL, G_OBJECT (active_link));
  g_assert_cmpuint (attached, ==, 0);
  g_assert_cmpstr (sink->p2p_phase, ==, "ip-check");
  g_ptr_array_add (mock_addresses, nm_ip_address_new (AF_INET, "192.0.2.1", 24, NULL));
  activation_changed (sink, NULL, G_OBJECT (active_link));
  g_assert_cmpuint (attached, ==, 1);
  g_assert_cmpuint (removed, ==, 1);
  g_assert_cmpstr (sink->p2p_error, ==, "server");
  g_assert_cmpstr (sink->p2p_group, ==, "p2p-wlo1-2");
  g_assert_null (sink->nm_ac);
  g_assert_cmpuint (sink->group_poll, ==, 0);
  group_visible = FALSE;
  g_clear_pointer (&mock_addresses, g_ptr_array_unref);
}

static void
test_stale_peer (void)
{
  g_autoptr(GBytes) receiver = g_bytes_new_static ("\x00\x00\x06\x00\x01\x1c\x44\x00\x32", 9);
  g_autoptr(GBytes) source = g_bytes_new_static ("\x00\x00\x06\x00\x10\x1c\x44\x00\x32", 9);
  g_autoptr(GBytes) truncated = g_bytes_new_static ("\x00\x00\x06\x00\x11", 5);
  g_autoptr(GObject) replacement = g_object_new (G_TYPE_OBJECT, NULL);
  requested = 0;
  for (int i = 0; i < 9; i++)
    {
      g_autoptr(NdWFDP2PSink) sink = g_object_new (ND_TYPE_WFD_P2P_SINK, NULL);
      prepare_peer (sink, receiver);
      g_assert_true (peer_current (sink));
      switch (i)
        {
        case 0: current_peer = NULL; break;
        case 1: current_peer = (NMWifiP2PPeer *) replacement; break;
        case 2: current_device = (NMDevice *) replacement; break;
        case 3: mock_peer_address = "02:11:22:33:44:56"; break;
        case 4: mock_peer_path = "/synthetic/reused"; break;
        case 5: mock_peer_ies = NULL; break;
        case 6: mock_peer_ies = source; break;
        case 7: mock_peer_ies = truncated; break;
        case 8: mock_peer_address = NULL; break;
        }
      finish_firewall (sink);
      g_assert_cmpuint (requested, ==, 0);
      g_assert_cmpint (sink->state, ==, ND_SINK_STATE_ERROR);
      g_assert_cmpstr (sink->p2p_error, ==, "peer");
      g_assert_null (sink->nm_ac);
    }
}

static void
test_link_loss (void)
{
  g_autoptr(NdWFDP2PSink) sink = g_object_new (ND_TYPE_WFD_P2P_SINK, NULL);
  sink->nm_device = g_object_new (G_TYPE_OBJECT, NULL);
  sink->state = ND_SINK_STATE_WAIT_P2P;
  active_link = sink->nm_ac = g_object_new (G_TYPE_OBJECT, NULL);
  g_autoptr(GObject) old = g_object_ref (G_OBJECT (active_link));
  ac_state = NM_ACTIVE_CONNECTION_STATE_ACTIVATING;
  device_state = NM_DEVICE_STATE_CONFIG;
  activation_changed (sink, NULL, old);
  ac_state = NM_ACTIVE_CONNECTION_STATE_DEACTIVATING;
  activation_changed (sink, NULL, old);
  while (g_main_context_iteration (NULL, FALSE))
    ;
  g_autofree char *phase = NULL, *reason = NULL;
  g_object_get (sink, "p2p-phase", &phase, "p2p-error", &reason, NULL);
  g_assert_cmpstr (phase, ==, "config");
  g_assert_cmpstr (reason, ==, "config-failed");
  nd_sink_stop_stream (ND_SINK (sink));
  sink->state = ND_SINK_STATE_WAIT_P2P;
  active_link = sink->nm_ac = g_object_new (G_TYPE_OBJECT, NULL);
  activation_changed (sink, NULL, old);
  g_assert_true (sink->nm_ac == active_link);
  g_assert_cmpint (sink->state, ==, ND_SINK_STATE_WAIT_P2P);
  nd_sink_stop_stream (ND_SINK (sink));
}

/* NetworkManager can publish AC teardown before the device reason.
 * Stop and restart during this interval must invalidate the deferred error. */
static void
test_deferred_link_loss (void)
{
  for (guint cancel = 0; cancel < 2; cancel++)
    {
      g_autoptr(NdWFDP2PSink) sink = g_object_new (ND_TYPE_WFD_P2P_SINK, NULL);
      sink->nm_device = g_object_new (G_TYPE_OBJECT, NULL);
      sink->state = ND_SINK_STATE_WAIT_P2P;
      active_link = sink->nm_ac = g_object_new (G_TYPE_OBJECT, NULL);
      g_autoptr(GObject) old = g_object_ref (G_OBJECT (active_link));
      g_autoptr(P2PAttempt) attempt = attempt_new (sink);
      removed = 0;
      ac_state = NM_ACTIVE_CONNECTION_STATE_ACTIVATING;
      device_state = NM_DEVICE_STATE_CONFIG;
      activation_changed (sink, NULL, old);
      ac_state = NM_ACTIVE_CONNECTION_STATE_DEACTIVATING;
      activation_changed (sink, NULL, old);
      g_assert_cmpint (sink->state, ==, ND_SINK_STATE_WAIT_P2P);
      g_assert_cmpuint (removed, ==, 0);
      if (cancel)
        {
          nd_sink_stop_stream (ND_SINK (sink));
          g_assert_true (g_cancellable_is_cancelled (attempt->token));
          sink->state = ND_SINK_STATE_WAIT_P2P;
          sink->p2p_phase = "authorization";
          active_link = sink->nm_ac = g_object_new (G_TYPE_OBJECT, NULL);
        }
      device_state = NM_DEVICE_STATE_FAILED;
      device_reason = NM_DEVICE_STATE_REASON_SUPPLICANT_TIMEOUT;
      activation_changed (sink, NULL, cancel ? old : G_OBJECT (sink->nm_device));
      while (g_main_context_iteration (NULL, FALSE))
        ;
      device_reason = NM_DEVICE_STATE_REASON_NONE;
      g_assert_cmpuint (removed, ==, 1);
      g_assert_null (sink->server);
      if (cancel)
        {
          g_assert_true (sink->nm_ac == active_link);
          g_assert_cmpint (sink->state, ==, ND_SINK_STATE_WAIT_P2P);
          g_assert_cmpstr (sink->p2p_phase, ==, "authorization");
          g_assert_null (sink->p2p_error);
        }
      else
        {
          g_assert_cmpint (sink->state, ==, ND_SINK_STATE_ERROR);
          g_assert_cmpstr (sink->p2p_phase, ==, "config");
          g_assert_cmpstr (sink->p2p_error, ==, "supplicant-timeout");
        }
      nd_sink_stop_stream (ND_SINK (sink));
      active_link = NULL;
    }
}

static void
test_group_names (void)
{
  const char *device = "p2p-dev-wlo1";
  const char *invalid[] = {
    NULL, "", "wlo1", "p2p-dev-", "p2p-dev-12345678", "p2p-dev-*", "p2p-dev-wl?",
    "p2p-dev-w[0]", "p2p-dev-w l", "p2p-dev-../wl", "p2p-dev-dev", "p2p-dev-dev-x"
  };
  for (guint i = 0; i < G_N_ELEMENTS (invalid); i++)
    g_assert_null (nd_p2p_pattern (invalid[i]));
  g_autofree char *pattern = nd_p2p_pattern ("p2p-dev-wlp2s01");
  g_assert_cmpstr (pattern, ==, "p2p-wlp2s01-*");

  g_autoptr(GHashTable) before = g_hash_table_new (g_str_hash, g_str_equal);
  g_autoptr(GHashTable) now = g_hash_table_new (g_str_hash, g_str_equal);
  g_hash_table_add (before, "p2p-wlo1-0");
  g_hash_table_add (now, "p2p-wlo1-0");
  g_hash_table_add (now, "p2p-dev-wlo1");
  g_hash_table_add (now, "p2p-wlo11-1");
  g_hash_table_add (now, "p2p-wlo1-");
  g_hash_table_add (now, "p2p-wlo1-1a");
  g_hash_table_add (now, "p2p-wlo1--1");
  g_hash_table_add (now, "p2p-wlo1-1234567");
  g_assert_null (nd_p2p_group (device, "p2p-wlo1-0", before, now));
  g_hash_table_add (now, "p2p-wlo1-12");
  g_assert_null (nd_p2p_group (device, "p2p-wlo1-12", NULL, now));
  g_assert_null (nd_p2p_group (device, "p2p-wlo1-12", before, NULL));
  g_assert_null (nd_p2p_group (device, "p2p-wlo1-0", before, now));
  g_assert_null (nd_p2p_group (device, "p2p-wlo11-1", before, now));
  g_assert_null (nd_p2p_group (device, "p2p-wlo1-3", before, now));
  g_autofree char *one = nd_p2p_group (device, "p2p-dev-wlo1", before, now);
  g_assert_cmpstr (one, ==, "p2p-wlo1-12");
  g_hash_table_add (now, "p2p-wlo1-2");
  g_assert_null (nd_p2p_group (device, NULL, before, now));
  g_assert_null (nd_p2p_group (device, "p2p-wlo1-0", before, now));
  g_assert_null (nd_p2p_group (device, "p2p-wlo1-3", before, now));
  g_autofree char *chosen = nd_p2p_group (device, "p2p-wlo1-2", before, now);
  g_assert_cmpstr (chosen, ==, "p2p-wlo1-2");
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  gst_init (&argc, &argv);
  g_test_add_func ("/p2p/profile", exercise);
  g_test_add_func ("/p2p/manual-ipv4", test_manual_ipv4);
  g_test_add_func ("/p2p/stale-peer", test_stale_peer);
  g_test_add_func ("/p2p/link-loss", test_link_loss);
  g_test_add_func ("/p2p/deferred-link-loss", test_deferred_link_loss);
  g_test_add_func ("/p2p/group-names", test_group_names);
  return g_test_run ();
}
