/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "gnome-network-displays-config.h"
#include "nd-avahi-publisher.h"

#ifdef HAVE_AVAHI
#include <avahi-gobject/ga-entry-group.h>
#include <avahi-common/strlst.h>
#include <net/if.h>
#endif

struct _NdAvahiPublisher
{
  GObject parent_instance;
#ifdef HAVE_AVAHI
  GaClient     *client;
  gboolean      owns_client;
  GaEntryGroup *group;
  gchar        *device_id;
  gchar        *uuid_hex;
#endif
};

G_DEFINE_TYPE (NdAvahiPublisher, nd_avahi_publisher, G_TYPE_OBJECT)

void
nd_avahi_publisher_unpublish (NdAvahiPublisher *self)
{
  g_return_if_fail (ND_IS_AVAHI_PUBLISHER (self));
#ifdef HAVE_AVAHI
  if (self->group)
    {
      ga_entry_group_reset (self->group, NULL);
      g_clear_object (&self->group);
    }
#endif
}

void
nd_avahi_publisher_publish (NdAvahiPublisher *self,
                            const gchar      *name,
                            const gchar      *iface,
                            guint             http_port,
                            guint             cast_port,
                            guint             miracast_port,
                            guint             mice_port,
                            gboolean          enable_airplay,
                            gboolean          enable_cast,
                            gboolean          enable_miracast)
{
  g_return_if_fail (ND_IS_AVAHI_PUBLISHER (self));
  nd_avahi_publisher_unpublish (self);

#ifdef HAVE_AVAHI
  if (!self->client)
    {
      g_autoptr(GError) err = NULL;
      self->client = ga_client_new (GA_CLIENT_FLAG_NO_FAIL);
      if (!ga_client_start (self->client, &err))
        {
          g_debug ("NdAvahiPublisher: Avahi unavailable: %s", err ? err->message : "");
          g_clear_object (&self->client);
          return;
        }
      self->owns_client = TRUE;
    }

  const gchar *svc_name = (name && *name) ? name : "Gnomecast";
  AvahiIfIndex ifindex = AVAHI_IF_UNSPEC;
  if (iface && *iface)
    {
      unsigned int idx = if_nametoindex (iface);
      if (idx > 0)
        ifindex = (AvahiIfIndex) idx;
    }

  g_autoptr(GError) error = NULL;
  self->group = ga_entry_group_new ();
  if (!ga_entry_group_attach (self->group, self->client, &error))
    {
      g_debug ("NdAvahiPublisher: attach failed: %s", error ? error->message : "");
      g_clear_object (&self->group);
      return;
    }

  /* Publish strictly over IPv4 (AVAHI_PROTO_INET) on the exact resolved LAN
   * interface so senders never receive unreachable VPN, loopback, or blocked
   * IPv6 endpoints. */
  if (enable_airplay && http_port > 0)
    {
      g_autofree gchar *dev_kv = g_strdup_printf ("deviceid=%s", self->device_id);
      g_autofree gchar *pi_kv = g_strdup_printf ("pi=%s", self->uuid_hex);
      AvahiStringList *txt = avahi_string_list_new (
        dev_kv,
        "features=0x3ABBB",
        "flags=0x4",
        "gnomecast=1",
        "model=AppleTV2,1",
        pi_kv,
        "srcvers=220.68",
        "vv=2",
        NULL);
      ga_entry_group_add_service_full_strlist (
        self->group, ifindex, AVAHI_PROTO_INET, 0,
        svc_name, "_airplay._tcp", NULL, NULL, (guint16) http_port, NULL, txt);
      avahi_string_list_free (txt);

      /* Build 12-hex MAC without colons for _raop._tcp */
      g_autoptr(GString) hex_mac = g_string_new ("");
      for (const gchar *p = self->device_id; *p; p++)
        if (*p != ':')
          g_string_append_c (hex_mac, *p);
      g_autofree gchar *raop_name = g_strdup_printf ("%s@%s", hex_mac->str, svc_name);
      AvahiStringList *rtxt = avahi_string_list_new (
        "am=AppleTV2,1",
        "ch=2",
        "cn=0,1,2,3",
        "da=true",
        "et=0,3,5",
        "gnomecast=1",
        "md=0,1,2",
        "sr=44100",
        "ss=16",
        "tp=UDP",
        "vn=65537",
        "vs=220.68",
        NULL);
      ga_entry_group_add_service_full_strlist (
        self->group, ifindex, AVAHI_PROTO_INET, 0,
        raop_name, "_raop._tcp", NULL, NULL, (guint16) http_port, NULL, rtxt);
      avahi_string_list_free (rtxt);
    }

  if (enable_cast && cast_port > 0)
    {
      g_autofree gchar *id_kv = g_strdup_printf ("id=%s", self->uuid_hex);
      g_autofree gchar *cd_kv = g_strdup_printf ("cd=%.16s", self->uuid_hex);
      g_autofree gchar *fn_kv = g_strdup_printf ("fn=%s", svc_name);
      AvahiStringList *ctxt = avahi_string_list_new (
        id_kv,
        cd_kv,
        "ve=05",
        "md=Gnomecast",
        "gnomecast=1",
        "ic=/setup/icon.png",
        fn_kv,
        "ca=4101",
        "st=0",
        "nf=1",
        "rs=",
        NULL);
      ga_entry_group_add_service_full_strlist (
        self->group, ifindex, AVAHI_PROTO_INET, 0,
        svc_name, "_googlecast._tcp", NULL, NULL, (guint16) cast_port, NULL, ctxt);
      avahi_string_list_free (ctxt);
    }

  guint disp_port = mice_port > 0 ? mice_port : miracast_port;
  if (enable_miracast && disp_port > 0)
    {
      g_autofree gchar *name_kv = g_strdup_printf ("name=%s", svc_name);
      g_autofree gchar *port_kv = g_strdup_printf ("port=%u", disp_port);
      AvahiStringList *mtxt = avahi_string_list_new ("auth=0", "gnomecast=1", name_kv, port_kv, NULL);
      ga_entry_group_add_service_full_strlist (
        self->group, ifindex, AVAHI_PROTO_INET, 0,
        svc_name, "_display._tcp", NULL, NULL, (guint16) disp_port, NULL, mtxt);
      avahi_string_list_free (mtxt);
    }

  if (!ga_entry_group_commit (self->group, &error))
    {
      g_debug ("NdAvahiPublisher: commit failed: %s", error ? error->message : "");
      g_clear_object (&self->group);
    }
  else
    {
      g_debug ("NdAvahiPublisher: published IPv4 services for %s on %s via avahi-daemon",
               svc_name, (iface && *iface) ? iface : "all");
    }
#endif
}

static void
nd_avahi_publisher_finalize (GObject *object)
{
  NdAvahiPublisher *self = ND_AVAHI_PUBLISHER (object);
  nd_avahi_publisher_unpublish (self);
#ifdef HAVE_AVAHI
  if (self->owns_client && self->client)
    g_object_run_dispose (G_OBJECT (self->client));
  g_clear_object (&self->client);
  g_free (self->device_id);
  g_free (self->uuid_hex);
#endif
  G_OBJECT_CLASS (nd_avahi_publisher_parent_class)->finalize (object);
}

static void
nd_avahi_publisher_class_init (NdAvahiPublisherClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_avahi_publisher_finalize;
}

static void
nd_avahi_publisher_init (NdAvahiPublisher *self)
{
#ifdef HAVE_AVAHI
  guint32 r1 = g_random_int ();
  guint32 r2 = g_random_int ();
  self->device_id = g_strdup_printf ("%02X:%02X:%02X:%02X:%02X:%02X",
                                     ((r1 >> 24) & 0xFE) | 0x02,
                                     (r1 >> 16) & 0xFF,
                                     (r1 >> 8) & 0xFF,
                                     r1 & 0xFF,
                                     (r2 >> 8) & 0xFF,
                                     r2 & 0xFF);
  g_autofree gchar *u = g_uuid_string_random ();
  g_autoptr(GString) hex = g_string_new ("");
  for (const gchar *p = u; *p; p++)
    if (*p != '-')
      g_string_append_c (hex, *p);
  self->uuid_hex = g_string_free (g_steal_pointer (&hex), FALSE);
#endif
}

#ifdef HAVE_AVAHI
NdAvahiPublisher *
nd_avahi_publisher_new (GaClient *client)
{
  NdAvahiPublisher *self = g_object_new (ND_TYPE_AVAHI_PUBLISHER, NULL);
  if (client)
    self->client = g_object_ref (client);
  return self;
}
#else
NdAvahiPublisher *
nd_avahi_publisher_new (gpointer client)
{
  return g_object_new (ND_TYPE_AVAHI_PUBLISHER, NULL);
}
#endif
