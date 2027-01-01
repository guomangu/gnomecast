/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-relay-stream.h"
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>

struct _NdRelayStream
{
  GObject parent_instance;

  gchar      *uri;
  gboolean    live;

  GMutex      lock;
  gboolean    stopped;
  GstElement *decoder;
  guint       bus_watch_id;
  GstElement *video_src;
  GstElement *audio_src;
};

G_DEFINE_TYPE (NdRelayStream, nd_relay_stream, G_TYPE_OBJECT)

static gboolean
on_decoder_bus_message (GstBus *bus, GstMessage *msg, gpointer user_data)
{
  if (GST_MESSAGE_TYPE (msg) == GST_MESSAGE_ERROR)
    {
      g_autoptr(GError) err = NULL;
      g_autofree gchar *dbg = NULL;
      gst_message_parse_error (msg, &err, &dbg);
      g_warning ("NdRelayStream decoder error: %s (%s)",
                 err ? err->message : "unknown", dbg ? dbg : "");
    }
  return TRUE;
}

static GstFlowReturn
on_new_sample (GstAppSink *sink, gpointer user_data)
{
  NdRelayStream *self = ND_RELAY_STREAM (user_data);
  gboolean is_video = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (sink), "nd-is-video"));
  g_autoptr(GstSample) sample = gst_app_sink_pull_sample (sink);
  if (!sample)
    return GST_FLOW_OK;

  g_mutex_lock (&self->lock);
  if (self->stopped)
    {
      g_mutex_unlock (&self->lock);
      return GST_FLOW_EOS;
    }
  GstElement *target = is_video ? self->video_src : self->audio_src;
  if (target)
    gst_object_ref (target);
  g_mutex_unlock (&self->lock);

  if (target)
    {
      GstCaps *caps = gst_sample_get_caps (sample);
      if (caps)
        {
          g_autoptr(GstCaps) cur = gst_app_src_get_caps (GST_APP_SRC (target));
          if (!cur || !gst_caps_is_equal (cur, caps))
            gst_app_src_set_caps (GST_APP_SRC (target), caps);
        }
      GstBuffer *buf = gst_sample_get_buffer (sample);
      if (buf)
        {
          GstBuffer *copy = gst_buffer_copy (buf);
          /* Let the downstream live appsrc (do-timestamp=TRUE) stamp buffers
           * against the sink's pipeline clock so non-zero source PTS never stalls. */
          GST_BUFFER_PTS (copy) = GST_CLOCK_TIME_NONE;
          GST_BUFFER_DTS (copy) = GST_CLOCK_TIME_NONE;
          gst_app_src_push_buffer (GST_APP_SRC (target), copy);
        }
      gst_object_unref (target);
    }

  return GST_FLOW_OK;
}

static void
on_pad_added (GstElement *src, GstPad *new_pad, gpointer user_data)
{
  NdRelayStream *self = ND_RELAY_STREAM (user_data);
  g_autoptr(GstCaps) caps = gst_pad_get_current_caps (new_pad);
  if (!caps)
    caps = gst_pad_query_caps (new_pad, NULL);
  if (!caps || gst_caps_is_empty (caps))
    return;

  GstStructure *s = gst_caps_get_structure (caps, 0);
  const gchar *name = gst_structure_get_name (s);
  gboolean is_video = g_str_has_prefix (name, "video/x-raw");
  gboolean is_audio = g_str_has_prefix (name, "audio/x-raw");
  if (!is_video && !is_audio)
    return;

  GstElement *queue = gst_element_factory_make ("queue", NULL);
  GstElement *conv = gst_element_factory_make (is_video ? "videoconvert" : "audioconvert", NULL);
  GstElement *resamp = is_audio ? gst_element_factory_make ("audioresample", NULL) : NULL;
  GstElement *capsf = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  if (!queue || !conv || !capsf || !sink || (is_audio && !resamp))
    {
      g_clear_pointer (&queue, gst_object_unref);
      g_clear_pointer (&conv, gst_object_unref);
      g_clear_pointer (&resamp, gst_object_unref);
      g_clear_pointer (&capsf, gst_object_unref);
      g_clear_pointer (&sink, gst_object_unref);
      return;
    }

  g_autoptr(GstCaps) target_caps = gst_caps_from_string (
    is_video ? "video/x-raw,format=I420" : "audio/x-raw,format=S16LE,rate=48000,channels=2");
  g_object_set (capsf, "caps", target_caps, NULL);

  /* Pace Matroska bursts before copying to timestamped live appsrcs. */
  gboolean immediate = self->live && !g_str_has_suffix (self->uri, ".mkv");
  g_object_set (queue, "leaky", immediate ? 2 : 0, "max-size-buffers", 8, NULL);
  g_object_set (sink,
                "emit-signals", FALSE,
                "sync", !immediate,
                "drop", self->live,
                "max-buffers", 4,
                NULL);
  g_object_set_data (G_OBJECT (sink), "nd-is-video", GINT_TO_POINTER (is_video));

  GstAppSinkCallbacks cbs = { 0 };
  cbs.new_sample = on_new_sample;
  gst_app_sink_set_callbacks (GST_APP_SINK (sink), &cbs, self, NULL);

  gboolean linked = FALSE;
  if (is_audio)
    {
      gst_bin_add_many (GST_BIN (self->decoder), queue, conv, resamp, capsf, sink, NULL);
      linked = gst_element_link_many (queue, conv, resamp, capsf, sink, NULL);
    }
  else
    {
      gst_bin_add_many (GST_BIN (self->decoder), queue, conv, capsf, sink, NULL);
      linked = gst_element_link_many (queue, conv, capsf, sink, NULL);
    }

  if (linked)
    {
      g_autoptr(GstPad) sink_pad = gst_element_get_static_pad (queue, "sink");
      if (gst_pad_link (new_pad, sink_pad) == GST_PAD_LINK_OK)
        {
          gst_element_sync_state_with_parent (queue);
          gst_element_sync_state_with_parent (conv);
          if (resamp)
            gst_element_sync_state_with_parent (resamp);
          gst_element_sync_state_with_parent (capsf);
          gst_element_sync_state_with_parent (sink);
          return;
        }
    }

  if (is_audio)
    gst_bin_remove_many (GST_BIN (self->decoder), queue, conv, resamp, capsf, sink, NULL);
  else
    gst_bin_remove_many (GST_BIN (self->decoder), queue, conv, capsf, sink, NULL);
}

static void
ensure_decoder_started (NdRelayStream *self)
{
  g_mutex_lock (&self->lock);
  if (self->stopped || self->decoder)
    {
      g_mutex_unlock (&self->lock);
      return;
    }
  GstElement *pipe = gst_pipeline_new ("nd-relay-decoder");
  GstElement *dec = gst_element_factory_make ("uridecodebin", "relay-uridecodebin");
  if (!pipe || !dec)
    {
      g_clear_pointer (&pipe, gst_object_unref);
      g_clear_pointer (&dec, gst_object_unref);
      g_mutex_unlock (&self->lock);
      return;
    }
  g_object_set (dec, "uri", self->uri, NULL);
  g_signal_connect (dec, "pad-added", G_CALLBACK (on_pad_added), self);
  gst_bin_add (GST_BIN (pipe), dec);
  g_autoptr(GstBus) bus = gst_element_get_bus (pipe);
  if (bus)
    self->bus_watch_id = gst_bus_add_watch (bus, on_decoder_bus_message, self);
  self->decoder = pipe;
  g_mutex_unlock (&self->lock);

  gst_element_set_state (pipe, GST_STATE_PLAYING);
}

static GstElement *
make_appsrc_bin (NdRelayStream *self, gboolean is_video)
{
  GstElement *bin = gst_bin_new (is_video ? "nd-relay-video" : "nd-relay-audio");
  GstElement *src = gst_element_factory_make ("appsrc", NULL);
  if (!bin || !src)
    {
      g_clear_pointer (&bin, gst_object_unref);
      g_clear_pointer (&src, gst_object_unref);
      return NULL;
    }
  g_object_set (src,
                "is-live", TRUE,
                "format", GST_FORMAT_TIME,
                "do-timestamp", TRUE,
                "block", FALSE,
                NULL);
  gst_bin_add (GST_BIN (bin), src);
  g_autoptr(GstPad) pad = gst_element_get_static_pad (src, "src");
  gst_element_add_pad (bin, gst_ghost_pad_new ("src", pad));

  g_mutex_lock (&self->lock);
  if (is_video)
    {
      g_clear_pointer (&self->video_src, gst_object_unref);
      self->video_src = gst_object_ref (src);
    }
  else
    {
      g_clear_pointer (&self->audio_src, gst_object_unref);
      self->audio_src = gst_object_ref (src);
    }
  g_mutex_unlock (&self->lock);

  ensure_decoder_started (self);
  return gst_object_ref_sink (bin);
}

GstElement *
nd_relay_stream_create_video (NdRelayStream *self)
{
  g_return_val_if_fail (ND_IS_RELAY_STREAM (self), NULL);
  return make_appsrc_bin (self, TRUE);
}

GstElement *
nd_relay_stream_create_audio (NdRelayStream *self)
{
  g_return_val_if_fail (ND_IS_RELAY_STREAM (self), NULL);
  return make_appsrc_bin (self, FALSE);
}

void
nd_relay_stream_stop (NdRelayStream *self)
{
  g_return_if_fail (ND_IS_RELAY_STREAM (self));
  g_mutex_lock (&self->lock);
  self->stopped = TRUE;
  g_clear_handle_id (&self->bus_watch_id, g_source_remove);
  GstElement *dec = g_steal_pointer (&self->decoder);
  GstElement *vsrc = g_steal_pointer (&self->video_src);
  GstElement *asrc = g_steal_pointer (&self->audio_src);
  g_mutex_unlock (&self->lock);

  if (vsrc)
    {
      gst_app_src_end_of_stream (GST_APP_SRC (vsrc));
      gst_object_unref (vsrc);
    }
  if (asrc)
    {
      gst_app_src_end_of_stream (GST_APP_SRC (asrc));
      gst_object_unref (asrc);
    }
  if (dec)
    {
      gst_element_set_state (dec, GST_STATE_NULL);
      gst_object_unref (dec);
    }
}

static void
nd_relay_stream_finalize (GObject *object)
{
  NdRelayStream *self = ND_RELAY_STREAM (object);
  nd_relay_stream_stop (self);
  g_free (self->uri);
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (nd_relay_stream_parent_class)->finalize (object);
}

static void
nd_relay_stream_class_init (NdRelayStreamClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_relay_stream_finalize;
}

static void
nd_relay_stream_init (NdRelayStream *self)
{
  g_mutex_init (&self->lock);
}

NdRelayStream *
nd_relay_stream_new (const gchar *uri, gboolean live)
{
  g_return_val_if_fail (uri != NULL && *uri != '\0', NULL);
  NdRelayStream *self = g_object_new (ND_TYPE_RELAY_STREAM, NULL);
  self->uri = g_strdup (uri);
  self->live = live;
  return self;
}
