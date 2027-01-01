/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <adwaita.h>
#include "nd-route.h"
#include "nd-sink.h"

G_BEGIN_DECLS

#define ND_TYPE_RECEIVER_PAGE (nd_receiver_page_get_type ())
G_DECLARE_FINAL_TYPE (NdReceiverPage, nd_receiver_page, ND, RECEIVER_PAGE, GtkBox)

/* Inline Universal Cast Receiver & Relay panel embedded into the main page.
 * Reuses the main window's device list (find_sink_list) and multi-select bar
 * for target selection.
 *
 * Signals:
 * - "auto-relay-requested" (const gchar *stream_id)
 * - "relay-native-start" (const gchar *relay_id, NdSink *sink, const gchar *media_url, gboolean live, gboolean with_audio, gboolean with_video)
 * - "relay-native-stop" (const gchar *relay_id)
 * - "running-changed" (gboolean running)
 */
GtkWidget   *nd_receiver_page_new               (gpointer        avahi_client);
GtkWidget   *nd_receiver_page_get_hub_widget    (NdReceiverPage *self);
void         nd_receiver_page_set_interface     (NdReceiverPage *self,
                                                 const gchar    *iface);
void         nd_receiver_page_set_options       (NdReceiverPage *self,
                                                 gboolean        economy,
                                                 gboolean        software);
gboolean     nd_receiver_page_relay_to_route    (NdReceiverPage *self,
                                                 const gchar    *stream_id,
                                                 const NdRoute  *route,
                                                 const gchar    *mode);
gboolean     nd_receiver_page_relay_to_sink     (NdReceiverPage *self,
                                                 const gchar    *stream_id,
                                                 NdSink         *sink,
                                                 const gchar    *label,
                                                 const gchar    *mode);
void         nd_receiver_page_set_native_state  (NdReceiverPage *self,
                                                 const gchar    *relay_id,
                                                 const gchar    *state,
                                                 const gchar    *detail);
gboolean     nd_receiver_page_is_running        (NdReceiverPage *self);
gboolean     nd_receiver_page_has_streams       (NdReceiverPage *self);
const gchar *nd_receiver_page_get_receiver_name (NdReceiverPage *self);
void         nd_receiver_page_stop              (NdReceiverPage *self);

G_END_DECLS
