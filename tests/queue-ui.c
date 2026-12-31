/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <adwaita.h>
#include <gst/gst.h>
#include "app/nd-queue-dialog.h"

static GtkWidget *
find (GtkWidget *root, const gchar *icon)
{
  if (icon && !strcmp (icon, "offset") && GTK_IS_SPIN_BUTTON (root))
    return root;
  if (icon && !strcmp (icon, "audio") && GTK_IS_DROP_DOWN (root))
    return root;
  if (icon ? GTK_IS_BUTTON (root) &&
      !g_strcmp0 (gtk_button_get_icon_name (GTK_BUTTON (root)), icon) : GTK_IS_LIST_BOX (root))
    return root;
  for (GtkWidget *child = gtk_widget_get_first_child (root); child;
       child = gtk_widget_get_next_sibling (child))
    {
      GtkWidget *match = find (child, icon);
      if (match)
        return match;
    }
  return NULL;
}

static void
loaded (GObject *source, GAsyncResult *result, gpointer data)
{
  g_autoptr(GError) error = NULL;
  nd_media_queue_add_finish (ND_MEDIA_QUEUE (source), result, &error);
  g_assert_no_error (error);
  g_main_loop_quit (data);
}

static void
check (NdMediaQueue *queue, guint index, const gchar *expected)
{
  g_autofree gchar *name = g_file_get_basename (nd_media_queue_get (queue, index));
  g_assert_cmpstr (name, ==, expected);
}

static void
respond_subtitles (GtkWindow *window, GtkWidget *button, const gchar *response)
{
  g_signal_emit_by_name (button, "clicked");
  while (g_main_context_iteration (NULL, FALSE));
  AdwDialog *dialog = adw_window_get_visible_dialog (ADW_WINDOW (window));
  g_assert_true (ADW_IS_ALERT_DIALOG (dialog));
  AdwAlertDialog *alert = ADW_ALERT_DIALOG (dialog);
  g_assert_cmpstr (adw_alert_dialog_get_default_response (alert), ==, "cancel");
  g_assert_true (adw_alert_dialog_get_response_enabled (alert, "burn"));
  GtkWidget *offset = find (GTK_WIDGET (alert), "offset");
  g_assert_nonnull (offset);
  gtk_spin_button_set_value (GTK_SPIN_BUTTON (offset), -250);
  g_signal_emit_by_name (alert, "response", response);
  adw_dialog_force_close (dialog);
  while (g_main_context_iteration (NULL, FALSE));
}

static void
select_second (GtkListBox *list, GtkWidget *audio)
{
  gtk_list_box_select_row (list, gtk_list_box_get_row_at_index (list, 1));
  gint64 limit = g_get_monotonic_time () + 9 * G_USEC_PER_SEC;
  while (!gtk_widget_is_sensitive (audio) && g_get_monotonic_time () < limit)
    {
      g_main_context_iteration (NULL, FALSE);
      g_usleep (1000);
    }
  g_assert_true (gtk_widget_is_sensitive (audio));
}

static void
exercise (NdMediaQueue *queue, gboolean playing)
{
  GtkWindow *window = GTK_WINDOW (adw_window_new ());
  gtk_window_set_default_size (window, 360, 480);
  gtk_window_present (window);
  nd_queue_dialog_show (window, queue, playing);
  while (g_main_context_iteration (NULL, FALSE));
  GtkWidget *dialog = GTK_WIDGET (adw_window_get_visible_dialog (ADW_WINDOW (window)));
  g_assert_nonnull (dialog);
  GtkListBox *list = GTK_LIST_BOX (find (dialog, NULL));
  GtkWidget *audio = find (dialog, "audio");
  g_assert_nonnull (audio);
  GtkWidget *up = find (dialog, "go-up-symbolic");
  GtkWidget *down = find (dialog, "go-down-symbolic");
  GtkWidget *remove = find (dialog, "list-remove-symbolic");
  g_assert_nonnull (list);
  g_assert_nonnull (up);
  g_assert_nonnull (down);
  g_assert_nonnull (remove);
  g_assert_false (gtk_widget_is_sensitive (remove));
  gtk_list_box_select_row (list, gtk_list_box_get_row_at_index (list, 0));
  g_assert_false (gtk_widget_is_sensitive (up));
  g_assert_cmpint (gtk_widget_is_sensitive (down), ==, !playing);
  g_assert_cmpint (gtk_widget_is_sensitive (remove), ==, !playing);
  if (playing)
    {
      g_assert_false (gtk_widget_is_sensitive (audio));
      /* Emitting clicked also exercises the guard behind disabled controls. */
      g_signal_emit_by_name (remove, "clicked");
      g_signal_emit_by_name (down, "clicked");
      GtkWidget *subtitles = find (dialog, "media-view-subtitles-symbolic");
      g_assert_nonnull (subtitles);
      g_assert_false (gtk_widget_is_sensitive (subtitles));
      select_second (list, audio);
      g_assert_false (gtk_widget_is_sensitive (up));
      GtkDropDown *tracks = GTK_DROP_DOWN (audio);
      g_assert_cmpuint (g_list_model_get_n_items (gtk_drop_down_get_model (tracks)), ==, 3);
      g_assert_cmpuint (gtk_drop_down_get_selected (tracks), ==, 0);
      gtk_drop_down_set_selected (tracks, 2);
      g_assert_cmpuint (nd_media_queue_get_audio (queue, 1), ==, 2);
      respond_subtitles (window, subtitles, "cancel");
      g_assert_cmpuint (nd_media_queue_get_subtitle (queue, 1), ==, 0);
      respond_subtitles (window, subtitles, "burn");
      g_assert_cmpuint (nd_media_queue_get_subtitle (queue, 1), ==, 1);
      g_assert_cmpint (nd_media_queue_get_subtitle_offset (queue, 1), ==, -250);
      select_second (list, audio);
      respond_subtitles (window, subtitles, "off");
      g_assert_cmpuint (nd_media_queue_get_subtitle (queue, 1), ==, 0);
      g_assert_cmpint (nd_media_queue_get_subtitle_offset (queue, 1), ==, 0);
      select_second (list, audio);
      g_assert_cmpuint (gtk_drop_down_get_selected (tracks), ==, 2);
      g_signal_emit_by_name (up, "clicked");
      check (queue, 0, "a.mp4");
      g_assert_cmpuint (nd_media_queue_length (queue), ==, 3);
      g_assert_true (gtk_widget_is_sensitive (down));
      g_signal_emit_by_name (down, "clicked");
      check (queue, 1, "c.mp4");
      g_assert_cmpuint (nd_media_queue_get_audio (queue, 1), ==, 0);
      g_assert_cmpuint (nd_media_queue_get_audio (queue, 2), ==, 2);
      g_assert_false (gtk_widget_is_sensitive (down));
      g_assert_true (gtk_widget_is_sensitive (up));
      g_signal_emit_by_name (up, "clicked");
      check (queue, 1, "b.mkv");
      g_assert_true (gtk_widget_is_sensitive (remove));
      g_signal_emit_by_name (remove, "clicked");
      check (queue, 0, "a.mp4");
      check (queue, 1, "c.mp4");
      g_assert_cmpuint (nd_media_queue_length (queue), ==, 2);
    }
  else
    {
      g_signal_emit_by_name (remove, "clicked");
      check (queue, 0, "c.mp4");
      g_assert_cmpuint (nd_media_queue_length (queue), ==, 1);
    }
  adw_dialog_force_close (ADW_DIALOG (dialog));
  gtk_window_destroy (window);
  while (g_main_context_iteration (NULL, FALSE));
}

int
main (void)
{
  gst_init (NULL, NULL);
  adw_init ();
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", FALSE, NULL);
  g_autoptr(NdMediaQueue) queue = nd_media_queue_new ();
  g_autoptr(GListStore) files = g_list_store_new (G_TYPE_FILE);
  g_autoptr(GMainLoop) loop = g_main_loop_new (NULL, FALSE);
  g_autoptr(GFile) folder = g_file_new_for_path ("/tmp/media");
  g_list_store_append (files, folder);
  nd_media_queue_add_async (queue, G_LIST_MODEL (files), TRUE, NULL, loaded, loop);
  g_main_loop_run (loop);
  g_assert_cmpuint (nd_media_queue_length (queue), ==, 3);
  exercise (queue, TRUE);
  exercise (queue, FALSE);
  g_print ("Queue editor checks passed.\n");
  return 0;
}
