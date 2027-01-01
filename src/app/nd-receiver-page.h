/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <adwaita.h>
#include "nd-route.h"
#include "nd-sink.h"

G_BEGIN_DECLS

#define ND_TYPE_RECEIVER_PAGE (nd_receiver_page_get_type ())
G_DECLARE_FINAL_TYPE (NdReceiverPage, nd_receiver_page, ND, RECEIVER_PAGE, GtkBox)

typedef struct
{
  gchar   *label;
  gchar   *protocol;
  NdRoute *route; /* Non-NULL for Go2TV targets (Cast, DLNA, AirPlay) */
  NdSink  *sink;  /* Non-NULL for native C targets (Miracast WFD, native Cast) */
} NdRelayTarget;

NdRelayTarget *nd_relay_target_new_route (const gchar   *label,
                                          const NdRoute *route);
NdRelayTarget *nd_relay_target_new_sink  (const gchar   *label,
                                          const gchar   *protocol,
                                          NdSink        *sink);
void           nd_relay_target_free      (NdRelayTarget *target);

/* Signals:
 * - "refresh-targets" ()
 * - "relay-native-start" (const gchar *relay_id, NdSink *sink, const gchar *media_url, gboolean live)
 * - "relay-native-stop" (const gchar *relay_id) -- empty/NULL stops all native relays
 * - "running-changed" (gboolean running)
 */
GtkWidget *nd_receiver_page_new              (gpointer        avahi_client);
void       nd_receiver_page_set_interface    (NdReceiverPage *self,
                                              const gchar    *iface);
void       nd_receiver_page_set_options      (NdReceiverPage *self,
                                              gboolean        economy,
                                              gboolean        software);
void       nd_receiver_page_set_targets      (NdReceiverPage *self,
                                              GPtrArray      *targets); /* element-type NdRelayTarget */
void       nd_receiver_page_set_native_state (NdReceiverPage *self,
                                              const gchar    *relay_id,
                                              const gchar    *state,
                                              const gchar    *detail);
gboolean   nd_receiver_page_is_running       (NdReceiverPage *self);
void       nd_receiver_page_stop             (NdReceiverPage *self);

G_END_DECLS
