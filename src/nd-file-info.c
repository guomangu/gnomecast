/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-file-info.h"
#include <gst/pbutils/pbutils.h>

struct _NdFileInfo
{
  GObject parent_instance;
  gchar *uri;
  const gchar *audio_id;
  GPtrArray *audio_ids;
  GPtrArray *languages;
  GPtrArray *subtitle_ids;
  GPtrArray *subtitle_languages;
  gchar *video_id;
  gboolean image;
  gint64 duration_ms;
  gboolean seekable;
};

G_DEFINE_TYPE (NdFileInfo, nd_file_info, G_TYPE_OBJECT)

static void
nd_file_info_finalize (GObject *object)
{
  NdFileInfo *self = ND_FILE_INFO (object);

  g_free (self->uri);
  g_ptr_array_unref (self->audio_ids);
  g_ptr_array_unref (self->languages);
  g_ptr_array_unref (self->subtitle_ids);
  g_ptr_array_unref (self->subtitle_languages);
  g_free (self->video_id);
  G_OBJECT_CLASS (nd_file_info_parent_class)->finalize (object);
}

static void
nd_file_info_class_init (NdFileInfoClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_file_info_finalize;
}

static void
nd_file_info_init (NdFileInfo *self)
{
  self->duration_ms = -1;
  self->audio_ids = g_ptr_array_new_with_free_func (g_free);
  self->languages = g_ptr_array_new_with_free_func (g_free);
  self->subtitle_ids = g_ptr_array_new_with_free_func (g_free);
  self->subtitle_languages = g_ptr_array_new_with_free_func (g_free);
}

gint64
nd_file_info_get_duration_ms (NdFileInfo *self)
{
  return self->duration_ms;
}

gboolean
nd_file_info_is_seekable (NdFileInfo *self)
{
  return self->seekable;
}

const char *
nd_file_info_get_uri (NdFileInfo *self)
{
  return self->uri;
}

const char *
nd_file_info_get_audio_id (NdFileInfo *self)
{
  return self->audio_id;
}

const char *
nd_file_info_get_video_id (NdFileInfo *self)
{
  return self->video_id;
}

gboolean
nd_file_info_is_image (NdFileInfo *self)
{
  return self->image;
}

guint
nd_file_info_audio_count (NdFileInfo *self)
{
  return self->audio_ids->len;
}

const gchar *
nd_file_info_audio_language (NdFileInfo *self, guint track)
{
  if (track == 0 || track > self->languages->len)
    return NULL;
  return g_ptr_array_index (self->languages, track - 1);
}

gboolean
nd_file_info_select_audio (NdFileInfo *self, guint track)
{
  if (track > self->audio_ids->len)
    return FALSE;
  self->audio_id = self->audio_ids->len ? g_ptr_array_index (self->audio_ids, track ? track - 1 : 0) : NULL;
  return TRUE;
}

guint
nd_file_info_subtitle_count (NdFileInfo *self)
{
  return self->subtitle_ids->len;
}

const gchar *
nd_file_info_subtitle_language (NdFileInfo *self, guint track)
{
  return track && track <= self->subtitle_languages->len ?
         g_ptr_array_index (self->subtitle_languages, track - 1) : NULL;
}

const gchar *
nd_file_info_subtitle_id (NdFileInfo *self, guint track)
{
  return track && track <= self->subtitle_ids->len ?
         g_ptr_array_index (self->subtitle_ids, track - 1) : NULL;
}

static gint
stream_order (gconstpointer a, gconstpointer b)
{
  gint left = gst_discoverer_stream_info_get_stream_number ((GstDiscovererStreamInfo *) a);
  gint right = gst_discoverer_stream_info_get_stream_number ((GstDiscovererStreamInfo *) b);
  return (left > right) - (left < right);
}

static void
select_streams (NdFileInfo *self, GstDiscovererInfo *info)
{
  GList *streams = g_list_sort (gst_discoverer_info_get_stream_list (info), stream_order);

  for (GList *item = streams; item; item = item->next)
    {
      GstDiscovererStreamInfo *stream = item->data;
      const gchar *id = gst_discoverer_stream_info_get_stream_id (stream);

      if (!id || !*id)
        continue;
      if (GST_IS_DISCOVERER_AUDIO_INFO (stream) && self->audio_ids->len < 64)
        {
          const gchar *lang = gst_discoverer_audio_info_get_language (GST_DISCOVERER_AUDIO_INFO (stream));
          g_ptr_array_add (self->audio_ids, g_strdup (id));
          g_ptr_array_add (self->languages, lang && *lang && g_utf8_validate (lang, -1, NULL) ?
                           g_strdup (lang) : NULL);
        }
      if (GST_IS_DISCOVERER_SUBTITLE_INFO (stream) && self->subtitle_ids->len < 64)
        {
          const gchar *lang = gst_discoverer_subtitle_info_get_language (GST_DISCOVERER_SUBTITLE_INFO (stream));
          g_ptr_array_add (self->subtitle_ids, g_strdup (id));
          g_ptr_array_add (self->subtitle_languages, lang && *lang && g_utf8_validate (lang, -1, NULL) ?
                           g_strdup (lang) : NULL);
        }
      if (GST_IS_DISCOVERER_VIDEO_INFO (stream) && (!self->video_id || self->image))
        {
          gboolean image = gst_discoverer_video_info_is_image (GST_DISCOVERER_VIDEO_INFO (stream));
          if (image && self->image)
            continue;
          g_free (self->video_id);
          self->video_id = g_strdup (id);
          self->image = image;
        }
    }
  gst_discoverer_stream_info_list_free (streams);
  nd_file_info_select_audio (self, 0);
  /* An attached album cover must not turn an audio track into a slide. */
  if (self->audio_id && self->image)
    {
      g_clear_pointer (&self->video_id, g_free);
      self->image = FALSE;
    }
}

/* Keep probing and teardown off the GTK thread. Cancellation returns to
 * the caller immediately, while a running probe has its own timeout. */
static void
discover_worker (GTask        *task,
                 gpointer      file,
                 gpointer      data G_GNUC_UNUSED,
                 GCancellable *cancellable)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (NdFileInfo) result = g_object_new (ND_TYPE_FILE_INFO, NULL);
  g_autoptr (GstDiscoverer) probe = NULL;
  g_autoptr (GstDiscovererInfo) info = NULL;

  if (g_task_return_error_if_cancelled (task))
    return;
  if (!g_file_is_native (file) ||
      g_file_query_file_type (file, G_FILE_QUERY_INFO_NONE, cancellable) != G_FILE_TYPE_REGULAR)
    {
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                               "A regular local media file is required");
      return;
    }
  result->uri = g_file_get_uri (file);
  probe = gst_discoverer_new (8 * GST_SECOND, &error);
  if (probe)
    info = gst_discoverer_discover_uri (probe, result->uri, &error);
  if (g_task_return_error_if_cancelled (task))
    return;
  if (error)
    {
      g_task_return_error (task, g_steal_pointer (&error));
      return;
    }
  if (!info || gst_discoverer_info_get_result (info) != GST_DISCOVERER_OK)
    {
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                               "Media discovery failed");
      return;
    }
  select_streams (result, info);
  if (!result->audio_id && !result->video_id)
    {
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                               "No selectable audio or video track");
      return;
    }
  GstClockTime duration = gst_discoverer_info_get_duration (info);
  if (!result->image && GST_CLOCK_TIME_IS_VALID (duration) && duration >= GST_MSECOND)
    {
      result->duration_ms = duration / GST_MSECOND;
      result->seekable = gst_discoverer_info_get_seekable (info);
    }
  g_task_return_pointer (task, g_steal_pointer (&result), g_object_unref);
}

void
nd_file_info_discover_async (GFile               *file,
                             GCancellable        *cancellable,
                             GAsyncReadyCallback  callback,
                             gpointer             user_data)
{
  g_autoptr (GTask) task = NULL;

  g_return_if_fail (G_IS_FILE (file));
  task = g_task_new (file, cancellable, callback, user_data);
  g_task_set_source_tag (task, nd_file_info_discover_async);
  g_task_set_return_on_cancel (task, TRUE);
  g_task_run_in_thread (task, discover_worker);
}

NdFileInfo *
nd_file_info_discover_finish (GAsyncResult *result, GError **error)
{
  g_return_val_if_fail (g_async_result_is_tagged (result, nd_file_info_discover_async), NULL);
  return g_task_propagate_pointer (G_TASK (result), error);
}
