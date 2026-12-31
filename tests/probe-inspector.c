/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <adwaita.h>
#include <string.h>

static GtkWidget *
find_widget (GtkWidget *root, const char *id)
{
  if (GTK_IS_BUILDABLE (root) &&
      g_strcmp0 (gtk_buildable_get_buildable_id (GTK_BUILDABLE (root)), id) == 0)
    return root;
  for (GtkWidget *child = gtk_widget_get_first_child (root); child;
       child = gtk_widget_get_next_sibling (child))
    {
      GtkWidget *match = find_widget (child, id);
      if (match)
        return match;
    }
  return NULL;
}

static void
mark (const char *path, const char *value)
{
  g_assert_true (g_file_set_contents (path, value, -1, NULL));
}

static gboolean
inspect (gpointer data)
{
  static int stage;
  if (!gtk_is_initialized ())
    return G_SOURCE_CONTINUE;
  g_autoptr (GList) windows = gtk_window_list_toplevels ();
  for (GList *it = windows; it; it = it->next)
    {
      GtkWidget *window = it->data;
      if (!ADW_IS_APPLICATION_WINDOW (window))
        continue;
      GtkWidget *button = find_widget (window, "network_diagnostics");
      GtkWidget *label = find_widget (window, "discovery_status");
      if (!button || !label || !gtk_widget_get_mapped (label))
        continue;
      const char *status = gtk_label_get_text (GTK_LABEL (label));
      AdwDialog *dialog = adw_application_window_get_visible_dialog (ADW_APPLICATION_WINDOW (window));
      if (stage == 0 && gtk_widget_get_mapped (button) &&
          g_str_equal (status, "Go2TV discovery blocked"))
        {
          graphene_rect_t rect;
          if (!gtk_widget_compute_bounds (button, window, &rect) || rect.size.height < 10)
            continue;
          g_assert_true (gtk_widget_is_sensitive (button));
          g_assert_true (gtk_widget_get_focusable (button));
          int x = rect.origin.x + rect.size.width / 2;
          int y = rect.origin.y + rect.size.height / 2;
          g_assert_true (x > 0 && x < 480 && y > 0 && y < 680);
          g_autofree gchar *coords = g_strdup_printf ("%d %d\n", x, y);
          mark ("/tmp/coords", coords);
          stage++;
        }
      else if (stage == 1 && ADW_IS_ALERT_DIALOG (dialog) && gtk_widget_get_mapped (GTK_WIDGET (dialog)))
        {
          const char *body = adw_alert_dialog_get_body (ADW_ALERT_DIALOG (dialog));
          const char *expected[] = { "wlo1", "EPERM", "EACCES", "UDP", "224.0.0.251:5353",
                                     "239.255.255.250:1900", "Wi-Fi Direct", "Fire TV", NULL };
          for (guint i = 0; expected[i]; i++)
            g_assert_nonnull (strstr (body, expected[i]));
          mark ("/tmp/details", body);
          stage++;
        }
      else if (stage == 2 && !dialog)
        {
          mark ("/tmp/dismissed", "closed");
          stage++;
        }
      else if (stage == 3 && g_str_equal (status, "Go2TV discovery partially available"))
        {
          g_assert_true (gtk_widget_get_mapped (button));
          mark ("/tmp/partial", status);
          stage++;
        }
      else if (stage == 4 && g_str_equal (status, "Device discovery active"))
        {
          g_assert_false (gtk_widget_get_visible (button));
          mark ("/tmp/recovered", status);
          return G_SOURCE_REMOVE;
        }
    }
  return G_SOURCE_CONTINUE;
}

__attribute__((constructor)) static void
watch (void)
{
  g_timeout_add (80, inspect, NULL);
}
