/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <glib/gi18n.h>
#include "gnome-network-displays-config.h"
#include "nd-receiver-page.h"
#include "nd-cast-receiver.h"
#include "nd-avahi-publisher.h"
#include "nd-qr-widget.h"
#include "nd-local-player.h"

enum {
  SIG_AUTO_RELAY_REQUESTED,
  SIG_RELAY_NATIVE_START,
  SIG_RELAY_NATIVE_STOP,
  SIG_RUNNING_CHANGED,
  N_SIGNALS
};

static guint signals[N_SIGNALS];

typedef struct
{
  gchar   *id;
  gchar   *protocol;
  gchar   *title;
  gchar   *sender;
  gchar   *media_url;
  gboolean live;
} IncomingStreamItem;

typedef struct
{
  gchar   *relay_id;
  gchar   *stream_id;
  gchar   *stream_title;
  gchar   *target_label;
  gchar   *state;
  gchar   *detail;
  gboolean is_native;
} ActiveRelayItem;

static void
incoming_stream_item_free (IncomingStreamItem *s)
{
  if (!s)
    return;
  g_free (s->id);
  g_free (s->protocol);
  g_free (s->title);
  g_free (s->sender);
  g_free (s->media_url);
  g_free (s);
}

static void
active_relay_item_free (ActiveRelayItem *r)
{
  if (!r)
    return;
  g_free (r->relay_id);
  g_free (r->stream_id);
  g_free (r->stream_title);
  g_free (r->target_label);
  g_free (r->state);
  g_free (r->detail);
  g_free (r);
}

struct _NdReceiverPage
{
  GtkBox parent_instance;

  NdCastReceiver   *receiver;
  NdAvahiPublisher *avahi_pub;
  gchar            *iface;
  gboolean          economy;
  gboolean          software;
  guint64           relay_counter;

  GPtrArray        *streams; /* element-type IncomingStreamItem */
  gchar            *selected_stream_id;
  GPtrArray        *relays;  /* element-type ActiveRelayItem */

  /* UI widgets */
  GtkButton        *toggle_button;
  GtkLabel         *status_pill;
  GtkWidget        *connection_box;
  NdQrWidget       *qr_widget;
  GtkLabel         *endpoint_label;
  GtkButton        *copy_button;
  GtkLabel         *ports_label;

  /* Collapsible settings */
  GtkEntry         *name_entry;
  GtkSpinButton    *port_spin;
  GtkCheckButton   *chk_airplay;
  GtkCheckButton   *chk_cast;
  GtkCheckButton   *chk_dlna;
  GtkCheckButton   *chk_miracast;
  GtkSwitch        *auto_relay_switch;
  GtkSwitch        *local_preview_switch;
  GtkDropDown      *av_mode_dropdown;

  /* Fedora 44 local display & live preview + Middle-zone Redirections Hub */
  GtkWidget        *hub_card;
  NdLocalPlayer    *local_player;

  /* Multi-stream & multi-relay lists */
  GtkWidget        *active_box;
  GtkListBox       *streams_list;
  GtkListBox       *relays_list;
  GtkLabel         *relay_status_label;
  GtkButton        *relay_stop_all_btn;

  /* Live protocol diagnostics log (collapsible) */
  GPtrArray        *log_lines;
  GtkLabel         *log_label;
  GtkLabel         *air_pin;
  guint             pin_timeout;
};

G_DEFINE_TYPE (NdReceiverPage, nd_receiver_page, GTK_TYPE_BOX)

static IncomingStreamItem *
find_stream (NdReceiverPage *self, const gchar *stream_id)
{
  if (!self->streams || self->streams->len == 0)
    return NULL;
  const gchar *wanted = (stream_id && *stream_id) ? stream_id : self->selected_stream_id;
  if (wanted && *wanted)
    {
      for (guint i = 0; i < self->streams->len; i++)
        {
          IncomingStreamItem *s = g_ptr_array_index (self->streams, i);
          if (g_strcmp0 (s->id, wanted) == 0)
            return s;
        }
    }
  return g_ptr_array_index (self->streams, self->streams->len - 1);
}

static ActiveRelayItem *
find_relay (NdReceiverPage *self, const gchar *relay_id)
{
  if (!self->relays || !relay_id)
    return NULL;
  for (guint i = 0; i < self->relays->len; i++)
    {
      ActiveRelayItem *r = g_ptr_array_index (self->relays, i);
      if (g_strcmp0 (r->relay_id, relay_id) == 0)
        return r;
    }
  return NULL;
}

static void
update_status_pill (NdReceiverPage *self)
{
  if (!nd_cast_receiver_is_running (self->receiver))
    {
      gtk_label_set_text (self->status_pill, _("Stopped"));
      return;
    }
  if (self->relays->len > 0)
    {
      g_autofree gchar *txt = g_strdup_printf (_("Relaying (%u)"), self->relays->len);
      gtk_label_set_text (self->status_pill, txt);
    }
  else if (self->streams->len > 0)
    {
      g_autofree gchar *txt = g_strdup_printf (_("Receiving (%u)"), self->streams->len);
      gtk_label_set_text (self->status_pill, txt);
    }
  else
    {
      gtk_label_set_text (self->status_pill, _("Listening"));
    }
}

static void
clear_listbox (GtkListBox *box)
{
  GtkListBoxRow *row;
  while ((row = gtk_list_box_get_row_at_index (box, 0)) != NULL)
    gtk_list_box_remove (box, GTK_WIDGET (row));
}

static void rebuild_streams_ui (NdReceiverPage *self);
static void rebuild_relays_ui (NdReceiverPage *self);

static const gchar *
selected_av_mode (NdReceiverPage *self)
{
  guint idx = gtk_drop_down_get_selected (self->av_mode_dropdown);
  if (idx == 1)
    return "video";
  if (idx == 2)
    return "audio";
  return "av";
}

static void
stream_preview_btn_clicked (GtkButton *btn, NdReceiverPage *self)
{
  const gchar *sid = g_object_get_data (G_OBJECT (btn), "stream-id");
  IncomingStreamItem *s = find_stream (self, sid);
  if (s && s->media_url && *s->media_url)
    nd_local_player_play (self->local_player, s->media_url, s->title, s->live, FALSE);
}

static void
local_preview_switch_changed (GObject *obj, GParamSpec *pspec, NdReceiverPage *self)
{
  if (gtk_switch_get_active (self->local_preview_switch))
    {
      IncomingStreamItem *s = find_stream (self, NULL);
      if (s && s->media_url && *s->media_url)
        nd_local_player_play (self->local_player, s->media_url, s->title, s->live, FALSE);
    }
  else
    {
      nd_local_player_stop (self->local_player);
    }
}

static void
on_receiver_log (NdCastReceiver *receiver,
                 const gchar    *protocol,
                 const gchar    *message,
                 NdReceiverPage *self)
{
  if (!self->log_lines || !self->log_label || !message || !*message)
    return;
  g_autoptr(GDateTime) now = g_date_time_new_now_local ();
  g_autofree gchar *ts = now ? g_date_time_format (now, "%H:%M:%S") : g_strdup ("--:--:--");
  g_autofree gchar *proto_up = g_ascii_strup (protocol ? protocol : "SYS", -1);
  gchar *line = g_strdup_printf ("%s [%s] %s", ts, proto_up, message);
  g_ptr_array_add (self->log_lines, line);
  while (self->log_lines->len > 12)
    g_ptr_array_remove_index (self->log_lines, 0);

  g_autoptr(GString) buf = g_string_new ("");
  for (guint i = 0; i < self->log_lines->len; i++)
    {
      if (i > 0)
        g_string_append_c (buf, '\n');
      g_string_append (buf, g_ptr_array_index (self->log_lines, i));
    }
  gtk_label_set_text (self->log_label, buf->str);
}

static void
stream_stop_btn_clicked (GtkButton *btn, NdReceiverPage *self)
{
  const gchar *sid = g_object_get_data (G_OBJECT (btn), "stream-id");
  if (sid && *sid)
    nd_cast_receiver_stop_stream (self->receiver, sid);
}

static void
stream_row_selected (GtkListBox *box, GtkListBoxRow *row, NdReceiverPage *self)
{
  if (!row)
    return;
  const gchar *sid = g_object_get_data (G_OBJECT (row), "stream-id");
  if (sid)
    {
      g_free (self->selected_stream_id);
      self->selected_stream_id = g_strdup (sid);
    }
}

static void
rebuild_streams_ui (NdReceiverPage *self)
{
  clear_listbox (self->streams_list);
  if (self->streams->len == 0)
    {
      GtkWidget *row = adw_action_row_new ();
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), _("Waiting for incoming casts…"));
      adw_action_row_set_subtitle (ADW_ACTION_ROW (row), _("AirPlay, Google Cast, DLNA, DIAL, Miracast or Web QR"));
      gtk_list_box_append (self->streams_list, row);
      update_status_pill (self);
      return;
    }

  for (guint i = 0; i < self->streams->len; i++)
    {
      IncomingStreamItem *s = g_ptr_array_index (self->streams, i);
      g_autofree gchar *proto = g_ascii_strup (s->protocol ? s->protocol : "cast", -1);
      g_autofree gchar *title = g_strdup_printf ("[%s] %s", proto,
                                                 (s->title && *s->title) ? s->title : _("Live stream"));
      g_autofree gchar *sub = g_strdup_printf (_("From %s · %s"),
                                               (s->sender && *s->sender) ? s->sender : _("local network"),
                                               s->live ? _("Live") : _("Media"));
      GtkWidget *row = adw_action_row_new ();
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), title);
      adw_action_row_set_subtitle (ADW_ACTION_ROW (row), sub);
      g_object_set_data_full (G_OBJECT (row), "stream-id", g_strdup (s->id), g_free);

      GtkWidget *preview_btn = gtk_button_new_from_icon_name ("video-display-symbolic");
      gtk_widget_set_valign (preview_btn, GTK_ALIGN_CENTER);
      gtk_widget_add_css_class (preview_btn, "flat");
      gtk_widget_set_tooltip_text (preview_btn, _("Display / preview on this Fedora PC"));
      g_object_set_data_full (G_OBJECT (preview_btn), "stream-id", g_strdup (s->id), g_free);
      g_signal_connect (preview_btn, "clicked", G_CALLBACK (stream_preview_btn_clicked), self);
      adw_action_row_add_suffix (ADW_ACTION_ROW (row), preview_btn);

      GtkWidget *stop_btn = gtk_button_new_from_icon_name ("media-playback-stop-symbolic");
      gtk_widget_set_valign (stop_btn, GTK_ALIGN_CENTER);
      gtk_widget_add_css_class (stop_btn, "flat");
      gtk_widget_set_tooltip_text (stop_btn, _("Stop this incoming stream"));
      g_object_set_data_full (G_OBJECT (stop_btn), "stream-id", g_strdup (s->id), g_free);
      g_signal_connect (stop_btn, "clicked", G_CALLBACK (stream_stop_btn_clicked), self);
      adw_action_row_add_suffix (ADW_ACTION_ROW (row), stop_btn);

      gtk_list_box_append (self->streams_list, row);
      if (g_strcmp0 (s->id, self->selected_stream_id) == 0)
        gtk_list_box_select_row (self->streams_list, GTK_LIST_BOX_ROW (row));
    }
  update_status_pill (self);
}

static void
relay_row_stop_clicked (GtkButton *btn, NdReceiverPage *self)
{
  const gchar *rid = g_object_get_data (G_OBJECT (btn), "relay-id");
  ActiveRelayItem *r = find_relay (self, rid);
  if (!r)
    return;
  if (r->is_native)
    {
      g_autofree gchar *id_copy = g_strdup (r->relay_id);
      g_ptr_array_remove (self->relays, r);
      g_signal_emit (self, signals[SIG_RELAY_NATIVE_STOP], 0, id_copy);
      rebuild_relays_ui (self);
    }
  else
    {
      nd_cast_receiver_stop_relay (self->receiver, r->relay_id);
    }
}

static void
rebuild_relays_ui (NdReceiverPage *self)
{
  clear_listbox (self->relays_list);
  if (self->relays->len == 0)
    {
      gtk_widget_set_visible (GTK_WIDGET (self->relays_list), FALSE);
      gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_all_btn), FALSE);
      gtk_label_set_text (self->relay_status_label,
                          _("Click or check devices below to relay incoming streams."));
      update_status_pill (self);
      return;
    }
  gtk_widget_set_visible (GTK_WIDGET (self->relays_list), TRUE);
  gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_all_btn), TRUE);
  g_autofree gchar *summary = g_strdup_printf (_("%u active relay(s)"), self->relays->len);
  gtk_label_set_text (self->relay_status_label, summary);

  for (guint i = 0; i < self->relays->len; i++)
    {
      ActiveRelayItem *r = g_ptr_array_index (self->relays, i);
      g_autofree gchar *title = g_strdup_printf ("%s → %s",
                                                 r->stream_title ? r->stream_title : _("Stream"),
                                                 r->target_label ? r->target_label : _("Target"));
      const gchar *st = _("Connecting…");
      if (g_strcmp0 (r->state, "relaying") == 0)
        st = _("Relaying active");
      else if (g_strcmp0 (r->state, "error") == 0)
        st = (r->detail && *r->detail) ? r->detail : _("Relay error");

      GtkWidget *row = adw_action_row_new ();
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), title);
      adw_action_row_set_subtitle (ADW_ACTION_ROW (row), st);

      GtkWidget *stop_btn = gtk_button_new_from_icon_name ("process-stop-symbolic");
      gtk_widget_set_valign (stop_btn, GTK_ALIGN_CENTER);
      gtk_widget_add_css_class (stop_btn, "flat");
      gtk_widget_set_tooltip_text (stop_btn, _("Stop this relay"));
      g_object_set_data_full (G_OBJECT (stop_btn), "relay-id", g_strdup (r->relay_id), g_free);
      g_signal_connect (stop_btn, "clicked", G_CALLBACK (relay_row_stop_clicked), self);
      adw_action_row_add_suffix (ADW_ACTION_ROW (row), stop_btn);
      gtk_list_box_append (self->relays_list, row);
    }
  update_status_pill (self);
}

gboolean
nd_receiver_page_relay_to_route (NdReceiverPage *self,
                                 const gchar    *stream_id,
                                 const NdRoute  *route,
                                 const gchar    *mode)
{
  g_return_val_if_fail (ND_IS_RECEIVER_PAGE (self), FALSE);
  g_return_val_if_fail (route != NULL, FALSE);

  IncomingStreamItem *stream = find_stream (self, stream_id);
  if (!stream)
    {
      gtk_label_set_text (self->relay_status_label,
                          _("No incoming stream yet — cast from a phone or scan the QR code first."));
      return FALSE;
    }

  self->relay_counter++;
  const gchar *av = mode ? mode : selected_av_mode (self);
  g_autofree gchar *rid = g_strdup_printf ("r%" G_GUINT64_FORMAT "-%s", self->relay_counter, stream->id);
  if (!nd_cast_receiver_start_relay (self->receiver, rid, route, stream->id, av,
                                     self->economy, self->software))
    return FALSE;

  ActiveRelayItem *item = g_new0 (ActiveRelayItem, 1);
  item->relay_id = g_strdup (rid);
  item->stream_id = g_strdup (stream->id);
  item->stream_title = g_strdup (stream->title);
  item->target_label = g_strdup_printf ("%s [%s]",
                                        route->name ? route->name : route->device,
                                        g_strcmp0 (av, "video") == 0 ? _("Video") :
                                        (g_strcmp0 (av, "audio") == 0 ? _("Audio") : _("A/V")));
  item->state = g_strdup ("connecting");
  item->is_native = FALSE;
  g_ptr_array_add (self->relays, item);
  rebuild_relays_ui (self);
  return TRUE;
}

gboolean
nd_receiver_page_relay_to_sink (NdReceiverPage *self,
                                const gchar    *stream_id,
                                NdSink         *sink,
                                const gchar    *label,
                                const gchar    *mode)
{
  g_return_val_if_fail (ND_IS_RECEIVER_PAGE (self), FALSE);
  g_return_val_if_fail (ND_IS_SINK (sink), FALSE);

  IncomingStreamItem *stream = find_stream (self, stream_id);
  if (!stream)
    {
      gtk_label_set_text (self->relay_status_label,
                          _("No incoming stream yet — cast from a phone or scan the QR code first."));
      return FALSE;
    }

  self->relay_counter++;
  const gchar *av = mode ? mode : selected_av_mode (self);
  gboolean with_audio = g_strcmp0 (av, "video") != 0;
  gboolean with_video = g_strcmp0 (av, "audio") != 0;
  g_autofree gchar *rid = g_strdup_printf ("rn%" G_GUINT64_FORMAT "-%s", self->relay_counter, stream->id);

  ActiveRelayItem *item = g_new0 (ActiveRelayItem, 1);
  item->relay_id = g_strdup (rid);
  item->stream_id = g_strdup (stream->id);
  item->stream_title = g_strdup (stream->title);
  item->target_label = g_strdup_printf ("%s [%s]",
                                        label ? label : _("Display"),
                                        !with_video ? _("Audio") : with_audio ? _("A/V") : _("Video"));
  item->state = g_strdup ("connecting");
  item->is_native = TRUE;
  g_ptr_array_add (self->relays, item);
  rebuild_relays_ui (self);

  g_signal_emit (self, signals[SIG_RELAY_NATIVE_START], 0,
                 rid, sink, stream->media_url, stream->live, with_audio, with_video);
  return TRUE;
}

static void
stop_all_relays (NdReceiverPage *self)
{
  nd_cast_receiver_stop_relay (self->receiver, NULL);
  g_signal_emit (self, signals[SIG_RELAY_NATIVE_STOP], 0, "");
  g_ptr_array_set_size (self->relays, 0);
  rebuild_relays_ui (self);
}

static void
on_receiver_ready (NdCastReceiver *receiver,
                   const gchar    *ip,
                   guint           port,
                   guint           cast_port,
                   guint           miracast_port,
                   const gchar    *web_url,
                   NdReceiverPage *self)
{
  const gchar *name = nd_cast_receiver_get_name (receiver);
  const gchar *resolved_iface = nd_cast_receiver_get_interface (receiver);
  guint mice_port = nd_cast_receiver_get_mice_port (receiver);
  const gchar *pub_iface = (resolved_iface && *resolved_iface) ? resolved_iface : self->iface;

  nd_avahi_publisher_publish (self->avahi_pub,
                              name ? name : "Gnomecast",
                              pub_iface,
                              nd_cast_receiver_get_air_device (receiver),
                              nd_cast_receiver_get_air_pi (receiver),
                              nd_cast_receiver_get_air_key (receiver),
                              port,
                              cast_port,
                              miracast_port,
                              mice_port,
                              gtk_check_button_get_active (self->chk_airplay),
                              gtk_check_button_get_active (self->chk_cast),
                              gtk_check_button_get_active (self->chk_miracast));

  g_autofree gchar *ep = g_strdup_printf ("%s:%u", ip, port);
  gtk_label_set_text (self->endpoint_label, ep);
  nd_qr_widget_set_text (self->qr_widget, web_url && *web_url ? web_url : ep);

  g_autoptr(GString) ports = g_string_new ("TCP: ");
  g_string_append_printf (ports, "%u (AirPlay/DLNA/DIAL/Web)", port);
  if (cast_port > 0)
    g_string_append_printf (ports, " · %u (Cast)", cast_port);
  if (mice_port > 0)
    g_string_append_printf (ports, " · %u (Miracast MICE)", mice_port);
  if (miracast_port > 0)
    g_string_append_printf (ports, " · %u (RTSP)", miracast_port);
  g_string_append (ports, "\nUDP: 5353 (mDNS) · 1900 (SSDP)");
  if (pub_iface && *pub_iface)
    g_string_append_printf (ports, " · %s", pub_iface);
  gtk_label_set_text (self->ports_label, ports->str);

  gtk_widget_set_visible (self->connection_box, TRUE);
  gtk_widget_set_visible (self->active_box, TRUE);
  gtk_widget_set_visible (self->hub_card, TRUE);
  gtk_button_set_label (self->toggle_button, _("Stop"));
  gtk_widget_remove_css_class (GTK_WIDGET (self->toggle_button), "suggested-action");
  gtk_widget_add_css_class (GTK_WIDGET (self->toggle_button), "destructive-action");

  if (self->streams->len == 0)
    nd_local_player_stop (self->local_player);
  rebuild_streams_ui (self);
  rebuild_relays_ui (self);
  g_signal_emit (self, signals[SIG_RUNNING_CHANGED], 0, TRUE);
}

static void
on_stream_received (NdCastReceiver *receiver,
                    const gchar    *stream_id,
                    const gchar    *protocol,
                    const gchar    *kind,
                    const gchar    *title,
                    const gchar    *sender,
                    const gchar    *media_url,
                    const gchar    *content_type,
                    gboolean        live,
                    NdReceiverPage *self)
{
  IncomingStreamItem *s = g_new0 (IncomingStreamItem, 1);
  s->id = g_strdup (stream_id);
  s->protocol = g_strdup (protocol);
  s->title = g_strdup (title);
  s->sender = g_strdup (sender);
  s->media_url = g_strdup (media_url);
  s->live = live;
  g_ptr_array_add (self->streams, s);

  g_free (self->selected_stream_id);
  self->selected_stream_id = g_strdup (s->id);
  rebuild_streams_ui (self);

  /* Display / live preview directly on Fedora 44 (even while relaying externally!) */
  if (gtk_switch_get_active (self->local_preview_switch) && s->media_url && *s->media_url)
    nd_local_player_play (self->local_player, s->media_url, s->title, s->live, FALSE);

  if (gtk_switch_get_active (self->auto_relay_switch))
    g_signal_emit (self, signals[SIG_AUTO_RELAY_REQUESTED], 0, s->id);
}

static gboolean
hide_air_pin (NdReceiverPage *self)
{
  self->pin_timeout = 0;
  gtk_label_set_text (self->air_pin, "");
  gtk_widget_set_visible (GTK_WIDGET (self->air_pin), FALSE);
  return G_SOURCE_REMOVE;
}

static void
on_air_pin (NdCastReceiver *receiver, const gchar *pin, NdReceiverPage *self)
{
  g_clear_handle_id (&self->pin_timeout, g_source_remove);
  g_autofree gchar *text = g_strdup_printf (_("AirPlay PIN (2 min) · %s"), pin);
  gtk_label_set_text (self->air_pin, text);
  gtk_widget_set_visible (GTK_WIDGET (self->air_pin), TRUE);
  self->pin_timeout = g_timeout_add_seconds (120, G_SOURCE_FUNC (hide_air_pin), self);
}

static void
on_control (NdCastReceiver *receiver, const gchar *id, const gchar *action,
            double value, NdReceiverPage *self)
{
  IncomingStreamItem *stream = find_stream (self, id);
  if (stream && g_strcmp0 (stream->id, id) == 0)
    nd_local_player_control (self->local_player, stream->media_url, action, value);
}

static void
on_stream_stopped (NdCastReceiver *receiver,
                   const gchar    *stream_id,
                   const gchar    *reason,
                   NdReceiverPage *self)
{
  for (guint i = 0; i < self->streams->len; i++)
    {
      IncomingStreamItem *s = g_ptr_array_index (self->streams, i);
      if (g_strcmp0 (s->id, stream_id) == 0)
        {
          g_ptr_array_remove_index (self->streams, i);
          break;
        }
    }
  for (gint i = (gint) self->relays->len - 1; i >= 0; i--)
    {
      ActiveRelayItem *r = g_ptr_array_index (self->relays, i);
      if (g_strcmp0 (r->stream_id, stream_id) == 0)
        {
          if (r->is_native)
            g_signal_emit (self, signals[SIG_RELAY_NATIVE_STOP], 0, r->relay_id);
          g_ptr_array_remove_index (self->relays, i);
        }
    }
  if (g_strcmp0 (self->selected_stream_id, stream_id) == 0)
    {
      g_clear_pointer (&self->selected_stream_id, g_free);
      if (self->streams->len > 0)
        {
          IncomingStreamItem *last = g_ptr_array_index (self->streams, self->streams->len - 1);
          self->selected_stream_id = g_strdup (last->id);
        }
    }
  if (self->streams->len == 0)
    nd_local_player_stop (self->local_player);
  rebuild_streams_ui (self);
  rebuild_relays_ui (self);
}

static void
on_relay_state (NdCastReceiver *receiver,
                const gchar    *relay_id,
                const gchar    *stream_id,
                const gchar    *state,
                const gchar    *target_name,
                const gchar    *protocol,
                const gchar    *detail,
                NdReceiverPage *self)
{
  ActiveRelayItem *r = find_relay (self, relay_id);
  if (g_strcmp0 (state, "idle") == 0)
    {
      if (r)
        g_ptr_array_remove (self->relays, r);
      rebuild_relays_ui (self);
      return;
    }
  if (!r)
    {
      r = g_new0 (ActiveRelayItem, 1);
      r->relay_id = g_strdup (relay_id);
      r->stream_id = g_strdup (stream_id);
      r->target_label = g_strdup (target_name);
      g_ptr_array_add (self->relays, r);
    }
  g_free (r->state);
  r->state = g_strdup (state);
  g_free (r->detail);
  r->detail = g_strdup (detail);
  rebuild_relays_ui (self);
}

static void
on_receiver_error (NdCastReceiver *receiver,
                   const gchar    *code,
                   const gchar    *detail,
                   NdReceiverPage *self)
{
  g_autofree gchar *msg = g_strdup_printf (_("Receiver error (%s): %s"),
                                           code, (detail && *detail) ? detail : "");
  gtk_label_set_text (self->relay_status_label, msg);
}

static void
on_receiver_stopped (NdCastReceiver *receiver,
                     const gchar    *reason,
                     NdReceiverPage *self)
{
  g_clear_handle_id (&self->pin_timeout, g_source_remove);
  hide_air_pin (self);
  nd_avahi_publisher_unpublish (self->avahi_pub);
  nd_local_player_stop (self->local_player);
  g_signal_emit (self, signals[SIG_RELAY_NATIVE_STOP], 0, "");
  g_ptr_array_set_size (self->streams, 0);
  g_ptr_array_set_size (self->relays, 0);
  if (self->log_lines)
    g_ptr_array_set_size (self->log_lines, 0);
  if (self->log_label)
    gtk_label_set_text (self->log_label, _("No activity yet."));
  g_clear_pointer (&self->selected_stream_id, g_free);

  gtk_widget_set_visible (self->connection_box, FALSE);
  gtk_widget_set_visible (self->active_box, FALSE);
  gtk_widget_set_visible (self->hub_card, FALSE);
  gtk_label_set_text (self->status_pill, _("Stopped"));
  gtk_button_set_label (self->toggle_button, _("Start Receiver"));
  gtk_widget_remove_css_class (GTK_WIDGET (self->toggle_button), "destructive-action");
  gtk_widget_add_css_class (GTK_WIDGET (self->toggle_button), "suggested-action");

  g_signal_emit (self, signals[SIG_RUNNING_CHANGED], 0, FALSE);
}

static void
toggle_clicked (GtkButton *button, NdReceiverPage *self)
{
  if (nd_cast_receiver_is_running (self->receiver))
    {
      nd_cast_receiver_stop (self->receiver);
      return;
    }

  const gchar *name = gtk_editable_get_text (GTK_EDITABLE (self->name_entry));
  guint port = (guint) gtk_spin_button_get_value_as_int (self->port_spin);
  NdReceiverConfig cfg = {
    .interface = self->iface,
    .name = (name && *name) ? name : "Gnomecast",
    .port = port,
    .cast_port = 8009,
    .miracast_port = 7236,
    .mice_port = 7250,
    .enable_airplay = gtk_check_button_get_active (self->chk_airplay),
    .enable_cast = gtk_check_button_get_active (self->chk_cast),
    .enable_dlna = gtk_check_button_get_active (self->chk_dlna),
    .enable_miracast = gtk_check_button_get_active (self->chk_miracast),
#ifdef HAVE_AVAHI
    .disable_mdns = TRUE, /* Avahi handles mDNS natively, avoiding duplicates */
#else
    .disable_mdns = FALSE,
#endif
  };
  gtk_label_set_text (self->status_pill, _("Starting…"));
  nd_cast_receiver_start (self->receiver, &cfg);
}

static void
copy_clicked (GtkButton *button, NdReceiverPage *self)
{
  const gchar *url = nd_cast_receiver_get_web_url (self->receiver);
  if (!url || !*url)
    url = gtk_label_get_text (self->endpoint_label);
  GdkClipboard *cb = gtk_widget_get_clipboard (GTK_WIDGET (self));
  if (cb && url && *url)
    gdk_clipboard_set_text (cb, url);
}

static void
relay_stop_all_clicked (GtkButton *button, NdReceiverPage *self)
{
  stop_all_relays (self);
}

void
nd_receiver_page_set_interface (NdReceiverPage *self, const gchar *iface)
{
  g_return_if_fail (ND_IS_RECEIVER_PAGE (self));
  g_free (self->iface);
  self->iface = g_strdup (iface);
}

void
nd_receiver_page_set_options (NdReceiverPage *self, gboolean economy, gboolean software)
{
  g_return_if_fail (ND_IS_RECEIVER_PAGE (self));
  self->economy = economy;
  self->software = software;
}

void
nd_receiver_page_set_native_state (NdReceiverPage *self,
                                   const gchar    *relay_id,
                                   const gchar    *state,
                                   const gchar    *detail)
{
  g_return_if_fail (ND_IS_RECEIVER_PAGE (self));
  ActiveRelayItem *r = find_relay (self, relay_id);
  if (!r)
    return;
  if (g_strcmp0 (state, "idle") == 0)
    {
      g_ptr_array_remove (self->relays, r);
      rebuild_relays_ui (self);
      return;
    }
  g_free (r->state);
  r->state = g_strdup (state);
  g_free (r->detail);
  r->detail = g_strdup (detail);
  rebuild_relays_ui (self);
}

gboolean
nd_receiver_page_is_running (NdReceiverPage *self)
{
  g_return_val_if_fail (ND_IS_RECEIVER_PAGE (self), FALSE);
  return nd_cast_receiver_is_running (self->receiver);
}

gboolean
nd_receiver_page_has_streams (NdReceiverPage *self)
{
  g_return_val_if_fail (ND_IS_RECEIVER_PAGE (self), FALSE);
  return self->streams && self->streams->len > 0;
}

const gchar *
nd_receiver_page_get_receiver_name (NdReceiverPage *self)
{
  g_return_val_if_fail (ND_IS_RECEIVER_PAGE (self), NULL);
  const gchar *active = nd_cast_receiver_get_name (self->receiver);
  if (active && *active)
    return active;
  return gtk_editable_get_text (GTK_EDITABLE (self->name_entry));
}

void
nd_receiver_page_stop (NdReceiverPage *self)
{
  g_return_if_fail (ND_IS_RECEIVER_PAGE (self));
  nd_avahi_publisher_unpublish (self->avahi_pub);
  nd_cast_receiver_stop (self->receiver);
}

static void
nd_receiver_page_finalize (GObject *object)
{
  NdReceiverPage *self = ND_RECEIVER_PAGE (object);
  g_clear_handle_id (&self->pin_timeout, g_source_remove);
  if (self->avahi_pub)
    nd_avahi_publisher_unpublish (self->avahi_pub);
  if (self->receiver)
    nd_cast_receiver_stop (self->receiver);
  g_clear_object (&self->avahi_pub);
  g_clear_object (&self->receiver);
  g_clear_pointer (&self->streams, g_ptr_array_unref);
  g_clear_pointer (&self->relays, g_ptr_array_unref);
  g_clear_pointer (&self->log_lines, g_ptr_array_unref);
  g_free (self->selected_stream_id);
  g_free (self->iface);
  G_OBJECT_CLASS (nd_receiver_page_parent_class)->finalize (object);
}

static void
nd_receiver_page_class_init (NdReceiverPageClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_receiver_page_finalize;

  signals[SIG_AUTO_RELAY_REQUESTED] = g_signal_new ("auto-relay-requested", ND_TYPE_RECEIVER_PAGE,
                                                    G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                                    G_TYPE_NONE, 1, G_TYPE_STRING);
  signals[SIG_RELAY_NATIVE_START] = g_signal_new ("relay-native-start", ND_TYPE_RECEIVER_PAGE,
                                                  G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                                  G_TYPE_NONE, 6,
                                                  G_TYPE_STRING, ND_TYPE_SINK, G_TYPE_STRING,
                                                  G_TYPE_BOOLEAN, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN);
  signals[SIG_RELAY_NATIVE_STOP] = g_signal_new ("relay-native-stop", ND_TYPE_RECEIVER_PAGE,
                                                 G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                                 G_TYPE_NONE, 1, G_TYPE_STRING);
  signals[SIG_RUNNING_CHANGED] = g_signal_new ("running-changed", ND_TYPE_RECEIVER_PAGE,
                                               G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                               G_TYPE_NONE, 1, G_TYPE_BOOLEAN);
}

static void
nd_receiver_page_init (NdReceiverPage *self)
{
  gtk_orientable_set_orientation (GTK_ORIENTABLE (self), GTK_ORIENTATION_VERTICAL);
  gtk_box_set_spacing (GTK_BOX (self), 10);
  gtk_widget_add_css_class (GTK_WIDGET (self), "card");

  self->streams = g_ptr_array_new_with_free_func ((GDestroyNotify) incoming_stream_item_free);
  self->relays = g_ptr_array_new_with_free_func ((GDestroyNotify) active_relay_item_free);
  self->log_lines = g_ptr_array_new_with_free_func (g_free);

  self->receiver = nd_cast_receiver_new (NULL);
  g_signal_connect_object (self->receiver, "stream-control", G_CALLBACK (on_control), self, 0);
  g_signal_connect_object (self->receiver, "airplay-pin", G_CALLBACK (on_air_pin), self, 0);
  g_signal_connect_object (self->receiver, "ready", G_CALLBACK (on_receiver_ready), self, 0);
  g_signal_connect_object (self->receiver, "stream-received", G_CALLBACK (on_stream_received), self, 0);
  g_signal_connect_object (self->receiver, "stream-stopped", G_CALLBACK (on_stream_stopped), self, 0);
  g_signal_connect_object (self->receiver, "relay-state", G_CALLBACK (on_relay_state), self, 0);
  g_signal_connect_object (self->receiver, "log", G_CALLBACK (on_receiver_log), self, 0);
  g_signal_connect_object (self->receiver, "error", G_CALLBACK (on_receiver_error), self, 0);
  g_signal_connect_object (self->receiver, "stopped", G_CALLBACK (on_receiver_stopped), self, 0);

  GtkWidget *inner = gtk_box_new (GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_top (inner, 14);
  gtk_widget_set_margin_bottom (inner, 14);
  gtk_widget_set_margin_start (inner, 14);
  gtk_widget_set_margin_end (inner, 14);
  gtk_box_append (GTK_BOX (self), inner);

  /* Compact header row */
  GtkWidget *hdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *title = gtk_label_new (_("Universal Cast Receiver"));
  gtk_label_set_xalign (GTK_LABEL (title), 0);
  gtk_widget_set_hexpand (title, TRUE);
  gtk_widget_add_css_class (title, "heading");

  self->status_pill = GTK_LABEL (gtk_label_new (_("Stopped")));
  gtk_widget_add_css_class (GTK_WIDGET (self->status_pill), "caption-heading");
  gtk_widget_set_valign (GTK_WIDGET (self->status_pill), GTK_ALIGN_CENTER);

  self->toggle_button = GTK_BUTTON (gtk_button_new_with_label (_("Start Receiver")));
  gtk_widget_add_css_class (GTK_WIDGET (self->toggle_button), "suggested-action");
  gtk_widget_set_valign (GTK_WIDGET (self->toggle_button), GTK_ALIGN_CENTER);
  g_signal_connect (self->toggle_button, "clicked", G_CALLBACK (toggle_clicked), self);

  gtk_box_append (GTK_BOX (hdr), title);
  gtk_box_append (GTK_BOX (hdr), GTK_WIDGET (self->status_pill));
  gtk_box_append (GTK_BOX (hdr), GTK_WIDGET (self->toggle_button));
  gtk_box_append (GTK_BOX (inner), hdr);

  /* QR Code + IP:Port + Protocol Ports */
  self->connection_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_visible (self->connection_box, FALSE);

  self->qr_widget = ND_QR_WIDGET (nd_qr_widget_new ());
  gtk_drawing_area_set_content_width (GTK_DRAWING_AREA (self->qr_widget), 176);
  gtk_drawing_area_set_content_height (GTK_DRAWING_AREA (self->qr_widget), 176);
  gtk_widget_set_halign (GTK_WIDGET (self->qr_widget), GTK_ALIGN_CENTER);
  self->air_pin = GTK_LABEL (gtk_label_new (""));
  gtk_widget_add_css_class (GTK_WIDGET (self->air_pin), "title-2");
  gtk_widget_set_visible (GTK_WIDGET (self->air_pin), FALSE);
  gtk_box_append (GTK_BOX (self->connection_box), GTK_WIDGET (self->air_pin));
  gtk_box_append (GTK_BOX (self->connection_box), GTK_WIDGET (self->qr_widget));

  GtkWidget *ep_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_halign (ep_row, GTK_ALIGN_CENTER);
  self->endpoint_label = GTK_LABEL (gtk_label_new (""));
  gtk_label_set_selectable (self->endpoint_label, TRUE);
  gtk_widget_add_css_class (GTK_WIDGET (self->endpoint_label), "title-3");
  gtk_widget_add_css_class (GTK_WIDGET (self->endpoint_label), "monospace");

  self->copy_button = GTK_BUTTON (gtk_button_new_from_icon_name ("edit-copy-symbolic"));
  gtk_widget_set_tooltip_text (GTK_WIDGET (self->copy_button), _("Copy receiver URL"));
  gtk_widget_add_css_class (GTK_WIDGET (self->copy_button), "flat");
  g_signal_connect (self->copy_button, "clicked", G_CALLBACK (copy_clicked), self);

  gtk_box_append (GTK_BOX (ep_row), GTK_WIDGET (self->endpoint_label));
  gtk_box_append (GTK_BOX (ep_row), GTK_WIDGET (self->copy_button));
  gtk_box_append (GTK_BOX (self->connection_box), ep_row);

  self->ports_label = GTK_LABEL (gtk_label_new (""));
  gtk_label_set_wrap (self->ports_label, TRUE);
  gtk_label_set_justify (self->ports_label, GTK_JUSTIFY_CENTER);
  gtk_label_set_selectable (self->ports_label, TRUE);
  gtk_widget_add_css_class (GTK_WIDGET (self->ports_label), "caption");
  gtk_widget_add_css_class (GTK_WIDGET (self->ports_label), "dim-label");
  gtk_box_append (GTK_BOX (self->connection_box), GTK_WIDGET (self->ports_label));
  gtk_box_append (GTK_BOX (inner), self->connection_box);

  /* Active incoming streams (Zone 1: Receptions) */
  self->active_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_visible (self->active_box, FALSE);

  self->streams_list = GTK_LIST_BOX (gtk_list_box_new ());
  gtk_list_box_set_selection_mode (self->streams_list, GTK_SELECTION_SINGLE);
  gtk_widget_add_css_class (GTK_WIDGET (self->streams_list), "boxed-list");
  g_signal_connect (self->streams_list, "row-selected", G_CALLBACK (stream_row_selected), self);
  gtk_box_append (GTK_BOX (self->active_box), GTK_WIDGET (self->streams_list));
  gtk_box_append (GTK_BOX (inner), self->active_box);

  /* Collapsible Receiver Settings */
  GtkWidget *expander = gtk_expander_new (_("Receiver Settings"));
  GtkWidget *cfg_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_top (cfg_box, 8);

  GtkWidget *name_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *name_lbl = gtk_label_new (_("Name"));
  self->name_entry = GTK_ENTRY (gtk_entry_new ());
  gtk_editable_set_text (GTK_EDITABLE (self->name_entry), "Gnomecast");
  gtk_widget_set_hexpand (GTK_WIDGET (self->name_entry), TRUE);
  GtkWidget *port_lbl = gtk_label_new (_("Port"));
  self->port_spin = GTK_SPIN_BUTTON (gtk_spin_button_new_with_range (0, 65535, 1));
  gtk_spin_button_set_value (self->port_spin, 7000);
  gtk_widget_set_tooltip_text (GTK_WIDGET (self->port_spin), _("Main receiver port (0 = automatic)"));
  gtk_box_append (GTK_BOX (name_row), name_lbl);
  gtk_box_append (GTK_BOX (name_row), GTK_WIDGET (self->name_entry));
  gtk_box_append (GTK_BOX (name_row), port_lbl);
  gtk_box_append (GTK_BOX (name_row), GTK_WIDGET (self->port_spin));
  gtk_box_append (GTK_BOX (cfg_box), name_row);

  GtkWidget *proto_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  self->chk_airplay = GTK_CHECK_BUTTON (gtk_check_button_new_with_label ("AirPlay"));
  self->chk_cast = GTK_CHECK_BUTTON (gtk_check_button_new_with_label ("Cast"));
  self->chk_dlna = GTK_CHECK_BUTTON (gtk_check_button_new_with_label ("DLNA/DIAL"));
  self->chk_miracast = GTK_CHECK_BUTTON (gtk_check_button_new_with_label ("Miracast"));
  gtk_check_button_set_active (self->chk_airplay, TRUE);
  gtk_check_button_set_active (self->chk_cast, TRUE);
  gtk_check_button_set_active (self->chk_dlna, TRUE);
  gtk_check_button_set_active (self->chk_miracast, TRUE);
  gtk_box_append (GTK_BOX (proto_row), GTK_WIDGET (self->chk_airplay));
  gtk_box_append (GTK_BOX (proto_row), GTK_WIDGET (self->chk_cast));
  gtk_box_append (GTK_BOX (proto_row), GTK_WIDGET (self->chk_dlna));
  gtk_box_append (GTK_BOX (proto_row), GTK_WIDGET (self->chk_miracast));
  gtk_box_append (GTK_BOX (cfg_box), proto_row);

  gtk_expander_set_child (GTK_EXPANDER (expander), cfg_box);
  gtk_box_append (GTK_BOX (inner), expander);

  /* Collapsible Live Receiver Diagnostics */
  GtkWidget *log_exp = gtk_expander_new (_("Receiver Activity & Diagnostics"));
  self->log_label = GTK_LABEL (gtk_label_new (_("No activity yet.")));
  gtk_label_set_xalign (self->log_label, 0);
  gtk_label_set_wrap (self->log_label, TRUE);
  gtk_label_set_selectable (self->log_label, TRUE);
  gtk_widget_set_margin_top (GTK_WIDGET (self->log_label), 6);
  gtk_widget_add_css_class (GTK_WIDGET (self->log_label), "caption");
  gtk_widget_add_css_class (GTK_WIDGET (self->log_label), "monospace");
  gtk_widget_add_css_class (GTK_WIDGET (self->log_label), "dim-label");
  gtk_expander_set_child (GTK_EXPANDER (log_exp), GTK_WIDGET (self->log_label));
  gtk_box_append (GTK_BOX (inner), log_exp);

  /* Zone 2 (Middle): Live Preview (Fedora 44) & Redirections Hub Card */
  self->hub_card = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_add_css_class (self->hub_card, "card");
  gtk_widget_set_visible (self->hub_card, FALSE);

  GtkWidget *hub_inner = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_set_margin_top (hub_inner, 14);
  gtk_widget_set_margin_bottom (hub_inner, 14);
  gtk_widget_set_margin_start (hub_inner, 14);
  gtk_widget_set_margin_end (hub_inner, 14);
  gtk_box_append (GTK_BOX (self->hub_card), hub_inner);

  GtkWidget *hub_title = gtk_label_new (_("Stream Preview & Redirections"));
  gtk_label_set_xalign (GTK_LABEL (hub_title), 0);
  gtk_widget_add_css_class (hub_title, "heading");
  gtk_box_append (GTK_BOX (hub_inner), hub_title);

  /* Fedora 44 Local Display & Live Preview (active even during external relay) */
  self->local_player = ND_LOCAL_PLAYER (nd_local_player_new ());
  gtk_box_append (GTK_BOX (hub_inner), GTK_WIDGET (self->local_player));

  /* Local Fedora display & live preview toggle */
  GtkWidget *prev_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *prev_lbl = gtk_label_new (_("Display / live preview on this Fedora PC (even while relaying)"));
  gtk_label_set_xalign (GTK_LABEL (prev_lbl), 0);
  gtk_label_set_wrap (GTK_LABEL (prev_lbl), TRUE);
  gtk_widget_set_hexpand (prev_lbl, TRUE);
  self->local_preview_switch = GTK_SWITCH (gtk_switch_new ());
  gtk_switch_set_active (self->local_preview_switch, TRUE);
  g_signal_connect (self->local_preview_switch, "notify::active",
                    G_CALLBACK (local_preview_switch_changed), self);
  gtk_box_append (GTK_BOX (prev_row), prev_lbl);
  gtk_box_append (GTK_BOX (prev_row), GTK_WIDGET (self->local_preview_switch));
  gtk_box_append (GTK_BOX (hub_inner), prev_row);

  /* Modular A/V routing mode selector for targets */
  GtkWidget *av_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *av_lbl = gtk_label_new (_("Send to targets"));
  gtk_label_set_xalign (GTK_LABEL (av_lbl), 0);
  gtk_widget_set_hexpand (av_lbl, TRUE);
  const gchar *const av_choices[] = {
    _("Video + Audio"),
    _("Video only (audio on this PC / Bluetooth)"),
    _("Audio only"),
    NULL
  };
  self->av_mode_dropdown = GTK_DROP_DOWN (gtk_drop_down_new_from_strings (av_choices));
  gtk_box_append (GTK_BOX (av_row), av_lbl);
  gtk_box_append (GTK_BOX (av_row), GTK_WIDGET (self->av_mode_dropdown));
  gtk_box_append (GTK_BOX (hub_inner), av_row);

  /* Auto-relay toggle */
  GtkWidget *auto_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *auto_lbl = gtk_label_new (_("Auto-relay incoming streams to checked devices below"));
  gtk_label_set_xalign (GTK_LABEL (auto_lbl), 0);
  gtk_label_set_wrap (GTK_LABEL (auto_lbl), TRUE);
  gtk_widget_set_hexpand (auto_lbl, TRUE);
  self->auto_relay_switch = GTK_SWITCH (gtk_switch_new ());
  gtk_switch_set_active (self->auto_relay_switch, TRUE);
  gtk_box_append (GTK_BOX (auto_row), auto_lbl);
  gtk_box_append (GTK_BOX (auto_row), GTK_WIDGET (self->auto_relay_switch));
  gtk_box_append (GTK_BOX (hub_inner), auto_row);

  GtkWidget *relay_hdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  self->relay_status_label = GTK_LABEL (gtk_label_new (
    _("Click or check devices below to relay incoming streams.")));
  gtk_label_set_xalign (self->relay_status_label, 0);
  gtk_label_set_wrap (self->relay_status_label, TRUE);
  gtk_widget_set_hexpand (GTK_WIDGET (self->relay_status_label), TRUE);
  gtk_widget_add_css_class (GTK_WIDGET (self->relay_status_label), "dim-label");

  self->relay_stop_all_btn = GTK_BUTTON (gtk_button_new_with_label (_("Stop all relays")));
  gtk_widget_add_css_class (GTK_WIDGET (self->relay_stop_all_btn), "destructive-action");
  gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_all_btn), FALSE);
  g_signal_connect (self->relay_stop_all_btn, "clicked", G_CALLBACK (relay_stop_all_clicked), self);

  gtk_box_append (GTK_BOX (relay_hdr), GTK_WIDGET (self->relay_status_label));
  gtk_box_append (GTK_BOX (relay_hdr), GTK_WIDGET (self->relay_stop_all_btn));
  gtk_box_append (GTK_BOX (hub_inner), relay_hdr);

  self->relays_list = GTK_LIST_BOX (gtk_list_box_new ());
  gtk_list_box_set_selection_mode (self->relays_list, GTK_SELECTION_NONE);
  gtk_widget_add_css_class (GTK_WIDGET (self->relays_list), "boxed-list");
  gtk_widget_set_visible (GTK_WIDGET (self->relays_list), FALSE);
  gtk_box_append (GTK_BOX (hub_inner), GTK_WIDGET (self->relays_list));
}

GtkWidget *
nd_receiver_page_get_hub_widget (NdReceiverPage *self)
{
  g_return_val_if_fail (ND_IS_RECEIVER_PAGE (self), NULL);
  return self->hub_card;
}

GtkWidget *
nd_receiver_page_new (gpointer avahi_client)
{
  NdReceiverPage *self = g_object_new (ND_TYPE_RECEIVER_PAGE, NULL);
#ifdef HAVE_AVAHI
  self->avahi_pub = nd_avahi_publisher_new ((GaClient *) avahi_client);
#else
  self->avahi_pub = nd_avahi_publisher_new (avahi_client);
#endif
  return GTK_WIDGET (self);
}
