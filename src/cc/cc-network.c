/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cc-network.h"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <netinet/in.h>
#include <netpacket/packet.h>
#include <string.h>

static GInetAddress *
normalize (GInetAddress *address)
{
  if (!address)
    return NULL;
  if (g_inet_address_get_family (address) == G_SOCKET_FAMILY_IPV6)
    {
      const guint8 *bytes = g_inet_address_to_bytes (address);
      static const guint8 mapped[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255 };

      /* The current Cast receiver URL builder only supports IPv4. */
      if (memcmp (bytes, mapped, sizeof mapped))
        return NULL;
      return g_inet_address_new_from_bytes (bytes + 12, G_SOCKET_FAMILY_IPV4);
    }
  return g_object_ref (address);
}

GInetAddress *
cc_network_parse (const gchar *address)
{
  if (!address || !*address)
    return NULL;
  guint8 bytes[16];
  gboolean v6 = strchr (address, ':') != NULL;
  if (inet_pton (v6 ? AF_INET6 : AF_INET, address, bytes) != 1)
    return NULL;
  g_autoptr (GInetAddress) raw = g_inet_address_new_from_bytes (bytes,
    v6 ? G_SOCKET_FAMILY_IPV6 : G_SOCKET_FAMILY_IPV4);
  g_autoptr (GInetAddress) ip = normalize (raw);
  if (!ip)
    return NULL;
  const guint8 *b = g_inet_address_to_bytes (ip);
  if (!(b[0] == 10 || b[0] == 127 ||
        (b[0] == 172 && b[1] >= 16 && b[1] <= 31) ||
        (b[0] == 192 && b[1] == 168) || (b[0] == 169 && b[1] == 254)))
    return NULL;
  return g_steal_pointer (&ip);
}

gboolean
cc_network_matches (GInetAddress *address, const gchar *expected)
{
  g_autoptr (GInetAddress) actual = normalize (address);
  g_autoptr (GInetAddress) target = cc_network_parse (expected);
  return actual && target && g_inet_address_equal (actual, target);
}

static gboolean
eligible_link (struct ifaddrs *list, const gchar *name, gboolean loopback)
{
  for (struct ifaddrs *it = list; it; it = it->ifa_next)
    if (it->ifa_addr && it->ifa_addr->sa_family == AF_PACKET &&
        g_str_equal (it->ifa_name, name))
      {
        struct sockaddr_ll *link = (struct sockaddr_ll *) it->ifa_addr;
        if (loopback)
          return link->sll_hatype == ARPHRD_LOOPBACK && g_str_equal (name, "lo");
        /* Linux TAP also reports Ethernet, but exposes tun_flags. */
        g_autofree gchar *tun = g_build_filename ("/sys/class/net", name, "tun_flags", NULL);
        return link->sll_hatype == ARPHRD_ETHER && !(it->ifa_flags & IFF_POINTOPOINT) &&
               !g_file_test (tun, G_FILE_TEST_EXISTS);
      }
  return FALSE;
}

gboolean
cc_network_validate (const gchar *local, const gchar *peer, guint interface_index, GError **error)
{
  g_autoptr (GInetAddress) src = cc_network_parse (local);
  g_autoptr (GInetAddress) dst = cc_network_parse (peer);
  struct ifaddrs *list = NULL;
  guint matches = 0;

  if (!interface_index || !src || !dst ||
      g_inet_address_get_is_loopback (src) != g_inet_address_get_is_loopback (dst) ||
      getifaddrs (&list) != 0)
    goto rejected;

  guint32 remote;
  memcpy (&remote, g_inet_address_to_bytes (dst), sizeof remote);
  for (struct ifaddrs *it = list; it; it = it->ifa_next)
    {
      if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET || !it->ifa_netmask ||
          !(it->ifa_flags & IFF_UP) ||
          if_nametoindex (it->ifa_name) != interface_index)
        continue;
      guint32 address = ((struct sockaddr_in *) it->ifa_addr)->sin_addr.s_addr;
      guint32 mask = ((struct sockaddr_in *) it->ifa_netmask)->sin_addr.s_addr;
      if (!mask || memcmp (&address, g_inet_address_to_bytes (src), sizeof address) ||
          (address & mask) != (remote & mask) ||
          (remote & ~mask) == 0 || (remote & ~mask) == ~mask)
        continue;
      if (eligible_link (list, it->ifa_name, g_inet_address_get_is_loopback (src)))
        matches++;
    }
  freeifaddrs (list);
  if (matches == 1)
    return TRUE;

rejected:
  g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
                       "Cast requires an unambiguous local network route");
  return FALSE;
}
