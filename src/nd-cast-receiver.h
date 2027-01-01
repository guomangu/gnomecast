/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <gio/gio.h>
#include "nd-route.h"

G_BEGIN_DECLS

#define ND_TYPE_CAST_RECEIVER (nd_cast_receiver_get_type ())
G_DECLARE_FINAL_TYPE (NdCastReceiver, nd_cast_receiver, ND, CAST_RECEIVER, GObject)

typedef struct
{
  const gchar *interface;
  const gchar *name;
  guint        port;
  guint        cast_port;
  guint        miracast_port;
  guint        mice_port;
  gboolean     enable_airplay;
  gboolean     enable_cast;
  gboolean     enable_dlna;
  gboolean     enable_miracast;
  gboolean     disable_mdns;
} NdReceiverConfig;

NdCastReceiver *nd_cast_receiver_new               (const gchar            *helper_path);
void            nd_cast_receiver_start             (NdCastReceiver         *self,
                                                    const NdReceiverConfig *config);
void            nd_cast_receiver_stop              (NdCastReceiver         *self);
gboolean        nd_cast_receiver_is_running        (NdCastReceiver         *self);
const gchar    *nd_cast_receiver_get_ip            (NdCastReceiver         *self);
const gchar    *nd_cast_receiver_get_interface     (NdCastReceiver         *self);
guint           nd_cast_receiver_get_port          (NdCastReceiver         *self);
guint           nd_cast_receiver_get_cast_port     (NdCastReceiver         *self);
guint           nd_cast_receiver_get_miracast_port (NdCastReceiver         *self);
guint           nd_cast_receiver_get_mice_port     (NdCastReceiver         *self);
const gchar    *nd_cast_receiver_get_web_url       (NdCastReceiver         *self);
const gchar    *nd_cast_receiver_get_name          (NdCastReceiver         *self);

/* Active incoming stream accessors (NULL when idle). */
const gchar    *nd_cast_receiver_get_stream_id     (NdCastReceiver         *self);
const gchar    *nd_cast_receiver_get_stream_url    (NdCastReceiver         *self);
const gchar    *nd_cast_receiver_get_stream_proto  (NdCastReceiver         *self);
const gchar    *nd_cast_receiver_get_stream_title  (NdCastReceiver         *self);
const gchar    *nd_cast_receiver_get_stream_sender (NdCastReceiver         *self);
gboolean        nd_cast_receiver_get_stream_live   (NdCastReceiver         *self);

/* Relay controls for Go2TV targets (DLNA, Google Cast, AirPlay).
 * Supports concurrent M-to-N relays identified by relay_id. */
gboolean        nd_cast_receiver_start_relay       (NdCastReceiver         *self,
                                                    const gchar            *relay_id,
                                                    const NdRoute          *route,
                                                    const gchar            *stream_id,
                                                    const gchar            *av_mode,
                                                    gboolean                economy,
                                                    gboolean                software);
void            nd_cast_receiver_stop_relay        (NdCastReceiver         *self,
                                                    const gchar            *relay_id);
void            nd_cast_receiver_stop_stream       (NdCastReceiver         *self,
                                                    const gchar            *stream_id);
void            nd_cast_receiver_send_pin          (NdCastReceiver         *self,
                                                    const gchar            *pin);

const gchar *nd_cast_receiver_get_air_device (NdCastReceiver *self);
const gchar *nd_cast_receiver_get_air_pi (NdCastReceiver *self);
const gchar *nd_cast_receiver_get_air_key (NdCastReceiver *self);
G_END_DECLS
