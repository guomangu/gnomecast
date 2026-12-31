/* nd-wfd-p2p-provider.h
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
#include "nd-provider.h"

G_BEGIN_DECLS

#define ND_TYPE_WFD_P2P_PROVIDER (nd_wfd_p2p_provider_get_type ())
G_DECLARE_FINAL_TYPE (NdWFDP2PProvider, nd_wfd_p2p_provider, ND, WFD_P2P_PROVIDER, GObject)


NdWFDP2PProvider * nd_wfd_p2p_provider_new (NMClient * client, NMDevice * device);

NMClient *  nd_wfd_p2p_provider_get_client (NdWFDP2PProvider *provider);
NMDevice *  nd_wfd_p2p_provider_get_device (NdWFDP2PProvider *provider);


typedef enum {
  ND_FIND_IDLE,
  ND_FIND_START,
  ND_FIND_STOP,
} NdFindAction;

typedef struct {
  NdFindAction pending;
  gboolean active;
  gboolean failed;
} NdFindState;

/* NetworkManager takes over when activation begins. Never stop its Find
 * or carry ownership of an old scan into the next disconnected period. */
static inline NdFindAction
nd_find_update (NdFindState *find, NMDeviceState state, gboolean requested, gboolean renew)
{
  if (state != NM_DEVICE_STATE_DISCONNECTED)
    {
      find->active = FALSE;
      find->failed = FALSE;
      return ND_FIND_IDLE;
    }

  if (find->pending != ND_FIND_IDLE)
    return ND_FIND_IDLE;

  if (requested && (!find->active || renew))
    {
      find->active = TRUE;
      find->pending = ND_FIND_START;
    }
  else if (!requested && find->active)
    {
      find->active = FALSE;
      if (!find->failed)
        find->pending = ND_FIND_STOP;
      find->failed = FALSE;
    }
  return find->pending;
}

static inline void
nd_find_complete (NdFindState *find, gboolean success)
{
  /* Failed starts retain the retry timer but must not stop someone else's scan. */
  find->failed = find->active && find->pending == ND_FIND_START && !success;
  find->pending = ND_FIND_IDLE;
}

typedef enum {
  ND_PEER_KEEP,
  ND_PEER_ADD,
  ND_PEER_REMOVE,
} NdPeerAction;

/* Freeze published identities while StopFind may temporarily evict a peer.
 * A fresh snapshot on resume must compare NM objects, not names or MACs. */
static inline NdPeerAction
nd_peer_update (gboolean discover, gboolean published, gboolean present, GBytes *ies)
{
  if (!discover)
    return ND_PEER_KEEP;

  /* Accept both raw Device Information (six bytes on Fire TV) and the
   * subelement representation from other supplicants. */
  gboolean visible = present && ies && g_bytes_get_size (ies) > 0;
  if (published == visible)
    return ND_PEER_KEEP;
  return visible ? ND_PEER_ADD : ND_PEER_REMOVE;
}

G_END_DECLS
