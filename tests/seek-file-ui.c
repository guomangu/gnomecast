/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Only loaded into the synthetic file sender in a networkless container. */
#include <gtk/gtk.h>

static GtkWidget *
lookup (GtkWidget *widget)
{
  if (g_strcmp0 (gtk_buildable_get_buildable_id (GTK_BUILDABLE (widget)), "file_seek") == 0)
    return widget;
  for (GtkWidget *child = gtk_widget_get_first_child (widget); child;
       child = gtk_widget_get_next_sibling (child))
    {
      GtkWidget *match = lookup (child);
      if (match)
        return match;
    }
  return NULL;
}

static gboolean
move_playhead (gpointer unused)
{
  static guint step;
  gboolean reverse = g_strcmp0 (g_getenv ("GND_TEST_FILE_SEEK"), "reverse") == 0;
  if (!gtk_is_initialized ())
    return G_SOURCE_CONTINUE;
  g_autoptr(GList) windows = gtk_window_list_toplevels ();
  for (GList *window = windows; window; window = window->next)
    {
      GtkWidget *widget = lookup (window->data);
      if (!widget || !gtk_widget_get_mapped (widget) || !gtk_widget_is_sensitive (widget))
        continue;
      GtkRange *range = GTK_RANGE (widget);
      double value = gtk_range_get_value (range);
      if (step == 0 && value >= 2500)
        {
          g_assert_cmpfloat (value, <, 4500);
          step++;
          gtk_range_set_value (range, 8000);
        }
      else if (reverse && step == 1 && value >= 9400)
        {
          step++;
          gtk_range_set_value (range, 1000);
        }
      else if (reverse && step == 2 && value < 2000)
        step++;
      else if (reverse && step == 3 && value >= 2500)
        {
          step++;
          gtk_range_set_value (range, 10000);
        }
      else if ((!reverse && step == 1 && value > 8200) ||
               (reverse && step == 4 && value > 10200))
        {
          g_assert_true (g_file_set_contents ("/out/seek-confirmed", "", 0, NULL));
          return G_SOURCE_REMOVE;
        }
    }
  return G_SOURCE_CONTINUE;
}

__attribute__((constructor)) static void
start_monitor (void)
{
  g_timeout_add (60, move_playhead, NULL);
}
