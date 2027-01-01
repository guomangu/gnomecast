/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <glib.h>
#include "nd-cast-receiver.h"

typedef struct
{
  GMainLoop *loop;
  gboolean   got_ready;
  gboolean   got_log;
  gboolean   got_stream;
  gboolean   got_relaying;
  gboolean   got_stopped;
} TestCtx;

static void
on_ready (NdCastReceiver *r, const gchar *ip, guint port, guint cast_port,
          guint miracast_port, const gchar *web_url, TestCtx *ctx)
{
  g_assert_cmpstr (ip, ==, "127.0.0.1");
  g_assert_cmpstr (nd_cast_receiver_get_interface (r), ==, "lo");
  g_assert_cmpuint (port, ==, 7077);
  g_assert_cmpuint (cast_port, ==, 8009);
  g_assert_cmpuint (miracast_port, ==, 7236);
  g_assert_cmpuint (nd_cast_receiver_get_mice_port (r), ==, 7250);
  g_assert_cmpstr (web_url, ==, "http://127.0.0.1:7077/");
  g_assert_true (nd_cast_receiver_is_running (r));
  ctx->got_ready = TRUE;
}

static void
on_log (NdCastReceiver *r, const gchar *proto, const gchar *msg, TestCtx *ctx)
{
  g_assert_cmpstr (proto, ==, "airplay");
  g_assert_nonnull (msg);
  ctx->got_log = TRUE;
}

static void
on_stream (NdCastReceiver *r, const gchar *sid, const gchar *proto, const gchar *kind,
           const gchar *title, const gchar *sender, const gchar *media_url,
           const gchar *ctype, gboolean live, TestCtx *ctx)
{
  g_assert_cmpstr (sid, ==, "s-air-1");
  g_assert_cmpstr (proto, ==, "airplay");
  g_assert_cmpstr (title, ==, "iPhone Video.mp4");
  g_assert_cmpstr (sender, ==, "192.168.1.99");
  g_assert_false (live);
  ctx->got_stream = TRUE;

  NdRoute route1 = {
    .protocol = "cast",
    .device = "atv-1",
    .interface = "lo",
    .location = "127.0.0.1:8009",
    .name = "Android TV Salon",
  };
  NdRoute route2 = {
    .protocol = "dlna",
    .device = "tv-2",
    .interface = "lo",
    .location = "http://127.0.0.1:8200/desc.xml",
    .name = "Freebox Salon",
  };
  g_assert_true (nd_cast_receiver_start_relay (r, "rel-1", &route1, sid, "av", FALSE, FALSE));
  g_assert_true (nd_cast_receiver_start_relay (r, "rel-2", &route2, sid, "video", FALSE, FALSE));
}

static void
on_relay_state (NdCastReceiver *r, const gchar *relay_id, const gchar *stream_id,
                const gchar *state, const gchar *target,
                const gchar *proto, const gchar *detail, TestCtx *ctx)
{
  if (g_strcmp0 (state, "relaying") == 0)
    {
      if (g_strcmp0 (relay_id, "rel-2") == 0)
        {
          g_assert_cmpstr (target, ==, "Freebox Salon");
          g_assert_cmpstr (proto, ==, "dlna");
          ctx->got_relaying = TRUE;
          nd_cast_receiver_stop (r);
        }
    }
}

static void
on_stopped (NdCastReceiver *r, const gchar *reason, TestCtx *ctx)
{
  ctx->got_stopped = TRUE;
  g_main_loop_quit (ctx->loop);
}

static gboolean
timeout_cb (gpointer data)
{
  g_error ("test-cast-receiver timed out");
  return G_SOURCE_REMOVE;
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_assert_cmpint (argc, >=, 2);

  TestCtx ctx = { .loop = g_main_loop_new (NULL, FALSE) };
  g_autoptr(NdCastReceiver) receiver = nd_cast_receiver_new (argv[1]);
  g_signal_connect (receiver, "ready", G_CALLBACK (on_ready), &ctx);
  g_signal_connect (receiver, "log", G_CALLBACK (on_log), &ctx);
  g_signal_connect (receiver, "stream-received", G_CALLBACK (on_stream), &ctx);
  g_signal_connect (receiver, "relay-state", G_CALLBACK (on_relay_state), &ctx);
  g_signal_connect (receiver, "stopped", G_CALLBACK (on_stopped), &ctx);

  NdReceiverConfig cfg = {
    .interface = "lo",
    .name = "Gnomecast Test",
    .port = 7077,
    .enable_airplay = TRUE,
    .enable_cast = TRUE,
    .enable_dlna = TRUE,
    .enable_miracast = TRUE,
  };
  nd_cast_receiver_start (receiver, &cfg);

  guint tid = g_timeout_add_seconds (10, timeout_cb, NULL);
  g_main_loop_run (ctx.loop);
  g_source_remove (tid);
  g_main_loop_unref (ctx.loop);

  g_assert_true (ctx.got_ready);
  g_assert_true (ctx.got_log);
  g_assert_true (ctx.got_stream);
  g_assert_true (ctx.got_relaying);
  g_assert_true (ctx.got_stopped);
  return 0;
}
