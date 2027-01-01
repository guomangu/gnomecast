/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-capture-source.h"
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>

typedef struct {
  guint x, y, width, height;
} Rect;

static void
push (GstElement *source, const Rect *rect, guint frame)
{
  g_autoptr(GstBuffer) buffer = gst_buffer_new_allocate (NULL, 16 * 12 * 4, NULL);
  GstMapInfo map;
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_WRITE));
  for (guint y = 0; y < 12; y++)
    for (guint x = 0; x < 16; x++)
      {
        guint8 *pixel = map.data + 4 * (16 * y + x);
        pixel[0] = x + 20;
        pixel[1] = y + 40;
        pixel[2] = frame + 60;
        pixel[3] = 255;
      }
  gst_buffer_unmap (buffer, &map);
  GST_BUFFER_PTS (buffer) = frame * GST_SECOND / 30;
  GST_BUFFER_DURATION (buffer) = GST_SECOND / 30;
  if (rect)
    {
      GstVideoCropMeta *meta = gst_buffer_add_video_crop_meta (buffer);
      meta->x = rect->x;
      meta->y = rect->y;
      meta->width = rect->width;
      meta->height = rect->height;
    }
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), g_steal_pointer (&buffer)),
                   ==, GST_FLOW_OK);
}

static gboolean
matches (GstSample *sample, Rect rect, guint frame)
{
  GstVideoInfo info;
  GstVideoFrame mapped;
  GstBuffer *buffer = gst_sample_get_buffer (sample);
  g_assert_true (gst_video_info_from_caps (&info, gst_sample_get_caps (sample)));
  if (GST_VIDEO_INFO_WIDTH (&info) != (gint) rect.width ||
      GST_VIDEO_INFO_HEIGHT (&info) != (gint) rect.height)
    return FALSE;
  g_assert_cmpint (GST_VIDEO_INFO_FORMAT (&info), ==, GST_VIDEO_FORMAT_BGRx);
  g_assert_null (gst_buffer_get_video_crop_meta (buffer));
  g_assert_true (gst_video_frame_map (&mapped, &info, buffer, GST_MAP_READ));
  gboolean ok = TRUE;
  for (guint y = 0; y < rect.height; y++)
    {
      const guint8 *row = (const guint8 *) GST_VIDEO_FRAME_PLANE_DATA (&mapped, 0) +
                          y * GST_VIDEO_FRAME_PLANE_STRIDE (&mapped, 0);
      for (guint x = 0; x < rect.width; x++)
        ok &= row[4*x] == x + rect.x + 20 && row[4*x+1] == y + rect.y + 40 &&
              row[4*x+2] == frame + 60;
    }
  gst_video_frame_unmap (&mapped);
  return ok;
}

static void
exercise (gconstpointer data)
{
  gboolean bridge = GPOINTER_TO_INT (data);
  g_autoptr(GstElement) pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *crop = nd_capture_source_new_crop ();
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  g_autoptr(GstCaps) caps = gst_caps_from_string (
    "video/x-raw,format=BGRx,width=16,height=12,framerate=30/1,pixel-aspect-ratio=1/1");
  g_assert_nonnull (crop);
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  g_object_set (source, "format", GST_FORMAT_TIME, "is-live", TRUE, NULL);
  g_object_set (sink, "sync", FALSE, "async", FALSE, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, crop, sink, NULL);
  g_assert_true (gst_element_link (source, crop));
  if (bridge)
    {
      GstElement *writer = gst_element_factory_make ("intervideosink", NULL);
      GstElement *reader = gst_element_factory_make ("intervideosrc", NULL);
      g_autofree char *channel = g_uuid_string_random ();
      g_assert_nonnull (writer);
      g_assert_nonnull (reader);
      g_object_set (writer, "channel", channel, "sync", FALSE, "async", FALSE, NULL);
      g_object_set (reader, "channel", channel, "timeout", G_MAXUINT64, NULL);
      gst_bin_add_many (GST_BIN (pipeline), writer, reader, NULL);
      g_assert_true (gst_element_link (crop, writer));
      g_assert_true (gst_element_link (reader, sink));
    }
  else
    g_assert_true (gst_element_link (crop, sink));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  const Rect first = { 2, 2, 12, 8 };
  push (source, &first, 0);
  if (bridge)
    {
      /* No additional input. Check that intervideo keeps the cropped pixels. */
      guint repeated = 0;
      for (guint i = 0; i < 90 && repeated < 40; i++)
        {
          g_autoptr(GstSample) sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), GST_SECOND);
          g_assert_nonnull (sample);
          if (matches (sample, first, 0))
            repeated++;
          else
            g_assert_cmpuint (repeated, ==, 0);
        }
      g_assert_cmpuint (repeated, ==, 40);
    }
  else
    {
      const Rect moved = { 3, 1, 8, 6 };
      const Rect overflow = { G_MAXUINT, 0, 4, 4 };
      const Rect outside = { 6, 8, 12, 6 };
      const Rect full = { 0, 0, 16, 12 };
      push (source, &moved, 1);
      push (source, &overflow, 2);
      push (source, &outside, 3);
      push (source, NULL, 4);
      g_assert_cmpint (gst_app_src_end_of_stream (GST_APP_SRC (source)), ==, GST_FLOW_OK);
      const Rect expected[] = { first, moved, full };
      const guint indices[] = { 0, 1, 4 };
      for (guint i = 0; i < G_N_ELEMENTS (expected); i++)
        {
          g_autoptr(GstSample) sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), GST_SECOND);
          g_assert_nonnull (sample);
          g_assert_true (matches (sample, expected[i], indices[i]));
        }
      g_assert_null (gst_app_sink_try_pull_sample (GST_APP_SINK (sink), GST_SECOND));
      g_assert_true (gst_app_sink_is_eos (GST_APP_SINK (sink)));
    }
  gst_element_set_state (pipeline, GST_STATE_NULL);
}

/* Poison hidden pixels, shared chroma, unused bytes and row padding. */
static void
check_region (GstElement *source, GstElement *sink, GstVideoFormat format,
              guint width, guint height, Rect r, guint index)
{
  GstVideoInfo in, out;
  g_assert_true (gst_video_info_set_format (&in, format, width, height));
  g_assert_true (gst_video_info_set_format (&out, format, r.width, r.height));
  in.fps_n = 30;
  in.fps_d = 1;
  g_autoptr(GstCaps) caps = gst_video_info_to_caps (&in);
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  g_autoptr(GstBuffer) buffer = gst_buffer_new_allocate (NULL, in.size, NULL);
  g_autofree guint8 *expected = g_malloc0 (out.size);
  GstMapInfo map;
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_WRITE));
  memset (map.data, 0xee, map.size);
  for (guint c = 0; c < GST_VIDEO_INFO_N_COMPONENTS (&in); c++)
    {
      gboolean chroma = c > 0 && GST_VIDEO_INFO_IS_YUV (&in);
      guint left = chroma ? (r.x + 1) / 2 : r.x;
      guint top = chroma ? (r.y + 1) / 2 : r.y;
      guint right = r.x + r.width, bottom = r.y + r.height;
      if (chroma)
        {
          right = (right + (right == width)) / 2;
          bottom = (bottom + (bottom == height)) / 2;
        }
      for (guint y = top; y < bottom; y++)
        for (guint x = left; x < right; x++)
          {
            guint8 *row = map.data + GST_VIDEO_INFO_COMP_OFFSET (&in, c) +
                          y * GST_VIDEO_INFO_COMP_STRIDE (&in, c);
            row[x * GST_VIDEO_INFO_COMP_PSTRIDE (&in, c)] =
              1 + (x + 13 * y + 59 * c + 7 * index) % 210;
          }
      for (gint y = 0; y < GST_VIDEO_INFO_COMP_HEIGHT (&out, c); y++)
        for (gint x = 0; x < GST_VIDEO_INFO_COMP_WIDTH (&out, c); x++)
          {
            guint8 sample = 128;
            if (right > left && bottom > top)
              {
                guint sx = MIN (left + x, right - 1);
                guint sy = MIN (top + y, bottom - 1);
                sample = 1 + (sx + 13 * sy + 59 * c + 7 * index) % 210;
              }
            guint8 *row = expected + GST_VIDEO_INFO_COMP_OFFSET (&out, c) +
                          y * GST_VIDEO_INFO_COMP_STRIDE (&out, c);
            row[x * GST_VIDEO_INFO_COMP_PSTRIDE (&out, c)] = sample;
          }
    }
  if (format == GST_VIDEO_FORMAT_RGBx || format == GST_VIDEO_FORMAT_xRGB)
    for (gsize i = format == GST_VIDEO_FORMAT_RGBx ? 3 : 0; i < out.size; i += 4)
      expected[i] = 255;
  gst_buffer_unmap (buffer, &map);
  GstVideoCropMeta *meta = gst_buffer_add_video_crop_meta (buffer);
  meta->x = r.x;
  meta->y = r.y;
  meta->width = r.width;
  meta->height = r.height;
  GST_BUFFER_PTS (buffer) = index * GST_SECOND / 30;
  GST_BUFFER_DURATION (buffer) = GST_SECOND / 30;
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), g_steal_pointer (&buffer)),
                   ==, GST_FLOW_OK);
  g_autoptr(GstSample) sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 2 * GST_SECOND);
  g_assert_nonnull (sample);
  GstVideoInfo actual;
  g_assert_true (gst_video_info_from_caps (&actual, gst_sample_get_caps (sample)));
  g_assert_cmpint (actual.width, ==, out.width);
  g_assert_cmpint (actual.height, ==, out.height);
  g_assert_cmpint (GST_VIDEO_INFO_FORMAT (&actual), ==, format);
  GstBuffer *result = gst_sample_get_buffer (sample);
  g_assert_null (gst_buffer_get_video_crop_meta (result));
  g_assert_cmpuint (GST_BUFFER_PTS (result), ==, index * GST_SECOND / 30);
  g_assert_true (gst_buffer_map (result, &map, GST_MAP_READ));
  g_assert_cmpuint (map.size, ==, out.size);
  for (gsize i = 0; i < out.size; i++)
    if (map.data[i] != expected[i])
      g_error ("Frame %u byte %zu: got %u expected %u", index, i, map.data[i], expected[i]);
  gst_buffer_unmap (result, &map);
}

static void
test_resize (void)
{
  g_autoptr(GstElement) pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *crop = nd_capture_source_new_crop ();
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  g_object_set (source, "format", GST_FORMAT_TIME, "is-live", TRUE, NULL);
  g_object_set (sink, "sync", FALSE, "async", FALSE, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, crop, sink, NULL);
  g_assert_true (gst_element_link_many (source, crop, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  guint n = 0;
  check_region (source, sink, GST_VIDEO_FORMAT_RGB, 43, 97, (Rect) { 5, 7, 33, 81 }, n++);
  check_region (source, sink, GST_VIDEO_FORMAT_RGB, 257, 51, (Rect) { 3, 2, 249, 45 }, n++);
  check_region (source, sink, GST_VIDEO_FORMAT_RGBx, 65, 45, (Rect) { 1, 3, 63, 41 }, n++);
  check_region (source, sink, GST_VIDEO_FORMAT_xRGB, 65, 45, (Rect) { 2, 4, 63, 41 }, n++);
  const GstVideoFormat formats[] = { GST_VIDEO_FORMAT_I420, GST_VIDEO_FORMAT_NV12,
                                     GST_VIDEO_FORMAT_YV12, GST_VIDEO_FORMAT_NV21 };
  for (guint i = 0; i < G_N_ELEMENTS (formats); i++)
    {
      check_region (source, sink, formats[i], 16, 12, (Rect) { 3, 1, 8, 6 }, n++);
      check_region (source, sink, formats[i], 16, 12, (Rect) { 2, 2, 7, 5 }, n++);
      check_region (source, sink, formats[i], 16, 12, (Rect) { 1, 1, 1, 1 }, n++);
      check_region (source, sink, formats[i], 17, 13, (Rect) { 2, 2, 15, 11 }, n++);
    }
  gst_element_set_state (pipeline, GST_STATE_NULL);
}

/* Drive the sink pad synchronously: an immediate image is already available
 * when chain returns. Delayed output must work without a GLib main loop. */
static void
send_frame (GstPad *pad, guint index, guint8 level, guint x)
{
  GstBuffer *buffer = gst_buffer_new_allocate (NULL, 16 * 12 * 4, NULL);
  gst_buffer_memset (buffer, 0, 0, 16 * 12 * 4);
  /* One non-zero component at the last visible pixel is not black. */
  gst_buffer_fill (buffer, ((9 * 16 + x + 7) * 4) + 2, &level, 1);
  GstVideoCropMeta *meta = gst_buffer_add_video_crop_meta (buffer);
  meta->x = x;
  meta->y = 2;
  meta->width = meta->height = 8;
  GST_BUFFER_PTS (buffer) = index * GST_SECOND / 30;
  GST_BUFFER_DURATION (buffer) = GST_SECOND / 30;
  g_assert_cmpint (gst_pad_chain (pad, buffer), ==, GST_FLOW_OK);
}

static void
expect_frame (GstAppSink *sink, guint index, guint8 level, GstClockTime wait)
{
  g_autoptr(GstSample) sample = gst_app_sink_try_pull_sample (sink, wait);
  g_assert_nonnull (sample);
  GstBuffer *buffer = gst_sample_get_buffer (sample);
  g_assert_cmpuint (GST_BUFFER_PTS (buffer), ==, index * GST_SECOND / 30);
  guint8 pixel;
  g_assert_cmpuint (gst_buffer_extract (buffer, 63 * 4 + 2, &pixel, 1), ==, 1);
  g_assert_cmpuint (pixel, ==, level);
}

static void
black_frames (gconstpointer data)
{
  gboolean window = GPOINTER_TO_INT (data);
  g_autoptr(GstElement) pipeline = gst_pipeline_new (NULL);
  GstElement *crop = window ? nd_capture_source_new_window_crop () : nd_capture_source_new_crop ();
  GstElement *output = gst_element_factory_make ("appsink", NULL);
  GstAppSink *sink = GST_APP_SINK (output);
  g_object_set (output, "sync", FALSE, "async", FALSE, NULL);
  gst_bin_add_many (GST_BIN (pipeline), crop, output, NULL);
  g_assert_true (gst_element_link (crop, output));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  g_autoptr(GstPad) pad = gst_element_get_static_pad (crop, "sink");
  g_autoptr(GstCaps) caps = gst_caps_from_string ("video/x-raw,format=BGRx,width=16,height=12,framerate=30/1");
  GstSegment segment;
  gst_segment_init (&segment, GST_FORMAT_TIME);
  g_assert_true (gst_pad_send_event (pad, gst_event_new_stream_start ("synthetic")));
  g_assert_true (gst_pad_send_event (pad, gst_event_new_caps (caps)));
  g_assert_true (gst_pad_send_event (pad, gst_event_new_segment (&segment)));
  send_frame (pad, 0, 0, 2);
  expect_frame (sink, 0, 0, 0);
  send_frame (pad, 1, 220, 2);
  expect_frame (sink, 1, 220, 0);
  send_frame (pad, 2, 0, 2);
  if (!window)
    {
      expect_frame (sink, 2, 0, 0);
      gst_element_set_state (pipeline, GST_STATE_NULL);
      return;
    }
  g_assert_null (gst_app_sink_try_pull_sample (sink, 15 * GST_MSECOND));
  send_frame (pad, 3, 20, 2);
  expect_frame (sink, 3, 20, 0);
  g_assert_null (gst_app_sink_try_pull_sample (sink, 150 * GST_MSECOND));

  gint64 start = g_get_monotonic_time ();
  send_frame (pad, 4, 0, 2);
  expect_frame (sink, 4, 0, 3 * GST_SECOND);
  g_assert_cmpint (g_get_monotonic_time () - start, >=, 1450 * G_TIME_SPAN_MILLISECOND);

  /* Transient black frames with crop jitter or DISCONT during a workspace
   * switch must be absorbed without flashing black. */
  send_frame (pad, 5, 200, 2);
  expect_frame (sink, 5, 200, 0);
  send_frame (pad, 6, 0, 2);
  send_frame (pad, 7, 0, 3);
  g_assert_null (gst_app_sink_try_pull_sample (sink, 50 * GST_MSECOND));
  send_frame (pad, 8, 200, 3);
  expect_frame (sink, 8, 200, 0);
  send_frame (pad, 9, 0, 3);
  g_autoptr(GstCaps) rgb = gst_caps_from_string ("video/x-raw,format=RGBx,width=16,height=12,framerate=30/1");
  g_assert_true (gst_pad_send_event (pad, gst_event_new_caps (rgb)));
  send_frame (pad, 10, 0, 3);
  expect_frame (sink, 10, 0, 0);
  g_assert_null (gst_app_sink_try_pull_sample (sink, 550 * GST_MSECOND));

  send_frame (pad, 11, 180, 3);
  expect_frame (sink, 11, 180, 0);
  send_frame (pad, 12, 0, 3);
  g_assert_true (gst_pad_send_event (pad, gst_event_new_flush_start ()));
  g_assert_true (gst_pad_send_event (pad, gst_event_new_flush_stop (TRUE)));
  g_assert_true (gst_pad_send_event (pad, gst_event_new_segment (&segment)));
  g_assert_null (gst_app_sink_try_pull_sample (sink, 550 * GST_MSECOND));
  send_frame (pad, 13, 180, 3);
  expect_frame (sink, 13, 180, 0);
  send_frame (pad, 14, 0, 3);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  g_usleep (550 * G_TIME_SPAN_MILLISECOND);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  g_test_add_data_func ("/capture/crop", GINT_TO_POINTER (FALSE), exercise);
  g_test_add_data_func ("/capture/hold", GINT_TO_POINTER (TRUE), exercise);
  g_test_add_func ("/capture/resize-privacy", test_resize);
  g_test_add_data_func ("/capture/window-black", GINT_TO_POINTER (TRUE), black_frames);
  g_test_add_data_func ("/capture/screen-black", GINT_TO_POINTER (FALSE), black_frames);
  return g_test_run ();
}
