/* nd-wfd-p2p-sink.h
 *
 * Copyright 2018 Benjamin Berg <bberg@redhat.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include <NetworkManager.h>
#include "nd-sink.h"

G_BEGIN_DECLS

#define ND_TYPE_WFD_P2P_SINK (nd_wfd_p2p_sink_get_type ())
G_DECLARE_FINAL_TYPE (NdWFDP2PSink, nd_wfd_p2p_sink, ND, WFD_P2P_SINK, GObject)

NdWFDP2PSink  *nd_wfd_p2p_sink_new (NMClient * client,
                                    NMDevice * device,
                                    NMWifiP2PPeer * peer);

NMClient      *nd_wfd_p2p_sink_get_client (NdWFDP2PSink * sink);
NMDevice      *nd_wfd_p2p_sink_get_device (NdWFDP2PSink * sink);
NMWifiP2PPeer *nd_wfd_p2p_sink_get_peer (NdWFDP2PSink * sink);
NdWFDP2PSink  *nd_wfd_p2p_sink_from_uri (gchar *uri);

guint nd_wfd_p2p_sink_listening_port (NdWFDP2PSink *self);

const char *nd_wfd_p2p_phase_for_state (NMDeviceState state);
const char *nd_wfd_p2p_activation_error (const GError *error);

/* Strict RFC1918 host/prefix. NULL selects automatic mode only in the setter.
 * Change only while disconnected. The getter returns a borrowed string. */
gboolean nd_wfd_p2p_ipv4_valid (const char *cidr);
gboolean nd_wfd_p2p_sink_set_ipv4 (NdWFDP2PSink *self, const char *cidr);
const char *nd_wfd_p2p_sink_get_ipv4 (NdWFDP2PSink *self);

G_END_DECLS
