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
  static const char *labels[] = { "Pause", "Pause", "Resume", "Pause" };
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
      if (!pending)
        {
          if (!gtk_widget_is_sensitive (button))
            break;
          g_assert_cmpstr (gtk_button_get_label (GTK_BUTTON (button)), ==, labels[step]);
          if (step == 1)
            {
              g_assert_true (gtk_widget_get_mapped (status));
              g_assert_nonnull (strstr (message, "did not confirm the playback command"));
            }
          else
            g_assert_false (gtk_widget_get_visible (status));
          pending = TRUE;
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
      if (step == 3)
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
