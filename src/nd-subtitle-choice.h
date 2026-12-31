/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <gio/gio.h>
#include <string.h>

/* A non-empty choice is created only on explicit burn-in consent. */
typedef struct
{
  guint track;
  GFile *external;
  gint offset_ms;
} NdSubtitleChoice;

static inline gboolean
nd_subtitle_choice_valid (const NdSubtitleChoice *choice)
{
  if (choice->track > 64 || choice->offset_ms < -600000 || choice->offset_ms > 600000)
    return FALSE;
  if (!choice->external)
    return choice->track || !choice->offset_ms;
  if (choice->track || !g_file_is_native (choice->external))
    return FALSE;
  const gchar *path = g_file_peek_path (choice->external);
  if (!path || !g_path_is_absolute (path) || !g_utf8_validate (path, -1, NULL))
    return FALSE;
  const gchar *ext = strrchr (path, '.');
  return ext && (!g_ascii_strcasecmp (ext, ".srt") || !g_ascii_strcasecmp (ext, ".vtt") ||
                 !g_ascii_strcasecmp (ext, ".ass") || !g_ascii_strcasecmp (ext, ".ssa"));
}
