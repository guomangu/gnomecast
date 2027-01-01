/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <glib-object.h>

#ifdef HAVE_AVAHI
#include <avahi-gobject/ga-client.h>
#endif

G_BEGIN_DECLS

#define ND_TYPE_AVAHI_PUBLISHER (nd_avahi_publisher_get_type ())
G_DECLARE_FINAL_TYPE (NdAvahiPublisher, nd_avahi_publisher, ND, AVAHI_PUBLISHER, GObject)

#ifdef HAVE_AVAHI
NdAvahiPublisher *nd_avahi_publisher_new (GaClient *client);
#else
NdAvahiPublisher *nd_avahi_publisher_new (gpointer  client);
#endif

void nd_avahi_publisher_publish (NdAvahiPublisher *self,
                                 const gchar      *name,
                                 const gchar      *iface,
                            const gchar      *air_device,
                            const gchar      *air_pi,
                            const gchar      *air_key,
                                 guint             http_port,
                                 guint             cast_port,
                                 guint             miracast_port,
                                 guint             mice_port,
                                 gboolean          enable_airplay,
                                 gboolean          enable_cast,
                                 gboolean          enable_miracast);
void nd_avahi_publisher_unpublish (NdAvahiPublisher *self);

G_END_DECLS
