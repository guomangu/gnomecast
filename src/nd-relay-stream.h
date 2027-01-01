/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <gst/gst.h>

G_BEGIN_DECLS

#define ND_TYPE_RELAY_STREAM (nd_relay_stream_get_type ())
G_DECLARE_FINAL_TYPE (NdRelayStream, nd_relay_stream, ND, RELAY_STREAM, GObject)

/* GStreamer URI-to-appsrc bridge for relaying any received cast stream
 * (AirPlay, DLNA, Google Cast, Miracast, Web) into native C sinks such as
 * Miracast (WFD P2P / MICE) and native Google Cast. */
NdRelayStream *nd_relay_stream_new          (const gchar   *uri,
                                             gboolean       live);
GstElement    *nd_relay_stream_create_video (NdRelayStream *self);
GstElement    *nd_relay_stream_create_audio (NdRelayStream *self);
void           nd_relay_stream_stop         (NdRelayStream *self);

G_END_DECLS
