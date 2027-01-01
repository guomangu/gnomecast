/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-capture-source.h"
#include <fcntl.h>
#include <sys/socket.h>
#include <gst/base/gstbasesrc.h>
#include <unistd.h>
#include <gst/video/video.h>
#include <string.h>

/* Only CPU-readable raw formats with a known byte layout. Copy the visible
 * rectangle into fresh memory before the intervideo hand-off. In particular,
 * never forward a crop as metadata on a larger, still readable buffer. */
#define CROP_CAPS "video/x-raw,format=(string){ RGB, BGR, RGBx, BGRx, xRGB, xBGR, RGBA, BGRA, ARGB, ABGR, GRAY8, I420, YV12, NV12, NV21 }"

#define WINDOW_BLACK_HOLD_MS 1500

typedef struct
{
  GstElement parent;
  GstPad *src;
  GstVideoInfo input;
  GstCaps *caps;
  gint width, height;
  gint pending_width, pending_height;
  gboolean window, previous_visible;
  guint x, y;
  GstClockID deadline;
  gint64 due_us;
  GstBuffer *black;
} NdPortalCrop;

typedef GstElementClass NdPortalCropClass;
static GType nd_portal_crop_get_type (void);
G_DEFINE_TYPE (NdPortalCrop, nd_portal_crop, GST_TYPE_ELEMENT)

static GstStaticPadTemplate crop_in = GST_STATIC_PAD_TEMPLATE ("sink", GST_PAD_SINK,
  GST_PAD_ALWAYS, GST_STATIC_CAPS (CROP_CAPS));
static GstStaticPadTemplate crop_out = GST_STATIC_PAD_TEMPLATE ("src", GST_PAD_SRC,
  GST_PAD_ALWAYS, GST_STATIC_CAPS (CROP_CAPS));

/* All pending-frame state belongs to the sink pad's stream lock. A clock
 * callback only schedules work: it never blocks the shared clock thread on
 * the stream lock or on downstream backpressure. */
static void
cancel_black_timer (NdPortalCrop *self)
{
  if (self->deadline)
    {
      gst_clock_id_unschedule (self->deadline);
      g_clear_pointer (&self->deadline, gst_clock_id_unref);
    }
  gst_clear_buffer (&self->black);
  self->pending_width = self->pending_height = 0;
}

static void
reset_black (NdPortalCrop *self)
{
  cancel_black_timer (self);
  self->previous_visible = FALSE;
}

static gboolean crop_set_size (NdPortalCrop *self, gint width, gint height);

static void
release_black (GstElement *element, gpointer data)
{
  NdPortalCrop *self = (NdPortalCrop *) element;
  g_autoptr(GstPad) sink = gst_element_get_static_pad (element, "sink");
  if (!sink)
    return;
  GST_PAD_STREAM_LOCK (sink);
  if (self->deadline == data)
    {
      GstBuffer *black = g_steal_pointer (&self->black);
      gint pw = self->pending_width;
      gint ph = self->pending_height;
      reset_black (self);
      if (gst_pad_is_active (sink) && !GST_PAD_IS_FLUSHING (sink) &&
          (!pw || !ph || crop_set_size (self, pw, ph)))
        gst_pad_push (self->src, black);
      else
        gst_buffer_unref (black);
    }
  GST_PAD_STREAM_UNLOCK (sink);
}

static gboolean
black_due (GstClock *clock G_GNUC_UNUSED, GstClockTime time G_GNUC_UNUSED,
           GstClockID id, gpointer data)
{
  gst_element_call_async (GST_ELEMENT (data), release_black, gst_clock_id_ref (id),
                          (GDestroyNotify) gst_clock_id_unref);
  return FALSE;
}

static gboolean
uniform_black (const GstVideoInfo *info, const guint8 *data, GstVideoColorRange range)
{
  /* Catch exact black, fully transparent cleared buffers, and near-black
   * compositor fade-out frames emitted during GNOME workspace switches. */
  gboolean yuv = GST_VIDEO_INFO_IS_YUV (info);
  gboolean has_alpha = GST_VIDEO_INFO_HAS_ALPHA (info);
  if (has_alpha)
    {
      const guint8 *abase = data + GST_VIDEO_INFO_COMP_OFFSET (info, 3);
      gint astep = GST_VIDEO_INFO_COMP_PSTRIDE (info, 3);
      gboolean all_transparent = TRUE;
      for (gint row = 0; row < GST_VIDEO_INFO_COMP_HEIGHT (info, 3) && all_transparent; row++)
        {
          const guint8 *line = abase + (gsize) row * GST_VIDEO_INFO_COMP_STRIDE (info, 3);
          for (gint col = 0; col < GST_VIDEO_INFO_COMP_WIDTH (info, 3); col++)
            if (line[(gsize) col * astep] != 0)
              {
                all_transparent = FALSE;
                break;
              }
        }
      if (all_transparent)
        return TRUE;
    }
  guint channels = GST_VIDEO_INFO_IS_GRAY (info) ? 1 : 3;
  for (guint c = 0; c < channels; c++)
    {
      const guint8 *base = data + GST_VIDEO_INFO_COMP_OFFSET (info, c);
      gint step = GST_VIDEO_INFO_COMP_PSTRIDE (info, c);
      gint max_luma = (yuv && !c) ? (range == GST_VIDEO_COLOR_RANGE_16_235 ? 24 : 8) : 8;
      for (gint row = 0; row < GST_VIDEO_INFO_COMP_HEIGHT (info, c); row++)
        {
          const guint8 *line = base + (gsize) row * GST_VIDEO_INFO_COMP_STRIDE (info, c);
          for (gint col = 0; col < GST_VIDEO_INFO_COMP_WIDTH (info, c); col++)
            {
              guint8 v = line[(gsize) col * step];
              if (yuv && c)
                {
                  if (v < 120 || v > 136)
                    return FALSE;
                }
              else if (v > max_luma)
                return FALSE;
            }
        }
    }
  return TRUE;
}

static GstStateChangeReturn
crop_change_state (GstElement *element, GstStateChange transition)
{
  GstStateChangeReturn result = GST_ELEMENT_CLASS (nd_portal_crop_parent_class)->change_state (element, transition);
  if (transition == GST_STATE_CHANGE_PAUSED_TO_READY)
    {
      g_autoptr(GstPad) sink = gst_element_get_static_pad (element, "sink");
      GST_PAD_STREAM_LOCK (sink);
      reset_black ((NdPortalCrop *) element);
      GST_PAD_STREAM_UNLOCK (sink);
    }
  return result;
}

static gboolean
crop_set_size (NdPortalCrop *self, gint width, gint height)
{
  if (width == self->width && height == self->height)
    return TRUE;
  g_autoptr (GstCaps) caps = gst_caps_copy (self->caps);
  gst_caps_set_simple (caps, "width", G_TYPE_INT, width, "height", G_TYPE_INT, height, NULL);
  if (!gst_pad_set_caps (self->src, caps))
    return FALSE;
  self->width = width;
  self->height = height;
  return TRUE;
}

static gboolean
crop_query (GstPad *pad, GstObject *parent, GstQuery *query)
{
  if (GST_QUERY_TYPE (query) == GST_QUERY_ALLOCATION)
    {
      gst_query_add_allocation_meta (query, GST_VIDEO_META_API_TYPE, NULL);
      gst_query_add_allocation_meta (query, GST_VIDEO_CROP_META_API_TYPE, NULL);
      return TRUE;
    }
  return gst_pad_query_default (pad, parent, query);
}

static gboolean
crop_event (GstPad *pad, GstObject *parent, GstEvent *event)
{
  NdPortalCrop *self = (NdPortalCrop *) parent;

  /* FLUSH_START is not serialized. The flushing pad rejects pending data
   * until the serialized FLUSH_STOP resets the previous generation.
   * Keep previous_visible across SEGMENT events emitted during workspace
   * switches so transient black frames are still absorbed. */
  switch (GST_EVENT_TYPE (event))
    {
    case GST_EVENT_CAPS:
    case GST_EVENT_STREAM_START:
    case GST_EVENT_FLUSH_STOP:
    case GST_EVENT_EOS:
      reset_black (self);
      break;
    default:
      break;
    }
  if (GST_EVENT_TYPE (event) == GST_EVENT_CAPS)
    {
      GstCaps *caps;
      gst_event_parse_caps (event, &caps);
      gboolean valid = gst_video_info_from_caps (&self->input, caps);
      gst_caps_replace (&self->caps, valid ? caps : NULL);
      gst_event_unref (event);
      self->width = self->height = 0;
      return valid && crop_set_size (self, self->input.width, self->input.height);
    }
  return gst_pad_event_default (pad, parent, event);
}

static gboolean
copy_visible (GstVideoInfo *input, GstVideoInfo *output, GstBuffer *in,
              guint8 *destination, guint x, guint y)
{
  GstVideoMeta *meta = gst_buffer_get_video_meta (in);
  GstMapInfo map;
  guint planes = GST_VIDEO_INFO_N_PLANES (input);
  if (meta && (meta->n_planes != planes || meta->format != GST_VIDEO_INFO_FORMAT (input) ||
               meta->width != (guint) input->width || meta->height != (guint) input->height))
    return FALSE;
  if (!gst_buffer_map (in, &map, GST_MAP_READ))
    return FALSE;

  gboolean valid = TRUE;
  gsize previous_end = 0;
  for (guint i = 0; i < planes && valid; i++)
    {
      /* All supported planar formats are 4:2:0. In NV12/NV21 the
       * component stride includes both interleaved chroma bytes. */
      guint step = GST_VIDEO_INFO_COMP_PSTRIDE (input, i);
      guint rows = GST_VIDEO_INFO_COMP_HEIGHT (output, i);
      guint columns = GST_VIDEO_INFO_COMP_WIDTH (output, i);
      gsize bytes = (gsize) columns * step;
      gint stride = meta ? meta->stride[i] : input->stride[i];
      gsize start = meta ? meta->offset[i] : input->offset[i];
      gsize full_row = (gsize) GST_VIDEO_INFO_COMP_WIDTH (input, i) * step;
      guint full_rows = GST_VIDEO_INFO_COMP_HEIGHT (input, i);
      if (stride <= 0 || full_row > (gsize) stride || start < previous_end ||
          start > map.size || full_row > map.size - start ||
          full_rows - 1 > (map.size - start - full_row) / stride)
        {
          valid = FALSE;
          break;
        }
      previous_end = start + (gsize) (full_rows - 1) * stride + full_row;

      guint left = x, top = y, visible_cols = columns, visible_rows = rows;
      if (i)
        {
          /* A chroma sample shared with a hidden pixel is private. Round
           * inward, except at the physical edge of an odd-sized frame.
           * Extend the last safe sample instead of dropping the frame
           * (intervideo would otherwise repeat the previous window). */
          guint right = x + output->width, bottom = y + output->height;
          left = (x + 1) / 2;
          top = (y + 1) / 2;
          guint end_x = (right + (right == (guint) input->width)) / 2;
          guint end_y = (bottom + (bottom == (guint) input->height)) / 2;
          visible_cols = end_x > left ? end_x - left : 0;
          visible_rows = end_y > top ? end_y - top : 0;
        }
      for (guint row = 0; row < rows; row++)
        {
          guint8 *dest = destination + output->offset[i] + (gsize) row * output->stride[i];
          if (!visible_cols || !visible_rows)
            {
              memset (dest, 128, bytes);
              continue;
            }
          gsize pos = start + (gsize) (top + MIN (row, visible_rows - 1)) * stride;
          memcpy (dest, map.data + pos + (gsize) left * step, (gsize) visible_cols * step);
          for (guint col = visible_cols; col < columns; col++)
            memcpy (dest + col * step, dest + (visible_cols - 1) * step, step);

          /* The unused byte in packed RGB is not an alpha channel. */
          GstVideoFormat format = GST_VIDEO_INFO_FORMAT (input);
          if (format == GST_VIDEO_FORMAT_RGBx || format == GST_VIDEO_FORMAT_BGRx ||
              format == GST_VIDEO_FORMAT_xRGB || format == GST_VIDEO_FORMAT_xBGR)
            {
              guint unused = format == GST_VIDEO_FORMAT_RGBx || format == GST_VIDEO_FORMAT_BGRx ? 3 : 0;
              for (guint col = 0; col < columns; col++)
                dest[col * 4 + unused] = 255;
            }
          else if (format == GST_VIDEO_FORMAT_RGBA || format == GST_VIDEO_FORMAT_BGRA ||
                   format == GST_VIDEO_FORMAT_ARGB || format == GST_VIDEO_FORMAT_ABGR)
            {
              /* Compensate GNOME Overview premultiplied opacity dimming so
               * window brightness stays steady on remote displays. */
              guint aidx = (format == GST_VIDEO_FORMAT_RGBA || format == GST_VIDEO_FORMAT_BGRA) ? 3 : 0;
              for (guint col = 0; col < columns; col++)
                {
                  guint8 *px = dest + col * 4;
                  guint8 a = px[aidx];
                  if (a >= 160 && a < 255)
                    {
                      for (guint ch = 0; ch < 4; ch++)
                        if (ch != aidx)
                          px[ch] = (guint8) MIN (255, ((guint) px[ch] * 255 + a / 2) / a);
                      px[aidx] = 255;
                    }
                }
            }
        }
    }
  gst_buffer_unmap (in, &map);
  return valid;
}

static GstFlowReturn
crop_chain (GstPad *pad G_GNUC_UNUSED, GstObject *parent, GstBuffer *input)
{
  NdPortalCrop *self = (NdPortalCrop *) parent;
  g_autoptr (GstBuffer) buffer = input;
  GstVideoCropMeta *crop = gst_buffer_get_video_crop_meta (buffer);
  GstVideoInfo output;

  if (!self->caps)
    return GST_FLOW_NOT_NEGOTIATED;
  guint w = self->input.width, h = self->input.height;
  guint x = crop ? crop->x : 0, y = crop ? crop->y : 0;
  guint width = crop ? crop->width : w, height = crop ? crop->height : h;
  if ((crop && gst_buffer_get_n_meta (buffer, GST_VIDEO_CROP_META_API_TYPE) != 1) ||
      !width || !height || x >= w || y >= h || width > w - x || height > h - y)
    {
      cancel_black_timer (self);
      return GST_FLOW_OK;
    }
  if (!gst_video_info_set_format (&output, GST_VIDEO_INFO_FORMAT (&self->input), width, height))
    return GST_FLOW_ERROR;
  g_autoptr (GstBuffer) out = gst_buffer_new_allocate (NULL, output.size, NULL);
  GstMapInfo dest;
  if (!out || !gst_buffer_map (out, &dest, GST_MAP_WRITE))
    return GST_FLOW_ERROR;
  /* Packed rows without padding are completely overwritten below. */
  if (GST_VIDEO_INFO_N_PLANES (&output) != 1 ||
      (gsize) output.stride[0] != (gsize) width * GST_VIDEO_INFO_COMP_PSTRIDE (&output, 0))
    memset (dest.data, 0, dest.size);
  gboolean valid = copy_visible (&self->input, &output, input, dest.data, x, y);
  gboolean black = valid && self->window &&
    uniform_black (&output, dest.data, self->input.colorimetry.range);
  gst_buffer_unmap (out, &dest);
  if (!valid)
    {
      cancel_black_timer (self);
      return GST_FLOW_OK;
    }
  gst_buffer_copy_into (out, buffer, GST_BUFFER_COPY_TIMESTAMPS, 0, -1);
  /* A due clock callback can be waiting for this very stream lock. In
   * that case commit the transition before processing a later frame. */
  if (self->deadline && g_get_monotonic_time () >= self->due_us)
    {
      GstBuffer *pending = g_steal_pointer (&self->black);
      gint pw = self->pending_width;
      gint ph = self->pending_height;
      reset_black (self);
      if (pw && ph && !crop_set_size (self, pw, ph))
        {
          gst_buffer_unref (pending);
          return GST_FLOW_NOT_NEGOTIATED;
        }
      GstFlowReturn flow = gst_pad_push (self->src, pending);
      if (flow != GST_FLOW_OK)
        return flow;
    }
  /* Hold transient black frames across workspace switches, even when
   * DISCONT is set or the compositor temporarily shifts the crop rect. */
  if (self->window && black && self->previous_visible)
    {
      if (self->deadline)
        {
          gst_buffer_replace (&self->black, out);
          self->pending_width = width;
          self->pending_height = height;
          return GST_FLOW_OK;
        }
      g_autoptr(GstClock) clock = gst_system_clock_obtain ();
      self->due_us = g_get_monotonic_time () + WINDOW_BLACK_HOLD_MS * G_TIME_SPAN_MILLISECOND;
      self->deadline = gst_clock_new_single_shot_id (clock,
                                                     gst_clock_get_time (clock) + WINDOW_BLACK_HOLD_MS * GST_MSECOND);
      self->black = gst_buffer_ref (out);
      self->pending_width = width;
      self->pending_height = height;
      if (gst_clock_id_wait_async (self->deadline, black_due, gst_object_ref (self),
                                   (GDestroyNotify) gst_object_unref) == GST_CLOCK_OK)
        return GST_FLOW_OK;
    }
  reset_black (self);
  self->x = x;
  self->y = y;
  if (!crop_set_size (self, width, height))
    return GST_FLOW_NOT_NEGOTIATED;
  self->previous_visible = self->window && !black;
  return gst_pad_push (self->src, g_steal_pointer (&out));
}

static void
nd_portal_crop_finalize (GObject *object)
{
  NdPortalCrop *self = (NdPortalCrop *) object;
  reset_black (self);
  gst_clear_caps (&self->caps);
  G_OBJECT_CLASS (nd_portal_crop_parent_class)->finalize (object);
}

static void
nd_portal_crop_class_init (NdPortalCropClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_portal_crop_finalize;
  klass->change_state = crop_change_state;
  gst_element_class_set_static_metadata (klass, "Portal crop", "Filter/Video",
                                         "Copy only the visible portal region", "Gnomecast");
  gst_element_class_add_static_pad_template (klass, &crop_in);
  gst_element_class_add_static_pad_template (klass, &crop_out);
}

static void
nd_portal_crop_init (NdPortalCrop *self)
{
  GstPad *sink = gst_pad_new_from_static_template (&crop_in, "sink");
  self->src = gst_pad_new_from_static_template (&crop_out, "src");
  gst_pad_set_query_function (sink, crop_query);
  gst_pad_set_event_function (sink, crop_event);
  gst_pad_set_chain_function (sink, crop_chain);
  gst_element_add_pad (GST_ELEMENT (self), sink);
  gst_element_add_pad (GST_ELEMENT (self), self->src);
}

GstElement *
nd_capture_source_new_crop (void)
{
  return g_object_new (nd_portal_crop_get_type (), NULL);
}

GstElement *
nd_capture_source_new_window_crop (void)
{
  NdPortalCrop *self = g_object_new (nd_portal_crop_get_type (), NULL);
  self->window = TRUE;
  return GST_ELEMENT (self);
}

struct _NdCaptureSource
{
  GObject parent_instance;
  GMutex lock;
  GstElement *video;
  GstElement *audio;
  gboolean window;
};

G_DEFINE_TYPE (NdCaptureSource, nd_capture_source, G_TYPE_OBJECT)

static void
nd_capture_source_finalize (GObject *object)
{
  NdCaptureSource *self = ND_CAPTURE_SOURCE (object);

  gst_clear_object (&self->video);
  gst_clear_object (&self->audio);
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (nd_capture_source_parent_class)->finalize (object);
}

static void
nd_capture_source_class_init (NdCaptureSourceClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_capture_source_finalize;
}

static void
nd_capture_source_init (NdCaptureSource *self)
{
  g_mutex_init (&self->lock);
}

static gboolean
valid_stream (guint32 node, guint32 type)
{
  return node && node != G_MAXUINT32 && (type == 1 || type == 2 || type == 4);
}

gboolean
nd_capture_source_parse_streams (GVariant *streams, guint32 *node,
                                 guint32 *type, GError **error)
{
  g_autoptr (GVariant) props = NULL;
  g_autoptr (GVariant) kind = NULL;
  guint32 id = 0, source_type = 1;

  if (!node || !streams || !g_variant_is_of_type (streams, G_VARIANT_TYPE ("a(ua{sv})")) ||
      g_variant_n_children (streams) != 1)
    goto invalid;

  g_variant_get_child (streams, 0, "(u@a{sv})", &id, &props);
  kind = g_variant_lookup_value (props, "source_type", NULL);
  if (kind)
    {
      if (!g_variant_is_of_type (kind, G_VARIANT_TYPE_UINT32))
        goto invalid;
      source_type = g_variant_get_uint32 (kind);
    }
  if (!valid_stream (id, source_type))
    goto invalid;

  *node = id;
  if (type)
    *type = source_type;
  return TRUE;

invalid:
  g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                       "Expected one valid portal stream");
  return FALSE;
}

GstElement *
nd_capture_source_new_silence (void)
{
  GstElement *src = gst_element_factory_make ("audiotestsrc", NULL);
  if (src)
    {
      gst_util_set_object_arg (G_OBJECT (src), "wave", "silence");
      g_object_set (src, "volume", 0.0, "is-live", TRUE, NULL);
    }
  return src;
}

gboolean
nd_capture_source_valid_fd (int fd)
{
  struct sockaddr_storage peer;
  socklen_t length = sizeof peer;
  int type = 0;
  socklen_t size = sizeof type;
  return fd >= 0 && getpeername (fd, (struct sockaddr *) &peer, &length) == 0 &&
         peer.ss_family == AF_UNIX &&
         getsockopt (fd, SOL_SOCKET, SO_TYPE, &type, &size) == 0 &&
         type == SOCK_STREAM && fcntl (fd, F_SETFD, FD_CLOEXEC) == 0;
}

static void
release_fd (gpointer data)
{
  int *fd = data;
  close (*fd);
  g_free (fd);
}

static GstElement *
add_element (GstElement *bin, const gchar *factory, const gchar *name, GError **error)
{
  GstElement *element = gst_element_factory_make (factory, name);
  if (!element || !gst_bin_add (GST_BIN (bin), element))
    {
      gst_clear_object (&element);
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                   "Cannot create capture element %s", factory);
      return NULL;
    }
  return element;
}

static NdCaptureSource *
prepare (gboolean x11, int fd, guint32 node, guint32 type, GstElement *audio, GError **error)
{
  g_autoptr (NdCaptureSource) self = g_object_new (ND_TYPE_CAPTURE_SOURCE, NULL);
  g_autofree gchar *channel = g_uuid_string_random ();
  g_autoptr (GstPad) target = NULL;
  GstElement *src, *sink, *bridge;
  GstPad *ghost;

  self->window = !x11 && type == 2;
  self->audio = audio;
  if (audio && g_object_is_floating (audio))
    gst_object_ref_sink (audio);

  if (!x11 && (!valid_stream (node, type) || !nd_capture_source_valid_fd (fd)))
    {
      if (fd >= 0)
        close (fd);
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Invalid PipeWire descriptor or stream");
      return NULL;
    }

  self->video = gst_object_ref_sink (gst_bin_new ("screencast source bin"));
  src = add_element (self->video, x11 ? "ximagesrc" : "pipewiresrc",
                     x11 ? "X11 screencast source" : "portal-pipewire-source", error);
  if (!src)
    {
      if (fd >= 0)
        close (fd);
      return NULL;
    }
  if (!x11)
    {
      g_autofree gchar *path = g_strdup_printf ("%u", node);
      int *owned = g_new (int, 1);
      *owned = fd;
      /* The source may outlive the session when an RTSP client is draining. */
      g_object_set_data_full (G_OBJECT (src), "nd-portal-fd", owned, release_fd);
      g_object_set (src, "fd", fd, "path", path, "do-timestamp", TRUE, NULL);
      gst_base_src_set_live (GST_BASE_SRC (src), TRUE);
    }

  sink = add_element (self->video, "intervideosink", "inter video sink", error);
  if (!sink)
    return NULL;
  bridge = add_element (self->video, "intervideosrc", "screencastsrc", error);
  if (!bridge)
    return NULL;
  g_object_set (sink, "channel", channel, "max-lateness", (gint64) -1, "sync", FALSE, NULL);
  g_object_set (bridge, "channel", channel, "do-timestamp", FALSE, "timeout", G_MAXUINT64, NULL);

  if (!x11 && type == 4)
    {
      g_autoptr (GstCaps) caps = gst_caps_new_simple ("video/x-raw",
        "max-framerate", GST_TYPE_FRACTION, 30, 1, "width", G_TYPE_INT, 1920,
        "height", G_TYPE_INT, 1080, NULL);
      GstElement *filter = add_element (self->video, "capsfilter", "srcfilter", error);
      if (!filter)
        return NULL;
      g_object_set (filter, "caps", caps, NULL);
      if (!gst_element_link (src, filter))
        goto failed;
      src = filter;
    }
  if (!x11)
    {
      GstElement *crop = self->window ? nd_capture_source_new_window_crop () : nd_capture_source_new_crop ();
      if (!gst_bin_add (GST_BIN (self->video), crop))
        {
          gst_object_unref (crop);
          goto failed;
        }
      if (!gst_element_link (src, crop))
        goto failed;
      src = crop;
    }
  if (!gst_element_link (src, sink))
    goto failed;
  target = gst_element_get_static_pad (bridge, "src");
  if (!target)
    goto failed;
  ghost = gst_ghost_pad_new ("src", target);
  if (!ghost || !gst_element_add_pad (self->video, ghost))
    {
      gst_clear_object (&ghost);
      goto failed;
    }
  return g_steal_pointer (&self);

failed:
  g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED, "Cannot link capture pipeline");
  return NULL;
}

NdCaptureSource *
nd_capture_source_new_pipewire (int fd, guint32 node, guint32 type, GstElement *audio, GError **error)
{
  return prepare (FALSE, fd, node, type, audio, error);
}

NdCaptureSource *
nd_capture_source_new_x11 (GstElement *audio, GError **error)
{
  return prepare (TRUE, -1, 0, 0, audio, error);
}

void
nd_capture_source_set_economy (NdCaptureSource *self, gboolean economy)
{
  g_autoptr (GMutexLocker) locker = g_mutex_locker_new (&self->lock);
  if (self->video)
    g_object_set_data (G_OBJECT (self->video), "nd-economy", GINT_TO_POINTER (!!economy));
}

void
nd_capture_source_set_fill (NdCaptureSource *self, gboolean fill)
{
  g_autoptr (GMutexLocker) locker = g_mutex_locker_new (&self->lock);
  if (self->window && self->video)
    g_object_set_data (G_OBJECT (self->video), "nd-fill", GINT_TO_POINTER (!!fill));
}

GstElement *
nd_capture_source_take_video (NdCaptureSource *self)
{
  g_autoptr (GMutexLocker) locker = g_mutex_locker_new (&self->lock);
  return g_steal_pointer (&self->video);
}

GstElement *
nd_capture_source_take_audio (NdCaptureSource *self)
{
  g_autoptr (GMutexLocker) locker = g_mutex_locker_new (&self->lock);
  return g_steal_pointer (&self->audio);
}
