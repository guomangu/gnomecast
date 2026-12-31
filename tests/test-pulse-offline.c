/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-pulseaudio.h"

static void
ready (GObject *source, GAsyncResult *result, gpointer user_data)
{
  g_autoptr(GError) error = NULL;
  g_assert_false (g_async_initable_init_finish (G_ASYNC_INITABLE (source), result, &error));
  g_assert_nonnull (error);
  g_main_loop_quit (user_data);
}

int
main (int argc, char **argv)
{
  g_setenv ("PULSE_SERVER", "unix:/dev/null/absent", TRUE);
  g_test_init (&argc, &argv, NULL);
  for (guint i = 0; i < 2; i++)
    {
      g_autoptr(GMainLoop) loop = g_main_loop_new (NULL, FALSE);
      g_autoptr(NdPulseaudio) pulse = nd_pulseaudio_new ("offline", "12345678");
      nd_pulseaudio_unload (pulse);
      g_async_initable_init_async (G_ASYNC_INITABLE (pulse), G_PRIORITY_DEFAULT, NULL, ready, loop);
      g_main_loop_run (loop);
      g_assert_null (nd_pulseaudio_get_source (pulse));
      nd_pulseaudio_unload (pulse);
    }
  return 0;
}
