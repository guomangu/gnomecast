/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

#define ND_TYPE_MEDIA_QUEUE (nd_media_queue_get_type ())
G_DECLARE_FINAL_TYPE (NdMediaQueue, nd_media_queue, ND, MEDIA_QUEUE, GObject)

/* Use on the owning main context. One "changed" signal per mutation.
 * The playback controller protects index zero while it is playing. */
NdMediaQueue *nd_media_queue_new (void);
guint nd_media_queue_length (NdMediaQueue *self);
/* Borrowed until the next mutation, NULL outside the queue. */
GFile *nd_media_queue_get (NdMediaQueue *self, guint index);
/* Audio belongs to the queue entry, not the file. 0 = automatic. */
guint nd_media_queue_get_audio (NdMediaQueue *self, guint index);
gboolean nd_media_queue_set_audio (NdMediaQueue *self, guint index, guint track);
guint nd_media_queue_get_subtitle (NdMediaQueue *self, guint index);
GFile *nd_media_queue_get_subtitle_file (NdMediaQueue *self, guint index);
gint nd_media_queue_get_subtitle_offset (NdMediaQueue *self, guint index);
/* Set a one-based track or local sidecar after consent. 0, NULL, 0 clears it. */
gboolean nd_media_queue_set_subtitle (NdMediaQueue *self, guint index, guint track,
                                      GFile *external, gint offset_ms);
gboolean nd_media_queue_remove (NdMediaQueue *self, guint index);
gboolean nd_media_queue_move (NdMediaQueue *self, guint from, guint to);
gboolean nd_media_queue_advance (NdMediaQueue *self);

/* Snapshot the selection before dispatching local filesystem work.
 * Call finish once to append the whole sorted batch atomically. */
void nd_media_queue_add_async (NdMediaQueue        *self,
                               GListModel          *files,
                               gboolean             folder,
                               GCancellable        *cancellable,
                               GAsyncReadyCallback  callback,
                               gpointer             user_data);
gboolean nd_media_queue_add_finish (NdMediaQueue *self, GAsyncResult *result, GError **error);

G_END_DECLS
