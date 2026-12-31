/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-media-queue.h"
#include "nd-subtitle-choice.h"

#define MAX_ITEMS 1000

typedef struct
{
  GFile *file;
  guint audio;
  NdSubtitleChoice subtitle;
} QueueItem;

static void
queue_item_free (gpointer data)
{
  QueueItem *item = data;
  g_object_unref (item->file);
  g_clear_object (&item->subtitle.external);
  g_free (item);
}

struct _NdMediaQueue
{
  GObject parent_instance;
  GPtrArray *items;
};

G_DEFINE_TYPE (NdMediaQueue, nd_media_queue, G_TYPE_OBJECT)

static guint changed;

static void
nd_media_queue_finalize (GObject *object)
{
  NdMediaQueue *self = ND_MEDIA_QUEUE (object);
  g_ptr_array_unref (self->items);
  G_OBJECT_CLASS (nd_media_queue_parent_class)->finalize (object);
}

static void
nd_media_queue_class_init (NdMediaQueueClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_media_queue_finalize;
  changed = g_signal_new ("changed", ND_TYPE_MEDIA_QUEUE, G_SIGNAL_RUN_LAST,
                          0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
nd_media_queue_init (NdMediaQueue *self)
{
  self->items = g_ptr_array_new_with_free_func (queue_item_free);
}

NdMediaQueue *
nd_media_queue_new (void)
{
  return g_object_new (ND_TYPE_MEDIA_QUEUE, NULL);
}

guint
nd_media_queue_length (NdMediaQueue *self)
{
  return self->items->len;
}

GFile *
nd_media_queue_get (NdMediaQueue *self, guint index)
{
  QueueItem *item = index < self->items->len ? g_ptr_array_index (self->items, index) : NULL;
  return item ? item->file : NULL;
}

guint
nd_media_queue_get_audio (NdMediaQueue *self, guint index)
{
  QueueItem *item = index < self->items->len ? g_ptr_array_index (self->items, index) : NULL;
  return item ? item->audio : 0;
}

gboolean
nd_media_queue_set_audio (NdMediaQueue *self, guint index, guint track)
{
  if (index >= self->items->len || track > 64)
    return FALSE;
  QueueItem *item = g_ptr_array_index (self->items, index);
  if (item->audio != track)
    {
      item->audio = track;
      g_signal_emit (self, changed, 0);
    }
  return TRUE;
}

static const NdSubtitleChoice *
subtitle_at (NdMediaQueue *self, guint index)
{
  static const NdSubtitleChoice empty = { 0 };
  QueueItem *item = index < self->items->len ? g_ptr_array_index (self->items, index) : NULL;
  return item ? &item->subtitle : &empty;
}

guint
nd_media_queue_get_subtitle (NdMediaQueue *self, guint index)
{
  return subtitle_at (self, index)->track;
}

GFile *
nd_media_queue_get_subtitle_file (NdMediaQueue *self, guint index)
{
  return subtitle_at (self, index)->external;
}

gint
nd_media_queue_get_subtitle_offset (NdMediaQueue *self, guint index)
{
  return subtitle_at (self, index)->offset_ms;
}

gboolean
nd_media_queue_set_subtitle (NdMediaQueue *self, guint index, guint track,
                             GFile *external, gint offset_ms)
{
  NdSubtitleChoice choice = { track, external, offset_ms };
  if (index >= self->items->len || !nd_subtitle_choice_valid (&choice))
    return FALSE;
  QueueItem *item = g_ptr_array_index (self->items, index);
  if (item->subtitle.track != track || item->subtitle.external != external ||
      item->subtitle.offset_ms != offset_ms)
    {
      g_set_object (&item->subtitle.external, external);
      item->subtitle.track = track;
      item->subtitle.offset_ms = offset_ms;
      g_signal_emit (self, changed, 0);
    }
  return TRUE;
}

gboolean
nd_media_queue_remove (NdMediaQueue *self, guint index)
{
  if (index >= self->items->len)
    return FALSE;
  g_ptr_array_remove_index (self->items, index);
  g_signal_emit (self, changed, 0);
  return TRUE;
}

gboolean
nd_media_queue_move (NdMediaQueue *self, guint from, guint to)
{
  if (from >= self->items->len || to >= self->items->len || from == to)
    return FALSE;
  QueueItem *item = g_ptr_array_steal_index (self->items, from);
  g_ptr_array_insert (self->items, to, item);
  g_signal_emit (self, changed, 0);
  return TRUE;
}

gboolean
nd_media_queue_advance (NdMediaQueue *self)
{
  return self->items->len > 1 && nd_media_queue_remove (self, 0);
}

static gboolean
media_name (const gchar *name)
{
  if (!name || name[0] == '.')
    return FALSE;
  const gchar *ext = strrchr (name, '.');
  if (!ext || !g_ascii_strcasecmp (ext, ".m3u") || !g_ascii_strcasecmp (ext, ".m3u8") ||
      !g_ascii_strcasecmp (ext, ".pls") || !g_ascii_strcasecmp (ext, ".xspf"))
    return FALSE;
  g_autofree gchar *type = g_content_type_guess (name, NULL, 0, NULL);
  g_autofree gchar *mime = g_content_type_get_mime_type (type);
  return mime && (g_str_has_prefix (mime, "video/") ||
                  g_str_has_prefix (mime, "audio/") ||
                  g_str_has_prefix (mime, "image/") ||
                  g_str_equal (mime, "application/ogg"));
}

static gboolean
collect_folder (GFile *folder, GPtrArray *batch, GCancellable *cancel, GError **error)
{
  g_autoptr (GFileEnumerator) entries = g_file_enumerate_children (
    folder, G_FILE_ATTRIBUTE_STANDARD_NAME "," G_FILE_ATTRIBUTE_STANDARD_TYPE,
    G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
  if (!entries)
    return FALSE;
  while (TRUE)
    {
      GFileInfo *info = NULL;
      GFile *child = NULL;
      if (!g_file_enumerator_iterate (entries, &info, &child, cancel, error))
        return FALSE;
      if (!info)
        return TRUE;
      if (g_file_info_get_file_type (info) == G_FILE_TYPE_REGULAR &&
          media_name (g_file_info_get_name (info)) &&
          g_utf8_validate (g_file_peek_path (child), -1, NULL))
        {
          if (batch->len == MAX_ITEMS)
            {
              g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "Queue limit reached");
              return FALSE;
            }
          g_ptr_array_add (batch, g_object_ref (child));
        }
    }
}

static gint
compare_files (gconstpointer a, gconstpointer b)
{
  const gchar *left = g_file_peek_path (*(GFile *const *) a);
  const gchar *right = g_file_peek_path (*(GFile *const *) b);
  const gchar *left_name = strrchr (left, '/');
  const gchar *right_name = strrchr (right, '/');
  gint order = strcmp (left_name ? left_name + 1 : left, right_name ? right_name + 1 : right);
  return order ? order : strcmp (left, right);
}

static void
collect (GTask *task, gpointer source G_GNUC_UNUSED, gpointer data, GCancellable *cancel)
{
  GPtrArray *selection = data;
  gboolean folder = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (task), "folder"));
  g_autoptr (GPtrArray) batch = g_ptr_array_new_with_free_func (g_object_unref);
  g_autoptr (GError) error = NULL;

  for (guint i = 0; i < selection->len; i++)
    {
      GFile *file = g_ptr_array_index (selection, i);
      if (g_task_return_error_if_cancelled (task))
        return;
      if (!g_file_is_native (file) || !g_file_peek_path (file) ||
          !g_utf8_validate (g_file_peek_path (file), -1, NULL))
        {
          g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                                   "Only local files are supported");
          return;
        }
      g_autoptr (GFileInfo) info = g_file_query_info (
        file, G_FILE_ATTRIBUTE_STANDARD_TYPE, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, &error);
      if (!info)
        goto failed;
      if (g_file_info_get_file_type (info) != (folder ? G_FILE_TYPE_DIRECTORY : G_FILE_TYPE_REGULAR))
        {
          g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                                   "Invalid local file type");
          return;
        }
      if (folder)
        {
          if (!collect_folder (file, batch, cancel, &error))
            goto failed;
        }
      else
        g_ptr_array_add (batch, g_object_ref (file));
    }

  if (!batch->len)
    {
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "No media selected");
      return;
    }
  g_ptr_array_sort (batch, compare_files);
  g_task_return_pointer (task, g_steal_pointer (&batch), (GDestroyNotify) g_ptr_array_unref);
  return;

failed:
  g_task_return_error (task, g_steal_pointer (&error));
}

void
nd_media_queue_add_async (NdMediaQueue        *self,
                          GListModel          *files,
                          gboolean             folder,
                          GCancellable        *cancellable,
                          GAsyncReadyCallback  callback,
                          gpointer             user_data)
{
  g_autoptr (GTask) task = g_task_new (self, cancellable, callback, user_data);
  GPtrArray *selection = g_ptr_array_new_with_free_func (g_object_unref);
  g_task_set_source_tag (task, nd_media_queue_add_async);
  g_task_set_task_data (task, selection, (GDestroyNotify) g_ptr_array_unref);
  g_object_set_data (G_OBJECT (task), "folder", GINT_TO_POINTER (folder));
  guint count = g_list_model_get_n_items (files);
  if (count > MAX_ITEMS)
    {
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "Queue limit reached");
      return;
    }
  for (guint i = 0; i < count; i++)
    {
      g_autoptr (GObject) item = g_list_model_get_item (files, i);
      if (!G_IS_FILE (item))
        {
          g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                                   "Expected a file selection");
          return;
        }
      g_ptr_array_add (selection, g_steal_pointer (&item));
    }
  g_task_set_return_on_cancel (task, TRUE);
  g_task_run_in_thread (task, collect);
}

gboolean
nd_media_queue_add_finish (NdMediaQueue *self, GAsyncResult *result, GError **error)
{
  g_return_val_if_fail (g_task_is_valid (result, self), FALSE);
  g_return_val_if_fail (g_async_result_is_tagged (result, nd_media_queue_add_async), FALSE);
  g_autoptr (GPtrArray) batch = g_task_propagate_pointer (G_TASK (result), error);
  if (!batch)
    return FALSE;
  if (batch->len > MAX_ITEMS - self->items->len)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_NO_SPACE, "Queue limit reached");
      return FALSE;
    }
  for (guint i = 0; i < batch->len; i++)
    {
      QueueItem *item = g_new0 (QueueItem, 1);
      item->file = g_object_ref (g_ptr_array_index (batch, i));
      g_ptr_array_add (self->items, item);
    }
  g_signal_emit (self, changed, 0);
  return TRUE;
}
