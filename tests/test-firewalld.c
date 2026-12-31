/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-firewalld.h"

#define NAME "org.fedoraproject.FirewallD1"
#define PATH "/org/fedoraproject/FirewallD1"

typedef enum { ABSENT, SLOW, DENIED, MISSING, EMPTY, OTHER, CANCEL } Scenario;
static Scenario scenario;
static guint calls;
static GCancellable *cancel;
static gint requests;

static GDBusMessage *
observe (GDBusConnection *connection, GDBusMessage *message, gboolean incoming, gpointer data)
{
  if (!incoming && g_dbus_message_get_message_type (message) == G_DBUS_MESSAGE_TYPE_METHOD_CALL &&
      g_strcmp0 (g_dbus_message_get_destination (message), NAME) == 0)
    {
      g_assert_cmpstr (g_dbus_message_get_member (message), ==, "getZones");
      g_assert_cmpstr (g_dbus_message_get_interface (message), ==, NAME ".zone");
      g_assert_cmpstr (g_dbus_message_get_path (message), ==, PATH);
      g_assert_false (g_dbus_message_get_flags (message) & G_DBUS_MESSAGE_FLAGS_ALLOW_INTERACTIVE_AUTHORIZATION);
      g_atomic_int_inc (&requests);
    }
  return message;
}

static gboolean
respond (gpointer data)
{
  const gchar *names[] = { "public", ND_WFD_ZONE, "trusted", NULL };
  g_dbus_method_invocation_return_value (data, g_variant_new ("(^as)", names));
  return G_SOURCE_REMOVE;
}

static void
service (GDBusConnection *connection, const gchar *sender, const gchar *path,
         const gchar *interface, const gchar *method, GVariant *args,
         GDBusMethodInvocation *invocation, gpointer data)
{
  g_assert_true (g_variant_is_of_type (args, G_VARIANT_TYPE_UNIT));
  calls++;
  switch (scenario)
    {
    case SLOW:
      g_timeout_add (650, respond, invocation);
      return;
    case MISSING:
    case EMPTY:
      {
        const gchar *names[] = { ND_WFD_ZONE "-other", "p2p-wifi-display", "public", NULL };
        g_dbus_method_invocation_return_value (invocation,
          g_variant_new ("(^as)", scenario == EMPTY ? names + 3 : names));
        return;
      }
    case DENIED:
      g_dbus_method_invocation_return_dbus_error (invocation, "org.freedesktop.DBus.Error.AccessDenied", "Denied");
      return;
    case CANCEL:
      g_cancellable_cancel (cancel);
      break;
    case OTHER:
      break;
    default:
      g_assert_not_reached ();
    }
  g_dbus_method_invocation_return_dbus_error (invocation, NAME ".Exception", "OTHER");
}

static void
completed (GObject *source, GAsyncResult *result, gpointer data)
{
  g_autoptr (GError) error = NULL;
  gboolean ok = nd_firewalld_ensure_wfd_zone_finish (ND_FIREWALLD (source), result, &error);
  g_assert_cmpint (ok, ==, scenario == ABSENT || scenario == SLOW);
  if (scenario == MISSING || scenario == EMPTY)
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
  else if (scenario == DENIED)
    g_assert_error (error, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED);
  else if (scenario == CANCEL)
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
  else if (scenario == OTHER)
    {
      g_assert_nonnull (error);
      g_assert_false (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND));
    }
  else
    g_assert_no_error (error);
  g_main_loop_quit (data);
}

static void
check_zone (void)
{
  g_autoptr (GTestDBus) bus = g_test_dbus_new (G_TEST_DBUS_NONE);
  g_test_dbus_up (bus);
  g_assert_true (g_setenv ("DBUS_SYSTEM_BUS_ADDRESS", g_test_dbus_get_bus_address (bus), TRUE));
  g_autoptr (GError) error = NULL;
  g_autoptr (GDBusConnection) conn = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, &error);
  g_assert_no_error (error);
  guint filter = g_dbus_connection_add_filter (conn, observe, NULL, NULL);
  static const GDBusInterfaceVTable vtable = { .method_call = service };
  g_autoptr (GDBusNodeInfo) node = g_dbus_node_info_new_for_xml (
    "<node><interface name='" NAME ".zone'><method name='getZones'>"
    "<arg type='as' direction='out'/>"
    "</method></interface></node>", &error);
  g_assert_no_error (error);
  guint registration = g_dbus_connection_register_object (conn, PATH, node->interfaces[0],
                                                          &vtable, NULL, NULL, &error);
  g_assert_no_error (error);
  g_autoptr (NdFirewalld) firewall = nd_firewalld_new ();
  g_autoptr (GMainLoop) loop = g_main_loop_new (NULL, FALSE);
  for (scenario = ABSENT; scenario <= CANCEL; scenario++)
    {
      if (scenario == SLOW)
        {
          g_autoptr (GVariant) reply = g_dbus_connection_call_sync (conn, "org.freedesktop.DBus",
            "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
            g_variant_new ("(su)", NAME, 0u), G_VARIANT_TYPE ("(u)"), 0, 3000, NULL, &error);
          g_assert_no_error (error);
        }
      cancel = g_cancellable_new ();
      nd_firewalld_ensure_wfd_zone (firewall, cancel, completed, loop);
      g_main_loop_run (loop);
      g_clear_object (&cancel);
      g_assert_cmpuint (calls, ==, scenario);
      g_assert_cmpint (g_atomic_int_get (&requests), ==, (gint) scenario + 1);
    }
  g_dbus_connection_unregister_object (conn, registration);
  g_dbus_connection_remove_filter (conn, filter);
  g_dbus_connection_close_sync (conn, NULL, NULL);
  g_clear_object (&conn);
  g_test_dbus_down (bus);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/firewalld/private-bus", check_zone);
  return g_test_run ();
}
