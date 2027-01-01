/* gnome-nd-window.c
 *
 * Copyright 2018 Benjamin Berg <bberg@redhat.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <glib/gi18n.h>
#include <unistd.h>
#include <gst/gst.h>
#include <libportal-gtk4/portal-gtk4.h>
#include "gnome-network-displays-config.h"
#include "nd-codec-install.h"
#include "nd-cast-session.h"
#include "nd-capture-source.h"
#include "nd-source-spec.h"
#include "nd-dummy-provider.h"
#include "nd-meta-provider.h"
#include "nd-nm-device-registry.h"
#include "nd-pulseaudio.h"
#include "nd-sink-list-model.h"
#include "nd-sink-row.h"
#include "nd-window.h"
#include "nd-route.h"
#include "nd-file-player.h"
#include "nd-media-queue.h"
#include "nd-queue-dialog.h"
#include "nd-file-info.h"
#include "nd-file-stream.h"
#include "nd-relay-stream.h"
#include "nd-receiver-page.h"
#include "nd-meta-sink.h"
#include "nd-wfd-p2p-sink.h"
#ifdef ND_TEST_P2P_TIMEOUT
#include "nd-dummy-wfd-sink.h"
#endif
#include "nd-go-client.h"
#include <json-glib/json-glib.h>
#include <net/if.h>
#include <string.h>

#ifdef HAVE_AVAHI
#include <avahi-gobject/ga-client.h>
#include <avahi-gobject/ga-service-browser.h>
#include "nd-cc-provider.h"
#include "nd-wfd-mice-provider.h"
#endif

typedef enum
{
  P2P_IDLE,
  P2P_ASSOCIATION,
  P2P_IP,
  P2P_RTSP
} P2pStage;

#define MAX_RECONNECT_ATTEMPTS 5

typedef struct
{
  NdWindow     *window;
  NdRoute      *route;
  NdFilePlayer *player;
  gchar        *state;
  gchar        *detail;
  gboolean      was_confirmed;
  gboolean      stopping;
  guint         reconnect_attempts;
  guint         reconnect_timer;

  /* Modular per-target source and A/V settings */
  gboolean      own_source;
  XdpSession   *own_session;
  GCancellable *portal_cancellable;
  guint32       own_node;
  guint32       own_source_type;
  gboolean      fill_window;
  NdSourceSpec *own_media;
  gchar        *source_label;
  gchar        *audio_device;
  gchar        *audio_label;
  gboolean      economy;
  gboolean      software;
} MultiTarget;

struct _NdWindow
{
  AdwApplicationWindow   parent_instance;

#ifdef HAVE_AVAHI
  GaClient              *avahi_client;
#endif
  NdMetaProvider        *meta_provider;
  NdNMDeviceRegistry    *nm_device_registry;

  XdpPortal             *portal;
  XdpSession            *session;
  guint32                portal_node;
  guint32                portal_source_type;
  NdCaptureSource       *capture;
  gboolean               primary_was_streaming;
  gboolean               user_stopping;
  guint                  reconnect_attempts;
  guint                  reconnect_timer;
  NdSink                *native_reconnect_target;
  guint                  discovery_retry_timer;
  guint                  inhibit_cookie;
  guint32                power_profile_cookie;
  gboolean               power_profile_held;
  GCancellable          *power_cancellable;
  gboolean               video_only;
  gboolean               test_pattern;
  gboolean               test_file;
  NdFileStream          *file_stream;
  guint                  file_drain;
  GtkButton             *file_pause;
  GtkLabel              *control_status;
  GtkWidget             *mixer_box;
  GtkRange              *file_volume;
  GtkCheckButton        *file_mute;
  GtkLabel              *mixer_status;
  guint                  volume_timer;
  gdouble                volume;
  gboolean               muted;
  gboolean               can_volume;
  gboolean               can_mute;
  gboolean               measured;
  gboolean               updating_mixer;
  gboolean               mixing;
  GtkRange              *file_seek;
  GtkLabel              *position_status;
  GtkWidget             *position_box;
  gint64                 position_ms, duration_ms;
  guint                  seek_timer;
  gboolean               seekable, updating_seek, seeking;
  const gchar           *seek_unavailable;
  GtkWidget             *photo_options;
  GtkSpinButton         *photo_seconds;
  gboolean               paused;

  NdPulseaudio          *pulse;

  NdCastSession         *cast;

  NdSink                *stream_sink;
  gulong                 state_handler;
  gulong                 phase_handler;
  gulong                 group_handler;
  gulong                 pattern_handler;

  GPtrArray             *sink_property_bindings;

  /* Template widgets */
  GtkStack        *has_providers_stack;
  GtkStack        *step_stack;

  GtkToggleButton *desktop_source;
  GtkCheckButton  *system_audio;
  GtkWidget       *audio_source_box;
  GtkListBox      *audio_outputs_list;
  GtkDropDown     *audio_source_choice;
  GtkButton       *refresh_audio_sources;
  GtkButton       *audio_outputs_button;
  AdwDialog       *audio_outputs_dialog;
  NdAudioRouter   *audio_router;
  gboolean         audio_to_receiver;
  GHashTable      *selected_local_sinks;
  gboolean         local_sinks_initialized;
  GPtrArray       *audio_devices;
  GCancellable    *audio_list_cancellable;
  gchar           *primary_audio_device;
  gboolean         share_audio;
  GtkCheckButton  *economy_button;
  gboolean         economy;
  GtkCheckButton  *virtual_display_button;
  GtkCheckButton  *software_button;
  gboolean         software;
  GtkButton       *choose_file;
  GtkButton       *forget_pairing;
  GtkLabel        *media_name;
  GtkLabel        *conversion_note;
  NdSourceSpec    *media;
  NdFilePlayer    *player;
  GHashTable      *airplay_credentials;
  NdRoute         *desktop_route;
  AdwDialog       *pair_dialog;
  NdFilePlayer    *pair_player;
  AdwDialog       *framing_dialog;
  gboolean         fill_window;
  NdMediaQueue    *queue;
  GtkButton       *queue_edit;
  NdRoute         *file_route;
  GtkWidget       *route_controls;
  GtkCheckButton  *ipv4_advanced;
  AdwDialog       *ipv4_dialog;
  NdSink          *ipv4_target;
  GtkDropDown     *network_choice;
  GtkButton       *refresh_routes;
  GtkSearchEntry  *device_search;
  GtkLabel        *discovery_status;
  GtkButton       *network_diagnostics;
  GHashTable      *probe_states;
  NdGoClient      *discovery;
  NdRouteStore    *routes;
  guint            update_routes;
  GtkListBox      *find_sink_list;
  NdSinkListModel *find_sink_list_model;
  GtkWidget       *multi_cast_bar;
  GtkButton       *multi_cast_start;
  GtkButton       *multi_relay_start;
  GtkButton       *multi_cast_clear;
  GHashTable      *selected_routes;
  GHashTable      *relay_modes;
  NdSink          *selected_native_sink;
  GPtrArray       *pending_extra_routes;
  GPtrArray       *extra_targets;
  GtkWidget       *multi_targets_box;
  GtkListBox      *multi_targets_list;
  GtkButton       *add_target_button;
  AdwDialog       *add_target_dialog;

  /* Universal Cast Receiver & Relay (3-zone main page layout) */
  GtkBox          *receiver_container;
  GtkBox          *hub_container;
  NdReceiverPage  *receiver_page;
  GHashTable      *native_relays; /* gchar *relay_id -> NativeRelayEntry * */

  GtkListBox      *connect_sink_list;
  GListStore      *connect_sink_list_model;

  GtkLabel        *connect_state_label;
  GtkWidget       *p2p_help;
  GtkLabel        *connect_diagnostics;
  GtkLabel        *stream_diagnostics;
  guint            diagnostic_timer;
  guint            transport_timeout;
  P2pStage         p2p_stage;
  GtkLabel        *p2p_report;
  GtkLabel        *connect_p2p_group;
  GtkLabel        *stream_p2p_group;
  gint64           p2p_started;
  gint64           p2p_expires;
  const gchar     *p2p_step;
  gboolean         p2p_playing;
  gint64           diagnostic_started;
  const gchar     *diagnostic_protocol;
  const gchar     *diagnostic_phase;
  gchar           *diagnostic_interface;
  guint            diagnostic_port;
  gboolean         playback_confirmed;
  GtkButton       *connect_cancel;

  GtkListBox      *stream_sink_list;
  GListStore      *stream_sink_list_model;

  GtkLabel        *stream_state_label;
  GtkButton       *stream_cancel;

  NdCodecInstall  *codec_install_video;
  NdCodecInstall  *codec_install_audio;

  GtkListBox      *error_sink_list;
  GListStore      *error_sink_list_model;
  GtkRevealer     *error_firewall_zone;
  GtkLabel        *firewall_detail;
  GtkLabel        *error_diagnostics;
  GtkButton       *error_return;
};

G_DEFINE_TYPE (NdWindow, gnome_nd_window, ADW_TYPE_APPLICATION_WINDOW)

/* These factories run in the transport context. The prepared source is
 * independent of GTK, the portal, and the window's current generation. */
static GstElement *
capture_video (NdCaptureSource *source, NdSink *sink)
{
  return nd_capture_source_take_video (source);
}

static GstElement *
capture_audio (NdCaptureSource *source, NdSink *sink)
{
  return nd_capture_source_take_audio (source);
}

static void
release_binding (gpointer binding)
{
  g_binding_unbind (binding);
  g_object_unref (binding);
}

static const gchar *native_protocol (NdSink *sink);

/* Only fixed labels, a static encoder name, a validated interface, the port and
 * elapsed time belong here. Never include a device URI or IPC frame. */
static gboolean
update_diagnostics (gpointer data)
{
  NdWindow *self = data;
  const gchar *phase = self->diagnostic_phase;
  const gchar *protocol = self->diagnostic_protocol;
  const gchar *iface = self->diagnostic_interface;
  guint port = self->diagnostic_port;
  g_autofree gchar *current_interface = NULL;
  if (self->stream_sink)
    {
      NdSinkState state;
      g_object_get (self->stream_sink, "state", &state, NULL);
      protocol = native_protocol (self->stream_sink);
      port = nd_route_sink_listening_port (self->stream_sink);
      if (!self->ipv4_target)
        current_interface = nd_route_sink_interface_name (self->stream_sink);
      iface = self->test_pattern ? "lo" : current_interface;
      phase = state == ND_SINK_STATE_STREAMING ? _("Stream requested") :
              port ? _("Listening for the receiver") : _("Connecting to receiver");
    }
  if (!iface || !*iface || strlen (iface) >= IF_NAMESIZE ||
      strspn (iface, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") != strlen (iface))
    iface = _("Interface unknown");

  gint64 elapsed = (g_get_monotonic_time () - self->diagnostic_started) / G_USEC_PER_SEC;
  g_autoptr(GString) text = g_string_new (NULL);
  g_string_append_printf (text, "%s · %s", self->desktop_route ? "Go2TV" : "GND", protocol);
  if (!self->ipv4_target)
    g_string_append_printf (text, " · %s", iface);
  if (port && port <= 65535)
    g_string_append_printf (text, " · %s %u", _("Local port"), port);
  g_string_append_printf (text, "\n%02" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT " · %s",
                          elapsed / 60, elapsed % 60, phase);
  if (self->desktop_route || self->capture)
    g_string_append_printf (text, " · %s", self->economy ? _("Economy · 720p target") : _("Automatic"));
  if (self->desktop_route || self->capture)
    {
      const gchar *encoder = self->desktop_route ? nd_file_player_get_encoder (self->player) :
        self->stream_sink ? g_object_get_data (G_OBJECT (self->stream_sink), "nd-encoder") : NULL;
      if (encoder && *encoder)
        g_string_append_printf (text, "\n%s · %s", _("Encoder"), encoder);
    }
  if (self->playback_confirmed)
    g_string_append_printf (text, " · %s", _("Playback confirmed"));
  gtk_label_set_text (self->connect_diagnostics, text->str);
  gtk_label_set_text (self->stream_diagnostics, text->str);
  return G_SOURCE_CONTINUE;
}

static void
clear_diagnostics_timer (NdWindow *self)
{
  g_clear_handle_id (&self->transport_timeout, g_source_remove);
  g_clear_handle_id (&self->diagnostic_timer, g_source_remove);
  g_clear_pointer (&self->diagnostic_interface, g_free);
  self->diagnostic_port = 0;
  self->playback_confirmed = FALSE;
  gtk_widget_set_visible (GTK_WIDGET (self->connect_diagnostics), FALSE);
  gtk_widget_set_visible (GTK_WIDGET (self->stream_diagnostics), FALSE);
  gtk_label_set_text (self->connect_diagnostics, "");
  gtk_label_set_text (self->stream_diagnostics, "");
}

static void
begin_diagnostics (NdWindow *self, NdSink *sink)
{
  self->economy = gtk_check_button_get_active (self->economy_button);
  self->software = gtk_check_button_get_active (self->software_button);
  clear_diagnostics_timer (self);
  if (self->desktop_route)
    {
      const NdRoute *route = self->desktop_route;
      self->diagnostic_protocol = g_str_equal (route->protocol, "cast") ? "Google Cast" :
                                  route->airplay1 ? _("AirPlay 1 video") :
                                  g_str_equal (route->protocol, "airplay") ? "AirPlay" : "DLNA";
      self->diagnostic_interface = g_strdup (route->interface);
    }
  else
    {
      self->diagnostic_protocol = native_protocol (sink);
      if (!self->ipv4_target)
        self->diagnostic_interface = nd_route_sink_interface_name (sink);
    }
  self->diagnostic_phase = _("Waiting for screen selection");
  self->diagnostic_started = g_get_monotonic_time ();
  gtk_widget_set_visible (GTK_WIDGET (self->connect_diagnostics), TRUE);
  gtk_widget_set_visible (GTK_WIDGET (self->stream_diagnostics), TRUE);
  update_diagnostics (self);
  self->diagnostic_timer = g_timeout_add (1000, update_diagnostics, self);
}

static void
player_transport (NdFilePlayer *player, guint port, const gchar *phase, NdWindow *self)
{
  if (!self->desktop_route || !self->diagnostic_timer || port > 65535)
    return;
  if (g_strcmp0 (phase, "listening") == 0)
    self->diagnostic_phase = _("Listening for the receiver");
  else if (g_strcmp0 (phase, "requested") == 0)
    self->diagnostic_phase = _("Stream requested");
  else if (g_strcmp0 (phase, "sending") == 0)
    self->diagnostic_phase = _("Sending media");
  else
    return;
  if (port)
    self->diagnostic_port = port;
  update_diagnostics (self);
}

static void
release_capture (NdWindow *self)
{
  if (self->framing_dialog)
    adw_dialog_force_close (g_steal_pointer (&self->framing_dialog));
  self->fill_window = FALSE;
  self->portal_node = 0;
  self->portal_source_type = 0;
  g_clear_object (&self->capture);
  self->video_only = FALSE;
  if (self->session)
    {
      g_signal_handlers_disconnect_by_data (self->session, self);
      xdp_session_close (self->session);
      g_clear_object (&self->session);
    }
  if (self->pulse)
    {
      nd_pulseaudio_unload (self->pulse);
      g_clear_object (&self->pulse);
    }
}

static guint
reconnect_delay_seconds (guint attempt)
{
  static const guint delays[] = { 2, 4, 8, 12, 15 };
  return delays[MIN (attempt > 0 ? attempt - 1 : 0, G_N_ELEMENTS (delays) - 1)];
}

static gchar *
route_identity_key (const NdRoute *route)
{
  return g_strdup_printf ("%s|%s|%s", route->protocol, route->interface, route->device);
}

static void render_multi_targets (NdWindow *self);
static gboolean primary_is_active (NdWindow *self);
static void stop_primary_only (NdWindow *self);
static void stop_all_extra_targets (NdWindow *self);
static gboolean schedule_primary_reconnect (NdWindow *self, gboolean native_mode);
static void launch_pending_extra_targets (NdWindow *self);
static void update_multi_cast_bar (NdWindow *self);
static void sync_receiver_targets (NdWindow *self);
static void begin_native (NdWindow *self, NdSink *target, NdSourceSpec *source, const gchar *cidr);

static gchar *
format_audio_device_label (const NdAudioDevice *dev)
{
  const gchar *icon = dev->is_monitor ? (dev->is_bluetooth ? "🎧" : "🔊") : "🎙️";
  const gchar *role = dev->is_monitor ?
    (dev->is_bluetooth ? _("Bluetooth · Output") : _("Output")) :
    (dev->is_bluetooth ? _("Bluetooth · Mic") : _("Input"));
  return g_strdup_printf ("%s %s (%s)", icon, dev->description, role);
}

/* Per-receiver dropdown (used in target config & add-receiver dialogs). */
static GtkStringList *
build_audio_dropdown_model (NdWindow *self, const gchar *current_id, guint *selected_out)
{
  GtkStringList *list = gtk_string_list_new (NULL);
  guint selected = 0;

  gtk_string_list_append (list, _("📺 Receiver audio (system apps)"));
  gtk_string_list_append (list, _("🔇 No audio on this receiver (video only)"));
  if (g_strcmp0 (current_id, "none") == 0)
    selected = 1;

  if (self->audio_devices)
    {
      for (guint i = 0; i < self->audio_devices->len; i++)
        {
          const NdAudioDevice *dev = g_ptr_array_index (self->audio_devices, i);
          g_autofree gchar *label = format_audio_device_label (dev);
          if (current_id && g_str_equal (dev->id, current_id))
            selected = i + 2;
          gtk_string_list_append (list, label);
        }
    }
  if (selected_out)
    *selected_out = selected;
  return list;
}

static const gchar *
audio_id_for_dropdown_index (NdWindow *self, guint index)
{
  if (index == 0)
    return "default";
  if (index == 1)
    return "none";
  if (self->audio_devices && index - 2 < self->audio_devices->len)
    {
      const NdAudioDevice *dev = g_ptr_array_index (self->audio_devices, index - 2);
      return dev->id;
    }
  return "default";
}

/* Main setup input dropdown: System apps or a microphone (never lists speakers
 * as an "input", avoiding confusion with local audio outputs). */
static GtkStringList *
build_audio_input_dropdown_model (NdWindow *self, const gchar *current_id, guint *selected_out)
{
  GtkStringList *list = gtk_string_list_new (NULL);
  guint selected = 0;
  guint idx = 1;

  gtk_string_list_append (list, _("🎵 Capture: System audio (applications)"));
  if (self->audio_devices)
    {
      for (guint i = 0; i < self->audio_devices->len; i++)
        {
          const NdAudioDevice *dev = g_ptr_array_index (self->audio_devices, i);
          if (dev->is_monitor)
            continue;
          g_autofree gchar *label = g_strdup_printf (_("🎙️ Capture: %s"), dev->description);
          if (current_id && g_str_equal (dev->id, current_id))
            selected = idx;
          gtk_string_list_append (list, label);
          idx++;
        }
    }
  if (selected_out)
    *selected_out = selected;
  return list;
}

static const gchar *
audio_input_id_for_index (NdWindow *self, guint index)
{
  if (index == 0 || !self->audio_devices)
    return "default";
  guint cur = 1;
  for (guint i = 0; i < self->audio_devices->len; i++)
    {
      const NdAudioDevice *dev = g_ptr_array_index (self->audio_devices, i);
      if (dev->is_monitor)
        continue;
      if (cur == index)
        return dev->id;
      cur++;
    }
  return "default";
}

static gchar *
audio_label_for_id (NdWindow *self, const gchar *id)
{
  if (!id || !*id || g_str_equal (id, "default"))
    return g_strdup (_("Default audio"));
  if (g_str_equal (id, "none"))
    return g_strdup (_("Muted"));
  if (g_str_has_prefix (id, "sink:gnomecast_multi_audio"))
    return g_strdup (_("Multi-output audio"));
  if (g_str_has_prefix (id, "sink:gnomecast_tv_audio"))
    return g_strdup (_("Isolated TV audio"));
  if (self->audio_devices)
    {
      for (guint i = 0; i < self->audio_devices->len; i++)
        {
          const NdAudioDevice *dev = g_ptr_array_index (self->audio_devices, i);
          if (g_str_equal (dev->id, id))
            return format_audio_device_label (dev);
        }
    }
  return g_strdup (id);
}

static gchar *
apply_local_audio_routing (NdWindow *self)
{
  if (!self->audio_router || !self->audio_devices || self->audio_devices->len == 0)
    return NULL;
  if (!self->system_audio || !gtk_check_button_get_active (self->system_audio))
    return NULL;

  g_autoptr(GPtrArray) sinks = g_ptr_array_new ();
  for (guint i = 0; i < self->audio_devices->len; i++)
    {
      const NdAudioDevice *dev = g_ptr_array_index (self->audio_devices, i);
      if (!dev->is_monitor || !g_str_has_prefix (dev->id, "sink:"))
        continue;
      const gchar *sname = dev->id + 5;
      if (self->selected_local_sinks && g_hash_table_contains (self->selected_local_sinks, sname))
        g_ptr_array_add (sinks, (gpointer) sname);
    }
  g_ptr_array_add (sinks, NULL);
  return nd_audio_router_apply (self->audio_router,
                                (const gchar *const *) sinks->pdata,
                                self->audio_to_receiver);
}

static gchar *
selected_primary_audio_device (NdWindow *self, const gchar *routed_sink)
{
  if (!self->system_audio || !gtk_check_button_get_active (self->system_audio))
    return g_strdup ("none");
  if (!self->audio_to_receiver)
    return g_strdup ("none");
  if (self->audio_source_choice)
    {
      guint idx = gtk_drop_down_get_selected (self->audio_source_choice);
      if (idx != GTK_INVALID_LIST_POSITION && idx > 0)
        return g_strdup (audio_input_id_for_index (self, idx));
    }
  if (routed_sink && *routed_sink)
    return g_strdup_printf ("sink:%s", routed_sink);
  return g_strdup ("default");
}

static void render_audio_outputs_list (NdWindow *self, GtkListBox *list, gboolean include_receiver, gboolean live_apply);

static void
receiver_audio_toggled (GtkCheckButton *check, NdWindow *self)
{
  self->audio_to_receiver = gtk_check_button_get_active (check);
  if (self->audio_source_choice)
    gtk_widget_set_visible (GTK_WIDGET (self->audio_source_choice), self->audio_to_receiver);
}

static void
local_audio_output_toggled (GtkCheckButton *check, NdWindow *self)
{
  const gchar *sname = g_object_get_data (G_OBJECT (check), "sink-name");
  gboolean live = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (check), "live-apply"));
  if (!sname || !self->selected_local_sinks)
    return;
  if (gtk_check_button_get_active (check))
    g_hash_table_add (self->selected_local_sinks, g_strdup (sname));
  else
    g_hash_table_remove (self->selected_local_sinks, sname);
  if (live)
    {
      g_autofree gchar *routed = apply_local_audio_routing (self);
      (void) routed;
      if (self->audio_outputs_list)
        render_audio_outputs_list (self, self->audio_outputs_list, TRUE, FALSE);
    }
}

static void
render_audio_outputs_list (NdWindow *self, GtkListBox *list, gboolean include_receiver, gboolean live_apply)
{
  if (!list)
    return;
  GtkListBoxRow *old;
  while ((old = gtk_list_box_get_row_at_index (list, 0)))
    gtk_list_box_remove (list, GTK_WIDGET (old));

  if (include_receiver)
    {
      GtkWidget *row = adw_action_row_new ();
      adw_preferences_row_set_use_markup (ADW_PREFERENCES_ROW (row), FALSE);
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row),
                                     _("📺 Video receiver (TV, Xbox, AirPlay, Miracast)"));
      adw_action_row_set_subtitle (ADW_ACTION_ROW (row),
                                   _("Send audio to the remote screen (uncheck for video only)"));
      GtkWidget *cb = gtk_check_button_new ();
      gtk_widget_set_valign (cb, GTK_ALIGN_CENTER);
      gtk_check_button_set_active (GTK_CHECK_BUTTON (cb), self->audio_to_receiver);
      g_signal_connect_object (cb, "toggled", G_CALLBACK (receiver_audio_toggled), self, 0);
      adw_action_row_add_prefix (ADW_ACTION_ROW (row), cb);
      adw_action_row_set_activatable_widget (ADW_ACTION_ROW (row), cb);
      gtk_list_box_append (list, row);
    }

  if (self->audio_devices)
    {
      for (guint i = 0; i < self->audio_devices->len; i++)
        {
          const NdAudioDevice *dev = g_ptr_array_index (self->audio_devices, i);
          if (!dev->is_monitor || !g_str_has_prefix (dev->id, "sink:"))
            continue;
          const gchar *sname = dev->id + 5;
          GtkWidget *row = adw_action_row_new ();
          adw_preferences_row_set_use_markup (ADW_PREFERENCES_ROW (row), FALSE);
          g_autofree gchar *title = g_strdup_printf ("%s %s",
                                                     dev->is_bluetooth ? "🎧" : "🔊",
                                                     dev->description);
          adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), title);
          adw_action_row_set_subtitle (ADW_ACTION_ROW (row),
                                       dev->is_bluetooth ? _("Bluetooth audio output") :
                                       _("Local PC audio output"));
          GtkWidget *cb = gtk_check_button_new ();
          gtk_widget_set_valign (cb, GTK_ALIGN_CENTER);
          gtk_check_button_set_active (GTK_CHECK_BUTTON (cb),
                                       self->selected_local_sinks &&
                                       g_hash_table_contains (self->selected_local_sinks, sname));
          g_object_set_data_full (G_OBJECT (cb), "sink-name", g_strdup (sname), g_free);
          g_object_set_data (G_OBJECT (cb), "live-apply", GINT_TO_POINTER (live_apply));
          g_signal_connect_object (cb, "toggled", G_CALLBACK (local_audio_output_toggled), self, 0);
          adw_action_row_add_prefix (ADW_ACTION_ROW (row), cb);
          adw_action_row_set_activatable_widget (ADW_ACTION_ROW (row), cb);
          gtk_list_box_append (list, row);
        }
    }
}

static void
audio_outputs_dialog_closed (AdwDialog *dialog, NdWindow *self)
{
  if (self->audio_outputs_dialog == dialog)
    self->audio_outputs_dialog = NULL;
}

static void
app_tv_switch_toggled (GtkSwitch *sw, GParamSpec *pspec, NdWindow *self)
{
  guint32 idx = GPOINTER_TO_UINT (g_object_get_data (G_OBJECT (sw), "sink-input-idx"));
  gboolean to_tv = gtk_switch_get_active (sw);
  nd_audio_router_move_app (self->audio_router, idx, to_tv);
}

static void
populate_app_routing_list (NdWindow *self, GtkListBox *apps_list)
{
  if (!apps_list)
    return;
  GtkListBoxRow *old;
  while ((old = gtk_list_box_get_row_at_index (apps_list, 0)))
    gtk_list_box_remove (apps_list, GTK_WIDGET (old));

  g_autoptr(GPtrArray) apps = nd_audio_router_list_apps (self->audio_router);
  if (!apps || apps->len == 0)
    {
      GtkWidget *row = adw_action_row_new ();
      adw_preferences_row_set_use_markup (ADW_PREFERENCES_ROW (row), FALSE);
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), _("No active audio apps"));
      adw_action_row_set_subtitle (ADW_ACTION_ROW (row),
                                   _("Start playing a video or music, then click Refresh."));
      gtk_list_box_append (apps_list, row);
      return;
    }

  for (guint i = 0; i < apps->len; i++)
    {
      const NdAudioAppStream *s = g_ptr_array_index (apps, i);
      GtkWidget *row = adw_action_row_new ();
      adw_preferences_row_set_use_markup (ADW_PREFERENCES_ROW (row), FALSE);
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), s->app_name);
      if (s->media_name)
        adw_action_row_set_subtitle (ADW_ACTION_ROW (row), s->media_name);
      else
        adw_action_row_set_subtitle (ADW_ACTION_ROW (row),
                                     s->on_tv_sink ? _("TV only (silent on PC)") : _("PC speakers / Bluetooth"));
      GtkWidget *sw = gtk_switch_new ();
      gtk_widget_set_valign (sw, GTK_ALIGN_CENTER);
      gtk_switch_set_active (GTK_SWITCH (sw), s->on_tv_sink);
      gtk_widget_set_tooltip_text (sw, _("ON = TV only · OFF = PC"));
      g_object_set_data (G_OBJECT (sw), "sink-input-idx", GUINT_TO_POINTER (s->index));
      g_signal_connect_object (sw, "notify::active", G_CALLBACK (app_tv_switch_toggled), self, 0);
      adw_action_row_add_suffix (ADW_ACTION_ROW (row), sw);
      adw_action_row_set_activatable_widget (ADW_ACTION_ROW (row), sw);
      gtk_list_box_append (apps_list, row);
    }
}

static void
refresh_app_routing_clicked (GtkButton *btn, NdWindow *self)
{
  GtkListBox *apps_list = g_object_get_data (G_OBJECT (btn), "apps-list");
  populate_app_routing_list (self, apps_list);
}

static void
show_audio_outputs_dialog (NdWindow *self)
{
  if (self->audio_outputs_dialog)
    return;
  AdwDialog *dialog = adw_dialog_new ();
  adw_dialog_set_title (dialog, _("Local audio outputs"));
  adw_dialog_set_content_width (dialog, 420);
  adw_dialog_set_content_height (dialog, 460);
  self->audio_outputs_dialog = dialog;
  g_signal_connect_object (dialog, "closed", G_CALLBACK (audio_outputs_dialog_closed), self, 0);

  GtkWidget *toolbar = adw_toolbar_view_new ();
  adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (toolbar), adw_header_bar_new ());

  GtkWidget *outer = gtk_box_new (GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_top (outer, 12);
  gtk_widget_set_margin_bottom (outer, 12);
  gtk_widget_set_margin_start (outer, 12);
  gtk_widget_set_margin_end (outer, 12);

  GtkWidget *desc = gtk_label_new (
    _("Select one or more local outputs (PC speakers, Bluetooth…) to play audio simultaneously. Uncheck all to isolate the cast audio on the TV while keeping your PC free for music."));
  gtk_label_set_wrap (GTK_LABEL (desc), TRUE);
  gtk_label_set_xalign (GTK_LABEL (desc), 0);
  gtk_widget_add_css_class (desc, "dim-label");
  gtk_box_append (GTK_BOX (outer), desc);

  GtkWidget *list = gtk_list_box_new ();
  gtk_list_box_set_selection_mode (GTK_LIST_BOX (list), GTK_SELECTION_NONE);
  gtk_widget_add_css_class (list, "boxed-list");
  render_audio_outputs_list (self, GTK_LIST_BOX (list), FALSE, TRUE);
  gtk_box_append (GTK_BOX (outer), list);

  if (nd_audio_router_has_tv_sink (self->audio_router))
    {
      GtkWidget *hdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
      GtkWidget *apps_lbl = gtk_label_new (_("Applications → TV only"));
      gtk_label_set_xalign (GTK_LABEL (apps_lbl), 0);
      gtk_widget_set_hexpand (apps_lbl, TRUE);
      gtk_widget_add_css_class (apps_lbl, "heading");
      gtk_box_append (GTK_BOX (hdr), apps_lbl);

      GtkWidget *ref_btn = gtk_button_new_from_icon_name ("view-refresh-symbolic");
      gtk_widget_add_css_class (ref_btn, "flat");
      gtk_widget_set_tooltip_text (ref_btn, _("Refresh active audio apps"));
      gtk_box_append (GTK_BOX (hdr), ref_btn);
      gtk_box_append (GTK_BOX (outer), hdr);

      GtkWidget *apps_desc = gtk_label_new (
        _("Toggle ON to send an app exclusively to the TV (0% on PC even at 100% volume). Toggle OFF to play it on your PC (e.g. music)."));
      gtk_label_set_wrap (GTK_LABEL (apps_desc), TRUE);
      gtk_label_set_xalign (GTK_LABEL (apps_desc), 0);
      gtk_widget_add_css_class (apps_desc, "dim-label");
      gtk_box_append (GTK_BOX (outer), apps_desc);

      GtkWidget *apps_list = gtk_list_box_new ();
      gtk_list_box_set_selection_mode (GTK_LIST_BOX (apps_list), GTK_SELECTION_NONE);
      gtk_widget_add_css_class (apps_list, "boxed-list");
      g_object_set_data (G_OBJECT (ref_btn), "apps-list", apps_list);
      g_signal_connect_object (ref_btn, "clicked", G_CALLBACK (refresh_app_routing_clicked), self, 0);
      populate_app_routing_list (self, GTK_LIST_BOX (apps_list));
      gtk_box_append (GTK_BOX (outer), apps_list);
    }

  GtkWidget *scroll = gtk_scrolled_window_new ();
  gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll),
                                  GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll), outer);
  adw_toolbar_view_set_content (ADW_TOOLBAR_VIEW (toolbar), scroll);
  adw_dialog_set_child (dialog, toolbar);
  adw_dialog_present (dialog, GTK_WIDGET (self));
}

static void
audio_devices_listed_cb (GObject *source, GAsyncResult *res, gpointer data)
{
  g_autoptr(GError) error = NULL;
  g_autoptr(GPtrArray) devices = nd_pulseaudio_list_devices_finish (res, &error);
  GWeakRef *ref = data;
  g_autoptr(NdWindow) self = g_weak_ref_get (ref);
  g_weak_ref_clear (ref);
  g_free (ref);
  if (!self || !devices)
    return;

  g_autofree gchar *previous = g_strdup (self->audio_source_choice ?
    audio_input_id_for_index (self, gtk_drop_down_get_selected (self->audio_source_choice)) :
    "default");
  g_clear_pointer (&self->audio_devices, g_ptr_array_unref);
  self->audio_devices = g_steal_pointer (&devices);

  if (!self->local_sinks_initialized && self->selected_local_sinks)
    {
      for (guint i = 0; i < self->audio_devices->len; i++)
        {
          const NdAudioDevice *dev = g_ptr_array_index (self->audio_devices, i);
          if (dev->is_monitor && dev->is_default && g_str_has_prefix (dev->id, "sink:"))
            g_hash_table_add (self->selected_local_sinks, g_strdup (dev->id + 5));
        }
      self->local_sinks_initialized = TRUE;
    }

  render_audio_outputs_list (self, self->audio_outputs_list, TRUE, FALSE);

  guint selected = 0;
  g_autoptr(GtkStringList) model = build_audio_input_dropdown_model (self, previous, &selected);
  gtk_drop_down_set_model (self->audio_source_choice, G_LIST_MODEL (model));
  gtk_drop_down_set_selected (self->audio_source_choice, selected);
  gtk_widget_set_visible (GTK_WIDGET (self->audio_source_choice), self->audio_to_receiver);
}

static void
refresh_audio_devices (NdWindow *self)
{
  if (self->audio_list_cancellable)
    {
      g_cancellable_cancel (self->audio_list_cancellable);
      g_clear_object (&self->audio_list_cancellable);
    }
  self->audio_list_cancellable = g_cancellable_new ();
  GWeakRef *ref = g_new0 (GWeakRef, 1);
  g_weak_ref_init (ref, self);
  nd_pulseaudio_list_devices_async (self->audio_list_cancellable, audio_devices_listed_cb, ref);
}

static void
set_native_discovery (NdWindow *self, gboolean enabled)
{
  gboolean current;
  g_object_get (self->meta_provider, "discover", &current, NULL);
  if (current != enabled)
    g_object_set (self->meta_provider, "discover", enabled, NULL);
}

static gboolean
set_peer_ipv4 (NdSink *target, const gchar *cidr)
{
#ifdef ND_TEST_P2P_TIMEOUT
  if (ND_IS_DUMMY_WFD_SINK (target))
    {
      if (cidr && !nd_wfd_p2p_ipv4_valid (cidr))
        return FALSE;
      g_object_set_data_full (G_OBJECT (target), "nd-test-ipv4", g_strdup (cidr), g_free);
      return TRUE;
    }
#endif
  return ND_IS_WFD_P2P_SINK (target) &&
         nd_wfd_p2p_sink_set_ipv4 (ND_WFD_P2P_SINK (target), cidr);
}

/* The sink validates the radio and resolves ambiguity. Never substitute
 * the management device, the IP interface or a previous session's group. */
static void
update_group_labels (NdWindow *self)
{
  g_autofree gchar *pattern = NULL;
  g_autofree gchar *group = NULL;
  g_autofree gchar *text = NULL;
  NdSink *target = self->ipv4_target;
  if (target && g_object_class_find_property (G_OBJECT_GET_CLASS (target), "p2p-pattern"))
    {
      g_object_get (target, "p2p-pattern", &pattern, NULL);
      if (target == self->stream_sink &&
          g_object_class_find_property (G_OBJECT_GET_CLASS (target), "p2p-group"))
        g_object_get (target, "p2p-group", &group, NULL);
      text = g_strdup_printf ("%s · %s\n%s · %s",
                              _("Wi-Fi Direct group"), group && *group ? group : _("Unknown or ambiguous"),
                              _("nftables pattern"), pattern && *pattern ? pattern : _("Unavailable"));
    }
  GtkLabel *labels[] = { self->connect_p2p_group, self->stream_p2p_group };
  for (guint i = 0; i < G_N_ELEMENTS (labels); i++)
    {
      const gchar *value = text ? text : "";
      if (!g_str_equal (gtk_label_get_text (labels[i]), value))
        gtk_label_set_text (labels[i], value);
      gtk_widget_set_visible (GTK_WIDGET (labels[i]), text != NULL);
    }
}

static void show_position (NdWindow *self);

static void
clear_native_position (NdWindow *self)
{
  g_clear_handle_id (&self->seek_timer, g_source_remove);
  self->position_ms = self->duration_ms = -1;
  self->seek_unavailable = NULL;
  self->seekable = self->seeking = FALSE;
  gtk_widget_set_visible (self->position_box, FALSE);
  gtk_widget_set_visible (GTK_WIDGET (self->control_status), FALSE);
  gtk_widget_set_sensitive (GTK_WIDGET (self->file_pause), TRUE);
}

static void
free_weak_ref (gpointer data)
{
  GWeakRef *ref = data;
  g_weak_ref_clear (ref);
  g_free (ref);
}

static void
power_profile_held_cb (GObject *source, GAsyncResult *res, gpointer data)
{
  g_autoptr(GError) error = NULL;
  g_autoptr(GVariant) reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (source), res, &error);
  GWeakRef *ref = data;
  if (!reply)
    {
      free_weak_ref (ref);
      return;
    }
  guint32 cookie = 0;
  g_variant_get (reply, "(u)", &cookie);
  g_autoptr(NdWindow) self = g_weak_ref_get (ref);
  free_weak_ref (ref);
  if (!self || self->user_stopping || !self->power_cancellable ||
      g_cancellable_is_cancelled (self->power_cancellable))
    {
      g_dbus_connection_call (G_DBUS_CONNECTION (source),
                              "net.hadess.PowerProfiles",
                              "/net/hadess/PowerProfiles",
                              "net.hadess.PowerProfiles",
                              "ReleaseProfile",
                              g_variant_new ("(u)", cookie),
                              NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL, NULL);
      return;
    }
  self->power_profile_cookie = cookie;
  self->power_profile_held = TRUE;
}

static void
power_bus_ready_cb (GObject *source, GAsyncResult *res, gpointer data)
{
  g_autoptr(GError) error = NULL;
  g_autoptr(GDBusConnection) bus = g_bus_get_finish (res, &error);
  GWeakRef *ref = data;
  g_autoptr(NdWindow) self = g_weak_ref_get (ref);
  if (!bus || !self || self->user_stopping || !self->power_cancellable ||
      g_cancellable_is_cancelled (self->power_cancellable))
    {
      free_weak_ref (ref);
      return;
    }
  g_dbus_connection_call (bus,
                          "net.hadess.PowerProfiles",
                          "/net/hadess/PowerProfiles",
                          "net.hadess.PowerProfiles",
                          "HoldProfile",
                          g_variant_new ("(sss)", "performance",
                                         "Active media streaming in Gnomecast",
                                         ND_APPLICATION_ID),
                          G_VARIANT_TYPE ("(u)"),
                          G_DBUS_CALL_FLAGS_NONE, 2000,
                          self->power_cancellable,
                          power_profile_held_cb, ref);
}

static void
acquire_cast_power (NdWindow *self)
{
  GtkApplication *app = gtk_window_get_application (GTK_WINDOW (self));
  if (app && !self->inhibit_cookie)
    self->inhibit_cookie = gtk_application_inhibit (app, GTK_WINDOW (self),
                                                    GTK_APPLICATION_INHIBIT_IDLE |
                                                    GTK_APPLICATION_INHIBIT_SUSPEND,
                                                    _("Casting media to a remote display"));
  if (!self->economy && !self->power_profile_held && !self->power_cancellable)
    {
      self->power_cancellable = g_cancellable_new ();
      GWeakRef *ref = g_new0 (GWeakRef, 1);
      g_weak_ref_init (ref, self);
      g_bus_get (G_BUS_TYPE_SYSTEM, self->power_cancellable, power_bus_ready_cb, ref);
    }
}

static void
release_cast_power (NdWindow *self)
{
  if (self->power_cancellable)
    {
      g_cancellable_cancel (self->power_cancellable);
      g_clear_object (&self->power_cancellable);
    }
  if (self->power_profile_held)
    {
      guint32 cookie = self->power_profile_cookie;
      self->power_profile_held = FALSE;
      self->power_profile_cookie = 0;
      g_autoptr(GDBusConnection) bus = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, NULL);
      if (bus)
        g_dbus_connection_call (bus,
                                "net.hadess.PowerProfiles",
                                "/net/hadess/PowerProfiles",
                                "net.hadess.PowerProfiles",
                                "ReleaseProfile",
                                g_variant_new ("(u)", cookie),
                                NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL, NULL);
    }
  if (self->inhibit_cookie)
    {
      GtkApplication *app = gtk_window_get_application (GTK_WINDOW (self));
      if (app)
        gtk_application_uninhibit (app, self->inhibit_cookie);
      self->inhibit_cookie = 0;
    }
}

static void
notify_shell_keepalive (gboolean enable)
{
  g_autoptr(GDBusConnection) bus = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
  if (!bus)
    return;
  g_dbus_connection_call (bus,
                          "org.gnome.NetworkDisplays.KeepAlive",
                          "/org/gnome/NetworkDisplays/KeepAlive",
                          "org.gnome.NetworkDisplays.KeepAlive",
                          enable ? "StartKeepAlive" : "StopKeepAlive",
                          NULL, NULL,
                          G_DBUS_CALL_FLAGS_NO_AUTO_START,
                          500, NULL, NULL, NULL);
}

static void
stop_cast (NdWindow *self)
{
  release_cast_power (self);
  notify_shell_keepalive (FALSE);
  if (self->audio_outputs_dialog)
    adw_dialog_force_close (g_steal_pointer (&self->audio_outputs_dialog));
  nd_audio_router_restore (self->audio_router);
  g_clear_handle_id (&self->reconnect_timer, g_source_remove);
  self->reconnect_attempts = 0;
  self->primary_was_streaming = FALSE;
  g_clear_object (&self->native_reconnect_target);
  stop_all_extra_targets (self);
  self->p2p_started = self->p2p_expires = 0;
  self->p2p_playing = FALSE;
  self->p2p_step = NULL;
  clear_diagnostics_timer (self);
  g_clear_pointer (&self->desktop_route, nd_route_free);
  g_clear_handle_id (&self->file_drain, g_source_remove);
  gtk_widget_set_visible (GTK_WIDGET (self->queue_edit), FALSE);
  gtk_widget_set_visible (self->p2p_help, FALSE);
  if (self->stream_sink)
    {
      g_clear_signal_handler (&self->phase_handler, self->stream_sink);
      g_clear_signal_handler (&self->state_handler, self->stream_sink);
    }
  if (self->file_stream)
    {
      clear_native_position (self);
      g_signal_handlers_disconnect_by_data (self->file_stream, self);
      /* Release backpressure before tearing down the WFD consumer. */
      nd_file_stream_stop (self->file_stream);
    }
  self->paused = FALSE;
  gtk_widget_set_visible (GTK_WIDGET (self->control_status), FALSE);
  gtk_widget_set_sensitive (GTK_WIDGET (self->file_pause), TRUE);
  gtk_button_set_label (self->file_pause, _("Pause"));
  gtk_widget_set_visible (GTK_WIDGET (self->file_pause), FALSE);
  gtk_label_set_text (self->stream_state_label, "");
  g_ptr_array_set_size (self->sink_property_bindings, 0);
  if (self->ipv4_target)
    {
      g_clear_signal_handler (&self->group_handler, self->ipv4_target);
      g_clear_signal_handler (&self->pattern_handler, self->ipv4_target);
    }
  nd_cast_session_stop (self->cast);
  if (self->ipv4_dialog)
    adw_dialog_force_close (g_steal_pointer (&self->ipv4_dialog));
  if (self->ipv4_target)
    {
      set_peer_ipv4 (self->ipv4_target, NULL);
      g_clear_object (&self->ipv4_target);
      update_group_labels (self);
    }
  g_clear_object (&self->file_stream);
  g_clear_object (&self->stream_sink);
  release_capture (self);
  g_list_store_remove_all (self->connect_sink_list_model);
  g_list_store_remove_all (self->stream_sink_list_model);
  g_list_store_remove_all (self->error_sink_list_model);
  gtk_stack_set_visible_child_name (self->step_stack, "find");
  set_native_discovery (self, TRUE);
}

static const gchar *
connection_error_detail (NdSink *sink)
{
  g_autofree gchar *zone = NULL;
  g_autofree gchar *reason = NULL;
  g_object_get (sink, "missing-firewall-zone", &zone, NULL);
  if (g_object_class_find_property (G_OBJECT_GET_CLASS (sink), "p2p-error"))
    g_object_get (sink, "p2p-error", &reason, NULL);
  if (g_strcmp0 (reason, "firewall-timeout") == 0)
    return _("The firewall check timed out. Ask an administrator to check firewalld and the system bus. No settings were changed.");
  if (g_strcmp0 (reason, "firewall-denied") == 0)
    return _("The firewall check was denied. Ask an administrator to verify read access to firewalld. Keep protections enabled.");
  if (zone)
    return g_str_equal (zone, "firewalld-check-failed") ?
      _("The firewall service did not respond in time or denied the check. Try again later. No settings were changed.") :
      _("The P2P-WiFi-Display zone is missing. Ask the administrator to check the Wi-Fi Direct configuration.");
  if (g_strcmp0 (reason, "activation-denied") == 0)
    return _("NetworkManager denied Wi-Fi Direct activation. Check your network permissions and try again.");
  if (g_strcmp0 (reason, "supplicant-timeout") == 0)
    return _("Wi-Fi Direct pairing timed out before an IP address was assigned. Check the receiver’s screen mirroring mode.");
  if (g_strcmp0 (reason, "config-failed") == 0)
    return _("Wi-Fi Direct setup stopped before IP configuration. On Fire TV, reopen display mirroring, refresh the list and try again.");
  if (g_strcmp0 (reason, "ip-failed") == 0)
    return _("NetworkManager reported an IP configuration failure. Reopen display mirroring and check the connection details.");
  if (g_strcmp0 (reason, "server") == 0)
    return _("The Miracast server could not start. Close other screen sharing sessions and try again.");
  if (g_strcmp0 (reason, "disconnected") == 0)
    return _("The Wi-Fi Direct connection was lost. Reopen screen mirroring on the receiver, then select it again.");
  if (g_strcmp0 (reason, "peer") == 0)
    return _("The Wi-Fi Direct receiver changed or disappeared. Refresh the list and select it again.");
  if (g_strcmp0 (reason, "activation") == 0)
    return _("Wi-Fi Direct could not connect. Check Wi-Fi and refresh the list. On Fire TV, keep the display mirroring screen open.");
  return NULL;
}

static const gchar *
pairing_phase (NdSink *sink)
{
  g_autofree gchar *phase = NULL;
  if (g_object_class_find_property (G_OBJECT_GET_CLASS (sink), "p2p-phase"))
    g_object_get (sink, "p2p-phase", &phase, NULL);
  if (g_strcmp0 (phase, "authorization") == 0)
    return _("Waiting for network authorization…");
  if (g_strcmp0 (phase, "prepare") == 0)
    return _("Preparing Wi-Fi Direct…");
  if (g_strcmp0 (phase, "config") == 0)
    return _("Pairing via Wi-Fi Direct…");
  if (g_strcmp0 (phase, "ip-config") == 0)
    return _("Waiting for an IP address…");
  if (g_strcmp0 (phase, "ip-check") == 0)
    return _("Checking the IP connection…");
  if (g_strcmp0 (phase, "activated") == 0)
    return _("Starting the RTSP server…");
  return _("Making P2P connection");
}

static const gchar *
p2p_timeout_reason (NdWindow *self)
{
  if (self->p2p_stage == P2P_RTSP)
    return _("Local RTSP deadline reached. Reopen display mirroring on the receiver and try again.");
  if (self->p2p_stage == P2P_IP)
    return _("Local IP configuration deadline reached. Check the Wi-Fi Direct connection in NetworkManager.");
  return _("Wi-Fi Direct connection timed out. Local pairing deadline reached. On Fire TV, keep display mirroring open and refresh the list.");
}

/* Local messages, elapsed time and validated group details. No device names,
 * network addresses, remote error strings or portal identifiers. */
static void
record_p2p_result (NdWindow *self, const gchar *reason)
{
  if (!self->p2p_started || gtk_widget_get_visible (GTK_WIDGET (self->p2p_report)))
    return;
  gint64 seconds = (g_get_monotonic_time () - self->p2p_started) / G_USEC_PER_SEC;
  g_autofree gchar *report = g_strdup_printf ("Miracast · %02" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT " · %s\n%s",
                                               seconds / 60, seconds % 60,
                                               self->p2p_step ? self->p2p_step : _("Making P2P connection"),
                                               reason);
  update_group_labels (self);
  const gchar *names = gtk_label_get_text (self->connect_p2p_group);
  g_autofree gchar *full = *names ? g_strconcat (report, "\n", names, NULL) : NULL;
  gtk_label_set_text (self->p2p_report, full ? full : report);
  gtk_widget_set_visible (GTK_WIDGET (self->p2p_report), TRUE);
}

static void
clear_p2p_result (NdWindow *self)
{
  gtk_label_set_text (self->error_diagnostics, "");
  gtk_label_set_text (self->p2p_report, "");
  gtk_widget_set_visible (GTK_WIDGET (self->p2p_report), FALSE);
}

static void update_p2p_deadline (NdWindow *self, NdSink *sink, NdSinkState state, guint64 generation);

static void
sync_sink_state (NdWindow *self, NdSink *sink, guint64 generation)
{
  NdSinkState state;

  if (self->diagnostic_timer)
    update_diagnostics (self);
  g_object_get (sink, "state", &state, NULL);
  g_debug ("Streaming sink state %d", state);
  gboolean p2p = g_object_class_find_property (G_OBJECT_GET_CLASS (sink), "p2p-phase") != NULL;
  if (p2p)
    update_p2p_deadline (self, sink, state, generation);
  gtk_widget_set_visible (self->p2p_help, p2p &&
                          (state == ND_SINK_STATE_ENSURE_FIREWALL || state == ND_SINK_STATE_WAIT_P2P ||
                           state == ND_SINK_STATE_WAIT_SOCKET || state == ND_SINK_STATE_WAIT_STREAMING));

  switch (state)
    {
    case ND_SINK_STATE_ENSURE_FIREWALL:
    case ND_SINK_STATE_WAIT_P2P:
    case ND_SINK_STATE_WAIT_SOCKET:
    case ND_SINK_STATE_WAIT_STREAMING:
      {
        const gchar *step;
        if (state == ND_SINK_STATE_ENSURE_FIREWALL)
          step = _("Checking the Wi-Fi Direct firewall zone…");
        else if (state == ND_SINK_STATE_WAIT_P2P)
          step = pairing_phase (sink);
        else if (state == ND_SINK_STATE_WAIT_SOCKET)
          step = p2p ? _("Waiting for the RTSP connection…") : _("Establishing connection to sink");
        else
          step = p2p ? _("Negotiating Miracast playback…") : _("Starting to stream");
        if (p2p)
          self->p2p_step = step;
        gtk_label_set_text (self->connect_state_label, step);
        gtk_stack_set_visible_child_name (self->step_stack, "connect");
      }
      break;

    case ND_SINK_STATE_STREAMING:
      if (p2p)
        {
          self->p2p_playing = TRUE;
          self->p2p_expires = 0;
          self->p2p_step = _("Miracast playback");
        }
      if (!self->file_stream && !self->test_pattern)
        {
          self->primary_was_streaming = TRUE;
          self->reconnect_attempts = 0;
          g_clear_handle_id (&self->reconnect_timer, g_source_remove);
        }
      g_clear_handle_id (&self->transport_timeout, g_source_remove);
      if (self->video_only)
        gtk_label_set_text (self->stream_state_label, _("Live · No system audio"));
      else if (self->file_stream && !self->file_drain)
        {
          gtk_widget_set_visible (self->position_box, TRUE);
          if (!self->seek_timer)
            show_position (self);
          gtk_widget_set_visible (GTK_WIDGET (self->queue_edit), !self->test_file);
          gtk_widget_set_visible (GTK_WIDGET (self->file_pause), TRUE);
          gtk_label_set_text (self->stream_state_label, self->paused ? _("Paused") : _("Miracast · File"));
        }
      else
        gtk_label_set_text (self->stream_state_label, "");
      g_list_store_remove_all (self->connect_sink_list_model);
      g_list_store_remove_all (self->stream_sink_list_model);
      g_list_store_remove_all (self->error_sink_list_model);

      g_list_store_append (self->stream_sink_list_model, self->stream_sink);
      render_multi_targets (self);

      gtk_stack_set_visible_child_name (self->step_stack, "stream");
      break;

    case ND_SINK_STATE_ERROR:
      if (!self->file_stream && !self->test_pattern && !self->user_stopping &&
          self->session && self->native_reconnect_target &&
          (self->primary_was_streaming || self->reconnect_attempts > 0) &&
          schedule_primary_reconnect (self, TRUE))
        return;
      g_clear_handle_id (&self->file_drain, g_source_remove);
      if (self->file_stream)
        {
          clear_native_position (self);
          g_signal_handlers_disconnect_by_data (self->file_stream, self);
        }
      clear_diagnostics_timer (self);
      release_capture (self);
      {
        const gchar *detail = connection_error_detail (sink);
        if (g_object_get_data (G_OBJECT (sink), "wfd-encoder-error"))
          {
            const gchar *advice = _("Miracast could not find a compatible H.264 encoder or progressive video mode. If available, install a GStreamer encoder supporting H.264 High Profile.");
            if (self->file_stream || self->test_pattern)
              gtk_label_set_text (self->error_diagnostics, advice);
            else
              {
                const gchar *retry = self->economy ?
                  _("Uncheck Economy to try Automatic.") :
                  _("Try Economy to target 720p.");
                g_autofree gchar *message = g_strdup_printf ("%s\n\n%s", advice, retry);
                gtk_label_set_text (self->error_diagnostics, message);
              }
          }
        else
          gtk_label_set_text (self->error_diagnostics,
                              _("Check the receiver and network interface. For Miracast, enable screen mirroring on the receiver."));
        if (p2p)
          {
            if (!self->p2p_step)
              self->p2p_step = pairing_phase (sink);
            record_p2p_result (self, detail ? detail : gtk_label_get_text (self->error_diagnostics));
            gtk_label_set_text (self->error_diagnostics, gtk_label_get_text (self->p2p_report));
            detail = NULL;
          }
        gtk_revealer_set_reveal_child (self->error_firewall_zone, detail != NULL);
        if (detail)
          gtk_label_set_text (self->firewall_detail, detail);
      }
      g_list_store_remove_all (self->connect_sink_list_model);
      g_list_store_remove_all (self->stream_sink_list_model);
      g_list_store_remove_all (self->error_sink_list_model);

      g_list_store_append (self->error_sink_list_model, self->stream_sink);

      gtk_stack_set_visible_child_name (self->step_stack, "error");
      set_native_discovery (self, TRUE);
      break;

    case ND_SINK_STATE_DISCONNECTED:
      if (!self->file_stream && !self->test_pattern && !self->user_stopping &&
          self->session && self->native_reconnect_target &&
          (self->primary_was_streaming || self->reconnect_attempts > 0) &&
          schedule_primary_reconnect (self, TRUE))
        return;
      if (self->extra_targets && self->extra_targets->len > 0)
        {
          stop_primary_only (self);
          return;
        }
      if (p2p && !self->p2p_playing)
        record_p2p_result (self, self->p2p_expires && g_get_monotonic_time () >= self->p2p_expires ?
                           p2p_timeout_reason (self) :
                           _("Miracast disconnected before playback started. Reopen display mirroring and try again."));
      stop_cast (self);
      return;
    }
}

typedef struct
{
  GWeakRef window;
  guint64 generation;
  guint32 node;
  guint32 source_type;
} CastRequest;

static CastRequest *
cast_request_new (NdWindow *self, guint64 generation)
{
  CastRequest *request = g_atomic_rc_box_new0 (CastRequest);
  g_weak_ref_init (&request->window, self);
  request->generation = generation;
  return request;
}

static void
clear_request (gpointer data)
{
  CastRequest *request = data;
  g_weak_ref_clear (&request->window);
}

static void
cast_request_free (CastRequest *request)
{
  g_atomic_rc_box_release_full (request, clear_request);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC (CastRequest, cast_request_free)

static NdWindow *
cast_request_window (CastRequest *request)
{
  NdWindow *self = g_weak_ref_get (&request->window);
  if (self && (!self->cast || !nd_cast_session_is_current (self->cast, request->generation)))
    g_clear_object (&self);
  return self;
}

static void
release_state_request (gpointer data, GClosure *closure)
{
  cast_request_free (data);
}

static gboolean
dispatch_group_change (gpointer data)
{
  g_autoptr(NdWindow) self = cast_request_window (data);
  if (self && self->ipv4_target)
    update_group_labels (self);
  return G_SOURCE_REMOVE;
}

static void
group_changed (NdSink *sink, GParamSpec *pspec, CastRequest *request)
{
  if (g_main_context_is_owner (g_main_context_default ()))
    dispatch_group_change (request);
  else
    g_idle_add_full (G_PRIORITY_DEFAULT, dispatch_group_change,
                     g_atomic_rc_box_acquire (request), (GDestroyNotify) cast_request_free);
}

static gboolean
dispatch_sink_state (gpointer data)
{
  g_autoptr(NdWindow) self = cast_request_window (data);
  if (self && self->stream_sink)
    sync_sink_state (self, self->stream_sink, ((CastRequest *) data)->generation);
  return G_SOURCE_REMOVE;
}

static void
sink_state_changed (NdSink *sink, GParamSpec *pspec, CastRequest *request)
{
  /* Do not dereference the weak GTK owner on a transport thread. */
  if (g_main_context_is_owner (g_main_context_default ()))
    dispatch_sink_state (request);
  else
    g_idle_add_full (G_PRIORITY_DEFAULT, dispatch_sink_state,
                     g_atomic_rc_box_acquire (request), (GDestroyNotify) cast_request_free);
}

/* The RTSP thread only sees its own generation's stream, never GTK. */
static GstElement *
file_video (NdFileStream *stream, NdSink *sink)
{
  return nd_file_stream_create_video (stream);
}

static GstElement *
file_audio (NdFileStream *stream, NdSink *sink)
{
  return nd_file_stream_create_audio (stream);
}

static void
file_failure (NdWindow *self, const gchar *message)
{
  stop_cast (self);
  AdwDialog *dialog = adw_alert_dialog_new (_("Miracast playback failed"), message);
  adw_alert_dialog_add_response (ADW_ALERT_DIALOG (dialog), "close", _("_Close"));
  adw_dialog_present (dialog, GTK_WIDGET (self));
}

static void start_native_file (NdWindow *self, NdSink *target, const gchar *cidr);

static gboolean
finish_drain (gpointer data)
{
  NdWindow *self = data;
  self->file_drain = 0;
  g_autoptr(GObject) target = self->stream_sink ? g_object_ref (G_OBJECT (self->stream_sink)) : NULL;
  /* Only a natural queue advance on this exact peer inherits the choice. */
  g_autofree gchar *cidr = NULL;
  if (target && target == G_OBJECT (self->ipv4_target) && ND_IS_WFD_P2P_SINK (target))
    cidr = g_strdup (nd_wfd_p2p_sink_get_ipv4 (ND_WFD_P2P_SINK (target)));
  stop_cast (self);
  if (target && !self->test_file && nd_media_queue_advance (self->queue))
    start_native_file (self, ND_SINK (target), cidr);
  return G_SOURCE_REMOVE;
}

static void
file_ended (NdFileStream *stream, NdWindow *self)
{
  if (stream != self->file_stream || self->file_drain)
    return;
  /* Producer EOS precedes encoder/muxer drain. Allow RTCP BYE to reach
   * the client before tearing down RTSP. A disconnect or explicit stop
   * cancels this deadline and cleans up immediately. */
  gtk_widget_set_visible (GTK_WIDGET (self->file_pause), FALSE);
  clear_native_position (self);
  self->file_drain = g_timeout_add (1500, finish_drain, self);
}

static void
file_error (NdFileStream *stream, const gchar *message, NdWindow *self)
{
  if (stream == self->file_stream)
    {
      const NdSubtitleChoice *choice = nd_source_spec_get_subtitle (nd_cast_session_get_source (self->cast));
      file_failure (self, choice->track || choice->external ?
                    _("Could not display these subtitles. Check the selected track, file and installed codecs.") :
                    _("The media stream could not be decoded or sent."));
    }
}

static gchar *
format_position (gint64 ms)
{
  if (ms < 0)
    return g_strdup ("--:--");
  gint64 seconds = ms / 1000;
  return g_strdup_printf ("%02" G_GINT64_FORMAT ":%02" G_GINT64_FORMAT,
                          seconds / 60, seconds % 60);
}

static void
show_position (NdWindow *self)
{
  self->updating_seek = TRUE;
  gtk_range_set_range (self->file_seek, 0, MAX (1, self->duration_ms - 1));
  gtk_range_set_value (self->file_seek, MAX (0, self->position_ms));
  self->updating_seek = FALSE;
  gtk_widget_set_sensitive (GTK_WIDGET (self->file_seek), self->seekable && !self->seeking);
  g_autofree gchar *position = format_position (self->position_ms);
  g_autofree gchar *duration = format_position (self->duration_ms);
  const gchar *reason = self->seek_unavailable ? self->seek_unavailable :
                        _("Seeking unavailable on this receiver or file.");
  g_autofree gchar *label = g_strdup_printf ("%s / %s%s%s", position, duration,
    self->seekable ? "" : " · ", self->seekable ? "" : reason);
  gtk_label_set_text (self->position_status, label);
}

static void
confirmed_position (NdWindow *self, gint64 position, gint64 duration, gboolean seekable)
{
  self->position_ms = position;
  self->duration_ms = duration;
  self->seekable = seekable;
  if (self->seeking)
    {
      self->seeking = FALSE;
      gtk_widget_set_sensitive (GTK_WIDGET (self->file_pause), TRUE);
      gtk_widget_set_visible (GTK_WIDGET (self->control_status), FALSE);
    }
  if (!seekable)
    g_clear_handle_id (&self->seek_timer, g_source_remove);
  if (!self->seek_timer)
    show_position (self);
}

static void
show_mixer (NdWindow *self)
{
  self->updating_mixer = TRUE;
  if (!self->volume_timer)
    gtk_range_set_value (self->file_volume, MAX (0., self->volume * 100));
  gtk_check_button_set_active (self->file_mute, self->muted);
  self->updating_mixer = FALSE;
  gtk_widget_set_sensitive (GTK_WIDGET (self->file_volume), self->can_volume);
  gtk_widget_set_sensitive (GTK_WIDGET (self->file_mute), self->can_mute);
  gtk_widget_set_sensitive (self->mixer_box, !self->mixing && !self->seeking &&
                            gtk_widget_get_sensitive (GTK_WIDGET (self->file_pause)));
  const gchar *hint = !self->measured ? _("Waiting for receiver audio settings…") :
                      !self->can_volume && !self->can_mute ? _("Receiver audio controls unavailable.") :
                      !self->can_volume ? _("Volume control unavailable.") :
                      !self->can_mute ? _("Mute unavailable.") : "";
  g_autofree gchar *label = self->volume < 0 ? g_strdup (hint) :
    g_strdup_printf ("%.0f%%%s%s", self->volume * 100, *hint ? " · " : "", hint);
  gtk_label_set_text (self->mixer_status, label);
}

static void
player_mixer (NdFilePlayer *player, gdouble volume, gboolean muted,
              gboolean can_volume, gboolean can_mute, NdWindow *self)
{
  if (!self->file_route || !gtk_widget_get_visible (self->mixer_box))
    return;
  /* A physical remote may have changed the volume during the debounce. */
  if (!can_volume || volume != self->volume)
    g_clear_handle_id (&self->volume_timer, g_source_remove);
  self->volume = volume;
  self->muted = muted;
  self->measured = TRUE;
  self->can_volume = can_volume;
  self->can_mute = can_mute;
  if (self->mixing)
    {
      self->mixing = FALSE;
      gtk_widget_set_sensitive (GTK_WIDGET (self->file_pause), TRUE);
      gtk_widget_set_visible (GTK_WIDGET (self->control_status), FALSE);
      show_position (self);
    }
  show_mixer (self);
}

static void
send_mixer (NdWindow *self, gboolean volume)
{
  g_clear_handle_id (&self->volume_timer, g_source_remove);
  g_clear_handle_id (&self->seek_timer, g_source_remove);
  show_position (self);
  self->mixing = volume ?
    nd_file_player_set_volume (self->player, gtk_range_get_value (self->file_volume) / 100.) :
    nd_file_player_set_mute (self->player, gtk_check_button_get_active (self->file_mute));
  if (self->mixing)
    {
      gtk_widget_set_sensitive (GTK_WIDGET (self->file_pause), FALSE);
      gtk_widget_set_sensitive (GTK_WIDGET (self->file_seek), FALSE);
    }
  show_mixer (self);
  gtk_label_set_text (self->control_status, self->mixing ? _("Waiting for the receiver…") :
                      _("The receiver did not confirm the audio setting. Try again."));
  gtk_widget_set_visible (GTK_WIDGET (self->control_status), TRUE);
}

static gboolean
submit_volume (gpointer data)
{
  NdWindow *self = data;
  self->volume_timer = 0;
  if (self->file_route && self->can_volume && gtk_widget_get_visible (self->mixer_box) &&
      gtk_widget_is_sensitive (GTK_WIDGET (self->file_volume)))
    send_mixer (self, TRUE);
  return G_SOURCE_REMOVE;
}

static void
volume_changed (NdWindow *self)
{
  if (self->updating_mixer || !self->file_route || !self->can_volume ||
      !gtk_widget_get_visible (self->mixer_box) ||
      !gtk_widget_is_sensitive (GTK_WIDGET (self->file_volume)))
    return;
  g_clear_handle_id (&self->volume_timer, g_source_remove);
  self->volume_timer = g_timeout_add (250, submit_volume, self);
}

static void
mute_changed (NdWindow *self)
{
  if (!self->updating_mixer && self->file_route && self->can_mute &&
      gtk_widget_get_visible (self->mixer_box) &&
      gtk_widget_is_sensitive (GTK_WIDGET (self->file_mute)))
    send_mixer (self, FALSE);
}

static void
player_progress (NdFilePlayer *player, gint64 position, gint64 duration, gboolean seekable, NdWindow *self)
{
  if (self->file_route && gtk_widget_get_visible (self->position_box))
    {
      confirmed_position (self, position, duration, seekable);
      gtk_widget_set_sensitive (self->mixer_box, TRUE);
    }
}

static void
native_progress (NdFileStream *stream, gint64 position, gint64 duration, gboolean seekable, NdWindow *self)
{
  if (stream != self->file_stream || self->file_drain)
    return;
  confirmed_position (self, position, duration,
                      !self->seek_unavailable && seekable && duration > 0 && position >= 0);
}

static void
native_seek_failed (NdFileStream *stream, NdWindow *self)
{
  if (stream != self->file_stream || self->file_drain || !self->seeking)
    return;
  self->seeking = FALSE;
  show_position (self);
  gtk_widget_set_sensitive (GTK_WIDGET (self->file_pause), TRUE);
  gtk_label_set_text (self->control_status, _("Could not seek in this Miracast file. Try again."));
  gtk_widget_set_visible (GTK_WIDGET (self->control_status), TRUE);
}

static gboolean
submit_seek (gpointer data)
{
  NdWindow *self = data;
  self->seek_timer = 0;
  gint64 target = (gint64) gtk_range_get_value (self->file_seek);
  if ((!self->file_route && !self->file_stream) || !self->seekable || target == self->position_ms)
    {
      show_position (self);
      return G_SOURCE_REMOVE;
    }
  if (self->file_stream)
    {
      self->seeking = TRUE;
      gtk_widget_set_sensitive (GTK_WIDGET (self->file_pause), FALSE);
      gtk_widget_set_sensitive (GTK_WIDGET (self->file_seek), FALSE);
      gtk_label_set_text (self->control_status, _("Seeking…"));
      gtk_widget_set_visible (GTK_WIDGET (self->control_status), TRUE);
      if (!nd_file_stream_seek (self->file_stream, target))
        native_seek_failed (self->file_stream, self);
      return G_SOURCE_REMOVE;
    }
  g_clear_handle_id (&self->volume_timer, g_source_remove);
  self->seeking = nd_file_player_seek (self->player, target);
  show_mixer (self);
  if (self->seeking)
    {
      gtk_widget_set_sensitive (GTK_WIDGET (self->file_pause), FALSE);
      gtk_widget_set_sensitive (GTK_WIDGET (self->file_seek), FALSE);
      gtk_label_set_text (self->control_status, _("Waiting for the receiver…"));
    }
  else
    {
      show_position (self);
      gtk_label_set_text (self->control_status, _("The receiver did not confirm the seek. Try again."));
    }
  gtk_widget_set_visible (GTK_WIDGET (self->control_status), TRUE);
  return G_SOURCE_REMOVE;
}

static void
seek_changed (NdWindow *self)
{
  if (self->updating_seek || (!self->file_route && !self->file_stream) ||
      !gtk_widget_get_visible (self->position_box) || !self->seekable ||
      !gtk_widget_is_sensitive (GTK_WIDGET (self->file_seek)))
    return;
  g_clear_handle_id (&self->seek_timer, g_source_remove);
  self->seek_timer = g_timeout_add (250, submit_seek, self);
}

static void
toggle_pause (NdWindow *self)
{
  if (self->file_route && !self->file_stream)
    {
      if (!gtk_widget_get_sensitive (GTK_WIDGET (self->file_pause)))
        return;
      g_clear_handle_id (&self->seek_timer, g_source_remove);
      show_position (self);
      g_clear_handle_id (&self->volume_timer, g_source_remove);
      show_mixer (self);
      if (nd_file_player_set_paused (self->player, !self->paused))
        {
          gtk_widget_set_sensitive (self->mixer_box, FALSE);
          gtk_widget_set_sensitive (GTK_WIDGET (self->file_pause), FALSE);
          gtk_widget_set_sensitive (GTK_WIDGET (self->file_seek), FALSE);
          gtk_label_set_text (self->control_status, _("Waiting for the receiver…"));
        }
      else
        gtk_label_set_text (self->control_status, _("The receiver did not confirm the playback command. Try again."));
      gtk_widget_set_visible (GTK_WIDGET (self->control_status), TRUE);
      return;
    }
  if (!self->file_stream || self->file_drain || self->seeking)
    return;
  g_clear_handle_id (&self->seek_timer, g_source_remove);
  show_position (self);
  self->paused = !self->paused;
  nd_file_stream_set_paused (self->file_stream, self->paused);
  gtk_button_set_label (self->file_pause, self->paused ? _("Resume") : _("Pause"));
  gtk_label_set_text (self->stream_state_label, self->paused ? _("Paused") : _("Miracast · File"));
}

static void capture_failed (NdWindow *self, const gchar *detail);

static gboolean
transport_is_p2p (NdSink *sink)
{
  NdSinkProtocol protocol;
  if (ND_IS_META_SINK (sink))
    sink = nd_meta_sink_get_sink (ND_META_SINK (sink));
  if (!sink)
    return FALSE;
  g_object_get (sink, "protocol", &protocol, NULL);
  return protocol == ND_SINK_PROTOCOL_WFD_P2P || protocol == ND_SINK_PROTOCOL_DUMMY_WFD_P2P;
}

/* The firewall read has its own D-Bus deadline. Once negotiation starts,
 * ignore repeated or regressing notifications within this generation. */
static gboolean transport_timed_out (gpointer data);

static void
update_p2p_deadline (NdWindow *self, NdSink *sink, NdSinkState state, guint64 generation)
{
  P2pStage stage;
  if (self->p2p_playing)
    return;
  if (state == ND_SINK_STATE_WAIT_P2P)
    {
      g_autofree gchar *phase = NULL;
      g_object_get (sink, "p2p-phase", &phase, NULL);
      if (g_strcmp0 (phase, "activated") == 0)
        stage = P2P_RTSP;
      else if (g_strcmp0 (phase, "ip-config") == 0 || g_strcmp0 (phase, "ip-check") == 0)
        stage = P2P_IP;
      else
        stage = P2P_ASSOCIATION;
    }
  else if (state == ND_SINK_STATE_WAIT_SOCKET || state == ND_SINK_STATE_WAIT_STREAMING)
    stage = P2P_RTSP;
  else
    return;
  if (stage <= self->p2p_stage)
    return;
  self->p2p_stage = stage;
  self->diagnostic_started = g_get_monotonic_time ();
  if (self->diagnostic_timer)
    update_diagnostics (self);
  g_clear_handle_id (&self->transport_timeout, g_source_remove);
#ifdef ND_TEST_CONNECT_MS
  guint delay = ND_TEST_CONNECT_MS;
#else
  guint delay = stage == P2P_ASSOCIATION ? 75000 : stage == P2P_IP ? 60000 : 15000;
#endif
  self->p2p_expires = g_get_monotonic_time () + (gint64) delay * 1000;
  self->transport_timeout = g_timeout_add_full (G_PRIORITY_DEFAULT, delay, transport_timed_out,
                                                cast_request_new (self, generation),
                                                (GDestroyNotify) cast_request_free);
}

static gboolean
transport_timed_out (gpointer data)
{
  g_autoptr(NdWindow) self = cast_request_window (data);
  if (!self)
    return G_SOURCE_REMOVE;
  self->transport_timeout = 0;
  if (!self->stream_sink)
    return G_SOURCE_REMOVE;

  /* A state notification from the transport thread may still be queued. */
  NdSinkState state;
  g_object_get (self->stream_sink, "state", &state, NULL);
  if (state == ND_SINK_STATE_STREAMING || state == ND_SINK_STATE_ERROR ||
      state == ND_SINK_STATE_DISCONNECTED)
    return G_SOURCE_REMOVE;

  if (self->p2p_started)
    {
      /* A newer phase may have arrived before its GTK notification. */
      update_p2p_deadline (self, self->stream_sink, state, ((CastRequest *) data)->generation);
      if (self->transport_timeout)
        return G_SOURCE_REMOVE;
      record_p2p_result (self, p2p_timeout_reason (self));
      stop_cast (self);
      return G_SOURCE_REMOVE;
    }
  if (self->diagnostic_timer)
    update_diagnostics (self);
  const gchar *reason;
  if (state == ND_SINK_STATE_ENSURE_FIREWALL)
    reason = _("The firewall check timed out. Ask an administrator to check firewalld and the system bus. No settings were changed.");
  else if (!transport_is_p2p (self->stream_sink))
    reason = _("Local network connection timed out. Check that both devices are on the same network and the receiver can reach this computer.");
  else if (state == ND_SINK_STATE_WAIT_SOCKET || state == ND_SINK_STATE_WAIT_STREAMING)
    reason = _("The receiver did not start Miracast playback in time. Reopen screen mirroring on the receiver and try again.");
  else
    reason = _("Wi-Fi Direct connection timed out. On Fire TV, keep display mirroring open. Refresh the list and select the receiver again.");
  g_autoptr(GString) message = g_string_new (reason);
  if (self->diagnostic_timer)
    g_string_append_printf (message, "\n\n%s", gtk_label_get_text (self->connect_diagnostics));
  if (self->file_stream)
    file_failure (self, message->str);
  else
    capture_failed (self, message->str);
  return G_SOURCE_REMOVE;
}

static void
start_transport (NdWindow *self, guint64 generation)
{
  if (!nd_cast_session_is_current (self->cast, generation))
    return;
  NdSourceSpec *source = nd_cast_session_get_source (self->cast);
  NdSink *sink;
  if ((nd_source_spec_get_kind (source) == ND_SOURCE_FILE && !self->file_stream) ||
      (nd_source_spec_get_kind (source) == ND_SOURCE_DESKTOP && !self->capture))
    return;
  /* Stop native scans before NetworkManager starts negotiating the group. */
  set_native_discovery (self, FALSE);
  if (!self->cast || !nd_cast_session_is_current (self->cast, generation))
    return;
  if (nd_source_spec_get_kind (source) == ND_SOURCE_FILE)
    {
      sink = nd_cast_session_start (self->cast, generation,
                                    G_CALLBACK (file_video), G_CALLBACK (file_audio),
                                    G_OBJECT (self->file_stream));
    }
  else if (nd_source_spec_get_kind (source) == ND_SOURCE_PATTERN)
    sink = nd_cast_session_start (self->cast, generation, NULL, NULL, NULL);
  else
    {
      sink = nd_cast_session_start (self->cast, generation,
                                    G_CALLBACK (capture_video), G_CALLBACK (capture_audio),
                                    G_OBJECT (self->capture));
    }
  if (!sink)
    {
      if (self->cast && !nd_cast_session_get_source (self->cast))
        {
          gboolean desktop = self->capture != NULL;
          if (self->file_stream)
            file_failure (self, _("The receiver is no longer available."));
          else
            {
              stop_cast (self);
              if (desktop)
                capture_failed (self, _("The receiver is no longer available."));
            }
        }
      return;
    }
  self->stream_sink = g_object_ref (sink);
  if (self->ipv4_target)
    update_group_labels (self);

  /* The portal decision and audio preparation have already completed. */
#ifdef ND_TEST_CONNECT_MS
  guint deadline_ms = self->file_stream ? 0 : ND_TEST_CONNECT_MS;
#else
  guint deadline_ms = self->capture && !transport_is_p2p (sink) ? 15000 : 0;
#endif
  self->p2p_stage = P2P_IDLE;
  gboolean phased = g_object_class_find_property (G_OBJECT_GET_CLASS (sink), "p2p-phase") != NULL;
  if (deadline_ms && !phased)
    self->transport_timeout = g_timeout_add_full (G_PRIORITY_DEFAULT, deadline_ms,
                                                  transport_timed_out,
                                                  cast_request_new (self, generation),
                                                  (GDestroyNotify) cast_request_free);

  if (phased)
    {
      self->p2p_started = self->diagnostic_started = g_get_monotonic_time ();
      self->phase_handler =
        g_signal_connect_data (sink, "notify::p2p-phase", G_CALLBACK (sink_state_changed),
                               cast_request_new (self, generation), release_state_request, 0);
    }
  self->state_handler =
    g_signal_connect_data (self->stream_sink, "notify::state", G_CALLBACK (sink_state_changed),
                           cast_request_new (self, generation), release_state_request, 0);

  g_ptr_array_add (self->sink_property_bindings,
                   g_object_ref (g_object_bind_property (self->stream_sink,
                                                         "missing-video-codec",
                                                         self->codec_install_video,
                                                         "codecs",
                                                         G_BINDING_SYNC_CREATE)));

  g_ptr_array_add (self->sink_property_bindings,
                   g_object_ref (g_object_bind_property (self->stream_sink,
                                                         "missing-audio-codec",
                                                         self->codec_install_audio,
                                                         "codecs",
                                                         G_BINDING_SYNC_CREATE)));


  g_list_store_append (self->connect_sink_list_model, self->stream_sink);
  sync_sink_state (self, self->stream_sink, generation);
}

static void
media_discovered (GObject *object, GAsyncResult *result, gpointer data)
{
  g_autoptr(CastRequest) request = data;
  g_autoptr(GError) error = NULL;
  g_autoptr(NdFileInfo) info = nd_file_info_discover_finish (result, &error);
  g_autoptr(NdWindow) self = cast_request_window (request);
  if (!self)
    return;
  guint track = nd_source_spec_get_audio_track (nd_cast_session_get_source (self->cast));
  if (track && (!info || !nd_file_info_select_audio (info, track)))
    {
      file_failure (self, _("The selected audio track is unavailable. Choose another track or Automatic."));
      return;
    }
  if (!info || !(self->file_stream = nd_file_stream_new (info)))
    {
      file_failure (self, _("Cannot open this file. Check access permissions and installed decoders."));
      return;
    }
  const NdSubtitleChoice *choice = nd_source_spec_get_subtitle (nd_cast_session_get_source (self->cast));
  if ((choice->track || choice->external) &&
      !nd_file_stream_set_subtitle (self->file_stream, choice->track, choice->external, choice->offset_ms))
    {
      file_failure (self, _("Could not display these subtitles. Check the selected track, file and installed codecs."));
      return;
    }
  if (nd_file_info_is_image (info))
    nd_file_stream_set_photo_seconds (self->file_stream, gtk_spin_button_get_value_as_int (self->photo_seconds));
  clear_native_position (self);
  self->duration_ms = nd_file_info_get_duration_ms (info);
  if (nd_file_info_is_image (info))
    self->seek_unavailable = _("Photos have a fixed display time.");
  else if (choice->external)
    self->seek_unavailable = _("Miracast seeking is unavailable with external subtitles.");
  else if (self->duration_ms <= 0)
    self->seek_unavailable = _("Seeking requires a known duration.");
  else if (!nd_file_info_is_seekable (info))
    self->seek_unavailable = _("This file does not support seeking.");
  self->seekable = !self->seek_unavailable;
  g_signal_connect_object (self->file_stream, "progress", G_CALLBACK (native_progress), self, 0);
  g_signal_connect_object (self->file_stream, "seek-failed", G_CALLBACK (native_seek_failed), self, 0);
  g_signal_connect_object (self->file_stream, "eos", G_CALLBACK (file_ended), self, 0);
  g_signal_connect_object (self->file_stream, "error", G_CALLBACK (file_error), self, 0);
  start_transport (self, request->generation);
}

static void
capture_failed (NdWindow *self, const gchar *detail)
{
  if (nd_cast_session_get_source (self->cast))
    stop_cast (self);
  AdwDialog *dialog = adw_alert_dialog_new (_("Screen sharing stopped"), detail);
  adw_alert_dialog_add_response (ADW_ALERT_DIALOG (dialog), "close", _("_Close"));
  adw_dialog_present (dialog, GTK_WIDGET (self));
}

static void
start_native_capture (NdWindow *self, CastRequest *request)
{
  if (!self->session)
    return;
  g_autoptr(XdpSession) session = g_object_ref (self->session);
  int fd = xdp_session_open_pipewire_remote (session);
  if (!self->cast || self->session != session ||
      !nd_cast_session_is_current (self->cast, request->generation))
    {
      if (fd >= 0)
        close (fd);
      return;
    }
  if (fd < 0)
    {
      capture_failed (self, _("The PipeWire connection could not be opened."));
      return;
    }

  /* The constructor consumes the audio element and remote descriptor. */
  GstElement *audio = self->share_audio && self->pulse ? nd_pulseaudio_get_source (self->pulse) : NULL;
  self->video_only = audio == NULL;
  /* WFD may negotiate AAC independently of the source. Never open an
   * input device just to keep that track alive. */
  if (!self->share_audio)
    audio = nd_capture_source_new_silence ();
  g_autoptr(GError) capture_error = NULL;
  self->capture = nd_capture_source_new_pipewire (fd, request->node, request->source_type,
                                                    audio, &capture_error);
  if (!self->capture)
    {
      capture_failed (self, _("Cannot prepare screen capture. Check PipeWire and the GStreamer pipewiresrc and inter plugins, then try again."));
      return;
    }
  if (request->source_type == ND_SCREEN_CAST_SOURCE_TYPE_WINDOW)
    nd_capture_source_set_fill (self->capture, self->fill_window);
  nd_capture_source_set_economy (self->capture, self->economy);
  nd_cast_session_set_economy (self->cast, self->economy);
  nd_cast_session_set_software (self->cast, self->software);
  start_transport (self, request->generation);
}

static void
pulse_ready (GObject *object, GAsyncResult *result, gpointer data)
{
  g_autoptr(CastRequest) request = data;
  g_autoptr(NdWindow) self = cast_request_window (request);
  g_autoptr(GError) error = NULL;

  if (g_async_initable_init_finish (G_ASYNC_INITABLE (object), result, &error))
    {
      if (!self)
        {
          nd_pulseaudio_unload (ND_PULSEAUDIO (object));
          return;
        }
      self->pulse = g_object_ref (ND_PULSEAUDIO (object));
    }
  if (!self)
    return;

  start_native_capture (self, request);
}

static void
prepare_audio (NdWindow *self, guint64 generation, guint32 node, guint32 type)
{
  CastRequest *request = cast_request_new (self, generation);
  request->node = node;
  request->source_type = type;
  const gchar *audio_dev = self->primary_audio_device ? self->primary_audio_device : "default";
  g_autoptr(NdPulseaudio) pulse = nd_pulseaudio_new_with_device (ND_APPLICATION_NAME,
                                                                 (gchar *) nd_cast_session_get_uuid (self->cast),
                                                                 audio_dev);
  /* PulseAudio does not implement cancellation. Finish even obsolete requests
   * so their private module can be unloaded. */
  g_async_initable_init_async (G_ASYNC_INITABLE (pulse), G_PRIORITY_DEFAULT, NULL,
                               pulse_ready, request);
}

static void
portal_closed (XdpSession *session, NdWindow *self)
{
  if (self->session == session)
    {
      g_clear_handle_id (&self->reconnect_timer, g_source_remove);
      self->reconnect_attempts = 0;
      self->primary_was_streaming = FALSE;
      g_clear_object (&self->session);
      stop_all_extra_targets (self);
      if (self->desktop_route && nd_file_player_busy (self->player))
        nd_file_player_stop (self->player);
      capture_failed (self, _("The screen sharing session was closed."));
    }
}

/* Discovery can expire or replace a route while the user chooses a screen.
 * Never silently send a newly authorized capture to a different endpoint. */
static gboolean
desktop_route_present (NdWindow *self)
{
  const NdRoute *selected = self->desktop_route;
  GPtrArray *routes = nd_route_store_list (self->routes);
  for (guint i = 0; i < routes->len; i++)
    {
      const NdRoute *route = g_ptr_array_index (routes, i);
      if (nd_route_supports_desktop (route) &&
          route->airplay1 == selected->airplay1 &&
          route->airplay1_hls == selected->airplay1_hls &&
          g_str_equal (route->protocol, selected->protocol) &&
          g_str_equal (route->device, selected->device) &&
          g_str_equal (route->interface, selected->interface) &&
          g_str_equal (route->location, selected->location))
        return TRUE;
    }
  return FALSE;
}

static void
store_airplay_credentials (NdFilePlayer *player, const gchar *device_id,
                           const gchar *blob, NdWindow *self)
{
  if (self->airplay_credentials && device_id && *device_id && blob && *blob)
    g_hash_table_replace (self->airplay_credentials, g_strdup (device_id), g_strdup (blob));
}

static void
apply_airplay_credentials (NdWindow *self, NdFilePlayer *player, const NdRoute *route)
{
  const gchar *creds = (self->airplay_credentials && route && route->device) ?
    g_hash_table_lookup (self->airplay_credentials, route->device) : NULL;
  nd_file_player_set_credentials (player, creds);
}

static void
forget_airplay_pairings (NdWindow *self)
{
  if (self->airplay_credentials)
    g_hash_table_remove_all (self->airplay_credentials);
  nd_file_player_forget (self->player);
}

static void
start_portal_stream (NdWindow *self, CastRequest *request)
{
  guint32 node = request->node;
  guint32 type = request->source_type;
  self->portal_node = node;
  self->portal_source_type = type;
  acquire_cast_power (self);
  if (type == ND_SCREEN_CAST_SOURCE_TYPE_WINDOW)
    notify_shell_keepalive (TRUE);
  self->diagnostic_phase = _("Connecting to receiver");
  update_diagnostics (self);
  if (!self->desktop_route)
    {
      if (self->share_audio)
        prepare_audio (self, request->generation, node, type);
      else
        start_native_capture (self, request);
      launch_pending_extra_targets (self);
      return;
    }
  if (!desktop_route_present (self))
    {
      capture_failed (self, _("The receiver changed or disappeared. Select it again."));
      return;
    }

  g_autoptr(XdpSession) session = g_object_ref (self->session);
  int fd = xdp_session_open_pipewire_remote (session);
  if (!self->cast || self->session != session ||
      !nd_cast_session_is_current (self->cast, request->generation))
    {
      if (fd >= 0)
        close (fd);
      return;
    }
  if (!nd_capture_source_valid_fd (fd))
    {
      if (fd >= 0)
        close (fd);
      capture_failed (self, _("The PipeWire connection could not be opened."));
      return;
    }
  apply_airplay_credentials (self, self->player, self->desktop_route);
  nd_file_player_set_audio_device (self->player, self->primary_audio_device);
  nd_file_player_start_desktop (self->player, self->desktop_route, fd, node, self->fill_window,
                                self->share_audio && g_strcmp0 (self->primary_audio_device, "none") != 0,
                                type == ND_SCREEN_CAST_SOURCE_TYPE_WINDOW,
                                self->economy, self->software);
  launch_pending_extra_targets (self);
}

static void
framing_response (AdwAlertDialog *dialog, const gchar *response, CastRequest *request)
{
  g_autoptr(NdWindow) self = cast_request_window (request);
  if (!self || self->framing_dialog != ADW_DIALOG (dialog))
    return;
  self->framing_dialog = NULL;
  if (!g_str_equal (response, "fill") && !g_str_equal (response, "fit"))
    {
      stop_cast (self);
      return;
    }
  self->fill_window = g_str_equal (response, "fill");
  start_portal_stream (self, request);
}

static void
portal_started (GObject *object, GAsyncResult *result, gpointer data)
{
  g_autoptr(CastRequest) request = data;
  g_autoptr(NdWindow) self = cast_request_window (request);
  g_autoptr(GError) error = NULL;
  gboolean ok = xdp_session_start_finish (XDP_SESSION (object), result, &error);

  /* portal_created either transferred ownership to the window or closed
   * the stale session. stop_cast closes a transferred session on cancellation. */
  if (!self || self->session != XDP_SESSION (object))
    return;
  if (!ok)
    {
      capture_failed (self, _("Screen sharing was cancelled or denied. Select the receiver to try again."));
      return;
    }
  guint32 node = 0, type = 0;
  GVariant *streams = xdp_session_get_streams (self->session);
  if (!streams || !nd_capture_source_parse_streams (streams, &node, &type, &error))
    {
      capture_failed (self, _("The portal did not return a usable PipeWire stream."));
      return;
    }
  request->node = node;
  request->source_type = type;
  if (type != ND_SCREEN_CAST_SOURCE_TYPE_WINDOW)
    {
      self->fill_window = FALSE;
      start_portal_stream (self, request);
      return;
    }

  self->diagnostic_phase = _("Choosing window framing");
  update_diagnostics (self);
  self->framing_dialog = adw_alert_dialog_new (
    _("Window framing"),
    _("Fill crops the window to a centered 16:9 frame, cutting off edges. Fit keeps the whole window and may add black bars.\n\nFor smooth 60 Hz playback on other workspaces (pure Wayland): enable the Gnomecast Keep-Alive extension, and in Firefox set widget.wayland.vsync.enabled = false and media.suspend-bkgnd-video.enabled = false (about:config); in Chrome/Chromium disable #calculate-native-window-occlusion (chrome://flags)."));
  AdwAlertDialog *dialog = ADW_ALERT_DIALOG (self->framing_dialog);
  adw_alert_dialog_add_responses (dialog, "cancel", _("Cancel"),
                                  "fit", _("Show entire window"),
                                  "fill", _("Fill screen"), NULL);
  adw_alert_dialog_set_default_response (dialog, "fill");
  adw_alert_dialog_set_response_appearance (dialog, "fill", ADW_RESPONSE_SUGGESTED);
  adw_alert_dialog_set_close_response (dialog, "cancel");
  g_signal_connect_data (dialog, "response", G_CALLBACK (framing_response),
                         g_steal_pointer (&request), release_state_request, 0);
  adw_dialog_present (self->framing_dialog, GTK_WIDGET (self));
}

static void
portal_created (GObject *object, GAsyncResult *result, gpointer data)
{
  g_autoptr(CastRequest) request = data;
  g_autoptr(NdWindow) self = cast_request_window (request);
  g_autoptr(GError) error = NULL;
  g_autoptr(XdpSession) session =
    xdp_portal_create_screencast_session_finish (XDP_PORTAL (object), result, &error);

  if (!self)
    {
      if (session)
        xdp_session_close (session);
      return;
    }
  if (!session)
    {
      capture_failed (self, _("The screen sharing portal could not create a session."));
      return;
    }
  self->session = g_steal_pointer (&session);
  g_signal_connect_object (self->session, "closed", G_CALLBACK (portal_closed), self, 0);
  XdpParent *parent = xdp_parent_new_gtk (GTK_WINDOW (self));
  xdp_session_start (self->session, parent, nd_cast_session_get_cancellable (self->cast),
                     portal_started, g_steal_pointer (&request));
  xdp_parent_free (parent);
}

static void
request_portal (NdWindow *self, guint64 generation)
{
  g_autofree gchar *routed_sink = apply_local_audio_routing (self);
  g_free (self->primary_audio_device);
  self->primary_audio_device = selected_primary_audio_device (self, routed_sink);
  self->share_audio = g_strcmp0 (self->primary_audio_device, "none") != 0;
  g_autoptr(GError) error = NULL;
  gtk_label_set_text (self->connect_state_label, _("Starting to stream"));
  gtk_stack_set_visible_child_name (self->step_stack, "connect");
  if (!self->portal)
    self->portal = xdp_portal_initable_new (&error);
  if (!self->portal)
    {
      capture_failed (self, _("The screen sharing portal could not create a session."));
      return;
    }
  XdpOutputType outputs = XDP_OUTPUT_MONITOR | XDP_OUTPUT_WINDOW | XDP_OUTPUT_VIRTUAL;
  if (self->virtual_display_button &&
      gtk_check_button_get_active (self->virtual_display_button))
    outputs = XDP_OUTPUT_VIRTUAL;
  xdp_portal_create_screencast_session (self->portal,
                                        outputs,
                                        XDP_SCREENCAST_FLAG_NONE, XDP_CURSOR_MODE_EMBEDDED,
                                        XDP_PERSIST_MODE_NONE, NULL,
                                        nd_cast_session_get_cancellable (self->cast),
                                        portal_created, cast_request_new (self, generation));
}

static const gchar *
selected_network (NdWindow *self)
{
  GtkStringObject *item = gtk_drop_down_get_selected_item (self->network_choice);
  return item && gtk_drop_down_get_selected (self->network_choice) > 0 ?
         gtk_string_object_get_string (item) : "";
}

static void queue_routes (NdWindow *self);

static gboolean
file_mode (NdWindow *self)
{
  return self->test_file || (!self->test_pattern && !gtk_toggle_button_get_active (self->desktop_source));
}

static void
source_changed (NdWindow *self)
{
  gboolean file = file_mode (self);
  g_autofree gchar *basename = file && self->media ?
    g_file_get_basename (nd_source_spec_get_file (self->media)) : NULL;
  g_autofree gchar *display = basename ? g_filename_display_name (basename) : NULL;
  gtk_widget_set_visible (GTK_WIDGET (self->system_audio), !file);
  gtk_widget_set_visible (self->audio_source_box,
                          !file && gtk_check_button_get_active (self->system_audio));
  gtk_widget_set_visible (GTK_WIDGET (self->economy_button), !file);
  gtk_widget_set_visible (GTK_WIDGET (self->virtual_display_button), !file);
  gtk_widget_set_visible (GTK_WIDGET (self->software_button), !file);
  gtk_widget_set_visible (GTK_WIDGET (self->media_name), file);
  gtk_label_set_text (self->media_name, display ? display : _("Choose a local file before selecting a receiver."));
  gtk_widget_set_visible (GTK_WIDGET (self->forget_pairing), TRUE);
  gtk_widget_set_visible (GTK_WIDGET (self->conversion_note), file);
  gtk_widget_set_visible (self->photo_options, file);
  update_multi_cast_bar (self);
  queue_routes (self);
}

static void
queue_changed (NdWindow *self)
{
  GFile *head = nd_media_queue_length (self->queue) ? nd_media_queue_get (self->queue, 0) : NULL;
  guint track = head ? nd_media_queue_get_audio (self->queue, 0) : 0;
  NdSubtitleChoice choice = { nd_media_queue_get_subtitle (self->queue, 0),
                              nd_media_queue_get_subtitle_file (self->queue, 0),
                              nd_media_queue_get_subtitle_offset (self->queue, 0) };
  const NdSubtitleChoice *old = self->media ? nd_source_spec_get_subtitle (self->media) : NULL;
  if (old && old->track == choice.track && old->external == choice.external &&
      old->offset_ms == choice.offset_ms && nd_source_spec_get_file (self->media) == head &&
      nd_source_spec_get_audio_track (self->media) == track)
    return;
  g_clear_object (&self->media);
  if (head)
    self->media = nd_source_spec_new_file_full (head, track, &choice);
  source_changed (self);
}

static void
choose_media (NdWindow *self)
{
  if (nd_file_player_busy (self->player) || nd_cast_session_get_source (self->cast))
    return;
  gtk_toggle_button_set_active (self->desktop_source, FALSE);
  nd_queue_dialog_show (GTK_WINDOW (self), self->queue, FALSE);
}

static void
edit_queue (NdWindow *self)
{
  if (self->file_stream || self->file_route)
    nd_queue_dialog_show (GTK_WINDOW (self), self->queue, TRUE);
}

static void
close_pair_dialog (NdWindow *self)
{
  g_clear_object (&self->pair_player);
  if (!self->pair_dialog)
    return;
  AdwDialog *dialog = g_steal_pointer (&self->pair_dialog);
  g_signal_handlers_disconnect_by_data (dialog, self);
  adw_dialog_force_close (dialog);
}

static void
validate_pin (GtkEditable *entry, AdwAlertDialog *dialog)
{
  const gchar *pin = gtk_editable_get_text (entry);
  adw_alert_dialog_set_response_enabled (dialog, "pair",
                                         strlen (pin) == 4 && strspn (pin, "0123456789") == 4);
}

static void
pair_response (AdwAlertDialog *dialog, const gchar *response, NdWindow *self)
{
  if (self->pair_dialog != ADW_DIALOG (dialog))
    return;
  self->pair_dialog = NULL;
  g_autoptr(NdFilePlayer) target = g_steal_pointer (&self->pair_player);
  if (!target)
    target = g_object_ref (self->player);
  GtkEditable *entry = GTK_EDITABLE (adw_alert_dialog_get_extra_child (dialog));
  const gchar *pin = gtk_editable_get_text (entry);
  if (g_str_equal (response, "pair") && strlen (pin) == 4 &&
      strspn (pin, "0123456789") == strlen (pin))
    nd_file_player_pair (target, pin);
  else
    nd_file_player_stop (target);
  gtk_editable_set_text (entry, "");
}

static void
present_pair_dialog (NdWindow *self, NdFilePlayer *player, const gchar *device_name)
{
  close_pair_dialog (self);
  self->pair_player = g_object_ref (player);
  g_autofree gchar *title = device_name && *device_name ?
    g_strdup_printf ("%s · %s", _("Pair with AirPlay"), device_name) :
    g_strdup (_("Pair with AirPlay"));
  self->pair_dialog = adw_alert_dialog_new (title, _("Enter the four-digit code shown on the receiver. Pairing keys stay in memory until you forget them or close the window."));
  AdwAlertDialog *dialog = ADW_ALERT_DIALOG (self->pair_dialog);
  GtkWidget *entry = gtk_password_entry_new ();
  gtk_password_entry_set_show_peek_icon (GTK_PASSWORD_ENTRY (entry), TRUE);
  adw_alert_dialog_set_extra_child (dialog, entry);
  adw_alert_dialog_add_responses (dialog, "cancel", _("Cancel"), "pair", _("Pair"), NULL);
  adw_alert_dialog_set_close_response (dialog, "cancel");
  adw_alert_dialog_set_response_enabled (dialog, "pair", FALSE);
  g_signal_connect_object (entry, "changed", G_CALLBACK (validate_pin), dialog, 0);
  g_signal_connect_object (dialog, "response", G_CALLBACK (pair_response), self, 0);
  adw_dialog_set_focus (self->pair_dialog, entry);
  adw_dialog_present (self->pair_dialog, GTK_WIDGET (self));
}

static void
player_state (NdFilePlayer *player, const gchar *state, const gchar *detail, NdWindow *self)
{
  close_pair_dialog (self);
  gtk_widget_set_sensitive (GTK_WIDGET (self->forget_pairing), !nd_file_player_busy (player));
  g_clear_handle_id (&self->seek_timer, g_source_remove);
  g_clear_handle_id (&self->volume_timer, g_source_remove);
  self->mixing = self->seeking = FALSE;
  if (g_str_equal (state, "control_failed"))
    {
      gtk_widget_set_sensitive (GTK_WIDGET (self->file_pause), TRUE);
      show_position (self);
      show_mixer (self);
      gtk_label_set_text (self->control_status, detail);
      gtk_widget_set_visible (GTK_WIDGET (self->control_status), TRUE);
      return;
    }
  gtk_widget_set_visible (GTK_WIDGET (self->control_status), FALSE);
  gtk_widget_set_sensitive (GTK_WIDGET (self->file_pause), TRUE);
  self->paused = g_str_equal (state, "paused");
  gboolean show_seek = self->file_route && (self->paused || g_str_equal (state, "playing"));
  gtk_widget_set_visible (self->position_box, show_seek);
  gtk_widget_set_visible (self->mixer_box, show_seek);
  if (!show_seek)
    {
      self->volume = -1;
      self->muted = self->can_volume = self->can_mute = self->measured = FALSE;
    }
  show_mixer (self);
  if (!show_seek)
    {
      self->position_ms = self->duration_ms = -1;
      self->seekable = FALSE;
    }
  else
    show_position (self);
  gtk_button_set_label (self->file_pause, self->paused ? _("Resume") : _("Pause"));
  gtk_widget_set_visible (GTK_WIDGET (self->file_pause), self->file_route &&
                          (self->paused || g_str_equal (state, "playing")));
  if (g_str_equal (state, "pairing"))
    {
      present_pair_dialog (self, player, detail);
      return;
    }
  if (g_str_equal (state, "preparing"))
    {
      gtk_label_set_text (self->connect_state_label, self->desktop_route ?
                          _("Preparing the live stream…") : _("Checking and preparing media…"));
      gtk_stack_set_visible_child_name (self->step_stack, "connect");
      return;
    }
  if (g_str_equal (state, "connecting") || g_str_equal (state, "playing") || self->paused)
    {
      gboolean playing = self->paused || g_str_equal (state, "playing");
      gtk_widget_set_visible (GTK_WIDGET (self->queue_edit), playing && self->file_route);
      const gchar *source = gtk_label_get_text (self->media_name);
      const gchar *target = detail;
      if (self->desktop_route)
        {
          if (playing)
            {
              self->playback_confirmed = TRUE;
              self->primary_was_streaming = TRUE;
              self->reconnect_attempts = 0;
              g_clear_handle_id (&self->reconnect_timer, g_source_remove);
              update_diagnostics (self);
            }
          target = self->desktop_route->name;
          source = !playing ? _("Desktop") :
                   (!self->share_audio || g_strcmp0 (detail, "video_only") == 0) ? _("Live · No system audio") : _("Live");
        }
      g_autofree gchar *label = self->paused ?
        g_strdup_printf ("%s · %s → %s · Go2TV", _("Paused"), source, target) :
        g_strdup_printf ("%s → %s · Go2TV", source, target);
      gtk_label_set_text (playing ? self->stream_state_label : self->connect_state_label, label);
      render_multi_targets (self);
      gtk_stack_set_visible_child_name (self->step_stack, playing ? "stream" : "connect");
      return;
    }
  gtk_widget_set_visible (GTK_WIDGET (self->queue_edit), FALSE);
  if (self->file_route && g_str_equal (state, "ended") &&
      nd_file_player_completed (player) && nd_media_queue_advance (self->queue))
    {
      nd_file_player_start (player, self->media, self->file_route);
      return;
    }
  if (self->desktop_route && !self->user_stopping && self->session &&
      (self->primary_was_streaming || self->reconnect_attempts > 0) &&
      ((g_str_equal (state, "error") && nd_file_player_is_recoverable (player)) ||
       (g_str_equal (state, "ended") && nd_file_player_was_confirmed (player))) &&
      schedule_primary_reconnect (self, FALSE))
    return;
  g_clear_pointer (&self->file_route, nd_route_free);
  if (self->extra_targets && self->extra_targets->len > 0)
    {
      g_clear_handle_id (&self->reconnect_timer, g_source_remove);
      self->reconnect_attempts = 0;
      self->primary_was_streaming = FALSE;
      g_clear_pointer (&self->desktop_route, nd_route_free);
      render_multi_targets (self);
      gtk_stack_set_visible_child_name (self->step_stack, "stream");
      return;
    }
  stop_all_extra_targets (self);
  g_autofree gchar *failure = NULL;
  if (self->desktop_route)
    {
      if (g_str_equal (state, "error"))
        failure = g_strdup_printf ("%s\n\n%s", detail,
                                   gtk_label_get_text (self->connect_diagnostics));
      stop_cast (self);
    }
  if (g_str_equal (state, "stopping"))
    {
      gtk_label_set_text (self->connect_state_label, _("Stopping playback…"));
      gtk_stack_set_visible_child_name (self->step_stack, "connect");
      return;
    }
  gtk_label_set_text (self->stream_state_label, "");
  gtk_label_set_text (self->connect_state_label, "");
  gtk_stack_set_visible_child_name (self->step_stack, "find");
  if (g_str_equal (state, "error"))
    {
      AdwDialog *dialog = adw_alert_dialog_new (_("Media service error"), failure ? failure : detail);
      adw_alert_dialog_add_response (ADW_ALERT_DIALOG (dialog), "close", _("_Close"));
      adw_dialog_present (dialog, GTK_WIDGET (self));
    }
  else if (g_str_equal (state, "forgotten"))
    gtk_label_set_text (self->discovery_status, _("AirPlay pairings cleared from memory."));
}

static void
show_go_route (NdWindow *self, NdRoute *route)
{
  if (self->update_routes || self->test_pattern || self->test_file || nd_cast_session_get_source (self->cast) ||
      nd_file_player_busy (self->player))
    return;
  if (file_mode (self))
    {
      if (self->media)
        {
          clear_p2p_result (self);
          self->file_route = nd_route_copy (route);
          apply_airplay_credentials (self, self->player, self->file_route);
          nd_file_player_start (self->player, self->media, self->file_route);
          launch_pending_extra_targets (self);
        }
      else
        choose_media (self);
      return;
    }
  if (!nd_route_supports_desktop (route))
    {
      AdwDialog *dialog = adw_alert_dialog_new (route->name, route->audio_only ?
                                                _("Desktop sharing requires a video receiver.") :
                                                _("Desktop sharing requires HLS support."));
      adw_alert_dialog_add_response (ADW_ALERT_DIALOG (dialog), "close", _("_Close"));
      adw_dialog_present (dialog, GTK_WIDGET (self));
      return;
    }
  guint64 generation = nd_cast_session_begin_portal (self->cast);
  if (!generation)
    return;
  self->desktop_route = nd_route_copy (route);
  clear_p2p_result (self);
  begin_diagnostics (self, NULL);
  request_portal (self, generation);
}

static void
go_route_clicked (GtkButton *button, NdWindow *self)
{
  show_go_route (self, g_object_get_data (G_OBJECT (button), "go-route"));
}

static gboolean
matches_search (GtkListBoxRow *row, gpointer data)
{
  NdWindow *self = data;
  const gchar *query = gtk_editable_get_text (GTK_EDITABLE (self->device_search));
  const gchar *title = adw_preferences_row_get_title (ADW_PREFERENCES_ROW (row));
  return !*query || (title && g_str_match_string (query, title, TRUE));
}

static void
filter_devices (NdWindow *self)
{
  gtk_list_box_invalidate_filter (self->find_sink_list);
}

static const gchar *
native_protocol (NdSink *sink)
{
  NdSinkProtocol protocol;
  if (ND_IS_META_SINK (sink))
    sink = nd_meta_sink_get_sink (ND_META_SINK (sink));
  if (!sink)
    return _("Unavailable");
  g_object_get (sink, "protocol", &protocol, NULL);
  switch (protocol)
    {
    case ND_SINK_PROTOCOL_CC:
    case ND_SINK_PROTOCOL_DUMMY_CC:
      return "Google Cast";
    case ND_SINK_PROTOCOL_WFD_MICE:
      return "Miracast · MICE";
    default:
      return "Miracast · P2P";
    }
}

static NdSink *
file_target (NdWindow *self, NdSink *sink)
{
  NdSinkProtocol protocol;
  if (ND_IS_META_SINK (sink))
    sink = nd_meta_sink_get_sink (ND_META_SINK (sink));
  if (!sink)
    return NULL;
  g_object_get (sink, "protocol", &protocol, NULL);
  if (self->test_file)
    return protocol == ND_SINK_PROTOCOL_DUMMY_WFD_P2P ? sink : NULL;
  return protocol == ND_SINK_PROTOCOL_WFD_P2P || protocol == ND_SINK_PROTOCOL_WFD_MICE ?
         sink : NULL;
}

static gboolean
route_matches_identity (const NdRoute *a, const NdRoute *b)
{
  return a && b &&
         g_str_equal (a->protocol, b->protocol) &&
         g_str_equal (a->interface, b->interface) &&
         g_str_equal (a->device, b->device);
}

static gboolean
route_is_active (NdWindow *self, const NdRoute *route)
{
  if (route_matches_identity (self->desktop_route, route) ||
      route_matches_identity (self->file_route, route))
    return TRUE;
  if (self->extra_targets)
    for (guint i = 0; i < self->extra_targets->len; i++)
      {
        MultiTarget *target = g_ptr_array_index (self->extra_targets, i);
        if (route_matches_identity (target->route, route))
          return TRUE;
      }
  return FALSE;
}

static void
multi_target_free (MultiTarget *target)
{
  if (!target)
    return;
  target->stopping = TRUE;
  g_clear_handle_id (&target->reconnect_timer, g_source_remove);
  if (target->portal_cancellable)
    {
      g_cancellable_cancel (target->portal_cancellable);
      g_clear_object (&target->portal_cancellable);
    }
  if (target->own_session)
    {
      g_signal_handlers_disconnect_by_data (target->own_session, target);
      xdp_session_close (target->own_session);
      g_clear_object (&target->own_session);
    }
  if (target->player)
    {
      if (target->window && target->window->pair_player == target->player)
        close_pair_dialog (target->window);
      g_signal_handlers_disconnect_by_data (target->player, target);
      if (nd_file_player_busy (target->player))
        nd_file_player_stop (target->player);
      g_clear_object (&target->player);
    }
  g_clear_object (&target->own_media);
  g_clear_pointer (&target->source_label, g_free);
  g_clear_pointer (&target->audio_device, g_free);
  g_clear_pointer (&target->audio_label, g_free);
  g_clear_pointer (&target->route, nd_route_free);
  g_clear_pointer (&target->state, g_free);
  g_clear_pointer (&target->detail, g_free);
  g_free (target);
}

static void multi_target_start_player (MultiTarget *target);

static gboolean
multi_target_reconnect_cb (gpointer data)
{
  MultiTarget *target = data;
  target->reconnect_timer = 0;
  if (target->stopping || target->window->user_stopping)
    return G_SOURCE_REMOVE;
  multi_target_start_player (target);
  return G_SOURCE_REMOVE;
}

static void
multi_target_start_player (MultiTarget *target)
{
  NdWindow *self = target->window;
  g_clear_handle_id (&target->reconnect_timer, g_source_remove);
  g_free (target->state);
  target->state = g_strdup ("connecting");
  g_clear_pointer (&target->detail, g_free);

  XdpSession *sess = target->own_source ? target->own_session : self->session;
  guint32 node = target->own_source ? target->own_node : self->portal_node;
  guint32 stype = target->own_source ? target->own_source_type : self->portal_source_type;
  gboolean fill = target->own_source ? target->fill_window : self->fill_window;
  NdSourceSpec *media = target->own_source ? target->own_media : self->media;

  if (sess && node)
    {
      int fd = xdp_session_open_pipewire_remote (sess);
      if (!nd_capture_source_valid_fd (fd))
        {
          if (fd >= 0)
            close (fd);
          g_free (target->state);
          target->state = g_strdup ("error");
          target->detail = g_strdup (_("The PipeWire connection could not be opened."));
          render_multi_targets (self);
          return;
        }
      const gchar *adev = target->audio_device ? target->audio_device : "default";
      gboolean want_audio = g_strcmp0 (adev, "none") != 0;
      apply_airplay_credentials (self, target->player, target->route);
      nd_file_player_set_audio_device (target->player, adev);
      nd_file_player_start_desktop (target->player, target->route, fd, node,
                                    fill, want_audio,
                                    stype == ND_SCREEN_CAST_SOURCE_TYPE_WINDOW,
                                    target->economy, target->software);
    }
  else if (media)
    {
      apply_airplay_credentials (self, target->player, target->route);
      nd_file_player_start (target->player, media, target->route);
    }
  render_multi_targets (self);
}

static void
multi_target_own_portal_closed (XdpSession *session, MultiTarget *target)
{
  NdWindow *self = target->window;
  if (target->own_session != session)
    return;
  g_clear_object (&target->own_session);
  target->own_node = 0;
  g_ptr_array_remove (self->extra_targets, target);
  if (self->extra_targets->len == 0 && !primary_is_active (self))
    stop_cast (self);
  else
    render_multi_targets (self);
}

static void
multi_target_portal_started (GObject *object, GAsyncResult *result, gpointer data)
{
  MultiTarget *target = data;
  g_autoptr(GError) error = NULL;
  gboolean ok = xdp_session_start_finish (XDP_SESSION (object), result, &error);
  if (target->stopping || target->own_session != XDP_SESSION (object))
    return;
  NdWindow *self = target->window;
  if (!ok)
    {
      g_ptr_array_remove (self->extra_targets, target);
      if (self->extra_targets->len == 0 && !primary_is_active (self))
        stop_cast (self);
      else
        render_multi_targets (self);
      return;
    }
  guint32 node = 0, type = 0;
  GVariant *streams = xdp_session_get_streams (target->own_session);
  if (!streams || !nd_capture_source_parse_streams (streams, &node, &type, &error))
    {
      g_free (target->state);
      target->state = g_strdup ("error");
      target->detail = g_strdup (_("The portal did not return a usable PipeWire stream."));
      render_multi_targets (self);
      return;
    }
  target->own_node = node;
  target->own_source_type = type;
  target->fill_window = (type == ND_SCREEN_CAST_SOURCE_TYPE_WINDOW);
  g_free (target->source_label);
  target->source_label = g_strdup (type == ND_SCREEN_CAST_SOURCE_TYPE_VIRTUAL ? _("Virtual display") :
                                   type == ND_SCREEN_CAST_SOURCE_TYPE_WINDOW ? _("Independent window") :
                                   _("Independent screen"));
  multi_target_start_player (target);
}

static void
multi_target_portal_created (GObject *object, GAsyncResult *result, gpointer data)
{
  MultiTarget *target = data;
  g_autoptr(GError) error = NULL;
  g_autoptr(XdpSession) session =
    xdp_portal_create_screencast_session_finish (XDP_PORTAL (object), result, &error);
  if (target->stopping)
    {
      if (session)
        xdp_session_close (session);
      return;
    }
  NdWindow *self = target->window;
  if (!session)
    {
      g_free (target->state);
      target->state = g_strdup ("error");
      target->detail = g_strdup (_("The screen sharing portal could not create a session."));
      render_multi_targets (self);
      return;
    }
  target->own_session = g_steal_pointer (&session);
  g_signal_connect (target->own_session, "closed", G_CALLBACK (multi_target_own_portal_closed), target);
  XdpParent *parent = xdp_parent_new_gtk (GTK_WINDOW (self));
  xdp_session_start (target->own_session, parent, target->portal_cancellable,
                     multi_target_portal_started, target);
  xdp_parent_free (parent);
}

static void
multi_target_request_own_portal (MultiTarget *target, gboolean virtual_only)
{
  NdWindow *self = target->window;
  g_autoptr(GError) error = NULL;
  if (!self->portal)
    self->portal = xdp_portal_initable_new (&error);
  if (!self->portal)
    {
      g_free (target->state);
      target->state = g_strdup ("error");
      target->detail = g_strdup (_("The screen sharing portal could not create a session."));
      render_multi_targets (self);
      return;
    }
  g_free (target->state);
  target->state = g_strdup ("preparing");
  g_free (target->source_label);
  target->source_label = g_strdup (virtual_only ? _("Virtual display") : _("Choosing source…"));
  target->portal_cancellable = g_cancellable_new ();
  render_multi_targets (self);
  XdpOutputType outputs = virtual_only ? XDP_OUTPUT_VIRTUAL :
    (XDP_OUTPUT_MONITOR | XDP_OUTPUT_WINDOW | XDP_OUTPUT_VIRTUAL);
  xdp_portal_create_screencast_session (self->portal,
                                        outputs,
                                        XDP_SCREENCAST_FLAG_NONE, XDP_CURSOR_MODE_EMBEDDED,
                                        XDP_PERSIST_MODE_NONE, NULL,
                                        target->portal_cancellable,
                                        multi_target_portal_created, target);
}

static void
multi_target_file_picked (GObject *source, GAsyncResult *result, gpointer data)
{
  MultiTarget *target = data;
  g_autoptr(GError) error = NULL;
  g_autoptr(GFile) file = gtk_file_dialog_open_finish (GTK_FILE_DIALOG (source), result, &error);
  if (target->stopping)
    return;
  NdWindow *self = target->window;
  if (!file)
    {
      g_ptr_array_remove (self->extra_targets, target);
      if (self->extra_targets->len == 0 && !primary_is_active (self))
        stop_cast (self);
      else
        render_multi_targets (self);
      return;
    }
  target->own_media = nd_source_spec_new_file (file);
  g_autofree gchar *base = g_file_get_basename (file);
  g_free (target->source_label);
  target->source_label = base ? g_filename_display_name (base) : g_strdup (_("File"));
  multi_target_start_player (target);
}

static void
multi_target_pick_own_file (MultiTarget *target)
{
  NdWindow *self = target->window;
  g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new ();
  gtk_file_dialog_set_title (dialog, _("Choose media file for this receiver"));
  target->portal_cancellable = g_cancellable_new ();
  g_free (target->state);
  target->state = g_strdup ("preparing");
  g_free (target->source_label);
  target->source_label = g_strdup (_("Choosing file…"));
  render_multi_targets (self);
  gtk_file_dialog_open (dialog, GTK_WINDOW (self), target->portal_cancellable,
                        multi_target_file_picked, target);
}

static void
multi_target_state_cb (NdFilePlayer *player, const gchar *state, const gchar *detail, MultiTarget *target)
{
  NdWindow *self = target->window;
  if (target->stopping)
    return;

  if (self->pair_player == player && !g_str_equal (state, "pairing"))
    close_pair_dialog (self);

  if (g_str_equal (state, "pairing"))
    {
      g_free (target->state);
      target->state = g_strdup ("pairing");
      g_free (target->detail);
      target->detail = g_strdup (_("Waiting for AirPlay code…"));
      render_multi_targets (self);
      present_pair_dialog (self, player, target->route->name);
      return;
    }

  XdpSession *sess = target->own_source ? target->own_session : self->session;
  NdSourceSpec *media = target->own_source ? target->own_media : self->media;

  if (g_str_equal (state, "playing"))
    {
      target->was_confirmed = TRUE;
      target->reconnect_attempts = 0;
      g_clear_handle_id (&target->reconnect_timer, g_source_remove);
      if (g_strcmp0 (gtk_stack_get_visible_child_name (self->step_stack), "connect") == 0)
        gtk_stack_set_visible_child_name (self->step_stack, "stream");
    }
  else if (!self->user_stopping &&
           (sess || media) &&
           (target->was_confirmed || target->reconnect_attempts > 0) &&
           target->reconnect_attempts < MAX_RECONNECT_ATTEMPTS &&
           ((g_str_equal (state, "error") && nd_file_player_is_recoverable (player)) ||
            (g_str_equal (state, "ended") && sess && nd_file_player_was_confirmed (player))))
    {
      target->reconnect_attempts++;
      guint delay = reconnect_delay_seconds (target->reconnect_attempts);
      g_free (target->state);
      target->state = g_strdup ("reconnecting");
      g_free (target->detail);
      target->detail = g_strdup_printf (_("Reconnecting (%u/%u) in %u s…"),
                                        target->reconnect_attempts, MAX_RECONNECT_ATTEMPTS, delay);
      target->reconnect_timer = g_timeout_add_seconds (delay, multi_target_reconnect_cb, target);
      render_multi_targets (self);
      return;
    }

  g_free (target->state);
  target->state = g_strdup (state);
  g_free (target->detail);
  target->detail = detail && *detail ? g_strdup (detail) : NULL;
  render_multi_targets (self);
}

static gboolean
primary_is_active (NdWindow *self)
{
  return self->desktop_route != NULL || self->file_route != NULL || self->stream_sink != NULL;
}

static void
stop_primary_only (NdWindow *self)
{
  g_clear_handle_id (&self->reconnect_timer, g_source_remove);
  self->reconnect_attempts = 0;
  self->primary_was_streaming = FALSE;
  g_clear_object (&self->native_reconnect_target);

  if (self->desktop_route || self->file_route)
    {
      gboolean prev_stopping = self->user_stopping;
      self->user_stopping = TRUE;
      g_clear_pointer (&self->desktop_route, nd_route_free);
      g_clear_pointer (&self->file_route, nd_route_free);
      if (nd_file_player_busy (self->player))
        nd_file_player_stop (self->player);
      self->user_stopping = prev_stopping;
    }
  if (self->stream_sink || self->file_stream)
    {
      g_clear_handle_id (&self->file_drain, g_source_remove);
      if (self->stream_sink)
        {
          g_clear_signal_handler (&self->phase_handler, self->stream_sink);
          g_clear_signal_handler (&self->state_handler, self->stream_sink);
        }
      if (self->file_stream)
        {
          clear_native_position (self);
          g_signal_handlers_disconnect_by_data (self->file_stream, self);
          nd_file_stream_stop (self->file_stream);
        }
      g_ptr_array_set_size (self->sink_property_bindings, 0);
      nd_cast_session_stop (self->cast);
      g_clear_object (&self->file_stream);
      g_clear_object (&self->stream_sink);
      g_clear_object (&self->capture);
      g_list_store_remove_all (self->stream_sink_list_model);
    }

  if (!self->extra_targets || self->extra_targets->len == 0)
    {
      stop_cast (self);
      return;
    }
  render_multi_targets (self);
}

static void
primary_stop_clicked (GtkButton *button, NdWindow *self)
{
  stop_primary_only (self);
}

static void
multi_target_stop_clicked (GtkButton *button, MultiTarget *target)
{
  NdWindow *self = target->window;
  g_ptr_array_remove (self->extra_targets, target);
  if (self->extra_targets->len == 0 && !primary_is_active (self))
    {
      stop_cast (self);
      return;
    }
  render_multi_targets (self);
}

static void
multi_target_retry_clicked (GtkButton *button, MultiTarget *target)
{
  target->reconnect_attempts = 0;
  multi_target_start_player (target);
}

static void
target_config_response (AdwAlertDialog *dialog, const gchar *response, gpointer data)
{
  if (!g_str_equal (response, "apply"))
    return;
  NdWindow *self = g_object_get_data (G_OBJECT (dialog), "nd-window");
  MultiTarget *target = g_object_get_data (G_OBJECT (dialog), "nd-target");
  GtkDropDown *audio_dd = g_object_get_data (G_OBJECT (dialog), "audio-dd");
  GtkCheckButton *econ_cb = g_object_get_data (G_OBJECT (dialog), "econ-cb");
  GtkCheckButton *soft_cb = g_object_get_data (G_OBJECT (dialog), "soft-cb");
  if (!self || !audio_dd)
    return;

  const gchar *new_audio = audio_id_for_dropdown_index (self, gtk_drop_down_get_selected (audio_dd));
  gboolean new_econ = econ_cb && gtk_check_button_get_active (econ_cb);
  gboolean new_soft = soft_cb && gtk_check_button_get_active (soft_cb);

  if (target)
    {
      /* Verify target is still alive in extra_targets. */
      if (!self->extra_targets || !g_ptr_array_find (self->extra_targets, target, NULL))
        return;
      g_free (target->audio_device);
      target->audio_device = g_strdup (new_audio);
      g_free (target->audio_label);
      target->audio_label = audio_label_for_id (self, new_audio);
      target->economy = new_econ;
      target->software = new_soft;
      target->stopping = TRUE;
      if (nd_file_player_busy (target->player))
        nd_file_player_stop (target->player);
      target->stopping = FALSE;
      target->reconnect_attempts = 0;
      multi_target_start_player (target);
      return;
    }

  /* Reconfigure primary live desktop target on-the-fly without re-prompting portal. */
  if (self->desktop_route && self->session && self->portal_node)
    {
      g_free (self->primary_audio_device);
      self->primary_audio_device = g_strdup (new_audio);
      self->share_audio = g_strcmp0 (new_audio, "none") != 0;
      self->economy = new_econ;
      self->software = new_soft;
      gboolean prev_stopping = self->user_stopping;
      self->user_stopping = TRUE;
      if (nd_file_player_busy (self->player))
        nd_file_player_stop (self->player);
      self->user_stopping = prev_stopping;
      int fd = xdp_session_open_pipewire_remote (self->session);
      if (nd_capture_source_valid_fd (fd))
        {
          apply_airplay_credentials (self, self->player, self->desktop_route);
          nd_file_player_set_audio_device (self->player, self->primary_audio_device);
          nd_file_player_start_desktop (self->player, self->desktop_route, fd, self->portal_node,
                                        self->fill_window, self->share_audio,
                                        self->portal_source_type == ND_SCREEN_CAST_SOURCE_TYPE_WINDOW,
                                        self->economy, self->software);
          render_multi_targets (self);
        }
      else if (fd >= 0)
        close (fd);
    }
}

static void
show_target_config_dialog (NdWindow *self, MultiTarget *target)
{
  const gchar *name = target ? target->route->name :
                      self->desktop_route ? self->desktop_route->name : _("Receiver");
  const gchar *cur_audio = target ? target->audio_device : self->primary_audio_device;
  gboolean cur_econ = target ? target->economy : self->economy;
  gboolean cur_soft = target ? target->software : self->software;

  g_autofree gchar *title = g_strdup_printf ("%s · %s", _("Audio & Video Settings"), name);
  AdwDialog *dlg = adw_alert_dialog_new (title,
    _("Adjust audio routing (including Bluetooth devices and microphones) or video encoding for this receiver without interrupting other streams."));
  AdwAlertDialog *alert = ADW_ALERT_DIALOG (dlg);

  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
  guint sel = 0;
  g_autoptr(GtkStringList) model = build_audio_dropdown_model (self, cur_audio, &sel);
  GtkWidget *audio_dd = gtk_drop_down_new (G_LIST_MODEL (g_object_ref (model)), NULL);
  gtk_drop_down_set_selected (GTK_DROP_DOWN (audio_dd), sel);
  gtk_box_append (GTK_BOX (box), audio_dd);

  GtkWidget *econ_cb = gtk_check_button_new_with_label (_("Economy · 720p"));
  gtk_check_button_set_active (GTK_CHECK_BUTTON (econ_cb), cur_econ);
  gtk_box_append (GTK_BOX (box), econ_cb);

  GtkWidget *soft_cb = gtk_check_button_new_with_label (_("Software encoding"));
  gtk_check_button_set_active (GTK_CHECK_BUTTON (soft_cb), cur_soft);
  gtk_box_append (GTK_BOX (box), soft_cb);

  g_object_set_data (G_OBJECT (dlg), "nd-window", self);
  g_object_set_data (G_OBJECT (dlg), "nd-target", target);
  g_object_set_data (G_OBJECT (dlg), "audio-dd", audio_dd);
  g_object_set_data (G_OBJECT (dlg), "econ-cb", econ_cb);
  g_object_set_data (G_OBJECT (dlg), "soft-cb", soft_cb);

  adw_alert_dialog_set_extra_child (alert, box);
  adw_alert_dialog_add_responses (alert, "cancel", _("Cancel"), "apply", _("Apply"), NULL);
  adw_alert_dialog_set_default_response (alert, "apply");
  adw_alert_dialog_set_response_appearance (alert, "apply", ADW_RESPONSE_SUGGESTED);
  adw_alert_dialog_set_close_response (alert, "cancel");
  g_signal_connect_object (alert, "response", G_CALLBACK (target_config_response), self, 0);
  adw_dialog_present (dlg, GTK_WIDGET (self));
}

static void
primary_config_clicked (GtkButton *button, NdWindow *self)
{
  show_target_config_dialog (self, NULL);
}

static void
multi_target_config_clicked (GtkButton *button, MultiTarget *target)
{
  show_target_config_dialog (target->window, target);
}

static void
render_multi_targets (NdWindow *self)
{
  if (!self->multi_targets_list)
    return;
  GtkListBoxRow *old;
  while ((old = gtk_list_box_get_row_at_index (self->multi_targets_list, 0)))
    gtk_list_box_remove (self->multi_targets_list, GTK_WIDGET (old));

  gboolean has_extra = self->extra_targets && self->extra_targets->len > 0;
  gboolean has_primary = primary_is_active (self);
  gboolean show_panel = has_extra || (self->desktop_route != NULL);
  if (show_panel)
    {
      /* Show the initial receiver as an equal peer row with its own A/V config
       * and independent stop button. */
      if (has_primary)
        {
          const NdRoute *pr = self->desktop_route ? self->desktop_route : self->file_route;
          g_autofree gchar *title = NULL;
          g_autofree gchar *subtitle = NULL;
          if (pr)
            {
              title = g_strdup (pr->name);
              const gchar *st = self->reconnect_timer ? _("Reconnecting…") :
                                self->primary_was_streaming || self->file_route ? _("Streaming") :
                                _("Connecting…");
              g_autofree gchar *alabel = self->desktop_route ?
                audio_label_for_id (self, self->primary_audio_device) : NULL;
              subtitle = alabel ?
                g_strdup_printf ("%s · %s · %s · %s", pr->protocol, alabel,
                                 self->economy ? "720p" : "1080p", st) :
                g_strdup_printf ("%s · %s · %s", pr->protocol, pr->interface, st);
            }
          else if (self->stream_sink)
            {
              NdSinkState sink_state = ND_SINK_STATE_DISCONNECTED;
              g_object_get (self->stream_sink,
                            "display-name", &title,
                            "state", &sink_state,
                            NULL);
              const gchar *st = self->reconnect_timer ? _("Reconnecting…") :
                                sink_state == ND_SINK_STATE_STREAMING ? _("Streaming") :
                                _("Connecting…");
              g_autofree gchar *alabel = !self->file_stream ?
                audio_label_for_id (self, self->primary_audio_device) : NULL;
              subtitle = alabel ?
                g_strdup_printf ("%s · %s · %s", native_protocol (self->stream_sink), alabel, st) :
                g_strdup_printf ("%s · GND · %s", native_protocol (self->stream_sink), st);
            }
          if (title)
            {
              GtkWidget *row = adw_action_row_new ();
              adw_preferences_row_set_use_markup (ADW_PREFERENCES_ROW (row), FALSE);
              adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), title);
              if (subtitle)
                adw_action_row_set_subtitle (ADW_ACTION_ROW (row), subtitle);
              if (self->desktop_route && self->session)
                {
                  GtkWidget *cfg_btn = gtk_button_new_from_icon_name ("emblem-system-symbolic");
                  gtk_widget_set_valign (cfg_btn, GTK_ALIGN_CENTER);
                  gtk_widget_set_tooltip_text (cfg_btn, _("Audio & Video Settings"));
                  gtk_widget_add_css_class (cfg_btn, "flat");
                  g_signal_connect_object (cfg_btn, "clicked", G_CALLBACK (primary_config_clicked), self, 0);
                  adw_action_row_add_suffix (ADW_ACTION_ROW (row), cfg_btn);
                }
              GtkWidget *stop_btn = gtk_button_new_from_icon_name ("media-playback-stop-symbolic");
              gtk_widget_set_valign (stop_btn, GTK_ALIGN_CENTER);
              gtk_widget_set_tooltip_text (stop_btn, _("Stop this receiver"));
              gtk_widget_add_css_class (stop_btn, "flat");
              g_signal_connect_object (stop_btn, "clicked", G_CALLBACK (primary_stop_clicked), self, 0);
              adw_action_row_add_suffix (ADW_ACTION_ROW (row), stop_btn);
              gtk_list_box_append (self->multi_targets_list, row);
            }
        }
      for (guint i = 0; i < self->extra_targets->len; i++)
        {
          MultiTarget *target = g_ptr_array_index (self->extra_targets, i);
          GtkWidget *row = adw_action_row_new ();
          adw_preferences_row_set_use_markup (ADW_PREFERENCES_ROW (row), FALSE);
          adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), target->route->name);

          const gchar *status = _("Connecting…");
          if (g_strcmp0 (target->state, "playing") == 0)
            status = _("Streaming");
          else if (g_strcmp0 (target->state, "preparing") == 0)
            status = _("Preparing…");
          else if (g_strcmp0 (target->state, "pairing") == 0)
            status = target->detail ? target->detail : _("Waiting for AirPlay code…");
          else if (g_strcmp0 (target->state, "reconnecting") == 0)
            status = target->detail ? target->detail : _("Reconnecting…");
          else if (g_strcmp0 (target->state, "error") == 0)
            status = target->detail ? target->detail : _("Connection lost");
          else if (g_strcmp0 (target->state, "ended") == 0)
            status = _("Ended");

          gboolean is_desktop = (target->own_source && target->own_session != NULL) ||
                                (!target->own_source && self->session != NULL);
          const gchar *src_lbl = target->source_label ? target->source_label : _("Shared source");
          g_autofree gchar *subtitle = is_desktop ?
            g_strdup_printf ("%s · %s · %s · %s · %s",
                             src_lbl,
                             target->audio_label ? target->audio_label : _("Default audio"),
                             target->economy ? "720p" : "1080p",
                             target->route->protocol,
                             status) :
            g_strdup_printf ("%s · %s · %s",
                             src_lbl,
                             target->route->protocol,
                             status);
          adw_action_row_set_subtitle (ADW_ACTION_ROW (row), subtitle);

          if (is_desktop)
            {
              GtkWidget *cfg_btn = gtk_button_new_from_icon_name ("emblem-system-symbolic");
              gtk_widget_set_valign (cfg_btn, GTK_ALIGN_CENTER);
              gtk_widget_set_tooltip_text (cfg_btn, _("Audio & Video Settings"));
              gtk_widget_add_css_class (cfg_btn, "flat");
              g_signal_connect (cfg_btn, "clicked", G_CALLBACK (multi_target_config_clicked), target);
              adw_action_row_add_suffix (ADW_ACTION_ROW (row), cfg_btn);
            }

          if (g_strcmp0 (target->state, "error") == 0 ||
              g_strcmp0 (target->state, "reconnecting") == 0 ||
              g_strcmp0 (target->state, "ended") == 0)
            {
              GtkWidget *retry = gtk_button_new_from_icon_name ("view-refresh-symbolic");
              gtk_widget_set_valign (retry, GTK_ALIGN_CENTER);
              gtk_widget_set_tooltip_text (retry, _("Reconnect"));
              gtk_widget_add_css_class (retry, "flat");
              g_signal_connect (retry, "clicked", G_CALLBACK (multi_target_retry_clicked), target);
              adw_action_row_add_suffix (ADW_ACTION_ROW (row), retry);
            }

          GtkWidget *stop_btn = gtk_button_new_from_icon_name ("media-playback-stop-symbolic");
          gtk_widget_set_valign (stop_btn, GTK_ALIGN_CENTER);
          gtk_widget_set_tooltip_text (stop_btn, _("Stop this receiver"));
          gtk_widget_add_css_class (stop_btn, "flat");
          g_signal_connect (stop_btn, "clicked", G_CALLBACK (multi_target_stop_clicked), target);
          adw_action_row_add_suffix (ADW_ACTION_ROW (row), stop_btn);

          gtk_list_box_append (self->multi_targets_list, row);
        }
    }

  gtk_widget_set_visible (self->multi_targets_box, show_panel);
  guint total_active = (has_primary ? 1 : 0) + (self->extra_targets ? self->extra_targets->len : 0);
  if (has_extra && !has_primary)
    {
      g_autofree gchar *summary = total_active == 1 ?
        g_strdup (_("Active cast · 1 receiver")) :
        g_strdup_printf (_("Active cast · %u receivers"), total_active);
      gtk_label_set_text (self->stream_state_label, summary);
    }
  gtk_button_set_label (self->stream_cancel, total_active > 1 ? _("Stop All") : _("Cancel"));
  gboolean can_add = !self->test_pattern && !self->test_file &&
                     (self->session != NULL || self->file_route != NULL ||
                      self->file_stream != NULL || (self->media != NULL && has_extra) || has_extra);
  gtk_widget_set_visible (GTK_WIDGET (self->add_target_button), can_add);
  gboolean can_audio_out = !self->test_pattern && !self->test_file &&
                           self->session != NULL &&
                           self->audio_devices && self->audio_devices->len > 0;
  gtk_widget_set_visible (GTK_WIDGET (self->audio_outputs_button), can_audio_out);
}

typedef enum
{
  ADD_SOURCE_SHARED = 0,
  ADD_SOURCE_NEW_PORTAL,
  ADD_SOURCE_NEW_VIRTUAL,
  ADD_SOURCE_NEW_FILE
} AddSourceMode;

static void
add_extra_target_full (NdWindow      *self,
                       const NdRoute *route,
                       AddSourceMode  source_mode,
                       const gchar   *audio_device,
                       gboolean       economy,
                       gboolean       software)
{
  if (!route || route_is_active (self, route))
    return;
  gboolean needs_desktop = (source_mode == ADD_SOURCE_NEW_PORTAL ||
                            source_mode == ADD_SOURCE_NEW_VIRTUAL ||
                            (source_mode == ADD_SOURCE_SHARED && self->session != NULL));
  if (needs_desktop && !nd_route_supports_desktop (route))
    return;

  MultiTarget *target = g_new0 (MultiTarget, 1);
  target->window = self;
  target->route = nd_route_copy (route);
  target->player = nd_file_player_new ();
  target->state = g_strdup ("connecting");
  target->own_source = (source_mode != ADD_SOURCE_SHARED);
  target->economy = economy;
  target->software = software;
  target->audio_device = g_strdup (audio_device && *audio_device ? audio_device : "default");
  target->audio_label = audio_label_for_id (self, target->audio_device);
  if (source_mode == ADD_SOURCE_SHARED)
    target->source_label = g_strdup (_("Shared source"));
  g_signal_connect_object (target->player, "credentials",
                           G_CALLBACK (store_airplay_credentials), self, 0);
  g_signal_connect (target->player, "state", G_CALLBACK (multi_target_state_cb), target);
  g_ptr_array_add (self->extra_targets, target);

  if (source_mode == ADD_SOURCE_NEW_PORTAL)
    multi_target_request_own_portal (target, FALSE);
  else if (source_mode == ADD_SOURCE_NEW_VIRTUAL)
    multi_target_request_own_portal (target, TRUE);
  else if (source_mode == ADD_SOURCE_NEW_FILE)
    multi_target_pick_own_file (target);
  else
    multi_target_start_player (target);
}

static void
add_extra_target (NdWindow *self, const NdRoute *route)
{
  add_extra_target_full (self, route, ADD_SOURCE_SHARED,
                         self->primary_audio_device ? self->primary_audio_device : "default",
                         self->economy, self->software);
}

static void
launch_pending_extra_targets (NdWindow *self)
{
  if (!self->pending_extra_routes || self->pending_extra_routes->len == 0)
    return;
  for (guint i = 0; i < self->pending_extra_routes->len; i++)
    add_extra_target (self, g_ptr_array_index (self->pending_extra_routes, i));
  g_ptr_array_set_size (self->pending_extra_routes, 0);
}

static void
stop_all_extra_targets (NdWindow *self)
{
  if (self->add_target_dialog)
    adw_dialog_force_close (g_steal_pointer (&self->add_target_dialog));
  if (self->pending_extra_routes)
    g_ptr_array_set_size (self->pending_extra_routes, 0);
  if (self->extra_targets)
    g_ptr_array_set_size (self->extra_targets, 0);
  render_multi_targets (self);
}

static void
add_target_row_activated (GtkListBox *box, GtkListBoxRow *row, NdWindow *self)
{
  NdRoute *route = g_object_get_data (G_OBJECT (row), "go-route");
  AdwDialog *dlg = self->add_target_dialog;
  AddSourceMode mode = ADD_SOURCE_SHARED;
  g_autofree gchar *audio_dev = g_strdup (self->primary_audio_device ? self->primary_audio_device : "default");
  gboolean econ = self->economy;
  gboolean soft = self->software;

  if (dlg)
    {
      GtkDropDown *src_dd = g_object_get_data (G_OBJECT (dlg), "source-dd");
      GtkDropDown *aud_dd = g_object_get_data (G_OBJECT (dlg), "audio-dd");
      GtkCheckButton *econ_cb = g_object_get_data (G_OBJECT (dlg), "econ-cb");
      GtkCheckButton *soft_cb = g_object_get_data (G_OBJECT (dlg), "soft-cb");
      if (src_dd)
        mode = (AddSourceMode) gtk_drop_down_get_selected (src_dd);
      if (aud_dd)
        {
          g_free (audio_dev);
          audio_dev = g_strdup (audio_id_for_dropdown_index (self, gtk_drop_down_get_selected (aud_dd)));
        }
      if (econ_cb)
        econ = gtk_check_button_get_active (econ_cb);
      if (soft_cb)
        soft = gtk_check_button_get_active (soft_cb);
      adw_dialog_force_close (g_steal_pointer (&self->add_target_dialog));
    }
  if (route)
    add_extra_target_full (self, route, mode, audio_dev, econ, soft);
}

static void
add_target_dialog_closed (AdwDialog *dialog, NdWindow *self)
{
  if (self->add_target_dialog == dialog)
    self->add_target_dialog = NULL;
}

static void
show_add_target_dialog (NdWindow *self)
{
  if (self->add_target_dialog ||
      (!self->session && !self->file_route && !self->file_stream &&
       !(self->extra_targets && self->extra_targets->len > 0)))
    return;
  AdwDialog *dialog = adw_dialog_new ();
  adw_dialog_set_title (dialog, _("Add receiver"));
  adw_dialog_set_content_width (dialog, 420);
  adw_dialog_set_content_height (dialog, 520);
  self->add_target_dialog = dialog;
  g_signal_connect_object (dialog, "closed", G_CALLBACK (add_target_dialog_closed), self, 0);

  GtkWidget *toolbar = adw_toolbar_view_new ();
  adw_toolbar_view_add_top_bar (ADW_TOOLBAR_VIEW (toolbar), adw_header_bar_new ());

  GtkWidget *outer = gtk_box_new (GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_top (outer, 12);
  gtk_widget_set_margin_bottom (outer, 12);
  gtk_widget_set_margin_start (outer, 12);
  gtk_widget_set_margin_end (outer, 12);

  /* Modular source selection */
  GtkWidget *src_lbl = gtk_label_new (_("Video source"));
  gtk_label_set_xalign (GTK_LABEL (src_lbl), 0);
  gtk_widget_add_css_class (src_lbl, "heading");
  gtk_box_append (GTK_BOX (outer), src_lbl);

  const char *src_items[] = {
    _("Share current source"),
    _("New window or screen…"),
    _("New virtual display (1080p)"),
    _("Different local file…"),
    NULL
  };
  GtkWidget *src_dd = gtk_drop_down_new_from_strings (src_items);
  gtk_drop_down_set_selected (GTK_DROP_DOWN (src_dd), 0);
  gtk_box_append (GTK_BOX (outer), src_dd);

  /* Modular audio selection */
  GtkWidget *aud_lbl = gtk_label_new (_("Audio source"));
  gtk_label_set_xalign (GTK_LABEL (aud_lbl), 0);
  gtk_widget_add_css_class (aud_lbl, "heading");
  gtk_box_append (GTK_BOX (outer), aud_lbl);

  guint audio_sel = 0;
  g_autoptr(GtkStringList) audio_model = build_audio_dropdown_model (self, self->primary_audio_device, &audio_sel);
  GtkWidget *aud_dd = gtk_drop_down_new (G_LIST_MODEL (g_object_ref (audio_model)), NULL);
  gtk_drop_down_set_selected (GTK_DROP_DOWN (aud_dd), audio_sel);
  gtk_box_append (GTK_BOX (outer), aud_dd);

  /* Modular video encoding profile */
  GtkWidget *opts_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);
  GtkWidget *econ_cb = gtk_check_button_new_with_label (_("Economy · 720p"));
  gtk_check_button_set_active (GTK_CHECK_BUTTON (econ_cb), self->economy);
  GtkWidget *soft_cb = gtk_check_button_new_with_label (_("Software encoding"));
  gtk_check_button_set_active (GTK_CHECK_BUTTON (soft_cb), self->software);
  gtk_box_append (GTK_BOX (opts_row), econ_cb);
  gtk_box_append (GTK_BOX (opts_row), soft_cb);
  gtk_box_append (GTK_BOX (outer), opts_row);

  g_object_set_data (G_OBJECT (dialog), "source-dd", src_dd);
  g_object_set_data (G_OBJECT (dialog), "audio-dd", aud_dd);
  g_object_set_data (G_OBJECT (dialog), "econ-cb", econ_cb);
  g_object_set_data (G_OBJECT (dialog), "soft-cb", soft_cb);

  GtkWidget *rec_lbl = gtk_label_new (_("Choose target receiver"));
  gtk_label_set_xalign (GTK_LABEL (rec_lbl), 0);
  gtk_widget_add_css_class (rec_lbl, "heading");
  gtk_box_append (GTK_BOX (outer), rec_lbl);

  GtkWidget *list = gtk_list_box_new ();
  gtk_widget_add_css_class (list, "boxed-list");
  g_signal_connect_object (list, "row-activated", G_CALLBACK (add_target_row_activated), self, 0);

  const gchar *network = selected_network (self);
  GPtrArray *routes = nd_route_store_list (self->routes);
  guint added = 0;
  for (guint i = 0; i < routes->len; i++)
    {
      const NdRoute *route = g_ptr_array_index (routes, i);
      if ((*network && g_strcmp0 (network, route->interface)) ||
          route_is_active (self, route))
        continue;
      GtkWidget *row = adw_action_row_new ();
      adw_preferences_row_set_use_markup (ADW_PREFERENCES_ROW (row), FALSE);
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), route->name);
      g_autofree gchar *subtitle = g_strdup_printf ("%s · %s · Go2TV%s",
                                                    route->protocol, route->interface,
                                                    route->audio_only ? _(" · Audio only") : "");
      adw_action_row_set_subtitle (ADW_ACTION_ROW (row), subtitle);
      gtk_list_box_row_set_activatable (GTK_LIST_BOX_ROW (row), TRUE);
      g_object_set_data_full (G_OBJECT (row), "go-route", nd_route_copy (route),
                              (GDestroyNotify) nd_route_free);
      gtk_list_box_append (GTK_LIST_BOX (list), row);
      added++;
    }

  if (added > 0)
    gtk_box_append (GTK_BOX (outer), list);
  else
    {
      GtkWidget *empty = adw_status_page_new ();
      adw_status_page_set_icon_name (ADW_STATUS_PAGE (empty), "video-display-symbolic");
      adw_status_page_set_title (ADW_STATUS_PAGE (empty), _("No other receivers available"));
      adw_status_page_set_description (ADW_STATUS_PAGE (empty),
                                       _("All compatible receivers are already active or none were discovered."));
      gtk_box_append (GTK_BOX (outer), empty);
    }

  GtkWidget *scroll = gtk_scrolled_window_new ();
  gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll),
                                  GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll), outer);
  adw_toolbar_view_set_content (ADW_TOOLBAR_VIEW (toolbar), scroll);
  adw_dialog_set_child (dialog, toolbar);
  adw_dialog_present (dialog, GTK_WIDGET (self));
}

static gboolean
primary_reconnect_cb (gpointer data)
{
  NdWindow *self = data;
  self->reconnect_timer = 0;
  if (self->user_stopping || !self->session || !self->portal_node)
    return G_SOURCE_REMOVE;

  if (self->desktop_route)
    {
      int fd = xdp_session_open_pipewire_remote (self->session);
      if (!nd_capture_source_valid_fd (fd))
        {
          if (fd >= 0)
            close (fd);
          capture_failed (self, _("The PipeWire connection could not be reopened for reconnection."));
          return G_SOURCE_REMOVE;
        }
      self->diagnostic_phase = _("Reconnecting…");
      update_diagnostics (self);
      apply_airplay_credentials (self, self->player, self->desktop_route);
      nd_file_player_set_audio_device (self->player, self->primary_audio_device);
      nd_file_player_start_desktop (self->player, self->desktop_route, fd, self->portal_node,
                                    self->fill_window,
                                    self->share_audio && g_strcmp0 (self->primary_audio_device, "none") != 0,
                                    self->portal_source_type == ND_SCREEN_CAST_SOURCE_TYPE_WINDOW,
                                    self->economy, self->software);
      return G_SOURCE_REMOVE;
    }

  if (self->native_reconnect_target)
    {
      g_autoptr(NdSourceSpec) source = nd_source_spec_new_desktop ();
      guint64 generation = nd_cast_session_begin (self->cast, self->native_reconnect_target, source);
      if (!generation)
        {
          stop_cast (self);
          return G_SOURCE_REMOVE;
        }
      CastRequest *request = cast_request_new (self, generation);
      request->node = self->portal_node;
      request->source_type = self->portal_source_type;
      self->diagnostic_phase = _("Reconnecting…");
      update_diagnostics (self);
      if (self->share_audio)
        prepare_audio (self, generation, self->portal_node, self->portal_source_type);
      else
        {
          start_native_capture (self, request);
          cast_request_free (request);
        }
    }
  return G_SOURCE_REMOVE;
}

static gboolean
schedule_primary_reconnect (NdWindow *self, gboolean native_mode)
{
  if (self->user_stopping || !self->session || !self->portal_node ||
      self->reconnect_attempts >= MAX_RECONNECT_ATTEMPTS)
    return FALSE;

  g_clear_handle_id (&self->reconnect_timer, g_source_remove);
  if (native_mode)
    {
      if (self->stream_sink)
        {
          g_clear_signal_handler (&self->phase_handler, self->stream_sink);
          g_clear_signal_handler (&self->state_handler, self->stream_sink);
        }
      g_ptr_array_set_size (self->sink_property_bindings, 0);
      nd_cast_session_stop (self->cast);
      g_clear_object (&self->stream_sink);
      g_clear_object (&self->capture);
      if (self->pulse)
        {
          nd_pulseaudio_unload (self->pulse);
          g_clear_object (&self->pulse);
        }
    }

  self->reconnect_attempts++;
  guint delay = reconnect_delay_seconds (self->reconnect_attempts);
  g_autofree gchar *status = g_strdup_printf (
    _("Unstable connection — reconnecting (%u/%u) in %u s…"),
    self->reconnect_attempts, MAX_RECONNECT_ATTEMPTS, delay);
  self->diagnostic_phase = _("Reconnecting…");
  if (self->diagnostic_timer)
    update_diagnostics (self);
  gtk_label_set_text (self->connect_state_label, status);
  if (self->extra_targets && self->extra_targets->len > 0)
    gtk_label_set_text (self->stream_state_label, status);
  else
    gtk_stack_set_visible_child_name (self->step_stack, "connect");
  self->reconnect_timer = g_timeout_add_seconds (delay, primary_reconnect_cb, self);
  return TRUE;
}

static void
update_multi_cast_bar (NdWindow *self)
{
  if (!self->multi_cast_bar)
    return;
  guint count = (self->selected_routes ? g_hash_table_size (self->selected_routes) : 0) +
                (self->selected_native_sink ? 1 : 0);
  gtk_widget_set_visible (self->multi_cast_bar, count > 0);
  if (count > 0)
    {
      g_autofree gchar *label = count == 1 ?
        g_strdup (_("Cast to 1 device")) :
        g_strdup_printf (_("Cast to %u devices"), count);
      gtk_button_set_label (self->multi_cast_start, label);

      gboolean can_relay = self->receiver_page && nd_receiver_page_is_running (self->receiver_page);
      gtk_widget_set_visible (GTK_WIDGET (self->multi_relay_start), can_relay);
      if (can_relay)
        {
          g_autofree gchar *rlabel = count == 1 ?
            g_strdup (_("Relay to 1 device")) :
            g_strdup_printf (_("Relay to %u devices"), count);
          gtk_button_set_label (self->multi_relay_start, rlabel);
        }
    }
}

static void
route_check_toggled (GtkCheckButton *check, NdWindow *self)
{
  NdRoute *route = g_object_get_data (G_OBJECT (check), "go-route");
  if (!route)
    return;
  g_autofree gchar *key = route_identity_key (route);
  if (gtk_check_button_get_active (check))
    g_hash_table_replace (self->selected_routes, g_steal_pointer (&key), nd_route_copy (route));
  else
    g_hash_table_remove (self->selected_routes, key);
  update_multi_cast_bar (self);
}

static void
native_check_toggled (GtkCheckButton *check, NdWindow *self)
{
  NdSink *sink = g_object_get_data (G_OBJECT (check), "native-sink");
  if (!sink)
    return;
  if (gtk_check_button_get_active (check))
    {
      g_set_object (&self->selected_native_sink, sink);
      queue_routes (self);
    }
  else if (self->selected_native_sink == sink)
    g_clear_object (&self->selected_native_sink);
  update_multi_cast_bar (self);
}

static void
multi_cast_clear_clicked (NdWindow *self)
{
  g_hash_table_remove_all (self->selected_routes);
  g_clear_object (&self->selected_native_sink);
  update_multi_cast_bar (self);
  queue_routes (self);
}

static void
relay_mode_changed (GtkDropDown *choice, GParamSpec *pspec, NdWindow *self)
{
  const gchar *key = g_object_get_data (G_OBJECT (choice), "relay-key");
  guint mode = gtk_drop_down_get_selected (choice);
  if (mode > 0 && mode <= 3)
    g_hash_table_replace (self->relay_modes, g_strdup (key), GUINT_TO_POINTER (mode));
  else
    g_hash_table_remove (self->relay_modes, key);
}

static gchar *
native_relay_key (NdSink *sink)
{
  g_autofree gchar *uuid = NULL;
  g_object_get (sink, "uuid", &uuid, NULL);
  if (uuid && *uuid)
    return g_strdup_printf ("native|%s", uuid);
  return g_strdup_printf ("native|%p", (void *) sink);
}

static void
add_relay_mode (NdWindow *self, GtkWidget *row, GtkWidget *check)
{
  if (!self->receiver_page || !nd_receiver_page_is_running (self->receiver_page))
    return;
  NdRoute *route = g_object_get_data (G_OBJECT (check), "go-route");
  NdSink *sink = g_object_get_data (G_OBJECT (check), "native-sink");
  if ((!route && !sink) || (route && route->audio_only))
    return;

  gchar *key = route ? route_identity_key (route) : native_relay_key (sink);
  const gchar *choices[] = { _("Automatic"), _("A/V"), _("Video"), _("Audio"), NULL };
  GtkWidget *choice = gtk_drop_down_new_from_strings (choices);
  gtk_widget_set_valign (choice, GTK_ALIGN_CENTER);
  gtk_widget_set_tooltip_text (choice, _("Relay tracks for this device. Automatic uses the receiver setting."));
  gtk_accessible_update_property (GTK_ACCESSIBLE (choice), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  _("Relay tracks for this device"), -1);
  gtk_drop_down_set_selected (GTK_DROP_DOWN (choice),
                              GPOINTER_TO_UINT (g_hash_table_lookup (self->relay_modes, key)));
  g_object_set_data_full (G_OBJECT (choice), "relay-key", key, g_free);
  g_signal_connect_object (choice, "notify::selected", G_CALLBACK (relay_mode_changed), self, 0);
  g_object_bind_property (check, "active", choice, "visible", G_BINDING_SYNC_CREATE);
  adw_action_row_add_suffix (ADW_ACTION_ROW (row), choice);
}

static const gchar *
relay_override (NdWindow *self, const gchar *key)
{
  switch (GPOINTER_TO_UINT (g_hash_table_lookup (self->relay_modes, key)))
    {
    case 1: return "av";
    case 2: return "video";
    case 3: return "audio";
    default: return NULL;
    }
}

static void
relay_to_checked_targets (NdWindow *self, const gchar *stream_id)
{
  if (!self->receiver_page)
    return;
  if (self->selected_native_sink)
    {
      g_autofree gchar *name = NULL;
      g_object_get (self->selected_native_sink, "display-name", &name, NULL);
      g_autofree gchar *key = native_relay_key (self->selected_native_sink);
      nd_receiver_page_relay_to_sink (self->receiver_page, stream_id,
                                      self->selected_native_sink, name, relay_override (self, key));
    }
  GHashTableIter iter;
  gpointer val;
  g_hash_table_iter_init (&iter, self->selected_routes);
  while (g_hash_table_iter_next (&iter, NULL, &val))
    {
      const NdRoute *r = val;
      g_autofree gchar *key = route_identity_key (r);
      nd_receiver_page_relay_to_route (self->receiver_page, stream_id, r,
                                       r->audio_only ? "audio" : relay_override (self, key));
    }
}

static void
multi_relay_start_clicked (NdWindow *self)
{
  relay_to_checked_targets (self, NULL);
}

static void
multi_cast_start_clicked (NdWindow *self)
{
  if (self->update_routes || nd_file_player_busy (self->player) ||
      nd_cast_session_get_source (self->cast))
    return;

  if (file_mode (self) && !self->media)
    {
      choose_media (self);
      return;
    }

  g_autoptr(NdSink) native_target = g_steal_pointer (&self->selected_native_sink);
  g_autoptr(GPtrArray) chosen = g_ptr_array_new_with_free_func ((GDestroyNotify) nd_route_free);
  GHashTableIter iter;
  gpointer val;
  g_hash_table_iter_init (&iter, self->selected_routes);
  while (g_hash_table_iter_next (&iter, NULL, &val))
    {
      const NdRoute *r = val;
      if (file_mode (self) || nd_route_supports_desktop (r))
        g_ptr_array_add (chosen, nd_route_copy (r));
    }
  g_hash_table_remove_all (self->selected_routes);
  update_multi_cast_bar (self);

  if (!native_target && chosen->len == 0)
    {
      queue_routes (self);
      return;
    }

  g_ptr_array_set_size (self->pending_extra_routes, 0);
  if (native_target)
    {
      for (guint i = 0; i < chosen->len; i++)
        g_ptr_array_add (self->pending_extra_routes, nd_route_copy (g_ptr_array_index (chosen, i)));
      if (file_mode (self))
        {
          NdSink *ft = file_target (self, native_target);
          if (ft)
            {
              start_native_file (self, ft, NULL);
              launch_pending_extra_targets (self);
            }
          else if (chosen->len > 0)
            {
              g_ptr_array_remove_index (self->pending_extra_routes, 0);
              show_go_route (self, g_ptr_array_index (chosen, 0));
            }
        }
      else
        {
          g_autoptr(NdSourceSpec) source = nd_source_spec_new_desktop ();
          NdSink *target = native_target;
          if (ND_IS_META_SINK (target) && transport_is_p2p (target))
            target = nd_meta_sink_get_sink (ND_META_SINK (target));
          if (target)
            begin_native (self, target, source, NULL);
        }
    }
  else
    {
      for (guint i = 1; i < chosen->len; i++)
        g_ptr_array_add (self->pending_extra_routes, nd_route_copy (g_ptr_array_index (chosen, i)));
      show_go_route (self, g_ptr_array_index (chosen, 0));
    }
  /* Refresh checkboxes AFTER show_go_route/begin_native so self->update_routes
   * does not block show_go_route from starting. */
  queue_routes (self);
}

static gboolean
is_self_receiver_sink (NdWindow *self, NdSink *sink)
{
  if (!self->receiver_page || !nd_receiver_page_is_running (self->receiver_page))
    return FALSE;
  const gchar *rname = nd_receiver_page_get_receiver_name (self->receiver_page);
  if (!rname || !*rname)
    return FALSE;
  g_autofree gchar *dname = NULL;
  g_object_get (sink, "display-name", &dname, NULL);
  if (!dname)
    return FALSE;
  if (g_ascii_strcasecmp (dname, rname) == 0)
    return TRUE;
  g_autofree gchar *prefix = g_strdup_printf ("%s #", rname);
  return g_str_has_prefix (dname, prefix);
}

static gboolean
render_routes (gpointer data)
{
  NdWindow *self = data;
  GListModel *model = G_LIST_MODEL (self->find_sink_list_model);
  GPtrArray *routes = nd_route_store_list (self->routes);
  g_autoptr(GHashTable) matched = g_hash_table_new (NULL, NULL);
  const gchar *network = selected_network (self);
  GtkListBoxRow *old;
  gboolean has_p2p = FALSE;
  self->update_routes = 0;
  while ((old = gtk_list_box_get_row_at_index (self->find_sink_list, 0)))
    gtk_list_box_remove (self->find_sink_list, GTK_WIDGET (old));

  for (guint i = 0; i < g_list_model_get_n_items (model); i++)
    {
      g_autoptr(NdSink) sink = g_list_model_get_item (model, i);
      if (is_self_receiver_sink (self, sink))
        continue;
      if (*network && !nd_route_sink_on_interface (sink, network))
        continue;
      NdSink *target = ND_IS_META_SINK (sink) ? nd_meta_sink_get_sink (ND_META_SINK (sink)) : sink;
      has_p2p |= ND_IS_WFD_P2P_SINK (target);
#ifdef ND_TEST_P2P_TIMEOUT
      has_p2p |= ND_IS_DUMMY_WFD_SINK (target);
#endif
      GtkWidget *row = nd_sink_row_new (sink);
      const gchar *iface = network;
      for (guint j = 0; j < routes->len; j++)
        {
          NdRoute *route = g_ptr_array_index (routes, j);
          if ((*network && g_strcmp0 (network, route->interface)) ||
              g_hash_table_contains (matched, route) || !nd_route_matches_sink (route, sink))
            continue;
          g_hash_table_add (matched, route);
          iface = route->interface;
          if (file_mode (self))
            {
              g_object_set_data_full (G_OBJECT (row), "go-route", nd_route_copy (route),
                                      (GDestroyNotify) nd_route_free);
              break;
            }
          GtkWidget *button = gtk_button_new_with_label ("Go2TV");
          gtk_widget_set_valign (button, GTK_ALIGN_CENTER);
          gtk_widget_set_tooltip_text (button, route->audio_only ?
                                       _("Audio only") : _("Share the desktop through Go2TV"));
          gtk_widget_set_sensitive (button, !route->audio_only);
          g_object_set_data_full (G_OBJECT (button), "go-route", nd_route_copy (route),
                                  (GDestroyNotify) nd_route_free);
          g_signal_connect_object (button, "clicked", G_CALLBACK (go_route_clicked), self, 0);
          adw_action_row_add_suffix (ADW_ACTION_ROW (row), button);
        }
      g_autofree gchar *subtitle = g_strdup_printf ("%s · GND · %s%s%s",
        native_protocol (sink), self->test_pattern ? _("Test pattern") : _("Desktop"),
        *iface ? " · " : "", iface);
      if (file_mode (self))
        {
          gboolean native_file = file_target (self, sink) != NULL;
          gboolean available = native_file || g_object_get_data (G_OBJECT (row), "go-route") != NULL;
          gtk_widget_set_sensitive (row, available);
          g_free (subtitle);
          subtitle = g_strdup_printf ("%s%s%s · %s", native_protocol (sink), *iface ? " · " : "", iface,
                                      native_file ? _("GND · File") :
                                      available ? _("Go2TV · File") : _("File playback unavailable"));
        }
      adw_action_row_set_subtitle (ADW_ACTION_ROW (row), subtitle);
      if (!self->test_pattern && !self->test_file && gtk_widget_get_sensitive (row))
        {
          GtkWidget *check = gtk_check_button_new ();
          gtk_widget_set_valign (check, GTK_ALIGN_CENTER);
          gtk_widget_set_tooltip_text (check, _("Select for multi-device casting"));
          NdRoute *matched_route = file_mode (self) ? g_object_get_data (G_OBJECT (row), "go-route") : NULL;
          if (matched_route)
            {
              g_autofree gchar *key = route_identity_key (matched_route);
              gtk_check_button_set_active (GTK_CHECK_BUTTON (check),
                                           g_hash_table_contains (self->selected_routes, key));
              g_object_set_data_full (G_OBJECT (check), "go-route", nd_route_copy (matched_route),
                                      (GDestroyNotify) nd_route_free);
              g_signal_connect_object (check, "toggled", G_CALLBACK (route_check_toggled), self, 0);
            }
          else
            {
              gtk_check_button_set_active (GTK_CHECK_BUTTON (check),
                                           self->selected_native_sink == sink);
              g_object_set_data_full (G_OBJECT (check), "native-sink", g_object_ref (sink),
                                      g_object_unref);
              g_signal_connect_object (check, "toggled", G_CALLBACK (native_check_toggled), self, 0);
            }
          add_relay_mode (self, row, check);
          adw_action_row_add_prefix (ADW_ACTION_ROW (row), check);
        }
      gtk_list_box_append (self->find_sink_list, row);
    }
  for (guint i = 0; i < routes->len; i++)
    {
      NdRoute *route = g_ptr_array_index (routes, i);
      if (g_hash_table_contains (matched, route) ||
          (*network && g_strcmp0 (network, route->interface)))
        continue;
      GtkWidget *row = adw_action_row_new ();
      adw_preferences_row_set_use_markup (ADW_PREFERENCES_ROW (row), FALSE);
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), route->name);
      const gchar *capability = _("Live desktop");
      if (route->audio_only)
        capability = _("Audio only");
      else if (file_mode (self))
        capability = _("File");
      else if (!nd_route_supports_desktop (route))
        capability = _("Desktop sharing requires HLS support.");
      else if (g_str_equal (route->protocol, "airplay"))
        capability = _("Live desktop may lag by several seconds");
      else if (g_str_equal (route->protocol, "dlna"))
        capability = _("Desktop requires support for live streams");
      gboolean selectable = nd_route_supports_desktop (route) || file_mode (self) ||
                            (self->receiver_page && nd_receiver_page_is_running (self->receiver_page));
      gtk_widget_set_sensitive (row, selectable);
      g_autofree gchar *subtitle = g_strdup_printf ("%s · %s · Go2TV · %s",
        route->airplay1 && !route->audio_only ? _("AirPlay 1 video") : route->protocol,
        route->interface, capability);
      adw_action_row_set_subtitle (ADW_ACTION_ROW (row), subtitle);
      gtk_list_box_row_set_activatable (GTK_LIST_BOX_ROW (row), TRUE);
      g_object_set_data_full (G_OBJECT (row), "go-route", nd_route_copy (route),
                              (GDestroyNotify) nd_route_free);
      if (!self->test_pattern && !self->test_file && selectable)
        {
          GtkWidget *check = gtk_check_button_new ();
          gtk_widget_set_valign (check, GTK_ALIGN_CENTER);
          gtk_widget_set_tooltip_text (check, _("Select for multi-device casting"));
          g_autofree gchar *key = route_identity_key (route);
          gtk_check_button_set_active (GTK_CHECK_BUTTON (check),
                                       g_hash_table_contains (self->selected_routes, key));
          g_object_set_data_full (G_OBJECT (check), "go-route", nd_route_copy (route),
                                  (GDestroyNotify) nd_route_free);
          g_signal_connect_object (check, "toggled", G_CALLBACK (route_check_toggled), self, 0);
          add_relay_mode (self, row, check);
          adw_action_row_add_prefix (ADW_ACTION_ROW (row), check);
        }
      gtk_list_box_append (self->find_sink_list, row);
    }
  update_multi_cast_bar (self);
  sync_receiver_targets (self);
  gtk_widget_set_visible (GTK_WIDGET (self->ipv4_advanced), has_p2p);
  if (!has_p2p)
    gtk_check_button_set_active (self->ipv4_advanced, FALSE);
  return G_SOURCE_REMOVE;
}

typedef struct
{
  NdWindow      *window;
  gchar         *relay_id;
  NdRelayStream *stream;
  NdCastSession *cast;
  NdSink        *sink;
  gulong         state_handler;
} NativeRelayEntry;

static void
native_relay_entry_free (NativeRelayEntry *e)
{
  if (!e)
    return;
  if (e->sink && e->state_handler)
    {
      g_signal_handler_disconnect (e->sink, e->state_handler);
      e->state_handler = 0;
    }
  g_clear_object (&e->sink);
  if (e->cast)
    {
      nd_cast_session_stop (e->cast);
      g_clear_object (&e->cast);
    }
  if (e->stream)
    {
      nd_relay_stream_stop (e->stream);
      g_clear_object (&e->stream);
    }
  g_free (e->relay_id);
  g_free (e);
}

static void
stop_native_relay (NdWindow *self, const gchar *relay_id)
{
  if (!self->native_relays)
    return;
  if (relay_id && *relay_id)
    g_hash_table_remove (self->native_relays, relay_id);
  else
    g_hash_table_remove_all (self->native_relays);
}

/* NdCastSession connects both factories with G_CONNECT_SWAPPED. */
static GstElement *
relay_create_black_cb (NdRelayStream *stream, NdSink *sink)
{
  /* WFD and native Cast negotiate a video track even in audio-only mode. */
  GstElement *src = gst_element_factory_make ("videotestsrc", NULL);
  if (!src)
    return NULL;
  gst_util_set_object_arg (G_OBJECT (src), "pattern", "black");
  g_object_set (src, "is-live", TRUE, NULL);
  return gst_object_ref_sink (src);
}

static GstElement *
relay_create_video_cb (NdRelayStream *stream, NdSink *sink)
{
  return nd_relay_stream_create_video (stream);
}

static GstElement *
relay_create_audio_cb (NdRelayStream *stream, NdSink *sink)
{
  return nd_relay_stream_create_audio (stream);
}

static void
relay_native_sink_state_cb (NdSink *sink, GParamSpec *pspec, NativeRelayEntry *entry)
{
  NdWindow *self = entry->window;
  if (!self->receiver_page)
    return;
  NdSinkState state;
  g_object_get (sink, "state", &state, NULL);
  if (state == ND_SINK_STATE_STREAMING)
    {
      nd_receiver_page_set_native_state (self->receiver_page, entry->relay_id,
                                         "relaying", _("Native relay active"));
    }
  else if (state == ND_SINK_STATE_ERROR)
    {
      g_autofree gchar *rid = g_strdup (entry->relay_id);
      nd_receiver_page_set_native_state (self->receiver_page, rid, "error",
                                         _("Native target connection failed"));
      stop_native_relay (self, rid);
    }
  else if (state == ND_SINK_STATE_DISCONNECTED)
    {
      g_autofree gchar *rid = g_strdup (entry->relay_id);
      nd_receiver_page_set_native_state (self->receiver_page, rid, "idle", NULL);
      stop_native_relay (self, rid);
    }
}

static void
on_receiver_relay_native_start (NdReceiverPage *page,
                                const gchar    *relay_id,
                                NdSink         *sink,
                                const gchar    *media_url,
                                gboolean        live,
                                gboolean        with_audio,
                                gboolean        with_video,
                                NdWindow       *self)
{
  if (!relay_id || !*relay_id || !sink || !media_url || !*media_url)
    return;

  stop_native_relay (self, relay_id);

  NativeRelayEntry *entry = g_new0 (NativeRelayEntry, 1);
  entry->window = self;
  entry->relay_id = g_strdup (relay_id);
  entry->stream = nd_relay_stream_new (media_url, live);
  entry->cast = nd_cast_session_new ();
  nd_cast_session_set_economy (entry->cast, self->economy);
  nd_cast_session_set_software (entry->cast, self->software);

  g_autoptr(NdSourceSpec) spec = nd_source_spec_new_desktop ();
  guint64 gen = nd_cast_session_begin (entry->cast, sink, spec);
  if (!gen)
    {
      native_relay_entry_free (entry);
      nd_receiver_page_set_native_state (page, relay_id, "error", _("Unable to start native relay session"));
      return;
    }

  NdSink *active = nd_cast_session_start (entry->cast, gen,
                                          with_video ? G_CALLBACK (relay_create_video_cb) : G_CALLBACK (relay_create_black_cb),
                                          with_audio ? G_CALLBACK (relay_create_audio_cb) : NULL,
                                          G_OBJECT (entry->stream));
  if (!active)
    {
      native_relay_entry_free (entry);
      nd_receiver_page_set_native_state (page, relay_id, "error", _("Unable to connect to native target"));
      return;
    }

  entry->sink = g_object_ref (active);
  entry->state_handler = g_signal_connect (active, "notify::state",
                                           G_CALLBACK (relay_native_sink_state_cb), entry);
  g_hash_table_replace (self->native_relays, g_strdup (relay_id), entry);
}

static void
on_receiver_relay_native_stop (NdReceiverPage *page, const gchar *relay_id, NdWindow *self)
{
  stop_native_relay (self, relay_id);
}

static void
on_receiver_auto_relay_requested (NdReceiverPage *page, const gchar *stream_id, NdWindow *self)
{
  relay_to_checked_targets (self, stream_id);
}

static void
on_receiver_running_changed (NdReceiverPage *page, gboolean running, NdWindow *self)
{
  update_multi_cast_bar (self);
  queue_routes (self);
}

static void
sync_receiver_targets (NdWindow *self)
{
  if (!self->receiver_page)
    return;
  nd_receiver_page_set_interface (self->receiver_page, selected_network (self));
  nd_receiver_page_set_options (self->receiver_page, self->economy, self->software);
}

static void
queue_routes (NdWindow *self)
{
  if (!self->update_routes && self->routes)
    self->update_routes = g_idle_add (render_routes, self);
}

typedef enum
{
  PROBE_ACTIVE = 1,
  PROBE_BLOCKED,
  PROBE_UNAVAILABLE
} ProbeState;

typedef struct
{
  ProbeState state;
  gchar code[8];
} ProbeResult;

static void
show_network_diagnostics (NdWindow *self)
{
  g_autoptr(GString) details = g_string_new (NULL);
  g_autoptr(GList) keys = g_hash_table_get_keys (self->probe_states);
  keys = g_list_sort (keys, (GCompareFunc) g_strcmp0);
  for (GList *it = keys; it; it = it->next)
    {
      ProbeResult *result = g_hash_table_lookup (self->probe_states, it->data);
      const gchar *status = result->state == PROBE_ACTIVE ? _("Active") :
                            result->state == PROBE_BLOCKED ? _("Blocked") : _("Unavailable");
      g_string_append_printf (details, "%s · %s%s%s\n", (gchar *) it->data, status,
                              result->code[0] ? " · " : "", result->code);
    }
  if (details->len)
    g_string_append_c (details, '\n');
  g_string_append (details, _("Check UDP traffic for mDNS (224.0.0.251:5353) and SSDP (239.255.255.250:1900), then refresh devices. Keep your firewall and VPN protections enabled."));
  g_string_append (details, "\n\n");
  g_string_append (details, _("Miracast over Wi-Fi Direct works independently. On a compatible Fire TV, enable Display Mirroring."));
  AdwDialog *dialog = adw_alert_dialog_new (_("Network diagnostics"), details->str);
  adw_alert_dialog_add_response (ADW_ALERT_DIALOG (dialog), "close", _("_Close"));
  adw_dialog_present (dialog, GTK_WIDGET (self));
}

static void
update_discovery_status (NdWindow *self)
{
  GHashTableIter iter;
  gpointer value;
  guint active = 0, blocked = 0, unavailable = 0;
  g_hash_table_iter_init (&iter, self->probe_states);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      const ProbeResult *result = value;
      switch (result->state)
        {
        case PROBE_ACTIVE: active++; break;
        case PROBE_BLOCKED: blocked++; break;
        case PROBE_UNAVAILABLE: unavailable++; break;
        }
    }

  gboolean limited = blocked || unavailable;
  const gchar *status = !limited ? _("Device discovery active") :
                        active ? _("Go2TV discovery partially available") :
                        blocked && !unavailable ? _("Go2TV discovery blocked") :
                        _("Go2TV discovery unavailable");
  gtk_label_set_text (self->discovery_status, status);
  gtk_widget_set_visible (GTK_WIDGET (self->network_diagnostics), limited);
}

static const gchar *
probe_field (JsonObject *obj, const gchar *key)
{
  JsonNode *node = json_object_get_member (obj, key);
  return node && json_node_get_value_type (node) == G_TYPE_STRING ? json_node_get_string (node) : "";
}

static void
record_probe (NdWindow *self, JsonObject *obj)
{
  const gchar *network = selected_network (self);
  const gchar *iface = probe_field (obj, "interface");
  const gchar *probe = probe_field (obj, "probe");
  const gchar *state = probe_field (obj, "state");
  const gchar *code = probe_field (obj, "code");

  if (!*iface || strlen (iface) >= IF_NAMESIZE || (*network && !g_str_equal (network, iface)) ||
      (!g_str_equal (probe, "mdns") && !g_str_equal (probe, "ssdp")))
    return;
  for (const gchar *p = iface; *p; p = g_utf8_next_char (p))
    if (!g_unichar_isgraph (g_utf8_get_char (p)))
      return;
  ProbeState next;
  if (g_str_equal (state, "active"))
    next = PROBE_ACTIVE;
  else if (g_str_equal (state, "blocked"))
    next = PROBE_BLOCKED;
  else if (g_str_equal (state, "unavailable"))
    next = PROBE_UNAVAILABLE;
  else
    return;

  g_autofree gchar *key = g_strdup_printf ("%s · %s", iface,
                                           g_str_equal (probe, "mdns") ? "mDNS" : "SSDP");
  ProbeResult *result = g_hash_table_lookup (self->probe_states, key);
  if (!result)
    {
      if (g_hash_table_size (self->probe_states) >= 256)
        return;
      result = g_new0 (ProbeResult, 1);
      g_hash_table_insert (self->probe_states, g_steal_pointer (&key), result);
    }
  result->state = next;
  if (next != PROBE_ACTIVE &&
      (g_str_equal (code, "EPERM") || g_str_equal (code, "EACCES") || g_str_equal (code, "IO")))
    g_strlcpy (result->code, code, sizeof result->code);
  else
    result->code[0] = 0;
  update_discovery_status (self);
}

static void
clear_diagnostics (NdWindow *self)
{
  g_hash_table_remove_all (self->probe_states);
  gtk_widget_set_visible (GTK_WIDGET (self->network_diagnostics), FALSE);
}

static void
discovery_message (NdGoClient *client, const gchar *json, NdWindow *self)
{
  if (nd_route_store_apply (self->routes, json))
    {
      queue_routes (self);
      return;
    }
  g_autoptr(JsonParser) parser = json_parser_new ();
  if (!json_parser_load_from_data (parser, json, -1, NULL))
    return;
  JsonObject *obj = json_node_get_object (json_parser_get_root (parser));
  if (g_str_equal (probe_field (obj, "event"), "discovery_status"))
    record_probe (self, obj);
  else if (g_str_equal (probe_field (obj, "reply"), "2"))
    {
      /* A successful reply acknowledges the request. Only probe events
       * establish whether network discovery is actually working. */
      if (!json_object_get_boolean_member (obj, "ok"))
        {
          gtk_label_set_text (self->discovery_status, _("Go2TV discovery unavailable on this interface."));
          gtk_widget_set_visible (GTK_WIDGET (self->network_diagnostics), TRUE);
        }
    }
}

static void restart_discovery (NdWindow *self);

static gboolean
retry_discovery_cb (gpointer data)
{
  NdWindow *self = data;
  self->discovery_retry_timer = 0;
  restart_discovery (self);
  return G_SOURCE_REMOVE;
}

static void
discovery_closed (NdGoClient *client, const gchar *reason, NdWindow *self)
{
  clear_diagnostics (self);
  nd_route_store_clear (self->routes);
  queue_routes (self);
  gtk_label_set_text (self->discovery_status, _("Go2TV unavailable. Retrying discovery…"));
  if (!self->discovery_retry_timer)
    self->discovery_retry_timer = g_timeout_add_seconds (3, retry_discovery_cb, self);
}

static void
discovery_ready (NdGoClient *client, NdWindow *self)
{
  g_autoptr(JsonObject) request = json_object_new ();
  g_autoptr(JsonNode) root = json_node_new (JSON_NODE_OBJECT);
  json_object_set_int_member (request, "v", 1);
  json_object_set_string_member (request, "id", "2");
  json_object_set_string_member (request, "op", "discover");
  json_object_set_string_member (request, "interface", selected_network (self));
  json_node_set_object (root, request);
  g_autofree gchar *frame = json_to_string (root, FALSE);
  if (!nd_go_client_send (client, frame, NULL))
    nd_go_client_stop (client);
}

static void
disconnect_discovery (NdWindow *self)
{
  if (self->discovery)
    {
      g_signal_handlers_disconnect_by_data (self->discovery, self);
      nd_go_client_stop (self->discovery);
      g_clear_object (&self->discovery);
    }
}

static void
restart_discovery (NdWindow *self)
{
  g_clear_handle_id (&self->discovery_retry_timer, g_source_remove);
  disconnect_discovery (self);
  clear_diagnostics (self);
  nd_route_store_clear (self->routes);
  queue_routes (self);
  gtk_label_set_text (self->discovery_status, _("Looking for devices…"));
  self->discovery = nd_go_client_new (NULL);
  g_signal_connect_object (self->discovery, "ready", G_CALLBACK (discovery_ready), self, 0);
  g_signal_connect_object (self->discovery, "message", G_CALLBACK (discovery_message), self, 0);
  g_signal_connect_object (self->discovery, "closed", G_CALLBACK (discovery_closed), self, 0);
  nd_go_client_start (self->discovery, NULL);
}

static void
refresh_networks (NdWindow *self)
{
  g_autofree gchar *previous = g_strdup (selected_network (self));
  g_autoptr(GtkStringList) networks = gtk_string_list_new (NULL);
  struct if_nameindex *interfaces = if_nameindex ();
  guint selected = 0;
  gtk_string_list_append (networks, _("All interfaces"));
  for (struct if_nameindex *it = interfaces; it && it->if_index; it++)
    {
      if (!g_utf8_validate (it->if_name, -1, NULL) || g_str_equal (it->if_name, "lo"))
        continue;
      if (g_str_equal (it->if_name, previous))
        selected = g_list_model_get_n_items (G_LIST_MODEL (networks));
      gtk_string_list_append (networks, it->if_name);
    }
  if (interfaces)
    if_freenameindex (interfaces);
  /* Never silently broaden a pinned search when an adapter disappears. */
  if (*previous && !selected)
    {
      selected = g_list_model_get_n_items (G_LIST_MODEL (networks));
      gtk_string_list_append (networks, previous);
    }
  g_signal_handlers_block_by_func (self->network_choice, restart_discovery, self);
  gtk_drop_down_set_model (self->network_choice, G_LIST_MODEL (networks));
  gtk_drop_down_set_selected (self->network_choice, selected);
  g_signal_handlers_unblock_by_func (self->network_choice, restart_discovery, self);
  restart_discovery (self);
}

static void
continue_native (NdWindow *self, NdSink *target, guint64 generation)
{
  NdSourceSpec *source = nd_cast_session_get_source (self->cast);
  if (nd_source_spec_get_kind (source) == ND_SOURCE_FILE)
    {
      gtk_label_set_text (self->connect_state_label, _("Checking media…"));
      gtk_stack_set_visible_child_name (self->step_stack, "connect");
      nd_file_info_discover_async (nd_source_spec_get_file (source),
                                   nd_cast_session_get_cancellable (self->cast),
                                   media_discovered, cast_request_new (self, generation));
      return;
    }
  begin_diagnostics (self, target);
  if (self->test_pattern)
    start_transport (self, generation);
  else
    request_portal (self, generation);
}

static void
apply_ipv4 (NdWindow *self, guint64 generation, const gchar *cidr)
{
  if (!set_peer_ipv4 (self->ipv4_target, cidr))
    {
      stop_cast (self);
      AdwDialog *error = adw_alert_dialog_new (_("Wi-Fi Direct IPv4"),
        _("Could not apply the address. Select the receiver again or use Automatic."));
      adw_alert_dialog_add_response (ADW_ALERT_DIALOG (error), "close", _("_Close"));
      adw_dialog_present (error, GTK_WIDGET (self));
      return;
    }
  continue_native (self, self->ipv4_target, generation);
}

static void
ipv4_response (AdwAlertDialog *dialog, const gchar *response, CastRequest *request)
{
  g_autoptr(NdWindow) self = cast_request_window (request);
  if (!self || self->ipv4_dialog != ADW_DIALOG (dialog))
    return;
  self->ipv4_dialog = NULL;
  GtkEditable *entry = g_object_get_data (G_OBJECT (dialog), "address-entry");
  g_autofree gchar *cidr = g_strdup (gtk_editable_get_text (entry));
  gtk_editable_set_text (entry, "");
  if (g_str_equal (response, "manual") && nd_wfd_p2p_ipv4_valid (cidr))
    apply_ipv4 (self, request->generation, cidr);
  else if (g_str_equal (response, "auto"))
    apply_ipv4 (self, request->generation, NULL);
  else
    stop_cast (self);
}

static void
validate_ipv4 (GtkEditable *entry, AdwAlertDialog *dialog)
{
  adw_alert_dialog_set_response_enabled (dialog, "manual",
                                        nd_wfd_p2p_ipv4_valid (gtk_editable_get_text (entry)));
}

static void
begin_native (NdWindow *self, NdSink *target, NdSourceSpec *source, const gchar *cidr)
{
  guint64 generation = nd_cast_session_begin (self->cast, target, source);
  if (!generation)
    return;
  if (nd_source_spec_get_kind (source) == ND_SOURCE_DESKTOP)
    g_set_object (&self->native_reconnect_target, target);
  else
    g_clear_object (&self->native_reconnect_target);
  clear_p2p_result (self);
  gboolean p2p = ND_IS_WFD_P2P_SINK (target);
#ifdef ND_TEST_P2P_TIMEOUT
  p2p |= ND_IS_DUMMY_WFD_SINK (target);
#endif
  if (!p2p)
    {
      continue_native (self, target, generation);
      return;
    }

  self->ipv4_target = g_object_ref (target);
  self->group_handler =
    g_signal_connect_data (target, "notify::p2p-group", G_CALLBACK (group_changed),
                           cast_request_new (self, generation), release_state_request, 0);
  self->pattern_handler =
    g_signal_connect_data (target, "notify::p2p-pattern", G_CALLBACK (group_changed),
                           cast_request_new (self, generation), release_state_request, 0);
  update_group_labels (self);
  if (cidr || !gtk_check_button_get_active (self->ipv4_advanced))
    {
      apply_ipv4 (self, generation, cidr);
      return;
    }
  gtk_check_button_set_active (self->ipv4_advanced, FALSE);
  self->ipv4_dialog = adw_alert_dialog_new (_("Wi-Fi Direct IPv4"),
    _("Automatic is recommended. Only enter an unused private IPv4 address and prefix for this computer if you know the receiver’s subnet. This applies only to this session."));
  AdwAlertDialog *dialog = ADW_ALERT_DIALOG (self->ipv4_dialog);
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  g_autofree gchar *name = NULL;
  g_object_get (target, "display-name", &name, NULL);
  GtkWidget *receiver = gtk_label_new (name);
  gtk_label_set_ellipsize (GTK_LABEL (receiver), PANGO_ELLIPSIZE_END);
  gtk_box_append (GTK_BOX (box), receiver);
  GtkWidget *group_info = gtk_label_new (NULL);
  gtk_label_set_selectable (GTK_LABEL (group_info), TRUE);
  gtk_label_set_wrap (GTK_LABEL (group_info), TRUE);
  g_object_bind_property (self->connect_p2p_group, "label", group_info, "label", G_BINDING_SYNC_CREATE);
  gtk_box_append (GTK_BOX (box), group_info);
  GtkWidget *entry = gtk_entry_new ();
  gtk_entry_set_max_length (GTK_ENTRY (entry), 128);
  gtk_entry_set_placeholder_text (GTK_ENTRY (entry), _("Private IPv4 address/prefix"));
  gtk_accessible_update_property (GTK_ACCESSIBLE (entry), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                  _("Private IPv4 address/prefix"), -1);
  gtk_box_append (GTK_BOX (box), entry);
  g_object_set_data (G_OBJECT (dialog), "address-entry", entry);
  adw_alert_dialog_set_extra_child (dialog, box);
  adw_alert_dialog_add_responses (dialog, "cancel", _("Cancel"), "auto", _("Automatic"),
                                  "manual", _("Use fixed address"), NULL);
  adw_alert_dialog_set_default_response (dialog, "auto");
  adw_alert_dialog_set_close_response (dialog, "cancel");
  adw_alert_dialog_set_response_enabled (dialog, "manual", FALSE);
  g_signal_connect_object (entry, "changed", G_CALLBACK (validate_ipv4), dialog, 0);
  g_signal_connect_data (dialog, "response", G_CALLBACK (ipv4_response),
                         cast_request_new (self, generation), release_state_request, 0);
  adw_dialog_set_focus (self->ipv4_dialog, entry);
  adw_dialog_present (self->ipv4_dialog, GTK_WIDGET (self));
}

static void
start_native_file (NdWindow *self, NdSink *target, const gchar *cidr)
{
  begin_native (self, target, self->media, cidr);
}

static void
find_sink_list_row_activated_cb (NdWindow *self, GtkListBoxRow *row, GtkListBox *sink_list)
{
  if (self->update_routes || nd_file_player_busy (self->player))
    return;
  NdRoute *route = g_object_get_data (G_OBJECT (row), "go-route");
  if (route)
    {
      show_go_route (self, route);
      return;
    }
  NdSink *target = nd_sink_row_get_sink (ND_SINK_ROW (row));
  const gchar *network = selected_network (self);
  if (*network && !nd_route_sink_on_interface (target, network))
    return;
  if (file_mode (self))
    {
      /* Pin the actual WFD sink before asynchronous discovery. A meta sink
       * may elect a different protocol while the file is being probed. */
      target = file_target (self, target);
      if (!target || nd_cast_session_get_source (self->cast))
        return;
      if (!self->media)
        {
          if (!self->test_file)
            choose_media (self);
          else
            file_failure (self, _("The test requires an absolute file path."));
          return;
        }
      start_native_file (self, target, NULL);
      return;
    }
  g_autoptr(NdSourceSpec) source = self->test_pattern ? nd_source_spec_new_pattern () :
                                                       nd_source_spec_new_desktop ();
  if (nd_cast_session_get_source (self->cast))
    return;
  /* The portal can remain open while the meta sink changes its preferred
   * route. Preserve the exact Wi-Fi Direct peer selected by the user. */
  if (ND_IS_META_SINK (target) && transport_is_p2p (target))
    target = nd_meta_sink_get_sink (ND_META_SINK (target));
  if (!target)
    return;
  begin_native (self, target, source, NULL);
}

static void
gnome_nd_window_constructed (GObject *obj)
{
  G_OBJECT_CLASS (gnome_nd_window_parent_class)->constructed (obj);

  NdWindow *self = ND_WINDOW (obj);

  if (self->test_pattern || self->test_file)
    {
      g_autoptr(NdDummyProvider) provider = self->test_file ?
        nd_dummy_provider_new_file () : nd_dummy_provider_new_pattern ();

      nd_meta_provider_add_provider (self->meta_provider, ND_PROVIDER (provider));
      return;
    }

  if (g_strcmp0 (g_getenv ("NETWORK_DISPLAYS_DUMMY"), "1") == 0)
    {
      g_autoptr(NdDummyProvider) dummy_provider = NULL;

      g_debug ("Adding dummy provider");
      dummy_provider = nd_dummy_provider_new ();
      nd_meta_provider_add_provider (self->meta_provider, ND_PROVIDER (dummy_provider));
    }

#ifdef HAVE_AVAHI
  /* --- Avahi providers --- */
  {
    g_autoptr(GError) error = NULL;
    g_autoptr(NdWFDMiceProvider) mice_provider = NULL;
    g_autoptr(NdCCProvider) cc_provider = NULL;

    self->avahi_client = ga_client_new (GA_CLIENT_FLAG_NO_FLAGS);
    if (!ga_client_start (self->avahi_client, &error))
      {
        g_warning ("NdWindow: Failed to start Avahi Client");
        if (error != NULL)
          g_warning ("NdWindow: Error: %s", error->message);
        return;
      }

    g_debug ("NdWindow: Got avahi client");

    mice_provider = nd_wfd_mice_provider_new (self->avahi_client);
    cc_provider = nd_cc_provider_new (self->avahi_client);

    if (!nd_wfd_mice_provider_browse (mice_provider, error) || !nd_cc_provider_browse (cc_provider, error))
      {
        g_warning ("NdWindow: Avahi client failed to browse: %s", error->message);
        return;
      }

    g_debug ("NdWindow: Got avahi browser");
    nd_meta_provider_add_provider (self->meta_provider, ND_PROVIDER (mice_provider));
    nd_meta_provider_add_provider (self->meta_provider, ND_PROVIDER (cc_provider));
    
    g_debug ("NdWindow: Added avahi providers");
  }
#endif
}

static void
gnome_nd_window_finalize (GObject *obj)
{
  NdWindow *self = ND_WINDOW (obj);

  g_clear_object (&self->portal);
  g_clear_object (&self->meta_provider);
  g_clear_object (&self->nm_device_registry);
#ifdef HAVE_AVAHI
  g_clear_object (&self->avahi_client);
#endif

  g_clear_pointer (&self->sink_property_bindings, g_ptr_array_unref);

  G_OBJECT_CLASS (gnome_nd_window_parent_class)->finalize (obj);
}

static void
gnome_nd_window_dispose (GObject *obj)
{
  NdWindow *self = ND_WINDOW (obj);

  self->user_stopping = TRUE;
  release_cast_power (self);
  if (self->audio_list_cancellable)
    {
      g_cancellable_cancel (self->audio_list_cancellable);
      g_clear_object (&self->audio_list_cancellable);
    }
  g_clear_pointer (&self->audio_devices, g_ptr_array_unref);
  g_clear_pointer (&self->primary_audio_device, g_free);
  g_clear_handle_id (&self->discovery_retry_timer, g_source_remove);
  g_clear_handle_id (&self->reconnect_timer, g_source_remove);
  g_clear_handle_id (&self->seek_timer, g_source_remove);
  g_clear_handle_id (&self->volume_timer, g_source_remove);
  close_pair_dialog (self);
  g_clear_pointer (&self->native_relays, g_hash_table_unref);
  if (self->receiver_page)
    nd_receiver_page_stop (self->receiver_page);
  stop_all_extra_targets (self);
  g_clear_pointer (&self->relay_modes, g_hash_table_unref);
  g_clear_pointer (&self->selected_routes, g_hash_table_unref);
  g_clear_pointer (&self->airplay_credentials, g_hash_table_unref);
  g_clear_object (&self->selected_native_sink);
  g_clear_pointer (&self->pending_extra_routes, g_ptr_array_unref);
  g_clear_pointer (&self->extra_targets, g_ptr_array_unref);
  g_clear_object (&self->native_reconnect_target);
  g_clear_pointer (&self->file_route, nd_route_free);
  g_clear_object (&self->queue);
  g_clear_object (&self->media);
  if (self->desktop_route && self->cast)
    stop_cast (self);
  g_clear_object (&self->player);
  disconnect_discovery (self);
  g_clear_handle_id (&self->update_routes, g_source_remove);
  g_clear_pointer (&self->probe_states, g_hash_table_unref);
  g_clear_pointer (&self->selected_local_sinks, g_hash_table_unref);
  g_clear_pointer (&self->audio_router, nd_audio_router_free);
  g_clear_object (&self->routes);
  g_clear_object (&self->find_sink_list_model);
  if (self->cast)
    {
      stop_cast (self);
      g_clear_object (&self->cast);
    }
#ifdef HAVE_AVAHI
  if (self->avahi_client)
    g_object_run_dispose (G_OBJECT (self->avahi_client));
#endif

  G_OBJECT_CLASS (gnome_nd_window_parent_class)->dispose (obj);
}

static void
gnome_nd_window_class_init (NdWindowClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

  object_class->constructed = gnome_nd_window_constructed;
  object_class->finalize = gnome_nd_window_finalize;
  object_class->dispose = gnome_nd_window_dispose;

  ND_TYPE_CODEC_INSTALL;

  gtk_widget_class_set_template_from_resource (widget_class, "/org/gnome/NetworkDisplays/nd-window.ui");
  gtk_widget_class_bind_template_child (widget_class, NdWindow, has_providers_stack);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, step_stack);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, desktop_source);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, system_audio);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, audio_source_box);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, audio_outputs_list);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, audio_source_choice);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, refresh_audio_sources);
  gtk_widget_class_bind_template_child_full (widget_class, "software", FALSE,
                                             G_STRUCT_OFFSET (NdWindow, software_button));
  gtk_widget_class_bind_template_child_full (widget_class, "economy", FALSE,
                                             G_STRUCT_OFFSET (NdWindow, economy_button));
  gtk_widget_class_bind_template_child_full (widget_class, "virtual_display", FALSE,
                                             G_STRUCT_OFFSET (NdWindow, virtual_display_button));
  gtk_widget_class_bind_template_child (widget_class, NdWindow, choose_file);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, queue_edit);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, media_name);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, conversion_note);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, forget_pairing);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, route_controls);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, ipv4_advanced);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, device_search);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, network_choice);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, refresh_routes);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, discovery_status);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, network_diagnostics);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, find_sink_list);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, multi_cast_bar);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, multi_cast_start);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, multi_relay_start);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, multi_cast_clear);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, multi_targets_box);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, multi_targets_list);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, add_target_button);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, audio_outputs_button);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, receiver_container);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, hub_container);

  gtk_widget_class_bind_template_child (widget_class, NdWindow, connect_sink_list);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, connect_state_label);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, p2p_help);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, p2p_report);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, connect_p2p_group);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, stream_p2p_group);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, connect_diagnostics);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, stream_diagnostics);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, connect_cancel);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, stream_sink_list);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, stream_state_label);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, codec_install_audio);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, codec_install_video);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, file_pause);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, control_status);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, position_box);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, file_seek);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, file_volume);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, file_mute);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, mixer_status);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, mixer_box);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, position_status);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, photo_options);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, photo_seconds);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, stream_cancel);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, error_sink_list);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, error_firewall_zone);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, firewall_detail);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, error_diagnostics);
  gtk_widget_class_bind_template_child (widget_class, NdWindow, error_return);
}

static void
stream_stop_clicked_cb (NdWindow *self)
{
  self->user_stopping = TRUE;
  g_clear_handle_id (&self->reconnect_timer, g_source_remove);
  stop_all_extra_targets (self);
  if (self->p2p_started && !self->p2p_playing)
    record_p2p_result (self, self->p2p_expires && g_get_monotonic_time () >= self->p2p_expires ?
                       p2p_timeout_reason (self) : _("Connection cancelled."));
  if (nd_file_player_busy (self->player))
    nd_file_player_stop (self->player);
  else
    stop_cast (self);
  self->user_stopping = FALSE;
}

static void
gnome_nd_window_init (NdWindow *self)
{

  g_debug ("%s v%s started", ND_APPLICATION_NAME, PACKAGE_VERSION);

  gtk_widget_init_template (GTK_WIDGET (self));
#ifdef ND_GNOMECAST_PREVIEW
  gtk_window_set_title (GTK_WINDOW (self), ND_APPLICATION_NAME);
  gtk_window_set_icon_name (GTK_WINDOW (self), ND_APPLICATION_ID);
#endif

  self->meta_provider = nd_meta_provider_new ();
  gtk_stack_set_visible_child_name (self->has_providers_stack, "has-providers");
  self->routes = nd_route_store_new ();
  self->audio_router = nd_audio_router_new ();
  self->audio_to_receiver = TRUE;
  self->selected_local_sinks = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  self->relay_modes = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  self->selected_routes = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                                 (GDestroyNotify) nd_route_free);
  self->airplay_credentials = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  self->pending_extra_routes = g_ptr_array_new_with_free_func ((GDestroyNotify) nd_route_free);
  self->extra_targets = g_ptr_array_new_with_free_func ((GDestroyNotify) multi_target_free);
  g_signal_connect_object (self->multi_cast_start, "clicked",
                           G_CALLBACK (multi_cast_start_clicked), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->multi_relay_start, "clicked",
                           G_CALLBACK (multi_relay_start_clicked), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->multi_cast_clear, "clicked",
                           G_CALLBACK (multi_cast_clear_clicked), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->add_target_button, "clicked",
                           G_CALLBACK (show_add_target_dialog), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->audio_outputs_button, "clicked",
                           G_CALLBACK (show_audio_outputs_dialog), self, G_CONNECT_SWAPPED);

  self->native_relays = g_hash_table_new_full (g_str_hash, g_str_equal,
                                               g_free, (GDestroyNotify) native_relay_entry_free);
  self->receiver_page = ND_RECEIVER_PAGE (nd_receiver_page_new (
#ifdef HAVE_AVAHI
    self->avahi_client
#else
    NULL
#endif
  ));
  gtk_box_append (self->receiver_container, GTK_WIDGET (self->receiver_page));
  gtk_box_append (self->hub_container, nd_receiver_page_get_hub_widget (self->receiver_page));
  g_signal_connect_object (self->receiver_page, "auto-relay-requested",
                           G_CALLBACK (on_receiver_auto_relay_requested), self, 0);
  g_signal_connect_object (self->receiver_page, "relay-native-start",
                           G_CALLBACK (on_receiver_relay_native_start), self, 0);
  g_signal_connect_object (self->receiver_page, "relay-native-stop",
                           G_CALLBACK (on_receiver_relay_native_stop), self, 0);
  g_signal_connect_object (self->receiver_page, "running-changed",
                           G_CALLBACK (on_receiver_running_changed), self, 0);
  self->probe_states = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  g_signal_connect_object (self->network_diagnostics, "clicked",
                           G_CALLBACK (show_network_diagnostics), self, G_CONNECT_SWAPPED);
  self->player = nd_file_player_new ();
  self->queue = nd_media_queue_new ();
  g_signal_connect_object (self->queue, "changed", G_CALLBACK (queue_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->queue_edit, "clicked", G_CALLBACK (edit_queue), self, G_CONNECT_SWAPPED);
  const gchar *test_path = g_getenv ("NETWORK_DISPLAYS_WFD_FILE");
  self->test_file = test_path != NULL;
  self->test_pattern = !self->test_file && g_strcmp0 (g_getenv ("NETWORK_DISPLAYS_WFD_PATTERN"), "1") == 0;
  if (self->test_file && g_path_is_absolute (test_path))
    {
      g_autoptr(GFile) file = g_file_new_for_path (test_path);
      self->media = nd_source_spec_new_file (file);
    }
  if (!self->test_pattern && !self->test_file)
    self->nm_device_registry = nd_nm_device_registry_new (self->meta_provider);

  self->connect_sink_list_model = g_list_store_new (ND_TYPE_SINK);
  self->stream_sink_list_model = g_list_store_new (ND_TYPE_SINK);
  self->error_sink_list_model = g_list_store_new (ND_TYPE_SINK);
  self->find_sink_list_model = nd_sink_list_model_new (ND_PROVIDER (self->meta_provider));

  gtk_list_box_bind_model (self->connect_sink_list,
                           G_LIST_MODEL (self->connect_sink_list_model),
                           (GtkListBoxCreateWidgetFunc) nd_sink_row_new,
                           NULL,
                           NULL);
  gtk_list_box_bind_model (self->stream_sink_list,
                           G_LIST_MODEL (self->stream_sink_list_model),
                           (GtkListBoxCreateWidgetFunc) nd_sink_row_new,
                           NULL,
                           NULL);
  gtk_list_box_bind_model (self->error_sink_list,
                           G_LIST_MODEL (self->error_sink_list_model),
                           (GtkListBoxCreateWidgetFunc) nd_sink_row_new,
                           NULL,
                           NULL);
  gtk_list_box_set_filter_func (self->find_sink_list, matches_search, self, NULL);
  g_signal_connect_object (self->find_sink_list_model, "items-changed",
                           G_CALLBACK (queue_routes), self, G_CONNECT_SWAPPED);
  gtk_widget_set_visible (self->route_controls, !self->test_pattern && !self->test_file);
  if (!self->test_pattern && !self->test_file)
    {
      g_signal_connect_object (self->device_search, "search-changed",
                               G_CALLBACK (filter_devices), self, G_CONNECT_SWAPPED);
      g_signal_connect_object (self->network_choice, "notify::selected",
                               G_CALLBACK (restart_discovery), self, G_CONNECT_SWAPPED);
      g_signal_connect_object (self->refresh_routes, "clicked",
                               G_CALLBACK (refresh_networks), self, G_CONNECT_SWAPPED);
      g_signal_connect_object (self->player, "transport", G_CALLBACK (player_transport), self, 0);
      g_signal_connect_object (self->player, "mixer", G_CALLBACK (player_mixer), self, 0);
      g_signal_connect_object (self->file_volume, "value-changed", G_CALLBACK (volume_changed), self, G_CONNECT_SWAPPED);
      g_signal_connect_object (self->file_mute, "toggled", G_CALLBACK (mute_changed), self, G_CONNECT_SWAPPED);
      g_signal_connect_object (self->player, "progress", G_CALLBACK (player_progress), self, 0);
      g_signal_connect_object (self->player, "credentials", G_CALLBACK (store_airplay_credentials), self, 0);
      g_signal_connect_object (self->player, "state", G_CALLBACK (player_state), self, 0);
      const gchar *software_help = _("Hardware acceleration is automatic when unchecked. Software encoding uses the CPU and may increase its load.");
      gtk_widget_set_tooltip_text (GTK_WIDGET (self->software_button), software_help);
      gtk_accessible_update_property (GTK_ACCESSIBLE (self->software_button),
                                      GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, software_help, -1);
      const gchar *economy_help = _("Automatic when unchecked. Economy targets 720p to reduce encoding load. Miracast uses a compatible resolution if 720p is unavailable. Playback may still lag.");
      gtk_widget_set_tooltip_text (GTK_WIDGET (self->economy_button), economy_help);
      gtk_accessible_update_property (GTK_ACCESSIBLE (self->economy_button),
                                      GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, economy_help, -1);
      const gchar *virtual_help = _("Creates a dedicated virtual monitor. Drag your video window onto it so playback stays smooth and uninterrupted even when you switch GNOME workspaces on your main screen.");
      gtk_widget_set_tooltip_text (GTK_WIDGET (self->virtual_display_button), virtual_help);
      gtk_accessible_update_property (GTK_ACCESSIBLE (self->virtual_display_button),
                                      GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, virtual_help, -1);
      const gchar *help = _("Select a receiver, then choose a screen or window in the GNOME portal. Numbered workspaces are not separate sources. A virtual monitor is available only if the portal offers one.");
      gtk_widget_set_tooltip_text (GTK_WIDGET (self->desktop_source), help);
      gtk_accessible_update_property (GTK_ACCESSIBLE (self->desktop_source),
                                      GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, help, -1);
      g_signal_connect_object (self->desktop_source, "toggled",
                               G_CALLBACK (source_changed), self, G_CONNECT_SWAPPED);
      g_signal_connect_object (self->system_audio, "toggled",
                               G_CALLBACK (source_changed), self, G_CONNECT_SWAPPED);
      g_signal_connect_object (self->refresh_audio_sources, "clicked",
                               G_CALLBACK (refresh_audio_devices), self, G_CONNECT_SWAPPED);
      {
        guint sel = 0;
        render_audio_outputs_list (self, self->audio_outputs_list, TRUE, FALSE);
        g_autoptr(GtkStringList) initial_audio = build_audio_input_dropdown_model (self, "default", &sel);
        gtk_drop_down_set_model (self->audio_source_choice, G_LIST_MODEL (initial_audio));
        gtk_drop_down_set_selected (self->audio_source_choice, sel);
        gtk_widget_set_visible (GTK_WIDGET (self->audio_source_choice), self->audio_to_receiver);
      }
      g_signal_connect_object (self->choose_file, "clicked",
                               G_CALLBACK (choose_media), self, G_CONNECT_SWAPPED);
      g_signal_connect_object (self->forget_pairing, "clicked",
                               G_CALLBACK (forget_airplay_pairings), self, G_CONNECT_SWAPPED);
      source_changed (self);
      refresh_networks (self);
      refresh_audio_devices (self);
    }

  g_signal_connect_object (self->find_sink_list,
                           "row-activated",
                           (GCallback) find_sink_list_row_activated_cb,
                           self,
                           G_CONNECT_SWAPPED);

  self->cast = nd_cast_session_new ();
  g_signal_connect_object (self->file_seek, "value-changed", G_CALLBACK (seek_changed), self, G_CONNECT_SWAPPED);
  g_signal_connect_object (self->file_pause, "clicked", G_CALLBACK (toggle_pause), self, G_CONNECT_SWAPPED);

  /* All of these buttons just stop the stream, which will return us
   * to the DISCONNECTED state and the selection page. */
  g_signal_connect_object (self->connect_cancel,
                           "clicked",
                           (GCallback) stream_stop_clicked_cb,
                           self,
                           G_CONNECT_SWAPPED);

  g_signal_connect_object (self->stream_cancel,
                           "clicked",
                           (GCallback) stream_stop_clicked_cb,
                           self,
                           G_CONNECT_SWAPPED);

  g_signal_connect_object (self->error_return,
                           "clicked",
                           (GCallback) stream_stop_clicked_cb,
                           self,
                           G_CONNECT_SWAPPED);

  self->sink_property_bindings = g_ptr_array_new_full (0, release_binding);
}
