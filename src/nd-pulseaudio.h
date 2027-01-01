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
  gboolean is_default;  /* TRUE if this sink is the current system default output */
} NdAudioDevice;

void nd_audio_device_free (NdAudioDevice *dev);

/* Multi-output local audio router (PipeWire/PulseAudio).
 * Safely routes audio to 0, 1, or multiple local sinks (via module-combine-sink)
 * and restores the original default sink, mute state, and sink-inputs on stop. */
typedef struct _NdAudioRouter NdAudioRouter;

NdAudioRouter *nd_audio_router_new     (void);
void           nd_audio_router_free    (NdAudioRouter      *router);
gchar         *nd_audio_router_apply   (NdAudioRouter      *router,
                                        const gchar *const *local_sinks,
                                        gboolean            mute_local_if_empty);
void           nd_audio_router_restore (NdAudioRouter      *router);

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
