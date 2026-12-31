/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-go-client.h"
#include <glib/gstdio.h>
#include <unistd.h>
#include <sys/socket.h>
#include <json-glib/json-glib.h>

#define STATUS "{\"v\":1,\"id\":\"2\",\"op\":\"status\"}"

static const char *helper;

typedef struct {
  const char *mode;
  GCancellable *cancel;
  guint ready, messages, closed;
  char *reason;
} Scenario;

static void
ready_cb (NdGoClient *client, Scenario *s)
{
  s->ready++;
  if (g_str_equal (s->mode, "desktop"))
    g_assert_true (nd_go_client_send (client,
      "{\"v\":1,\"id\":\"2\",\"op\":\"start\",\"session\":\"test\",\"generation\":1,"
      "\"source\":{\"kind\":\"desktop\",\"node\":42}}", NULL));
  else if (g_str_equal (s->mode, "stubborn"))
    nd_go_client_stop (client);
  else if (g_str_equal (s->mode, "cancel"))
    g_cancellable_cancel (s->cancel);
  else if (g_str_equal (s->mode, "exchange"))
    {
      g_autofree char *line = g_strdup_printf ("%-262145s", STATUS);
      g_assert_false (nd_go_client_send (client, STATUS "\n", NULL));
      g_assert_false (nd_go_client_send (client, STATUS "\r", NULL));
      g_assert_false (nd_go_client_send (client, "{}", NULL));
      g_assert_false (nd_go_client_send (client, line, NULL));
      line[262144] = 0;
      g_assert_true (nd_go_client_send (client, line, NULL));
    }
  else if (g_str_equal (s->mode, "queue"))
    {
      g_autoptr(GError) error = NULL;
      guint accepted = 0;
      while (accepted < 18 && nd_go_client_send (client, STATUS, &error))
        accepted++;
      g_assert_cmpuint (accepted, ==, 16);
      g_assert_error (error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
      nd_go_client_stop (client);
    }
  else
    g_assert_true (nd_go_client_send (client, STATUS, NULL));
}

static void
message_cb (NdGoClient *client, const char *json, Scenario *s)
{
  s->messages++;
  g_autoptr(JsonParser) parser = json_parser_new ();
  g_assert_true (json_parser_load_from_data (parser, json, -1, NULL));
  JsonObject *obj = json_node_get_object (json_parser_get_root (parser));
  g_assert_cmpstr (json_object_get_string_member (obj, "reply"), ==, "2");
  g_assert_true (json_object_get_boolean_member (obj, "ok"));
  if (g_str_equal (s->mode, "real"))
    g_assert_cmpstr (json_object_get_string_member (obj, "state"), ==, "idle");
  nd_go_client_stop (client);
  nd_go_client_stop (client);
}

static void
closed_cb (NdGoClient *client, const char *reason, Scenario *s)
{
  g_assert_cmpuint (++s->closed, ==, 1);
  g_assert_nonnull (reason);
  s->reason = g_strdup (reason);
  g_assert_false (nd_go_client_send (client, STATUS, NULL));
}

static gboolean
watchdog (gpointer data)
{
  g_error ("Stalled helper scenario %s", (const char *) data);
  return G_SOURCE_REMOVE;
}

static void
run_case (gconstpointer data)
{
  const char *mode = data;
  g_autofree char *dir = g_dir_make_tmp ("gnd-test-XXXXXX", NULL);
  g_assert_nonnull (dir);
  g_autofree char *path = g_build_filename (dir, mode, NULL);
  if (!g_str_equal (mode, "missing"))
    g_assert_cmpint (symlink (helper, path), ==, 0);
  gboolean desktop = g_str_has_prefix (mode, "desktop");
  gboolean precancel = g_str_equal (mode, "desktop-precancel");
  int pair[2] = { -1, -1 };
  if (desktop)
    {
      g_assert_cmpint (socketpair (AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair), ==, 0);
      if (g_str_equal (mode, "desktop"))
        g_assert_cmpint (write (pair[0], "X", 1), ==, 1);
    }
  g_autoptr(NdGoClient) client = desktop ? nd_go_client_new_desktop (path, pair[1])
                                       : nd_go_client_new (path);
  g_autoptr(GCancellable) cancel = g_cancellable_new ();
  Scenario s = { .mode = mode, .cancel = cancel };
  gboolean exchange = g_str_equal (mode, "desktop") || g_str_equal (mode, "real") || g_str_equal (mode, "exchange");
  gboolean success = precancel || exchange || g_str_equal (mode, "stubborn") || g_str_equal (mode, "cancel") ||
                     g_str_equal (mode, "queue");
  gboolean ready = (success && !precancel) || g_str_equal (mode, "crash") || g_str_equal (mode, "eof");
  guint deadline = g_timeout_add (9000, watchdog, (gpointer) mode);

  g_signal_connect (client, "ready", G_CALLBACK (ready_cb), &s);
  g_signal_connect (client, "message", G_CALLBACK (message_cb), &s);
  g_signal_connect (client, "closed", G_CALLBACK (closed_cb), &s);
  g_assert_false (nd_go_client_send (client, STATUS, NULL));
  if (precancel)
    g_cancellable_cancel (cancel);
  nd_go_client_start (client, cancel);
  while (!s.closed)
    g_main_context_iteration (NULL, TRUE);
  nd_go_client_stop (client);
  while (g_main_context_iteration (NULL, FALSE))
    ;
  g_source_remove (deadline);
  if (desktop)
    {
      char byte;
      /* No endpoint may survive closed, even while client is referenced. */
      g_assert_cmpint (recv (pair[0], &byte, 1, MSG_DONTWAIT), ==, 0);
      close (pair[0]);
    }
  if (!g_str_equal (mode, "missing"))
    g_assert_cmpint (g_unlink (path), ==, 0);
  g_assert_cmpint (g_rmdir (dir), ==, 0);
  g_assert_cmpuint (s.ready, ==, ready);
  g_assert_cmpuint (s.messages, ==, exchange);
  g_assert_cmpint (*s.reason == 0, ==, success);
  g_free (s.reason);
}

int
main (int argc, char **argv)
{
  static const char *modes[] = { "exchange", "cancel", "queue", "version", "crash",
                                 "eof", "invalid", "oversize", "partial", "timeout", "missing", "stubborn",
                                 "desktop", "desktop-version", "desktop-feature", "desktop-precancel" };
  g_test_init (&argc, &argv, NULL);
  g_assert_cmpint (argc, >=, 2);
  helper = argv[1];
  if (argc == 3 && g_str_equal (argv[2], "real"))
    {
      g_test_add_data_func ("/go-client/real", "real", run_case);
      return g_test_run ();
    }
  for (guint i = 0; i < G_N_ELEMENTS (modes); i++)
    {
      g_autofree char *path = g_strconcat ("/go-client/", modes[i], NULL);
      g_test_add_data_func (path, modes[i], run_case);
    }
  return g_test_run ();
}
