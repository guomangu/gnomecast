/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Isolated GTK test. Do not release the helper's next state until the
 * pending command has been observed on screen. */
#include <gtk/gtk.h>

static GtkWidget *
lookup (GtkWidget *widget, const char *name)
{
  if (g_strcmp0 (gtk_buildable_get_buildable_id (GTK_BUILDABLE (widget)), name) == 0)
    return widget;
  for (GtkWidget *child = gtk_widget_get_first_child (widget); child;
       child = gtk_widget_get_next_sibling (child))
    {
      GtkWidget *found = lookup (child, name);
      if (found)
        return found;
    }
  return NULL;
}

static gboolean
controls (gpointer data)
{
  static guint step;
  static gboolean pending;
  static const char *labels[] = { "Pause", "Pause", "Resume", "Resume", "Resume", "Pause", "Pause", "Pause", "Pause" };
  if (!gtk_is_initialized ())
    return G_SOURCE_CONTINUE;
  g_autoptr(GList) windows = gtk_window_list_toplevels ();
  for (GList *w = windows; w; w = w->next)
    {
      GtkWidget *button = lookup (w->data, "file_pause");
      if (!button || !gtk_widget_get_mapped (button))
        continue;
      GtkWidget *status = lookup (w->data, "control_status");
      g_assert_true (GTK_IS_LABEL (status));
      const char *message = gtk_label_get_text (GTK_LABEL (status));
      GtkWidget *scale = lookup (w->data, "file_seek");
      GtkWidget *position = lookup (w->data, "position_status");
      g_assert_true (GTK_IS_SCALE (scale) && GTK_IS_LABEL (position));
      const char *time = gtk_label_get_text (GTK_LABEL (position));
      GtkWidget *volume = lookup (w->data, "file_volume");
      GtkWidget *mute = lookup (w->data, "file_mute");
      GtkWidget *mixer = lookup (w->data, "mixer_status");
      g_assert_true (GTK_IS_SCALE (volume) && GTK_IS_CHECK_BUTTON (mute) && GTK_IS_LABEL (mixer));
      if (!pending)
        {
          if (!gtk_widget_is_sensitive (button))
            break;
          g_assert_cmpstr (gtk_button_get_label (GTK_BUTTON (button)), ==, labels[step]);
          if ((step == 0 && !g_str_has_prefix (time, "00:01")) ||
              (step == 2 && !gtk_widget_is_sensitive (scale)))
            break;
          g_assert_true (gtk_widget_get_mapped (scale) && gtk_widget_get_mapped (position));
          g_assert_cmpint (gtk_widget_is_sensitive (scale), ==, step >= 2);
          g_assert_cmpfloat (gtk_range_get_value (GTK_RANGE (scale)), ==, step < 4 ? 1234 : 62345);
          GtkAdjustment *range = gtk_range_get_adjustment (GTK_RANGE (scale));
          g_assert_cmpfloat (gtk_adjustment_get_lower (range), ==, 0);
          g_assert_cmpfloat (gtk_adjustment_get_upper (range), ==, 89999);
          g_assert_true (g_str_has_prefix (time, step < 4 ? "00:01 / 01:30" : "01:02 / 01:30"));
          if (step < 2)
            g_assert_nonnull (strstr (time, "Seeking unavailable"));
          g_assert_true (gtk_widget_get_mapped (volume) && gtk_widget_get_mapped (mute));
          g_assert_cmpint (gtk_widget_is_sensitive (volume), ==, step >= 2 && step < 8);
          g_assert_cmpint (gtk_widget_is_sensitive (mute), ==, step >= 2);
          g_assert_cmpint (gtk_check_button_get_active (GTK_CHECK_BUTTON (mute)), ==, step == 8);
          const char *audio = gtk_label_get_text (GTK_LABEL (mixer));
          if (step < 2)
            g_assert_cmpstr (audio, ==, "Receiver audio controls unavailable.");
          else
            {
              g_assert_cmpfloat_with_epsilon (gtk_range_get_value (GTK_RANGE (volume)), step < 7 ? 37 : 68, 0.01);
              g_assert_true (g_str_has_prefix (audio, step < 7 ? "37%" : "68%"));
              if (step == 8)
                g_assert_nonnull (strstr (audio, "Volume control unavailable."));
            }
          if (step == 1 || step == 3 || step == 6)
            {
              g_assert_true (gtk_widget_get_mapped (status));
              g_assert_nonnull (strstr (message, step == 1 ? "did not confirm the playback command" : step == 3 ? "did not confirm the seek" : "did not confirm the audio setting"));
            }
          else
            g_assert_false (gtk_widget_get_visible (status));
          pending = TRUE;
          if (step == 5 || step == 6)
            {
              gtk_range_set_value (GTK_RANGE (volume), 42);
              gtk_range_set_value (GTK_RANGE (volume), step == 5 ? 55 : 68);
            }
          else if (step == 7)
            gtk_check_button_set_active (GTK_CHECK_BUTTON (mute), TRUE);
          else if (step == 2 || step == 3 || step == 8)
            {
              gtk_range_set_value (GTK_RANGE (scale), 4500);
              gtk_range_set_value (GTK_RANGE (scale), step == 2 ? 22345 : step == 3 ? 62345 : 90000);
            }
          else
            g_signal_emit_by_name (button, "clicked");
          break;
        }

      g_autofree char *marker = g_strdup_printf ("/tmp/accepted-%u", step);
      if (!g_file_test (marker, G_FILE_TEST_EXISTS))
        break;
      g_assert_true (gtk_widget_get_mapped (status));
      g_assert_true (g_str_has_prefix (message, "Waiting for the receiver"));
      g_assert_false (gtk_widget_is_sensitive (button));
      g_assert_cmpstr (gtk_button_get_label (GTK_BUTTON (button)), ==, labels[step]);
      g_assert_false (gtk_widget_is_sensitive (scale));
      g_assert_false (gtk_widget_is_sensitive (volume));
      g_assert_false (gtk_widget_is_sensitive (mute));
      if (step == 8)
        {
          GtkWidget *stop = lookup (w->data, "stream_cancel");
          g_assert_true (GTK_IS_BUTTON (stop));
          g_assert_true (gtk_widget_get_mapped (stop) && gtk_widget_is_sensitive (stop));
          g_signal_emit_by_name (stop, "clicked");
          return G_SOURCE_REMOVE;
        }
      g_autofree char *ack = g_strdup_printf ("/tmp/observed-%u", step);
      g_assert_true (g_file_set_contents (ack, "", 0, NULL));
      pending = FALSE;
      step++;
      break;
    }
  return G_SOURCE_CONTINUE;
}

__attribute__((constructor)) static void
start_controls (void)
{
  g_timeout_add (80, controls, NULL);
}
