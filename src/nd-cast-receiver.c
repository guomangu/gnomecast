/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-cast-receiver.h"
#include "nd-go-client.h"
#include <json-glib/json-glib.h>

enum {
  SIG_READY,
  SIG_STREAM_RECEIVED,
  SIG_STREAM_STOPPED,
  SIG_CONTROL,
  SIG_AIR_PIN,
  SIG_RELAY_STATE,
  SIG_PAIRING_REQUIRED,
  SIG_LOG,
  SIG_ERROR,
  SIG_STOPPED,
  N_SIGNALS
};

static guint signals[N_SIGNALS];

struct _NdCastReceiver
{
  GObject parent_instance;

  gchar      *helper_path;
  NdGoClient *client;
  guint64     req_seq;
  gboolean    running;
  gboolean    stopping;

  /* Pending start configuration */
  gchar      *cfg_interface;
  gchar      *cfg_name;
  guint       cfg_port;
  guint       cfg_cast_port;
  guint       cfg_miracast_port;
  guint       cfg_mice_port;
  gboolean    cfg_airplay;
  gboolean    cfg_cast;
  gboolean    cfg_dlna;
  gboolean    cfg_miracast;
  gboolean    cfg_disable_mdns;

  /* Runtime network endpoints */
  gchar      *ip;
  gchar      *air_device;
  gchar      *air_pi;
  gchar      *air_key;
  gchar      *iface;
  guint       port;
  guint       cast_port;
  guint       miracast_port;
  guint       mice_port;
  gchar      *web_url;
  gchar      *name;

  /* Active incoming stream snapshot */
  gchar      *stream_id;
  gchar      *stream_url;
  gchar      *stream_proto;
  gchar      *stream_title;
  gchar      *stream_sender;
  gboolean    stream_live;
};

G_DEFINE_TYPE (NdCastReceiver, nd_cast_receiver, G_TYPE_OBJECT)

static const gchar *
obj_string (JsonObject *obj, const gchar *member)
{
  if (!obj || !json_object_has_member (obj, member))
    return NULL;
  JsonNode *node = json_object_get_member (obj, member);
  if (!node || json_node_get_value_type (node) != G_TYPE_STRING)
    return NULL;
  return json_node_get_string (node);
}

static guint
obj_uint (JsonObject *obj, const gchar *member)
{
  if (!obj || !json_object_has_member (obj, member))
    return 0;
  JsonNode *node = json_object_get_member (obj, member);
  if (!node || json_node_get_value_type (node) != G_TYPE_INT64)
    return 0;
  gint64 val = json_node_get_int (node);
  return val > 0 ? (guint) val : 0;
}

static gboolean
obj_bool (JsonObject *obj, const gchar *member)
{
  if (!obj || !json_object_has_member (obj, member))
    return FALSE;
  JsonNode *node = json_object_get_member (obj, member);
  if (!node || json_node_get_value_type (node) != G_TYPE_BOOLEAN)
    return FALSE;
  return json_node_get_boolean (node);
}

static void
clear_stream_state (NdCastReceiver *self)
{
  g_clear_pointer (&self->stream_id, g_free);
  g_clear_pointer (&self->stream_url, g_free);
  g_clear_pointer (&self->stream_proto, g_free);
  g_clear_pointer (&self->stream_title, g_free);
  g_clear_pointer (&self->stream_sender, g_free);
  self->stream_live = FALSE;
}

static void
clear_runtime_state (NdCastReceiver *self)
{
  self->running = FALSE;
  g_clear_pointer (&self->ip, g_free);
  g_clear_pointer (&self->air_device, g_free);
  g_clear_pointer (&self->air_pi, g_free);
  g_clear_pointer (&self->air_key, g_free);
  g_clear_pointer (&self->iface, g_free);
  self->port = 0;
  self->cast_port = 0;
  self->miracast_port = 0;
  self->mice_port = 0;
  g_clear_pointer (&self->web_url, g_free);
  g_clear_pointer (&self->name, g_free);
  clear_stream_state (self);
}

static gchar *
next_req_id (NdCastReceiver *self)
{
  self->req_seq++;
  return g_strdup_printf ("r%" G_GUINT64_FORMAT, self->req_seq);
}

static gboolean
send_builder (NdCastReceiver *self, JsonBuilder *b)
{
  if (!self->client)
    return FALSE;
  g_autoptr(JsonGenerator) gen = json_generator_new ();
  g_autoptr(JsonNode) root = json_builder_get_root (b);
  json_generator_set_root (gen, root);
  g_autofree gchar *json = json_generator_to_data (gen, NULL);
  return nd_go_client_send (self->client, json, NULL);
}

static void
client_ready_cb (NdGoClient *client, gpointer data)
{
  NdCastReceiver *self = ND_CAST_RECEIVER (data);
  if (client != self->client || self->stopping)
    return;

  g_autoptr(JsonBuilder) b = json_builder_new ();
  g_autofree gchar *id = next_req_id (self);
  json_builder_begin_object (b);
  json_builder_set_member_name (b, "v");
  json_builder_add_int_value (b, 1);
  json_builder_set_member_name (b, "id");
  json_builder_add_string_value (b, id);
  json_builder_set_member_name (b, "op");
  json_builder_add_string_value (b, "start_receiver");
  if (self->cfg_interface && *self->cfg_interface)
    {
      json_builder_set_member_name (b, "interface");
      json_builder_add_string_value (b, self->cfg_interface);
    }
  if (self->cfg_name && *self->cfg_name)
    {
      json_builder_set_member_name (b, "name");
      json_builder_add_string_value (b, self->cfg_name);
    }
  json_builder_set_member_name (b, "port");
  json_builder_add_int_value (b, self->cfg_port);
  if (self->cfg_cast_port > 0)
    {
      json_builder_set_member_name (b, "cast_port");
      json_builder_add_int_value (b, self->cfg_cast_port);
    }
  if (self->cfg_miracast_port > 0)
    {
      json_builder_set_member_name (b, "miracast_port");
      json_builder_add_int_value (b, self->cfg_miracast_port);
    }
  if (self->cfg_mice_port > 0)
    {
      json_builder_set_member_name (b, "mice_port");
      json_builder_add_int_value (b, self->cfg_mice_port);
    }
  json_builder_set_member_name (b, "airplay");
  json_builder_add_boolean_value (b, self->cfg_airplay);
  json_builder_set_member_name (b, "cast");
  json_builder_add_boolean_value (b, self->cfg_cast);
  json_builder_set_member_name (b, "dlna");
  json_builder_add_boolean_value (b, self->cfg_dlna);
  json_builder_set_member_name (b, "miracast");
  json_builder_add_boolean_value (b, self->cfg_miracast);
  if (self->cfg_disable_mdns)
    {
      json_builder_set_member_name (b, "disable_mdns");
      json_builder_add_boolean_value (b, TRUE);
    }
  json_builder_end_object (b);

  if (!send_builder (self, b))
    g_signal_emit (self, signals[SIG_ERROR], 0, "SEND_FAILED", "Unable to start receiver");
}

static void
client_message_cb (NdGoClient *client, const gchar *json, gpointer data)
{
  NdCastReceiver *self = ND_CAST_RECEIVER (data);
  if (client != self->client)
    return;

  g_autoptr(JsonParser) parser = json_parser_new ();
  if (!json_parser_load_from_data (parser, json, -1, NULL))
    return;
  JsonNode *root = json_parser_get_root (parser);
  if (!root || !JSON_NODE_HOLDS_OBJECT (root))
    return;
  JsonObject *obj = json_node_get_object (root);

  const gchar *reply = obj_string (obj, "reply");
  if (reply)
    {
      if (!obj_bool (obj, "ok"))
        {
          const gchar *err = obj_string (obj, "error");
          const gchar *detail = obj_string (obj, "detail");
          g_signal_emit (self, signals[SIG_ERROR], 0,
                         err ? err : "ERROR", detail ? detail : "");
        }
      return;
    }

  const gchar *event = obj_string (obj, "event");
  if (!event)
    return;

  if (g_strcmp0 (event, "receiver_ready") == 0)
    {
      g_free (self->ip);
      self->ip = g_strdup (obj_string (obj, "ip"));
      g_free (self->air_device);
      self->air_device = g_strdup (obj_string (obj, "air_device"));
      g_free (self->air_pi);
      self->air_pi = g_strdup (obj_string (obj, "air_pi"));
      g_free (self->air_key);
      self->air_key = g_strdup (obj_string (obj, "air_key"));
      g_free (self->iface);
      self->iface = g_strdup (obj_string (obj, "interface"));
      self->port = obj_uint (obj, "port");
      self->cast_port = obj_uint (obj, "cast_port");
      self->miracast_port = obj_uint (obj, "miracast_port");
      self->mice_port = obj_uint (obj, "mice_port");
      g_free (self->web_url);
      self->web_url = g_strdup (obj_string (obj, "web_url"));
      g_free (self->name);
      self->name = g_strdup (obj_string (obj, "name"));
      self->running = TRUE;
      g_signal_emit (self, signals[SIG_READY], 0,
                     self->ip ? self->ip : "",
                     self->port,
                     self->cast_port,
                     self->miracast_port,
                     self->web_url ? self->web_url : "");
    }
  else if (g_strcmp0 (event, "incoming_stream") == 0)
    {
      clear_stream_state (self);
      self->stream_id = g_strdup (obj_string (obj, "stream_id"));
      self->stream_proto = g_strdup (obj_string (obj, "protocol"));
      self->stream_title = g_strdup (obj_string (obj, "title"));
      self->stream_sender = g_strdup (obj_string (obj, "sender"));
      self->stream_url = g_strdup (obj_string (obj, "media_url"));
      self->stream_live = obj_bool (obj, "live");
      const gchar *kind = obj_string (obj, "kind");
      const gchar *ctype = obj_string (obj, "content_type");
      g_signal_emit (self, signals[SIG_STREAM_RECEIVED], 0,
                     self->stream_id ? self->stream_id : "",
                     self->stream_proto ? self->stream_proto : "",
                     kind ? kind : "url",
                     self->stream_title ? self->stream_title : "",
                     self->stream_sender ? self->stream_sender : "",
                     self->stream_url ? self->stream_url : "",
                     ctype ? ctype : "video/mp4",
                     self->stream_live);
    }
  else if (g_strcmp0 (event, "airplay_pin") == 0)
    {
      const gchar *pin = obj_string (obj, "pin");
      if (pin && strlen (pin) == 4 && strspn (pin, "0123456789") == 4)
        g_signal_emit (self, signals[SIG_AIR_PIN], 0, pin);
    }
  else if (g_strcmp0 (event, "incoming_control") == 0)
    {
      const gchar *id = obj_string (obj, "stream_id");
      const gchar *action = obj_string (obj, "action");
      JsonNode *v = json_object_get_member (obj, "value");
      double value = 0;
      if (v && JSON_NODE_HOLDS_VALUE (v))
        value = json_node_get_value_type (v) == G_TYPE_BOOLEAN ?
                json_node_get_boolean (v) : json_node_get_double (v);
      if (id && *id && action)
        g_signal_emit (self, signals[SIG_CONTROL], 0, id, action, value);
    }
  else if (g_strcmp0 (event, "incoming_stopped") == 0)
    {
      g_autofree gchar *sid = g_strdup (obj_string (obj, "stream_id"));
      const gchar *reason = obj_string (obj, "reason");
      if (g_strcmp0 (sid, self->stream_id) == 0)
        clear_stream_state (self);
      g_signal_emit (self, signals[SIG_STREAM_STOPPED], 0,
                     sid ? sid : "", reason ? reason : "stopped");
    }
  else if (g_strcmp0 (event, "relay_state") == 0)
    {
      const gchar *relay_id = obj_string (obj, "relay_id");
      const gchar *stream_id = obj_string (obj, "stream_id");
      const gchar *state = obj_string (obj, "state");
      const gchar *target = obj_string (obj, "target_name");
      const gchar *proto = obj_string (obj, "protocol");
      const gchar *detail = obj_string (obj, "detail");
      g_signal_emit (self, signals[SIG_RELAY_STATE], 0,
                     relay_id ? relay_id : "",
                     stream_id ? stream_id : "",
                     state ? state : "idle",
                     target ? target : "",
                     proto ? proto : "",
                     detail ? detail : "");
    }
  else if (g_strcmp0 (event, "relay_pairing_required") == 0)
    {
      g_signal_emit (self, signals[SIG_PAIRING_REQUIRED], 0);
    }
  else if (g_strcmp0 (event, "receiver_log") == 0)
    {
      const gchar *proto = obj_string (obj, "protocol");
      const gchar *msg = obj_string (obj, "message");
      if (msg && *msg)
        {
          g_debug ("NdCastReceiver [%s]: %s", proto ? proto : "receiver", msg);
          g_signal_emit (self, signals[SIG_LOG], 0,
                         proto ? proto : "receiver", msg);
        }
    }
}

static void
client_closed_cb (NdGoClient *client, const gchar *reason, gpointer data)
{
  NdCastReceiver *self = ND_CAST_RECEIVER (data);
  if (client != self->client)
    return;
  g_clear_object (&self->client);
  clear_runtime_state (self);
  self->stopping = FALSE;
  g_signal_emit (self, signals[SIG_STOPPED], 0, reason ? reason : "");
}

void
nd_cast_receiver_start (NdCastReceiver *self, const NdReceiverConfig *config)
{
  g_return_if_fail (ND_IS_CAST_RECEIVER (self));
  g_return_if_fail (config != NULL);

  nd_cast_receiver_stop (self);

  g_free (self->cfg_interface);
  self->cfg_interface = g_strdup (config->interface);
  g_free (self->cfg_name);
  self->cfg_name = g_strdup (config->name);
  self->cfg_port = config->port;
  self->cfg_cast_port = config->cast_port;
  self->cfg_miracast_port = config->miracast_port;
  self->cfg_mice_port = config->mice_port;
  self->cfg_airplay = config->enable_airplay;
  self->cfg_cast = config->enable_cast;
  self->cfg_dlna = config->enable_dlna;
  self->cfg_miracast = config->enable_miracast;
  self->cfg_disable_mdns = config->disable_mdns;
  self->stopping = FALSE;

  self->client = nd_go_client_new_receiver (self->helper_path);
  g_signal_connect_object (self->client, "ready", G_CALLBACK (client_ready_cb), self, 0);
  g_signal_connect_object (self->client, "message", G_CALLBACK (client_message_cb), self, 0);
  g_signal_connect_object (self->client, "closed", G_CALLBACK (client_closed_cb), self, 0);
  nd_go_client_start (self->client, NULL);
}

void
nd_cast_receiver_stop (NdCastReceiver *self)
{
  g_return_if_fail (ND_IS_CAST_RECEIVER (self));
  self->stopping = TRUE;
  if (self->client)
    {
      NdGoClient *client = g_steal_pointer (&self->client);
      nd_go_client_stop (client);
      g_object_unref (client);
    }
  gboolean was_running = self->running;
  clear_runtime_state (self);
  if (was_running)
    g_signal_emit (self, signals[SIG_STOPPED], 0, "user");
}

gboolean
nd_cast_receiver_start_relay (NdCastReceiver *self,
                              const gchar    *relay_id,
                              const NdRoute  *route,
                              const gchar    *stream_id,
                              const gchar    *av_mode,
                              gboolean        economy,
                              gboolean        software)
{
  g_return_val_if_fail (ND_IS_CAST_RECEIVER (self), FALSE);
  g_return_val_if_fail (route != NULL, FALSE);
  if (!self->client || !self->running)
    return FALSE;

  g_autoptr(JsonBuilder) b = json_builder_new ();
  g_autofree gchar *id = next_req_id (self);
  json_builder_begin_object (b);
  json_builder_set_member_name (b, "v");
  json_builder_add_int_value (b, 1);
  json_builder_set_member_name (b, "id");
  json_builder_add_string_value (b, id);
  json_builder_set_member_name (b, "op");
  json_builder_add_string_value (b, "relay_start");
  if (relay_id && *relay_id)
    {
      json_builder_set_member_name (b, "relay_id");
      json_builder_add_string_value (b, relay_id);
    }
  if (stream_id && *stream_id)
    {
      json_builder_set_member_name (b, "stream_id");
      json_builder_add_string_value (b, stream_id);
    }
  if (av_mode && *av_mode)
    {
      json_builder_set_member_name (b, "av_mode");
      json_builder_add_string_value (b, av_mode);
    }
  json_builder_set_member_name (b, "economy");
  json_builder_add_boolean_value (b, economy);
  json_builder_set_member_name (b, "software");
  json_builder_add_boolean_value (b, software);

  json_builder_set_member_name (b, "route");
  json_builder_begin_object (b);
  json_builder_set_member_name (b, "protocol");
  json_builder_add_string_value (b, route->protocol ? route->protocol : "");
  json_builder_set_member_name (b, "device");
  json_builder_add_string_value (b, route->device ? route->device : "");
  json_builder_set_member_name (b, "interface");
  json_builder_add_string_value (b, route->interface ? route->interface : "");
  json_builder_set_member_name (b, "location");
  json_builder_add_string_value (b, route->location ? route->location : "");
  json_builder_set_member_name (b, "name");
  json_builder_add_string_value (b, route->name ? route->name : "");
  json_builder_set_member_name (b, "audio_only");
  json_builder_add_boolean_value (b, route->audio_only);
  if (route->airplay1)
    {
      json_builder_set_member_name (b, "airplay1");
      json_builder_add_boolean_value (b, TRUE);
    }
  if (route->airplay1_hls)
    {
      json_builder_set_member_name (b, "airplay1_hls");
      json_builder_add_boolean_value (b, TRUE);
    }
  json_builder_end_object (b);
  json_builder_end_object (b);

  return send_builder (self, b);
}

void
nd_cast_receiver_stop_relay (NdCastReceiver *self, const gchar *relay_id)
{
  g_return_if_fail (ND_IS_CAST_RECEIVER (self));
  if (!self->client || !self->running)
    return;
  g_autoptr(JsonBuilder) b = json_builder_new ();
  g_autofree gchar *id = next_req_id (self);
  json_builder_begin_object (b);
  json_builder_set_member_name (b, "v");
  json_builder_add_int_value (b, 1);
  json_builder_set_member_name (b, "id");
  json_builder_add_string_value (b, id);
  json_builder_set_member_name (b, "op");
  json_builder_add_string_value (b, "relay_stop");
  if (relay_id && *relay_id)
    {
      json_builder_set_member_name (b, "relay_id");
      json_builder_add_string_value (b, relay_id);
    }
  json_builder_end_object (b);
  send_builder (self, b);
}

void
nd_cast_receiver_stop_stream (NdCastReceiver *self, const gchar *stream_id)
{
  g_return_if_fail (ND_IS_CAST_RECEIVER (self));
  if (!self->client || !self->running || !stream_id || !*stream_id)
    return;
  g_autoptr(JsonBuilder) b = json_builder_new ();
  g_autofree gchar *id = next_req_id (self);
  json_builder_begin_object (b);
  json_builder_set_member_name (b, "v");
  json_builder_add_int_value (b, 1);
  json_builder_set_member_name (b, "id");
  json_builder_add_string_value (b, id);
  json_builder_set_member_name (b, "op");
  json_builder_add_string_value (b, "stream_stop");
  json_builder_set_member_name (b, "stream_id");
  json_builder_add_string_value (b, stream_id);
  json_builder_end_object (b);
  send_builder (self, b);
}

void
nd_cast_receiver_send_pin (NdCastReceiver *self, const gchar *pin)
{
  g_return_if_fail (ND_IS_CAST_RECEIVER (self));
  if (!self->client || !pin)
    return;
  g_autoptr(JsonBuilder) b = json_builder_new ();
  g_autofree gchar *id = next_req_id (self);
  json_builder_begin_object (b);
  json_builder_set_member_name (b, "v");
  json_builder_add_int_value (b, 1);
  json_builder_set_member_name (b, "id");
  json_builder_add_string_value (b, id);
  json_builder_set_member_name (b, "op");
  json_builder_add_string_value (b, "pair_reply");
  json_builder_set_member_name (b, "pin");
  json_builder_add_string_value (b, pin);
  json_builder_end_object (b);
  send_builder (self, b);
}

gboolean     nd_cast_receiver_is_running        (NdCastReceiver *self) { return self->running; }
const gchar *nd_cast_receiver_get_ip            (NdCastReceiver *self) { return self->ip; }
const gchar *nd_cast_receiver_get_interface     (NdCastReceiver *self) { return self->iface; }
guint        nd_cast_receiver_get_port          (NdCastReceiver *self) { return self->port; }
guint        nd_cast_receiver_get_cast_port     (NdCastReceiver *self) { return self->cast_port; }
guint        nd_cast_receiver_get_miracast_port (NdCastReceiver *self) { return self->miracast_port; }
guint        nd_cast_receiver_get_mice_port     (NdCastReceiver *self) { return self->mice_port; }
const gchar *nd_cast_receiver_get_web_url       (NdCastReceiver *self) { return self->web_url; }
const gchar *nd_cast_receiver_get_name          (NdCastReceiver *self) { return self->name; }
const gchar *nd_cast_receiver_get_stream_id     (NdCastReceiver *self) { return self->stream_id; }
const gchar *nd_cast_receiver_get_stream_url    (NdCastReceiver *self) { return self->stream_url; }
const gchar *nd_cast_receiver_get_stream_proto  (NdCastReceiver *self) { return self->stream_proto; }
const gchar *nd_cast_receiver_get_stream_title  (NdCastReceiver *self) { return self->stream_title; }
const gchar *nd_cast_receiver_get_stream_sender (NdCastReceiver *self) { return self->stream_sender; }
gboolean     nd_cast_receiver_get_stream_live   (NdCastReceiver *self) { return self->stream_live; }

static void
nd_cast_receiver_finalize (GObject *object)
{
  NdCastReceiver *self = ND_CAST_RECEIVER (object);
  if (self->client)
    {
      nd_go_client_stop (self->client);
      g_clear_object (&self->client);
    }
  clear_runtime_state (self);
  g_free (self->helper_path);
  g_free (self->cfg_interface);
  g_free (self->cfg_name);
  G_OBJECT_CLASS (nd_cast_receiver_parent_class)->finalize (object);
}

static void
nd_cast_receiver_class_init (NdCastReceiverClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_cast_receiver_finalize;

  signals[SIG_READY] = g_signal_new ("ready", ND_TYPE_CAST_RECEIVER, G_SIGNAL_RUN_LAST,
                                     0, NULL, NULL, NULL, G_TYPE_NONE, 5,
                                     G_TYPE_STRING, G_TYPE_UINT, G_TYPE_UINT, G_TYPE_UINT, G_TYPE_STRING);
  signals[SIG_STREAM_RECEIVED] = g_signal_new ("stream-received", ND_TYPE_CAST_RECEIVER, G_SIGNAL_RUN_LAST,
                                               0, NULL, NULL, NULL, G_TYPE_NONE, 8,
                                               G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                                               G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_BOOLEAN);
  signals[SIG_CONTROL] = g_signal_new ("stream-control", ND_TYPE_CAST_RECEIVER, G_SIGNAL_RUN_LAST,
                                         0, NULL, NULL, NULL, G_TYPE_NONE, 3,
                                         G_TYPE_STRING, G_TYPE_STRING, G_TYPE_DOUBLE);
  signals[SIG_AIR_PIN] = g_signal_new ("airplay-pin", ND_TYPE_CAST_RECEIVER, G_SIGNAL_RUN_LAST,
                                         0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);
  signals[SIG_STREAM_STOPPED] = g_signal_new ("stream-stopped", ND_TYPE_CAST_RECEIVER, G_SIGNAL_RUN_LAST,
                                              0, NULL, NULL, NULL, G_TYPE_NONE, 2,
                                              G_TYPE_STRING, G_TYPE_STRING);
  signals[SIG_RELAY_STATE] = g_signal_new ("relay-state", ND_TYPE_CAST_RECEIVER, G_SIGNAL_RUN_LAST,
                                           0, NULL, NULL, NULL, G_TYPE_NONE, 6,
                                           G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                                           G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
  signals[SIG_PAIRING_REQUIRED] = g_signal_new ("pairing-required", ND_TYPE_CAST_RECEIVER, G_SIGNAL_RUN_LAST,
                                                0, NULL, NULL, NULL, G_TYPE_NONE, 0);
  signals[SIG_LOG] = g_signal_new ("log", ND_TYPE_CAST_RECEIVER, G_SIGNAL_RUN_LAST,
                                   0, NULL, NULL, NULL, G_TYPE_NONE, 2,
                                   G_TYPE_STRING, G_TYPE_STRING);
  signals[SIG_ERROR] = g_signal_new ("error", ND_TYPE_CAST_RECEIVER, G_SIGNAL_RUN_LAST,
                                     0, NULL, NULL, NULL, G_TYPE_NONE, 2,
                                     G_TYPE_STRING, G_TYPE_STRING);
  signals[SIG_STOPPED] = g_signal_new ("stopped", ND_TYPE_CAST_RECEIVER, G_SIGNAL_RUN_LAST,
                                       0, NULL, NULL, NULL, G_TYPE_NONE, 1,
                                       G_TYPE_STRING);
}

static void
nd_cast_receiver_init (NdCastReceiver *self)
{
  self->cfg_airplay = TRUE;
  self->cfg_cast = TRUE;
  self->cfg_dlna = TRUE;
  self->cfg_miracast = TRUE;
}

NdCastReceiver *
nd_cast_receiver_new (const gchar *helper_path)
{
  NdCastReceiver *self = g_object_new (ND_TYPE_CAST_RECEIVER, NULL);
  self->helper_path = g_strdup (helper_path);
  return self;
}

const gchar *nd_cast_receiver_get_air_device (NdCastReceiver *self) { return self->air_device; }

const gchar *nd_cast_receiver_get_air_pi (NdCastReceiver *self) { return self->air_pi; }

const gchar *nd_cast_receiver_get_air_key (NdCastReceiver *self) { return self->air_key; }
