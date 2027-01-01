/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-file-player.h"
#include "nd-go-client.h"
#include <glib/gi18n.h>
#include <unistd.h>
#include <json-glib/json-glib.h>

#ifdef ND_TEST_CONNECT_MS
#define DESKTOP_LIMIT_MS ND_TEST_CONNECT_MS
#else
#define DESKTOP_LIMIT_MS 22000
#endif

struct _NdFilePlayer
{
  GObject parent;
  NdGoClient *client;
  NdRoute *route;
  gchar *path;
  NdSourceSpec *media;
  gchar *uuid;
  gchar *pending;
  gchar *credentials_json;
  gchar *audio_device;
  gint64 generation;
  gint64 sequence;
  guint timer;
  gint64 deadline_us;
  gint64 remaining_us;
  gboolean confirmed;
  gboolean paused;
  gboolean controlling;
  gboolean mixing;
  gboolean can_volume;
  gboolean can_mute;
  gdouble target_volume;
  gboolean target_mute;
  gboolean seeking;
  gboolean seekable;
  gint64 duration_ms;
  gint64 target_ms;
  gboolean completed;
  gboolean last_confirmed;
  gboolean last_recoverable;
  guint port;
  guint phase;
  guint32 node;
  gboolean desktop;
  gboolean fill;
  gboolean window;
  gboolean desktop_audio;
  gboolean economy;
  gboolean software;
  const gchar *encoder;
  gboolean ready;
  gboolean pairing;
  gboolean stopping;
  gboolean forgetting;
};

G_DEFINE_TYPE (NdFilePlayer, nd_file_player, G_TYPE_OBJECT)
static guint state_signal;
static guint mixer_signal;
static guint progress_signal;
static guint transport_signal;
static guint credentials_signal;

static void
drop_client (NdFilePlayer *self)
{
  if (!self->client)
    return;
  g_signal_handlers_disconnect_by_data (self->client, self);
  nd_go_client_stop (self->client);
  g_clear_object (&self->client);
  self->ready = FALSE;
}

static void
reset (NdFilePlayer *self)
{
  g_clear_handle_id (&self->timer, g_source_remove);
  g_clear_pointer (&self->route, nd_route_free);
  g_clear_pointer (&self->uuid, g_free);
  g_clear_pointer (&self->pending, g_free);
  g_clear_pointer (&self->path, g_free);
  g_clear_object (&self->media);
  self->pairing = self->stopping = self->forgetting = FALSE;
  self->sequence = 0;
  self->confirmed = FALSE;
  self->paused = self->controlling = FALSE;
  self->mixing = self->can_volume = self->can_mute = FALSE;
  self->target_volume = -1;
  self->target_mute = FALSE;
  self->seeking = self->seekable = FALSE;
  self->duration_ms = self->target_ms = -1;
  self->deadline_us = self->remaining_us = 0;
  self->port = self->phase = 0;
  self->software = FALSE;
  self->encoder = NULL;
  self->desktop = self->window = self->fill = self->desktop_audio = self->economy = FALSE;
}

static gboolean
recoverable_code (const gchar *code)
{
  if (!code || !*code)
    return TRUE;
  return g_str_equal (code, "HTTP_INTERRUPTED") ||
         g_str_equal (code, "HTTP_UNREACHABLE") ||
         g_str_equal (code, "HTTP_PENDING") ||
         g_str_equal (code, "HTTP_NO_DATA") ||
         g_str_equal (code, "PLAY_TIMEOUT") ||
         g_str_equal (code, "PLAY_FAILED") ||
         g_str_equal (code, "PLAYBACK_FAILED") ||
         g_str_equal (code, "DISCONNECTED") ||
         g_str_equal (code, "TIMEOUT");
}

static void
finish_with_code (NdFilePlayer *self, const gchar *failure, const gchar *code, gboolean completed)
{
  g_autoptr(NdFilePlayer) guard = g_object_ref (self);
  gboolean forget = self->forgetting;
  gboolean was_confirmed = self->confirmed;
  gboolean recoverable = failure != NULL && recoverable_code (code);
  if (self->desktop)
    drop_client (self);
  reset (self);
  self->completed = completed;
  self->last_confirmed = was_confirmed;
  self->last_recoverable = recoverable;
  g_signal_emit (self, state_signal, 0, failure ? "error" : forget ? "forgotten" : "ended",
                 failure ? failure : "");
  self->completed = FALSE;
  self->last_confirmed = FALSE;
  self->last_recoverable = FALSE;
}

static void
finish_with_result (NdFilePlayer *self, const gchar *failure, gboolean completed)
{
  finish_with_code (self, failure, NULL, completed);
}

static void
finish (NdFilePlayer *self, const gchar *failure)
{
  finish_with_code (self, failure, NULL, FALSE);
}

gboolean
nd_file_player_completed (NdFilePlayer *self)
{
  return self->completed;
}

gboolean
nd_file_player_was_confirmed (NdFilePlayer *self)
{
  return self->last_confirmed;
}

gboolean
nd_file_player_is_recoverable (NdFilePlayer *self)
{
  return self->last_recoverable;
}

static const gchar *error_message (NdFilePlayer *self, const gchar *code);

static void
control_failed (NdFilePlayer *self)
{
  g_clear_handle_id (&self->timer, g_source_remove);
  g_clear_pointer (&self->pending, g_free);
  gboolean mix = self->mixing;
  self->mixing = FALSE;
  gboolean seek = self->seeking;
  self->seeking = self->controlling = FALSE;
  g_signal_emit (self, state_signal, 0, "control_failed",
                 mix ? _("The receiver did not confirm the audio setting. Try again.") :
                 seek ? _("The receiver did not confirm the seek. Try again.") :
                 _("The receiver did not confirm the playback command. Try again."));
}

static gboolean
expired (gpointer data)
{
  NdFilePlayer *self = data;
  self->timer = 0;
  if (self->controlling)
    {
      control_failed (self);
      return G_SOURCE_REMOVE;
    }
  drop_client (self);
  finish_with_code (self, self->desktop && self->phase == 2 ?
                    error_message (self, "HTTP_PENDING") :
                    _("The media service did not respond in time."),
                    self->desktop && self->phase == 2 ? "HTTP_PENDING" : "TIMEOUT",
                    FALSE);
  return G_SOURCE_REMOVE;
}

/* The capture startup and LAN handshake have independent budgets. Neither
 * repeated progress nor a playback acknowledgement buys extra LAN time. */
static void
desktop_deadline (NdFilePlayer *self, gboolean restart)
{
  g_clear_handle_id (&self->timer, g_source_remove);
  if (self->phase == 3 && self->confirmed)
    return;
  if (restart)
    self->remaining_us = (gint64) DESKTOP_LIMIT_MS * 1000;
  if (self->pairing)
    return;
  self->deadline_us = g_get_monotonic_time () + self->remaining_us;
  self->timer = g_timeout_add ((self->remaining_us + 999) / 1000, expired, self);
}

static void
command (NdFilePlayer *self, const gchar *op, const gchar *pin)
{
  g_autoptr(JsonObject) request = json_object_new ();
  g_autoptr(JsonNode) root = json_node_new (JSON_NODE_OBJECT);
  g_free (self->pending);
  self->pending = g_uuid_string_random ();
  json_object_set_int_member (request, "v", 1);
  json_object_set_string_member (request, "id", self->pending);
  json_object_set_string_member (request, "op", op);
  if (self->uuid)
    {
      json_object_set_string_member (request, "session", self->uuid);
      json_object_set_int_member (request, "generation", self->generation);
    }
  if (g_str_equal (op, "volume"))
    json_object_set_double_member (request, "volume", self->target_volume);
  if (g_str_equal (op, "mute"))
    json_object_set_boolean_member (request, "mute", self->target_mute);
  if (g_str_equal (op, "seek"))
    json_object_set_int_member (request, "position_ms", self->target_ms);
  if (pin)
    json_object_set_string_member (request, "pin", pin);
  if (g_str_equal (op, "start"))
    {
      const NdRoute *r = self->route;
      if (self->credentials_json && *self->credentials_json)
        {
          g_autoptr(JsonParser) cp = json_parser_new ();
          if (json_parser_load_from_data (cp, self->credentials_json, -1, NULL))
            {
              JsonNode *cn = json_parser_get_root (cp);
              if (cn && JSON_NODE_HOLDS_OBJECT (cn))
                json_object_set_object_member (request, "credentials",
                                               json_object_ref (json_node_get_object (cn)));
            }
        }
      JsonObject *route = json_object_new ();
      JsonObject *source = json_object_new ();
      json_object_set_string_member (route, "protocol", r->protocol);
      json_object_set_string_member (route, "device", r->device);
      json_object_set_string_member (route, "interface", r->interface);
      json_object_set_string_member (route, "location", r->location);
      json_object_set_string_member (route, "name", r->name);
      json_object_set_boolean_member (route, "audio_only", r->audio_only);
      if (r->airplay1)
        json_object_set_boolean_member (route, "airplay1", TRUE);
      if (r->airplay1_hls)
        json_object_set_boolean_member (route, "airplay1_hls", TRUE);
      json_object_set_object_member (request, "route", route);
      if (self->desktop)
        {
          json_object_set_string_member (source, "kind", "desktop");
          json_object_set_int_member (source, "node", self->node);
          json_object_set_boolean_member (source, "window", self->window);
          json_object_set_boolean_member (source, "fill", self->fill);
          json_object_set_boolean_member (source, "audio", self->desktop_audio);
          if (self->audio_device && *self->audio_device)
            json_object_set_string_member (source, "audio_device", self->audio_device);
          json_object_set_boolean_member (source, "economy", self->economy);
          json_object_set_boolean_member (source, "software", self->software);
        }
      else
        {
          json_object_set_boolean_member (request, "progress", TRUE);
          json_object_set_boolean_member (request, "mixer", TRUE);
          json_object_set_string_member (source, "kind", "file");
          json_object_set_string_member (source, "path", self->path);
          guint audio = nd_source_spec_get_audio_track (self->media);
          if (audio)
            json_object_set_int_member (source, "audio_track", audio);
          const NdSubtitleChoice *choice = nd_source_spec_get_subtitle (self->media);
          if (choice->track || choice->external)
            {
              JsonObject *subtitle = json_object_new ();
              if (choice->external)
                json_object_set_string_member (subtitle, "path", g_file_peek_path (choice->external));
              else
                json_object_set_int_member (subtitle, "track", choice->track);
              json_object_set_int_member (subtitle, "offset_ms", choice->offset_ms);
              json_object_set_boolean_member (subtitle, "burn", TRUE);
              json_object_set_object_member (source, "subtitle", subtitle);
            }
        }
      json_object_set_object_member (request, "source", source);
    }
  json_node_set_object (root, request);
  g_autofree gchar *frame = json_to_string (root, FALSE);
  if (!nd_go_client_send (self->client, frame, NULL))
    {
      if (self->controlling)
        {
          control_failed (self);
          return;
        }
      drop_client (self);
      finish (self, _("The media request could not be sent."));
      return;
    }
  g_clear_handle_id (&self->timer, g_source_remove);
  if (self->controlling)
    self->timer = g_timeout_add (15000, expired, self);
  else if (self->desktop)
    desktop_deadline (self, g_str_equal (op, "start"));
  else
    self->timer = g_timeout_add (self->stopping || self->forgetting ? 3000 : 45000, expired, self);
}

static void
on_ready (NdGoClient *client, NdFilePlayer *self)
{
  self->ready = TRUE;
  command (self, "start", NULL);
}

static void
on_closed (NdGoClient *client, const gchar *reason, NdFilePlayer *self)
{
  drop_client (self);
  if (nd_file_player_busy (self))
    finish_with_code (self, _("The media service disconnected."), "DISCONNECTED", FALSE);
}

static const gchar *
text_field (JsonObject *obj, const gchar *name)
{
  JsonNode *node = json_object_get_member (obj, name);
  return node && json_node_get_value_type (node) == G_TYPE_STRING ? json_node_get_string (node) : "";
}

static gint64
number_field (JsonObject *obj, const gchar *name)
{
  JsonNode *node = json_object_get_member (obj, name);
  return node && json_node_get_value_type (node) == G_TYPE_INT64 ? json_node_get_int (node) : -1;
}

static const gchar *
error_message (NdFilePlayer *self, const gchar *code)
{

  if (g_str_equal (code, "SUBTITLE_UNAVAILABLE"))
    return _("Could not display these subtitles. Check the selected track, file and installed codecs.");
  if (g_str_equal (code, "AUDIO_TRACK_UNAVAILABLE"))
    return _("The selected audio track is unavailable. Choose another track or Automatic.");
  if (g_str_equal (code, "AIRPLAY_AUTH_REQUIRED"))
    return _("This AirPlay receiver requires authentication. Choose another receiver or protocol.");
  if (g_str_equal (code, "PAIRING_REJECTED") || g_str_equal (code, "INVALID_PIN"))
    return _("Pairing failed. Check the code on your receiver.");
  if (g_str_equal (code, "UNSUPPORTED_ROUTE") || g_str_equal (code, "UNSUPPORTED_MEDIA"))
    return _("The receiver or media format is not supported.");
  if (self->desktop && g_str_equal (code, "TRANSCODER_FAILED"))
    return _("Check that FFmpeg and the live video encoder are installed.");
  if (self->desktop && g_str_equal (code, "CAPTURE_FAILED"))
    return _("Check screen sharing permission and the PipeWire session, then choose the screen again.");
  if (self->desktop && g_str_equal (code, "PLAY_REJECTED"))
    return _("The AirPlay 1 receiver rejected /play. Check live video support or try another protocol.");
  if (self->desktop && g_str_equal (code, "PLAY_TIMEOUT") &&
      self->route && g_strcmp0 (self->route->protocol, "airplay") == 0)
    return _("The playback command timed out. If available, select the same receiver via DLNA.");
  if (self->desktop && g_str_equal (code, "PLAY_TIMEOUT"))
    return _("The playback command timed out. Check that the receiver is awake and retry.");
  if (self->desktop && g_str_equal (code, "PLAY_FAILED"))
    return _("The playback command failed. Check the receiver and retry.");
  if (self->desktop && g_str_equal (code, "HTTP_HEAD_ONLY"))
    return _("The receiver sent only a HEAD request. Check live video support or try another protocol.");
  if (self->desktop && g_str_equal (code, "HTTP_REJECTED"))
    return _("The receiver’s HTTP request was rejected. Refresh the receiver list and restart sharing.");
  if (self->desktop && g_str_equal (code, "HTTP_NO_DATA"))
    return _("The media GET request was accepted but no data was sent. Check the video encoder and retry.");
  if (self->desktop && g_str_equal (code, "HTTP_PLAYLIST_ONLY"))
    return _("The receiver fetched only the playlist. Check HLS support or try another protocol.");
  if (self->desktop && g_str_equal (code, "HTTP_UNREACHABLE"))
    return _("No media request reached the local port. Check the receiver’s network and live playback support.");
  if (self->desktop && g_str_equal (code, "HTTP_PENDING"))
    return _("The receiver requested the stream but no media could be sent. Check the connection and video codecs.");
  if (self->desktop && g_str_equal (code, "HTTP_INTERRUPTED"))
    return _("Live transmission failed after it started. Check the receiver and network connection before retrying.");
  if (self->desktop)
    return _("Desktop streaming failed. Check screen sharing permissions and receiver support for live video.");
  if (g_str_equal (code, "TRANSCODER_FAILED") || g_str_equal (code, "CONVERSION_FAILED"))
    return _("Conversion failed. Check FFmpeg and available disk space.");
  if (g_str_equal (code, "HTTP_UNREACHABLE"))
    return _("The receiver cannot reach the file on this network.");
  return _("Could not play this file. Check the receiver, network and available space for conversion.");
}

static void
file_progress (NdFilePlayer *self, JsonObject *obj, gint64 seq, gboolean seeked)
{
  if (!self->confirmed || self->desktop || self->stopping || self->pairing ||
      self->seeking != seeked || self->controlling != seeked ||
      (seeked && self->pending) ||
      !g_str_equal (text_field (obj, "state"), self->paused ? "paused" : "playing"))
    return;
  JsonNode *position = json_object_get_member (obj, "position_ms");
  JsonNode *duration = json_object_get_member (obj, "duration_ms");
  JsonNode *seekable = json_object_get_member (obj, "seekable");
  if (!position || json_node_get_value_type (position) != G_TYPE_INT64 ||
      !duration || json_node_get_value_type (duration) != G_TYPE_INT64 ||
      !seekable || json_node_get_value_type (seekable) != G_TYPE_BOOLEAN)
    return;
  gint64 pos = json_node_get_int (position);
  gint64 total = json_node_get_int (duration);
  if (pos < -1 || total < -1 || (total >= 0 && pos > total) ||
      (seeked && pos < 0) || total > G_GINT64_CONSTANT (9007199254740991))
    return;
  self->sequence = seq;
  self->duration_ms = total;
  self->seekable = json_node_get_boolean (seekable) && total > 0 && pos >= 0;
  if (seeked)
    {
      self->seeking = self->controlling = FALSE;
      g_clear_handle_id (&self->timer, g_source_remove);
    }
  g_signal_emit (self, progress_signal, 0, pos, total, self->seekable);
}

static void
file_mixer (NdFilePlayer *self, JsonObject *obj, gint64 seq, gboolean changed)
{
  if (!self->confirmed || self->desktop || self->stopping || self->pairing ||
      self->mixing != changed || self->controlling != changed ||
      (changed && self->pending) ||
      !g_str_equal (text_field (obj, "state"), self->paused ? "paused" : "playing"))
    return;

  JsonNode *volume = json_object_get_member (obj, "volume");
  JsonNode *mute = json_object_get_member (obj, "mute");
  JsonNode *can_volume = json_object_get_member (obj, "can_volume");
  JsonNode *can_mute = json_object_get_member (obj, "can_mute");
  if (!volume || (json_node_get_value_type (volume) != G_TYPE_DOUBLE &&
                  json_node_get_value_type (volume) != G_TYPE_INT64) ||
      !mute || json_node_get_value_type (mute) != G_TYPE_BOOLEAN ||
      !can_volume || json_node_get_value_type (can_volume) != G_TYPE_BOOLEAN ||
      !can_mute || json_node_get_value_type (can_mute) != G_TYPE_BOOLEAN)
    return;
  gdouble level = json_node_get_double (volume);
  if (level != -1 && !(level >= 0 && level <= 1))
    return;
  self->sequence = seq;
  self->can_volume = json_node_get_boolean (can_volume) && level >= 0;
  self->can_mute = json_node_get_boolean (can_mute);
  if (changed)
    {
      self->mixing = self->controlling = FALSE;
      g_clear_handle_id (&self->timer, g_source_remove);
    }
  g_signal_emit (self, mixer_signal, 0, level, json_node_get_boolean (mute),
                 self->can_volume, self->can_mute);
}

static void
on_message (NdGoClient *client, const gchar *json, NdFilePlayer *self)
{
  g_autoptr(JsonParser) parser = json_parser_new ();
  if (!nd_file_player_busy (self) || !json_parser_load_from_data (parser, json, -1, NULL))
    return;
  JsonObject *obj = json_node_get_object (json_parser_get_root (parser));
  if (json_object_has_member (obj, "reply"))
    {
      if (g_strcmp0 (text_field (obj, "reply"), self->pending))
        return;
      g_clear_pointer (&self->pending, g_free);
      if (self->controlling)
        {
          /* Acceptance only acknowledges receipt. A matching state event
           * must follow before the UI can change its confirmed state. */
          if (!json_object_get_boolean_member (obj, "ok"))
            control_failed (self);
          return;
        }
      if (!json_object_get_boolean_member (obj, "ok"))
        {
          const gchar *code = text_field (obj, "error");
          if (self->stopping || self->sequence)
            drop_client (self);
          finish_with_code (self, error_message (self, code), code, FALSE);
        }
      else if (self->forgetting)
        finish (self, NULL);
      return;
    }

  gint64 seq = number_field (obj, "seq");
  if (!self->uuid || g_strcmp0 (text_field (obj, "session"), self->uuid) ||
      number_field (obj, "generation") != self->generation || seq <= self->sequence)
    return;
  const gchar *event = text_field (obj, "event");
  if (g_str_equal (event, "pair_credentials"))
    {
      JsonNode *creds = json_object_get_member (obj, "credentials");
      if (creds && JSON_NODE_HOLDS_OBJECT (creds) && self->route && self->route->device)
        {
          self->sequence = seq;
          g_autofree gchar *blob = json_to_string (creds, FALSE);
          g_free (self->credentials_json);
          self->credentials_json = g_strdup (blob);
          g_signal_emit (self, credentials_signal, 0, self->route->device, blob);
        }
      return;
    }
  if (g_str_equal (event, "mixer") || g_str_equal (event, "mixer_changed"))
    {
      file_mixer (self, obj, seq, g_str_equal (event, "mixer_changed"));
      return;
    }
  if (g_str_equal (event, "progress") || g_str_equal (event, "seeked"))
    {
      file_progress (self, obj, seq, g_str_equal (event, "seeked"));
      return;
    }
  if (g_str_equal (event, "transport"))
    {
      /* Never forward arbitrary helper strings or stale listener details. */
      static const gchar *phases[] = { "listening", "requested", "sending" };
      gint64 port = number_field (obj, "port");
      if (!self->desktop || self->stopping || port < 1 || port > 65535 ||
          (self->port && self->port != port) || self->phase >= G_N_ELEMENTS (phases) ||
          !g_str_equal (text_field (obj, "phase"), phases[self->phase]))
        return;
      self->sequence = seq;
      self->port = (guint) port;
      const gchar *phase = phases[self->phase++];
      if (self->phase == 1)
        desktop_deadline (self, TRUE);
      else if (self->phase == 3)
        {
          static const gchar *const names[] = {
            "libx264", "libopenh264", "h264_vaapi", "h264_nvenc", "h264_qsv", "h264_v4l2m2m"
          };
          const gchar *encoder = text_field (obj, "encoder");
          for (guint i = 0; i < G_N_ELEMENTS (names); i++)
            if (g_str_equal (encoder, names[i]))
              {
                self->encoder = names[i];
                break;
              }
          if (self->confirmed)
            g_clear_handle_id (&self->timer, g_source_remove);
        }
      g_signal_emit (self, transport_signal, 0, self->port, phase);
      return;
    }
  self->sequence = seq;
  if (g_str_equal (event, "ended"))
    {
      JsonNode *completed = json_object_get_member (obj, "completed");
      gboolean natural = self->confirmed && !self->desktop && !self->stopping &&
                         !self->pairing && completed &&
                         json_node_get_value_type (completed) == G_TYPE_BOOLEAN &&
                         json_node_get_boolean (completed);
      finish_with_result (self, NULL, natural);
    }
  else if (self->stopping)
    return;
  else if (g_str_equal (event, "error"))
    {
      const gchar *code = text_field (obj, "code");
      finish_with_code (self, error_message (self, code), code, FALSE);
    }
  else if (self->confirmed && !self->desktop)
    {
      if (!self->controlling || self->pending)
        return;
      if (g_str_equal (event, "control_failed"))
        {
          control_failed (self);
          return;
        }
      if (self->seeking || self->mixing)
        return;
      const gchar *expected = self->paused ? "playing" : "paused";
      if (!g_str_equal (event, "state") || !g_str_equal (text_field (obj, "state"), expected))
        return;
      self->paused = !self->paused;
      self->controlling = FALSE;
      g_clear_handle_id (&self->timer, g_source_remove);
      g_signal_emit (self, state_signal, 0, expected, self->route->name);
    }
  else if (g_str_equal (event, "pairing_required") && !self->pairing)
    {
      if (self->desktop)
        self->remaining_us = MAX (1, self->deadline_us - g_get_monotonic_time ());
      self->pairing = TRUE;
      g_clear_handle_id (&self->timer, g_source_remove);
      g_signal_emit (self, state_signal, 0, "pairing", self->route->name);
    }
  else if (g_str_equal (event, "state") && g_str_equal (text_field (obj, "state"), "preparing"))
    {
      if (!self->desktop)
        g_clear_handle_id (&self->timer, g_source_remove);
      g_signal_emit (self, state_signal, 0, "preparing", self->route->name);
    }
  else if (g_str_equal (event, "state") && g_str_equal (text_field (obj, "state"), "connecting"))
    {
      if (!self->desktop)
        {
          g_clear_handle_id (&self->timer, g_source_remove);
          self->timer = g_timeout_add_seconds (125, expired, self);
        }
      g_signal_emit (self, state_signal, 0, "connecting", self->route->name);
    }
  else if (g_str_equal (event, "state") && g_str_equal (text_field (obj, "state"), "playing"))
    {
      if (self->desktop && self->pairing)
        return;
      self->pairing = FALSE;
      self->confirmed = TRUE;
      if (!self->desktop || self->phase == 3)
        g_clear_handle_id (&self->timer, g_source_remove);
      const gchar *detail = self->route->name;
      if (self->desktop)
        detail = g_str_equal (text_field (obj, "detail"), "video_only") ? "video_only" : "live";
      g_signal_emit (self, state_signal, 0, "playing", detail);
    }
}

gboolean
nd_file_player_busy (NdFilePlayer *self)
{
  return self->uuid || self->forgetting;
}

static void
launch (NdFilePlayer *self, const NdRoute *route)
{
  self->completed = FALSE;
  self->route = nd_route_copy (route);
  self->uuid = g_uuid_string_random ();
  gint64 generation = ++self->generation;
  g_signal_emit (self, state_signal, 0, "connecting", route->name);
  if (!self->uuid || self->generation != generation)
    return;
  if (self->ready)
    {
      command (self, "start", NULL);
      return;
    }
  if (!self->client)
    self->client = nd_go_client_new (NULL);
  g_signal_connect_object (self->client, "ready", G_CALLBACK (on_ready), self, 0);
  g_signal_connect_object (self->client, "message", G_CALLBACK (on_message), self, 0);
  g_signal_connect_object (self->client, "closed", G_CALLBACK (on_closed), self, 0);
  nd_go_client_start (self->client, NULL);
}

void
nd_file_player_start (NdFilePlayer *self, NdSourceSpec *source, const NdRoute *route)
{
  if (nd_file_player_busy (self) || nd_source_spec_get_kind (source) != ND_SOURCE_FILE)
    return;
  self->media = g_object_ref (source);
  self->path = g_file_get_path (nd_source_spec_get_file (source));
  if (!self->path || !g_path_is_absolute (self->path) || !g_utf8_validate (self->path, -1, NULL))
    {
      finish (self, _("Choose a local file with a UTF-8 path."));
      return;
    }
  launch (self, route);
}

void
nd_file_player_start_desktop (NdFilePlayer *self, const NdRoute *route, int fd, guint32 node, gboolean fill, gboolean audio, gboolean window, gboolean economy, gboolean software)
{
  if (nd_file_player_busy (self) || !route || fd < 0 || node == 0 || node == G_MAXUINT32 || !nd_route_supports_desktop (route))
    {
      if (fd >= 0)
        close (fd);
      if (!nd_file_player_busy (self))
        finish (self, _("No usable screen capture or video receiver."));
      return;
    }
  drop_client (self);
  self->desktop = TRUE;
  self->node = node;
  self->window = window;
  self->fill = window && fill;
  self->desktop_audio = audio;
  self->economy = economy;
  self->software = software;
#ifdef ND_TEST_HELPER
  self->client = nd_go_client_new_desktop (ND_TEST_HELPER, fd);
#else
  self->client = nd_go_client_new_desktop (NULL, fd);
#endif
  launch (self, route);
}

void
nd_file_player_pair (NdFilePlayer *self, const gchar *pin)
{
  if (self->pairing && !self->stopping)
    {
      self->pairing = FALSE;
      command (self, "pair_reply", pin);
    }
}

void
nd_file_player_set_credentials (NdFilePlayer *self, const gchar *credentials_json)
{
  g_free (self->credentials_json);
  self->credentials_json = credentials_json && *credentials_json ? g_strdup (credentials_json) : NULL;
}

void
nd_file_player_set_audio_device (NdFilePlayer *self, const gchar *audio_device)
{
  g_free (self->audio_device);
  self->audio_device = audio_device && *audio_device ? g_strdup (audio_device) : NULL;
}

gboolean
nd_file_player_set_paused (NdFilePlayer *self, gboolean paused)
{
  if (!self->uuid || !self->ready || self->desktop || !self->confirmed ||
      self->stopping || self->pairing || self->controlling || self->pending ||
      self->paused == paused)
    return FALSE;
  self->controlling = TRUE;
  command (self, paused ? "pause" : "resume", NULL);
  return self->controlling;
}

gboolean
nd_file_player_seek (NdFilePlayer *self, gint64 position_ms)
{
  if (!self->uuid || !self->ready || self->desktop || !self->confirmed ||
      self->stopping || self->pairing || self->controlling || self->pending ||
      !self->seekable || position_ms < 0 || position_ms >= self->duration_ms)
    return FALSE;
  self->target_ms = position_ms;
  self->seeking = self->controlling = TRUE;
  command (self, "seek", NULL);
  return self->seeking;
}

static gboolean
submit_mixer (NdFilePlayer *self, gboolean volume, gdouble level, gboolean mute)
{
  if (!self->uuid || !self->ready || self->desktop || !self->confirmed ||
      self->stopping || self->pairing || self->controlling || self->pending ||
      (volume ? !self->can_volume || !(level >= 0 && level <= 1) : !self->can_mute))
    return FALSE;
  self->target_volume = level;
  self->target_mute = mute;
  self->mixing = self->controlling = TRUE;
  command (self, volume ? "volume" : "mute", NULL);
  return self->mixing;
}

gboolean
nd_file_player_set_volume (NdFilePlayer *self, gdouble volume)
{
  return submit_mixer (self, TRUE, volume, FALSE);
}

gboolean
nd_file_player_set_mute (NdFilePlayer *self, gboolean mute)
{
  return submit_mixer (self, FALSE, -1, mute);
}

void
nd_file_player_stop (NdFilePlayer *self)
{
  if (!self->uuid || self->stopping)
    return;
  self->mixing = self->seeking = self->controlling = FALSE;
  self->stopping = TRUE;
  if (!self->ready || self->desktop)
    {
      drop_client (self);
      finish (self, NULL);
      return;
    }
  g_signal_emit (self, state_signal, 0, "stopping", "");
  command (self, "stop", NULL);
}

void
nd_file_player_forget (NdFilePlayer *self)
{
  if (nd_file_player_busy (self))
    return;
  g_clear_pointer (&self->credentials_json, g_free);
  self->forgetting = TRUE;
  if (self->ready)
    command (self, "forget", NULL);
  else
    finish (self, NULL);
}

static void
nd_file_player_dispose (GObject *object)
{
  NdFilePlayer *self = ND_FILE_PLAYER (object);
  drop_client (self);
  reset (self);
  g_clear_pointer (&self->credentials_json, g_free);
  g_clear_pointer (&self->audio_device, g_free);
  G_OBJECT_CLASS (nd_file_player_parent_class)->dispose (object);
}

static void
nd_file_player_class_init (NdFilePlayerClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = nd_file_player_dispose;
  credentials_signal = g_signal_new ("credentials", ND_TYPE_FILE_PLAYER, G_SIGNAL_RUN_LAST,
                                     0, NULL, NULL, NULL, G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_STRING);
  transport_signal = g_signal_new ("transport", ND_TYPE_FILE_PLAYER, G_SIGNAL_RUN_LAST,
                                   0, NULL, NULL, NULL, G_TYPE_NONE, 2, G_TYPE_UINT, G_TYPE_STRING);
  mixer_signal = g_signal_new ("mixer", ND_TYPE_FILE_PLAYER, G_SIGNAL_RUN_LAST,
                               0, NULL, NULL, NULL, G_TYPE_NONE, 4,
                               G_TYPE_DOUBLE, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN);
  progress_signal = g_signal_new ("progress", ND_TYPE_FILE_PLAYER, G_SIGNAL_RUN_LAST,
                                  0, NULL, NULL, NULL, G_TYPE_NONE, 3,
                                  G_TYPE_INT64, G_TYPE_INT64, G_TYPE_BOOLEAN);
  state_signal = g_signal_new ("state", ND_TYPE_FILE_PLAYER, G_SIGNAL_RUN_LAST,
                               0, NULL, NULL, NULL, G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_STRING);
}

static void
nd_file_player_init (NdFilePlayer *self)
{
}

NdFilePlayer *
nd_file_player_new (void)
{
  return g_object_new (ND_TYPE_FILE_PLAYER, NULL);
}


const gchar *
nd_file_player_get_encoder (NdFilePlayer *self)
{
  return self->encoder;
}
