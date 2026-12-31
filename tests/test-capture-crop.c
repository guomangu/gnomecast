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

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  g_test_add_data_func ("/capture/crop", GINT_TO_POINTER (FALSE), exercise);
  g_test_add_data_func ("/capture/hold", GINT_TO_POINTER (TRUE), exercise);
  return g_test_run ();
}
