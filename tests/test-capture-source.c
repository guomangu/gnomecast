/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-capture-source.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

static void
test_streams (void)
{
  const struct {
    const char *text;
    guint32 expected;
  } cases[] = {
    { "[(42, {})]", 1 },
    { "[(42, {'source_type': <uint32 2>})]", 2 },
    { "[(42, {'source_type': <uint32 4>})]", 4 },
    { "[]", 0 }, { "[(1, {}), (2, {})]", 0 },
    { "[(0, {})]", 0 }, { "[(4294967295, {})]", 0 },
    { "[(42, {'source_type': <uint32 3>})]", 0 },
    { "[(42, {'source_type': <'monitor'>})]", 0 },
  };
  for (guint i = 0; i < G_N_ELEMENTS (cases); i++)
    {
      g_autoptr(GError) error = NULL;
      g_autoptr(GVariant) streams = g_variant_parse (G_VARIANT_TYPE ("a(ua{sv})"),
                                                    cases[i].text, NULL, NULL, &error);
      g_assert_no_error (error);
      guint32 node = 0, type = 0;
      gboolean ok = nd_capture_source_parse_streams (streams, &node, &type, &error);
      if (!cases[i].expected)
        {
          g_assert_false (ok);
          g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
          continue;
        }
      g_assert_no_error (error);
      g_assert_true (ok);
      g_assert_cmpuint (node, ==, 42);
      g_assert_cmpuint (type, ==, cases[i].expected);
      g_assert_true (nd_capture_source_parse_streams (streams, &node, NULL, NULL));
    }
  guint32 node;
  g_autoptr(GVariant) wrong = g_variant_ref_sink (g_variant_new_uint32 (42));
  g_assert_false (nd_capture_source_parse_streams (wrong, &node, NULL, NULL));
  g_assert_false (nd_capture_source_parse_streams (NULL, &node, NULL, NULL));
}

static void
assert_closed (int fd)
{
  g_assert_cmpint (fcntl (fd, F_GETFD), ==, -1);
  g_assert_cmpint (errno, ==, EBADF);
}

static void
test_invalid (void)
{
  int fds[2];
  g_autoptr(GError) error = NULL;
  GstElement *audio = gst_bin_new (NULL);
  g_object_add_weak_pointer (G_OBJECT (audio), (gpointer *) &audio);
  g_assert_null (nd_capture_source_new_pipewire (-1, 42, 1, audio, &error));
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
  g_assert_null (audio);
  g_clear_error (&error);
  g_assert_cmpint (pipe (fds), ==, 0);
  g_assert_null (nd_capture_source_new_pipewire (fds[0], 42, 1, NULL, &error));
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
  assert_closed (fds[0]);
  close (fds[1]);
  g_assert_cmpint (socketpair (AF_UNIX, SOCK_STREAM, 0, fds), ==, 0);
  g_assert_null (nd_capture_source_new_pipewire (fds[0], 0, 1, NULL, NULL));
  assert_closed (fds[0]);
  close (fds[1]);
}

static void
test_missing (void)
{
  /* Remove only the child's in-memory feature, never the installed plugin. */
  if (!g_test_subprocess ())
    {
      g_test_trap_subprocess (NULL, 10 * G_USEC_PER_SEC, 0);
      g_test_trap_assert_passed ();
      return;
    }
  g_autoptr(GstElementFactory) factory = gst_element_factory_find ("pipewiresrc");
  if (factory)
    gst_registry_remove_feature (gst_registry_get (), GST_PLUGIN_FEATURE (factory));
  int fds[2];
  g_assert_cmpint (socketpair (AF_UNIX, SOCK_STREAM, 0, fds), ==, 0);
  g_autoptr(GError) error = NULL;
  g_assert_null (nd_capture_source_new_pipewire (fds[0], 42, 1, NULL, &error));
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
  assert_closed (fds[0]);
  close (fds[1]);
}

static gboolean
available (const char *name)
{
  g_autoptr(GstElementFactory) factory = gst_element_factory_find (name);
  if (!factory)
    g_test_skip (name);
  return factory != NULL;
}

static void
test_pipewire (void)
{
  if (!available ("pipewiresrc") || !available ("intervideosink") || !available ("intervideosrc"))
    return;
  int fds[2];
  g_assert_cmpint (socketpair (AF_UNIX, SOCK_STREAM, 0, fds), ==, 0);
  g_autoptr(GError) error = NULL;
  g_autoptr(NdCaptureSource) source = nd_capture_source_new_pipewire (fds[0], 42, 2, NULL, &error);
  g_assert_no_error (error);
  g_assert_nonnull (source);
  nd_capture_source_set_fill (source, TRUE);
  g_autoptr(GstElement) video = nd_capture_source_take_video (source);
  g_assert_nonnull (g_object_get_data (G_OBJECT (video), "nd-fill"));
  g_clear_object (&source);
  g_assert_cmpint (GST_STATE (video), ==, GST_STATE_NULL);
  g_assert_cmpint (fcntl (fds[0], F_GETFD), >=, 0);
  gst_clear_object (&video);
  assert_closed (fds[0]);
  close (fds[1]);
}

static void
test_virtual (void)
{
  if (!available ("pipewiresrc") || !available ("intervideosink") || !available ("intervideosrc"))
    return;
  int fds[2];
  g_assert_cmpint (socketpair (AF_UNIX, SOCK_STREAM, 0, fds), ==, 0);
  g_autoptr(GError) error = NULL;
  g_autoptr(NdCaptureSource) source = nd_capture_source_new_pipewire (fds[0], 42, 4, NULL, &error);
  g_assert_no_error (error);
  g_assert_nonnull (source);
  nd_capture_source_set_fill (source, TRUE);
  g_autoptr(GstElement) video = nd_capture_source_take_video (source);
  g_assert_nonnull (video);
  g_assert_cmpint (GST_STATE (video), ==, GST_STATE_NULL);
  g_assert_null (g_object_get_data (G_OBJECT (video), "nd-fill"));
  g_autoptr(GstElement) filter = gst_bin_get_by_name (GST_BIN (video), "srcfilter");
  g_assert_nonnull (filter);
  g_autoptr(GstCaps) caps = NULL;
  g_object_get (filter, "caps", &caps, NULL);
  g_assert_nonnull (caps);
  g_autoptr(GstCaps) expected = gst_caps_from_string ("video/x-raw,width=1920,height=1080,max-framerate=30/1");
  g_assert_true (gst_caps_is_equal (caps, expected));
  gst_clear_object (&filter);
  g_clear_object (&source);
  g_assert_cmpint (fcntl (fds[0], F_GETFD), >=, 0);
  gst_clear_object (&video);
  assert_closed (fds[0]);
  close (fds[1]);
}

typedef struct {
  NdCaptureSource *source;
  GstElement *video;
  GstElement *audio;
} Tracks;

static gpointer
take_tracks (gpointer data)
{
  Tracks *tracks = data;
  tracks->video = nd_capture_source_take_video (tracks->source);
  tracks->audio = nd_capture_source_take_audio (tracks->source);
  return NULL;
}

static char *
channel (GstElement *video)
{
  g_autoptr(GstElement) bridge = gst_bin_get_by_name (GST_BIN (video), "screencastsrc");
  g_autoptr(GstElement) sink = gst_bin_get_by_name (GST_BIN (video), "inter video sink");
  g_autoptr(GstPad) pad = gst_element_get_static_pad (video, "src");
  g_assert_true (GST_IS_GHOST_PAD (pad));
  g_assert_cmpint (GST_STATE (video), ==, GST_STATE_NULL);
  char *name = NULL;
  g_autofree char *peer = NULL;
  g_object_get (bridge, "channel", &name, NULL);
  g_object_get (sink, "channel", &peer, NULL);
  g_assert_nonnull (name);
  g_assert_cmpstr (name, ==, peer);
  return name;
}

static void
test_x11 (void)
{
  if (!available ("ximagesrc") || !available ("intervideosink") || !available ("intervideosrc"))
    return;
  GstElement *input = gst_bin_new (NULL);
  g_autoptr(GError) error = NULL;
  g_autoptr(NdCaptureSource) a = nd_capture_source_new_x11 (input, &error);
  g_assert_no_error (error);
  g_autoptr(NdCaptureSource) b = nd_capture_source_new_x11 (NULL, &error);
  g_assert_no_error (error);
  nd_capture_source_set_fill (a, TRUE);
  Tracks left = { .source = a }, right = { .source = a };
  GThread *one = g_thread_new ("left", take_tracks, &left);
  GThread *two = g_thread_new ("right", take_tracks, &right);
  g_thread_join (one);
  g_thread_join (two);
  g_assert_true ((left.video == NULL) != (right.video == NULL));
  g_assert_true ((left.audio == NULL) != (right.audio == NULL));
  g_autoptr(GstElement) video = left.video ? left.video : right.video;
  g_autoptr(GstElement) audio = left.audio ? left.audio : right.audio;
  g_autoptr(GstElement) other = nd_capture_source_take_video (b);
  g_assert_null (g_object_get_data (G_OBJECT (video), "nd-fill"));
  g_assert_true (audio == input);
  g_assert_false (g_object_is_floating (audio));
  g_assert_false (g_object_is_floating (video));
  g_assert_null (nd_capture_source_take_video (a));
  g_assert_null (nd_capture_source_take_audio (a));
  g_assert_null (nd_capture_source_take_audio (b));
  g_autofree char *first = channel (video);
  g_autofree char *second = channel (other);
  g_assert_cmpstr (first, !=, second);
}

static void
test_silence (void)
{
  g_autoptr(GstElement) pipeline = gst_pipeline_new (NULL);
  GstElement *src = nd_capture_source_new_silence ();
  GstElement *sink = gst_element_factory_make ("fakesink", NULL);
  g_assert_nonnull (src);
  g_assert_nonnull (sink);
  g_assert_cmpstr (GST_OBJECT_NAME (gst_element_get_factory (src)), ==, "audiotestsrc");
  g_object_set (src, "num-buffers", 2, NULL);
  gst_bin_add_many (GST_BIN (pipeline), src, sink, NULL);
  g_autoptr(GstCaps) caps = gst_caps_from_string ("audio/x-raw,format=S16LE,channels=2,rate=48000");
  g_assert_true (gst_element_link_filtered (src, sink, caps));
  g_autoptr(GstBus) bus = gst_element_get_bus (pipeline);
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  g_autoptr(GstMessage) msg = gst_bus_timed_pop_filtered (bus, 3 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
  g_assert_nonnull (msg);
  g_assert_cmpint (GST_MESSAGE_TYPE (msg), ==, GST_MESSAGE_EOS);
  g_autoptr(GstSample) sample = NULL;
  g_object_get (sink, "last-sample", &sample, NULL);
  g_assert_nonnull (sample);
  GstBuffer *buffer = gst_sample_get_buffer (sample);
  gsize size = gst_buffer_get_size (buffer);
  g_assert_cmpuint (size, >, 0);
  g_autofree guint8 *zeros = g_malloc0 (size);
  g_assert_cmpint (gst_buffer_memcmp (buffer, 0, zeros, size), ==, 0);
  gst_element_set_state (pipeline, GST_STATE_NULL);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  gst_init (&argc, &argv);
  g_test_add_func ("/capture/silence", test_silence);
  g_test_add_func ("/capture/streams", test_streams);
  g_test_add_func ("/capture/invalid", test_invalid);
  g_test_add_func ("/capture/missing", test_missing);
  g_test_add_func ("/capture/pipewire", test_pipewire);
  g_test_add_func ("/capture/virtual", test_virtual);
  g_test_add_func ("/capture/x11", test_x11);
  return g_test_run ();
}
