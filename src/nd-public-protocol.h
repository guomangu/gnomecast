/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "nd-sink.h"

/* org.gnome.NetworkDisplays.Manager.Displays has its own stable wire values. */
static inline guint32
nd_public_protocol (NdSinkProtocol protocol)
{
  switch (protocol)
    {
    case ND_SINK_PROTOCOL_WFD_P2P:
      return 1;
    case ND_SINK_PROTOCOL_WFD_MICE:
      return 2;
    case ND_SINK_PROTOCOL_CC:
      return 3;
    default:
      return 0;
    }
}
