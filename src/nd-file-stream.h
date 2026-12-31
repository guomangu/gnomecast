/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <gst/gst.h>
#include "nd-file-info.h"

G_BEGIN_DECLS
#define ND_TYPE_FILE_STREAM (nd_file_stream_get_type ())
G_DECLARE_FINAL_TYPE (NdFileStream, nd_file_stream, ND, FILE_STREAM, GObject)

NdFileStream *nd_file_stream_new (NdFileInfo *info);
/* Each factory returns a full non-floating reference. Audio may be absent. */
GstElement *nd_file_stream_create_video (NdFileStream *self);
GstElement *nd_file_stream_create_audio (NdFileStream *self);
void nd_file_stream_set_paused (NdFileStream *self, gboolean paused);
/* Set before playback. Default 10 seconds, range 1..3600. */
void nd_file_stream_set_photo_seconds (NdFileStream *self, guint seconds);
/* Before playback only. External content is checked on the worker thread. */
gboolean nd_file_stream_set_subtitle (NdFileStream *self, guint track, GFile *external, gint offset_ms);
void nd_file_stream_stop (NdFileStream *self);
G_END_DECLS
