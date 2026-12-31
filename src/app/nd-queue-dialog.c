/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <adwaita.h>
#include <glib/gi18n.h>
#include "nd-queue-dialog.h"
#include "nd-file-info.h"
#include "nd-subtitle-choice.h"

typedef struct {
  NdMediaQueue *queue;
  GCancellable *cancel, *probe;
  GtkDropDown *audio;
  GtkWidget *subtitles;
  NdFileInfo *info;
  gboolean configuring;
  guint available;
  gulong changed;
  AdwDialog *dialog;
  GtkListBox *list;
  GtkWidget *controls, *files, *folder, *up, *down, *remove;
  GtkLabel *status;
  gboolean playing, selecting_folder;
} Editor;

static void
editor_free (gpointer data)
{
  Editor *editor = data;
  g_clear_object (&editor->probe);
  g_clear_object (&editor->info);
  g_object_unref (editor->queue);
  g_object_unref (editor->cancel);
  g_free (editor);
}

static void
closed (AdwDialog *dialog, Editor *editor)
{
  g_signal_handlers_disconnect_by_data (editor->queue, dialog);
  g_cancellable_cancel (editor->cancel);
  if (editor->probe)
    g_cancellable_cancel (editor->probe);
}

typedef struct {
  GWeakRef dialog;
  GCancellable *cancel;
  guint index;
} Probe;

static void
set_choices (Editor *editor, GtkStringList *choices, guint track, gboolean enabled)
{
  editor->configuring = TRUE;
  gtk_drop_down_set_model (editor->audio, G_LIST_MODEL (choices));
  gtk_drop_down_set_selected (editor->audio, track);
  gtk_widget_set_sensitive (GTK_WIDGET (editor->audio), enabled);
  editor->configuring = FALSE;
}

static void
audio_status (Editor *editor, const gchar *message)
{
  const gchar *strings[] = { message, NULL };
  g_autoptr(GtkStringList) choices = gtk_string_list_new (strings);
  set_choices (editor, choices, 0, FALSE);
}

static void
audio_ready (GObject *source, GAsyncResult *result, gpointer data)
{
  Probe *probe = data;
  g_autoptr(AdwDialog) dialog = g_weak_ref_get (&probe->dialog);
  g_autoptr(GCancellable) cancel = probe->cancel;
  guint index = probe->index;
  g_weak_ref_clear (&probe->dialog);
  g_free (probe);
  g_autoptr(GError) error = NULL;
  g_autoptr(NdFileInfo) info = nd_file_info_discover_finish (result, &error);
  if (!dialog || g_cancellable_is_cancelled (cancel))
    return;
  Editor *editor = g_object_get_data (G_OBJECT (dialog), "editor");
  if (editor->probe != cancel)
    return;
  g_set_object (&editor->info, info);
  gtk_widget_set_sensitive (editor->subtitles, TRUE);
  guint count = info ? MIN (64u, nd_file_info_audio_count (info)) : 0;
  editor->available = count;
  guint track = nd_media_queue_get_audio (editor->queue, index);
  if (!count && !track)
    {
      audio_status (editor, info ? _("No audio tracks") : _("Audio tracks unavailable"));
      return;
    }
  g_autoptr(GtkStringList) choices = gtk_string_list_new (NULL);
  gtk_string_list_append (choices, _("Audio · Automatic"));
  for (guint i = 1; i <= count; i++)
    {
      const gchar *lang = nd_file_info_audio_language (info, i);
      g_autofree gchar *label = g_strdup_printf (_("Audio %u · %s"), i,
                                                  lang && *lang ? lang : _("Unknown language"));
      gtk_string_list_append (choices, label);
    }
  if (track > count)
    {
      gtk_string_list_append (choices, _("Selected track unavailable"));
      track = count + 1;
    }
  set_choices (editor, choices, track, TRUE);
}

static void
audio_changed (GtkDropDown *audio, GParamSpec *pspec, Editor *editor)
{
  if (editor->configuring || !gtk_widget_is_sensitive (GTK_WIDGET (audio)))
    return;
  GtkListBoxRow *row = gtk_list_box_get_selected_row (editor->list);
  int index = row ? gtk_list_box_row_get_index (row) : -1;
  guint track = gtk_drop_down_get_selected (audio);
  if (index < (editor->playing ? 1 : 0) || track > editor->available)
    return;
  /* Keep the focused row and the discovered choices for this same file. */
  g_signal_handler_block (editor->queue, editor->changed);
  nd_media_queue_set_audio (editor->queue, index, track);
  g_signal_handler_unblock (editor->queue, editor->changed);
  GtkStringList *choices = GTK_STRING_LIST (gtk_drop_down_get_model (audio));
  if (g_list_model_get_n_items (G_LIST_MODEL (choices)) > editor->available + 1)
    {
      editor->configuring = TRUE;
      gtk_string_list_remove (choices, editor->available + 1);
      gtk_widget_set_sensitive (GTK_WIDGET (audio), editor->available > 0);
      editor->configuring = FALSE;
    }
}

static void
selection (GtkListBox *list, GtkListBoxRow *row, Editor *editor)
{
  int index = row ? gtk_list_box_row_get_index (row) : -1;
  int first = editor->playing ? 1 : 0;
  gtk_widget_set_sensitive (editor->up, index > first);
  gtk_widget_set_sensitive (editor->down, index >= first &&
                            (guint) (index + 1) < nd_media_queue_length (editor->queue));
  gtk_widget_set_sensitive (editor->remove, index >= first);
  gtk_widget_set_sensitive (editor->subtitles, FALSE);
  g_clear_object (&editor->info);
  if (editor->probe)
    {
      g_cancellable_cancel (editor->probe);
      g_clear_object (&editor->probe);
    }
  if (index < first)
    {
      audio_status (editor, index < 0 ? _("Select a file for audio options") :
                                        _("Audio locked during playback"));
      return;
    }
  audio_status (editor, _("Checking audio tracks…"));
  editor->probe = g_cancellable_new ();
  Probe *probe = g_new0 (Probe, 1);
  probe->index = index;
  probe->cancel = g_object_ref (editor->probe);
  g_weak_ref_init (&probe->dialog, editor->dialog);
  nd_file_info_discover_async (nd_media_queue_get (editor->queue, index),
                               editor->probe, audio_ready, probe);
}

typedef struct {
  NdMediaQueue *queue;
  GCancellable *selection;
  GFile *external;
  GtkDropDown *tracks;
  GtkSpinButton *offset;
  GtkLabel *error;
  guint index, count;
  gboolean dismissed;
} Subtitles;

static void
subtitles_free (gpointer data)
{
  Subtitles *sub = data;
  g_object_unref (sub->queue);
  g_object_unref (sub->selection);
  g_clear_object (&sub->external);
  g_free (sub);
}

static void
use_external (Subtitles *sub, GFile *file)
{
  GtkStringList *model = GTK_STRING_LIST (gtk_drop_down_get_model (sub->tracks));
  g_autofree gchar *path = g_file_get_path (file);
  g_autofree gchar *name = g_filename_display_basename (path);
  const gchar *items[] = { name, NULL };
  gtk_string_list_splice (model, sub->count, sub->external ? 1 : 0, items);
  g_set_object (&sub->external, file);
  gtk_drop_down_set_selected (sub->tracks, sub->count);
}

static void
subtitle_chosen (GObject *object, GAsyncResult *result, gpointer data)
{
  g_autoptr(AdwAlertDialog) dialog = data;
  Subtitles *sub = g_object_get_data (G_OBJECT (dialog), "sub");
  g_autoptr(GError) error = NULL;
  g_autoptr(GFile) file = gtk_file_dialog_open_finish (GTK_FILE_DIALOG (object), result, &error);
  if (sub->dismissed || g_cancellable_is_cancelled (sub->selection) ||
      g_error_matches (error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED))
    return;
  NdSubtitleChoice choice = { 0, file, 0 };
  gboolean valid = file && nd_subtitle_choice_valid (&choice);
  gtk_widget_set_visible (GTK_WIDGET (sub->error), !valid);
  if (valid)
    use_external (sub, file);
  adw_alert_dialog_set_response_enabled (dialog, "burn", valid || sub->count);
}

static void
choose_subtitle (GtkWidget *button, AdwAlertDialog *dialog)
{
  Subtitles *sub = g_object_get_data (G_OBJECT (dialog), "sub");
  g_autoptr(GtkFileDialog) chooser = gtk_file_dialog_new ();
  g_autoptr(GtkFileFilter) filter = gtk_file_filter_new ();
  g_autoptr(GListStore) filters = g_list_store_new (GTK_TYPE_FILE_FILTER);
  const gchar *suffixes[] = { "srt", "vtt", "ass", "ssa" };
  for (guint i = 0; i < G_N_ELEMENTS (suffixes); i++)
    gtk_file_filter_add_suffix (filter, suffixes[i]);
  gtk_file_filter_set_name (filter, "SRT · VTT · ASS · SSA");
  g_list_store_append (filters, filter);
  gtk_file_dialog_set_filters (chooser, G_LIST_MODEL (filters));
  gtk_file_dialog_open (chooser, GTK_WINDOW (gtk_widget_get_root (button)), sub->selection,
                        subtitle_chosen, g_object_ref (dialog));
}

static void
subtitle_response (AdwAlertDialog *dialog, const gchar *response, Subtitles *sub)
{
  sub->dismissed = TRUE;
  /* The selection token is cancelled on every queue mutation, including
   * automatic advancement to a different file while this dialog is open. */
  if (g_cancellable_is_cancelled (sub->selection))
    return;
  guint selected = gtk_drop_down_get_selected (sub->tracks);
  if (g_str_equal (response, "off"))
    nd_media_queue_set_subtitle (sub->queue, sub->index, 0, NULL, 0);
  else if (g_str_equal (response, "burn") &&
           (selected < sub->count || (selected == sub->count && sub->external)))
    {
      gtk_spin_button_update (sub->offset);
      nd_media_queue_set_subtitle (sub->queue, sub->index,
                                   selected < sub->count ? selected + 1 : 0,
                                   selected == sub->count ? sub->external : NULL,
                                   gtk_spin_button_get_value_as_int (sub->offset));
    }
}

static void
show_subtitles (GtkWidget *button, Editor *editor)
{
  GtkListBoxRow *row = gtk_list_box_get_selected_row (editor->list);
  int index = row ? gtk_list_box_row_get_index (row) : -1;
  if (index < (editor->playing ? 1 : 0) || !editor->probe || !gtk_widget_is_sensitive (button))
    return;
  AdwAlertDialog *dialog = ADW_ALERT_DIALOG (adw_alert_dialog_new (
    _("Subtitles"), _("Burning subtitles into the video requires re-encoding and increases CPU usage.")));
  Subtitles *sub = g_new0 (Subtitles, 1);
  g_object_set_data_full (G_OBJECT (dialog), "sub", sub, subtitles_free);
  sub->queue = g_object_ref (editor->queue);
  sub->index = index;
  sub->selection = g_object_ref (editor->probe);
  sub->count = editor->info ? MIN (64u, nd_file_info_subtitle_count (editor->info)) : 0;
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  GtkStringList *tracks = gtk_string_list_new (NULL);
  for (guint i = 1; i <= sub->count; i++)
    {
      const gchar *lang = nd_file_info_subtitle_language (editor->info, i);
      g_autofree gchar *label = g_strdup_printf (_("Track %u · %s"), i,
                                                 lang && *lang ? lang : _("Unknown language"));
      gtk_string_list_append (tracks, label);
    }
  sub->tracks = GTK_DROP_DOWN (gtk_drop_down_new (G_LIST_MODEL (tracks), NULL));
  gtk_accessible_update_property (GTK_ACCESSIBLE (sub->tracks), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  _("Subtitles"), -1);
  gtk_box_append (GTK_BOX (box), GTK_WIDGET (sub->tracks));
  guint track = nd_media_queue_get_subtitle (sub->queue, index);
  GFile *file = nd_media_queue_get_subtitle_file (sub->queue, index);
  if (file)
    use_external (sub, file);
  else if (track && track <= sub->count)
    gtk_drop_down_set_selected (sub->tracks, track - 1);
  GtkWidget *choose = gtk_button_new_with_label (_("Choose subtitle file…"));
  gtk_box_append (GTK_BOX (box), choose);
  g_signal_connect_object (choose, "clicked", G_CALLBACK (choose_subtitle), dialog, 0);
  sub->error = GTK_LABEL (gtk_label_new (_("Choose a local SRT, VTT, ASS or SSA file.")));
  gtk_label_set_wrap (sub->error, TRUE);
  gtk_widget_set_visible (GTK_WIDGET (sub->error), !file && !sub->count);
  gtk_box_append (GTK_BOX (box), GTK_WIDGET (sub->error));
  sub->offset = GTK_SPIN_BUTTON (gtk_spin_button_new_with_range (-600000, 600000, 1));
  gtk_spin_button_set_value (sub->offset, nd_media_queue_get_subtitle_offset (sub->queue, index));
  GtkWidget *label = gtk_label_new (_("Offset (ms)"));
  gtk_label_set_mnemonic_widget (GTK_LABEL (label), GTK_WIDGET (sub->offset));
  gtk_box_append (GTK_BOX (box), label);
  gtk_box_append (GTK_BOX (box), GTK_WIDGET (sub->offset));
  adw_alert_dialog_set_extra_child (dialog, box);
  adw_alert_dialog_add_responses (dialog, "cancel", _("Cancel"), "off", _("Disable"),
                                  "burn", _("Burn in"), NULL);
  adw_alert_dialog_set_response_enabled (dialog, "burn", file || sub->count);
  adw_alert_dialog_set_default_response (dialog, "cancel");
  adw_alert_dialog_set_close_response (dialog, "cancel");
  g_signal_connect (dialog, "response", G_CALLBACK (subtitle_response), sub);
  adw_dialog_present (ADW_DIALOG (dialog), GTK_WIDGET (editor->dialog));
}

static void
refresh (NdMediaQueue *queue, AdwDialog *dialog)
{
  Editor *editor = g_object_get_data (G_OBJECT (dialog), "editor");
  gtk_list_box_remove_all (editor->list);
  for (guint i = 0; i < nd_media_queue_length (queue); i++)
    {
      g_autofree gchar *path = g_file_get_path (nd_media_queue_get (queue, i));
      g_autofree gchar *name = path ? g_filename_display_basename (path) : NULL;
      GtkWidget *row = adw_action_row_new ();
      adw_preferences_row_set_use_markup (ADW_PREFERENCES_ROW (row), FALSE);
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), name ? name : _("File"));
      adw_action_row_set_title_lines (ADW_ACTION_ROW (row), 1);
      if (i == 0 && editor->playing)
        adw_action_row_set_subtitle (ADW_ACTION_ROW (row), _("Now playing"));
      else if (nd_media_queue_get_subtitle (queue, i) || nd_media_queue_get_subtitle_file (queue, i))
        adw_action_row_set_subtitle (ADW_ACTION_ROW (row), _("Subtitles"));
      gtk_list_box_append (editor->list, row);
    }
  selection (editor->list, NULL, editor);
}

static void
edit (GtkWidget *button, Editor *editor)
{
  GtkListBoxRow *row = gtk_list_box_get_selected_row (editor->list);
  if (!row)
    return;
  int index = gtk_list_box_row_get_index (row);
  int target = index + (button == editor->up ? -1 : button == editor->down ? 1 : 0);
  int first = editor->playing ? 1 : 0;
  if (index < first || target < first || (guint) target >= nd_media_queue_length (editor->queue))
    return;
  if (button == editor->remove)
    nd_media_queue_remove (editor->queue, index);
  else
    nd_media_queue_move (editor->queue, index, target);
  gtk_list_box_select_row (editor->list, gtk_list_box_get_row_at_index (editor->list, target));
}

static void
finish (Editor *editor, gboolean failed, gboolean full)
{
  if (g_cancellable_is_cancelled (editor->cancel))
    return;
  gtk_widget_set_sensitive (editor->controls, TRUE);
  gtk_label_set_text (editor->status, full ? _("The queue can hold up to 1,000 items.") : failed ?
                      _("Could not add media. Choose readable local files or a folder.") : "");
  gtk_widget_set_visible (GTK_WIDGET (editor->status), failed);
}

static void
added (GObject *object, GAsyncResult *result, gpointer data)
{
  g_autoptr(AdwDialog) dialog = data;
  Editor *editor = g_object_get_data (G_OBJECT (dialog), "editor");
  g_autoptr(GError) error = NULL;
  gboolean ok = nd_media_queue_add_finish (editor->queue, result, &error);
  finish (editor, !ok, g_error_matches (error, G_IO_ERROR, G_IO_ERROR_NO_SPACE));
}

static void
chosen (GObject *object, GAsyncResult *result, gpointer data)
{
  g_autoptr(AdwDialog) dialog = data;
  Editor *editor = g_object_get_data (G_OBJECT (dialog), "editor");
  g_autoptr(GError) error = NULL;
  g_autoptr(GListModel) files = NULL;
  if (editor->selecting_folder)
    {
      g_autoptr(GFile) folder = gtk_file_dialog_select_folder_finish (GTK_FILE_DIALOG (object), result, &error);
      if (folder)
        {
          files = G_LIST_MODEL (g_list_store_new (G_TYPE_FILE));
          g_list_store_append (G_LIST_STORE (files), folder);
        }
    }
  else
    files = gtk_file_dialog_open_multiple_finish (GTK_FILE_DIALOG (object), result, &error);
  if (!files || g_cancellable_is_cancelled (editor->cancel))
    {
      finish (editor, !g_error_matches (error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED), FALSE);
      return;
    }
  nd_media_queue_add_async (editor->queue, files, editor->selecting_folder, editor->cancel,
                            added, g_steal_pointer (&dialog));
}

static void
choose (GtkWidget *button, AdwDialog *dialog)
{
  Editor *editor = g_object_get_data (G_OBJECT (dialog), "editor");
  GtkWindow *parent = GTK_WINDOW (gtk_widget_get_root (button));
  g_autoptr(GtkFileDialog) chooser = gtk_file_dialog_new ();
  editor->selecting_folder = button == editor->folder;
  gtk_widget_set_sensitive (editor->controls, FALSE);
  gtk_label_set_text (editor->status, _("Adding media…"));
  gtk_widget_set_visible (GTK_WIDGET (editor->status), TRUE);
  if (editor->selecting_folder)
    gtk_file_dialog_select_folder (chooser, parent, editor->cancel, chosen, g_object_ref (dialog));
  else
    gtk_file_dialog_open_multiple (chooser, parent, editor->cancel, chosen, g_object_ref (dialog));
}

static GtkWidget *
action (Editor *editor, GtkWidget *actions, const gchar *icon, const gchar *label)
{
  GtkWidget *button = gtk_button_new_from_icon_name (icon);
  gtk_widget_set_tooltip_text (button, label);
  gtk_accessible_update_property (GTK_ACCESSIBLE (button), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  gtk_box_append (GTK_BOX (actions), button);
  g_signal_connect (button, "clicked", G_CALLBACK (edit), editor);
  return button;
}

void
nd_queue_dialog_show (GtkWindow *parent, NdMediaQueue *queue, gboolean playing)
{
  AdwDialog *dialog = adw_dialog_new ();
  Editor *editor = g_new0 (Editor, 1);
  editor->dialog = dialog;
  editor->queue = g_object_ref (queue);
  editor->cancel = g_cancellable_new ();
  editor->playing = playing;
  g_object_set_data_full (G_OBJECT (dialog), "editor", editor, editor_free);
  adw_dialog_set_title (dialog, _("Play queue"));
  adw_dialog_set_content_width (dialog, 420);
  adw_dialog_set_content_height (dialog, 460);
  GtkWidget *view = adw_toolbar_view_new ();
  adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (view), adw_header_bar_new ());
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_start (box, 12);
  gtk_widget_set_margin_end (box, 12);
  gtk_widget_set_margin_bottom (box, 12);
  adw_toolbar_view_set_content (ADW_TOOLBAR_VIEW (view), box);
  adw_dialog_set_child (dialog, view);

  editor->controls = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  gtk_box_append (GTK_BOX (box), editor->controls);
  editor->files = gtk_button_new_with_label (_("Choose files"));
  editor->folder = gtk_button_new_with_label (_("Add folder"));
  gtk_box_append (GTK_BOX (editor->controls), editor->files);
  gtk_box_append (GTK_BOX (editor->controls), editor->folder);
  g_signal_connect (editor->files, "clicked", G_CALLBACK (choose), dialog);
  g_signal_connect (editor->folder, "clicked", G_CALLBACK (choose), dialog);

  editor->status = GTK_LABEL (gtk_label_new (NULL));
  gtk_label_set_wrap (editor->status, TRUE);
  gtk_widget_set_visible (GTK_WIDGET (editor->status), FALSE);
  gtk_box_append (GTK_BOX (box), GTK_WIDGET (editor->status));
  GtkWidget *scroll = gtk_scrolled_window_new ();
  gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_widget_set_vexpand (scroll, TRUE);
  gtk_box_append (GTK_BOX (editor->controls), scroll);
  editor->list = GTK_LIST_BOX (gtk_list_box_new ());
  gtk_list_box_set_placeholder (editor->list, gtk_label_new (_("The queue is empty.")));
  gtk_widget_add_css_class (GTK_WIDGET (editor->list), "boxed-list");
  gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll), GTK_WIDGET (editor->list));

  editor->audio = GTK_DROP_DOWN (gtk_drop_down_new (NULL, NULL));
  gtk_accessible_update_property (GTK_ACCESSIBLE (editor->audio), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  _("Audio track"), -1);
  gtk_box_append (GTK_BOX (editor->controls), GTK_WIDGET (editor->audio));
  g_signal_connect (editor->audio, "notify::selected", G_CALLBACK (audio_changed), editor);

  GtkWidget *actions = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_halign (actions, GTK_ALIGN_CENTER);
  gtk_box_append (GTK_BOX (editor->controls), actions);
  editor->up = action (editor, actions, "go-up-symbolic", _("Move up"));
  editor->down = action (editor, actions, "go-down-symbolic", _("Move down"));
  editor->remove = action (editor, actions, "list-remove-symbolic", _("Remove from queue"));
  editor->subtitles = gtk_button_new_from_icon_name ("media-view-subtitles-symbolic");
  gtk_widget_set_tooltip_text (editor->subtitles, _("Subtitles"));
  gtk_accessible_update_property (GTK_ACCESSIBLE (editor->subtitles), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  _("Subtitles"), -1);
  gtk_box_append (GTK_BOX (actions), editor->subtitles);
  g_signal_connect (editor->subtitles, "clicked", G_CALLBACK (show_subtitles), editor);
  g_signal_connect (editor->list, "row-selected", G_CALLBACK (selection), editor);
  g_signal_connect (dialog, "closed", G_CALLBACK (closed), editor);
  editor->changed = g_signal_connect_object (queue, "changed", G_CALLBACK (refresh), dialog, 0);
  refresh (queue, dialog);
  adw_dialog_present (dialog, GTK_WIDGET (parent));
}
