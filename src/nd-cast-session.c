/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-cast-session.h"

struct _NdCastSession
{
  GObject parent_instance;

  guint64 generation;
  char *uuid;
  GCancellable *cancellable;
  NdSourceSpec *source;
  NdSink *route;
  NdSink *sink;
  gulong video_id;
  gulong audio_id;
  gboolean economy;
  gboolean software;
  gboolean starting;
  gboolean stopping;
  gboolean disposed;
};

G_DEFINE_TYPE (NdCastSession, nd_cast_session, G_TYPE_OBJECT)

static void
nd_cast_session_dispose (GObject *object)
{
  NdCastSession *self = ND_CAST_SESSION (object);

  self->disposed = TRUE;
  nd_cast_session_stop (self);
  G_OBJECT_CLASS (nd_cast_session_parent_class)->dispose (object);
}

static void
nd_cast_session_class_init (NdCastSessionClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = nd_cast_session_dispose;
}

static void
nd_cast_session_init (NdCastSession *self)
{
  (void) self;
}

NdCastSession *
nd_cast_session_new (void)
{
  return g_object_new (ND_TYPE_CAST_SESSION, NULL);
}

static guint64
begin_generation (NdCastSession *self,
                  NdSink        *route,
                  NdSourceSpec  *source)
{
  g_autoptr(NdCastSession) guard = NULL;

  g_return_val_if_fail (ND_IS_CAST_SESSION (self), 0);
  g_return_val_if_fail (ND_IS_SOURCE_SPEC (source), 0);

  if (self->starting || self->stopping || self->disposed)
    return 0;

  guard = g_object_ref (self);
  /* The caller may reuse a borrowed source or sink from the previous run. */
  if (route)
    g_object_ref (route);
  g_object_ref (source);
  nd_cast_session_stop (self);
  if (self->disposed)
    {
      g_clear_object (&route);
      g_object_unref (source);
      return 0;
    }

  self->economy = FALSE;
  self->software = FALSE;
  self->route = route;
  self->source = source;
  self->uuid = g_uuid_string_random ();
  self->cancellable = g_cancellable_new ();
  if (++self->generation == 0)
    self->generation++;
  return self->generation;
}

guint64
nd_cast_session_begin (NdCastSession *self, NdSink *route, NdSourceSpec *source)
{
  g_return_val_if_fail (ND_IS_SINK (route), 0);
  return begin_generation (self, route, source);
}

guint64
nd_cast_session_begin_portal (NdCastSession *self)
{
  g_autoptr(NdSourceSpec) source = nd_source_spec_new_desktop ();
  return begin_generation (self, NULL, source);
}

void
nd_cast_session_set_economy (NdCastSession *self, gboolean economy)
{
  if (self->source && !self->starting && !self->sink &&
      nd_source_spec_get_kind (self->source) != ND_SOURCE_FILE)
    self->economy = economy;
}

void
nd_cast_session_set_software (NdCastSession *self, gboolean software)
{
  if (self->source && !self->starting && !self->sink &&
      nd_source_spec_get_kind (self->source) != ND_SOURCE_FILE)
    self->software = software;
}

gboolean
nd_cast_session_is_current (NdCastSession *self,
                            guint64        generation)
{
  return self->generation == generation && self->cancellable &&
         !g_cancellable_is_cancelled (self->cancellable);
}

GCancellable *
nd_cast_session_get_cancellable (NdCastSession *self)
{
  return self->cancellable;
}

NdSink *
nd_cast_session_get_sink (NdCastSession *self)
{
  return self->sink;
}

NdSourceSpec *
nd_cast_session_get_source (NdCastSession *self)
{
  return self->source;
}

const char *
nd_cast_session_get_uuid (NdCastSession *self)
{
  return self->uuid;
}

static void
release_factory_owner (gpointer owner, GClosure *closure)
{
  g_object_unref (owner);
}

NdSink *
nd_cast_session_start (NdCastSession *self,
                       guint64        generation,
                       GCallback      video,
                       GCallback      audio,
                       GObject       *owner)
{
  g_autoptr(NdCastSession) guard = g_object_ref (self);
  g_autoptr(NdSink) route = NULL;
  g_autoptr(NdSink) sink = NULL;
  g_autoptr(GObject) target = NULL;

  if (!nd_cast_session_is_current (self, generation) ||
      !self->route || self->starting || self->sink)
    return NULL;
  if (video || audio)
    {
      g_return_val_if_fail (G_IS_OBJECT (owner), NULL);
      target = g_object_ref (owner);
    }

  /* start_stream may synchronously dispatch a cancellation or a stop. */
  self->starting = TRUE;
  route = g_object_ref (self->route);
  sink = nd_sink_start_stream_with_options (route, self->economy, self->software);
  if (!sink || !nd_cast_session_is_current (self, generation))
    {
      if (sink)
        nd_sink_stop_stream (sink);
      nd_cast_session_stop (self);
      self->starting = FALSE;
      return NULL;
    }

  self->sink = g_steal_pointer (&sink);
  /* RTSP workers can still be inside a callback as stop disconnects it.
   * Let each closure hold a reference until that invocation returns. */
  if (video)
    self->video_id = g_signal_connect_data (self->sink, "create-source",
                                            video, g_object_ref (target),
                                            release_factory_owner, G_CONNECT_SWAPPED);
  if (audio)
    self->audio_id = g_signal_connect_data (self->sink, "create-audio-source",
                                            audio, g_object_ref (target),
                                            release_factory_owner, G_CONNECT_SWAPPED);
  self->starting = FALSE;
  return self->sink;
}

static void
disconnect_factory (NdSink *sink,
                    gulong *id)
{
  if (*id && g_signal_handler_is_connected (sink, *id))
    g_signal_handler_disconnect (sink, *id);
  *id = 0;
}

void
nd_cast_session_stop (NdCastSession *self)
{
  g_autoptr(NdCastSession) guard = NULL;
  g_autoptr(GCancellable) cancellable = NULL;
  g_autoptr(NdSink) sink = NULL;

  if (self->stopping || !self->cancellable)
    return;

  if (!self->disposed)
    guard = g_object_ref (self);
  /* Invalidate the generation before emitting any synchronous signals. */
  self->stopping = TRUE;
  cancellable = g_steal_pointer (&self->cancellable);
  sink = g_steal_pointer (&self->sink);
  disconnect_factory (sink, &self->video_id);
  disconnect_factory (sink, &self->audio_id);
  g_clear_pointer (&self->uuid, g_free);
  g_clear_object (&self->source);
  g_clear_object (&self->route);
  g_cancellable_cancel (cancellable);
  if (sink)
    nd_sink_stop_stream (sink);
  self->stopping = FALSE;
}
