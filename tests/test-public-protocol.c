/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-public-protocol.h"

int
main (void)
{
  g_assert_cmpuint (nd_public_protocol (ND_SINK_PROTOCOL_META), ==, 0);
  g_assert_cmpuint (nd_public_protocol (ND_SINK_PROTOCOL_DUMMY_CC), ==, 0);
  g_assert_cmpuint (nd_public_protocol (ND_SINK_PROTOCOL_DUMMY_WFD_P2P), ==, 0);
  g_assert_cmpuint (nd_public_protocol (ND_SINK_PROTOCOL_WFD_P2P), ==, 1);
  g_assert_cmpuint (nd_public_protocol (ND_SINK_PROTOCOL_WFD_MICE), ==, 2);
  g_assert_cmpuint (nd_public_protocol (ND_SINK_PROTOCOL_CC), ==, 3);
  g_assert_cmpuint (nd_public_protocol ((NdSinkProtocol) 77), ==, 0);
  return 0;
}
