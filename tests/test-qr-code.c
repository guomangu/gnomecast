/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <glib.h>
#include "app/nd-qr-widget.h"

static void
assert_finder_pattern (const guint8 *m, gint size, gint top, gint left)
{
  for (gint r = 0; r < 7; r++)
    {
      for (gint c = 0; c < 7; c++)
        {
          gboolean expected = (r == 0 || r == 6 || c == 0 || c == 6 ||
                               (r >= 2 && r <= 4 && c >= 2 && c <= 4));
          g_assert_cmpint (m[(top + r) * size + (left + c)], ==, expected ? 1 : 0);
        }
    }
}

static void
test_qr_url (void)
{
  guint8 modules[ND_QR_MAX_SIZE * ND_QR_MAX_SIZE];
  gint size = 0;
  g_assert_true (nd_qr_encode ("http://192.168.1.42:7000/", modules, &size));
  g_assert_cmpint (size, ==, 25); /* Version 2 = 25x25 for 25-byte URL at EC M */

  /* Verify all three 7x7 finder patterns */
  assert_finder_pattern (modules, size, 0, 0);
  assert_finder_pattern (modules, size, 0, size - 7);
  assert_finder_pattern (modules, size, size - 7, 0);

  /* Verify timing patterns */
  for (gint i = 8; i < size - 8; i++)
    {
      g_assert_cmpint (modules[6 * size + i], ==, (i % 2) == 0 ? 1 : 0);
      g_assert_cmpint (modules[i * size + 6], ==, (i % 2) == 0 ? 1 : 0);
    }

  /* Verify dark module at (4*version + 9, 8) = (17, 8) */
  g_assert_cmpint (modules[17 * size + 8], ==, 1);
}

static void
test_qr_versions_and_bounds (void)
{
  guint8 modules[ND_QR_MAX_SIZE * ND_QR_MAX_SIZE];
  gint size = 0;

  /* Reject empty or NULL */
  g_assert_false (nd_qr_encode (NULL, modules, &size));
  g_assert_false (nd_qr_encode ("", modules, &size));

  /* Short text -> Version 1 (21x21) */
  g_assert_true (nd_qr_encode ("192.168.1.1", modules, &size));
  g_assert_cmpint (size, ==, 21);

  /* Long URL -> Version 7+ (with version info bits) */
  g_autofree gchar *long_url = g_strnfill (150, 'a');
  g_assert_true (nd_qr_encode (long_url, modules, &size));
  g_assert_cmpint (size, >=, 45);
  g_assert_cmpint (size, <=, ND_QR_MAX_SIZE);

  /* Oversized payload (> V10 M capacity) -> FALSE */
  g_autofree gchar *huge = g_strnfill (300, 'x');
  g_assert_false (nd_qr_encode (huge, modules, &size));
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/qr/url", test_qr_url);
  g_test_add_func ("/qr/versions-and-bounds", test_qr_versions_and_bounds);
  return g_test_run ();
}
