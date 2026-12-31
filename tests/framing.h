/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

/* Move the factory's actual geometry elements into an isolated pipeline.
 * The bridge changes size without restarting, just like a resized window. */
static void
check_framing_size (GstBin *bin, const gchar *prefix, gboolean fill, gint output_w, gint output_h)
{
  g_autofree gchar *channel = g_uuid_string_random ();
  g_autoptr(GstElement) pipeline = gst_pipeline_new (NULL);
  GstElement *src = gst_element_factory_make ("appsrc", NULL);
  GstElement *send = gst_element_factory_make ("intervideosink", NULL);
  GstElement *recv = gst_element_factory_make ("intervideosrc", NULL);
  GstElement *out = gst_element_factory_make ("appsink", NULL);
  const gchar *names[] = { "fill-crop", "scale", "sinkfilter" };
  const gint sizes[][2] = { { 241, 427 }, { 801, 201 }, { 319, 239 } };

  g_object_set (src, "is-live", TRUE, "format", GST_FORMAT_TIME, "do-timestamp", TRUE, NULL);
  g_object_set (send, "channel", channel, "sync", FALSE, "async", FALSE, NULL);
  g_object_set (recv, "channel", channel, "timeout", G_MAXUINT64, NULL);
  g_object_set (out, "sync", FALSE, "max-buffers", 2u, "drop", TRUE, NULL);
  gst_bin_add_many (GST_BIN (pipeline), src, send, recv, out, NULL);
  g_assert_true (gst_element_link (src, send));
  GstElement *previous = recv;
  for (guint i = fill ? 0 : 1; i < G_N_ELEMENTS (names); i++)
    {
      g_autofree gchar *name = g_strdup_printf ("%s-%s", prefix, names[i]);
      g_autoptr(GstElement) element = gst_bin_get_by_name (bin, name);
      g_assert_nonnull (element);
      g_assert_true (gst_bin_remove (bin, element));
      g_assert_true (gst_bin_add (GST_BIN (pipeline), element));
      g_assert_true (gst_element_link (previous, element));
      previous = element;
    }
  g_assert_true (gst_element_link (previous, out));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  for (guint i = 0; i < G_N_ELEMENTS (sizes); i++)
    {
      gint w = sizes[i][0], h = sizes[i][1];
      guint8 value = 100 + 60 * i;
      g_autoptr(GstCaps) caps = gst_caps_new_simple ("video/x-raw",
        "format", G_TYPE_STRING, "BGRx", "width", G_TYPE_INT, w, "height", G_TYPE_INT, h,
        "framerate", GST_TYPE_FRACTION, 30, 1, "pixel-aspect-ratio", GST_TYPE_FRACTION, 1, 1, NULL);
      g_autoptr(GstBuffer) buffer = gst_buffer_new_allocate (NULL, w * h * 4, NULL);
      GstFlowReturn flow;
      gst_buffer_memset (buffer, 0, value, w * h * 4);
      g_object_set (src, "caps", caps, NULL);
      g_signal_emit_by_name (src, "push-buffer", buffer, &flow);
      g_assert_cmpint (flow, ==, GST_FLOW_OK);
      for (guint attempt = 0; ; attempt++)
        {
          g_autoptr(GstSample) sample = NULL;
          g_assert_cmpuint (attempt, <, 60);
          g_signal_emit_by_name (out, "try-pull-sample", GST_SECOND * 2, &sample);
          g_assert_nonnull (sample);
          GstBuffer *frame = gst_sample_get_buffer (sample);
          GstMapInfo map;
          g_assert_true (gst_buffer_map (frame, &map, GST_MAP_READ));
          g_assert_cmpuint (map.size, >=, output_w * output_h * 4);
          gboolean current = map.data[(output_h / 2 * output_w + output_w / 2) * 4] == value;
          if (current)
            {
              gint num, den, actual_w, actual_h;
              GstStructure *s = gst_caps_get_structure (gst_sample_get_caps (sample), 0);
              g_assert_true (gst_structure_get_int (s, "width", &actual_w));
              g_assert_true (gst_structure_get_int (s, "height", &actual_h));
              g_assert_cmpint (actual_w, ==, output_w);
              g_assert_cmpint (actual_h, ==, output_h);
              g_assert_true (gst_structure_get_fraction (s, "pixel-aspect-ratio", &num, &den));
              g_assert_cmpint (num, ==, den);
              gint width = 0, height = 0;
              for (gint x = 0; x < output_w; x++)
                width += map.data[(output_h / 2 * output_w + x) * 4] > value / 2;
              for (gint y = 0; y < output_h; y++)
                height += map.data[(y * output_w + output_w / 2) * 4] > value / 2;
              g_assert_cmpint (ABS (width - (fill ? output_w : MIN (output_w, output_h * w / h))), <=, 2);
              g_assert_cmpint (ABS (height - (fill ? output_h : MIN (output_h, output_w * h / w))), <=, 2);
            }
          gst_buffer_unmap (frame, &map);
          if (current)
            break;
        }
    }
  gst_element_set_state (pipeline, GST_STATE_NULL);
}

static inline void
check_framing (GstBin *bin, const gchar *prefix, gboolean fill)
{
  check_framing_size (bin, prefix, fill, 1920, 1080);
}
