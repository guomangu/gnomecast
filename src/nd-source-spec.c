/* SPDX-License-Identifier: GPL-3.0-or-later */

#include "nd-source-spec.h"

struct _NdSourceSpec
{
  GObject parent_instance;
  NdSourceKind kind;
  GFile *file;
  guint audio_track;
};

G_DEFINE_TYPE (NdSourceSpec, nd_source_spec, G_TYPE_OBJECT)

static void
nd_source_spec_dispose (GObject *object)
{
  NdSourceSpec *self = ND_SOURCE_SPEC (object);

  g_clear_object (&self->file);
  G_OBJECT_CLASS (nd_source_spec_parent_class)->dispose (object);
}

static void
nd_source_spec_class_init (NdSourceSpecClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = nd_source_spec_dispose;
}

static void
nd_source_spec_init (NdSourceSpec *self)
{
  self->kind = ND_SOURCE_DESKTOP;
}

NdSourceSpec *
nd_source_spec_new_desktop (void)
{
  return g_object_new (ND_TYPE_SOURCE_SPEC, NULL);
}

NdSourceSpec *
nd_source_spec_new_pattern (void)
{
  NdSourceSpec *self = g_object_new (ND_TYPE_SOURCE_SPEC, NULL);

  self->kind = ND_SOURCE_PATTERN;
  return self;
}

NdSourceSpec *
nd_source_spec_new_file (GFile *file)
{
  return nd_source_spec_new_file_audio (file, 0);
}

guint
nd_source_spec_get_audio_track (NdSourceSpec *self)
{
  return self->audio_track;
}

NdSourceSpec *
nd_source_spec_new_file_audio (GFile *file, guint track)
{
  NdSourceSpec *self;
  g_return_val_if_fail (track <= 64, NULL);

  g_return_val_if_fail (G_IS_FILE (file), NULL);

  self = g_object_new (ND_TYPE_SOURCE_SPEC, NULL);
  self->kind = ND_SOURCE_FILE;
  self->file = g_object_ref (file);
  self->audio_track = track;
  return self;
}

NdSourceKind
nd_source_spec_get_kind (NdSourceSpec *self)
{
  g_return_val_if_fail (ND_IS_SOURCE_SPEC (self), ND_SOURCE_DESKTOP);

  return self->kind;
}

GFile *
nd_source_spec_get_file (NdSourceSpec *self)
{
  g_return_val_if_fail (ND_IS_SOURCE_SPEC (self), NULL);

  return self->file;
}
