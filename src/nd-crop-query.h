/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <gst/gst.h>

/* aspectratiocrop can subtract the previous crop from a new, smaller
 * input size during a CAPS query. Ask videoscale directly for its rate
 * and formats. The actual CAPS event still traverses the crop element. */
static GstPadProbeReturn
nd_crop_query_resize (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  GstQuery *query = GST_PAD_PROBE_INFO_QUERY (info);
  if (GST_QUERY_TYPE (query) == GST_QUERY_CAPS)
    {
      GstCaps *filter;
      gint w, h;
      gst_query_parse_caps (query, &filter);
      if (filter && gst_caps_get_size (filter) == 1 &&
          gst_structure_get_int (gst_caps_get_structure (filter, 0), "width", &w) &&
          gst_structure_get_int (gst_caps_get_structure (filter, 0), "height", &h))
        {
          g_autoptr(GstElement) parent = gst_pad_get_parent_element (pad);
          if (!parent)
            return GST_PAD_PROBE_OK;
          g_autoptr(GstPad) src = gst_element_get_static_pad (parent, "src");
          if (!src || !gst_pad_is_linked (src))
            return GST_PAD_PROBE_OK;
          g_autoptr(GstCaps) caps = gst_pad_peer_query_caps (src, filter);
          gst_query_set_caps_result (query, caps);
          return GST_PAD_PROBE_HANDLED;
        }
    }
  return GST_PAD_PROBE_OK;
}
