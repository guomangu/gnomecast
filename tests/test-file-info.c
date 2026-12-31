/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-file-info.h"
#include <gst/gst.h>

typedef struct
{
  const char *name;
  gboolean audio, video, image, invalid;
} Sample;

static const Sample samples[] = {
  { "deux pistes.mkv", TRUE, TRUE, FALSE, FALSE },
  { "mire été.mp4", TRUE, TRUE, FALSE, FALSE },
  { "mire.jpg", FALSE, TRUE, TRUE, FALSE },
  { "mire.png", FALSE, TRUE, TRUE, FALSE },
  { "muet.mp4", FALSE, TRUE, FALSE, FALSE },
  { "test.flac", TRUE, FALSE, FALSE, FALSE },
  { "test.webm", TRUE, TRUE, FALSE, FALSE },
  { "tronqué.webm", FALSE, FALSE, FALSE, TRUE },
  { "inexistant.mp4", FALSE, FALSE, FALSE, TRUE },
};

static void
completed (GObject *source G_GNUC_UNUSED, GAsyncResult *result, gpointer data)
{
  GAsyncResult **out = data;
  *out = g_object_ref (result);
}

static void
check_sample (gconstpointer data)
{
  const Sample *sample = data;
  const char *dir = g_getenv ("GND_MEDIA_FIXTURES");
  g_autoptr (GFile) file = NULL;
  g_autoptr (GAsyncResult) result = NULL;
  g_autoptr (NdFileInfo) info = NULL;
  g_autoptr (GError) error = NULL;
  g_autoptr (GCancellable) cancel = g_cancellable_new ();

  if (sample && !dir)
    {
      g_test_skip ("Set GND_MEDIA_FIXTURES to the synthetic media directory");
      return;
    }
  file = sample ? g_file_new_build_filename (dir, sample->name, NULL)
                : g_file_new_for_path ("/nonexistent");
  if (!sample)
    g_cancellable_cancel (cancel);
  nd_file_info_discover_async (file, cancel, completed, &result);
  while (!result)
    g_main_context_iteration (NULL, TRUE);
  info = nd_file_info_discover_finish (result, &error);
  if (!sample)
    {
      g_assert_error (error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
      return;
    }
  if (sample->invalid)
    {
      g_assert_nonnull (error);
      g_assert_null (info);
      return;
    }
  g_assert_no_error (error);
  g_autofree gchar *uri = g_file_get_uri (file);
  g_assert_cmpstr (nd_file_info_get_uri (info), ==, uri);
  g_assert_cmpint (!!nd_file_info_get_audio_id (info), ==, sample->audio);
  g_assert_cmpint (!!nd_file_info_get_video_id (info), ==, sample->video);
  g_assert_cmpint (nd_file_info_is_image (info), ==, sample->image);
  if (sample->image)
    {
      g_assert_cmpint (nd_file_info_get_duration_ms (info), ==, -1);
      g_assert_false (nd_file_info_is_seekable (info));
    }
  else
    {
      /* Four seconds with container-dependent audio padding. */
      g_assert_cmpint (nd_file_info_get_duration_ms (info), >=, 3900);
      g_assert_cmpint (nd_file_info_get_duration_ms (info), <=, 4100);
      if (g_str_has_suffix (sample->name, ".mp4"))
        g_assert_true (nd_file_info_is_seekable (info));
    }
  guint count = g_str_equal (sample->name, "deux pistes.mkv") ? 2 : sample->audio;
  g_assert_cmpuint (nd_file_info_audio_count (info), ==, count);
  g_assert_null (nd_file_info_audio_language (info, 0));
  g_assert_null (nd_file_info_audio_language (info, count + 1));
  g_autofree char *automatic = g_strdup (nd_file_info_get_audio_id (info));
  if (count == 2)
    {
      const char *first = nd_file_info_audio_language (info, 1);
      const char *second = nd_file_info_audio_language (info, 2);
      g_assert_true (!g_strcmp0 (first, "fr") || !g_strcmp0 (first, "fra") || !g_strcmp0 (first, "fre"));
      g_assert_true (!g_strcmp0 (second, "ar") || !g_strcmp0 (second, "ara"));
      g_assert_true (nd_file_info_select_audio (info, 1));
      g_assert_cmpstr (nd_file_info_get_audio_id (info), ==, automatic);
      g_assert_true (nd_file_info_select_audio (info, 2));
      g_assert_nonnull (nd_file_info_get_audio_id (info));
      g_assert_cmpstr (nd_file_info_get_audio_id (info), !=, automatic);
    }
  g_autofree char *selected = g_strdup (nd_file_info_get_audio_id (info));
  g_assert_false (nd_file_info_select_audio (info, count + 1));
  g_assert_cmpstr (nd_file_info_get_audio_id (info), ==, selected);
  g_assert_true (nd_file_info_select_audio (info, 0));
  g_assert_cmpstr (nd_file_info_get_audio_id (info), ==, automatic);
}

static void
reject_nonlocal (gconstpointer uri)
{
  g_autoptr (GFile) file = g_file_new_for_uri (uri);
  g_autoptr (GAsyncResult) result = NULL;
  g_autoptr (GError) error = NULL;

  nd_file_info_discover_async (file, NULL, completed, &result);
  while (!result)
    g_main_context_iteration (NULL, TRUE);
  g_assert_null (nd_file_info_discover_finish (result, &error));
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
}

static void
check_unknown_duration (void)
{
  g_autoptr(NdFileInfo) info = g_object_new (ND_TYPE_FILE_INFO, NULL);
  g_assert_cmpint (nd_file_info_get_duration_ms (info), ==, -1);
  g_assert_false (nd_file_info_is_seekable (info));
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/file-info/unknown-duration", check_unknown_duration);
  g_test_add_data_func ("/file-info/cancel", NULL, check_sample);
  g_test_add_data_func ("/file-info/remote", "https://invalid.invalid/a", reject_nonlocal);
  g_test_add_data_func ("/file-info/device", "file:///dev/null", reject_nonlocal);
  g_test_add_data_func ("/file-info/folder", "file:///", reject_nonlocal);
  for (guint i = 0; i < G_N_ELEMENTS (samples); i++)
    {
      g_autofree gchar *name = g_strdup_printf ("/file-info/%u", i);
      g_test_add_data_func (name, &samples[i], check_sample);
    }
  return g_test_run ();
}
