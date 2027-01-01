#include "nd-pulseaudio.h"
#include <pulse/glib-mainloop.h>
#include <pulse/pulseaudio.h>

G_DEFINE_AUTOPTR_CLEANUP_FUNC (pa_proplist, pa_proplist_free)

#define ND_PA_SINK "gnome_network_displays"

struct _NdPulseaudio
{
  GObject               parent_instance;

  GTask                *init_task;

  pa_threaded_mainloop *mainloop;
  pa_mainloop_api      *mainloop_api;
  pa_context           *context;
  guint                 null_module_idx;
  gchar                *monitor_device;
  gchar                *audio_device;
  gchar                *name;
  gchar                *uuid;

  pa_operation         *operation;
};

void
nd_audio_device_free (NdAudioDevice *dev)
{
  if (!dev)
    return;
  g_free (dev->id);
  g_free (dev->description);
  g_free (dev);
}

static void      nd_pulseaudio_async_initable_iface_init (GAsyncInitableIface *iface);
static void      nd_pulseaudio_async_initable_init_async (GAsyncInitable     *initable,
                                                          int                 io_priority,
                                                          GCancellable       *cancellable,
                                                          GAsyncReadyCallback callback,
                                                          gpointer            user_data);
static gboolean nd_pulseaudio_async_initable_init_finish (GAsyncInitable *initable,
                                                          GAsyncResult   *res,
                                                          GError        **error);

enum {
  PROP_NAME = 1,
  PROP_UUID,
  PROP_LAST,
};

G_DEFINE_TYPE_EXTENDED (NdPulseaudio, nd_pulseaudio, G_TYPE_OBJECT, 0,
                        G_IMPLEMENT_INTERFACE (G_TYPE_ASYNC_INITABLE,
                                               nd_pulseaudio_async_initable_iface_init);
                       )

static GParamSpec * props[PROP_LAST] = { NULL, };

static void
nd_pulseaudio_get_property (GObject    *object,
                            guint       prop_id,
                            GValue     *value,
                            GParamSpec *pspec)
{
  NdPulseaudio *self = ND_PULSEAUDIO (object);

  switch (prop_id)
    {
    case PROP_NAME:
      g_value_set_string (value, self->name);
      break;

    case PROP_UUID:
      g_value_set_string (value, self->uuid);
      break;

    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}

static void
nd_pulseaudio_set_property (GObject      *object,
                            guint         prop_id,
                            const GValue *value,
                            GParamSpec   *pspec)
{
  NdPulseaudio *self = ND_PULSEAUDIO (object);

  switch (prop_id)
    {
    case PROP_NAME:
      self->name = g_value_dup_string (value);
      break;

    case PROP_UUID:
      self->uuid = g_value_dup_string (value);
      break;

    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
    }
}

static void
nd_pulseaudio_async_initable_iface_init (GAsyncInitableIface *iface)
{
  iface->init_async = nd_pulseaudio_async_initable_init_async;
  iface->init_finish = nd_pulseaudio_async_initable_init_finish;
}

static gboolean
return_idle_cb (gpointer user_data)
{
  GTask *task = user_data;
  GError *error = g_object_steal_data (G_OBJECT (task), "result");

  if (error)
    g_task_return_error (task, error);
  else
    g_task_return_boolean (task, TRUE);

  g_object_unref (task);

  return G_SOURCE_REMOVE;
}

/* Helper function to return an error from idle */
static void
return_idle_error (GTask *task, GError *error)
{
  g_assert (error);
  g_object_set_data_full (G_OBJECT (task), "result", error, (GDestroyNotify) g_error_free);
  g_idle_add (return_idle_cb, task);
}

static void
return_idle_success (GTask *task)
{
  g_idle_add (return_idle_cb, task);
}

static void
on_pa_null_module_loaded (pa_context *c,
                          uint32_t    idx,
                          void       *userdata)
{
  NdPulseaudio *self = ND_PULSEAUDIO (userdata);

  if (idx == PA_INVALID_INDEX)
    {
      g_debug ("NdPulseaudio: Module load failed!");
      return_idle_error (g_steal_pointer (&self->init_task),
                         g_error_new (G_IO_ERROR,
                                      G_IO_ERROR_FAILED,
                                      "Failed to load NULL module for screencast PA sink"));
      return;
    }

  g_debug ("NdPulseaudio: Module loaded, we are ready to grab audio! ");
  self->null_module_idx = idx;
  return_idle_success (g_steal_pointer (&self->init_task));
}

static void
on_pa_nd_sink_got_info (pa_context         *c,
                        const pa_sink_info *i,
                        int                 eol,
                        void               *userdata)
{
  NdPulseaudio *self = ND_PULSEAUDIO (userdata);

  /* eol is negative for error, and 1 for end of list (with NULL sink info then) */

  /* We are only ever called once, as we cancel the operation
   * if we get what we want. */
  if (eol < 0 && pa_context_errno (self->context) != PA_ERR_NOENTITY)
    {
      g_debug ("NdPulseaudio: Error querying sink info");
      return_idle_error (g_steal_pointer (&self->init_task),
                         g_error_new (G_IO_ERROR,
                                      G_IO_ERROR_FAILED,
                                      "Error querying sink from PA: %s",
                                      pa_strerror (pa_context_errno (self->context))));
      return;
    }

  if (eol == 0)
    {
      /* This is the case that we could query the sink, so it seems
       * like it exists already. Just double check things, and
       * return successful initialization.
       */

      /* Cancel the operation as we would be called a second time for
       * the list end which would cause an immediate successful return. */
      pa_operation_cancel (self->operation);
      g_clear_pointer (&self->operation, pa_operation_unref);

      /* Existing sinks belong to their creator, even when the name matches. */
      g_debug ("NdPulseaudio: Reusing existing sink");
      return_idle_success (g_steal_pointer (&self->init_task));
      return;
    }

  g_debug ("NdPulseaudio: Creating sink for: %s", self->name);
  /* We have reached the list end without being cancelled first.
   * This means no screencast sink exist, and we need to create it. */
  g_autofree gchar *module_args = g_strdup_printf ("sink_name=" ND_PA_SINK "_%.8s"
                                                   " "
                                                   "rate=48000 "
                                                   "sink_properties=device.class=\"sound\" "
                                                   "device.icon_name=\"network-wireless\" "
                                                   "device.description=\"%s\"",
                                                   self->uuid,
                                                   self->name);
  g_clear_pointer (&self->operation, pa_operation_unref);
  self->operation = pa_context_load_module (self->context,
                                            "module-null-sink",
                                            module_args,
                                            on_pa_null_module_loaded,
                                            self);
  if (!self->operation)
    on_pa_null_module_loaded (c, PA_INVALID_INDEX, self);
}

static void
nd_pulseaudio_unload_module_cb (pa_context *c, int success, void *userdata)
{
  if (success)
    g_info ("NdPulseaudio: Module unloaded");
  else
    g_warning ("NdPulseaudio: Error unloading module");
}

void
nd_pulseaudio_unload (NdPulseaudio *self)
{
  pa_operation *operation;
  gint64 deadline;

  if (!self->mainloop || !self->context)
    return;

  pa_threaded_mainloop_lock (self->mainloop);
  if (self->null_module_idx == PA_INVALID_INDEX ||
      pa_context_get_state (self->context) != PA_CONTEXT_READY)
    goto out;

  operation = pa_context_unload_module (self->context,
                                        self->null_module_idx,
                                        nd_pulseaudio_unload_module_cb,
                                        NULL);
  if (!operation)
    {
      g_warning ("NdPulseaudio: Could not request module unload");
      goto out;
    }

  /* A timed-out request may still reach the server. Never retry its index. */
  self->null_module_idx = PA_INVALID_INDEX;
  deadline = g_get_monotonic_time () + 250 * G_TIME_SPAN_MILLISECOND;
  while (pa_operation_get_state (operation) == PA_OPERATION_RUNNING)
    {
      if (pa_context_get_state (self->context) != PA_CONTEXT_READY ||
          g_get_monotonic_time () >= deadline)
        {
          pa_operation_cancel (operation);
          g_warning ("NdPulseaudio: Module unload not confirmed");
          break;
        }

      /* The threaded PA wait has no deadline. Let the PA thread dispatch
       * replies while keeping teardown bounded even if the server stalls. */
      pa_threaded_mainloop_unlock (self->mainloop);
      g_usleep (2 * G_TIME_SPAN_MILLISECOND);
      pa_threaded_mainloop_lock (self->mainloop);
    }
  pa_operation_unref (operation);

out:
  pa_threaded_mainloop_unlock (self->mainloop);
}

static void
on_pa_server_info (pa_context           *c,
                   const pa_server_info *info,
                   void                 *userdata)
{
  NdPulseaudio *self = ND_PULSEAUDIO (userdata);

  if (info && info->default_sink_name && *info->default_sink_name)
    {
      g_free (self->monitor_device);
      /* Use @DEFAULT_MONITOR@ so PipeWire-Pulse dynamically tracks the active
       * system output even if the user switches speakers/headphones. */
      self->monitor_device = g_strdup ("@DEFAULT_MONITOR@");
      g_debug ("NdPulseaudio: Capturing default system monitor (@DEFAULT_MONITOR@, current sink: %s)",
               info->default_sink_name);
      g_clear_pointer (&self->operation, pa_operation_unref);
      return_idle_success (g_steal_pointer (&self->init_task));
      return;
    }

  /* Fallback when no default audio output sink is present: create a private null sink. */
  g_debug ("NdPulseaudio: No default sink, querying/creating null sink");
  g_autofree gchar *sink_name = g_strdup_printf (ND_PA_SINK "_%.8s", self->uuid);
  g_clear_pointer (&self->operation, pa_operation_unref);
  self->operation = pa_context_get_sink_info_by_name (self->context,
                                                      sink_name,
                                                      on_pa_nd_sink_got_info,
                                                      self);
  if (!self->operation)
    {
      return_idle_error (g_steal_pointer (&self->init_task),
                         g_error_new_literal (G_IO_ERROR, G_IO_ERROR_FAILED,
                                              "Could not request PA sink information"));
    }
}

static void
nd_pulseaudio_state_cb (pa_context *context,
                        void       *user_data)
{
  NdPulseaudio *self = ND_PULSEAUDIO (user_data);

  switch (pa_context_get_state (context))
    {
    case PA_CONTEXT_UNCONNECTED:
    case PA_CONTEXT_CONNECTING:
    case PA_CONTEXT_AUTHORIZING:
    case PA_CONTEXT_SETTING_NAME:
      break;

    case PA_CONTEXT_READY:
      {
        if (!self->init_task)
          return;

        g_debug ("NdPulseaudio: Querying server info for default sink monitor");
        self->operation = pa_context_get_server_info (self->context,
                                                      on_pa_server_info,
                                                      self);
        if (!self->operation)
          {
            return_idle_error (g_steal_pointer (&self->init_task),
                               g_error_new_literal (G_IO_ERROR, G_IO_ERROR_FAILED,
                                                    "Could not request PA server information"));
          }
        break;
      }

    case PA_CONTEXT_FAILED:
    case PA_CONTEXT_TERMINATED:
      if (!self->init_task)
        return;

      g_debug ("NdPulseaudio: PA context went into failed state during init");
      return_idle_error (g_steal_pointer (&self->init_task),
                         g_error_new (G_IO_ERROR,
                                      G_IO_ERROR_FAILED,
                                      "PA failed"));
      break;

    default:
      /* FIXME: */
      break;
    }
}

static void
nd_pulseaudio_async_initable_init_async (GAsyncInitable     *initable,
                                         int                 io_priority,
                                         GCancellable       *cancellable,
                                         GAsyncReadyCallback callback,
                                         gpointer            user_data)
{
  NdPulseaudio *self = ND_PULSEAUDIO (initable);

  g_autoptr(pa_proplist) proplist = NULL;
  gint res;

  self->mainloop = pa_threaded_mainloop_new ();
  if (!self->mainloop || pa_threaded_mainloop_start (self->mainloop) < 0)
    {
      g_clear_pointer (&self->mainloop, pa_threaded_mainloop_free);
      g_task_report_new_error (initable, callback, user_data,
                               nd_pulseaudio_async_initable_init_async,
                               G_IO_ERROR, G_IO_ERROR_FAILED, "Cannot start PA loop");
      return;
    }
  pa_threaded_mainloop_lock (self->mainloop);
  self->mainloop_api = pa_threaded_mainloop_get_api (self->mainloop);

  proplist = pa_proplist_new ();
  g_autofree gchar *app_name = g_strdup_printf ("GNOME Network Displays PulseAudio Client for %s", self->name);
  g_autofree gchar *app_id = g_strdup_printf ("org.gnome.NetworkDisplays.PulseAudio_%.8s", self->uuid);
  pa_proplist_sets (proplist, PA_PROP_APPLICATION_NAME, app_name);
  pa_proplist_sets (proplist, PA_PROP_APPLICATION_ID, app_id);
  /* pa_proplist_sets (proplist, PA_PROP_APPLICATION_ICON_NAME, ); */

  self->context = pa_context_new_with_proplist (self->mainloop_api, NULL, proplist);

  if (!self->context)
    {
      pa_threaded_mainloop_unlock (self->mainloop);
      g_task_report_new_error (initable, callback, user_data,
                               nd_pulseaudio_async_initable_init_async,
                               G_IO_ERROR, G_IO_ERROR_FAILED, "Cannot create PA context");
      return;
    }

  /* Create our task; we currently don't handle cancellation internally */
  self->init_task = g_task_new (initable, cancellable, callback, user_data);

  pa_context_set_state_callback (self->context,
                                 nd_pulseaudio_state_cb,
                                 self);

  res = pa_context_connect (self->context, NULL, (pa_context_flags_t) PA_CONTEXT_NOFLAGS, NULL);
  if (res < 0)
    {
      g_debug ("NdPulseaudio: Error querying sink info");
      if (self->init_task)
        {
          g_task_return_new_error (self->init_task,
                                   G_IO_ERROR,
                                   G_IO_ERROR_FAILED,
                                   "Error connecting to PA: %s",
                                   pa_strerror (pa_context_errno (self->context)));
        }
      g_clear_object (&self->init_task);
    }
  pa_threaded_mainloop_unlock (self->mainloop);
}

static gboolean
nd_pulseaudio_async_initable_init_finish (GAsyncInitable *initable,
                                          GAsyncResult   *res,
                                          GError        **error)
{
  return g_task_propagate_boolean (G_TASK (res), error);
}


NdPulseaudio *
nd_pulseaudio_new (gchar *name, gchar *uuid)
{
  return g_object_new (ND_TYPE_PULSEAUDIO,
                       "name", name,
                       "uuid", uuid,
                       NULL);
}

NdPulseaudio *
nd_pulseaudio_new_with_device (const gchar *name,
                               const gchar *uuid,
                               const gchar *audio_device)
{
  NdPulseaudio *self = g_object_new (ND_TYPE_PULSEAUDIO,
                                     "name", name,
                                     "uuid", uuid,
                                     NULL);
  if (audio_device && *audio_device)
    self->audio_device = g_strdup (audio_device);
  return self;
}

static void
nd_pulseaudio_finalize (GObject *object)
{
  NdPulseaudio *self = (NdPulseaudio *) object;

  nd_pulseaudio_unload (self);
  if (self->mainloop)
    pa_threaded_mainloop_stop (self->mainloop);

  if (self->init_task)
    {
      g_task_return_new_error (self->init_task,
                               G_IO_ERROR,
                               G_IO_ERROR_CANCELLED,
                               "Object finalized, async init was cancelled.");
      g_clear_object (&self->init_task);
    }

  if (self->operation)
    pa_operation_cancel (self->operation);
  g_clear_pointer (&self->operation, pa_operation_unref);
  if (self->context)
    {
      pa_context_set_state_callback (self->context, NULL, NULL);
      pa_context_disconnect (self->context);
    }
  g_clear_pointer (&self->context, pa_context_unref);
  self->mainloop_api = NULL;
  g_clear_pointer (&self->mainloop, pa_threaded_mainloop_free);
  g_clear_pointer (&self->monitor_device, g_free);
  g_clear_pointer (&self->audio_device, g_free);
  g_clear_pointer (&self->name, g_free);
  g_clear_pointer (&self->uuid, g_free);

  G_OBJECT_CLASS (nd_pulseaudio_parent_class)->finalize (object);
}

static void
nd_pulseaudio_class_init (NdPulseaudioClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  object_class->finalize = nd_pulseaudio_finalize;
  object_class->set_property = nd_pulseaudio_set_property;
  object_class->get_property = nd_pulseaudio_get_property;

  props[PROP_NAME] =
    g_param_spec_string ("name", "Sink Name",
                         "The sink name.",
                         NULL,
                         G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);

  props[PROP_UUID] =
    g_param_spec_string ("uuid", "Sink UUID",
                         "The sink UUID.",
                         NULL,
                         G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);

  g_object_class_install_properties (object_class, PROP_LAST, props);
}

static void
nd_pulseaudio_init (NdPulseaudio *self)
{
  self->null_module_idx = PA_INVALID_INDEX;
}

GstElement *
nd_pulseaudio_get_source (NdPulseaudio *self)
{
  g_autoptr(GstElement) src = NULL;

  g_debug ("NdPulseaudio: Get source");

  g_autofree gchar *server = NULL;

  if (!self->mainloop || !self->context)
    return NULL;
  pa_threaded_mainloop_lock (self->mainloop);
  if (self->init_task || pa_context_get_state (self->context) != PA_CONTEXT_READY)
    {
      pa_threaded_mainloop_unlock (self->mainloop);
      return NULL;
    }
  server = g_strdup (pa_context_get_server (self->context));
  pa_threaded_mainloop_unlock (self->mainloop);

  if (g_strcmp0 (self->audio_device, "none") == 0)
    return NULL;

  /* Prefer native PipeWire audio capture:
   * - "default" / NULL: stream.capture.sink=true (default system output, pre-mute)
   * - "sink:<name>": target-object=<name> + stream.capture.sink=true (specific output/Bluetooth, pre-mute)
   * - "source:<name>": target-object=<name> (specific mic / Bluetooth input) */
  if (self->monitor_device || self->audio_device)
    {
      g_autofree gchar *pw_name = g_strdup_printf ("pipewire-audio-source-%s", self->uuid);
      src = gst_element_factory_make ("pipewiresrc", pw_name);
      if (src)
        {
          gboolean is_source = self->audio_device && g_str_has_prefix (self->audio_device, "source:");
          gboolean is_sink = self->audio_device && g_str_has_prefix (self->audio_device, "sink:");
          const gchar *target = is_source ? self->audio_device + 7 :
                                is_sink ? self->audio_device + 5 : NULL;
          GstStructure *props = gst_structure_new ("props",
                                                   "media.type", G_TYPE_STRING, "Audio",
                                                   "media.category", G_TYPE_STRING, "Capture",
                                                   "media.role", G_TYPE_STRING, "Screen",
                                                   NULL);
          if (!is_source)
            gst_structure_set (props, "stream.capture.sink", G_TYPE_BOOLEAN, TRUE, NULL);
          if (target && *target)
            gst_structure_set (props, "target.object", G_TYPE_STRING, target, NULL);
          g_object_set (src,
                        "stream-properties", props,
                        "do-timestamp", TRUE,
                        NULL);
          if (target && *target)
            g_object_set (src, "target-object", target, NULL);
          gst_structure_free (props);
          return g_steal_pointer (&src);
        }
    }

  g_autofree gchar *element_name = g_strdup_printf ("pulseaudio-source-%s", self->uuid);
  src = gst_element_factory_make ("pulsesrc", element_name);
  if (!src)
    return NULL;

  g_autofree gchar *device_name = NULL;
  if (self->audio_device && g_str_has_prefix (self->audio_device, "sink:"))
    device_name = g_strdup_printf ("%s.monitor", self->audio_device + 5);
  else if (self->audio_device && g_str_has_prefix (self->audio_device, "source:"))
    device_name = g_strdup (self->audio_device + 7);
  else if (self->monitor_device)
    device_name = g_strdup (self->monitor_device);
  else
    device_name = g_strdup_printf (ND_PA_SINK "_%.8s.monitor", self->uuid);
  g_autofree gchar *client_name = g_strdup_printf ("GNOME Network Displays Audio Grabber for %s", self->name);
  g_object_set (src,
                "device", device_name,
                "client-name", client_name,
                "do-timestamp", TRUE,
                "server", server,
                NULL);

  return g_steal_pointer (&src);
}

#define ND_COMBINE_SINK "gnomecast_multi_audio"
#define ND_TV_NULL_SINK "gnomecast_tv_audio"

typedef struct
{
  pa_threaded_mainloop *loop;
  GPtrArray            *devices;
  gchar                *default_sink;
  gboolean              ready;
  gboolean              failed;
  gboolean              server_done;
  gboolean              sinks_done;
  gboolean              sources_done;
} AudioListCtx;

static void
list_server_cb (pa_context *c, const pa_server_info *i, void *userdata)
{
  AudioListCtx *ctx = userdata;
  if (i && i->default_sink_name && *i->default_sink_name)
    {
      g_free (ctx->default_sink);
      ctx->default_sink = g_strdup (i->default_sink_name);
    }
  ctx->server_done = TRUE;
  pa_threaded_mainloop_signal (ctx->loop, 0);
}

static gboolean
pa_props_is_bluetooth (const char *name, const pa_proplist *props)
{
  if (name && (strstr (name, "bluez") != NULL || strstr (name, "bluetooth") != NULL))
    return TRUE;
  if (props)
    {
      const char *bus = pa_proplist_gets (props, "device.bus");
      if (bus && g_ascii_strcasecmp (bus, "bluetooth") == 0)
        return TRUE;
      const char *api = pa_proplist_gets (props, "device.api");
      if (api && strstr (api, "bluez") != NULL)
        return TRUE;
    }
  return FALSE;
}

static gboolean
pa_sink_is_available (const pa_sink_info *i)
{
  if (i->state == PA_SINK_RUNNING)
    return TRUE;
  if (i->active_port)
    return i->active_port->available != PA_PORT_AVAILABLE_NO;
  if (i->n_ports > 0 && i->ports)
    {
      for (uint32_t p = 0; p < i->n_ports; p++)
        if (i->ports[p] && i->ports[p]->available != PA_PORT_AVAILABLE_NO)
          return TRUE;
      return FALSE;
    }
  return TRUE;
}

static gboolean
pa_source_is_available (const pa_source_info *i)
{
  if (i->state == PA_SOURCE_RUNNING)
    return TRUE;
  if (i->active_port)
    return i->active_port->available != PA_PORT_AVAILABLE_NO;
  if (i->n_ports > 0 && i->ports)
    {
      for (uint32_t p = 0; p < i->n_ports; p++)
        if (i->ports[p] && i->ports[p]->available != PA_PORT_AVAILABLE_NO)
          return TRUE;
      return FALSE;
    }
  return TRUE;
}

static void
list_sink_cb (pa_context *c, const pa_sink_info *i, int eol, void *userdata)
{
  AudioListCtx *ctx = userdata;
  if (eol != 0)
    {
      ctx->sinks_done = TRUE;
      pa_threaded_mainloop_signal (ctx->loop, 0);
      return;
    }
  if (!i || !i->name || !*i->name ||
      g_str_has_prefix (i->name, ND_PA_SINK) ||
      g_str_has_prefix (i->name, ND_COMBINE_SINK) ||
      g_str_has_prefix (i->name, ND_TV_NULL_SINK))
    return;
  if (!pa_sink_is_available (i))
    return;
  NdAudioDevice *dev = g_new0 (NdAudioDevice, 1);
  dev->id = g_strdup_printf ("sink:%s", i->name);
  dev->description = g_strdup (i->description && *i->description ? i->description : i->name);
  dev->is_monitor = TRUE;
  dev->is_bluetooth = pa_props_is_bluetooth (i->name, i->proplist);
  dev->is_default = ctx->default_sink && g_str_equal (i->name, ctx->default_sink);
  g_ptr_array_add (ctx->devices, dev);
}

static void
list_source_cb (pa_context *c, const pa_source_info *i, int eol, void *userdata)
{
  AudioListCtx *ctx = userdata;
  if (eol != 0)
    {
      ctx->sources_done = TRUE;
      pa_threaded_mainloop_signal (ctx->loop, 0);
      return;
    }
  /* Skip monitor sources because sinks are already listed above as outputs. */
  if (!i || !i->name || !*i->name || i->monitor_of_sink != PA_INVALID_INDEX)
    return;
  if (!pa_source_is_available (i))
    return;
  NdAudioDevice *dev = g_new0 (NdAudioDevice, 1);
  dev->id = g_strdup_printf ("source:%s", i->name);
  dev->description = g_strdup (i->description && *i->description ? i->description : i->name);
  dev->is_monitor = FALSE;
  dev->is_bluetooth = pa_props_is_bluetooth (i->name, i->proplist);
  g_ptr_array_add (ctx->devices, dev);
}

static void
list_state_cb (pa_context *c, void *userdata)
{
  AudioListCtx *ctx = userdata;
  pa_context_state_t st = pa_context_get_state (c);
  if (st == PA_CONTEXT_READY)
    {
      ctx->ready = TRUE;
      pa_threaded_mainloop_signal (ctx->loop, 0);
    }
  else if (st == PA_CONTEXT_FAILED || st == PA_CONTEXT_TERMINATED)
    {
      ctx->failed = TRUE;
      pa_threaded_mainloop_signal (ctx->loop, 0);
    }
}

static void
list_devices_thread (GTask *task, gpointer source_object, gpointer task_data, GCancellable *cancellable)
{
  g_autoptr(GPtrArray) devices = g_ptr_array_new_with_free_func ((GDestroyNotify) nd_audio_device_free);
  AudioListCtx ctx = { .devices = devices };
  ctx.loop = pa_threaded_mainloop_new ();
  if (!ctx.loop || pa_threaded_mainloop_start (ctx.loop) < 0)
    {
      g_clear_pointer (&ctx.loop, pa_threaded_mainloop_free);
      g_task_return_pointer (task, g_steal_pointer (&devices), (GDestroyNotify) g_ptr_array_unref);
      return;
    }

  pa_threaded_mainloop_lock (ctx.loop);
  pa_context *pa = pa_context_new (pa_threaded_mainloop_get_api (ctx.loop), "Gnomecast Audio Probe");
  if (pa)
    {
      pa_context_set_state_callback (pa, list_state_cb, &ctx);
      if (pa_context_connect (pa, NULL, PA_CONTEXT_NOFLAGS, NULL) >= 0)
        {
          gint64 deadline = g_get_monotonic_time () + 2 * G_TIME_SPAN_SECOND;
          while (!ctx.ready && !ctx.failed && g_get_monotonic_time () < deadline &&
                 !g_cancellable_is_cancelled (cancellable))
            {
              pa_threaded_mainloop_unlock (ctx.loop);
              g_usleep (10 * G_TIME_SPAN_MILLISECOND);
              pa_threaded_mainloop_lock (ctx.loop);
            }
          if (ctx.ready && !g_cancellable_is_cancelled (cancellable))
            {
              pa_operation *op0 = pa_context_get_server_info (pa, list_server_cb, &ctx);
              deadline = g_get_monotonic_time () + 2 * G_TIME_SPAN_SECOND;
              while (!ctx.server_done && !ctx.failed &&
                     g_get_monotonic_time () < deadline && !g_cancellable_is_cancelled (cancellable))
                {
                  pa_threaded_mainloop_unlock (ctx.loop);
                  g_usleep (10 * G_TIME_SPAN_MILLISECOND);
                  pa_threaded_mainloop_lock (ctx.loop);
                }
              if (op0)
                {
                  pa_operation_cancel (op0);
                  pa_operation_unref (op0);
                }

              pa_operation *op1 = pa_context_get_sink_info_list (pa, list_sink_cb, &ctx);
              pa_operation *op2 = pa_context_get_source_info_list (pa, list_source_cb, &ctx);
              deadline = g_get_monotonic_time () + 2 * G_TIME_SPAN_SECOND;
              while ((!ctx.sinks_done || !ctx.sources_done) && !ctx.failed &&
                     g_get_monotonic_time () < deadline && !g_cancellable_is_cancelled (cancellable))
                {
                  pa_threaded_mainloop_unlock (ctx.loop);
                  g_usleep (10 * G_TIME_SPAN_MILLISECOND);
                  pa_threaded_mainloop_lock (ctx.loop);
                }
              if (op1)
                {
                  pa_operation_cancel (op1);
                  pa_operation_unref (op1);
                }
              if (op2)
                {
                  pa_operation_cancel (op2);
                  pa_operation_unref (op2);
                }
            }
        }
      pa_context_set_state_callback (pa, NULL, NULL);
      pa_context_disconnect (pa);
      pa_context_unref (pa);
    }
  pa_threaded_mainloop_unlock (ctx.loop);
  pa_threaded_mainloop_stop (ctx.loop);
  pa_threaded_mainloop_free (ctx.loop);
  g_free (ctx.default_sink);

  g_task_return_pointer (task, g_steal_pointer (&devices), (GDestroyNotify) g_ptr_array_unref);
}

void
nd_pulseaudio_list_devices_async (GCancellable       *cancellable,
                                  GAsyncReadyCallback callback,
                                  gpointer            user_data)
{
  g_autoptr(GTask) task = g_task_new (NULL, cancellable, callback, user_data);
  g_task_run_in_thread (task, list_devices_thread);
}

GPtrArray *
nd_pulseaudio_list_devices_finish (GAsyncResult *result,
                                   GError      **error)
{
  return g_task_propagate_pointer (G_TASK (result), error);
}

/* --- Multi-output local audio router --- */

struct _NdAudioRouter
{
  gboolean    saved;
  gchar      *orig_default_sink;
  GHashTable *orig_mutes; /* sink_name -> GINT_TO_POINTER(was_muted) */
  uint32_t    combine_module_idx;
  uint32_t    null_module_idx;
};

typedef struct
{
  pa_threaded_mainloop *loop;
  gboolean              ready;
  gboolean              failed;
  gchar                *default_sink;
  uint32_t              loaded_idx;
  uint32_t              skip_module_idx;
  uint32_t              tv_sink_index;
  GArray               *sink_inputs;
  GPtrArray            *app_streams;
  GHashTable           *all_sinks; /* sink_name -> GINT_TO_POINTER(muted) */
} RouterPaCtx;

static void
router_state_cb (pa_context *c, void *userdata)
{
  RouterPaCtx *ctx = userdata;
  pa_context_state_t st = pa_context_get_state (c);
  if (st == PA_CONTEXT_READY)
    {
      ctx->ready = TRUE;
      pa_threaded_mainloop_signal (ctx->loop, 0);
    }
  else if (st == PA_CONTEXT_FAILED || st == PA_CONTEXT_TERMINATED)
    {
      ctx->failed = TRUE;
      pa_threaded_mainloop_signal (ctx->loop, 0);
    }
}

static void
router_wait_op (RouterPaCtx *ctx, pa_operation *op)
{
  if (!op)
    return;
  gint64 deadline = g_get_monotonic_time () + 2 * G_TIME_SPAN_SECOND;
  while (pa_operation_get_state (op) == PA_OPERATION_RUNNING && !ctx->failed &&
         g_get_monotonic_time () < deadline)
    {
      pa_threaded_mainloop_unlock (ctx->loop);
      g_usleep (5 * G_TIME_SPAN_MILLISECOND);
      pa_threaded_mainloop_lock (ctx->loop);
    }
  pa_operation_cancel (op);
  pa_operation_unref (op);
}

static void
router_server_cb (pa_context *c, const pa_server_info *i, void *userdata)
{
  RouterPaCtx *ctx = userdata;
  if (i && i->default_sink_name && *i->default_sink_name)
    {
      g_free (ctx->default_sink);
      ctx->default_sink = g_strdup (i->default_sink_name);
    }
  pa_threaded_mainloop_signal (ctx->loop, 0);
}

static void
router_all_sinks_cb (pa_context *c, const pa_sink_info *i, int eol, void *userdata)
{
  RouterPaCtx *ctx = userdata;
  if (!eol && i && i->name && *i->name)
    {
      if (g_str_equal (i->name, ND_TV_NULL_SINK))
        ctx->tv_sink_index = i->index;
      else if (!g_str_has_prefix (i->name, ND_PA_SINK) &&
               !g_str_has_prefix (i->name, ND_COMBINE_SINK) &&
               ctx->all_sinks)
        g_hash_table_replace (ctx->all_sinks, g_strdup (i->name), GINT_TO_POINTER (i->mute != 0));
    }
  if (eol)
    pa_threaded_mainloop_signal (ctx->loop, 0);
}

void
nd_audio_app_stream_free (NdAudioAppStream *stream)
{
  if (!stream)
    return;
  g_free (stream->app_name);
  g_free (stream->media_name);
  g_free (stream);
}

static void
router_app_streams_cb (pa_context *c, const pa_sink_input_info *i, int eol, void *userdata)
{
  RouterPaCtx *ctx = userdata;
  if (!eol && i && ctx->app_streams)
    {
      gboolean is_internal = (ctx->skip_module_idx != PA_INVALID_INDEX &&
                              i->owner_module == ctx->skip_module_idx);
      if (!is_internal && i->name && strstr (i->name, ND_COMBINE_SINK) != NULL)
        is_internal = TRUE;
      if (!is_internal)
        {
          const gchar *app = i->proplist ? pa_proplist_gets (i->proplist, PA_PROP_APPLICATION_NAME) : NULL;
          const gchar *media = i->proplist ? pa_proplist_gets (i->proplist, PA_PROP_MEDIA_NAME) : NULL;
          NdAudioAppStream *s = g_new0 (NdAudioAppStream, 1);
          s->index = i->index;
          s->app_name = g_strdup (app && *app ? app : (i->name && *i->name ? i->name : "Application"));
          s->media_name = media && *media && g_strcmp0 (media, s->app_name) != 0 ? g_strdup (media) : NULL;
          s->on_tv_sink = (ctx->tv_sink_index != PA_INVALID_INDEX && i->sink == ctx->tv_sink_index);
          g_ptr_array_add (ctx->app_streams, s);
        }
    }
  if (eol)
    pa_threaded_mainloop_signal (ctx->loop, 0);
}

static void
router_sink_input_cb (pa_context *c, const pa_sink_input_info *i, int eol, void *userdata)
{
  RouterPaCtx *ctx = userdata;
  if (!eol && i && ctx->sink_inputs)
    {
      /* Skip internal combine-sink loopback streams. */
      gboolean is_combine_stream = (ctx->skip_module_idx != PA_INVALID_INDEX &&
                                    i->owner_module == ctx->skip_module_idx);
      if (!is_combine_stream && i->name && strstr (i->name, ND_COMBINE_SINK) != NULL)
        is_combine_stream = TRUE;
      if (!is_combine_stream)
        g_array_append_val (ctx->sink_inputs, i->index);
    }
  if (eol)
    pa_threaded_mainloop_signal (ctx->loop, 0);
}

static void
router_load_cb (pa_context *c, uint32_t idx, void *userdata)
{
  RouterPaCtx *ctx = userdata;
  ctx->loaded_idx = idx;
  pa_threaded_mainloop_signal (ctx->loop, 0);
}

static void
router_success_cb (pa_context *c, int success, void *userdata)
{
  RouterPaCtx *ctx = userdata;
  pa_threaded_mainloop_signal (ctx->loop, 0);
}

static gboolean
router_pa_connect (RouterPaCtx *ctx, pa_context **pa_out)
{
  ctx->loop = pa_threaded_mainloop_new ();
  if (!ctx->loop || pa_threaded_mainloop_start (ctx->loop) < 0)
    {
      g_clear_pointer (&ctx->loop, pa_threaded_mainloop_free);
      return FALSE;
    }
  pa_threaded_mainloop_lock (ctx->loop);
  pa_context *pa = pa_context_new (pa_threaded_mainloop_get_api (ctx->loop), "Gnomecast Audio Router");
  if (!pa)
    {
      pa_threaded_mainloop_unlock (ctx->loop);
      pa_threaded_mainloop_stop (ctx->loop);
      g_clear_pointer (&ctx->loop, pa_threaded_mainloop_free);
      return FALSE;
    }
  pa_context_set_state_callback (pa, router_state_cb, ctx);
  if (pa_context_connect (pa, NULL, PA_CONTEXT_NOFLAGS, NULL) < 0)
    {
      pa_context_set_state_callback (pa, NULL, NULL);
      pa_context_unref (pa);
      pa_threaded_mainloop_unlock (ctx->loop);
      pa_threaded_mainloop_stop (ctx->loop);
      g_clear_pointer (&ctx->loop, pa_threaded_mainloop_free);
      return FALSE;
    }
  gint64 deadline = g_get_monotonic_time () + 2 * G_TIME_SPAN_SECOND;
  while (!ctx->ready && !ctx->failed && g_get_monotonic_time () < deadline)
    {
      pa_threaded_mainloop_unlock (ctx->loop);
      g_usleep (5 * G_TIME_SPAN_MILLISECOND);
      pa_threaded_mainloop_lock (ctx->loop);
    }
  if (!ctx->ready)
    {
      pa_context_set_state_callback (pa, NULL, NULL);
      pa_context_disconnect (pa);
      pa_context_unref (pa);
      pa_threaded_mainloop_unlock (ctx->loop);
      pa_threaded_mainloop_stop (ctx->loop);
      g_clear_pointer (&ctx->loop, pa_threaded_mainloop_free);
      return FALSE;
    }
  *pa_out = pa;
  return TRUE;
}

static void
router_pa_disconnect (RouterPaCtx *ctx, pa_context *pa)
{
  if (pa)
    {
      pa_context_set_state_callback (pa, NULL, NULL);
      pa_context_disconnect (pa);
      pa_context_unref (pa);
    }
  if (ctx->loop)
    {
      pa_threaded_mainloop_unlock (ctx->loop);
      pa_threaded_mainloop_stop (ctx->loop);
      pa_threaded_mainloop_free (ctx->loop);
      ctx->loop = NULL;
    }
  g_clear_pointer (&ctx->default_sink, g_free);
  g_clear_pointer (&ctx->sink_inputs, g_array_unref);
  g_clear_pointer (&ctx->app_streams, g_ptr_array_unref);
  g_clear_pointer (&ctx->all_sinks, g_hash_table_unref);
}

static guint
router_move_all_inputs (RouterPaCtx *ctx, pa_context *pa, const gchar *target_sink, uint32_t skip_module)
{
  if (!target_sink || !*target_sink)
    return 0;
  ctx->skip_module_idx = skip_module;
  g_clear_pointer (&ctx->sink_inputs, g_array_unref);
  ctx->sink_inputs = g_array_new (FALSE, FALSE, sizeof (uint32_t));
  router_wait_op (ctx, pa_context_get_sink_input_info_list (pa, router_sink_input_cb, ctx));
  for (guint i = 0; i < ctx->sink_inputs->len; i++)
    {
      uint32_t idx = g_array_index (ctx->sink_inputs, uint32_t, i);
      router_wait_op (ctx, pa_context_move_sink_input_by_name (pa, idx, target_sink, router_success_cb, ctx));
    }
  return ctx->sink_inputs->len;
}

static void
router_restore_mutes (NdAudioRouter *router, RouterPaCtx *ctx, pa_context *pa)
{
  if (!router->orig_mutes)
    return;
  GHashTableIter it;
  gpointer k, v;
  g_hash_table_iter_init (&it, router->orig_mutes);
  while (g_hash_table_iter_next (&it, &k, &v))
    {
      const gchar *sname = k;
      gboolean was_muted = GPOINTER_TO_INT (v) != 0;
      router_wait_op (ctx, pa_context_set_sink_mute_by_name (pa, sname, was_muted ? 1 : 0,
                                                             router_success_cb, ctx));
    }
}

static gboolean
strv_contains_sink (const gchar *const *sinks, guint n_sinks, const gchar *name)
{
  for (guint i = 0; i < n_sinks; i++)
    if (sinks[i] && g_str_equal (sinks[i], name))
      return TRUE;
  return FALSE;
}

NdAudioRouter *
nd_audio_router_new (void)
{
  NdAudioRouter *router = g_new0 (NdAudioRouter, 1);
  router->combine_module_idx = PA_INVALID_INDEX;
  router->null_module_idx = PA_INVALID_INDEX;
  router->orig_mutes = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  return router;
}

void
nd_audio_router_free (NdAudioRouter *router)
{
  if (!router)
    return;
  nd_audio_router_restore (router);
  g_clear_pointer (&router->orig_mutes, g_hash_table_unref);
  g_free (router->orig_default_sink);
  g_free (router);
}

gboolean
nd_audio_router_has_tv_sink (NdAudioRouter *router)
{
  return router && router->null_module_idx != PA_INVALID_INDEX;
}

gchar *
nd_audio_router_apply (NdAudioRouter      *router,
                       const gchar *const *local_sinks,
                       gboolean            isolate_tv_if_empty)
{
  if (!router)
    return NULL;

  guint n_sinks = local_sinks ? g_strv_length ((gchar **) local_sinks) : 0;
  RouterPaCtx ctx = {
    .loaded_idx = PA_INVALID_INDEX,
    .skip_module_idx = PA_INVALID_INDEX,
    .tv_sink_index = PA_INVALID_INDEX,
  };
  pa_context *pa = NULL;
  if (!router_pa_connect (&ctx, &pa))
    return NULL;

  /* Query all current local sinks and their mute states. */
  ctx.all_sinks = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  router_wait_op (&ctx, pa_context_get_sink_info_list (pa, router_all_sinks_cb, &ctx));

  /* Snapshot original default sink and original mute states once per cast. */
  if (!router->saved)
    {
      router_wait_op (&ctx, pa_context_get_server_info (pa, router_server_cb, &ctx));
      if (ctx.default_sink &&
          !g_str_has_prefix (ctx.default_sink, ND_COMBINE_SINK) &&
          !g_str_has_prefix (ctx.default_sink, ND_TV_NULL_SINK))
        {
          g_free (router->orig_default_sink);
          router->orig_default_sink = g_strdup (ctx.default_sink);
        }
      router->saved = TRUE;
    }

  /* Record original mute state for any sink we haven't seen yet (e.g. newly connected Bluetooth). */
  {
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init (&it, ctx.all_sinks);
    while (g_hash_table_iter_next (&it, &k, &v))
      {
        if (!g_hash_table_contains (router->orig_mutes, k))
          g_hash_table_insert (router->orig_mutes, g_strdup (k), v);
      }
  }

  /* Tear down any previous virtual/combine sinks we loaded earlier. */
  if (router->combine_module_idx != PA_INVALID_INDEX)
    {
      if (router->orig_default_sink)
        {
          router_wait_op (&ctx, pa_context_set_default_sink (pa, router->orig_default_sink,
                                                             router_success_cb, &ctx));
          router_move_all_inputs (&ctx, pa, router->orig_default_sink, router->combine_module_idx);
        }
      router_wait_op (&ctx, pa_context_unload_module (pa, router->combine_module_idx,
                                                      router_success_cb, &ctx));
      router->combine_module_idx = PA_INVALID_INDEX;
    }
  if (router->null_module_idx != PA_INVALID_INDEX)
    {
      if (router->orig_default_sink)
        {
          router_wait_op (&ctx, pa_context_set_default_sink (pa, router->orig_default_sink,
                                                             router_success_cb, &ctx));
          router_move_all_inputs (&ctx, pa, router->orig_default_sink, PA_INVALID_INDEX);
        }
      router_wait_op (&ctx, pa_context_unload_module (pa, router->null_module_idx,
                                                      router_success_cb, &ctx));
      router->null_module_idx = PA_INVALID_INDEX;
    }

  gchar *capture_sink = NULL;

  if (n_sinks == 0 && isolate_tv_if_empty)
    {
      /* Isolated TV-only audio mode:
       * Keep all PC speakers / Bluetooth UNMUTED and free for other apps (music, etc.),
       * while routing the cast audio exclusively through a dedicated virtual null sink.
       * Even if PC volume is at 100%, ZERO sound from the cast leaks to PC speakers. */
      router_restore_mutes (router, &ctx, pa);
      g_autofree gchar *args = g_strdup_printf (
        "sink_name=%s sink_properties=device.description=Gnomecast-TV-Audio",
        ND_TV_NULL_SINK);
      ctx.loaded_idx = PA_INVALID_INDEX;
      router_wait_op (&ctx, pa_context_load_module (pa, "module-null-sink", args,
                                                    router_load_cb, &ctx));
      if (ctx.loaded_idx != PA_INVALID_INDEX)
        {
          router->null_module_idx = ctx.loaded_idx;
          guint moved = router_move_all_inputs (&ctx, pa, ND_TV_NULL_SINK, PA_INVALID_INDEX);
          /* If apps are already playing (e.g. the movie), we moved them to TV and
           * keep orig_default_sink as default so new apps (e.g. music) play on PC!
           * If nothing is playing yet, set TV sink as default so pressing Play goes
           * straight to the TV without leaking to PC speakers. */
          if (moved == 0)
            router_wait_op (&ctx, pa_context_set_default_sink (pa, ND_TV_NULL_SINK,
                                                               router_success_cb, &ctx));
          else if (router->orig_default_sink)
            router_wait_op (&ctx, pa_context_set_default_sink (pa, router->orig_default_sink,
                                                               router_success_cb, &ctx));
          capture_sink = g_strdup (ND_TV_NULL_SINK);
        }
    }
  else if (n_sinks > 0)
    {
      /* Enforce mute state on every local sink:
       * - Selected sinks are explicitly unmuted so they play audio.
       * - Unselected sinks (e.g. Bluetooth when only PC Speakers is chosen) are
       *   explicitly muted so stray/WirePlumber-pinned streams never leak sound. */
      GHashTableIter it;
      gpointer k, v;
      g_hash_table_iter_init (&it, ctx.all_sinks);
      while (g_hash_table_iter_next (&it, &k, &v))
        {
          const gchar *sname = k;
          gboolean selected = strv_contains_sink (local_sinks, n_sinks, sname);
          router_wait_op (&ctx, pa_context_set_sink_mute_by_name (pa, sname, selected ? 0 : 1,
                                                                  router_success_cb, &ctx));
        }

      if (n_sinks == 1)
        {
          const gchar *target = local_sinks[0];
          if (target && *target)
            {
              router_wait_op (&ctx, pa_context_set_default_sink (pa, target, router_success_cb, &ctx));
              router_move_all_inputs (&ctx, pa, target, PA_INVALID_INDEX);
              capture_sink = g_strdup (target);
            }
        }
      else
        {
          g_autoptr(GString) slaves = g_string_new (NULL);
          for (guint i = 0; i < n_sinks; i++)
            {
              const gchar *s = local_sinks[i];
              if (!s || !*s || strpbrk (s, " \t\n\r,\"'=") != NULL)
                continue;
              if (slaves->len > 0)
                g_string_append_c (slaves, ',');
              g_string_append (slaves, s);
            }
          if (slaves->len > 0)
            {
              g_autofree gchar *args = g_strdup_printf (
                "sink_name=%s slaves=%s sink_properties=device.description=Gnomecast-Multi-Audio",
                ND_COMBINE_SINK, slaves->str);
              ctx.loaded_idx = PA_INVALID_INDEX;
              router_wait_op (&ctx, pa_context_load_module (pa, "module-combine-sink", args,
                                                            router_load_cb, &ctx));
              if (ctx.loaded_idx != PA_INVALID_INDEX)
                {
                  router->combine_module_idx = ctx.loaded_idx;
                  router_wait_op (&ctx, pa_context_set_default_sink (pa, ND_COMBINE_SINK,
                                                                     router_success_cb, &ctx));
                  router_move_all_inputs (&ctx, pa, ND_COMBINE_SINK, router->combine_module_idx);
                  capture_sink = g_strdup (ND_COMBINE_SINK);
                }
            }
        }
    }

  router_pa_disconnect (&ctx, pa);
  return capture_sink;
}

GPtrArray *
nd_audio_router_list_apps (NdAudioRouter *router)
{
  g_autoptr(GPtrArray) apps = g_ptr_array_new_with_free_func ((GDestroyNotify) nd_audio_app_stream_free);
  if (!router)
    return g_steal_pointer (&apps);

  RouterPaCtx ctx = {
    .loaded_idx = PA_INVALID_INDEX,
    .skip_module_idx = router->combine_module_idx,
    .tv_sink_index = PA_INVALID_INDEX,
  };
  pa_context *pa = NULL;
  if (!router_pa_connect (&ctx, &pa))
    return g_steal_pointer (&apps);

  ctx.all_sinks = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  router_wait_op (&ctx, pa_context_get_sink_info_list (pa, router_all_sinks_cb, &ctx));

  ctx.app_streams = g_ptr_array_ref (apps);
  router_wait_op (&ctx, pa_context_get_sink_input_info_list (pa, router_app_streams_cb, &ctx));
  router_pa_disconnect (&ctx, pa);
  return g_steal_pointer (&apps);
}

gboolean
nd_audio_router_move_app (NdAudioRouter *router, guint32 sink_input_idx, gboolean to_tv_sink)
{
  if (!router)
    return FALSE;
  const gchar *target = to_tv_sink ? ND_TV_NULL_SINK : router->orig_default_sink;
  if (!target || !*target)
    return FALSE;

  RouterPaCtx ctx = { .loaded_idx = PA_INVALID_INDEX, .skip_module_idx = PA_INVALID_INDEX };
  pa_context *pa = NULL;
  if (!router_pa_connect (&ctx, &pa))
    return FALSE;

  router_wait_op (&ctx, pa_context_move_sink_input_by_name (pa, sink_input_idx, target,
                                                            router_success_cb, &ctx));
  router_pa_disconnect (&ctx, pa);
  return TRUE;
}

void
nd_audio_router_restore (NdAudioRouter *router)
{
  if (!router || !router->saved)
    return;

  RouterPaCtx ctx = {
    .loaded_idx = PA_INVALID_INDEX,
    .skip_module_idx = PA_INVALID_INDEX,
    .tv_sink_index = PA_INVALID_INDEX,
  };
  pa_context *pa = NULL;
  if (router_pa_connect (&ctx, &pa))
    {
      if (router->orig_default_sink)
        {
          router_wait_op (&ctx, pa_context_set_default_sink (pa, router->orig_default_sink,
                                                             router_success_cb, &ctx));
          router_move_all_inputs (&ctx, pa, router->orig_default_sink, router->combine_module_idx);
        }
      if (router->combine_module_idx != PA_INVALID_INDEX)
        {
          router_wait_op (&ctx, pa_context_unload_module (pa, router->combine_module_idx,
                                                          router_success_cb, &ctx));
        }
      if (router->null_module_idx != PA_INVALID_INDEX)
        {
          router_wait_op (&ctx, pa_context_unload_module (pa, router->null_module_idx,
                                                          router_success_cb, &ctx));
        }
      router_restore_mutes (router, &ctx, pa);
      router_pa_disconnect (&ctx, pa);
    }

  if (router->orig_mutes)
    g_hash_table_remove_all (router->orig_mutes);
  router->combine_module_idx = PA_INVALID_INDEX;
  router->null_module_idx = PA_INVALID_INDEX;
  g_clear_pointer (&router->orig_default_sink, g_free);
  router->saved = FALSE;
}
