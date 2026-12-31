/* nd-dummy-wfd-sink.c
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
#include "nd-client-event.h"
#include "nd-dummy-wfd-sink.h"
#include "nd-enum-types.h"
#include "nd-uri-helpers.h"
#include "wfd/wfd-client.h"
#include "wfd/wfd-media-factory.h"
#include "wfd/wfd-server.h"

struct _NdDummyWFDSink
{
  GObject        parent_instance;

  NdSinkState    state;
  gboolean       pattern;
  gboolean       file;

  gchar         *uuid;

  GtkStringList *missing_video_codec;
  GtkStringList *missing_audio_codec;

  WfdServer     *server;
  WfdClient     *wfd_client;
  guint          server_source_id;
#ifdef ND_TEST_P2P_TIMEOUT
  guint          test_ticks;
  gboolean       test_group;
#endif
};

enum {
  PROP_CLIENT = 1,
  PROP_DEVICE,
  PROP_PEER,

  PROP_UUID,
  PROP_DISPLAY_NAME,
  PROP_MATCHES,
  PROP_PRIORITY,
  PROP_STATE,
  PROP_PROTOCOL,
  PROP_MISSING_VIDEO_CODEC,
  PROP_MISSING_AUDIO_CODEC,
  PROP_MISSING_FIREWALL_ZONE,

#ifdef ND_TEST_P2P_TIMEOUT
  PROP_TEST_PHASE,
  PROP_TEST_ERROR,
  PROP_TEST_GROUP,
  PROP_TEST_PATTERN,
#endif
  PROP_LAST = PROP_UUID,
};

const static NdSinkProtocol protocol = ND_SINK_PROTOCOL_DUMMY_WFD_P2P;

static void nd_dummy_wfd_sink_sink_iface_init (NdSinkIface *iface);
static NdSink * nd_dummy_wfd_sink_sink_start_stream (NdSink *sink);
static void nd_dummy_wfd_sink_sink_stop_stream_int (NdDummyWFDSink *self);
static void nd_dummy_wfd_sink_sink_stop_stream (NdSink *sink);
static gchar * nd_dummy_wfd_sink_sink_to_uri (NdSink *sink);

G_DEFINE_TYPE_EXTENDED (NdDummyWFDSink, nd_dummy_wfd_sink, G_TYPE_OBJECT, 0,
                        G_IMPLEMENT_INTERFACE (ND_TYPE_SINK,
                                               nd_dummy_wfd_sink_sink_iface_init);
                       )


static void
nd_dummy_wfd_sink_get_property (GObject    *object,
                                guint       prop_id,
                                GValue     *value,
                                GParamSpec *pspec)
{
  NdDummyWFDSink *sink = ND_DUMMY_WFD_SINK (object);

  switch (prop_id)
    {
#ifdef ND_TEST_P2P_TIMEOUT
    case PROP_TEST_GROUP:
      g_value_set_static_string (value, sink->test_group ? "p2p-wlan0-0" : NULL);
      break;

    case PROP_TEST_PATTERN:
      g_value_set_static_string (value, "p2p-wlan0-*");
      break;

    case PROP_TEST_PHASE:
      g_value_set_static_string (value, sink->test_ticks >= 7 ? "ip-config" : "config");
      break;

    case PROP_TEST_ERROR:
      g_value_set_static_string (value, sink->state != ND_SINK_STATE_ERROR ? NULL :
                                 g_strcmp0 (g_getenv ("GND_TEST_P2P"), "supplicant-timeout") == 0 ?
                                 "supplicant-timeout" : "config-failed");
      break;
#endif
    case PROP_UUID:
      g_value_set_string (value, sink->uuid);
      break;

    case PROP_DISPLAY_NAME:
      g_value_set_string (value, sink->pattern ? "Dummy WFD Test Pattern" :
                                 sink->file ? "Dummy WFD File" : "Dummy WFD Sink");
      break;

    case PROP_MATCHES:
      {
        g_autoptr(GPtrArray) res = NULL;
        res = g_ptr_array_new_with_free_func (g_free);

        g_ptr_array_add (res, g_strdup ("dummy-wfd-sink"));

        g_value_take_boxed (value, g_steal_pointer (&res));
        break;
      }

    case PROP_PRIORITY:
      g_value_set_int (value, 0);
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

    case PROP_MISSING_FIREWALL_ZONE:
      g_value_set_static_string (value, NULL);
      break;

    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}

void
nd_dummy_wfd_sink_finalize (GObject *object)
{
  NdDummyWFDSink *sink = ND_DUMMY_WFD_SINK (object);

  nd_dummy_wfd_sink_sink_stop_stream (ND_SINK (object));

  g_clear_object (&sink->missing_video_codec);
  g_clear_object (&sink->missing_audio_codec);

  G_OBJECT_CLASS (nd_dummy_wfd_sink_parent_class)->finalize (object);
}

static void
nd_dummy_wfd_sink_class_init (NdDummyWFDSinkClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = nd_dummy_wfd_sink_get_property;
#ifdef ND_TEST_P2P_TIMEOUT
  g_object_class_install_property (object_class, PROP_TEST_GROUP,
    g_param_spec_string ("p2p-group", NULL, NULL, NULL, G_PARAM_READABLE));
  g_object_class_install_property (object_class, PROP_TEST_PATTERN,
    g_param_spec_string ("p2p-pattern", NULL, NULL, NULL, G_PARAM_READABLE));
  g_object_class_install_property (object_class, PROP_TEST_PHASE,
    g_param_spec_string ("p2p-phase", NULL, NULL, NULL, G_PARAM_READABLE));
  g_object_class_install_property (object_class, PROP_TEST_ERROR,
    g_param_spec_string ("p2p-error", NULL, NULL, NULL, G_PARAM_READABLE));
#endif
  object_class->finalize = nd_dummy_wfd_sink_finalize;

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
nd_dummy_wfd_sink_init (NdDummyWFDSink *sink)
{
  sink->uuid = g_uuid_string_random ();
  sink->state = ND_SINK_STATE_DISCONNECTED;
}

static gchar *
nd_dummy_wfd_sink_sink_to_uri (NdSink *sink)
{
  g_autoptr(GHashTable) params = g_hash_table_new_full (g_str_hash, g_str_equal, NULL, g_free);

  /* protocol */
  g_hash_table_insert (params, "protocol", g_strdup_printf ("%d", protocol));

  return nd_uri_helpers_generate_uri (params);
}

/******************************************************************
* NdSink interface implementation
******************************************************************/

static void
nd_dummy_wfd_sink_sink_iface_init (NdSinkIface *iface)
{
  iface->start_stream = nd_dummy_wfd_sink_sink_start_stream;
  iface->stop_stream = nd_dummy_wfd_sink_sink_stop_stream;
  iface->to_uri = nd_dummy_wfd_sink_sink_to_uri;
}

static void
play_request_on_main (GObject *owner, GObject *client)
{
  NdDummyWFDSink *sink = ND_DUMMY_WFD_SINK (owner);

  if (sink->wfd_client != WFD_CLIENT (client))
    {
      g_debug ("NdDummyWFDSink: Ignoring play request from a stale client");
      return;
    }

  if (sink->state != ND_SINK_STATE_WAIT_STREAMING)
    {
      g_debug ("NdDummyWFDSink: Ignoring play request in state %d", sink->state);
      return;
    }

  g_debug ("NdDummyWFDSink: Got play request from client");

  g_object_set_data (owner, "nd-encoder", g_object_get_data (client, "nd-encoder"));
  sink->state = ND_SINK_STATE_STREAMING;
  g_object_notify (G_OBJECT (sink), "state");
}

static void
closed_on_main (GObject *owner, GObject *client)
{
  NdDummyWFDSink *sink = ND_DUMMY_WFD_SINK (owner);

  if (sink->wfd_client != WFD_CLIENT (client))
    {
      g_debug ("NdDummyWFDSink: Ignoring close of a stale client");
      return;
    }

  g_debug ("NdDummyWFDSink: Client closed the connection");

  /* The queued close holds this exact client alive. Copy only the
   * failure flag, never a pointer owned by the RTSP worker. */
  gboolean failed = g_object_get_data (client, "wfd-encoder-error") != NULL;
  nd_dummy_wfd_sink_sink_stop_stream_int (sink);
  g_object_set_data (owner, "wfd-encoder-error", failed ? GINT_TO_POINTER (1) : NULL);
  sink->state = failed ? ND_SINK_STATE_ERROR : ND_SINK_STATE_DISCONNECTED;
  g_object_notify (owner, "state");
}

static void
client_connected_cb (NdDummyWFDSink *sink, WfdClient *client, WfdServer *server)
{
  if (sink->server != server || sink->state != ND_SINK_STATE_WAIT_SOCKET)
    return;

  g_debug ("NdDummyWFDSink: Got client connection");

  g_signal_handlers_disconnect_by_func (sink->server, client_connected_cb, sink);
  sink->wfd_client = g_object_ref (client);

  nd_client_event_connect (G_OBJECT (client), "play-request", G_OBJECT (sink), play_request_on_main);
  nd_client_event_connect (G_OBJECT (client), "closed", G_OBJECT (sink), closed_on_main);
  sink->state = ND_SINK_STATE_WAIT_STREAMING;
  g_object_notify (G_OBJECT (sink), "state");
}

static GstElement *
server_create_source_cb (NdDummyWFDSink *sink, WfdServer *server)
{
  GstElement *res;

  g_signal_emit_by_name (sink, "create-source", &res);

  return res;
}

static GstElement *
server_create_audio_source_cb (NdDummyWFDSink *sink, WfdServer *server)
{
  GstElement *res;

  g_signal_emit_by_name (sink, "create-audio-source", &res);

  return res;
}

#ifdef ND_TEST_P2P_TIMEOUT
static gboolean
simulate_group (gpointer data)
{
  NdDummyWFDSink *self = data;
  if (!self->test_group)
    {
      self->test_group = TRUE;
      g_object_notify (G_OBJECT (self), "p2p-group");
      if (g_strcmp0 (g_getenv ("GND_TEST_P2P"), "group-stream") == 0)
        return G_SOURCE_CONTINUE;
      self->server_source_id = 0;
      return G_SOURCE_REMOVE;
    }
  self->server_source_id = 0;
  self->state = ND_SINK_STATE_STREAMING;
  g_object_notify (G_OBJECT (self), "state");
  return G_SOURCE_REMOVE;
}

/* Repeated notifications within a stage must not restart its deadline. */
static gboolean
simulate_progress (gpointer data)
{
  NdDummyWFDSink *self = data;
  self->test_ticks++;
  if (self->test_ticks >= 14 && g_strcmp0 (g_getenv ("GND_TEST_P2P"), "rtsp") == 0)
    {
      self->state = ND_SINK_STATE_WAIT_SOCKET;
      g_object_notify (G_OBJECT (self), "state");
    }
  else
    g_object_notify (G_OBJECT (self), "p2p-phase");
  return G_SOURCE_CONTINUE;
}

static gboolean
simulate_link_loss (gpointer data)
{
  NdDummyWFDSink *self = data;
  self->server_source_id = 0;
  self->state = g_strcmp0 (g_getenv ("GND_TEST_P2P"), "disconnect") != 0 ?
    ND_SINK_STATE_ERROR : ND_SINK_STATE_DISCONNECTED;
  g_object_notify (G_OBJECT (self), "state");
  return G_SOURCE_REMOVE;
}
#endif

static NdSink *
nd_dummy_wfd_sink_sink_start_stream (NdSink *sink)
{
  NdDummyWFDSink *self = ND_DUMMY_WFD_SINK (sink);
  gboolean have_wfd_codecs;
  GStrv missing_video = NULL, missing_audio = NULL;

  g_return_val_if_fail (self->state == ND_SINK_STATE_DISCONNECTED, NULL);
  g_object_set_data (G_OBJECT (sink), "wfd-encoder-error", NULL);

#ifdef ND_TEST_P2P_TIMEOUT
  if (self->pattern)
    {
      const gchar *mode = g_getenv ("GND_TEST_P2P");
      self->state = ND_SINK_STATE_WAIT_P2P;
      self->test_ticks = 0;
      self->test_group = FALSE;
      if (!self->missing_video_codec)
        self->missing_video_codec = gtk_string_list_new (NULL);
      if (!self->missing_audio_codec)
        self->missing_audio_codec = gtk_string_list_new (NULL);
      if (g_strcmp0 (mode, "group") == 0 || g_strcmp0 (mode, "group-stream") == 0)
        self->server_source_id = g_timeout_add (350, simulate_group, self);
      else if (g_strcmp0 (mode, "ip") == 0 || g_strcmp0 (mode, "rtsp") == 0)
        self->server_source_id = g_timeout_add (100, simulate_progress, self);
      else if (g_strcmp0 (mode, "disconnect") == 0 || g_strcmp0 (mode, "error") == 0 ||
               g_strcmp0 (mode, "supplicant-timeout") == 0)
        self->server_source_id = g_timeout_add (600, simulate_link_loss, self);
      return g_object_ref (sink);
    }
#endif
  g_assert (self->server == NULL);
  self->server = wfd_server_new ();
  if (!self->file && g_object_get_data (G_OBJECT (sink), "nd-software"))
    g_object_set_data (G_OBJECT (self->server), "nd-software", GINT_TO_POINTER (1));
  if (!self->file && g_object_get_data (G_OBJECT (sink), "nd-economy"))
    g_object_set_data (G_OBJECT (self->server), "nd-economy", GINT_TO_POINTER (1));
  if (self->pattern)
    {
      g_autoptr(GstElement) video = gst_element_factory_make ("videotestsrc", NULL);
      g_autoptr(GstElement) audio = gst_element_factory_make ("audiotestsrc", NULL);

      if (!video || !audio)
        {
          g_warning ("NdDummyWFDSink: Missing GStreamer test sources");
          goto error;
        }
    }
  if (self->pattern || self->file)
    gst_rtsp_server_set_address (GST_RTSP_SERVER (self->server), "127.0.0.1");

  have_wfd_codecs = wfd_server_lookup_encoders (self->server,
                                                &missing_video,
                                                &missing_audio);

  g_clear_object (&self->missing_video_codec);
  g_clear_object (&self->missing_audio_codec);

  self->missing_video_codec = gtk_string_list_new ((const char *const *) missing_video);
  self->missing_audio_codec = gtk_string_list_new ((const char *const *) missing_audio);

  g_object_notify (G_OBJECT (self), "missing-video-codec");
  g_object_notify (G_OBJECT (self), "missing-audio-codec");

  if (!have_wfd_codecs)
    {
      g_warning ("NdDummyWFDSink: Essential codecs are missing!");
      goto error;
    }

  self->server_source_id = gst_rtsp_server_attach (GST_RTSP_SERVER (self->server), NULL);
  if (self->server_source_id == 0)
    {
      g_warning ("NdDummyWFDSink: Unable to attach RTSP server");
      goto error;
    }

  g_message ("NdDummyWFDSink: You should now be able to connect to rtsp://localhost:7236/wfd1.0");

  g_signal_connect_object (self->server,
                           "client-connected",
                           (GCallback) client_connected_cb,
                           self,
                           G_CONNECT_SWAPPED);

  g_signal_connect_object (self->server,
                           "create-source",
                           (GCallback) server_create_source_cb,
                           self,
                           G_CONNECT_SWAPPED);

  g_signal_connect_object (self->server,
                           "create-audio-source",
                           (GCallback) server_create_audio_source_cb,
                           self,
                           G_CONNECT_SWAPPED);

  self->state = ND_SINK_STATE_WAIT_SOCKET;
  g_object_notify (G_OBJECT (self), "state");

  return g_object_ref (sink);

error:
  g_warning ("Error starting stream!");
  self->state = ND_SINK_STATE_ERROR;
  g_object_notify (G_OBJECT (self), "state");
  g_clear_object (&self->server);

  return g_object_ref (sink);
}

static void
nd_dummy_wfd_sink_sink_stop_stream_int (NdDummyWFDSink *self)
{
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

  if (self->server)
    {
      g_autoptr(WfdServer) server = NULL;

      server = g_steal_pointer (&self->server);
      g_signal_handlers_disconnect_by_data (server, self);
      wfd_server_purge (server);
    }
}

static void
nd_dummy_wfd_sink_sink_stop_stream (NdSink *sink)
{
  NdDummyWFDSink *self = ND_DUMMY_WFD_SINK (sink);

  if (self->state == ND_SINK_STATE_DISCONNECTED)
    return;

  nd_dummy_wfd_sink_sink_stop_stream_int (self);
  g_object_set_data (G_OBJECT (self), "wfd-encoder-error", NULL);
  self->state = ND_SINK_STATE_DISCONNECTED;
  g_object_notify (G_OBJECT (self), "state");
}

NdDummyWFDSink *
nd_dummy_wfd_sink_new (void)
{
  return g_object_new (ND_TYPE_DUMMY_WFD_SINK,
                       NULL);
}

static GstElement *
pattern_video (NdDummyWFDSink *sink, gpointer user_data)
{
  GstElement *source = gst_element_factory_make ("videotestsrc", NULL);

  if (!source)
    return NULL;
  g_object_set (source, "is-live", TRUE, NULL);
  return g_object_ref_sink (source);
}

static GstElement *
pattern_audio (NdDummyWFDSink *sink, gpointer user_data)
{
  GstElement *source = gst_element_factory_make ("audiotestsrc", NULL);

  if (!source)
    return NULL;
  g_object_set (source, "is-live", TRUE, "volume", 0.02, NULL);
  return g_object_ref_sink (source);
}

NdDummyWFDSink *
nd_dummy_wfd_sink_new_pattern (void)
{
  NdDummyWFDSink *sink = nd_dummy_wfd_sink_new ();

  sink->pattern = TRUE;
  g_signal_connect (sink, "create-source", G_CALLBACK (pattern_video), NULL);
  g_signal_connect (sink, "create-audio-source", G_CALLBACK (pattern_audio), NULL);
  return sink;
}

/**
 * nd_dummy_wfd_sink_from_uri
 * @uri: a URI string
 *
 * Construct a #NdDummyWFDSink using the information encoded in the URI string
 *
 * Returns: The newly constructed #NdDummyWFDSink
 */
NdDummyWFDSink *
nd_dummy_wfd_sink_from_uri (gchar *uri)
{
  GHashTable *params = nd_uri_helpers_parse_uri (uri);

  /* protocol */
  const gchar *protocol_in_uri_str = g_hash_table_lookup (params, "protocol");

  ;
  NdSinkProtocol protocol_in_uri = g_ascii_strtoll (protocol_in_uri_str, NULL, 10);
  if (protocol != protocol_in_uri)
    {
      g_warning ("NdDummyWFDSink: Attempted to create sink whose protocol (%s) doesn't match the URI (%s)",
                 g_enum_to_string (ND_TYPE_SINK_PROTOCOL, protocol),
                 g_enum_to_string (ND_TYPE_SINK_PROTOCOL, protocol_in_uri));
      return NULL;
    }

  return nd_dummy_wfd_sink_new ();
}

NdDummyWFDSink *
nd_dummy_wfd_sink_new_file (void)
{
  NdDummyWFDSink *sink = nd_dummy_wfd_sink_new ();

  sink->file = TRUE;
  return sink;
}

guint
nd_dummy_wfd_sink_listening_port (NdDummyWFDSink *self)
{
  if (!self->server_source_id || !self->server)
    return 0;
  gint port = gst_rtsp_server_get_bound_port (GST_RTSP_SERVER (self->server));
  return port > 0 ? (guint) port : 0;
}
