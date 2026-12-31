/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-file-stream.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/video/video-event.h>

enum { VIDEO, AUDIO, N_TRACKS };

typedef struct {
  gint generation;
  gint emitted;
  gboolean video;
} OutputGate;

typedef struct {
  OutputGate *gate; /* owned by the appsrc pad */
  GstElement *branch;
  GstAppSink *sink;
  GstAppSrc *src;
  gint active;
  GstBuffer *last;
  GstClockTime next;
  GstClockTime frozen;
  gboolean discontinuity;
} Track;

struct _NdFileStream {
  GObject parent;
  NdFileInfo *info;
  gchar *audio_id;
  gchar *external;
  const gchar *subtitle_id;
  GstElement *overlay;
  gint offset_ms;
  GMainContext *context;
  Track tracks[N_TRACKS];
  gint started, stopped, paused, photo_seconds;
  const char *failure;
  GMutex lock;
  gint64 position_ms, duration_ms, target_ms;
  gboolean seekable, seeking, confirmed, rejected, ended;
};

G_DEFINE_TYPE (NdFileStream, nd_file_stream, G_TYPE_OBJECT)

static const char *
track_id (NdFileStream *self, guint index)
{
  return index == VIDEO ? nd_file_info_get_video_id (self->info)
                        : self->audio_id;
}

#define SUBTITLE_LIMIT (8u * 1024 * 1024)

/* External ASS/SSA dialogue is rendered as plain text. Ignore styles,
 * embedded files, fonts and positioning commands. Both formats put start
 * and end after the first field, followed by six fields before text. */
static gchar *
dialogue_srt (gchar *data)
{
  g_autoptr (GString) result = g_string_new (NULL);
  g_autoptr (GRegex) timestamp = g_regex_new ("^([0-9]{1,2}):([0-5][0-9]):([0-5][0-9])[.]([0-9]{2})$", 0, 0, NULL);
  g_autoptr (GRegex) styles = g_regex_new ("[{][^}]*[}]", 0, 0, NULL);
  guint count = 0;
  for (gchar *line = strtok_r (data, "\r\n", &data); line; line = strtok_r (NULL, "\r\n", &data))
    {
      if (!g_str_has_prefix (line, "Dialogue:"))
        continue;
      if (strlen (line) > 32768)
        return NULL;
      g_auto (GStrv) fields = g_strsplit (line, ",", 10);
      if (g_strv_length (fields) != 10)
        return NULL;
      g_string_append_printf (result, "%u\n", ++count);
      for (guint i = 1; i <= 2; i++)
        {
          gchar *ts = g_strstrip (fields[i]);
          if (!g_regex_match (timestamp, ts, 0, NULL))
            return NULL;
          *strchr (ts, '.') = ',';
          g_string_append_printf (result, "%s%s0%s", ts[1] == ':' ? "0" : "", ts,
                                  i == 1 ? " --> " : "\n");
        }
      g_autofree gchar *plain = g_regex_replace_literal (styles, fields[9], -1, 0, "", 0, NULL);
      if (!plain)
        return NULL;
      for (gchar *c = plain; *c; c++)
        {
          if (*c == '\\' && (c[1] == 'N' || c[1] == 'n'))
            {
              g_string_append_c (result, '\n');
              c++;
            }
          else
            g_string_append_c (result, *c);
        }
      g_string_append (result, "\n\n");
      if (result->len > SUBTITLE_LIMIT)
        return NULL;
    }
  return count ? g_string_free (g_steal_pointer (&result), FALSE) : NULL;
}

static gchar *
read_subtitles (NdFileStream *self)
{
  struct stat st;
  int fd = open (self->external, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
  if (fd < 0)
    return NULL;
  if (fstat (fd, &st) < 0 || !S_ISREG (st.st_mode) || st.st_size <= 0 || st.st_size > SUBTITLE_LIMIT)
    {
      close (fd);
      return NULL;
    }
  g_autofree gchar *data = g_malloc (st.st_size + 1);
  gsize length = 0;
  while (length < (gsize) st.st_size && !g_atomic_int_get (&self->stopped))
    {
      ssize_t n = read (fd, data + length, MIN (st.st_size - length, 65536));
      if (n <= 0)
        break;
      length += n;
    }
  close (fd);
  if (length != (gsize) st.st_size || !g_utf8_validate (data, length, NULL))
    return NULL;
  data[length] = 0;
  const gchar *ext = strrchr (self->external, '.');
  if (!g_ascii_strcasecmp (ext, ".ass") || !g_ascii_strcasecmp (ext, ".ssa"))
    return dialogue_srt (data);
  return strstr (data, "-->") ? g_steal_pointer (&data) : NULL;
}

/* Offset the actual cues before rendering. subtitleoverlay's offset property
 * is not consistently forwarded to the selected renderer. */
static GstPadProbeReturn
shift_subtitle (GstPad *pad G_GNUC_UNUSED, GstPadProbeInfo *info, gpointer data)
{
  GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER (info);
  GstClockTime pts = GST_BUFFER_PTS (buffer);
  GstClockTime duration = GST_BUFFER_DURATION (buffer);
  gint offset = GPOINTER_TO_INT (data);
  GstClockTime shift = ABS (offset) * GST_MSECOND;

  if (!GST_CLOCK_TIME_IS_VALID (pts))
    return GST_PAD_PROBE_OK;
  if (offset > 0)
    {
      if (pts >= GST_CLOCK_TIME_NONE - shift)
        return GST_PAD_PROBE_DROP;
      pts += shift;
    }
  else if (pts >= shift)
    pts -= shift;
  else
    {
      /* Clip a cue overlapping time zero, drop one that already ended. */
      GstClockTime clipped = shift - pts;
      if (GST_CLOCK_TIME_IS_VALID (duration))
        {
          if (duration <= clipped)
            return GST_PAD_PROBE_DROP;
          duration -= clipped;
        }
      pts = 0;
    }

  buffer = gst_buffer_make_writable (buffer);
  GST_PAD_PROBE_INFO_DATA (info) = buffer;
  GST_BUFFER_PTS (buffer) = pts;
  GST_BUFFER_DTS (buffer) = GST_CLOCK_TIME_NONE;
  GST_BUFFER_DURATION (buffer) = duration;
  return GST_PAD_PROBE_OK;
}

static gboolean
add_subtitles (NdFileStream *self, GstElement *pipeline)
{
  self->overlay = gst_element_factory_make ("subtitleoverlay", NULL);
  if (!self->overlay)
    return FALSE;
  gst_bin_add (GST_BIN (pipeline), self->overlay);
  if (self->offset_ms)
    {
      g_autoptr (GstPad) pad = gst_element_get_static_pad (self->overlay, "subtitle_sink");
      if (!pad || !gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_BUFFER, shift_subtitle,
                                      GINT_TO_POINTER (self->offset_ms), NULL))
        return FALSE;
    }
  if (!gst_element_link (self->overlay, self->tracks[VIDEO].branch))
    return FALSE;
  if (!self->external)
    return TRUE;

  g_autofree gchar *data = read_subtitles (self);
  if (!data)
    return FALSE;
  GstElement *src = gst_element_factory_make ("appsrc", NULL);
  if (!src)
    return FALSE;
  gst_bin_add (GST_BIN (pipeline), src);
  GstElement *parser = gst_element_factory_make ("subparse", NULL);
  if (!parser)
    return FALSE;
  gst_bin_add (GST_BIN (pipeline), parser);
  if (!gst_element_link (src, parser) ||
      !gst_element_link_pads (parser, "src", self->overlay, "subtitle_sink"))
    return FALSE;
  const gchar *ext = strrchr (self->external, '.');
  g_autoptr (GstCaps) caps = gst_caps_new_empty_simple (!g_ascii_strcasecmp (ext, ".vtt") ?
                                                        "application/x-subtitle-vtt" : "application/x-subtitle");
  gst_app_src_set_caps (GST_APP_SRC (src), caps);
  gsize length = strlen (data);
  GstBuffer *buffer = gst_buffer_new_wrapped (g_steal_pointer (&data), length);
  return gst_app_src_push_buffer (GST_APP_SRC (src), buffer) == GST_FLOW_OK &&
         gst_app_src_end_of_stream (GST_APP_SRC (src)) == GST_FLOW_OK;
}

gboolean
nd_file_stream_set_subtitle (NdFileStream *self, guint track, GFile *external, gint offset_ms)
{
  if (g_atomic_int_get (&self->started) || g_atomic_int_get (&self->stopped) ||
      offset_ms < -600000 || offset_ms > 600000 || (track && external) ||
      track > nd_file_info_subtitle_count (self->info) ||
      ((track || external) && (!track_id (self, VIDEO) || nd_file_info_is_image (self->info))))
    return FALSE;
  g_autofree gchar *path = NULL;
  if (external)
    {
      if (!g_file_is_native (external))
        return FALSE;
      path = g_file_get_path (external);
      const gchar *ext = path ? strrchr (path, '.') : NULL;
      if (!ext || !g_utf8_validate (path, -1, NULL) ||
          (g_ascii_strcasecmp (ext, ".srt") && g_ascii_strcasecmp (ext, ".vtt") &&
           g_ascii_strcasecmp (ext, ".ass") && g_ascii_strcasecmp (ext, ".ssa")))
        return FALSE;
    }
  g_free (self->external);
  self->external = g_steal_pointer (&path);
  self->seekable = !self->external && self->duration_ms > 0 && self->duration_ms <= G_MAXINT64 / (gint64) GST_MSECOND &&
                   !nd_file_info_is_image (self->info) && nd_file_info_is_seekable (self->info);
  self->subtitle_id = nd_file_info_subtitle_id (self->info, track);
  self->offset_ms = offset_ms;
  return TRUE;
}

static gint
select_stream (GstElement *decoder, GstStreamCollection *collection,
               GstStream *stream, NdFileStream *self)
{
  const char *id = gst_stream_get_stream_id (stream);
  return id && (g_strcmp0 (id, self->subtitle_id) == 0 ||
                g_strcmp0 (id, track_id (self, VIDEO)) == 0 ||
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
  if (self->overlay && (g_strcmp0 (id, self->subtitle_id) == 0 ||
                        g_strcmp0 (id, track_id (self, VIDEO)) == 0))
    {
      const gchar *name = g_strcmp0 (id, self->subtitle_id) == 0 ? "subtitle_sink" : "video_sink";
      g_autoptr (GstPad) target = gst_element_get_static_pad (self->overlay, name);
      if (!target || gst_pad_link (pad, target) != GST_PAD_LINK_OK)
        GST_ELEMENT_ERROR (decoder, STREAM, FAILED, ("Subtitle link failed"), (NULL));
      return;
    }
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
  if ((self->subtitle_id || self->external) && !add_subtitles (self, pipeline))
    return FALSE;
  g_signal_connect (decoder, "select-stream", G_CALLBACK (select_stream), self);
  g_signal_connect (decoder, "pad-added", G_CALLBACK (pad_added), self);
  return TRUE;
}

gboolean
nd_file_stream_seek (NdFileStream *self, gint64 position_ms)
{
  g_autoptr(GMutexLocker) locker = g_mutex_locker_new (&self->lock);
  if (!self->seekable || self->seeking || self->ended || self->position_ms < 0 ||
      g_atomic_int_get (&self->stopped) || position_ms < 0 || position_ms >= self->duration_ms)
    return FALSE;
  self->target_ms = position_ms;
  self->seeking = TRUE;
  return TRUE;
}

static gboolean
progress_tick (gpointer data)
{
  NdFileStream *self = data;
  g_mutex_lock (&self->lock);
  gint64 position = self->position_ms;
  if (self->confirmed || self->rejected)
    self->seeking = FALSE;
  self->confirmed = FALSE;
  gboolean publish = !self->ended && !self->seeking && position >= 0;
  gboolean rejected = self->rejected;
  self->rejected = FALSE;
  g_mutex_unlock (&self->lock);
  if (!g_atomic_int_get (&self->stopped))
    {
      if (rejected)
        g_signal_emit_by_name (self, "seek-failed");
      else if (publish)
        g_signal_emit_by_name (self, "progress", position, self->duration_ms, self->seekable);
    }
  return G_SOURCE_CONTINUE;
}

/* Only the decoder sees a flushing seek. Drop stale appsrc backlog locally
 * and serialize the key-unit event with the first replacement video frame. */
static GstPadProbeReturn
gate_buffer (GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
  OutputGate *gate = data;
  GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER (info);
  gint generation = GPOINTER_TO_INT (gst_mini_object_get_qdata (GST_MINI_OBJECT (buffer),
                                                              g_quark_from_static_string ("nd-generation")));
  if (generation != g_atomic_int_get (&gate->generation))
    return GST_PAD_PROBE_DROP;
  if (generation != gate->emitted)
    {
      gate->emitted = generation;
      if (gate->video)
        gst_pad_push_event (pad, gst_video_event_new_downstream_force_key_unit (
                              GST_BUFFER_PTS (buffer), GST_BUFFER_PTS (buffer),
                              GST_BUFFER_PTS (buffer), TRUE, generation));
    }
  return GST_PAD_PROBE_OK;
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
  if (t->discontinuity)
    {
      GST_BUFFER_FLAG_SET (buffer, GST_BUFFER_FLAG_DISCONT);
      t->discontinuity = FALSE;
    }
  gint generation = g_atomic_int_get (&t->gate->generation);
  gst_mini_object_set_qdata (GST_MINI_OBJECT (buffer), g_quark_from_static_string ("nd-generation"),
                             GINT_TO_POINTER (generation), NULL);
  gst_app_src_push_buffer (t->src, buffer);
}

static void
pump (Track *t, gboolean video, gboolean paused, gboolean preroll, GstClockTime *position, GstClockTime now,
      GstClockTime *origin, GstClockTime offset)
{
  if (!t->sink)
    return;
  gboolean active = g_atomic_int_get (&t->active);
  if (active && (gst_app_src_get_current_level_time (t->src) >= GST_SECOND / 2 ||
                 gst_app_src_get_current_level_buffers (t->src) >= 16))
    return;

  if (paused && !preroll)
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

  g_autoptr(GstSample) sample = preroll ? gst_app_sink_try_pull_preroll (t->sink, 0)
                                        : gst_app_sink_try_pull_sample (t->sink, 0);
  if (!sample)
    return;
  GstBuffer *b = gst_sample_get_buffer (sample);
  const GstSegment *segment = gst_sample_get_segment (sample);
  GstClockTime pts = GST_BUFFER_PTS (b);
  if (segment && segment->format == GST_FORMAT_TIME && GST_CLOCK_TIME_IS_VALID (pts))
    {
      if (position)
        *position = gst_segment_to_stream_time (segment, GST_FORMAT_TIME, pts);
      pts = gst_segment_to_running_time (segment, GST_FORMAT_TIME, pts);
    }
  /* WFD may never unlock audio. Consume that track without feeding its appsrc. */
  if (!active)
    return;
  if (!GST_CLOCK_TIME_IS_VALID (*origin))
    {
      *origin = gst_element_get_current_running_time (GST_ELEMENT (t->src));
      if (!GST_CLOCK_TIME_IS_VALID (*origin))
        *origin = 0;
    }
  gst_app_src_set_caps (t->src, gst_sample_get_caps (sample));
  gst_buffer_replace (&t->last, b);
  if (preroll)
    {
      t->frozen = now;
      if (video)
        {
          GstBuffer *first = gst_buffer_copy (b);
          GST_BUFFER_DURATION (first) = GST_SECOND / 30;
          t->frozen += GST_BUFFER_DURATION (first);
          deliver (t, first, t->next);
        }
      return;
    }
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
  gint64 target = -1;
  guint master = track_id (self, VIDEO) ? VIDEO : AUDIO;
  g_autoptr(GSource) progress = g_timeout_source_new (250);
  g_source_set_callback (progress, progress_tick, g_object_ref (self), g_object_unref);
  g_source_attach (progress, self->context);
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
      g_mutex_lock (&self->lock);
      gint64 pending = self->target_ms;
      self->target_ms = -1;
      g_mutex_unlock (&self->lock);
      if (pending >= 0 && !g_atomic_int_get (&self->stopped))
        {
          if (gst_element_seek_simple (pipeline, GST_FORMAT_TIME,
                                       GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE,
                                       pending * GST_MSECOND))
            {
              target = pending;
              now = gst_util_get_timestamp ();
              deadline = now + 5 * GST_SECOND;
              origin = 0;
              offset = 0;
              pause_at = now;
              for (guint i = 0; i < N_TRACKS; i++)
                {
                  Track *t = &self->tracks[i];
                  gst_clear_buffer (&t->last);
                  t->discontinuity = TRUE;
                  if (!g_atomic_int_get (&t->active))
                    continue;
                  g_atomic_int_inc (&t->gate->generation);
                  GstClockTime running = gst_element_get_current_running_time (GST_ELEMENT (t->src));
                  origin = MAX (origin, t->next);
                  if (GST_CLOCK_TIME_IS_VALID (running))
                    origin = MAX (origin, running);
                }
              for (guint i = 0; i < N_TRACKS; i++)
                self->tracks[i].next = origin;
            }
          else
            {
              g_mutex_lock (&self->lock);
              self->rejected = TRUE;
              g_mutex_unlock (&self->lock);
            }
        }
      if (g_atomic_int_get (&self->stopped))
        break;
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
      GstClockTime position = GST_CLOCK_TIME_NONE;
      for (guint i = 0; i < N_TRACKS; i++)
        {
          Track *t = &self->tracks[i];
          pump (t, i == VIDEO, paused, paused && !t->last && (target >= 0 || g_atomic_int_get (&t->active)),
                i == master ? &position : NULL, now, &origin, offset);
        }
      if (GST_CLOCK_TIME_IS_VALID (position))
        {
          gint64 ms = position / GST_MSECOND;
          g_mutex_lock (&self->lock);
          if (target < 0 || ABS (ms - target) <= 1500)
            {
              self->position_ms = ms;
              if (target >= 0)
                self->confirmed = TRUE;
              target = -1;
            }
          g_mutex_unlock (&self->lock);
        }
      if (target >= 0 && now > deadline)
        {
          g_mutex_lock (&self->lock);
          self->rejected = TRUE;
          g_mutex_unlock (&self->lock);
          target = -1;
        }

      if (!track_id (self, VIDEO) && self->tracks[AUDIO].sink &&
          gst_app_sink_is_eos (self->tracks[AUDIO].sink) &&
          GST_CLOCK_TIME_IS_VALID (origin))
        break;
    }
  g_mutex_lock (&self->lock);
  self->ended = TRUE;
  g_mutex_unlock (&self->lock);
  g_source_destroy (progress);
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
  g_autoptr(GstPad) output = gst_element_get_static_pad (src, "src");
  t->gate = g_new0 (OutputGate, 1);
  t->gate->video = index == VIDEO;
  gst_pad_add_probe (output, GST_PAD_PROBE_TYPE_BUFFER, gate_buffer, t->gate, g_free);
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
  g_free (self->external);
  g_mutex_clear (&self->lock);
  g_main_context_unref (self->context);
  G_OBJECT_CLASS (nd_file_stream_parent_class)->finalize (object);
}

static void
nd_file_stream_class_init (NdFileStreamClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_file_stream_finalize;
  g_signal_new ("progress", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                G_TYPE_NONE, 3, G_TYPE_INT64, G_TYPE_INT64, G_TYPE_BOOLEAN);
  g_signal_new ("seek-failed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  g_signal_new ("eos", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  g_signal_new ("error", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
nd_file_stream_init (NdFileStream *self)
{
  g_mutex_init (&self->lock);
  self->target_ms = self->position_ms = -1;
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
  self->duration_ms = nd_file_info_get_duration_ms (info);
  self->seekable = self->duration_ms > 0 && self->duration_ms <= G_MAXINT64 / (gint64) GST_MSECOND &&
                   !nd_file_info_is_image (info) && nd_file_info_is_seekable (info);
  self->audio_id = g_strdup (nd_file_info_get_audio_id (info));
  return self;
}
