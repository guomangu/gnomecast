/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "app/nd-file-player.h"
#include <sys/socket.h>
#include <unistd.h>

static const struct {
  const char *code, *prefix;
} failures[] = {
  { "PLAY_REJECTED", "The AirPlay 1 receiver rejected /play" },
  { "PLAY_TIMEOUT", "The playback command timed out" },
  { "PLAY_FAILED", "The playback command failed" },
  { "HTTP_HEAD_ONLY", "The receiver sent only a HEAD request" },
  { "HTTP_REJECTED", "The receiver’s HTTP request was rejected" },
  { "HTTP_NO_DATA", "The media GET request was accepted" },
  { "HTTP_PLAYLIST_ONLY", "The receiver fetched only the playlist" },
  { "HTTP_INTERRUPTED", "Live transmission failed after it started" },
  { "HTTP_UNREACHABLE", "No media request reached the local port" },
};

typedef struct {
  const char *expected;
  guint phases;
  gboolean pairing, playing, failed, ended, legacy, suggest_dlna;
} Probe;

static void
transport (NdFilePlayer *player, guint port, const char *phase, Probe *p)
{
  static const char *expected[] = { "listening", "requested", "sending" };
  g_assert_cmpuint (port, ==, 45678);
  g_assert_cmpuint (p->phases, <, G_N_ELEMENTS (expected));
  g_assert_cmpstr (phase, ==, expected[p->phases]);
  if (p->phases < 2)
    g_assert_null (nd_file_player_get_encoder (player));
  p->phases++;
}

static void
state (NdFilePlayer *player, const char *name, const char *detail, Probe *p)
{
  g_assert_nonnull (detail);
  g_assert_null (strstr (detail, "://"));
  g_assert_null (strstr (detail, "private-test-token"));
  if (g_str_equal (name, "pairing"))
    p->pairing = TRUE;
  if (g_str_equal (name, "playing"))
    {
      g_assert_cmpstr (detail, ==, "live");
      p->playing = TRUE;
    }
  if (g_str_equal (name, "error"))
    {
      g_test_message ("Simulated receiver error: %s", detail);
      g_assert_cmpint (strstr (detail, "DLNA") != NULL, ==, p->suggest_dlna);
      if (p->legacy)
        g_assert_nonnull (strstr (detail, "requires authentication"));
      else if (p->expected)
        g_assert_true (g_str_has_prefix (detail, p->expected));
      else
        {
          g_assert_true (g_str_has_prefix (detail, "The media service did not respond in time."));
          g_assert_null (strstr (detail, "No media request"));
        }
      p->failed = TRUE;
    }
  if (g_str_equal (name, "ended"))
    p->ended = TRUE;
}

static void
pump (const gboolean *until, guint ms)
{
  gint64 deadline = g_get_monotonic_time () + ms * G_TIME_SPAN_MILLISECOND;
  while ((!until || !*until) && g_get_monotonic_time () < deadline)
    {
      g_main_context_iteration (NULL, FALSE);
      g_usleep (1000);
    }
  if (until)
    g_assert_true (*until);
}

static void
run (gconstpointer data)
{
  NdRoute route = { "airplay", (char *) data, "test0", "127.0.0.1:7000", "Test", FALSE };
  g_autoptr(NdFilePlayer) player = nd_file_player_new ();
  Probe probe = { .legacy = g_str_equal (route.device, "legacy-auth") };
  if (g_str_equal (route.device, "PLAY_TIMEOUT-cast"))
    route.protocol = "cast";
  if (g_str_equal (route.device, "PLAY_TIMEOUT-dlna"))
    route.protocol = "dlna";
  probe.suggest_dlna = g_str_has_prefix (route.device, "PLAY_TIMEOUT") &&
                       g_str_equal (route.protocol, "airplay");
  for (guint i = 0; i < G_N_ELEMENTS (failures); i++)
    if (g_str_has_prefix (route.device, failures[i].code))
      probe.expected = failures[i].prefix;
  route.airplay1 = probe.legacy || g_str_equal (route.device, "PLAY_TIMEOUT-airplay1");
  route.airplay1_hls = route.airplay1;
  int pair[2];
  g_assert_cmpint (socketpair (AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair), ==, 0);
  g_assert_cmpint (write (pair[0], "X", 1), ==, 1);
  g_signal_connect (player, "transport", G_CALLBACK (transport), &probe);
  g_signal_connect (player, "state", G_CALLBACK (state), &probe);
  gboolean success = g_str_has_prefix (route.device, "success");
  nd_file_player_start_desktop (player, &route, pair[1], 42, probe.legacy,
                                !success,
                                probe.legacy || success,
                                g_str_equal (route.device, "no-get"), success);

  if (!probe.expected && !probe.legacy && !g_str_equal (route.device, "no-get"))
    {
      pump (&probe.pairing, 3000);
      pump (NULL, ND_TEST_CONNECT_MS + 250);
      g_assert_true (nd_file_player_busy (player));
      g_assert_false (probe.failed);
      nd_file_player_pair (player, "1234");
    }
  if (success)
    {
      pump (&probe.playing, 3000);
      g_assert_cmpuint (probe.phases, ==, 3);
      g_assert_cmpstr (nd_file_player_get_encoder (player), ==,
                       g_str_equal (route.device, "success") ? "libx264" : NULL);
      pump (NULL, ND_TEST_CONNECT_MS + 250);
      g_assert_true (nd_file_player_busy (player));
      g_assert_false (probe.failed);
      g_assert_false (probe.ended);
      nd_file_player_stop (player);
      g_assert_true (probe.ended);
    }
  else
    {
      pump (&probe.failed, 3000);
      g_assert_cmpuint (probe.phases, ==, 1);
      g_assert_cmpint (probe.playing, ==, g_str_equal (route.device, "no-get"));
      g_assert_false (probe.ended);
    }
  g_assert_false (nd_file_player_busy (player));
  g_assert_null (nd_file_player_get_encoder (player));
  gint64 end = g_get_monotonic_time () + 4 * G_USEC_PER_SEC;
  char byte;
  while (recv (pair[0], &byte, 1, MSG_DONTWAIT) != 0)
    {
      g_assert_cmpint (g_get_monotonic_time (), <, end);
      pump (NULL, 10);
    }
  close (pair[0]);
}

static void
cancel_and_retry (void)
{
  NdRoute route = { "airplay", "no-get", "test0", "127.0.0.1:7000", "Test", FALSE };
  g_autoptr(NdFilePlayer) player = nd_file_player_new ();
  Probe probe = { 0 };
  int first[2], second[2];
  g_signal_connect (player, "transport", G_CALLBACK (transport), &probe);
  g_signal_connect (player, "state", G_CALLBACK (state), &probe);
  g_assert_cmpint (socketpair (AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, first), ==, 0);
  g_assert_cmpint (write (first[0], "X", 1), ==, 1);
  nd_file_player_start_desktop (player, &route, first[1], 42, FALSE, TRUE, FALSE, TRUE, FALSE);
  pump (&probe.playing, 3000);
  nd_file_player_stop (player);
  g_assert_true (probe.ended);
  g_assert_false (nd_file_player_busy (player));

  /* A late close and the old HTTP deadline must not end the new pairing. */
  probe = (Probe) { 0 };
  route.device = "success";
  g_assert_cmpint (socketpair (AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, second), ==, 0);
  g_assert_cmpint (write (second[0], "X", 1), ==, 1);
  nd_file_player_start_desktop (player, &route, second[1], 42, FALSE, FALSE, TRUE, FALSE, TRUE);
  pump (&probe.pairing, 3000);
  pump (NULL, ND_TEST_CONNECT_MS + 250);
  g_assert_false (probe.failed);
  g_assert_false (probe.ended);
  g_assert_true (nd_file_player_busy (player));
  nd_file_player_pair (player, "1234");
  nd_file_player_stop (player);
  nd_file_player_stop (player);
  nd_file_player_pair (player, "1234");
  pump (NULL, ND_TEST_CONNECT_MS + 250);
  g_assert_true (probe.ended);
  g_assert_false (probe.failed);
  g_assert_false (probe.playing);
  g_assert_cmpuint (probe.phases, ==, 1);
  g_assert_false (nd_file_player_busy (player));
  close (first[0]);
  close (second[0]);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_data_func ("/desktop/no-get", "no-get", run);
  g_test_add_data_func ("/desktop/pin-resume-timeout", "pin-stall", run);
  g_test_add_data_func ("/desktop/pin-success", "success", run);
  g_test_add_data_func ("/desktop/encoder-redacted", "success-invalid", run);
  g_test_add_data_func ("/desktop/legacy-auth", "legacy-auth", run);
  g_test_add_func ("/desktop/cancel-retry", cancel_and_retry);
  g_test_add_data_func ("/desktop/timeout/airplay1", "PLAY_TIMEOUT-airplay1", run);
  g_test_add_data_func ("/desktop/timeout/cast", "PLAY_TIMEOUT-cast", run);
  g_test_add_data_func ("/desktop/timeout/dlna", "PLAY_TIMEOUT-dlna", run);
  for (guint i = 0; i < G_N_ELEMENTS (failures); i++)
    {
      g_autofree char *name = g_strconcat ("/desktop/listening/", failures[i].code, NULL);
      g_test_add_data_func (name, failures[i].code, run);
    }
  return g_test_run ();
}
