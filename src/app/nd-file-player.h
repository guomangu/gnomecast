/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "nd-route.h"
#include "nd-source-spec.h"

G_BEGIN_DECLS

#define ND_TYPE_FILE_PLAYER (nd_file_player_get_type ())
G_DECLARE_FINAL_TYPE (NdFilePlayer, nd_file_player, ND, FILE_PLAYER, GObject)

/* "state" (name, detail) reports connecting, pairing, playing, stopping,
 * paused, control_failed, ended, error and forgotten. Detail is always suitable for plain text. */
NdFilePlayer *nd_file_player_new (void);
/* True only inside the synchronous "ended" state callback for a confirmed
 * natural file end. Read before starting another item. Missing or ambiguous
 * receiver evidence, desktop sessions, cancellation and errors never advance. */
gboolean nd_file_player_completed (NdFilePlayer *self);
gboolean nd_file_player_was_confirmed (NdFilePlayer *self);
gboolean nd_file_player_is_recoverable (NdFilePlayer *self);
gboolean nd_file_player_busy (NdFilePlayer *self);
void nd_file_player_start (NdFilePlayer *self, NdSourceSpec *source, const NdRoute *route);
/* Static allowlisted name from this desktop session, or NULL until sending. */
const gchar *nd_file_player_get_encoder (NdFilePlayer *self);

/* "transport" (guint port, const gchar *phase) reports listening,
 * requested and sending for the same live desktop listener in that order.
 * Always consumes fd. Desktop playing detail is "live" or "video_only". */
void nd_file_player_start_desktop (NdFilePlayer *self, const NdRoute *route, int fd, guint32 node, gboolean fill, gboolean audio, gboolean window, gboolean economy, gboolean software);
void nd_file_player_pair (NdFilePlayer *self, const gchar *pin);
void nd_file_player_set_credentials (NdFilePlayer *self, const gchar *credentials_json);
void nd_file_player_set_audio_device (NdFilePlayer *self, const gchar *audio_device);
/* File only. TRUE means submitted, not confirmed. Keep the previous state
 * until paused, playing, control_failed or a terminal event arrives. */
gboolean nd_file_player_set_paused (NdFilePlayer *self, gboolean paused);
/* File-only "progress" signal (gint64 position_ms, gint64 duration_ms,
 * gboolean seekable). Unknown times are -1. A seek completes on a confirmed
 * position or control_failed, independently of the paused state. */
gboolean nd_file_player_seek (NdFilePlayer *self, gint64 position_ms);
/* File only. "mixer" reports measured volume (-1 unknown), mute,
 * can_volume and can_mute. Never set a value to initialize a session. */
gboolean nd_file_player_set_volume (NdFilePlayer *self, gdouble volume);
gboolean nd_file_player_set_mute (NdFilePlayer *self, gboolean mute);
void nd_file_player_stop (NdFilePlayer *self);
void nd_file_player_forget (NdFilePlayer *self);

G_END_DECLS
