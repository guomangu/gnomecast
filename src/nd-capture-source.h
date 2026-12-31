/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <gio/gio.h>
#include <gst/gst.h>

G_BEGIN_DECLS

#define ND_TYPE_CAPTURE_SOURCE (nd_capture_source_get_type ())
G_DECLARE_FINAL_TYPE (NdCaptureSource, nd_capture_source, ND, CAPTURE_SOURCE, GObject)

/* Exactly one stream. type may be NULL. A missing source_type means monitor. */
gboolean nd_capture_source_parse_streams (GVariant *streams, guint32 *node,
                                          guint32 *type, GError **error);

/* Floating video filter, before intervideo. */
GstElement *nd_capture_source_new_crop (void);
/* Window-only variant: defer a transition to uniform black for 120 ms. */
GstElement *nd_capture_source_new_window_crop (void);
/* Floating, optional substitute when a transport expects a negotiated track. */
GstElement *nd_capture_source_new_silence (void);
gboolean nd_capture_source_valid_fd (int fd);

/* Prepare on the main thread, without starting capture. Always consume fd and
 * optional audio (floating or owned), including on failure. */
NdCaptureSource *nd_capture_source_new_pipewire (int fd, guint32 node, guint32 type,
                                                GstElement *audio, GError **error);
NdCaptureSource *nd_capture_source_new_x11 (GstElement *audio, GError **error);

/* Apply the per-window choice before handing the source to the transport. */
void nd_capture_source_set_economy (NdCaptureSource *self, gboolean economy);
void nd_capture_source_set_fill (NdCaptureSource *self, gboolean fill);

/* Transfer full, non-floating, once per track. Safe from pipeline threads. */
GstElement *nd_capture_source_take_video (NdCaptureSource *self);
GstElement *nd_capture_source_take_audio (NdCaptureSource *self);

G_END_DECLS
