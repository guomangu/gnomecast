/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <gst/gst.h>
#include "nd-cast-session.h"

typedef struct {
  GObject parent;
  NdSink *effective;
  NdCastSession *interrupt;
  guint starts, stops, video, audio;
  gboolean economy;
  gboolean software;
} TestSink;
typedef GObjectClass TestSinkClass;

static NdSink *
start_stream (NdSink *sink)
{
  TestSink *self = (TestSink *) sink;
  self->starts++;
  self->economy = g_object_get_data (G_OBJECT (sink), "nd-economy") != NULL;
  self->software = g_object_get_data (G_OBJECT (sink), "nd-software") != NULL;
  if (self->interrupt)
    nd_cast_session_stop (self->interrupt);
  return g_object_ref (self->effective);
}

static void
stop_stream (NdSink *sink)
{
  ((TestSink *) sink)->stops++;
}

static void
sink_iface_init (NdSinkIface *iface)
{
  iface->start_stream = start_stream;
  iface->stop_stream = stop_stream;
}

G_DEFINE_TYPE_WITH_CODE (TestSink, test_sink, G_TYPE_OBJECT,
                         G_IMPLEMENT_INTERFACE (ND_TYPE_SINK, sink_iface_init))
G_DEFINE_AUTOPTR_CLEANUP_FUNC (TestSink, g_object_unref)

static void
get_property (GObject *object, guint id, GValue *value, GParamSpec *spec)
{
  (void) object;
  (void) id;
  g_param_value_set_default (spec, value);
}

static void
test_sink_class_init (TestSinkClass *klass)
{
  gpointer iface = g_type_default_interface_ref (ND_TYPE_SINK);
  guint count;
  g_autofree GParamSpec **props = g_object_interface_list_properties (iface, &count);

  klass->get_property = get_property;
  for (guint i = 0; i < count; i++)
    g_object_class_override_property (klass, i + 1, props[i]->name);
  g_type_default_interface_unref (iface);
}

static void
test_sink_init (TestSink *self)
{
  self->effective = ND_SINK (self);
}

static GstElement *
video (TestSink *owner, NdSink *sender)
{
  g_assert_true (sender == owner->effective);
  owner->video++;
  return NULL;
}

static GstElement *
audio (TestSink *owner, NdSink *sender)
{
  g_assert_true (sender == owner->effective);
  owner->audio++;
  return NULL;
}

static void
emit_sources (TestSink *sink)
{
  GstElement *result = NULL;
  g_signal_emit_by_name (sink, "create-source", &result);
  g_signal_emit_by_name (sink, "create-audio-source", &result);
}

static void
test_restart (void)
{
  g_autoptr(TestSink) route = g_object_new (test_sink_get_type (), NULL);
  g_autoptr(TestSink) actual = g_object_new (test_sink_get_type (), NULL);
  g_autoptr(NdCastSession) session = nd_cast_session_new ();
  g_autoptr(NdSourceSpec) desktop = nd_source_spec_new_desktop ();
  g_autoptr(GFile) file = g_file_new_for_uri ("sftp://example.invalid/movie.mp4");
  g_autoptr(NdSourceSpec) remote = nd_source_spec_new_file (file);
  guint64 previous = 0;

  route->effective = ND_SINK (actual);
  g_assert_cmpint (nd_source_spec_get_kind (remote), ==, ND_SOURCE_FILE);
  g_assert_true (g_file_equal (file, nd_source_spec_get_file (remote)));
  for (guint i = 1; i <= 2; i++)
    {
      NdSourceSpec *source = i == 1 ? desktop : remote;
      guint64 gen = nd_cast_session_begin (session, ND_SINK (route), source);
      g_autoptr(GCancellable) cancel = g_object_ref (nd_cast_session_get_cancellable (session));

      nd_cast_session_set_economy (session, TRUE);
      nd_cast_session_set_software (session, TRUE);
      g_assert_true (nd_cast_session_is_current (session, gen));
      g_assert_true (nd_cast_session_get_source (session) == source);
      g_assert_true (g_uuid_string_is_valid (nd_cast_session_get_uuid (session)));
      g_assert_false (g_cancellable_is_cancelled (cancel));
      g_assert_null (nd_cast_session_start (session, previous, NULL, NULL, NULL));
      g_assert_true (nd_cast_session_start (session, gen, G_CALLBACK (video),
                                            G_CALLBACK (audio), G_OBJECT (route)) == ND_SINK (actual));
      g_assert_true (nd_cast_session_get_sink (session) == ND_SINK (actual));
      g_assert_cmpint (route->economy, ==, i == 1);
      g_assert_cmpint (route->software, ==, i == 1);
      g_assert_null (g_object_get_data (G_OBJECT (route), "nd-economy"));
      g_assert_null (g_object_get_data (G_OBJECT (route), "nd-software"));
      g_assert_cmpuint (route->starts, ==, i);
      emit_sources (route);
      emit_sources (actual);
      g_assert_cmpuint (route->video, ==, i);
      g_assert_cmpuint (route->audio, ==, i);
      nd_cast_session_stop (session);
      nd_cast_session_stop (session);
      g_assert_true (g_cancellable_is_cancelled (cancel));
      g_assert_false (nd_cast_session_is_current (session, gen));
      g_assert_null (nd_cast_session_get_sink (session));
      g_assert_cmpuint (actual->stops, ==, i);
      g_assert_cmpuint (route->stops, ==, 0);
      emit_sources (actual);
      g_assert_cmpuint (route->video, ==, i);
      g_assert_cmpuint (route->audio, ==, i);
      previous = gen;
    }
}

static GstElement *
delayed_video (GObject *owner, NdSink *sender)
{
  GAsyncQueue *release = g_object_get_data (owner, "release");
  g_async_queue_push (g_object_get_data (owner, "entered"), sender);
  g_assert_nonnull (g_async_queue_timeout_pop (release, 5 * G_USEC_PER_SEC));
  g_assert_true (g_object_get_data (owner, "release") == release);
  return NULL;
}

static gpointer
rtsp_worker (gpointer sink)
{
  GstElement *result = NULL;
  g_signal_emit_by_name (sink, "create-source", &result);
  return result;
}

static void
test_revoke_during_callback (void)
{
  g_autoptr(TestSink) route = g_object_new (test_sink_get_type (), NULL);
  g_autoptr(NdCastSession) session = nd_cast_session_new ();
  g_autoptr(NdSourceSpec) source = nd_source_spec_new_desktop ();
  g_autoptr(GAsyncQueue) entered = g_async_queue_new ();
  g_autoptr(GAsyncQueue) release = g_async_queue_new ();
  g_autoptr(GObject) owner = g_object_new (G_TYPE_OBJECT, NULL);
  GWeakRef weak;
  g_weak_ref_init (&weak, owner);
  g_object_set_data (owner, "entered", entered);
  g_object_set_data (owner, "release", release);
  guint64 generation = nd_cast_session_begin (session, ND_SINK (route), source);
  g_assert_nonnull (nd_cast_session_start (session, generation, G_CALLBACK (delayed_video), NULL, owner));
  GThread *worker = g_thread_new ("rtsp-sim", rtsp_worker, route);
  g_assert_nonnull (g_async_queue_timeout_pop (entered, 5 * G_USEC_PER_SEC));
  nd_cast_session_stop (session);
  g_clear_object (&owner);
  owner = g_weak_ref_get (&weak);
  g_assert_nonnull (owner);
  g_clear_object (&owner);
  guint64 next = nd_cast_session_begin (session, ND_SINK (route), source);
  g_assert_nonnull (nd_cast_session_start (session, next, G_CALLBACK (video), NULL, G_OBJECT (route)));
  g_async_queue_push (release, route);
  g_assert_null (g_thread_join (worker));
  g_assert_null (g_weak_ref_get (&weak));
  g_weak_ref_clear (&weak);
  g_assert_cmpuint (route->video, ==, 0);
  emit_sources (route);
  g_assert_cmpuint (route->video, ==, 1);
}

static void
test_cancel_before_transport (void)
{
  g_autoptr(TestSink) route = g_object_new (test_sink_get_type (), NULL);
  g_autoptr(NdCastSession) session = nd_cast_session_new ();
  g_autoptr(NdSourceSpec) source = nd_source_spec_new_desktop ();
  guint64 first = nd_cast_session_begin (session, ND_SINK (route), source);
  g_autoptr(GCancellable) token = g_object_ref (nd_cast_session_get_cancellable (session));
  g_autofree gchar *uuid = g_strdup (nd_cast_session_get_uuid (session));

  nd_cast_session_stop (session);
  g_assert_true (g_cancellable_is_cancelled (token));
  guint64 next = nd_cast_session_begin (session, ND_SINK (route), source);
  g_assert_cmpstr (uuid, !=, nd_cast_session_get_uuid (session));
  g_assert_null (nd_cast_session_start (session, first, NULL, NULL, NULL));
  g_assert_cmpuint (route->starts, ==, 0);
  g_assert_true (nd_cast_session_start (session, next, NULL, NULL, NULL) == ND_SINK (route));
  g_clear_object (&session);
  g_assert_cmpuint (route->stops, ==, 1);
}

static void
test_interrupt (void)
{
  g_autoptr(TestSink) route = g_object_new (test_sink_get_type (), NULL);
  g_autoptr(NdCastSession) session = nd_cast_session_new ();
  g_autoptr(NdSourceSpec) source = nd_source_spec_new_pattern ();
  guint64 gen = nd_cast_session_begin (session, ND_SINK (route), source);

  route->interrupt = session;
  g_assert_null (nd_cast_session_start (session, gen, NULL, NULL, NULL));
  g_assert_false (nd_cast_session_is_current (session, gen));
  g_assert_cmpuint (route->stops, ==, 1);
}

static void
test_portal_generation (void)
{
  g_autoptr(NdCastSession) session = nd_cast_session_new ();
  g_autoptr(TestSink) route = g_object_new (test_sink_get_type (), NULL);
  g_autoptr(NdSourceSpec) source = nd_source_spec_new_desktop ();
  guint64 native = nd_cast_session_begin (session, ND_SINK (route), source);
  g_assert_true (nd_cast_session_start (session, native, NULL, NULL, NULL) == ND_SINK (route));

  guint64 first = nd_cast_session_begin_portal (session);
  g_autoptr(GCancellable) token = g_object_ref (nd_cast_session_get_cancellable (session));
  g_assert_cmpuint (route->stops, ==, 1);
  g_assert_false (nd_cast_session_is_current (session, native));
  g_assert_cmpint (nd_source_spec_get_kind (nd_cast_session_get_source (session)), ==, ND_SOURCE_DESKTOP);
  g_assert_null (nd_cast_session_get_sink (session));
  g_assert_null (nd_cast_session_start (session, first, G_CALLBACK (video),
                                        G_CALLBACK (audio), G_OBJECT (route)));
  g_assert_true (nd_cast_session_is_current (session, first));
  g_assert_false (g_cancellable_is_cancelled (token));

  guint64 next = nd_cast_session_begin_portal (session);
  g_autoptr(GCancellable) current = g_object_ref (nd_cast_session_get_cancellable (session));
  g_assert_true (g_cancellable_is_cancelled (token));
  g_assert_false (nd_cast_session_is_current (session, first));
  g_assert_null (nd_cast_session_start (session, first, NULL, NULL, NULL));
  g_assert_true (nd_cast_session_is_current (session, next));
  g_assert_null (nd_cast_session_start (session, next, NULL, NULL, NULL));
  g_assert_null (nd_cast_session_get_sink (session));
  nd_cast_session_stop (session);
  nd_cast_session_stop (session);
  g_assert_true (g_cancellable_is_cancelled (current));
  g_assert_false (nd_cast_session_is_current (session, next));
  g_assert_null (nd_cast_session_get_source (session));
  g_assert_null (nd_cast_session_get_cancellable (session));
  g_assert_null (nd_cast_session_get_uuid (session));

  guint64 resumed = nd_cast_session_begin (session, ND_SINK (route), source);
  g_assert_null (nd_cast_session_start (session, next, NULL, NULL, NULL));
  g_assert_cmpuint (route->starts, ==, 1);
  g_assert_true (nd_cast_session_start (session, resumed, NULL, NULL, NULL) == ND_SINK (route));
  emit_sources (route);
  g_assert_cmpuint (route->audio, ==, 0);
  g_assert_cmpuint (route->video, ==, 0);
  nd_cast_session_stop (session);
  g_assert_cmpuint (route->stops, ==, 2);
}

static void
test_portal_revoked (void)
{
  g_autoptr(NdCastSession) session = nd_cast_session_new ();
  guint64 first = nd_cast_session_begin_portal (session);
  g_autoptr(GCancellable) pending = g_object_ref (nd_cast_session_get_cancellable (session));
  g_autoptr(NdSourceSpec) original = g_object_ref (nd_cast_session_get_source (session));
  g_autoptr(GError) error = NULL;

  /* Revoke while the portal's remote FD is still pending, before stop. */
  g_cancellable_cancel (pending);
  g_assert_true (g_cancellable_set_error_if_cancelled (pending, &error));
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
  g_assert_false (nd_cast_session_is_current (session, first));
  g_assert_true (nd_cast_session_get_source (session) == original);
  g_assert_null (nd_cast_session_start (session, first, NULL, NULL, NULL));
  g_assert_null (nd_cast_session_get_sink (session));
  nd_cast_session_stop (session);
  g_assert_null (nd_cast_session_get_source (session));

  guint64 next = nd_cast_session_begin_portal (session);
  g_assert_cmpuint (next, >, first);
  g_assert_true (nd_cast_session_get_cancellable (session) != pending);
  g_assert_true (nd_cast_session_get_source (session) != original);
  g_assert_cmpint (nd_source_spec_get_kind (nd_cast_session_get_source (session)), ==, ND_SOURCE_DESKTOP);
  g_assert_false (nd_cast_session_is_current (session, first));
  g_assert_true (nd_cast_session_is_current (session, next));
  g_assert_null (nd_cast_session_start (session, next, NULL, NULL, NULL));
  g_assert_null (nd_cast_session_get_sink (session));
  nd_cast_session_stop (session);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  gst_init (&argc, &argv);
  g_test_add_func ("/cast/revoke-during-callback", test_revoke_during_callback);
  g_test_add_func ("/cast/restart", test_restart);
  g_test_add_func ("/cast/cancel-before-transport", test_cancel_before_transport);
  g_test_add_func ("/cast/interrupt", test_interrupt);
  g_test_add_func ("/cast/portal-revoked", test_portal_revoked);
  g_test_add_func ("/cast/portal-generation", test_portal_generation);
  return g_test_run ();
}
