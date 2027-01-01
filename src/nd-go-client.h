/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

#define ND_TYPE_GO_CLIENT (nd_go_client_get_type ())
G_DECLARE_FINAL_TYPE (NdGoClient, nd_go_client, ND, GO_CLIENT, GObject)

/* Single use, on the GTK default main context. Stop before dropping the last
 * external reference. Signals: ready (), message (JSON), closed (reason).
 * The helper path must be absolute. NULL selects the installed helper. */
NdGoClient *nd_go_client_new   (const char   *path);
/* Takes ownership of fd even if never started. Requires desktop support. */
NdGoClient *nd_go_client_new_desktop (const char *path, int fd);
/* Launches the universal cast receiver & relay session (--ipc-receiver). */
NdGoClient *nd_go_client_new_receiver (const char *path);
void        nd_go_client_start (NdGoClient   *self,
                                GCancellable *cancellable);
gboolean    nd_go_client_send  (NdGoClient   *self,
                                const char   *json,
                                GError      **error);
void        nd_go_client_stop  (NdGoClient   *self);

G_END_DECLS
