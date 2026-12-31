/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-file-stream.h"
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>

enum { VIDEO, AUDIO, N_TRACKS };

typedef struct {
  GstElement *branch;
  GstAppSink *sink;
  GstAppSrc *src;
  gint active;
  GstBuffer *last;
  GstClockTime next;
  GstClockTime frozen;
} Track;

struct _NdFileStream {
  GObject parent;
  NdFileInfo *info;
  gchar *audio_id;
  GMainContext *context;
  Track tracks[N_TRACKS];
  gint started, stopped, paused, photo_seconds;
  const char *failure;
};

G_DEFINE_TYPE (NdFileStream, nd_file_stream, G_TYPE_OBJECT)

static const char *
track_id (NdFileStream *self, guint index)
{
  return index == VIDEO ? nd_file_info_get_video_id (self->info)
                        : self->audio_id;
}

static gint
select_stream (GstElement *decoder, GstStreamCollection *collection,
               GstStream *stream, NdFileStream *self)
{
  const char *id = gst_stream_get_stream_id (stream);
  return id && (g_strcmp0 (id, track_id (self, VIDEO)) == 0 ||
                g_strcmp0 (id, track_id (self, AUDIO)) == 0);
}

static void
pad_added (GstElement *decoder, GstPad *pad, NdFileStream *self)
{
  g_autofree char *id = gst_pad_get_stream_id (pad);
  g_autoptr(GstCaps) caps = gst_pad_get_current_caps (pad);
  if (!caps)
    caps = gst_pad_query_caps (pad, NULL);
  if (!id || !caps || gst_caps_is_empty (caps) || gst_caps_is_any (caps))
    return;
  for (guint i = 0; i < N_TRACKS; i++)
    {
      Track *t = &self->tracks[i];
      if (t->branch && g_strcmp0 (id, track_id (self, i)) == 0 &&
          gst_structure_has_name (gst_caps_get_structure (caps, 0),
                                  i == VIDEO ? "video/x-raw" : "audio/x-raw"))
        {
          g_autoptr(GstPad) target = gst_element_get_static_pad (t->branch, "sink");
          if (gst_pad_link (pad, target) != GST_PAD_LINK_OK)
            GST_ELEMENT_ERROR (decoder, STREAM, FAILED, ("File track link failed"), (NULL));
          return;
        }
    }
}

static gboolean
build (NdFileStream *self, GstElement *pipeline)
{
  GstElement *decoder = gst_element_factory_make ("uridecodebin3", NULL);
  if (!decoder)
    return FALSE;
  gst_bin_add (GST_BIN (pipeline), decoder);
  g_object_set (decoder, "uri", nd_file_info_get_uri (self->info), NULL);

  for (guint i = 0; i < N_TRACKS; i++)
    {
      Track *t = &self->tracks[i];
      gboolean black = i == VIDEO && !track_id (self, VIDEO);
      if (i == AUDIO && !track_id (self, AUDIO))
        continue;
      g_autofree char *freeze = nd_file_info_is_image (self->info) ?
        g_strdup_printf ("imagefreeze num-buffers=%d ! ", 30 * g_atomic_int_get (&self->photo_seconds)) : NULL;
      g_autofree char *description = g_strdup_printf (
        "%s ! %s%s ! appsink name=out max-buffers=2 sync=true qos=false",
        black ? "videotestsrc pattern=black ! video/x-raw,width=640,height=360" :
                "queue max-size-time=500000000 max-size-buffers=8",
        i == VIDEO && freeze ? freeze : "",
        i == VIDEO ? "videoconvert ! videoflip video-direction=auto ! videorate ! video/x-raw,format=I420,framerate=30/1" :
                     "audioconvert ! audioresample ! audio/x-raw,format=S16LE,rate=48000,channels=2,layout=interleaved");
      g_autoptr(GError) error = NULL;
      t->branch = gst_parse_bin_from_description (description, TRUE, &error);
      if (t->branch)
        gst_bin_add (GST_BIN (pipeline), t->branch);
      if (!t->branch || error)
        return FALSE;
      t->sink = GST_APP_SINK (gst_bin_get_by_name (GST_BIN (t->branch), "out"));
      if (!t->sink)
        return FALSE;
    }
  g_signal_connect (decoder, "select-stream", G_CALLBACK (select_stream), self);
  g_signal_connect (decoder, "pad-added", G_CALLBACK (pad_added), self);
  return TRUE;
}

static gboolean
notify_end (gpointer data)
{
  NdFileStream *self = data;
  if (!g_atomic_int_get (&self->stopped))
    {
      if (self->failure)
        g_signal_emit_by_name (self, "error", self->failure);
      else
        g_signal_emit_by_name (self, "eos");
    }
  return G_SOURCE_REMOVE;
}

static void
deliver (Track *t, GstBuffer *buffer, GstClockTime pts)
{
  GST_BUFFER_PTS (buffer) = MAX (pts, t->next);
  GST_BUFFER_DTS (buffer) = GST_CLOCK_TIME_NONE;
  t->next = GST_BUFFER_PTS (buffer) + (GST_BUFFER_DURATION_IS_VALID (buffer) ?
                                       GST_BUFFER_DURATION (buffer) : 0);
  gst_app_src_push_buffer (t->src, buffer);
}

static void
pump (Track *t, gboolean video, gboolean paused, GstClockTime now,
      GstClockTime *origin, GstClockTime offset)
{
  if (!t->sink)
    return;
  gboolean active = g_atomic_int_get (&t->active);
  if (active && (gst_app_src_get_current_level_time (t->src) >= GST_SECOND / 2 ||
                 gst_app_src_get_current_level_buffers (t->src) >= 16))
    return;

  if (paused)
    {
      if (!active || !t->last || now < t->frozen)
        return;
      GstBuffer *b = video ? gst_buffer_copy (t->last) : gst_buffer_new_allocate (NULL, 1920, NULL);
      if (!video)
        gst_buffer_memset (b, 0, 0, 1920);
      GST_BUFFER_DURATION (b) = video ? GST_SECOND / 30 : 10 * GST_MSECOND;
      /* Advance from the deadline, not the delayed polling wakeup. */
      t->frozen += GST_BUFFER_DURATION (b);
      deliver (t, b, t->next);
      return;
    }

  g_autoptr(GstSample) sample = gst_app_sink_try_pull_sample (t->sink, 0);
  /* WFD may never unlock audio. Consume that track without feeding its appsrc. */
  if (!sample || !active)
    return;
  GstBuffer *b = gst_sample_get_buffer (sample);
  const GstSegment *segment = gst_sample_get_segment (sample);
  GstClockTime pts = GST_BUFFER_PTS (b);
  if (segment && segment->format == GST_FORMAT_TIME && GST_CLOCK_TIME_IS_VALID (pts))
    pts = gst_segment_to_running_time (segment, GST_FORMAT_TIME, pts);
  if (!GST_CLOCK_TIME_IS_VALID (*origin))
    {
      *origin = gst_element_get_current_running_time (GST_ELEMENT (t->src));
      if (!GST_CLOCK_TIME_IS_VALID (*origin))
        *origin = 0;
    }
  gst_app_src_set_caps (t->src, gst_sample_get_caps (sample));
  gst_buffer_replace (&t->last, b);
  deliver (t, gst_buffer_copy (b), GST_CLOCK_TIME_IS_VALID (pts) ? *origin + offset + pts : t->next);
}

static gpointer
worker (gpointer data)
{
  NdFileStream *self = data;
  g_autoptr(GstElement) pipeline = gst_pipeline_new (NULL);
  g_autoptr(GstBus) bus = gst_element_get_bus (pipeline);
  GstClockTime origin = GST_CLOCK_TIME_NONE, offset = 0, pause_at = 0;
  gboolean paused = FALSE;
  GstClockTime deadline = gst_util_get_timestamp () + 12 * GST_SECOND;
  if (g_atomic_int_get (&self->stopped) ||
      !build (self, pipeline) ||
      g_atomic_int_get (&self->stopped) ||
      gst_element_set_state (pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
    self->failure = "Cannot start file decoder";

  while (!self->failure && !g_atomic_int_get (&self->stopped))
    {
      g_autoptr(GstMessage) msg = gst_bus_timed_pop_filtered (bus, 3 * GST_MSECOND,
                                                               GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
      if (msg)
        {
          if (GST_MESSAGE_TYPE (msg) == GST_MESSAGE_ERROR)
            self->failure = "Media decoding failed";
          break;
        }
      GstClockTime now = gst_util_get_timestamp ();
      if (!GST_CLOCK_TIME_IS_VALID (origin) && now > deadline)
        {
          self->failure = "Timed out waiting for decoded media";
          break;
        }
      gboolean requested = g_atomic_int_get (&self->paused);
      if (paused != requested && GST_CLOCK_TIME_IS_VALID (origin))
        {
          paused = requested;
          if (paused)
            {
              pause_at = now;
              for (guint i = 0; i < N_TRACKS; i++)
                self->tracks[i].frozen = now;
            }
          else
            offset += now - pause_at;
          if (gst_element_set_state (pipeline, paused ? GST_STATE_PAUSED : GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
            self->failure = "File playback transition failed";
        }
      for (guint i = 0; i < N_TRACKS; i++)
        pump (&self->tracks[i], i == VIDEO, paused, now, &origin, offset);

      if (!track_id (self, VIDEO) && self->tracks[AUDIO].sink &&
          gst_app_sink_is_eos (self->tracks[AUDIO].sink) &&
          GST_CLOCK_TIME_IS_VALID (origin))
        break;
    }
  gst_element_set_state (pipeline, GST_STATE_NULL);
  for (guint i = 0; i < N_TRACKS; i++)
    {
      Track *t = &self->tracks[i];
      gst_clear_object (&t->sink);
      gst_clear_buffer (&t->last);
      if (g_atomic_int_get (&t->active))
        gst_app_src_end_of_stream (t->src);
    }
  g_autoptr(GSource) idle = g_idle_source_new ();
  g_source_set_callback (idle, notify_end, g_object_ref (self), g_object_unref);
  g_source_attach (idle, self->context);
  g_object_unref (self);
  return NULL;
}

static void
need_data (GstAppSrc *src, guint length, NdFileStream *self)
{
  if (g_atomic_int_get (&self->stopped))
    return;
  g_atomic_int_set (&self->tracks[src == self->tracks[VIDEO].src ? VIDEO : AUDIO].active, TRUE);
  if (g_atomic_int_compare_and_exchange (&self->started, FALSE, TRUE))
    g_thread_unref (g_thread_new ("nd-file", worker, g_object_ref (self)));
}

static GstElement *
create (NdFileStream *self, guint index)
{
  Track *t = &self->tracks[index];
  if (t->src || g_atomic_int_get (&self->stopped))
    return NULL;
  GstElement *src = gst_element_factory_make ("appsrc", NULL);
  if (!src)
    return NULL;
  t->src = GST_APP_SRC (gst_object_ref_sink (src));
  g_object_set (src, "is-live", TRUE, "format", GST_FORMAT_TIME,
                "max-time", GST_SECOND / 2, "max-buffers", (guint64) 16,
                "max-bytes", (guint64) 0, NULL);
  g_signal_connect_object (src, "need-data", G_CALLBACK (need_data), self, 0);
  return gst_object_ref (src);
}

GstElement *
nd_file_stream_create_video (NdFileStream *self)
{
  return create (self, VIDEO);
}

GstElement *
nd_file_stream_create_audio (NdFileStream *self)
{
  return track_id (self, AUDIO) ? create (self, AUDIO) : NULL;
}

void
nd_file_stream_stop (NdFileStream *self)
{
  g_atomic_int_set (&self->stopped, TRUE);
}

void
nd_file_stream_set_paused (NdFileStream *self, gboolean paused)
{
  g_atomic_int_set (&self->paused, !!paused);
}

void
nd_file_stream_set_photo_seconds (NdFileStream *self, guint seconds)
{
  g_atomic_int_set (&self->photo_seconds, CLAMP (seconds, 1, 3600));
}

static void
nd_file_stream_finalize (GObject *object)
{
  NdFileStream *self = ND_FILE_STREAM (object);
  for (guint i = 0; i < N_TRACKS; i++)
    gst_clear_object (&self->tracks[i].src);
  g_clear_object (&self->info);
  g_free (self->audio_id);
  g_main_context_unref (self->context);
  G_OBJECT_CLASS (nd_file_stream_parent_class)->finalize (object);
}

static void
nd_file_stream_class_init (NdFileStreamClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_file_stream_finalize;
  g_signal_new ("eos", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  g_signal_new ("error", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
nd_file_stream_init (NdFileStream *self)
{
  self->context = g_main_context_ref_thread_default ();
  self->photo_seconds = 10;
}

NdFileStream *
nd_file_stream_new (NdFileInfo *info)
{
  g_autoptr(GstElementFactory) factory = gst_element_factory_find ("appsrc");
  g_autoptr(GstPluginFeature) loaded = factory ? gst_plugin_feature_load (GST_PLUGIN_FEATURE (factory)) : NULL;
  if (!loaded)
    return NULL;
  NdFileStream *self = g_object_new (ND_TYPE_FILE_STREAM, NULL);
  self->info = g_object_ref (info);
  self->audio_id = g_strdup (nd_file_info_get_audio_id (info));
  return self;
}
