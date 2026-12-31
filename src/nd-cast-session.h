/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <gio/gio.h>
#include "nd-sink.h"
#include "nd-source-spec.h"

G_BEGIN_DECLS

#define ND_TYPE_CAST_SESSION (nd_cast_session_get_type ())
G_DECLARE_FINAL_TYPE (NdCastSession, nd_cast_session, ND, CAST_SESSION, GObject)

/* Main-context API. All getters and start return borrowed values until stop.
 * Generation zero indicates that a nested transition was rejected. */
NdCastSession *nd_cast_session_new             (void);
guint64        nd_cast_session_begin           (NdCastSession *self,
                                               NdSink        *route,
                                               NdSourceSpec  *source);
/* Manage portal lifetime for an external transport. Native start is disabled. */
guint64        nd_cast_session_begin_portal    (NdCastSession *self);
void           nd_cast_session_set_economy     (NdCastSession *self, gboolean economy);
void           nd_cast_session_set_software     (NdCastSession *self, gboolean software);
gboolean       nd_cast_session_is_current      (NdCastSession *self,
                                               guint64        generation);
GCancellable  *nd_cast_session_get_cancellable (NdCastSession *self);
NdSink        *nd_cast_session_get_sink        (NdCastSession *self);
NdSourceSpec  *nd_cast_session_get_source      (NdCastSession *self);
const char    *nd_cast_session_get_uuid        (NdCastSession *self);
/* Factory callbacks can run on an RTSP worker. Their non-UI owner remains
 * referenced through the last callback in progress at stop. */
NdSink        *nd_cast_session_start           (NdCastSession *self,
                                               guint64        generation,
                                               GCallback      video,
                                               GCallback      audio,
                                               GObject       *owner);
void           nd_cast_session_stop            (NdCastSession *self);

G_END_DECLS
