/* SPDX-License-Identifier: GPL-3.0-or-later */

#pragma once

#include "nd-subtitle-choice.h"

G_BEGIN_DECLS

typedef enum
{
  ND_SOURCE_DESKTOP,
  ND_SOURCE_PATTERN,
  ND_SOURCE_FILE,
} NdSourceKind;

#define ND_TYPE_SOURCE_SPEC (nd_source_spec_get_type ())
G_DECLARE_FINAL_TYPE (NdSourceSpec, nd_source_spec, ND, SOURCE_SPEC, GObject)

NdSourceSpec *nd_source_spec_new_desktop (void);
NdSourceSpec *nd_source_spec_new_pattern (void);
NdSourceSpec *nd_source_spec_new_file (GFile *file);
/* Zero selects the default audio track. Other values are one-based. */
NdSourceSpec *nd_source_spec_new_file_audio (GFile *file, guint track);
NdSourceSpec *nd_source_spec_new_file_full (GFile *file, guint audio, const NdSubtitleChoice *choice);
const NdSubtitleChoice *nd_source_spec_get_subtitle (NdSourceSpec *self);
guint nd_source_spec_get_audio_track (NdSourceSpec *self);
NdSourceKind  nd_source_spec_get_kind (NdSourceSpec *self);

/* Borrowed, NULL for non-file sources. */
GFile *nd_source_spec_get_file (NdSourceSpec *self);

G_END_DECLS
