/* nd-wfd-p2p-sink.c
 *
 * Copyright 2018 Benjamin Berg <bberg@redhat.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "gnome-network-displays-config.h"
#include <string.h>
#include <net/if.h>
#include "nd-p2p-interface.h"
#include <sys/socket.h>
#include "nd-client-event.h"
#include "nd-enum-types.h"
#include "nd-firewalld.h"
#include "nd-uri-helpers.h"
#include "nd-wfd-p2p-sink.h"
#include "wfd/wfd-client.h"
#include "wfd/wfd-server.h"

struct _NdWFDP2PSink
{
  GObject             parent_instance;

  NdSinkState         state;

  GCancellable       *cancellable;
  gboolean            stopping;
  gboolean            economy;
  gboolean            software;

  NMClient           *nm_client;
  NMDevice           *nm_device;
  NMWifiP2PPeer      *nm_peer;
  NMActiveConnection *nm_ac;
  gboolean            observed_link;
  guint               failure_idle;
  guint               group_poll;
  GHashTable         *interfaces_before;
  GHashTable         *interfaces_seen;
  char               *p2p_pattern;
  char               *p2p_group;
  char               *device_path;
  char               *peer_path;
  char               *peer_address;
  char               *ipv4;

  gchar              *uuid;

  GtkStringList      *missing_video_codec;
  GtkStringList      *missing_audio_codec;
  char               *missing_firewall_zone;
  const char         *p2p_error;
  const char         *p2p_phase;

  WfdServer          *server;
  WfdClient          *wfd_client;
  guint               server_source_id;
};

enum {
  PROP_CLIENT = 1,
  PROP_DEVICE,
  PROP_PEER,
  PROP_P2P_ERROR,
  PROP_P2P_PHASE,
  PROP_P2P_PATTERN,
  PROP_P2P_GROUP,

  PROP_UUID,
  PROP_DISPLAY_NAME,
  PROP_MATCHES,
  PROP_PRIORITY,
  PROP_STATE,
  PROP_PROTOCOL,
  PROP_MISSING_VIDEO_CODEC,
  PROP_MISSING_AUDIO_CODEC,
  PROP_MISSING_FIREWALL_ZONE,

  PROP_LAST = PROP_UUID,
};

const static NdSinkProtocol protocol = ND_SINK_PROTOCOL_WFD_P2P;

static void nd_wfd_p2p_sink_sink_iface_init (NdSinkIface *iface);
static NdSink * nd_wfd_p2p_sink_sink_start_stream (NdSink *sink);
static void nd_wfd_p2p_sink_sink_stop_stream (NdSink *sink);
static gchar * nd_wfd_p2p_sink_sink_to_uri (NdSink *sink);

static void nd_wfd_p2p_sink_sink_stop_stream_int (NdWFDP2PSink *self);


G_DEFINE_TYPE_EXTENDED (NdWFDP2PSink, nd_wfd_p2p_sink, G_TYPE_OBJECT, 0,
                        G_IMPLEMENT_INTERFACE (ND_TYPE_SINK,
                                               nd_wfd_p2p_sink_sink_iface_init);
                       )

static GParamSpec * props[PROP_LAST] = { NULL, };


/* Each start owns a distinct cancellable. Keeping that token alive prevents
 * pointer reuse without retaining a sink after the user closes the session. */
typedef struct
{
  GWeakRef owner;
  GCancellable *token;
} P2PAttempt;

static P2PAttempt *
attempt_new (NdWFDP2PSink *self)
{
  P2PAttempt *attempt = g_new0 (P2PAttempt, 1);
  g_weak_ref_init (&attempt->owner, self);
  attempt->token = g_object_ref (self->cancellable);
  return attempt;
}

static void
attempt_free (P2PAttempt *attempt)
{
  g_weak_ref_clear (&attempt->owner);
  g_object_unref (attempt->token);
  g_free (attempt);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC (P2PAttempt, attempt_free)

static gboolean
attempt_current (P2PAttempt *attempt, NdWFDP2PSink *self, NdSinkState state)
{
  return self && self->cancellable == attempt->token && self->state == state &&
         !self->stopping && !g_cancellable_is_cancelled (attempt->token);
}

static GHashTable *
interface_snapshot (void)
{
  struct if_nameindex *names = if_nameindex ();
  if (!names)
    return NULL;
  GHashTable *snapshot = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  for (struct if_nameindex *entry = names; entry->if_index && entry->if_name; entry++)
    g_hash_table_add (snapshot, g_strdup (entry->if_name));
  if_freenameindex (names);
  return snapshot;
}

static void
stop_group_poll (NdWFDP2PSink *self)
{
  g_clear_handle_id (&self->group_poll, g_source_remove);
  g_clear_pointer (&self->interfaces_before, g_hash_table_unref);
  g_clear_pointer (&self->interfaces_seen, g_hash_table_unref);
}

static void
observe_group (NdWFDP2PSink *self)
{
  if (!self->interfaces_before || self->stopping || self->state != ND_SINK_STATE_WAIT_P2P)
    return;

  g_autoptr(GHashTable) now = interface_snapshot ();
  if (!now)
    return;

  /* A transient second candidate still makes a name-only inference unsafe.
   * Only a current NM IP interface can disambiguate these observations. */
  GHashTableIter iter;
  gpointer name;
  g_hash_table_iter_init (&iter, now);
  while (g_hash_table_iter_next (&iter, &name, NULL))
    if (!g_hash_table_contains (self->interfaces_seen, name))
      g_hash_table_add (self->interfaces_seen, g_strdup (name));

  const char *ip_iface = NULL;
  if (self->nm_ac && nm_device_get_active_connection (self->nm_device) == self->nm_ac)
    ip_iface = nm_device_get_ip_iface (self->nm_device);

  g_autofree char *group = nd_p2p_group (nm_device_get_iface (self->nm_device), ip_iface,
                                         self->interfaces_before, self->interfaces_seen);
  /* The group can disappear before NM reports failure. Retain a prior
   * observation from this attempt, but never publish an unseen or now
   * ambiguous candidate merely because it appeared in an old snapshot. */
  if (group && !g_hash_table_contains (now, group) && g_strcmp0 (group, self->p2p_group))
    g_clear_pointer (&group, g_free);
  if (g_strcmp0 (group, self->p2p_group) != 0)
    {
      g_free (self->p2p_group);
      self->p2p_group = g_steal_pointer (&group);
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_P2P_GROUP]);
    }
}

static gboolean
poll_group (gpointer data)
{
  P2PAttempt *attempt = data;
  g_autoptr(NdWFDP2PSink) self = g_weak_ref_get (&attempt->owner);
  if (!attempt_current (attempt, self, ND_SINK_STATE_WAIT_P2P))
    return G_SOURCE_REMOVE;
  observe_group (self);
  return G_SOURCE_CONTINUE;
}

static void
peer_notify_cb (NdWFDP2PSink *self, GParamSpec *pspec, NMWifiP2PPeer *peer)
{
  /* TODO: Assumes the display name may have changed.
   *       This is obviously overly aggressive, on the other hand
   *       not really an issue. */
  g_object_notify (G_OBJECT (self), "display-name");
}

const char *
nd_wfd_p2p_phase_for_state (NMDeviceState state)
{
  switch (state)
    {
    case NM_DEVICE_STATE_NEED_AUTH:
      return "authorization";
    case NM_DEVICE_STATE_PREPARE:
      return "prepare";
    case NM_DEVICE_STATE_CONFIG:
      return "config";
    case NM_DEVICE_STATE_IP_CONFIG:
      return "ip-config";
    case NM_DEVICE_STATE_IP_CHECK:
    case NM_DEVICE_STATE_SECONDARIES:
      return "ip-check";
    case NM_DEVICE_STATE_ACTIVATED:
      return "activated";
    default:
      return NULL;
    }
}

const char *
nd_wfd_p2p_activation_error (const GError *error)
{
  if (g_error_matches (error, NM_MANAGER_ERROR, NM_MANAGER_ERROR_PERMISSION_DENIED) ||
      g_error_matches (error, NM_SETTINGS_ERROR, NM_SETTINGS_ERROR_PERMISSION_DENIED) ||
      g_error_matches (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED) ||
      g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_AUTH_FAILED) ||
      g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED))
    return "activation-denied";
  return "activation";
}

static void
activation_failed (NdWFDP2PSink *self, const char *reason)
{
  nd_wfd_p2p_sink_sink_stop_stream_int (self);
  self->p2p_error = reason;
  self->state = ND_SINK_STATE_ERROR;
  g_object_notify (G_OBJECT (self), "state");
}

/* Read a reason only for a terminal state on this activation. In
 * particular, CONFIG by itself does not prove a supplicant timeout. */
static const char *
link_error (NdWFDP2PSink *self, NMActiveConnection *current, NMDeviceState state)
{
  if ((current == self->nm_ac || (!current && self->observed_link)) &&
      (state == NM_DEVICE_STATE_FAILED || state == NM_DEVICE_STATE_DISCONNECTED ||
       state == NM_DEVICE_STATE_DEACTIVATING))
    {
      switch (nm_device_get_state_reason (self->nm_device))
        {
        case NM_DEVICE_STATE_REASON_SUPPLICANT_TIMEOUT:
          return "supplicant-timeout";
        case NM_DEVICE_STATE_REASON_SUPPLICANT_CONFIG_FAILED:
        case NM_DEVICE_STATE_REASON_SUPPLICANT_FAILED:
        case NM_DEVICE_STATE_REASON_SUPPLICANT_DISCONNECT:
          return "config-failed";
        case NM_DEVICE_STATE_REASON_IP_CONFIG_UNAVAILABLE:
        case NM_DEVICE_STATE_REASON_IP_CONFIG_EXPIRED:
        case NM_DEVICE_STATE_REASON_DHCP_START_FAILED:
        case NM_DEVICE_STATE_REASON_DHCP_ERROR:
        case NM_DEVICE_STATE_REASON_DHCP_FAILED:
          return "ip-failed";
        default:
          break;
        }
    }
  return NULL;
}

static const char *
phase_error (NdWFDP2PSink *self)
{
  if (g_strcmp0 (self->p2p_phase, "config") == 0)
    return "config-failed";
  if (g_strcmp0 (self->p2p_phase, "ip-config") == 0 ||
      g_strcmp0 (self->p2p_phase, "ip-check") == 0)
    return "ip-failed";
  return "activation";
}

/* NM can detach the connection before delivering the device failure.
 * Give queued notifications one main-loop turn without delaying user stop. */
static gboolean
finish_link_failure (gpointer data)
{
  P2PAttempt *attempt = data;
  g_autoptr(NdWFDP2PSink) self = g_weak_ref_get (&attempt->owner);
  if (!attempt_current (attempt, self, ND_SINK_STATE_WAIT_P2P))
    return G_SOURCE_REMOVE;
  self->failure_idle = 0;
  NMActiveConnection *current = nm_device_get_active_connection (self->nm_device);
  const char *reason = link_error (self, current, nm_device_get_state (self->nm_device));
  activation_failed (self, reason ? reason : phase_error (self));
  return G_SOURCE_REMOVE;
}

static void start_rtsp (NdWFDP2PSink *sink, const char *address);

/* NM reports an activation object before association and DHCP complete.
 * Re-read both objects on every notification, independent of signal order. */
static void
activation_changed (NdWFDP2PSink *self, GParamSpec *pspec, GObject *sender)
{
  if (self->stopping || !self->nm_ac ||
      (sender != G_OBJECT (self->nm_device) && sender != G_OBJECT (self->nm_ac)))
    return;

  g_autoptr(NdWFDP2PSink) guard = g_object_ref (self);
  NMActiveConnection *current = nm_device_get_active_connection (self->nm_device);
  NMActiveConnectionState active = nm_active_connection_get_state (self->nm_ac);
  NMDeviceState state = nm_device_get_state (self->nm_device);
  gboolean waiting = self->state == ND_SINK_STATE_WAIT_P2P;

  if (active == NM_ACTIVE_CONNECTION_STATE_DEACTIVATING ||
      active == NM_ACTIVE_CONNECTION_STATE_DEACTIVATED ||
      ((!waiting || self->observed_link) && current != self->nm_ac) ||
      (current == self->nm_ac && state == NM_DEVICE_STATE_FAILED) ||
      (self->observed_link && (state == NM_DEVICE_STATE_DEACTIVATING ||
                               state == NM_DEVICE_STATE_DISCONNECTED)) ||
      self->failure_idle)
    {
      if (!waiting)
        {
          activation_failed (self, "disconnected");
          return;
        }

      const char *reason = link_error (self, current, state);
      if (reason || state == NM_DEVICE_STATE_FAILED ||
          (current && current != self->nm_ac) || self->server)
        activation_failed (self, reason ? reason : phase_error (self));
      else if (!self->failure_idle)
        self->failure_idle = g_idle_add_full (G_PRIORITY_DEFAULT_IDLE, finish_link_failure,
                                             attempt_new (self), (GDestroyNotify) attempt_free);
      return;
    }
  if (!waiting || current != self->nm_ac || self->server)
    return;

  g_autoptr(P2PAttempt) attempt = attempt_new (self);
  observe_group (self);
  if (!attempt_current (attempt, self, ND_SINK_STATE_WAIT_P2P) || self->server)
    return;
  const char *phase = nd_wfd_p2p_phase_for_state (state);
  if (phase)
    self->observed_link = TRUE;
  g_autofree char *address = NULL;
  if (state == NM_DEVICE_STATE_ACTIVATED)
    {
      NMIPConfig *config = nm_active_connection_get_ip4_config (self->nm_ac);
      GPtrArray *addresses = config ? nm_ip_config_get_addresses (config) : NULL;
      if (active == NM_ACTIVE_CONNECTION_STATE_ACTIVATED && addresses && addresses->len)
        {
          const char *ip = nm_ip_address_get_address (g_ptr_array_index (addresses, 0));
          g_autoptr(GInetAddress) parsed = ip ? g_inet_address_new_from_string (ip) : NULL;
          if (parsed && g_inet_address_get_family (parsed) == G_SOCKET_FAMILY_IPV4 &&
              !g_inet_address_get_is_any (parsed) && !g_inet_address_get_is_loopback (parsed) &&
              !g_inet_address_get_is_multicast (parsed))
            address = g_strdup (ip);
        }
      if (!address)
        phase = "ip-check";
    }

  if (phase && g_strcmp0 (phase, self->p2p_phase) != 0)
    {
      self->p2p_phase = phase;
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_P2P_PHASE]);
    }
  if (address && attempt_current (attempt, self, ND_SINK_STATE_WAIT_P2P) &&
      !self->failure_idle && !self->server && self->nm_ac == nm_device_get_active_connection (self->nm_device) &&
      nm_active_connection_get_state (self->nm_ac) == NM_ACTIVE_CONNECTION_STATE_ACTIVATED &&
      nm_device_get_state (self->nm_device) == NM_DEVICE_STATE_ACTIVATED)
    start_rtsp (self, address);
}

static void
nd_wfd_p2p_sink_get_property (GObject    *object,
                              guint       prop_id,
                              GValue     *value,
                              GParamSpec *pspec)
{
  NdWFDP2PSink *sink = ND_WFD_P2P_SINK (object);

  switch (prop_id)
    {
    case PROP_CLIENT:
      g_value_set_object (value, sink->nm_client);
      break;

    case PROP_DEVICE:
      g_value_set_object (value, sink->nm_device);
      break;

    case PROP_PEER:
      g_value_set_object (value, sink->nm_peer);
      break;

    case PROP_UUID:
      g_value_set_string (value, sink->uuid);
      break;

    case PROP_DISPLAY_NAME:
      g_object_get_property (G_OBJECT (sink->nm_peer), "name", value);
      break;

    case PROP_MATCHES:
      {
        g_autoptr(GPtrArray) res = NULL;
        const char *hw_addr;
        res = g_ptr_array_new_with_free_func (g_free);

        /* Should not usually happen, but it can if something is holding on
         * to the sink. So guard against NULL being returned if the peer
         * object is not valid anymore. */
        hw_addr = nm_wifi_p2p_peer_get_hw_address (sink->nm_peer);
        if (hw_addr)
          {
            gchar *addr = g_utf8_strup (hw_addr, -1);
            g_debug ("NdWFDP2PSink: Adding P2P MAC %s to match list", addr);
            g_ptr_array_add (res, addr);
          }

        g_value_take_boxed (value, g_steal_pointer (&res));
        break;
      }

    case PROP_PRIORITY:
      g_value_set_int (value, 100);
      break;

    case PROP_STATE:
      g_value_set_enum (value, sink->state);
      break;

    case PROP_PROTOCOL:
      g_value_set_enum (value, protocol);
      break;

    case PROP_MISSING_VIDEO_CODEC:
      g_value_set_object (value, sink->missing_video_codec);
      break;

    case PROP_MISSING_AUDIO_CODEC:
      g_value_set_object (value, sink->missing_audio_codec);
      break;

    case PROP_P2P_GROUP:
      g_value_set_string (value, sink->p2p_group);
      break;

    case PROP_P2P_PATTERN:
      g_value_set_string (value, sink->p2p_pattern);
      break;

    case PROP_P2P_PHASE:
      g_value_set_string (value, (sink->state == ND_SINK_STATE_WAIT_P2P || sink->state == ND_SINK_STATE_ERROR) ? sink->p2p_phase : NULL);
      break;

    case PROP_P2P_ERROR:
      g_value_set_string (value, sink->state == ND_SINK_STATE_ERROR ? sink->p2p_error : NULL);
      break;

    case PROP_MISSING_FIREWALL_ZONE:
      g_value_set_string (value, sink->missing_firewall_zone);
      break;

    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}

static void
nd_wfd_p2p_sink_set_property (GObject      *object,
                              guint         prop_id,
                              const GValue *value,
                              GParamSpec   *pspec)
{
  NdWFDP2PSink *sink = ND_WFD_P2P_SINK (object);

  switch (prop_id)
    {
    case PROP_CLIENT:
      g_assert (sink->nm_client == NULL);
      sink->nm_client = g_value_dup_object (value);
      break;

    case PROP_DEVICE:
      g_assert (sink->nm_device == NULL);
      sink->nm_device = g_value_dup_object (value);

      /* Construct-only properties are set to NULL when omitted. */
      if (sink->nm_device)
        {
          sink->p2p_pattern = nd_p2p_pattern (nm_device_get_iface (sink->nm_device));
          g_signal_connect_object (sink->nm_device, "notify::ip-interface",
                                   G_CALLBACK (activation_changed), sink, G_CONNECT_SWAPPED);
          g_signal_connect_object (sink->nm_device, "notify::" NM_DEVICE_ACTIVE_CONNECTION,
                                   G_CALLBACK (activation_changed), sink, G_CONNECT_SWAPPED);
          g_signal_connect_object (sink->nm_device, "notify::state-reason",
                                   G_CALLBACK (activation_changed), sink, G_CONNECT_SWAPPED);
          g_signal_connect_object (sink->nm_device, "notify::" NM_DEVICE_STATE,
                                   G_CALLBACK (activation_changed), sink, G_CONNECT_SWAPPED);
        }
      break;

    case PROP_PEER:
      g_assert (sink->nm_peer == NULL);
      sink->nm_peer = g_value_dup_object (value);

      if (sink->nm_peer)
        g_signal_connect_object (sink->nm_peer,
                                 "notify",
                                 (GCallback) peer_notify_cb,
                                 sink,
                                 G_CONNECT_SWAPPED);
      break;

    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}

void
nd_wfd_p2p_sink_finalize (GObject *object)
{
  NdWFDP2PSink *sink = ND_WFD_P2P_SINK (object);

  nd_wfd_p2p_sink_sink_stop_stream_int (sink);

  g_cancellable_cancel (sink->cancellable);
  g_clear_object (&sink->cancellable);

  g_clear_object (&sink->nm_client);
  g_clear_object (&sink->nm_device);
  g_clear_object (&sink->nm_peer);
  g_free (sink->device_path);
  g_free (sink->peer_path);
  g_free (sink->peer_address);
  g_free (sink->ipv4);
  g_free (sink->p2p_pattern);
  g_free (sink->p2p_group);
  g_clear_pointer (&sink->uuid, g_free);

  g_clear_object (&sink->missing_video_codec);
  g_clear_object (&sink->missing_audio_codec);
  g_clear_pointer (&sink->missing_firewall_zone, g_free);

  G_OBJECT_CLASS (nd_wfd_p2p_sink_parent_class)->finalize (object);
}

static void
nd_wfd_p2p_sink_class_init (NdWFDP2PSinkClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = nd_wfd_p2p_sink_get_property;
  object_class->set_property = nd_wfd_p2p_sink_set_property;
  object_class->finalize = nd_wfd_p2p_sink_finalize;

  props[PROP_CLIENT] =
    g_param_spec_object ("client", "Client",
                         "The NMClient used to find the sink.",
                         NM_TYPE_CLIENT,
                         G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);

  props[PROP_DEVICE] =
    g_param_spec_object ("device", "Device",
                         "The NMDevice the sink was found on.",
                         NM_TYPE_DEVICE,
                         G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);

  props[PROP_PEER] =
    g_param_spec_object ("peer", "Peer",
                         "The NMP2PPeer for this sink.",
                         NM_TYPE_WIFI_P2P_PEER,
                         G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);

  /* Read alongside state. Never expose remote error strings or addresses. */
  props[PROP_P2P_PATTERN] =
    g_param_spec_string ("p2p-pattern", "P2P pattern", "Expected Wi-Fi Direct group name pattern",
                         NULL, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_P2P_GROUP] =
    g_param_spec_string ("p2p-group", "P2P group", "Observed Wi-Fi Direct group interface",
                         NULL, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_P2P_PHASE] =
    g_param_spec_string ("p2p-phase", "P2P phase", "Current Wi-Fi Direct activation phase",
                         NULL, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  props[PROP_P2P_ERROR] =
    g_param_spec_string ("p2p-error", "P2P error", "Reason for the current Wi-Fi Direct failure",
                         NULL, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
  g_object_class_install_properties (object_class, PROP_LAST, props);

  g_object_class_override_property (object_class, PROP_UUID, "uuid");
  g_object_class_override_property (object_class, PROP_DISPLAY_NAME, "display-name");
  g_object_class_override_property (object_class, PROP_MATCHES, "matches");
  g_object_class_override_property (object_class, PROP_PRIORITY, "priority");
  g_object_class_override_property (object_class, PROP_STATE, "state");
  g_object_class_override_property (object_class, PROP_PROTOCOL, "protocol");
  g_object_class_override_property (object_class, PROP_MISSING_VIDEO_CODEC, "missing-video-codec");
  g_object_class_override_property (object_class, PROP_MISSING_AUDIO_CODEC, "missing-audio-codec");
  g_object_class_override_property (object_class, PROP_MISSING_FIREWALL_ZONE, "missing-firewall-zone");
}

static void
nd_wfd_p2p_sink_init (NdWFDP2PSink *sink)
{
  sink->uuid = g_uuid_string_random ();
  sink->state = ND_SINK_STATE_DISCONNECTED;
  sink->cancellable = g_cancellable_new ();
}

static gchar *
nd_wfd_p2p_sink_sink_to_uri (NdSink *sink)
{
  NdWFDP2PSink *self = ND_WFD_P2P_SINK (sink);
  g_autoptr(GHashTable) params = g_hash_table_new_full (g_str_hash, g_str_equal, NULL, g_free);

  /* protocol */
  g_hash_table_insert (params, "protocol", g_strdup_printf ("%d", protocol));

  /* device */
  const gchar *device_path = nm_object_get_path ((NMObject *) self->nm_device);
  g_hash_table_insert (params, "device", g_strdup (device_path));

  /* peer */
  const gchar *peer_path = nm_object_get_path ((NMObject *) self->nm_peer);
  g_hash_table_insert (params, "peer", g_strdup (peer_path));

  return nd_uri_helpers_generate_uri (params);
}

/******************************************************************
* NdSink interface implementation
******************************************************************/

static void
nd_wfd_p2p_sink_sink_iface_init (NdSinkIface *iface)
{
  iface->start_stream = nd_wfd_p2p_sink_sink_start_stream;
  iface->stop_stream = nd_wfd_p2p_sink_sink_stop_stream;
  iface->to_uri = nd_wfd_p2p_sink_sink_to_uri;
}

static void
play_request_on_main (GObject *owner, GObject *client)
{
  NdWFDP2PSink *sink = ND_WFD_P2P_SINK (owner);

  if (sink->wfd_client != WFD_CLIENT (client))
    {
      g_debug ("NdWfdP2PSink: Ignoring play request from a stale client");
      return;
    }

  if (sink->state != ND_SINK_STATE_WAIT_STREAMING)
    {
      g_debug ("NdWfdP2PSink: Ignoring play request in state %d", sink->state);
      return;
    }

  g_debug ("NdWfdP2PSink: Got play request from client");

  g_object_set_data (owner, "nd-encoder", g_object_get_data (client, "nd-encoder"));
  sink->state = ND_SINK_STATE_STREAMING;
  g_object_notify (G_OBJECT (sink), "state");
}

static void
closed_on_main (GObject *owner, GObject *client)
{
  NdWFDP2PSink *sink = ND_WFD_P2P_SINK (owner);

  if (sink->wfd_client != WFD_CLIENT (client))
    {
      g_debug ("NdWfdP2PSink: Ignoring close of a stale client");
      return;
    }

  if (sink->state == ND_SINK_STATE_DISCONNECTED)
    return;

  g_debug ("NdWfdP2PSink: Client closed the connection");

  /* The queued close holds this exact client alive. Copy only the
   * failure flag, never a pointer owned by the RTSP worker. */
  gboolean failed = g_object_get_data (client, "wfd-encoder-error") != NULL;
  nd_wfd_p2p_sink_sink_stop_stream_int (sink);
  g_object_set_data (owner, "wfd-encoder-error", failed ? GINT_TO_POINTER (1) : NULL);
  sink->state = failed ? ND_SINK_STATE_ERROR : ND_SINK_STATE_DISCONNECTED;
  g_object_notify (owner, "state");
}

static void
watch_client (NdWFDP2PSink *sink, WfdClient *client)
{
  sink->wfd_client = g_object_ref (client);

  nd_client_event_connect (G_OBJECT (client), "play-request", G_OBJECT (sink), play_request_on_main);
  nd_client_event_connect (G_OBJECT (client), "closed", G_OBJECT (sink), closed_on_main);
}

static void
client_connected_cb (NdWFDP2PSink *sink, WfdClient *client, WfdServer *server)
{
  if (sink->server != server || sink->state != ND_SINK_STATE_WAIT_SOCKET || sink->stopping)
    return;

  g_debug ("NdWfdP2PSink: Got client connection");

  g_signal_handlers_disconnect_by_func (sink->server, client_connected_cb, sink);
  watch_client (sink, client);
  sink->state = ND_SINK_STATE_WAIT_STREAMING;
  g_object_notify (G_OBJECT (sink), "state");
}

static GstElement *
server_create_source_cb (NdWFDP2PSink *sink, WfdServer *server)
{
  GstElement *res = NULL;

  g_signal_emit_by_name (sink, "create-source", &res);

  return res;
}

static GstElement *
server_create_audio_source_cb (NdWFDP2PSink *sink, WfdServer *server)
{
  GstElement *res = NULL;

  g_signal_emit_by_name (sink, "create-audio-source", &res);

  return res;
}

static void
p2p_connected (GObject      *source_object,
               GAsyncResult *res,
               gpointer      user_data)
{
  g_autoptr(GError) error = NULL;
  g_autoptr(P2PAttempt) attempt = user_data;
  g_autoptr(NdWFDP2PSink) sink = g_weak_ref_get (&attempt->owner);
  NMActiveConnection *ac = NULL;
  g_debug ("NdWfdP2PSink: Got P2P connection");

  ac = nm_client_add_and_activate_connection2_finish (NM_CLIENT (source_object), res, NULL, &error);
  if (!attempt_current (attempt, sink, ND_SINK_STATE_WAIT_P2P))
    {
      /* Only undo the connection created by this request. Disconnecting
       * the device could destroy a newer activation on the same radio. */
      if (ac && (!sink || sink->nm_ac != ac))
        nm_client_deactivate_connection_async (NM_CLIENT (source_object), ac, NULL, NULL, NULL);
      g_clear_object (&ac);
      return;
    }
  if (!ac || sink->server)
    {
      if (ac)
        nm_client_deactivate_connection_async (NM_CLIENT (source_object), ac, NULL, NULL, NULL);
      g_clear_object (&ac);
      nd_wfd_p2p_sink_sink_stop_stream_int (sink);
      sink->p2p_error = nd_wfd_p2p_activation_error (error);
      sink->state = ND_SINK_STATE_ERROR;
      g_object_notify (G_OBJECT (sink), "state");
      return;
    }

  sink->nm_ac = ac;
  g_signal_connect_object (ac, "notify::state", G_CALLBACK (activation_changed), sink, G_CONNECT_SWAPPED);
  g_signal_connect_object (ac, "notify::ip4-config", G_CALLBACK (activation_changed), sink, G_CONNECT_SWAPPED);
  activation_changed (sink, NULL, G_OBJECT (ac));
}

static void
start_rtsp (NdWFDP2PSink *sink, const char *address)
{
  g_autoptr(P2PAttempt) attempt = attempt_new (sink);
  g_auto(GStrv) missing_video = NULL;
  g_auto(GStrv) missing_audio = NULL;
  gboolean have_wfd_codecs;

  sink->server = wfd_server_new ();
  g_object_set_data (G_OBJECT (sink->server), "nd-economy", GINT_TO_POINTER (sink->economy));
  g_object_set_data (G_OBJECT (sink->server), "nd-software", GINT_TO_POINTER (sink->software));

  have_wfd_codecs = wfd_server_lookup_encoders (sink->server,
                                                &missing_video,
                                                &missing_audio);

  g_clear_object (&sink->missing_video_codec);
  g_clear_object (&sink->missing_audio_codec);

  sink->missing_video_codec = gtk_string_list_new ((const char *const *) missing_video);
  sink->missing_audio_codec = gtk_string_list_new ((const char *const *) missing_audio);

  g_object_notify (G_OBJECT (sink), "missing-video-codec");
  if (!attempt_current (attempt, sink, ND_SINK_STATE_WAIT_P2P))
    return;
  g_object_notify (G_OBJECT (sink), "missing-audio-codec");

  if (!attempt_current (attempt, sink, ND_SINK_STATE_WAIT_P2P))
    return;
  if (!have_wfd_codecs)
    {
      nd_wfd_p2p_sink_sink_stop_stream_int (sink);
      sink->state = ND_SINK_STATE_ERROR;
      g_object_notify (G_OBJECT (sink), "state");

      return;
    }

  gst_rtsp_server_set_address (GST_RTSP_SERVER (sink->server), address);
  sink->server_source_id = gst_rtsp_server_attach (GST_RTSP_SERVER (sink->server), NULL);

  if (sink->server_source_id == 0)
    {
      nd_wfd_p2p_sink_sink_stop_stream_int (sink);
      sink->p2p_error = "server";
      sink->state = ND_SINK_STATE_ERROR;
      g_object_notify (G_OBJECT (sink), "state");
      return;
    }

  g_signal_connect_object (sink->server,
                           "client-connected",
                           (GCallback) client_connected_cb,
                           sink,
                           G_CONNECT_SWAPPED);

  g_signal_connect_object (sink->server,
                           "create-source",
                           (GCallback) server_create_source_cb,
                           sink,
                           G_CONNECT_SWAPPED);

  g_signal_connect_object (sink->server,
                           "create-audio-source",
                           (GCallback) server_create_audio_source_cb,
                           sink,
                           G_CONNECT_SWAPPED);

  stop_group_poll (sink);
  sink->state = ND_SINK_STATE_WAIT_SOCKET;
  g_object_notify (G_OBJECT (sink), "state");
}

/* Device Information can arrive as the raw six-byte body (Fire TV)
 * or inside the WFD subelement list. Availability changes during setup.
 * Only the device role is relevant here: reject source-only endpoints. */
static gboolean
receiver_ies (GBytes *ies)
{
  if (!ies)
    return FALSE;
  gsize size;
  const guint8 *data = g_bytes_get_data (ies, &size);
  if (size == 6)
    return (data[1] & 3) != 0;

  gboolean found = FALSE;
  while (size > 0)
    {
      if (size < 3)
        return FALSE;
      gsize len = ((gsize) data[1] << 8) | data[2];
      if (len > size - 3)
        return FALSE;
      if (data[0] == 0)
        {
          if (found || len != 6 || (data[4] & 3) == 0)
            return FALSE;
          found = TRUE;
        }
      data += len + 3;
      size -= len + 3;
    }
  return found;
}

static void
remember_peer (NdWFDP2PSink *self)
{
  if (!self->nm_device || !self->nm_peer)
    return;
  self->device_path = g_strdup (nm_object_get_path ((NMObject *) self->nm_device));
  self->peer_path = g_strdup (nm_object_get_path ((NMObject *) self->nm_peer));
  self->peer_address = g_strdup (nm_wifi_p2p_peer_get_hw_address (self->nm_peer));
}

static gboolean
peer_current (NdWFDP2PSink *self)
{
  if (!self->nm_client || !self->nm_device || !self->nm_peer ||
      !self->device_path || !self->peer_path || !self->peer_address ||
      !g_variant_is_object_path (self->device_path) || !g_variant_is_object_path (self->peer_path) ||
      !NM_IS_DEVICE_WIFI_P2P (self->nm_device) ||
      g_strcmp0 (self->device_path, nm_object_get_path ((NMObject *) self->nm_device)) ||
      g_strcmp0 (self->peer_path, nm_object_get_path ((NMObject *) self->nm_peer)) ||
      nm_client_get_device_by_path (self->nm_client, self->device_path) != self->nm_device ||
      nm_device_wifi_p2p_get_peer_by_path ((NMDeviceWifiP2P *) self->nm_device, self->peer_path) != self->nm_peer)
    return FALSE;

  const char *address = nm_wifi_p2p_peer_get_hw_address (self->nm_peer);
  return address && nm_utils_hwaddr_valid (self->peer_address, 6) &&
         g_ascii_strcasecmp (self->peer_address, address) == 0 &&
         receiver_ies (nm_wifi_p2p_peer_get_wfd_ies (self->nm_peer));
}

/* Require canonical dotted decimal. Comparing the round trip excludes
 * shorthand, leading zeroes and IPv4-mapped IPv6 spellings. */
static gboolean
parse_ipv4 (const char *cidr, NMIPAddress **result)
{
  if (!cidr || strlen (cidr) > 18)
    return FALSE;
  const char *slash = strchr (cidr, '/');
  if (!slash || slash == cidr || !g_ascii_isdigit (slash[1]) || slash[1] == '0')
    return FALSE;
  char *end = NULL;
  guint64 prefix = g_ascii_strtoull (slash + 1, &end, 10);
  if (*end || prefix < 8 || prefix > 30)
    return FALSE;

  g_autofree char *host = g_strndup (cidr, slash - cidr);
  g_autoptr(GInetAddress) address = g_inet_address_new_from_string (host);
  if (!address || g_inet_address_get_family (address) != G_SOCKET_FAMILY_IPV4)
    return FALSE;
  g_autofree char *canonical = g_inet_address_to_string (address);
  if (!g_str_equal (host, canonical))
    return FALSE;

  const guint8 *octets = g_inet_address_to_bytes (address);
  if (!(octets[0] == 10 ||
        (octets[0] == 172 && octets[1] >= 16 && octets[1] <= 31 && prefix >= 12) ||
        (octets[0] == 192 && octets[1] == 168 && prefix >= 16)))
    return FALSE;

  guint32 ip;
  memcpy (&ip, octets, sizeof ip);
  guint32 hosts = G_MAXUINT32 >> prefix;
  guint32 number = GUINT32_FROM_BE (ip) & hosts;
  if (number == 0 || number == hosts)
    return FALSE;

  if (result)
    {
      *result = nm_ip_address_new (AF_INET, host, (guint) prefix, NULL);
      return *result != NULL;
    }
  return TRUE;
}

gboolean
nd_wfd_p2p_ipv4_valid (const char *cidr)
{
  return parse_ipv4 (cidr, NULL);
}

gboolean
nd_wfd_p2p_sink_set_ipv4 (NdWFDP2PSink *self, const char *cidr)
{
  if (!ND_IS_WFD_P2P_SINK (self) || self->stopping ||
      self->state != ND_SINK_STATE_DISCONNECTED || (cidr && !nd_wfd_p2p_ipv4_valid (cidr)))
    return FALSE;
  char *copy = g_strdup (cidr);
  g_free (self->ipv4);
  self->ipv4 = copy;
  return TRUE;
}

const char *
nd_wfd_p2p_sink_get_ipv4 (NdWFDP2PSink *self)
{
  return self->ipv4;
}

static void
firewall_ready (GObject      *source_object,
                GAsyncResult *res,
                gpointer      user_data)
{
  g_autoptr(GError) error = NULL;
  g_autoptr(NMConnection) connection = NULL;
  g_autoptr(GVariantBuilder) builder = NULL;
  g_autoptr(GBytes) wfd_ies = NULL;
  g_autoptr(P2PAttempt) attempt = user_data;
  g_autoptr(NdWFDP2PSink) self = g_weak_ref_get (&attempt->owner);
  g_autoptr(GVariant) options = NULL;
  NMSetting *general_setting;
  NMSetting *p2p_setting;
  NMSetting *ipv4_setting;
  NMSetting *ipv6_setting;
  gboolean firewall_ok;

  g_debug ("NdWfdP2PSink: Got firewall information");

  firewall_ok = nd_firewalld_ensure_wfd_zone_finish (ND_FIREWALLD (source_object), res, &error);
  if (!attempt_current (attempt, self, ND_SINK_STATE_ENSURE_FIREWALL))
    return;

  g_clear_pointer (&self->missing_firewall_zone, g_free);
  if (!firewall_ok)
    {
      if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT) ||
          g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_NO_REPLY) ||
          g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_TIMEOUT) ||
          g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_TIMED_OUT))
        self->p2p_error = "firewall-timeout";
      else if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED) ||
               g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED) ||
               g_error_matches (error, G_DBUS_ERROR, G_DBUS_ERROR_AUTH_FAILED))
        self->p2p_error = "firewall-denied";
      else
        self->p2p_error = NULL;
      self->missing_firewall_zone = g_strdup (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)
                                               ? ND_WFD_ZONE : "firewalld-check-failed");
      nd_wfd_p2p_sink_sink_stop_stream_int (self);
      self->state = ND_SINK_STATE_ERROR;
      g_object_freeze_notify (G_OBJECT (self));
      g_object_notify (G_OBJECT (self), "state");
      g_object_notify (G_OBJECT (self), "missing-firewall-zone");
      g_object_thaw_notify (G_OBJECT (self));
      return;
    }

  self->p2p_phase = "authorization";
  self->state = ND_SINK_STATE_WAIT_P2P;
  g_object_notify_by_pspec (G_OBJECT (self), props[PROP_P2P_PHASE]);
  if (!attempt_current (attempt, self, ND_SINK_STATE_WAIT_P2P))
    return;
  g_object_notify (G_OBJECT (self), "missing-firewall-zone");
  if (!attempt_current (attempt, self, ND_SINK_STATE_WAIT_P2P))
    return;
  g_object_notify (G_OBJECT (self), "state");
  if (!attempt_current (attempt, self, ND_SINK_STATE_WAIT_P2P))
    return;
  builder = g_variant_builder_new (G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add (builder, "{sv}", "bind-activation", g_variant_new_string ("dbus-client"));
  g_variant_builder_add (builder, "{sv}", "persist", g_variant_new_string ("volatile"));

  options = g_variant_ref_sink (g_variant_builder_end (builder));

  /* Static WFD IEs describing a source with the RTSP server on port 7236. */
  wfd_ies = g_bytes_new_static ("\x00\x00\x06\x00\x90\x1c\x44\x00\xc8", 9);

  connection = nm_simple_connection_new ();

  general_setting = nm_setting_connection_new ();
  nm_connection_add_setting (connection, general_setting);
  if (!nm_setting_connection_add_permission (NM_SETTING_CONNECTION (general_setting), "user", g_get_user_name (), NULL))
    {
      activation_failed (self, "activation-denied");
      return;
    }
  g_object_set (general_setting, NM_SETTING_CONNECTION_AUTOCONNECT, FALSE, NULL);
  g_object_set (general_setting, NM_SETTING_CONNECTION_ZONE, ND_WFD_ZONE, NULL);

  p2p_setting = nm_setting_wifi_p2p_new ();
  nm_connection_add_setting (connection, p2p_setting);
  g_object_set (p2p_setting, NM_SETTING_WIFI_P2P_WFD_IES, wfd_ies, NULL);

  /* No default route, including when the user supplies the local address. */
  ipv4_setting = nm_setting_ip4_config_new ();
  nm_connection_add_setting (connection, ipv4_setting);
  g_object_set (ipv4_setting,
                NM_SETTING_IP_CONFIG_METHOD, self->ipv4 ? NM_SETTING_IP4_CONFIG_METHOD_MANUAL
                                                        : NM_SETTING_IP4_CONFIG_METHOD_AUTO,
                NM_SETTING_IP_CONFIG_MAY_FAIL, FALSE,
                NM_SETTING_IP_CONFIG_NEVER_DEFAULT, TRUE,
                NULL);

  if (self->ipv4)
    {
      NMIPAddress *address = NULL;
      gboolean added = parse_ipv4 (self->ipv4, &address) &&
                       nm_setting_ip_config_add_address (NM_SETTING_IP_CONFIG (ipv4_setting), address);
      if (address)
        nm_ip_address_unref (address);
      if (!added)
        {
          activation_failed (self, "ip-failed");
          return;
        }
      g_object_set (ipv4_setting,
                    NM_SETTING_IP_CONFIG_IGNORE_AUTO_DNS, TRUE,
                    NM_SETTING_IP_CONFIG_IGNORE_AUTO_ROUTES, TRUE,
                    NULL);
    }

  /* A manual IPv4-only profile must not acquire IPv6 routes or DNS. */
  ipv6_setting = nm_setting_ip6_config_new ();
  nm_connection_add_setting (connection, ipv6_setting);
  g_object_set (ipv6_setting,
                NM_SETTING_IP_CONFIG_METHOD, self->ipv4 ? NM_SETTING_IP6_CONFIG_METHOD_DISABLED
                                                        : NM_SETTING_IP6_CONFIG_METHOD_AUTO,
                NM_SETTING_IP_CONFIG_NEVER_DEFAULT, TRUE,
                NM_SETTING_IP_CONFIG_MAY_FAIL, TRUE,
                NULL);

  /* The portal and firewall checks may have outlived a discovery cycle.
   * Never substitute an object reusing an earlier D-Bus path. */
  if (!peer_current (self))
    {
      activation_failed (self, "peer");
      return;
    }
  if (!self->p2p_pattern)
    self->p2p_pattern = nd_p2p_pattern (nm_device_get_iface (self->nm_device));
  self->interfaces_before = interface_snapshot ();
  if (self->interfaces_before)
    {
      self->interfaces_seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
      self->group_poll = g_timeout_add_full (G_PRIORITY_DEFAULT, 250, poll_group,
                                            attempt_new (self), (GDestroyNotify) attempt_free);
    }
  nm_client_add_and_activate_connection2 (self->nm_client,
                                          connection,
                                          self->nm_device,
                                          self->peer_path,
                                          options,
                                          /* Keep the reply so a late activation can be
                                           * deactivated by its own object, not by device. */
                                          NULL,
                                          p2p_connected,
                                          g_steal_pointer (&attempt));
}

static NdSink *
nd_wfd_p2p_sink_sink_start_stream (NdSink *sink)
{
  g_autoptr(NdFirewalld) firewalld = NULL;
  NdWFDP2PSink *self = ND_WFD_P2P_SINK (sink);

  if (self->stopping || self->state != ND_SINK_STATE_DISCONNECTED)
    return NULL;

  g_object_set_data (G_OBJECT (sink), "wfd-encoder-error", NULL);
  g_autoptr(NdWFDP2PSink) guard = g_object_ref (self);
  g_autoptr(P2PAttempt) attempt = attempt_new (self);
  g_clear_pointer (&self->missing_firewall_zone, g_free);

  self->economy = g_object_get_data (G_OBJECT (sink), "nd-economy") != NULL;
  self->software = g_object_get_data (G_OBJECT (sink), "nd-software") != NULL;
  self->p2p_error = NULL;
  self->p2p_phase = NULL;
  self->state = ND_SINK_STATE_ENSURE_FIREWALL;
  if (self->p2p_group)
    {
      g_clear_pointer (&self->p2p_group, g_free);
      g_object_notify_by_pspec (G_OBJECT (self), props[PROP_P2P_GROUP]);
      if (!attempt_current (attempt, self, ND_SINK_STATE_ENSURE_FIREWALL))
        return NULL;
    }
  g_object_notify (G_OBJECT (self), "missing-firewall-zone");
  if (!attempt_current (attempt, self, ND_SINK_STATE_ENSURE_FIREWALL))
    return NULL;
  g_object_notify (G_OBJECT (self), "state");

  if (!attempt_current (attempt, self, ND_SINK_STATE_ENSURE_FIREWALL))
    return NULL;
  firewalld = nd_firewalld_new ();
  nd_firewalld_ensure_wfd_zone (firewalld,
                                self->cancellable,
                                firewall_ready,
                                g_steal_pointer (&attempt));

  return g_object_ref (sink);
}

static void
nd_wfd_p2p_sink_sink_stop_stream_int (NdWFDP2PSink *self)
{
  if (self->stopping)
    return;
  self->stopping = TRUE;
  stop_group_poll (self);
  g_clear_handle_id (&self->failure_idle, g_source_remove);
  self->observed_link = FALSE;
  g_autoptr(GCancellable) old = g_steal_pointer (&self->cancellable);
  self->cancellable = g_cancellable_new ();
  g_cancellable_cancel (old);

  /* Destroy the server that is streaming. */
  if (self->server_source_id)
    {
      g_source_remove (self->server_source_id);
      self->server_source_id = 0;
    }

  if (self->wfd_client)
    {
      g_signal_handlers_disconnect_by_data (self->wfd_client, self);
      g_clear_object (&self->wfd_client);
    }

  /* Needs to protect against recursion. */
  if (self->server)
    {
      g_autoptr(WfdServer) server = NULL;

      server = g_steal_pointer (&self->server);
      g_signal_handlers_disconnect_by_data (server, self);
      wfd_server_purge (server);
    }

  /* And disconnect our active connection.
   * nm_ac will be unset if something else destroyed the connection already */
  if (self->nm_ac)
    {
      NMActiveConnection *ac = g_steal_pointer (&self->nm_ac);
      g_signal_handlers_disconnect_by_data (ac, self);
      nm_client_deactivate_connection_async (self->nm_client, ac, NULL, NULL, NULL);
      g_object_unref (ac);
    }
  self->stopping = FALSE;
}

static void
nd_wfd_p2p_sink_sink_stop_stream (NdSink *sink)
{
  NdWFDP2PSink *self = ND_WFD_P2P_SINK (sink);

  if (self->stopping || self->state == ND_SINK_STATE_DISCONNECTED)
    return;

  nd_wfd_p2p_sink_sink_stop_stream_int (self);

  g_object_set_data (G_OBJECT (self), "wfd-encoder-error", NULL);
  self->state = ND_SINK_STATE_DISCONNECTED;
  g_object_notify (G_OBJECT (self), "state");
}

/******************************************************************
* NdWFDP2PSink public functions
******************************************************************/

/**
 * nd_wfd_p2p_sink_get_client
 * @sink: a #NdWFDP2PSink
 *
 * Retrieve the #NMClient used to find the sink.
 *
 * Returns: (transfer none): The #NMClient
 */
NMClient *
nd_wfd_p2p_sink_get_client (NdWFDP2PSink * sink)
{
  return sink->nm_client;
}

/**
 * nd_wfd_p2p_sink_get_device
 * @sink: a #NdWFDP2PSink
 *
 * Retrieve the #NMDevice the sink was found on.
 *
 * Returns: (transfer none): The #NMDevice
 */
NMDevice *
nd_wfd_p2p_sink_get_device (NdWFDP2PSink * sink)
{
  return sink->nm_device;
}

/**
 * nd_wfd_p2p_sink_get_peer
 * @sink: a #NdWFDP2PSink
 *
 * Retrieve the #NMWifiP2PPeer the sink was found on.
 *
 * Returns: (transfer none): The #NMWifiP2PPeer
 */
NMWifiP2PPeer *
nd_wfd_p2p_sink_get_peer (NdWFDP2PSink * sink)
{
  return sink->nm_peer;
}

NdWFDP2PSink *
nd_wfd_p2p_sink_new (NMClient *client, NMDevice *device, NMWifiP2PPeer * peer)
{
  NdWFDP2PSink *self = g_object_new (ND_TYPE_WFD_P2P_SINK,
                       "client", client,
                       "device", device,
                       "peer", peer,
                       NULL);
  remember_peer (self);
  return self;
}

/**
 * nd_wfd_p2p_sink_from_uri
 * @uri: a URI string
 *
 * Construct a #NdWFDP2PSink using the information encoded in the URI string
 *
 * Returns: The newly constructed #NdWFDP2PSink
 */
NdWFDP2PSink *
nd_wfd_p2p_sink_from_uri (gchar *uri)
{
  GHashTable *params = nd_uri_helpers_parse_uri (uri);
  GError *error = NULL;

  /* protocol */
  const gchar *protocol_in_uri_str = g_hash_table_lookup (params, "protocol");

  NdSinkProtocol protocol_in_uri = g_ascii_strtoll (protocol_in_uri_str, NULL, 10);

  if (protocol != protocol_in_uri)
    {
      g_warning ("NdWFDP2PSink: Attempted to create sink whose protocol (%s) doesn't match the URI (%s)",
                 g_enum_to_string (ND_TYPE_SINK_PROTOCOL, protocol),
                 g_enum_to_string (ND_TYPE_SINK_PROTOCOL, protocol_in_uri));
      return NULL;
    }

  /* client */
  NMClient *client = nm_client_new (NULL, &error);
  if (!client)
    {
      g_warning ("NdWFDP2PSink: Failed to instantiate NetworkManager client: %s", error->message);
      return NULL;
    }

  /* device */
  const gchar *device_path = g_hash_table_lookup (params, "device");
  if (!device_path)
    {
      g_warning ("NdWFDP2PSink: Failed to find device path in the URI %s", uri);
      return NULL;
    }
  NMDevice *device = nm_client_get_device_by_path (client, device_path);
  if (!device)
    {
      g_warning ("NdWFDP2PSink: Failed to find device with path %s", device_path);
      return NULL;
    }

  /* peer */
  const gchar *peer_path = g_hash_table_lookup (params, "peer");
  if (!peer_path)
    {
      g_warning ("NdWFDP2PSink: Failed to find peer path in the URI %s", uri);
      return NULL;
    }
  NMWifiP2PPeer *peer = nm_device_wifi_p2p_get_peer_by_path ((NMDeviceWifiP2P *) device, peer_path);
  if (!peer)
    {
      g_warning ("NdWFDP2PSink: Failed to find peer with path %s", peer_path);
      return NULL;
    }

  return nd_wfd_p2p_sink_new (client, device, peer);
}

guint
nd_wfd_p2p_sink_listening_port (NdWFDP2PSink *self)
{
  if (!self->server_source_id || !self->server)
    return 0;
  gint port = gst_rtsp_server_get_bound_port (GST_RTSP_SERVER (self->server));
  return port > 0 ? (guint) port : 0;
}
