/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cc/cc-http-server.h"
#include <net/if.h>
#include <stdio.h>
#include "framing.h"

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
request_bytes (guint port, const char *source, const char *method, const char *path, int expected, GBytes **prefix)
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
  if (prefix)
    {
      g_assert_nonnull (strstr (response, "video/webm"));
      *prefix = g_bytes_new (body, response + used - body);
    }
  return g_steal_pointer (&socket);
}

static GSocket *
request (guint port, const char *source, const char *method, const char *path, int expected)
{
  return request_bytes (port, source, method, path, expected, NULL);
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

static GstElement *
pattern_source (GObject *factory, gpointer fill)
{
  GstElement *source = gst_element_factory_make ("videotestsrc", NULL);
  g_assert_nonnull (source);
  if (g_object_get_data (factory, "test-economy"))
    g_object_set_data (G_OBJECT (source), "nd-economy", GINT_TO_POINTER (1));
  if (fill)
    g_object_set_data (G_OBJECT (source), "nd-fill", GINT_TO_POINTER (1));
  return g_object_ref_sink (source);
}

static GstElement *
live_pattern (GObject *factory, gpointer data)
{
  GstElement *source = pattern_source (factory, NULL);
  g_object_set (source, "is-live", TRUE, NULL);
  return source;
}

/* Start with the exact bytes following the HTTP headers, even if the first
 * socket read also consumed part of the first WebM cluster. */
static void
decode_vp8 (GUri *uri)
{
  g_autoptr(GBytes) prefix = NULL;
  g_autoptr(GSocket) stream = request_bytes (g_uri_get_port (uri), LOCAL, "GET",
                                            g_uri_get_path (uri), 200, &prefix);
  g_autoptr(GError) error = NULL;
  g_autoptr(GstElement) reader = gst_parse_launch (
    "appsrc name=input caps=video/webm ! matroskademux ! video/x-vp8 ! "
    "vp8dec ! appsink name=output sync=false max-buffers=4 drop=true", &error);
  g_assert_no_error (error);
  g_autoptr(GstElement) input = gst_bin_get_by_name (GST_BIN (reader), "input");
  g_autoptr(GstElement) output = gst_bin_get_by_name (GST_BIN (reader), "output");
  g_autoptr(GstBus) bus = gst_element_get_bus (reader);
  g_assert_cmpint (gst_element_set_state (reader, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  gint64 deadline = g_get_monotonic_time () + 8 * G_USEC_PER_SEC;
  guint decoded = 0;
  while (decoded < 3)
    {
      g_autoptr(GstBuffer) buffer = NULL;
      if (prefix)
        {
          buffer = gst_buffer_new_wrapped_bytes (prefix);
          g_clear_pointer (&prefix, g_bytes_unref);
        }
      else
        {
          char chunk[32768];
          gssize n = receive (stream, chunk, sizeof chunk, deadline);
          g_assert_cmpint (n, >, 0);
          buffer = gst_buffer_new_memdup (chunk, n);
        }
      GstFlowReturn flow;
      g_signal_emit_by_name (input, "push-buffer", buffer, &flow);
      g_assert_cmpint (flow, ==, GST_FLOW_OK);
      g_autoptr(GstSample) sample = NULL;
      g_signal_emit_by_name (output, "try-pull-sample", 2 * GST_MSECOND, &sample);
      g_autoptr(GstMessage) failure = gst_bus_pop_filtered (bus, GST_MESSAGE_ERROR);
      g_assert_null (failure);
      if (sample)
        {
          GstStructure *format = gst_caps_get_structure (gst_sample_get_caps (sample), 0);
          g_assert_true (gst_structure_has_name (format, "video/x-raw"));
          g_assert_cmpuint (gst_buffer_get_size (gst_sample_get_buffer (sample)), >, 0);
          decoded++;
        }
    }
  gst_element_set_state (reader, GST_STATE_NULL);
  g_socket_close (stream, NULL);
}

static void
test_vp8 (void)
{
  g_autoptr(CcHttpServer) server = cc_http_server_new (LOCAL);
  g_auto(GStrv) video = NULL;
  g_auto(GStrv) audio = NULL;
  CcMediaFactory *factory = CC_MEDIA_FACTORY (server);
  guint count = 0;
  g_signal_connect (server, "create-source", G_CALLBACK (live_pattern), NULL);
  g_signal_connect (server, "create-audio-source", G_CALLBACK (audio_source), NULL);
  g_signal_connect (server, "stream-started", G_CALLBACK (started), &count);
  g_assert_true (cc_media_factory_lookup_encoders (factory, PROFILE_BASE_VP8, &video, &audio));
  g_autoptr(GUri) uri = start (server);
  g_autoptr(GstElement) encoder = gst_bin_get_by_name (GST_BIN (factory->pipeline), "cc-video-encoder");
  g_autoptr(GstElement) sink = gst_bin_get_by_name (GST_BIN (factory->pipeline), "cc-multisocketsink");
  g_assert_nonnull (encoder);
  g_assert_nonnull (sink);
  gint distance = 0;
  g_object_get (encoder, "keyframe-max-dist", &distance, NULL);
  g_assert_cmpint (distance, >, 0);
  g_assert_cmpint (distance, <=, 30);
  decode_vp8 (uri);
  g_assert_cmpuint (count, ==, 1);
  g_autoptr(GstPad) pad = gst_element_get_static_pad (encoder, "src");
  g_autoptr(GstCaps) caps = gst_pad_get_current_caps (pad);
  g_assert_nonnull (caps);
  g_assert_cmpstr (gst_structure_get_string (gst_caps_get_structure (caps, 0), "profile"), ==, "0");
  /* Allow the first connection to be removed and the encoder to pass
   * another keyframe. The second reader has no decoder state or headers. */
  gint64 until = g_get_monotonic_time () + 1500 * G_TIME_SPAN_MILLISECOND;
  while (g_get_monotonic_time () < until)
    {
      g_main_context_iteration (NULL, FALSE);
      g_usleep (1000);
    }
  guint handles = 0;
  g_object_get (sink, "num-handles", &handles, NULL);
  g_assert_cmpuint (handles, ==, 0);
  decode_vp8 (uri);
  g_assert_cmpuint (count, ==, 2);
  cc_http_server_stop (server);
}

static void
check_crop (GstBin *bin, gboolean fill)
{
  g_autoptr(GstElement) crop = gst_bin_get_by_name (bin, "cc-fill-crop");
  if (!fill)
    {
      g_assert_null (crop);
      return;
    }
  g_assert_nonnull (crop);
  g_assert_cmpstr (GST_OBJECT_NAME (gst_element_get_factory (crop)), ==, "aspectratiocrop");
  GValue ratio = G_VALUE_INIT;
  g_object_get_property (G_OBJECT (crop), "aspect-ratio", &ratio);
  g_assert_cmpint (gst_value_get_fraction_numerator (&ratio), ==, 16);
  g_assert_cmpint (gst_value_get_fraction_denominator (&ratio), ==, 9);
  g_value_unset (&ratio);
}

static void
test_fill (void)
{
  for (int profile = 0; profile < 4; profile++)
    {
      gboolean fill = profile & 1;
      gboolean economy = profile >= 2;
      g_autoptr(CcMediaFactory) factory = cc_media_factory_new ();
      g_object_set_data (G_OBJECT (factory), "test-economy", GINT_TO_POINTER (economy));
      g_signal_connect (factory, "create-source", G_CALLBACK (pattern_source), GINT_TO_POINTER (fill));
      for (guint i = 0; i < G_N_ELEMENTS (cc_media_factory_profiles); i++)
        if (cc_media_factory_profiles[i].video_encoder == ELEMENT_VP8 &&
            cc_media_factory_profiles[i].audio_encoder == ELEMENT_AUDIO_NONE)
          factory->factory_profile = i;
      g_assert_true (cc_media_factory_create_pipeline (factory));
      g_autoptr(GstElement) video = gst_bin_get_by_name (GST_BIN (factory->pipeline), "cc-video-bin");
      g_assert_nonnull (video);
      check_crop (GST_BIN (video), fill);
      check_framing_size (GST_BIN (video), "cc", fill, economy ? 1280 : 1920, economy ? 720 : 1080);
      cc_media_factory_clear_pipeline (factory);
    }
}

static void
test_software (void)
{
  g_autoptr(CcMediaFactory) factory = cc_media_factory_new ();
  g_auto(GStrv) video = NULL;
  g_auto(GStrv) audio = NULL;
  /* Replace a failed VA candidate without probing or emitting create-source
   * on the desktop factory. VP8 must work when x264 isn't installed. */
  factory->factory_profile = 0;
  g_assert_true (cc_media_factory_is_hardware (factory));
  g_assert_true (cc_media_factory_select_software (factory, &video, &audio));
  g_assert_false (cc_media_factory_is_hardware (factory));
  const gchar *name = cc_media_factory_encoder_name (factory);
  g_assert_true (g_str_equal (name, "x264enc") || g_str_equal (name, "vp8enc"));
  g_assert_null (factory->pipeline);
  g_assert_true (cc_media_factory_lookup_encoders (factory, PROFILE_BASE_VP8, &video, &audio));
  g_assert_cmpstr (cc_media_factory_encoder_name (factory), ==, "vp8enc");
  g_assert_true (cc_media_factory_probe (factory->factory_profile, TRUE));
  g_assert_null (factory->pipeline);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  gst_init (&argc, &argv);
  g_test_add_func ("/cc/http/revoked", test_revoked);
  g_test_add_func ("/cc/http/loopback", test_http);
  g_test_add_func ("/cc/http/vp8", test_vp8);
  g_test_add_func ("/cc/fill", test_fill);
  g_test_add_func ("/cc/software", test_software);
  return g_test_run ();
}
