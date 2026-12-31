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
} NdFindState;

/* NetworkManager takes over when activation begins. Never stop its Find
 * or carry ownership of an old scan into the next disconnected period. */
static inline NdFindAction
nd_find_update (NdFindState *find, NMDeviceState state, gboolean requested, gboolean renew)
{
  if (state != NM_DEVICE_STATE_DISCONNECTED)
    {
      find->active = FALSE;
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
      find->pending = ND_FIND_STOP;
    }
  return find->pending;
}

G_END_DECLS
