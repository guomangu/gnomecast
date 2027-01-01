#pragma once

#include <gio/gio.h>
#include <glib-object.h>
#include <gst/gst.h>

G_BEGIN_DECLS

#define ND_TYPE_PULSEAUDIO (nd_pulseaudio_get_type ())

G_DECLARE_FINAL_TYPE (NdPulseaudio, nd_pulseaudio, ND, PULSEAUDIO, GObject)

typedef struct
{
  gchar   *id;          /* "sink:<name>" or "source:<name>" */
  gchar   *description; /* Human-readable device name */
  gboolean is_monitor;  /* TRUE for output sink monitor, FALSE for input/mic */
  gboolean is_bluetooth;
} NdAudioDevice;

void nd_audio_device_free (NdAudioDevice *dev);

/* Asynchronously enumerates available PipeWire/PulseAudio outputs (monitors)
 * and inputs (microphones, Bluetooth devices, etc.). Returns a GPtrArray of
 * NdAudioDevice*. */
void       nd_pulseaudio_list_devices_async  (GCancellable       *cancellable,
                                              GAsyncReadyCallback callback,
                                              gpointer            user_data);
GPtrArray *nd_pulseaudio_list_devices_finish (GAsyncResult       *result,
                                              GError            **error);

NdPulseaudio *nd_pulseaudio_new (gchar * name, gchar * uuid);
NdPulseaudio *nd_pulseaudio_new_with_device (const gchar *name,
                                             const gchar *uuid,
                                             const gchar *audio_device);

GstElement           *nd_pulseaudio_get_source (NdPulseaudio *self);

void  nd_pulseaudio_unload (NdPulseaudio *self);

G_END_DECLS
