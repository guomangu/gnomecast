/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-file-stream.h"
#include <glib/gstdio.h>

typedef struct
{
  gint count, keys, discontinuities;
  gint silent_bytes;
  gboolean check_silence;
  guint tone, frames, cycles;
  gboolean negative;
  GstClockTime first, last;
} Track;

static void
handoff (GstElement *sink G_GNUC_UNUSED, GstBuffer *buffer,
         GstPad *pad G_GNUC_UNUSED, Track *track)
{
  GstClockTime pts = GST_BUFFER_PTS (buffer);

  g_assert_true (GST_CLOCK_TIME_IS_VALID (pts));
  if (!g_atomic_int_get (&track->count))
    track->first = pts;
  else
    g_assert_cmpuint (pts, >=, track->last);
  if (GST_BUFFER_FLAG_IS_SET (buffer, GST_BUFFER_FLAG_DISCONT))
    g_atomic_int_inc (&track->discontinuities);
  if (track->tone)
    {
      /* One channel of interleaved S16LE stereo. Skip codec priming and
       * count positive crossings with hysteresis over the next two seconds. */
      GstMapInfo map;
      g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
      g_assert_cmpuint (map.size % 4, ==, 0);
      for (gsize i = 0; i < map.size; i += 4)
        {
          guint frame = track->frames++;
          if (frame < 24000 || frame >= 120000)
            continue;
          gint16 sample = (gint16) GST_READ_UINT16_LE (map.data + i);
          if (sample < -40)
            track->negative = TRUE;
          if (sample > 40 && track->negative)
            {
              track->cycles++;
              track->negative = FALSE;
            }
        }
      gst_buffer_unmap (buffer, &map);
    }
  if (track->check_silence)
    {
      GstMapInfo map;
      g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
      gsize i = 0;
      while (i < map.size && map.data[i] == 0)
        i++;
      if (i == map.size)
        g_atomic_int_add (&track->silent_bytes, (gint) map.size);
      gst_buffer_unmap (buffer, &map);
    }
  track->last = pts;
  g_atomic_int_inc (&track->count);
}

static GstPadProbeReturn
observe_key_request (GstPad *pad G_GNUC_UNUSED, GstPadProbeInfo *info, gpointer data)
{
  GstEvent *event = GST_PAD_PROBE_INFO_EVENT (info);
  Track *track = data;
  if (GST_EVENT_TYPE (event) == GST_EVENT_CUSTOM_DOWNSTREAM &&
      gst_event_has_name (event, "GstForceKeyUnit"))
    g_atomic_int_inc (&track->keys);
  return GST_PAD_PROBE_OK;
}

static void
attach_track (GstElement *pipeline, GstElement *source, Track *track)
{
  GstElement *sink = gst_element_factory_make ("fakesink", NULL);

  g_assert_nonnull (source);
  g_assert_nonnull (sink);
  g_object_set (sink, "signal-handoffs", TRUE, "sync", TRUE, "async", FALSE, NULL);
  g_signal_connect (sink, "handoff", G_CALLBACK (handoff), track);
  gst_bin_add_many (GST_BIN (pipeline), source, sink, NULL);
  g_assert_true (gst_element_link (source, sink));
  g_autoptr (GstPad) pad = gst_element_get_static_pad (sink, "sink");
  gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, observe_key_request, track, NULL);
  gst_object_unref (source);
}

static void
on_error (NdFileStream *stream G_GNUC_UNUSED, const gchar *reason,
          gpointer data G_GNUC_UNUSED)
{
  g_error ("File stream failed: %s", reason);
}

static void
on_eos (NdFileStream *stream G_GNUC_UNUSED, guint *count)
{
  (*count)++;
}

static void
on_info (GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data)
{
  g_autoptr (GError) error = NULL;
  NdFileInfo **info = data;
  *info = nd_file_info_discover_finish (result, &error);
  g_assert_no_error (error);
  g_assert_nonnull (*info);
}

static void
assert_close (GstClockTime a, GstClockTime b)
{
  g_assert_cmpuint (MAX (a, b) - MIN (a, b), <, 250 * GST_MSECOND);
}

typedef enum
{
  NORMAL,
  PAUSE,
  STOP,
  CANCEL_START,
  INACTIVE_AUDIO,
  SEEK_PLAYBACK, SEEK_STOP,
  SECOND_TRACK
} Mode;

typedef struct
{
  gint64 position, duration;
  gboolean seekable;
  guint updates;
} Progress;

static void
on_progress (NdFileStream *stream G_GNUC_UNUSED, gint64 position, gint64 duration,
             gboolean seekable, Progress *progress)
{
  g_assert_true (g_main_context_is_owner (g_main_context_default ()));
  progress->position = position;
  progress->duration = duration;
  progress->seekable = seekable;
  progress->updates++;
}

static void
seek_failed (NdFileStream *stream G_GNUC_UNUSED, gpointer data G_GNUC_UNUSED)
{
  g_error ("Unexpected asynchronous seek failure");
}

static void
exercise (const gchar *path, gboolean audio, Mode mode)
{
  gboolean pause = mode == PAUSE;
  gboolean stop = mode == STOP;
  g_autoptr (GFile) file = g_file_new_for_path (path);
  g_autoptr (NdFileInfo) info = NULL;
  g_autoptr (NdFileStream) stream = NULL;
  g_autoptr (GstElement) pipeline = gst_pipeline_new (NULL);
  g_autoptr (GstBus) bus = gst_element_get_bus (pipeline);
  Track v = { 0 }, a = { 0 };
  guint eos = 0;
  Progress progress = { 0 };
  gboolean seek = mode == SEEK_PLAYBACK || mode == SEEK_STOP;
  guint stage = 0, previous = 0;
  gint keys = 0, discontinuities = 0, silence_before = 0;
  gboolean drained = FALSE;
  gint64 resume_at = 0;
  gint video_before = 0, audio_before = 0;

  nd_file_info_discover_async (file, NULL, on_info, &info);
  while (!info)
    g_main_context_iteration (NULL, TRUE);
  if (mode == SECOND_TRACK)
    {
      g_assert_true (nd_file_info_select_audio (info, 2));
      a.tone = 660;
    }
  else if (g_str_has_suffix (path, "/deux pistes.mkv"))
    a.tone = 440;
  stream = nd_file_stream_new (info);
  nd_file_stream_set_photo_seconds (stream, 1);
  g_signal_connect (stream, "error", G_CALLBACK (on_error), NULL);
  g_signal_connect (stream, "eos", G_CALLBACK (on_eos), &eos);
  attach_track (pipeline, nd_file_stream_create_video (stream), &v);
  a.check_silence = pause || seek;
  if (seek)
    {
      g_signal_connect (stream, "progress", G_CALLBACK (on_progress), &progress);
      g_signal_connect (stream, "seek-failed", G_CALLBACK (seek_failed), NULL);
    }
  if (mode == INACTIVE_AUDIO)
    {
      /* WFD negotiated video, but never asked for audio data. */
      g_autoptr (GstElement) unused = nd_file_stream_create_audio (stream);
      g_assert_nonnull (unused);
      audio = FALSE;
    }
  else if (audio)
    attach_track (pipeline, nd_file_stream_create_audio (stream), &a);
  else
    g_assert_null (nd_file_stream_create_audio (stream));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  if (mode == CANCEL_START)
    {
      nd_file_stream_stop (stream);
      gst_element_set_state (pipeline, GST_STATE_NULL);
      g_assert_null (nd_file_stream_create_video (stream));
      g_assert_cmpuint (eos, ==, 0);
      return;
    }
  gint64 deadline = g_get_monotonic_time () + 20 * G_TIME_SPAN_SECOND;
  while (!drained || !eos)
    {
      g_assert_true (g_get_monotonic_time () < deadline);
      g_main_context_iteration (NULL, FALSE);
      g_autoptr (GstMessage) msg = gst_bus_timed_pop_filtered (bus, 5 * GST_MSECOND,
                                                               GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
      if (msg && GST_MESSAGE_TYPE (msg) == GST_MESSAGE_ERROR)
        {
          g_autoptr (GError) error = NULL;
          gst_message_parse_error (msg, &error, NULL);
          g_assert_no_error (error);
        }
      if (msg)
        drained = TRUE;
      if (g_atomic_int_get (&v.count) < 3 || (audio && g_atomic_int_get (&a.count) < 3))
        continue;
      if (nd_file_info_is_image (info) && !stage)
        {
          g_assert_false (nd_file_stream_seek (stream, 100));
          stage++;
        }
      if (seek && !stage && progress.seekable)
        {
          g_assert_cmpint (progress.duration, >, 3500);
          g_assert_cmpint (progress.position, <, 2200);
          g_assert_false (nd_file_stream_seek (stream, -1));
          g_assert_false (nd_file_stream_seek (stream, progress.duration));
          previous = progress.updates;
          keys = g_atomic_int_get (&v.keys);
          discontinuities = g_atomic_int_get (&v.discontinuities);
          g_assert_true (nd_file_stream_seek (stream, 2400));
          g_assert_false (nd_file_stream_seek (stream, 500));
          if (mode == SEEK_STOP)
            stop = TRUE;
          stage++;
        }
      else if (seek && stage == 1 && progress.updates > previous &&
               progress.position >= 2200 && g_atomic_int_get (&v.keys) > keys &&
               g_atomic_int_get (&v.discontinuities) > discontinuities)
        {
          nd_file_stream_set_paused (stream, TRUE);
          resume_at = g_get_monotonic_time () + 400 * G_TIME_SPAN_MILLISECOND;
          stage++;
        }
      else if (seek && stage == 2 && g_get_monotonic_time () >= resume_at)
        {
          previous = progress.updates;
          keys = g_atomic_int_get (&v.keys);
          discontinuities = g_atomic_int_get (&v.discontinuities);
          silence_before = g_atomic_int_get (&a.silent_bytes);
          g_assert_true (nd_file_stream_seek (stream, 600));
          resume_at = g_get_monotonic_time () + 700 * G_TIME_SPAN_MILLISECOND;
          stage++;
        }
      else if (seek && stage == 3 && progress.updates > previous &&
               progress.position < 1000 && g_get_monotonic_time () >= resume_at)
        {
          g_assert_cmpint (progress.position, >=, 400);
          g_assert_cmpint (g_atomic_int_get (&a.silent_bytes) - silence_before, >, 400 * 192);
          nd_file_stream_set_paused (stream, FALSE);
          stage++;
        }
      else if (seek && stage == 4 && progress.position > 1300)
        stage++;
      if (stop)
        break;
      if (pause && !resume_at)
        {
          video_before = g_atomic_int_get (&v.count);
          audio_before = g_atomic_int_get (&a.count);
          nd_file_stream_set_paused (stream, TRUE);
          resume_at = g_get_monotonic_time () + 2 * G_TIME_SPAN_SECOND;
        }
      else if (pause && g_get_monotonic_time () >= resume_at)
        {
          g_assert_cmpint (g_atomic_int_get (&v.count), >, video_before);
          g_assert_cmpint (g_atomic_int_get (&a.count), >, audio_before);
          /* S16LE stereo at 48 kHz, tolerate 150 ms scheduling jitter. */
          gint silence = g_atomic_int_get (&a.silent_bytes);
          g_assert_cmpint (silence, >=, 1850 * 192);
          g_assert_cmpint (silence, <=, 2150 * 192);
          nd_file_stream_set_paused (stream, FALSE);
          pause = FALSE;
        }
    }
  nd_file_stream_stop (stream);
  nd_file_stream_stop (stream);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  g_assert_cmpuint (eos, ==, stop ? 0 : 1);
  g_assert_false (pause);
  if (seek)
    {
      g_assert_false (nd_file_stream_seek (stream, 100));
      g_assert_cmpuint (stage, ==, stop ? 1 : 5);
      if (!stop)
        {
          g_assert_cmpint (v.keys, >, keys);
          g_assert_cmpint (v.discontinuities, >, discontinuities);
        }
    }
  g_assert_cmpint (v.count, >, 2);
  if (audio)
    {
      g_assert_cmpint (a.count, >, 2);
      assert_close (a.first, v.first);
      assert_close (a.last, v.last);
    }
  if (a.tone)
    {
      g_assert_cmpuint (a.frames, >=, 120000);
      g_test_message ("Expected %u Hz, measured %.1f Hz", a.tone, a.cycles / 2.0);
      g_assert_cmpuint (a.cycles, >=, 2 * a.tone - 6);
      g_assert_cmpuint (a.cycles, <=, 2 * a.tone + 6);
    }
  if (nd_file_info_is_image (info))
    assert_close (v.last - v.first, GST_SECOND);
  if (resume_at)
    g_assert_cmpuint (v.last - v.first, >, 3200 * GST_MSECOND);
}

static void
synthetic (gconstpointer data)
{
  Mode mode = GPOINTER_TO_INT (data);
  g_autoptr (GError) error = NULL;
  g_autofree gchar *dir = g_dir_make_tmp ("gnd-wave-XXXXXX", &error);
  g_assert_no_error (error);
  g_autofree gchar *path = g_build_filename (dir, "tone.wav", NULL);
  g_autoptr (GstElement) writer = gst_parse_launch (
    "audiotestsrc num-buffers=75 samplesperbuffer=960 ! audio/x-raw,rate=48000,format=S16LE ! wavenc ! filesink name=file", &error);
  g_assert_no_error (error);
  g_autoptr (GstElement) sink = gst_bin_get_by_name (GST_BIN (writer), "file");
  g_object_set (sink, "location", path, NULL);
  g_autoptr (GstBus) bus = gst_element_get_bus (writer);
  gst_element_set_state (writer, GST_STATE_PLAYING);
  g_autoptr (GstMessage) msg = gst_bus_timed_pop_filtered (bus, 5 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
  g_assert_nonnull (msg);
  g_assert_cmpint (GST_MESSAGE_TYPE (msg), ==, GST_MESSAGE_EOS);
  gst_element_set_state (writer, GST_STATE_NULL);
  exercise (path, TRUE, mode);
  g_unlink (path);
  g_rmdir (dir);
}

static void
media_case (gconstpointer data)
{
  const gchar *dir = g_getenv ("GND_MEDIA_FIXTURES");
  if (!dir)
    {
      g_test_skip ("GND_MEDIA_FIXTURES unavailable");
      return;
    }
  Mode mode = GPOINTER_TO_INT (data);
  g_autofree gchar *path = g_build_filename (dir, mode == SECOND_TRACK ? "deux pistes.mkv" : "test.webm", NULL);
  exercise (path, TRUE, mode);
}

static void
fixture (gconstpointer data)
{
  const gchar *dir = g_getenv ("GND_MEDIA_FIXTURES");
  const gchar *name = data;
  if (!dir)
    {
      g_test_skip ("GND_MEDIA_FIXTURES unavailable");
      return;
    }
  g_autofree gchar *path = g_build_filename (dir, name, NULL);
  exercise (path, !g_str_equal (name, "muet.mp4") &&
                  !g_str_equal (name, "mire.jpg") &&
                  !g_str_equal (name, "mire.png"), NORMAL);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  g_test_add_data_func ("/stream/pause", GINT_TO_POINTER (PAUSE), synthetic);
  g_test_add_data_func ("/stream/stop", GINT_TO_POINTER (STOP), synthetic);
  g_test_add_data_func ("/stream/cancel-start", GINT_TO_POINTER (CANCEL_START), synthetic);
  g_test_add_data_func ("/stream/inactive-audio", GINT_TO_POINTER (INACTIVE_AUDIO), synthetic);
  g_test_add_data_func ("/stream/flac", "test.flac", fixture);
  g_test_add_data_func ("/stream/photo", "mire.jpg", fixture);
  g_test_add_data_func ("/stream/png", "mire.png", fixture);
  g_test_add_data_func ("/stream/mp4", "mire été.mp4", fixture);
  g_test_add_data_func ("/stream/silent", "muet.mp4", fixture);
  g_test_add_data_func ("/stream/mkv-second", GINT_TO_POINTER (SECOND_TRACK), media_case);
  g_test_add_data_func ("/stream/seek", GINT_TO_POINTER (SEEK_PLAYBACK), media_case);
  g_test_add_data_func ("/stream/seek-stop", GINT_TO_POINTER (SEEK_STOP), media_case);
  g_test_add_data_func ("/stream/mkv", "deux pistes.mkv", fixture);
  g_test_add_data_func ("/stream/webm", "test.webm", fixture);
  return g_test_run ();
}
