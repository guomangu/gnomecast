/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <glib.h>
#include <net/if.h>
#include <string.h>

static inline char *
nd_p2p_pattern (const char *device)
{
  const char prefix[] = "p2p-dev-";
  if (!device || !g_str_has_prefix (device, prefix) || strlen (device) >= IF_NAMESIZE)
    return NULL;

  const char *card = device + sizeof (prefix) - 1;
  if (!g_ascii_isalnum (*card) || !g_ascii_isalnum (card[strlen (card) - 1]) ||
      g_str_equal (card, "dev") || g_str_has_prefix (card, "dev-"))
    return NULL;
  for (const char *p = card; *p; p++)
    if (!g_ascii_isalnum (*p) && *p != '_' && *p != '-')
      return NULL;
  return g_strdup_printf ("p2p-%s-*", card);
}

/* Only a new group on this radio is eligible. A validated NM assignment
 * can disambiguate simultaneous groups, but not reuse a preexisting one. */
static inline char *
nd_p2p_group (const char *device, const char *ip_iface, GHashTable *before, GHashTable *now)
{
  g_autofree char *prefix = nd_p2p_pattern (device);
  if (!prefix || !before || !now)
    return NULL;
  gsize len = strlen (prefix) - 1;
  prefix[len] = '\0';

  GHashTableIter iter;
  gpointer key;
  const char *match = NULL;
  gboolean ambiguous = FALSE;
  g_hash_table_iter_init (&iter, now);
  while (g_hash_table_iter_next (&iter, &key, NULL))
    {
      const char *name = key;
      if (!g_str_has_prefix (name, prefix) || strlen (name) >= IF_NAMESIZE ||
          g_hash_table_contains (before, name))
        continue;
      const char *suffix = name + len;
      if (!*suffix || suffix[strspn (suffix, "0123456789")])
        continue;
      if (g_strcmp0 (ip_iface, name) == 0)
        return g_strdup (name);
      if (match)
        ambiguous = TRUE;
      match = name;
    }
  if (ip_iface && *ip_iface && !g_str_equal (ip_iface, device))
    return NULL;
  return ambiguous ? NULL : g_strdup (match);
}
