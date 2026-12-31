/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-file-stream.h"
#include <glib/gstdio.h>
#include <gst/app/gstappsink.h>

/* I420 luminance from the 640x360 testsrc2 fixture, sampled well inside
 * both cues and in their gap. Compare identical frames, not screen shots. */
static const guint frames[] = { 22, 45, 67, 82, 105 };
#define LUMA (640 * 360)

static void
discovered (GObject *object, GAsyncResult *result, gpointer data)
{
  g_autoptr(GError) error = NULL;
  NdFileInfo **info = data;
  *info = nd_file_info_discover_finish (result, &error);
  g_assert_no_error (error);
  g_assert_nonnull (*info);
}

static void
failed (NdFileStream *stream, const gchar *message, gpointer data)
{
  g_error ("Subtitle stream failed: %s", message);
}

static void
render (NdFileInfo *info, guint track, GFile *external, gint offset, guint8 *pixels, gboolean seek)
{
  g_autoptr(NdFileStream) stream = nd_file_stream_new (info);
  g_autoptr(GstElement) pipeline = gst_pipeline_new (NULL);
  g_autoptr(GstElement) src = NULL;
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  g_assert_nonnull (sink);
  g_assert_false (nd_file_stream_set_subtitle (stream, 2, NULL, 0));
  g_assert_false (nd_file_stream_set_subtitle (stream, 1, NULL, 600001));
  if (external)
    g_assert_false (nd_file_stream_set_subtitle (stream, 1, external, 0));
  g_assert_true (nd_file_stream_set_subtitle (stream, track, external, offset));
  g_signal_connect (stream, "error", G_CALLBACK (failed), NULL);
  src = nd_file_stream_create_video (stream);
  g_object_set (sink, "sync", FALSE, "async", FALSE, "max-buffers", 4u, NULL);
  gst_bin_add_many (GST_BIN (pipeline), src, sink, NULL);
  g_assert_true (gst_element_link (src, sink));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  gint64 limit = g_get_monotonic_time () + 12 * G_TIME_SPAN_SECOND;
  guint frame = 0, index = 0;
  /* Seek from the first cue to the gap at 2.2 s. At 30 fps, sample
   * the gap at ~2.3 s and the second (Arabic) cue at ~3 s. */
  const guint after_seek[] = { 3, 24 };
  gboolean requested = FALSE, landed = FALSE;
  while (index < (seek ? G_N_ELEMENTS (after_seek) : G_N_ELEMENTS (frames)))
    {
      g_assert_true (g_get_monotonic_time () < limit);
      g_main_context_iteration (NULL, FALSE);
      g_autoptr(GstSample) sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 5 * GST_MSECOND);
      if (!sample)
        continue;
      GstBuffer *buffer = gst_sample_get_buffer (sample);
      if (seek && !requested)
        {
          if (frame++ == 22)
            {
              g_assert_true (nd_file_stream_seek (stream, 2200));
              requested = TRUE;
            }
          continue;
        }
      if (seek && !landed)
        {
          if (!GST_BUFFER_FLAG_IS_SET (buffer, GST_BUFFER_FLAG_DISCONT))
            continue;
          landed = TRUE;
          frame = 0;
        }
      if (frame++ != (seek ? after_seek[index] : frames[index]))
        continue;
      g_assert_cmpuint (gst_buffer_extract (buffer, 0, pixels + index * LUMA, LUMA), ==, LUMA);
      index++;
    }
  nd_file_stream_stop (stream);
  gst_element_set_state (pipeline, GST_STATE_NULL);
}

static void
test_pixels (gconstpointer data)
{
  const gchar *dir = g_getenv ("GND_MEDIA_FIXTURES");
  if (!dir)
    {
      g_test_skip ("GND_MEDIA_FIXTURES unavailable");
      return;
    }
  g_autoptr(GFile) mkv = g_file_new_build_filename (dir, "deux pistes.mkv", NULL);
  g_autoptr(NdFileInfo) info = NULL;
  nd_file_info_discover_async (mkv, NULL, discovered, &info);
  while (!info)
    g_main_context_iteration (NULL, TRUE);
  g_assert_cmpuint (nd_file_info_subtitle_count (info), ==, 1);
  g_assert_null (nd_file_info_subtitle_language (info, 2));
  g_autofree guint8 *original = g_malloc (LUMA * G_N_ELEMENTS (frames));
  g_autofree guint8 *rendered = g_malloc (LUMA * G_N_ELEMENTS (frames));
  if (GPOINTER_TO_INT (data))
    {
      render (info, 0, NULL, 0, original, TRUE);
      render (info, 1, NULL, 0, rendered, TRUE);
      for (guint i = 0; i < 2; i++)
        {
          guint upper = 0, lower = 0;
          for (guint k = 0; k < LUMA; k++)
            {
              guint index = i * LUMA + k;
              if (ABS (original[index] - rendered[index]) > 40)
                {
                  if (k < LUMA * 2 / 3)
                    upper++;
                  else
                    lower++;
                }
            }
          g_test_message ("After seek %s: %u upper, %u lower pixels changed",
                          i ? "second cue" : "gap", upper, lower);
          g_assert_cmpuint (upper, ==, 0);
          g_assert_cmpint (lower > 50, ==, i == 1);
        }
      return;
    }
  render (info, 0, NULL, 0, original, FALSE);
  g_autofree gchar *tmp = g_dir_make_tmp ("gnd-subtitles-XXXXXX", NULL);
  g_assert_nonnull (tmp);
  const struct {
    const char *name;
    const char *text;
    gint delay;
    const char *visible;
  } cases[] = {
    { NULL, NULL, 0, "11011" },
    { NULL, NULL, 500, "01101" },
    /* The first cue starts before zero. Keep only the visible tail.
     * At -2100 ms the entire first cue must disappear. */
    { NULL, NULL, -900, "10110" },
    { "légendes.srt", NULL, -2100, "11000" },
    { "légendes.srt", NULL, 500, "01101" },
    { "été.vtt", "WEBVTT\n\n00:00:00.500 --> 00:00:02.000\nÉcran été\n\n"
                 "00:00:02.500 --> 00:00:03.750\nاختبار العرض\n\n", 0, "11011" },
    { "été.ass", "[Events]\nDialogue: 0,0:00:00.50,0:00:02.00,Default,,0,0,0,,Écran été\n"
                 "Dialogue: 0,0:00:02.50,0:00:03.75,Default,,0,0,0,,اختبار العرض\n", 0, "11011" },
    { "été.ssa", "[Events]\nDialogue: Marked=0,0:00:00.50,0:00:02.00,Default,,0,0,0,,Écran été\n"
                 "Dialogue: Marked=0,0:00:02.50,0:00:03.75,Default,,0,0,0,,اختبار العرض\n", 500, "01101" },
  };
  for (guint i = 0; i < G_N_ELEMENTS (cases); i++)
    {
      g_autoptr(GFile) file = NULL;
      if (cases[i].name)
        file = g_file_new_build_filename (cases[i].text ? tmp : dir, cases[i].name, NULL);
      if (cases[i].text)
        g_assert_true (g_file_set_contents (g_file_peek_path (file), cases[i].text, -1, NULL));
      g_test_message ("%s offset %d", file ? cases[i].name : "MKV", cases[i].delay);
      render (info, file ? 0 : 1, file, cases[i].delay, rendered, FALSE);
      if (cases[i].text)
        g_assert_cmpint (g_unlink (g_file_peek_path (file)), ==, 0);
      for (guint j = 0; j < G_N_ELEMENTS (frames); j++)
        {
          guint changed = 0;
          for (guint k = j * LUMA + LUMA * 2 / 3; k < (j + 1) * LUMA; k++)
            if (ABS (original[k] - rendered[k]) > 40)
              changed++;
          g_test_message ("Frame %u: %u pixels changed", frames[j], changed);
          g_assert_cmpint (changed > 50, ==, cases[i].visible[j] == '1');
        }
    }
  g_assert_cmpint (g_rmdir (tmp), ==, 0);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  g_test_add_data_func ("/subtitle/pixels", NULL, test_pixels);
  g_test_add_data_func ("/subtitle/seek", GINT_TO_POINTER (TRUE), test_pixels);
  return g_test_run ();
}
