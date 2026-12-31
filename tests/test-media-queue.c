/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-media-queue.h"
#include <glib/gstdio.h>
#include <unistd.h>

static void
completed (GObject *object, GAsyncResult *result, gpointer data)
{
  GAsyncResult **slot = data;
  g_assert_null (*slot);
  *slot = g_object_ref (result);
}

static void
add (NdMediaQueue *queue, GListStore *files, gboolean folder,
     GCancellable *cancel, int expected_error)
{
  g_autoptr(GAsyncResult) result = NULL;
  g_autoptr(GError) error = NULL;
  guint before = nd_media_queue_length (queue);

  nd_media_queue_add_async (queue, G_LIST_MODEL (files), folder, cancel, completed, &result);
  g_list_store_remove_all (files);
  while (!result)
    g_main_context_iteration (NULL, TRUE);
  g_assert_cmpuint (nd_media_queue_length (queue), ==, before);
  gboolean ok = nd_media_queue_add_finish (queue, result, &error);
  if (expected_error < 0)
    {
      g_assert_no_error (error);
      g_assert_true (ok);
    }
  else
    {
      g_assert_false (ok);
      g_assert_error (error, G_IO_ERROR, expected_error);
      g_assert_cmpuint (nd_media_queue_length (queue), ==, before);
    }
}

static void
changed (NdMediaQueue *queue, guint *count)
{
  (*count)++;
}

static void
test_queue (void)
{
  g_autoptr(NdMediaQueue) queue = nd_media_queue_new ();
  g_autoptr(GListStore) files = g_list_store_new (G_TYPE_FILE);
  g_autofree char *dir = g_dir_make_tmp ("gnomecast-queue-XXXXXX", NULL);
  g_assert_nonnull (dir);
  g_autoptr(GFile) folder = g_file_new_for_path (dir);
  const char *names[] = { "z.mp4", "a.png", "b.mp3", ".secret.mp4", "list.m3u8", "notes.txt" };
  g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func (g_object_unref);
  guint changes = 0;

  g_signal_connect (queue, "changed", G_CALLBACK (changed), &changes);
  g_assert_false (nd_media_queue_advance (queue));
  g_list_store_append (files, folder);
  add (queue, files, TRUE, NULL, G_IO_ERROR_NOT_FOUND);
  for (guint i = 0; i < G_N_ELEMENTS (names); i++)
    {
      GFile *file = g_file_get_child (folder, names[i]);
      g_assert_true (g_file_set_contents (g_file_peek_path (file), "", 0, NULL));
      g_ptr_array_add (items, file);
    }
  g_autofree char *link = g_build_filename (dir, "link.mp4", NULL);
  g_autofree char *sub = g_build_filename (dir, "sub.mp4", NULL);
  g_assert_cmpint (symlink ("z.mp4", link), ==, 0);
  g_assert_cmpint (g_mkdir (sub, 0700), ==, 0);
  g_list_store_append (files, folder);
  add (queue, files, TRUE, NULL, -1);
  g_assert_cmpuint (changes, ==, 1);
  g_assert_cmpuint (nd_media_queue_length (queue), ==, 3);
  for (guint i = 0; i < 3; i++)
    g_assert_true (g_file_equal (nd_media_queue_get (queue, i), items->pdata[(i+1)%3]));
  g_assert_null (nd_media_queue_get (queue, 3));

  g_autoptr(GFile) current = g_object_ref (nd_media_queue_get (queue, 0));
  g_list_store_append (files, items->pdata[0]);
  g_list_store_append (files, items->pdata[1]);
  add (queue, files, FALSE, NULL, -1);
  g_assert_cmpuint (nd_media_queue_length (queue), ==, 5);
  g_assert_true (g_file_equal (nd_media_queue_get (queue, 3), items->pdata[1]));
  /* Two occurrences of z.mp4 keep independent track choices. */
  g_assert_cmpuint (nd_media_queue_get_audio (queue, 2), ==, 0);
  g_assert_true (nd_media_queue_set_audio (queue, 2, 2));
  g_assert_true (nd_media_queue_set_audio (queue, 2, 2));
  g_assert_true (nd_media_queue_set_audio (queue, 4, 1));
  g_assert_false (nd_media_queue_set_audio (queue, 2, 65));
  g_assert_false (nd_media_queue_set_audio (queue, 5, 1));
  g_assert_cmpuint (changes, ==, 4);
  g_assert_false (nd_media_queue_move (queue, 1, 1));
  g_assert_false (nd_media_queue_move (queue, 1, 5));
  g_assert_false (nd_media_queue_remove (queue, 5));
  g_assert_true (nd_media_queue_move (queue, 2, 1));
  g_assert_true (nd_media_queue_remove (queue, 2));
  g_assert_true (current == nd_media_queue_get (queue, 0));
  g_assert_cmpuint (changes, ==, 6);
  g_assert_cmpuint (nd_media_queue_get_audio (queue, 1), ==, 2);
  g_assert_cmpuint (nd_media_queue_get_audio (queue, 3), ==, 1);

  g_autoptr(GCancellable) cancel = g_cancellable_new ();
  g_cancellable_cancel (cancel);
  g_list_store_append (files, folder);
  add (queue, files, TRUE, cancel, G_IO_ERROR_CANCELLED);
  g_list_store_append (files, items->pdata[0]);
  g_list_store_append (files, folder);
  add (queue, files, FALSE, NULL, G_IO_ERROR_INVALID_ARGUMENT);
  g_autoptr(GFile) missing = g_file_get_child (folder, "missing.mp4");
  g_list_store_append (files, missing);
  add (queue, files, FALSE, NULL, G_IO_ERROR_NOT_FOUND);
  g_assert_cmpuint (changes, ==, 6);
  g_assert_true (nd_media_queue_advance (queue));
  g_assert_true (g_file_equal (nd_media_queue_get (queue, 0), items->pdata[0]));
  g_assert_cmpuint (nd_media_queue_get_audio (queue, 0), ==, 2);
  g_assert_true (nd_media_queue_set_audio (queue, 0, 0));
  g_assert_cmpuint (nd_media_queue_get_audio (queue, 0), ==, 0);
  g_assert_true (nd_media_queue_advance (queue));
  g_assert_true (nd_media_queue_advance (queue));
  g_assert_false (nd_media_queue_advance (queue));
  g_assert_cmpuint (changes, ==, 10);
  g_assert_cmpuint (nd_media_queue_get_audio (queue, 0), ==, 1);
  g_assert_cmpuint (nd_media_queue_length (queue), ==, 1);

  g_autoptr(GFile) external = g_file_get_child (folder, "été.srt");
  g_list_store_append (files, items->pdata[0]);
  add (queue, files, FALSE, NULL, -1);
  g_assert_true (nd_media_queue_set_subtitle (queue, 0, 1, NULL, -250));
  g_assert_true (nd_media_queue_set_subtitle (queue, 1, 0, external, 500));
  g_assert_false (nd_media_queue_set_subtitle (queue, 1, 1, external, 0));
  g_assert_false (nd_media_queue_set_subtitle (queue, 1, 65, NULL, 0));
  g_assert_false (nd_media_queue_set_subtitle (queue, 1, 0, external, -600001));
  g_assert_false (nd_media_queue_set_subtitle (queue, 1, 0, items->pdata[0], 0));
  g_assert_true (nd_media_queue_move (queue, 1, 0));
  g_assert_cmpuint (nd_media_queue_get_subtitle (queue, 1), ==, 1);
  g_assert_cmpint (nd_media_queue_get_subtitle_offset (queue, 1), ==, -250);
  g_assert_true (g_file_equal (nd_media_queue_get_subtitle_file (queue, 0), external));
  g_assert_cmpint (nd_media_queue_get_subtitle_offset (queue, 0), ==, 500);
  g_assert_true (nd_media_queue_set_subtitle (queue, 0, 0, NULL, 0));
  g_assert_null (nd_media_queue_get_subtitle_file (queue, 0));
  g_assert_cmpint (nd_media_queue_get_subtitle_offset (queue, 0), ==, 0);
  g_assert_true (nd_media_queue_advance (queue));
  g_assert_cmpuint (nd_media_queue_get_subtitle (queue, 0), ==, 1);
  g_assert_true (nd_media_queue_set_subtitle (queue, 0, 0, NULL, 0));
  g_assert_cmpuint (nd_media_queue_get_subtitle (queue, 0), ==, 0);

  g_assert_cmpint (g_unlink (link), ==, 0);
  g_assert_cmpint (g_rmdir (sub), ==, 0);
  for (guint i = 0; i < items->len; i++)
    g_assert_cmpint (g_unlink (g_file_peek_path (items->pdata[i])), ==, 0);
  g_assert_cmpint (g_rmdir (dir), ==, 0);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/media-queue/batches", test_queue);
  return g_test_run ();
}
