/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cc/cc-network.h"
#include <net/if.h>

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  guint lo = if_nametoindex ("lo");
  g_assert_cmpuint (lo, >, 0);
  g_autoptr (GInetAddress) mapped = g_inet_address_new_from_string ("::ffff:127.0.0.1");
  g_assert_true (cc_network_matches (mapped, "127.0.0.1"));
  g_assert_false (cc_network_matches (mapped, "127.0.0.2"));
  g_assert_true (cc_network_validate ("127.0.0.1", "::ffff:127.0.0.2", lo, NULL));
  g_assert_false (cc_network_validate ("127.0.0.1", "127.0.0.2", 0, NULL));
  g_assert_false (cc_network_validate ("127.0.0.1", "127.0.0.2", G_MAXUINT, NULL));
  const gchar *bad[] = { NULL, "", "localhost", "0.0.0.0", "::", "::1", "127.1",
                         "8.8.8.8", "ff02::1", "224.0.0.1", "127.0.0.1:8009" };
  for (guint i = 0; i < G_N_ELEMENTS (bad); i++)
    g_assert_null (cc_network_parse (bad[i]));
  const gchar *peers[] = { "127.255.255.255", "127.0.0.0", "10.0.0.2", "localhost" };
  for (guint i = 0; i < G_N_ELEMENTS (peers); i++)
    {
      g_autoptr (GError) error = NULL;
      g_assert_false (cc_network_validate ("127.0.0.1", peers[i], lo, &error));
      g_assert_error (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
    }
  return 0;
}
