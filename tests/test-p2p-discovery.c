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
      find.pending = ND_FIND_IDLE;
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
  find.pending = ND_FIND_IDLE;
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, FALSE), ==, ND_FIND_IDLE);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, TRUE), ==, ND_FIND_START);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, FALSE, FALSE), ==, ND_FIND_IDLE);
  find.pending = ND_FIND_IDLE;
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, FALSE, FALSE), ==, ND_FIND_STOP);
  g_assert_false (find.active);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, FALSE), ==, ND_FIND_IDLE);
  find.pending = ND_FIND_IDLE;
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, FALSE, FALSE), ==, ND_FIND_IDLE);
  g_assert_cmpint (nd_find_update (&find, DISCONNECTED, TRUE, FALSE), ==, ND_FIND_START);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/p2p/discovery/activation", test_activation);
  g_test_add_func ("/p2p/discovery/renew", test_renew);
  return g_test_run ();
}
