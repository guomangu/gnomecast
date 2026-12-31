/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-wfd-p2p-provider.h"

#define DISCONNECTED NM_DEVICE_STATE_DISCONNECTED

static void
test_activation (void)
{
  const NMDeviceState states[] = {
    NM_DEVICE_STATE_UNKNOWN, NM_DEVICE_STATE_UNMANAGED, NM_DEVICE_STATE_UNAVAILABLE,
    NM_DEVICE_STATE_PREPARE, NM_DEVICE_STATE_CONFIG, NM_DEVICE_STATE_NEED_AUTH,
    NM_DEVICE_STATE_IP_CONFIG, NM_DEVICE_STATE_IP_CHECK, NM_DEVICE_STATE_SECONDARIES,
    NM_DEVICE_STATE_ACTIVATED, NM_DEVICE_STATE_DEACTIVATING, NM_DEVICE_STATE_FAILED
  };
  for (guint i = 0; i < G_N_ELEMENTS (states); i++)
    {
      NdFindState find = { 0 };
      g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, FALSE), ==, ND_FIND_START);
      g_assert_cmpint (nd_find_update (&find, states[i], TRUE, TRUE), ==, ND_FIND_IDLE);
      g_assert_false (find.active);
      /* Delayed StartFind reply followed by activation and UI notifications. */
      nd_find_complete (&find, TRUE);
      g_assert_cmpint (nd_find_update (&find, states[i], TRUE, FALSE), ==, ND_FIND_IDLE);
      g_assert_cmpint (nd_find_update (&find, states[i], FALSE, FALSE), ==, ND_FIND_IDLE);
      g_assert_cmpint (nd_find_update (&find, DISCONNECTED, FALSE, FALSE), ==, ND_FIND_IDLE);
      g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, FALSE), ==, ND_FIND_START);
    }
}

static void
test_renew (void)
{
  NdFindState find = { 0 };
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, FALSE, TRUE), ==, ND_FIND_IDLE);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, FALSE), ==, ND_FIND_START);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, TRUE), ==, ND_FIND_IDLE);
  nd_find_complete (&find, TRUE);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, FALSE), ==, ND_FIND_IDLE);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, TRUE), ==, ND_FIND_START);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, FALSE, FALSE), ==, ND_FIND_IDLE);
  nd_find_complete (&find, TRUE);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, FALSE, FALSE), ==, ND_FIND_STOP);
  g_assert_false (find.active);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, FALSE), ==, ND_FIND_IDLE);
  nd_find_complete (&find, TRUE);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, FALSE, FALSE), ==, ND_FIND_IDLE);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, FALSE), ==, ND_FIND_START);
}

static void
test_failed_start (void)
{
  NdFindState find = { 0 };
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, FALSE), ==, ND_FIND_START);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, FALSE, FALSE), ==, ND_FIND_IDLE);
  nd_find_complete (&find, FALSE);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, FALSE, FALSE), ==, ND_FIND_IDLE);
  g_assert_false (find.active);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, FALSE), ==, ND_FIND_START);
  nd_find_complete (&find, FALSE);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, FALSE), ==, ND_FIND_IDLE);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, TRUE), ==, ND_FIND_START);
}

static void
test_suspended_peer (void)
{
  static const guint8 info[] = { 0, 0, 6, 0, 0x11, 0x1c, 0x44, 0, 0x32 };
  g_autoptr(GBytes) fire = g_bytes_new_static (info + 3, 6);
  g_autoptr(GBytes) wrapped = g_bytes_new_static (info, sizeof info);
  g_autoptr(GBytes) empty = g_bytes_new_static ("", 0);

  g_assert_cmpint (nd_peer_update (TRUE, FALSE, TRUE, empty), ==, ND_PEER_KEEP);
  g_assert_cmpint (nd_peer_update (TRUE, FALSE, TRUE, fire), ==, ND_PEER_ADD);
  g_assert_cmpint (nd_peer_update (FALSE, TRUE, FALSE, NULL), ==, ND_PEER_KEEP);
  g_assert_cmpint (nd_peer_update (FALSE, FALSE, TRUE, wrapped), ==, ND_PEER_KEEP);
  g_assert_cmpint (nd_peer_update (TRUE, TRUE, TRUE, fire), ==, ND_PEER_KEEP);
  /* Old identity disappears and an independently advertised peer replaces it. */
  g_assert_cmpint (nd_peer_update (TRUE, TRUE, FALSE, fire), ==, ND_PEER_REMOVE);
  g_assert_cmpint (nd_peer_update (TRUE, FALSE, FALSE, fire), ==, ND_PEER_KEEP);
  g_assert_cmpint (nd_peer_update (TRUE, FALSE, TRUE, wrapped), ==, ND_PEER_ADD);
  g_assert_cmpint (nd_peer_update (TRUE, TRUE, TRUE, empty), ==, ND_PEER_REMOVE);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/p2p/discovery/activation", test_activation);
  g_test_add_func ("/p2p/discovery/renew", test_renew);
  g_test_add_func ("/p2p/discovery/failed-start", test_failed_start);
  g_test_add_func ("/p2p/discovery/suspended-peer", test_suspended_peer);
  return g_test_run ();
}
