/* SPDX-License-Identifier: GPL-3.0-or-later */

/* Drive the private callbacks with plain GObjects. No NM client, bus,
 * address, RTSP listener or real connection is created in this test. */
#include <NetworkManager.h>
#include <net/if.h>
#define nm_device_get_iface(dev) "p2p-dev-wlo1"
#define nm_device_get_ip_iface(dev) NULL
#define if_nameindex() ((struct if_nameindex *) NULL)
#define if_freenameindex(list) ((void) (list))
static NMActiveConnection *simulated_connection;
static NMDeviceState simulated_state;
static NMDeviceStateReason simulated_reason = NM_DEVICE_STATE_REASON_NONE;
#define nm_device_get_state_reason(device) simulated_reason
static guint deactivations;
#define nm_device_get_active_connection(device) simulated_connection
#define nm_device_get_state(device) simulated_state
#define nm_active_connection_get_state(ac) NM_ACTIVE_CONNECTION_STATE_ACTIVATED
#define nm_active_connection_get_ip4_config(ac) NULL
#define nm_client_deactivate_connection_async(client, ac, cancel, cb, data) ((void) ++deactivations)
#include "../src/nd-wfd-p2p-sink.c"

gchar *
nd_uri_helpers_generate_uri (GHashTable *params)
{
  g_assert_not_reached ();
}

GHashTable *
nd_uri_helpers_parse_uri (gchar *uri)
{
  g_assert_not_reached ();
}

typedef struct
{
  GThread *thread;
  guint    notifications;
} Observer;

typedef struct
{
  WfdClient *client;
  gboolean   close;
} WorkerEvent;

static void
state_notified (GObject *sink, GParamSpec *pspec, Observer *observer)
{
  g_assert_true (g_thread_self () == observer->thread);
  g_assert_true (g_main_context_is_owner (g_main_context_default ()));
  observer->notifications++;
}

static gpointer
send_event (gpointer data)
{
  WorkerEvent *event = data;

  if (event->close)
    g_signal_emit_by_name (event->client, "closed");
  else
    g_signal_emit_by_name (event->client, "play-request", NULL);
  return NULL;
}

/* Emit the RTSP client signal from another thread, as gst-rtsp-server does. */
static void
queue_event (WfdClient *client, gboolean close)
{
  WorkerEvent event = { client, close };

  g_thread_join (g_thread_new ("rtsp-test", send_event, &event));
}

static NdWFDP2PSink *
new_sink (void)
{
  NdWFDP2PSink *sink = g_object_new (ND_TYPE_WFD_P2P_SINK, NULL);

  sink->state = ND_SINK_STATE_WAIT_STREAMING;
  return sink;
}

static void
drain (void)
{
  while (g_main_context_iteration (NULL, FALSE))
    ;
}

static void
test_play_and_close (void)
{
  g_autoptr(NdWFDP2PSink) sink = new_sink ();
  g_autoptr(WfdClient) client = wfd_client_new ();
  Observer observer = { g_thread_self (), 0 };

  watch_client (sink, client);
  g_signal_connect (sink, "notify::state", G_CALLBACK (state_notified), &observer);

  queue_event (client, FALSE);
  g_assert_cmpint (sink->state, ==, ND_SINK_STATE_WAIT_STREAMING);
  drain ();
  g_assert_cmpint (sink->state, ==, ND_SINK_STATE_STREAMING);
  g_assert_cmpuint (observer.notifications, ==, 1);

  /* A second PLAY while streaming is ignored. */
  queue_event (client, FALSE);
  drain ();
  g_assert_cmpuint (observer.notifications, ==, 1);

  queue_event (client, TRUE);
  g_assert_cmpint (sink->state, ==, ND_SINK_STATE_STREAMING);
  drain ();
  g_assert_cmpint (sink->state, ==, ND_SINK_STATE_DISCONNECTED);
  g_assert_null (sink->wfd_client);
  g_assert_cmpuint (observer.notifications, ==, 2);
}

static void
test_replaced_client_is_ignored (void)
{
  g_autoptr(NdWFDP2PSink) sink = new_sink ();
  g_autoptr(WfdClient) old = wfd_client_new ();
  g_autoptr(WfdClient) current = wfd_client_new ();
  Observer observer = { g_thread_self (), 0 };

  g_signal_connect (sink, "notify::state", G_CALLBACK (state_notified), &observer);
  watch_client (sink, old);

  queue_event (old, FALSE);
  queue_event (old, TRUE);
  g_signal_handlers_disconnect_by_data (old, sink);
  g_clear_object (&sink->wfd_client);
  watch_client (sink, current);
  drain ();
  g_assert_true (sink->wfd_client == current);
  g_assert_cmpint (sink->state, ==, ND_SINK_STATE_WAIT_STREAMING);
  g_assert_cmpuint (observer.notifications, ==, 0);

  sink->state = ND_SINK_STATE_ERROR;
  queue_event (current, FALSE);
  drain ();
  g_assert_cmpint (sink->state, ==, ND_SINK_STATE_ERROR);
  g_assert_cmpuint (observer.notifications, ==, 0);
}

static void
test_cancel_before_dispatch (void)
{
  NdWFDP2PSink *sink = new_sink ();
  WfdClient *client = wfd_client_new ();
  gpointer weak_sink = sink, weak_client = client;

  g_object_add_weak_pointer (G_OBJECT (sink), &weak_sink);
  g_object_add_weak_pointer (G_OBJECT (client), &weak_client);
  watch_client (sink, client);

  queue_event (client, FALSE);
  queue_event (client, TRUE);
  nd_sink_stop_stream (ND_SINK (sink));
  g_assert_cmpint (sink->state, ==, ND_SINK_STATE_DISCONNECTED);
  g_assert_null (sink->wfd_client);
  g_object_unref (sink);
  g_object_unref (client);
  g_assert_nonnull (weak_sink);
  g_assert_nonnull (weak_client);
  drain ();
  g_assert_null (weak_sink);
  g_assert_null (weak_client);
}

static void
test_firewall_generation (void)
{
  g_autoptr(NdWFDP2PSink) sink = new_sink ();
  g_autoptr(NdFirewalld) firewall = nd_firewalld_new ();
  sink->state = ND_SINK_STATE_ENSURE_FIREWALL;
  g_autoptr(GTask) late = g_task_new (firewall, NULL, firewall_ready, attempt_new (sink));
  nd_sink_stop_stream (ND_SINK (sink));
  sink->state = ND_SINK_STATE_ENSURE_FIREWALL;
  g_task_return_boolean (late, TRUE);
  drain ();
  g_assert_cmpint (sink->state, ==, ND_SINK_STATE_ENSURE_FIREWALL);
  g_assert_null (sink->missing_firewall_zone);

  const int failures[] = { G_IO_ERROR_TIMED_OUT, G_IO_ERROR_PERMISSION_DENIED, G_IO_ERROR_NOT_FOUND };
  const char *reasons[] = { "firewall-timeout", "firewall-denied", NULL };
  for (guint i = 0; i < G_N_ELEMENTS (failures); i++)
    {
      sink->state = ND_SINK_STATE_ENSURE_FIREWALL;
      g_autoptr(GTask) current = g_task_new (firewall, NULL, firewall_ready, attempt_new (sink));
      g_task_return_new_error (current, G_IO_ERROR, failures[i], "simulated");
      drain ();
      g_assert_cmpint (sink->state, ==, ND_SINK_STATE_ERROR);
      g_assert_cmpstr (sink->missing_firewall_zone, ==, failures[i] == G_IO_ERROR_NOT_FOUND ?
                       ND_WFD_ZONE : "firewalld-check-failed");
      g_autofree char *reason = NULL;
      g_object_get (sink, "p2p-error", &reason, NULL);
      g_assert_cmpstr (reason, ==, reasons[i]);
      nd_sink_stop_stream (ND_SINK (sink));
      g_clear_pointer (&reason, g_free);
      g_object_get (sink, "p2p-error", &reason, NULL);
      g_assert_null (reason);
    }
}

static void
test_activation_errors (void)
{
  const struct { GQuark domain; int code; } refusal[] = {
    { NM_MANAGER_ERROR, NM_MANAGER_ERROR_PERMISSION_DENIED },
    { NM_SETTINGS_ERROR, NM_SETTINGS_ERROR_PERMISSION_DENIED },
    { G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED },
    { G_DBUS_ERROR, G_DBUS_ERROR_AUTH_FAILED },
    { G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED },
  };
  for (guint i = 0; i < G_N_ELEMENTS (refusal); i++)
    {
      g_autoptr(GError) error = g_error_new_literal (refusal[i].domain, refusal[i].code, "simulated");
      g_assert_cmpstr (nd_wfd_p2p_activation_error (error), ==, "activation-denied");
    }
  g_autoptr(GError) timeout = g_error_new_literal (G_IO_ERROR, G_IO_ERROR_TIMED_OUT, "simulated");
  g_assert_cmpstr (nd_wfd_p2p_activation_error (timeout), ==, "activation");
  g_assert_cmpstr (nd_wfd_p2p_activation_error (NULL), ==, "activation");
  g_assert_null (nd_wfd_p2p_phase_for_state (NM_DEVICE_STATE_FAILED));
  g_assert_null (nd_wfd_p2p_phase_for_state (NM_DEVICE_STATE_DISCONNECTED));
  g_assert_cmpstr (nd_wfd_p2p_phase_for_state (NM_DEVICE_STATE_ACTIVATED), ==, "activated");
}

static void
test_activation_phases (void)
{
  const struct { NMDeviceState state; const char *phase; const char *failure; NMDeviceStateReason reason; } steps[] = {
    { NM_DEVICE_STATE_NEED_AUTH, "authorization", "activation", NM_DEVICE_STATE_REASON_NONE },
    { NM_DEVICE_STATE_PREPARE, "prepare", "activation", NM_DEVICE_STATE_REASON_NONE },
    { NM_DEVICE_STATE_CONFIG, "config", "config-failed", NM_DEVICE_STATE_REASON_NONE },
    { NM_DEVICE_STATE_IP_CONFIG, "ip-config", "ip-failed", NM_DEVICE_STATE_REASON_NONE },
    { NM_DEVICE_STATE_IP_CHECK, "ip-check", "ip-failed", NM_DEVICE_STATE_REASON_NONE },
    { NM_DEVICE_STATE_SECONDARIES, "ip-check", "ip-failed", NM_DEVICE_STATE_REASON_NONE },
    /* Activated without an IPv4 configuration must not start RTSP. */
    { NM_DEVICE_STATE_ACTIVATED, "ip-check", "ip-failed", NM_DEVICE_STATE_REASON_NONE },
    { NM_DEVICE_STATE_CONFIG, "config", "supplicant-timeout", NM_DEVICE_STATE_REASON_SUPPLICANT_TIMEOUT },
    { NM_DEVICE_STATE_IP_CONFIG, "ip-config", "ip-failed", NM_DEVICE_STATE_REASON_IP_CONFIG_UNAVAILABLE },
    /* Device failure may arrive without a separate IP_CONFIG notification. */
    { NM_DEVICE_STATE_CONFIG, "config", "ip-failed", NM_DEVICE_STATE_REASON_IP_CONFIG_UNAVAILABLE },
    { NM_DEVICE_STATE_CONFIG, "config", "ip-failed", NM_DEVICE_STATE_REASON_DHCP_FAILED },
    { NM_DEVICE_STATE_IP_CONFIG, "ip-config", "config-failed", NM_DEVICE_STATE_REASON_SUPPLICANT_FAILED },
  };
  g_autoptr(NdWFDP2PSink) sink = new_sink ();
  sink->nm_device = g_object_new (G_TYPE_OBJECT, NULL);
  deactivations = 0;
  for (guint i = 0; i < G_N_ELEMENTS (steps); i++)
    {
      sink->state = ND_SINK_STATE_WAIT_P2P;
      sink->p2p_phase = NULL;
      sink->nm_ac = g_object_new (G_TYPE_OBJECT, NULL);
      simulated_connection = sink->nm_ac;
      simulated_state = steps[i].state;
      activation_changed (sink, NULL, G_OBJECT (sink->nm_device));
      g_autofree char *phase = NULL;
      g_object_get (sink, "p2p-phase", &phase, NULL);
      g_assert_cmpstr (phase, ==, steps[i].phase);
      g_assert_null (sink->server);
      simulated_reason = steps[i].reason;
      simulated_state = NM_DEVICE_STATE_FAILED;
      activation_changed (sink, NULL, G_OBJECT (sink->nm_ac));
      simulated_reason = NM_DEVICE_STATE_REASON_NONE;
      simulated_connection = NULL;
      g_assert_cmpint (sink->state, ==, ND_SINK_STATE_ERROR);
      g_autofree char *failure = NULL;
      g_clear_pointer (&phase, g_free);
      g_object_get (sink, "p2p-phase", &phase, "p2p-error", &failure, NULL);
      g_assert_cmpstr (phase, ==, steps[i].phase);
      g_assert_cmpstr (failure, ==, steps[i].failure);
      nd_sink_stop_stream (ND_SINK (sink));
      g_assert_cmpuint (deactivations, ==, i + 1);
    }
}

static void
test_activation_cancel (void)
{
  g_autoptr(NdWFDP2PSink) sink = new_sink ();
  sink->nm_device = g_object_new (G_TYPE_OBJECT, NULL);
  sink->state = ND_SINK_STATE_WAIT_P2P;
  sink->nm_ac = g_object_new (G_TYPE_OBJECT, NULL);
  g_autoptr(GObject) old = g_object_ref (G_OBJECT (sink->nm_ac));
  g_autoptr(P2PAttempt) attempt = attempt_new (sink);
  simulated_connection = sink->nm_ac;
  simulated_state = NM_DEVICE_STATE_CONFIG;
  activation_changed (sink, NULL, old);
  nd_sink_stop_stream (ND_SINK (sink));
  g_assert_true (g_cancellable_is_cancelled (attempt->token));
  sink->state = ND_SINK_STATE_WAIT_P2P;
  sink->p2p_phase = "authorization";
  sink->nm_ac = g_object_new (G_TYPE_OBJECT, NULL);
  simulated_connection = sink->nm_ac;
  simulated_state = NM_DEVICE_STATE_FAILED;
  simulated_reason = NM_DEVICE_STATE_REASON_SUPPLICANT_TIMEOUT;
  activation_changed (sink, NULL, old);
  simulated_reason = NM_DEVICE_STATE_REASON_NONE;
  g_assert_null (sink->p2p_error);
  g_assert_false (attempt_current (attempt, sink, ND_SINK_STATE_WAIT_P2P));
  g_assert_cmpint (sink->state, ==, ND_SINK_STATE_WAIT_P2P);
  g_assert_cmpstr (sink->p2p_phase, ==, "authorization");
  nd_sink_stop_stream (ND_SINK (sink));
  simulated_connection = NULL;
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  gst_init (&argc, &argv);
  g_test_add_func ("/p2p-client-event/play-close", test_play_and_close);
  g_test_add_func ("/p2p-client-event/replaced-client", test_replaced_client_is_ignored);
  g_test_add_func ("/p2p-client-event/cancel-before-dispatch", test_cancel_before_dispatch);
  g_test_add_func ("/p2p-client-event/firewall-generation", test_firewall_generation);
  g_test_add_func ("/p2p-client-event/activation-errors", test_activation_errors);
  g_test_add_func ("/p2p-client-event/activation-phases", test_activation_phases);
  g_test_add_func ("/p2p-client-event/activation-cancel", test_activation_cancel);
  return g_test_run ();
}
