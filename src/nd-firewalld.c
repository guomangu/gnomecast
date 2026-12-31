#include <gio/gio.h>
#include "nd-firewalld.h"

#define FIREWALLD_NAME "org.fedoraproject.FirewallD1"
#define FIREWALLD_PATH "/org/fedoraproject/FirewallD1"

#define ZONE_TYPE "(sssbsasa(ss)asba(ssss)asasasasa(ss)b)"

struct _NdFirewalld
{
  GObject parent_instance;
};

G_DEFINE_TYPE (NdFirewalld, nd_firewalld, G_TYPE_OBJECT)

NdFirewalld *
nd_firewalld_new (void)
{
  return g_object_new (ND_TYPE_FIREWALLD, NULL);
}

static void
nd_firewalld_finalize (GObject *object)
{
  G_OBJECT_CLASS (nd_firewalld_parent_class)->finalize (object);
}

static void
nd_firewalld_class_init (NdFirewalldClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = nd_firewalld_finalize;
}

static void
nd_firewalld_init (NdFirewalld *self)
{
}

static void
get_zone_settings_cb (GObject *source_object, GAsyncResult *res, gpointer user_data)
{
  g_autoptr (GTask) task = G_TASK (user_data);
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) value =
    g_dbus_connection_call_finish (G_DBUS_CONNECTION (source_object), res, &error);

  /* As upstream, do not require firewalld on systems without the service. */
  if (value || g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN))
    {
      g_task_return_boolean (task, TRUE);
      return;
    }

  g_autofree gchar *remote = g_dbus_error_get_remote_error (error);
  if (g_strcmp0 (remote, FIREWALLD_NAME ".Exception") == 0)
    {
      g_dbus_error_strip_remote_error (error);
      if (g_str_has_prefix (error->message, "INVALID_ZONE:") ||
          g_str_equal (error->message, "INVALID_ZONE"))
        {
          g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                                   "Missing firewalld zone %s", ND_WFD_ZONE);
          return;
        }
    }
  g_task_return_error (task, g_steal_pointer (&error));
}

static void
system_bus_ready (GObject *source_object, GAsyncResult *res, gpointer user_data)
{
  g_autoptr (GTask) task = G_TASK (user_data);
  g_autoptr (GError) error = NULL;
  g_autoptr (GDBusConnection) connection = g_bus_get_finish (res, &error);

  if (!connection)
    {
      /* A missing bus socket is not a missing firewall zone. */
      if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
        g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_FAILED,
                                 "System bus unavailable");
      else
        g_task_return_error (task, g_steal_pointer (&error));
      return;
    }

  g_dbus_connection_call (connection, FIREWALLD_NAME, FIREWALLD_PATH, FIREWALLD_NAME,
                          "getZoneSettings", g_variant_new ("(s)", ND_WFD_ZONE),
                          G_VARIANT_TYPE ("(" ZONE_TYPE ")"), G_DBUS_CALL_FLAGS_NONE,
                          25000, g_task_get_cancellable (task),
                          get_zone_settings_cb, g_object_ref (task));
}

void
nd_firewalld_ensure_wfd_zone (NdFirewalld        *self,
                              GCancellable       *cancellable,
                              GAsyncReadyCallback callback,
                              gpointer            user_data)
{
  GTask *task = g_task_new (self, cancellable, callback, user_data);
  g_bus_get (G_BUS_TYPE_SYSTEM, cancellable, system_bus_ready, task);
}

gboolean
nd_firewalld_ensure_wfd_zone_finish (NdFirewalld  *self,
                                     GAsyncResult *res,
                                     GError      **error)
{
  return g_task_propagate_boolean (G_TASK (res), error);
}
