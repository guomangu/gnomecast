/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cc/cc-http-server.h"
#include <net/if.h>
#include <stdio.h>

#define LOCAL "127.0.0.1"

static GstElement *
audio_source (CcMediaFactory *factory, gpointer data)
{
  GstElement *src = gst_element_factory_make ("audiotestsrc", NULL);
  g_assert_nonnull (src);
  g_object_set (src, "is-live", TRUE, "volume", 0.01, NULL);
  return g_object_ref_sink (src);
}

static void
started (CcHttpServer *server, guint *count)
{
  (*count)++;
}

static GSocket *
dial (guint port, const char *source, GError **error)
{
  g_autoptr(GSocketAddress) local = g_inet_socket_address_new_from_string (source, 0);
  g_autoptr(GSocketAddress) peer = g_inet_socket_address_new_from_string (LOCAL, port);
  g_autoptr(GSocket) socket = g_socket_new (G_SOCKET_FAMILY_IPV4, G_SOCKET_TYPE_STREAM,
                                           G_SOCKET_PROTOCOL_TCP, NULL);
  g_assert_nonnull (socket);
  g_socket_set_timeout (socket, 2);
  g_assert_true (g_socket_bind (socket, local, FALSE, NULL));
  if (!g_socket_connect (socket, peer, NULL, error))
    return NULL;
  return g_steal_pointer (&socket);
}

static gssize
receive (GSocket *socket, char *buf, gsize length, gint64 deadline)
{
  for (;;)
    {
      g_autoptr(GError) error = NULL;
      g_assert_cmpint (g_get_monotonic_time (), <, deadline);
      g_main_context_iteration (NULL, FALSE);
      gssize n = g_socket_receive (socket, buf, length, NULL, &error);
      if (n >= 0)
        return n;
      g_assert_error (error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
      g_usleep (1000);
    }
}

/* No assertion prints the request, response or private path. */
static GSocket *
request (guint port, const char *source, const char *method, const char *path, int expected)
{
  g_autoptr(GSocket) socket = dial (port, source, NULL);
  g_autofree char *wire = g_strdup_printf ("%s %s HTTP/1.1\r\nHost: " LOCAL ":%u\r\n"
                                          "Connection: close\r\n\r\n", method, path, port);
  char response[16384] = { 0 };
  gsize used = 0;
  gint64 deadline = g_get_monotonic_time () + 6 * G_USEC_PER_SEC;
  gboolean stream = expected == 200 && g_str_equal (method, "GET");
  g_assert_nonnull (socket);
  g_assert_cmpint (g_socket_send (socket, wire, strlen (wire), NULL, NULL), ==, strlen (wire));
  g_socket_set_blocking (socket, FALSE);
  for (;;)
    {
      g_assert_cmpuint (used, <, sizeof response - 1);
      gssize n = receive (socket, response + used, sizeof response - 1 - used, deadline);
      if (!n)
        break;
      used += n;
      char *end = strstr (response, "\r\n\r\n");
      if (stream && end && response + used >= end + 8)
        break;
    }
  int status = 0;
  g_assert_cmpint (sscanf (response, "HTTP/1.%*d %d", &status), ==, 1);
  g_assert_cmpint (status, ==, expected);
  char *body = strstr (response, "\r\n\r\n");
  g_assert_nonnull (body);
  body += 4;
  if (!stream)
    {
      if (g_str_equal (method, "HEAD"))
        g_assert_true (response + used == body);
      return NULL;
    }
  g_assert_true (response + used - body >= 4);
  g_assert_true (memcmp (body, "\x1a\x45\xdf\xa3", 4) == 0);
  return g_steal_pointer (&socket);
}

static GUri *
start (CcHttpServer *server)
{
  g_autoptr(GError) error = NULL;
  g_assert_true (cc_http_server_start_server (server, LOCAL, if_nametoindex ("lo"), &error));
  g_autofree char *url = cc_http_server_dup_url (server);
  g_assert_nonnull (url);
  GUri *uri = g_uri_parse (url, G_URI_FLAGS_NONE, NULL);
  g_assert_nonnull (uri);
  g_assert_true (g_str_equal (g_uri_get_host (uri), LOCAL));
  g_assert_cmpuint (g_uri_get_port (uri), ==, cc_http_server_listening_port (server));
  g_assert_cmpuint (strlen (g_uri_get_path (uri)), >=, 33);
  return uri;
}

static void
test_revoked (void)
{
  g_autoptr(CcHttpServer) server = cc_http_server_new (LOCAL);
  g_autoptr(GError) error = NULL;
  /* The first profile requires video. Even available audio must not be
   * sent when the screen source disappears before pipeline construction. */
  g_signal_connect (server, "create-audio-source", G_CALLBACK (audio_source), NULL);
  g_assert_false (cc_http_server_start_server (server, LOCAL, if_nametoindex ("lo"), &error));
  g_assert_nonnull (error);
  g_assert_null (cc_http_server_dup_url (server));
  g_assert_cmpuint (cc_http_server_listening_port (server), ==, 0);
}

static void
test_http (void)
{
  g_autoptr(CcHttpServer) server = cc_http_server_new (LOCAL);
  g_autoptr(GError) error = NULL;
  g_auto(GStrv) missing_video = NULL;
  g_auto(GStrv) missing_audio = NULL;
  guint count = 0;
  g_signal_connect (server, "create-audio-source", G_CALLBACK (audio_source), NULL);
  g_signal_connect (server, "stream-started", G_CALLBACK (started), &count);
  g_assert_true (cc_media_factory_lookup_encoders (CC_MEDIA_FACTORY (server), PROFILE_AUDIO_VORBIS,
                                                  &missing_video, &missing_audio));
  g_assert_false (cc_http_server_start_server (server, LOCAL, 0, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
  g_assert_null (cc_http_server_dup_url (server));
  g_autoptr(GUri) uri = start (server);
  guint port = g_uri_get_port (uri);
  const char *path = g_uri_get_path (uri);
  g_autofree char *query = g_strconcat (path, "?extra=1", NULL);
  request (port, LOCAL, "HEAD", path, 200);
  request (port, LOCAL, "GET", "/", 403);
  request (port, LOCAL, "GET", query, 403);
  request (port, LOCAL, "POST", path, 405);
  request (port, "127.0.0.2", "GET", path, 403);
  g_assert_cmpuint (count, ==, 0);
  g_autoptr(GSocket) stream = request (port, LOCAL, "GET", path, 200);
  g_assert_cmpuint (count, ==, 1);
  /* Leave another socket in the header parser across shutdown. */
  g_autoptr(GSocket) pending = dial (port, LOCAL, NULL);
  g_assert_nonnull (pending);
  g_assert_cmpint (g_socket_send (pending, "GET /", 5, NULL, NULL), ==, 5);
  g_socket_set_blocking (pending, FALSE);
  request (port, LOCAL, "GET", path, 409);
  g_assert_cmpuint (count, ==, 1);
  cc_http_server_stop (server);
  cc_http_server_stop (server);
  g_assert_null (cc_http_server_dup_url (server));
  g_assert_cmpuint (cc_http_server_listening_port (server), ==, 0);
  char buf[4096];
  gint64 deadline = g_get_monotonic_time () + 3 * G_USEC_PER_SEC;
  g_assert_cmpint (receive (pending, buf, sizeof buf, deadline), ==, 0);
  while (receive (stream, buf, sizeof buf, deadline) > 0)
    ;
  g_assert_null (dial (port, LOCAL, &error));
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_CONNECTION_REFUSED);
  g_autoptr(GUri) next = start (server);
  g_assert_false (g_str_equal (path, g_uri_get_path (next)));
  request (g_uri_get_port (next), LOCAL, "GET", path, 403);
  request (g_uri_get_port (next), LOCAL, "HEAD", g_uri_get_path (next), 200);
  cc_http_server_stop (server);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  gst_init (&argc, &argv);
  g_test_add_func ("/cc/http/revoked", test_revoked);
  g_test_add_func ("/cc/http/loopback", test_http);
  return g_test_run ();
}
