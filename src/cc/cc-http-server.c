/* cc-http-server.c
 *
 * Copyright 2022 Anupam Kumar <kyteinsky@gmail.com>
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

#include "cc-http-server.h"
#include "cc-common.h"
#include "cc-network.h"
#include <errno.h>
#include <sys/random.h>

/* TODO: check if only audio streams can go through */
const gchar *content_types[ELEMENT_NONE] = {
  [ELEMENT_WEBM] = "video/webm",
  [ELEMENT_MATROSKA] = "video/x-matroska",
  [ELEMENT_MP4] = "video/mp4",
};

struct _CcHttpServer
{
  CcMediaFactory parent_instance;

  SoupServer    *server;
  gchar         *remote_address;
  guint          port;
  gchar         *path;
  gchar         *local;
  GIOStream     *stream;
  GSocket       *socket;
  GHashTable    *pending;
};

G_DEFINE_TYPE (CcHttpServer, cc_http_server, CC_TYPE_MEDIA_FACTORY)

enum {
  PROP_PORT = 1,
  NR_PROPS,
};

static GParamSpec * props[NR_PROPS] = { NULL, };

enum {
  SIGNAL_STREAM_STARTED,
  NR_SIGNALS
};

static guint signals[NR_SIGNALS];

static void
cc_http_server_get_property (GObject    *object,
                             guint       prop_id,
                             GValue     *value,
                             GParamSpec *pspec)
{
  CcHttpServer *self = CC_HTTP_SERVER (object);

  switch (prop_id)
    {
    case PROP_PORT:
      g_value_set_uint (value, self->port);
      break;

    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
    }
}

/* GSTREAMER */

static void
client_socket_removed_cb (GstElement   *multisocketsink,
                          GSocket      *socket,
                          CcHttpServer *self)
{
  g_socket_close (socket, NULL);
}

static gboolean
expire_request (gpointer data)
{
  g_socket_close (G_SOCKET (data), NULL);
  return G_SOURCE_REMOVE;
}

typedef struct
{
  GSource *deadline;
  GSocket *socket;
} PendingRequest;

static void
free_deadline (gpointer data)
{
  PendingRequest *pending = data;
  g_source_destroy (pending->deadline);
  g_source_unref (pending->deadline);
  g_object_unref (pending->socket);
  g_free (pending);
}

static void
request_started (SoupServer *server, SoupServerMessage *msg, CcHttpServer *self)
{
  GSocket *socket = soup_server_message_get_socket (msg);
  if (!socket)
    return;
  /* Limit concurrent incomplete requests and time spent reading headers. */
  GSource *deadline = g_timeout_source_new (g_hash_table_size (self->pending) >= 8 ? 0 : 5000);
  g_source_set_callback (deadline, expire_request, g_object_ref (socket), g_object_unref);
  g_source_attach (deadline, g_main_context_get_thread_default ());
  PendingRequest *pending = g_new (PendingRequest, 1);
  pending->deadline = deadline;
  pending->socket = g_object_ref (socket);
  g_hash_table_insert (self->pending, msg, pending);
}

static void
request_finished (SoupServer *server, SoupServerMessage *msg, CcHttpServer *self)
{
  g_hash_table_remove (self->pending, msg);
}

static void
wrote_body_cb (SoupServerMessage *msg, CcHttpServer *self)
{
  g_autoptr(CcHttpServer) guard = g_object_ref (self);
  CcMediaFactory *factory = CC_MEDIA_FACTORY (self);
  GSocket *socket = soup_server_message_get_socket (msg);
  if (!self->server || !socket || !factory->pipeline ||
      soup_server_message_get_status (msg) != SOUP_STATUS_OK ||
      g_strcmp0 (g_uri_get_path (soup_server_message_get_uri (msg)), self->path) ||
      (self->socket && !g_socket_is_closed (self->socket)))
    return;

  g_autoptr(GstElement) sink = gst_bin_get_by_name (GST_BIN (factory->pipeline), "cc-multisocketsink");
  if (!sink)
    return;

  /* Soup may dispose msg while transferring the connection. */
  g_hash_table_remove (self->pending, msg);
  g_set_object (&self->socket, socket);
  g_clear_object (&self->stream);
  self->stream = soup_server_message_steal_connection (msg);
  if (!self->stream)
    {
      g_clear_object (&self->socket);
      return;
    }
  g_signal_emit_by_name (sink, "add", socket);
  g_autoptr(GIOStream) active = g_object_ref (self->stream);
  if (!cc_media_factory_set_pipeline_state (factory, GST_STATE_PLAYING))
    {
      if (self->stream == active)
        cc_http_server_stop (self);
    }
  else if (self->stream == active && self->server)
    g_signal_emit (self, signals[SIGNAL_STREAM_STARTED], 0);
}

static gboolean
matches_address (GSocketAddress *address, const gchar *expected)
{
  return G_IS_INET_SOCKET_ADDRESS (address) &&
         cc_network_matches (g_inet_socket_address_get_address (G_INET_SOCKET_ADDRESS (address)), expected);
}

static void
server_callback (SoupServer *server, SoupServerMessage *msg, const char *path,
                 GHashTable *query, gpointer data)
{
  CcHttpServer *self = data;
  SoupMessageHeaders *in = soup_server_message_get_request_headers (msg);
  SoupMessageHeaders *out = soup_server_message_get_response_headers (msg);
  const char *method = soup_server_message_get_method (msg);
  const char *range = soup_message_headers_get_list (in, "Range");
  GUri *uri = soup_server_message_get_uri (msg);

  soup_message_headers_replace (out, "Connection", "close");
  soup_message_headers_replace (out, "Cache-Control", "no-store");
  soup_message_body_set_accumulate (soup_server_message_get_request_body (msg), FALSE);
  g_autofree gchar *host = g_strdup_printf ("%s:%u", self->local, self->port);
  if (g_strcmp0 (soup_message_headers_get_list (in, "Host"), host) ||
      server != self->server || !self->path || g_strcmp0 (path, self->path) ||
      !uri || g_strcmp0 (g_uri_get_path (uri), self->path) ||
      query || g_uri_get_query (uri) || g_uri_get_fragment (uri) || g_uri_get_userinfo (uri) ||
      !matches_address (soup_server_message_get_remote_address (msg), self->remote_address) ||
      !matches_address (soup_server_message_get_local_address (msg), self->local))
    {
      soup_server_message_set_status (msg, SOUP_STATUS_FORBIDDEN, NULL);
      return;
    }
  if (method != SOUP_METHOD_GET && method != SOUP_METHOD_HEAD)
    {
      soup_message_headers_replace (out, "Allow", "GET, HEAD");
      soup_server_message_set_status (msg, SOUP_STATUS_METHOD_NOT_ALLOWED, NULL);
      return;
    }
  if (soup_message_headers_get_one (in, "Transfer-Encoding") ||
      soup_message_headers_get_one (in, "Upgrade") ||
      soup_message_headers_get_content_length (in) > 0 ||
      (range && !g_str_equal (range, "bytes=0-")))
    {
      soup_server_message_set_status (msg, SOUP_STATUS_BAD_REQUEST, NULL);
      return;
    }
  if (method == SOUP_METHOD_GET && self->socket && !g_socket_is_closed (self->socket))
    {
      soup_server_message_set_status (msg, SOUP_STATUS_CONFLICT, NULL);
      return;
    }

  soup_message_headers_set_encoding (out, SOUP_ENCODING_EOF);
  soup_message_headers_set_content_type (out, content_types[cc_media_factory_profiles[CC_MEDIA_FACTORY (self)->factory_profile].muxer], NULL);
  soup_server_message_set_status (msg, SOUP_STATUS_OK, NULL);
  if (method == SOUP_METHOD_GET)
    g_signal_connect_object (msg, "wrote-headers", G_CALLBACK (wrote_body_cb), self, 0);
}

static gchar *
new_path (GError **error)
{
  guint8 bytes[24];
  gsize offset = 0;
  gchar path[2 + 2 * sizeof bytes] = "/";
  while (offset < sizeof bytes)
    {
      ssize_t n = getrandom (bytes + offset, sizeof bytes - offset, 0);
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0)
        {
          g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED, "Cannot generate Cast path");
          return NULL;
        }
      offset += n;
    }
  for (gsize i = 0; i < sizeof bytes; ++i)
    g_snprintf (path + 1 + 2 * i, 3, "%02x", bytes[i]);
  return g_strdup (path);
}

gboolean
cc_http_server_start_server (CcHttpServer *self, const gchar *local_address,
                             guint interface_index, GError **error)
{
  CcMediaFactory *factory = CC_MEDIA_FACTORY (self);
  if (self->server)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_PENDING, "Cast server already started");
      return FALSE;
    }
  if (!interface_index)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED, "Missing Cast interface");
      return FALSE;
    }
  if (!cc_network_validate (local_address, self->remote_address, interface_index, error))
    return FALSE;

  g_autoptr(GInetAddress) local = cc_network_parse (local_address);
  if (!local || g_inet_address_get_family (local) != G_SOCKET_FAMILY_IPV4 || g_inet_address_get_is_any (local))
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid Cast local address");
      return FALSE;
    }
  g_autofree gchar *token = new_path (error);
  if (!token)
    return FALSE;

  g_autoptr(GSocketAddress) address = g_inet_socket_address_new (local, 0);
  g_autoptr(SoupServer) server = soup_server_new ("raw-paths", TRUE, NULL);
  if (!soup_server_listen (server, address, 0, error))
    return FALSE;
  self->server = g_steal_pointer (&server);
  self->port = cc_http_server_listening_port (self);
  self->path = g_steal_pointer (&token);
  self->local = g_inet_address_to_string (local);
  if (!self->port || !cc_media_factory_create_pipeline (factory))
    {
      g_set_error_literal (error, CC_ERROR, CC_ERROR_GST_PIPELINE_CREATION_FAILED, "Cannot start Cast pipeline");
      cc_http_server_stop (self);
      return FALSE;
    }

  g_autoptr(GstElement) sink = gst_bin_get_by_name (GST_BIN (factory->pipeline), "cc-multisocketsink");
  if (!sink)
    {
      g_set_error_literal (error, CC_ERROR, CC_ERROR_GST_PIPELINE_CREATION_FAILED, "Missing Cast output");
      cc_http_server_stop (self);
      return FALSE;
    }
  g_signal_connect (sink, "client-socket-removed", G_CALLBACK (client_socket_removed_cb), NULL);
  g_signal_connect_object (self->server, "request-started", G_CALLBACK (request_started), self, 0);
  g_signal_connect_object (self->server, "request-finished", G_CALLBACK (request_finished), self, 0);
  g_signal_connect_object (self->server, "request-aborted", G_CALLBACK (request_finished), self, 0);
  soup_server_add_early_handler (self->server, NULL, server_callback, self, NULL);
  return TRUE;
}

gchar *
cc_http_server_dup_url (CcHttpServer *self)
{
  return self->server && self->path ? g_strdup_printf ("http://%s:%u%s", self->local, self->port, self->path) : NULL;
}

void
cc_http_server_stop (CcHttpServer *self)
{
  CcMediaFactory *factory = CC_MEDIA_FACTORY (self);
  self->port = 0;
  g_clear_pointer (&self->path, g_free);
  g_clear_pointer (&self->local, g_free);
  if (self->server)
    {
      g_signal_handlers_disconnect_by_data (self->server, self);
      GHashTableIter iter;
      gpointer value;
      g_hash_table_iter_init (&iter, self->pending);
      while (g_hash_table_iter_next (&iter, NULL, &value))
        g_socket_close (((PendingRequest *) value)->socket, NULL);
      soup_server_remove_handler (self->server, NULL);
      soup_server_disconnect (self->server);
      g_clear_object (&self->server);
    }
  g_hash_table_remove_all (self->pending);
  /* Stop multisocketsink and join its polling thread before closing the
   * stolen Soup connection. Otherwise GSocket can be closed during poll. */
  cc_media_factory_clear_pipeline (factory);
  if (self->stream)
    g_io_stream_close (self->stream, NULL, NULL);
  g_clear_object (&self->stream);
  g_clear_object (&self->socket);
}

CcHttpServer *
cc_http_server_new (gchar *remote_address)
{
  CcHttpServer *self = g_object_new (CC_TYPE_HTTP_SERVER, NULL);

  self->remote_address = g_strdup (remote_address);

  return g_steal_pointer (&self);
}

guint
cc_http_server_listening_port (CcHttpServer *self)
{
  if (!self->server)
    return 0;
  g_autoptr (GSList) listeners = soup_server_get_listeners (self->server);
  for (GSList *item = listeners; item; item = item->next)
    {
      GSocket *socket = item->data;
      if (g_socket_is_closed (socket))
        continue;
      g_autoptr (GSocketAddress) address = g_socket_get_local_address (socket, NULL);
      if (G_IS_INET_SOCKET_ADDRESS (address))
        return g_inet_socket_address_get_port (G_INET_SOCKET_ADDRESS (address));
    }
  return 0;
}

static void
cc_http_server_finalize (GObject *object)
{
  CcHttpServer *self;

  g_debug ("CcHttpServer: Finalizing");

  self = CC_HTTP_SERVER (object);

  cc_http_server_stop (self);
  g_clear_pointer (&self->pending, g_hash_table_unref);

  g_clear_pointer (&self->remote_address, g_free);

  G_OBJECT_CLASS (cc_http_server_parent_class)->finalize (object);
}

gboolean
cc_http_server_lookup_encoders (CcHttpServer *self,
                                GStrv        *missing_video,
                                GStrv        *missing_audio)
{
  return cc_media_factory_lookup_encoders (CC_MEDIA_FACTORY (self),
                                           PROFILE_LAST,
                                           missing_video,
                                           missing_audio);
}

static void
cc_http_server_class_init (CcHttpServerClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->get_property = cc_http_server_get_property;
  object_class->finalize = cc_http_server_finalize;

  props[PROP_PORT] = g_param_spec_uint ("port",
                                        "Port Number",
                                        "Port number on which the HTTP server listens",
                                        0, G_MAXUINT, 0,
                                        G_PARAM_READABLE);

  g_object_class_install_properties (object_class, NR_PROPS, props);

  signals[SIGNAL_STREAM_STARTED] =
    g_signal_new ("stream-started", CC_TYPE_HTTP_SERVER, G_SIGNAL_RUN_LAST,
                  0,
                  NULL, NULL, NULL,
                  G_TYPE_NONE, 0);
}

void
cc_http_server_init (CcHttpServer *self)
{
  self->pending = g_hash_table_new_full (g_direct_hash, g_direct_equal, NULL, free_deadline);
}
