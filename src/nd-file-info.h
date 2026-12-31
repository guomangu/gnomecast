/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

#define ND_TYPE_FILE_INFO (nd_file_info_get_type ())
G_DECLARE_FINAL_TYPE (NdFileInfo, nd_file_info, ND, FILE_INFO, GObject)

void nd_file_info_discover_async (GFile               *file,
                                  GCancellable        *cancellable,
                                  GAsyncReadyCallback  callback,
                                  gpointer             user_data);
NdFileInfo *nd_file_info_discover_finish (GAsyncResult *result, GError **error);

/* Borrowed strings. An absent stream has a NULL ID. */
const char *nd_file_info_get_uri (NdFileInfo *self);
const char *nd_file_info_get_audio_id (NdFileInfo *self);
const char *nd_file_info_get_video_id (NdFileInfo *self);
/* One-based track numbers, 0 selects automatic audio. Language is borrowed
 * or NULL if unlabelled. Select before constructing the playback stream. */
guint nd_file_info_audio_count (NdFileInfo *self);
const gchar *nd_file_info_audio_language (NdFileInfo *self, guint track);
gboolean nd_file_info_select_audio (NdFileInfo *self, guint track);
guint nd_file_info_subtitle_count (NdFileInfo *self);
const gchar *nd_file_info_subtitle_language (NdFileInfo *self, guint track);
const gchar *nd_file_info_subtitle_id (NdFileInfo *self, guint track);
gboolean nd_file_info_is_image (NdFileInfo *self);

/* Discovery snapshot. Unknown duration and still images return -1. */
gint64 nd_file_info_get_duration_ms (NdFileInfo *self);
gboolean nd_file_info_is_seekable (NdFileInfo *self);

G_END_DECLS
