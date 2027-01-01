/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <glib/gi18n.h>
#include "gnome-network-displays-config.h"
#include "nd-receiver-page.h"
#include "nd-cast-receiver.h"
#include "nd-avahi-publisher.h"
#include "nd-qr-widget.h"

enum {
  SIG_REFRESH_TARGETS,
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

  GPtrArray        *targets;          /* element-type NdRelayTarget */
  GHashTable       *checked_targets;  /* set of gchar* target->label */
  GPtrArray        *streams;          /* element-type IncomingStreamItem */
  gchar            *selected_stream_id;
  GPtrArray        *relays;           /* element-type ActiveRelayItem */

  /* UI widgets */
  GtkButton        *toggle_button;
  GtkLabel         *status_pill;
  GtkWidget        *connection_card;
  NdQrWidget       *qr_widget;
  GtkLabel         *endpoint_label;
  GtkButton        *copy_button;
  GtkLabel         *ports_label;
  GtkLabel         *web_hint_label;

  /* Settings */
  GtkEntry         *name_entry;
  GtkSpinButton    *port_spin;
  GtkCheckButton   *chk_airplay;
  GtkCheckButton   *chk_cast;
  GtkCheckButton   *chk_dlna;
  GtkCheckButton   *chk_miracast;

  /* Multi-target selection */
  GtkListBox       *targets_list;
  GtkButton        *refresh_targets_btn;
  GtkSwitch        *auto_relay_switch;

  /* Multi-stream & multi-relay cards */
  GtkWidget        *stream_card;
  GtkListBox       *streams_list;
  GtkListBox       *relays_list;
  GtkLabel         *relay_status_label;
  GtkButton        *relay_now_btn;
  GtkButton        *relay_stop_all_btn;
};

G_DEFINE_TYPE (NdReceiverPage, nd_receiver_page, GTK_TYPE_BOX)

NdRelayTarget *
nd_relay_target_new_route (const gchar *label, const NdRoute *route)
{
  NdRelayTarget *t = g_new0 (NdRelayTarget, 1);
  t->label = g_strdup (label);
  t->protocol = g_strdup (route && route->protocol ? route->protocol : "cast");
  t->route = nd_route_copy (route);
  return t;
}

NdRelayTarget *
nd_relay_target_new_sink (const gchar *label, const gchar *protocol, NdSink *sink)
{
  NdRelayTarget *t = g_new0 (NdRelayTarget, 1);
  t->label = g_strdup (label);
  t->protocol = g_strdup (protocol ? protocol : "miracast");
  t->sink = sink ? g_object_ref (sink) : NULL;
  return t;
}

void
nd_relay_target_free (NdRelayTarget *target)
{
  if (!target)
    return;
  g_free (target->label);
  g_free (target->protocol);
  nd_route_free (target->route);
  g_clear_object (&target->sink);
  g_free (target);
}

static IncomingStreamItem *
find_stream (NdReceiverPage *self, const gchar *stream_id)
{
  if (!self->streams || self->streams->len == 0)
    return NULL;
  if (stream_id && *stream_id)
    {
      for (guint i = 0; i < self->streams->len; i++)
        {
          IncomingStreamItem *s = g_ptr_array_index (self->streams, i);
          if (g_strcmp0 (s->id, stream_id) == 0)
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

static guint
count_checked_targets (NdReceiverPage *self)
{
  guint n = 0;
  if (!self->targets)
    return 0;
  for (guint i = 0; i < self->targets->len; i++)
    {
      NdRelayTarget *t = g_ptr_array_index (self->targets, i);
      if (g_hash_table_contains (self->checked_targets, t->label))
        n++;
    }
  return n;
}

static void
update_relay_buttons (NdReceiverPage *self)
{
  guint checked = count_checked_targets (self);
  gboolean has_stream = self->streams && self->streams->len > 0;
  gtk_widget_set_sensitive (GTK_WIDGET (self->relay_now_btn), has_stream && checked > 0);
  if (checked > 1)
    {
      g_autofree gchar *lbl = g_strdup_printf (_("Relay to %u targets"), checked);
      gtk_button_set_label (self->relay_now_btn, lbl);
    }
  else
    {
      gtk_button_set_label (self->relay_now_btn, _("Relay to selected targets"));
    }
  gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_all_btn), self->relays->len > 0);
  update_status_pill (self);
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
      update_relay_buttons (self);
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
  update_relay_buttons (self);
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
      gtk_label_set_text (self->relay_status_label, _("No active relays"));
      update_relay_buttons (self);
      return;
    }
  gtk_widget_set_visible (GTK_WIDGET (self->relays_list), TRUE);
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
  update_relay_buttons (self);
}

static void
launch_relays_for_stream (NdReceiverPage *self, IncomingStreamItem *stream)
{
  if (!stream || !self->targets)
    return;

  for (guint i = 0; i < self->targets->len; i++)
    {
      NdRelayTarget *target = g_ptr_array_index (self->targets, i);
      if (!g_hash_table_contains (self->checked_targets, target->label))
        continue;

      self->relay_counter++;
      g_autofree gchar *rid = g_strdup_printf ("r%" G_GUINT64_FORMAT "-%s", self->relay_counter, stream->id);

      ActiveRelayItem *item = g_new0 (ActiveRelayItem, 1);
      item->relay_id = g_strdup (rid);
      item->stream_id = g_strdup (stream->id);
      item->stream_title = g_strdup (stream->title);
      item->target_label = g_strdup (target->label);
      item->state = g_strdup ("connecting");

      if (target->route)
        {
          item->is_native = FALSE;
          if (nd_cast_receiver_start_relay (self->receiver, rid, target->route,
                                            stream->id, self->economy, self->software))
            g_ptr_array_add (self->relays, item);
          else
            active_relay_item_free (item);
        }
      else if (target->sink)
        {
          item->is_native = TRUE;
          g_ptr_array_add (self->relays, item);
          g_signal_emit (self, signals[SIG_RELAY_NATIVE_START], 0,
                         rid, target->sink, stream->media_url, stream->live);
        }
      else
        {
          active_relay_item_free (item);
        }
    }
  rebuild_relays_ui (self);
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
  /* Publish native mDNS announcements through Fedora's avahi-daemon (IPv4 + IPv6). */
  const gchar *name = nd_cast_receiver_get_name (receiver);
  nd_avahi_publisher_publish (self->avahi_pub,
                              name ? name : "Gnomecast",
                              self->iface,
                              port,
                              cast_port,
                              miracast_port,
                              gtk_check_button_get_active (self->chk_airplay),
                              gtk_check_button_get_active (self->chk_cast),
                              gtk_check_button_get_active (self->chk_miracast));

  g_autofree gchar *ep = g_strdup_printf ("%s:%u", ip, port);
  gtk_label_set_text (self->endpoint_label, ep);
  nd_qr_widget_set_text (self->qr_widget, web_url && *web_url ? web_url : ep);

  g_autoptr(GString) ports = g_string_new ("");
  if (gtk_check_button_get_active (self->chk_airplay))
    g_string_append_printf (ports, "AirPlay :%u  ·  ", port);
  if (gtk_check_button_get_active (self->chk_dlna))
    g_string_append_printf (ports, "DLNA/DIAL :%u  ·  ", port);
  if (cast_port > 0)
    g_string_append_printf (ports, "Google Cast :%u  ·  ", cast_port);
  if (miracast_port > 0)
    g_string_append_printf (ports, "Miracast :%u  ·  ", miracast_port);
  g_string_append_printf (ports, "Web :%u", port);
  gtk_label_set_text (self->ports_label, ports->str);

  g_autofree gchar *hint = g_strdup_printf (_("Scan the QR code or open %s from any phone or computer."),
                                            web_url && *web_url ? web_url : ep);
  gtk_label_set_text (self->web_hint_label, hint);

  gtk_widget_set_visible (self->connection_card, TRUE);
  gtk_widget_set_visible (self->stream_card, TRUE);
  gtk_button_set_label (self->toggle_button, _("Stop Receiver"));
  gtk_widget_remove_css_class (GTK_WIDGET (self->toggle_button), "suggested-action");
  gtk_widget_add_css_class (GTK_WIDGET (self->toggle_button), "destructive-action");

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

  if (gtk_switch_get_active (self->auto_relay_switch) && count_checked_targets (self) > 0)
    launch_relays_for_stream (self, s);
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
  /* Stop any native relays attached to this stream. */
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
  nd_avahi_publisher_unpublish (self->avahi_pub);
  g_signal_emit (self, signals[SIG_RELAY_NATIVE_STOP], 0, "");
  g_ptr_array_set_size (self->streams, 0);
  g_ptr_array_set_size (self->relays, 0);
  g_clear_pointer (&self->selected_stream_id, g_free);

  gtk_widget_set_visible (self->connection_card, FALSE);
  gtk_widget_set_visible (self->stream_card, FALSE);
  gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_all_btn), FALSE);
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
    .enable_airplay = gtk_check_button_get_active (self->chk_airplay),
    .enable_cast = gtk_check_button_get_active (self->chk_cast),
    .enable_dlna = gtk_check_button_get_active (self->chk_dlna),
    .enable_miracast = gtk_check_button_get_active (self->chk_miracast),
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
refresh_targets_clicked (GtkButton *button, NdReceiverPage *self)
{
  g_signal_emit (self, signals[SIG_REFRESH_TARGETS], 0);
}

static void
relay_now_clicked (GtkButton *button, NdReceiverPage *self)
{
  IncomingStreamItem *s = find_stream (self, self->selected_stream_id);
  if (s)
    launch_relays_for_stream (self, s);
}

static void
relay_stop_all_clicked (GtkButton *button, NdReceiverPage *self)
{
  stop_all_relays (self);
}

static void
target_check_toggled (GtkCheckButton *chk, NdReceiverPage *self)
{
  const gchar *label = g_object_get_data (G_OBJECT (chk), "target-label");
  if (!label)
    return;
  if (gtk_check_button_get_active (chk))
    g_hash_table_add (self->checked_targets, g_strdup (label));
  else
    g_hash_table_remove (self->checked_targets, label);
  update_relay_buttons (self);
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
nd_receiver_page_set_targets (NdReceiverPage *self, GPtrArray *targets)
{
  g_return_if_fail (ND_IS_RECEIVER_PAGE (self));

  g_clear_pointer (&self->targets, g_ptr_array_unref);
  self->targets = g_ptr_array_new_with_free_func ((GDestroyNotify) nd_relay_target_free);
  clear_listbox (self->targets_list);

  if (targets && targets->len > 0)
    {
      for (guint i = 0; i < targets->len; i++)
        {
          NdRelayTarget *src = g_ptr_array_index (targets, i);
          NdRelayTarget *copy = src->route
            ? nd_relay_target_new_route (src->label, src->route)
            : nd_relay_target_new_sink (src->label, src->protocol, src->sink);
          g_ptr_array_add (self->targets, copy);

          GtkWidget *row = adw_action_row_new ();
          adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), copy->label);
          GtkWidget *chk = gtk_check_button_new ();
          gtk_widget_set_valign (chk, GTK_ALIGN_CENTER);
          gtk_check_button_set_active (GTK_CHECK_BUTTON (chk),
                                       g_hash_table_contains (self->checked_targets, copy->label));
          g_object_set_data_full (G_OBJECT (chk), "target-label", g_strdup (copy->label), g_free);
          g_signal_connect (chk, "toggled", G_CALLBACK (target_check_toggled), self);
          adw_action_row_add_prefix (ADW_ACTION_ROW (row), chk);
          adw_action_row_set_activatable_widget (ADW_ACTION_ROW (row), chk);
          gtk_list_box_append (self->targets_list, row);
        }
    }
  else
    {
      GtkWidget *row = adw_action_row_new ();
      adw_preferences_row_set_title (ADW_PREFERENCES_ROW (row), _("No target device found — click Refresh"));
      gtk_list_box_append (self->targets_list, row);
    }

  update_relay_buttons (self);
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

void
nd_receiver_page_stop (NdReceiverPage *self)
{
  g_return_if_fail (ND_IS_RECEIVER_PAGE (self));
  nd_avahi_publisher_unpublish (self->avahi_pub);
  nd_cast_receiver_stop (self->receiver);
}

static GtkWidget *
make_card (void)
{
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_add_css_class (box, "card");
  GtkWidget *frame = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_set_margin_top (frame, 14);
  gtk_widget_set_margin_bottom (frame, 14);
  gtk_widget_set_margin_start (frame, 14);
  gtk_widget_set_margin_end (frame, 14);
  gtk_box_append (GTK_BOX (box), frame);
  g_object_set_data (G_OBJECT (box), "inner", frame);
  return box;
}

static void
nd_receiver_page_finalize (GObject *object)
{
  NdReceiverPage *self = ND_RECEIVER_PAGE (object);
  if (self->avahi_pub)
    nd_avahi_publisher_unpublish (self->avahi_pub);
  if (self->receiver)
    nd_cast_receiver_stop (self->receiver);
  g_clear_object (&self->avahi_pub);
  g_clear_object (&self->receiver);
  g_clear_pointer (&self->targets, g_ptr_array_unref);
  g_clear_pointer (&self->checked_targets, g_hash_table_unref);
  g_clear_pointer (&self->streams, g_ptr_array_unref);
  g_clear_pointer (&self->relays, g_ptr_array_unref);
  g_free (self->selected_stream_id);
  g_free (self->iface);
  G_OBJECT_CLASS (nd_receiver_page_parent_class)->finalize (object);
}

static void
nd_receiver_page_class_init (NdReceiverPageClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_receiver_page_finalize;

  signals[SIG_REFRESH_TARGETS] = g_signal_new ("refresh-targets", ND_TYPE_RECEIVER_PAGE,
                                               G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                               G_TYPE_NONE, 0);
  signals[SIG_RELAY_NATIVE_START] = g_signal_new ("relay-native-start", ND_TYPE_RECEIVER_PAGE,
                                                  G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                                  G_TYPE_NONE, 4,
                                                  G_TYPE_STRING, ND_TYPE_SINK, G_TYPE_STRING, G_TYPE_BOOLEAN);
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
  gtk_box_set_spacing (GTK_BOX (self), 14);
  gtk_widget_set_margin_top (GTK_WIDGET (self), 20);
  gtk_widget_set_margin_bottom (GTK_WIDGET (self), 24);
  gtk_widget_set_margin_start (GTK_WIDGET (self), 20);
  gtk_widget_set_margin_end (GTK_WIDGET (self), 20);

  self->checked_targets = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  self->streams = g_ptr_array_new_with_free_func ((GDestroyNotify) incoming_stream_item_free);
  self->relays = g_ptr_array_new_with_free_func ((GDestroyNotify) active_relay_item_free);

  self->receiver = nd_cast_receiver_new (NULL);
  g_signal_connect_object (self->receiver, "ready", G_CALLBACK (on_receiver_ready), self, 0);
  g_signal_connect_object (self->receiver, "stream-received", G_CALLBACK (on_stream_received), self, 0);
  g_signal_connect_object (self->receiver, "stream-stopped", G_CALLBACK (on_stream_stopped), self, 0);
  g_signal_connect_object (self->receiver, "relay-state", G_CALLBACK (on_relay_state), self, 0);
  g_signal_connect_object (self->receiver, "error", G_CALLBACK (on_receiver_error), self, 0);
  g_signal_connect_object (self->receiver, "stopped", G_CALLBACK (on_receiver_stopped), self, 0);

  /* Header row */
  GtkWidget *hdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);
  GtkWidget *title_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
  gtk_widget_set_hexpand (title_box, TRUE);
  GtkWidget *title = gtk_label_new (_("Universal Cast Receiver & Relay"));
  gtk_label_set_xalign (GTK_LABEL (title), 0);
  gtk_widget_add_css_class (title, "title-3");
  GtkWidget *subtitle = gtk_label_new (_("Receive multiple streams and relay to multiple targets simultaneously"));
  gtk_label_set_xalign (GTK_LABEL (subtitle), 0);
  gtk_label_set_wrap (GTK_LABEL (subtitle), TRUE);
  gtk_widget_add_css_class (subtitle, "dim-label");
  gtk_box_append (GTK_BOX (title_box), title);
  gtk_box_append (GTK_BOX (title_box), subtitle);

  self->status_pill = GTK_LABEL (gtk_label_new (_("Stopped")));
  gtk_widget_add_css_class (GTK_WIDGET (self->status_pill), "caption-heading");
  gtk_widget_set_valign (GTK_WIDGET (self->status_pill), GTK_ALIGN_CENTER);

  self->toggle_button = GTK_BUTTON (gtk_button_new_with_label (_("Start Receiver")));
  gtk_widget_add_css_class (GTK_WIDGET (self->toggle_button), "suggested-action");
  gtk_widget_set_valign (GTK_WIDGET (self->toggle_button), GTK_ALIGN_CENTER);
  g_signal_connect (self->toggle_button, "clicked", G_CALLBACK (toggle_clicked), self);

  gtk_box_append (GTK_BOX (hdr), title_box);
  gtk_box_append (GTK_BOX (hdr), GTK_WIDGET (self->status_pill));
  gtk_box_append (GTK_BOX (hdr), GTK_WIDGET (self->toggle_button));
  gtk_box_append (GTK_BOX (self), hdr);

  /* Connection Card: QR Code + IP:Port + Protocol Ports */
  self->connection_card = make_card ();
  gtk_widget_set_visible (self->connection_card, FALSE);
  GtkWidget *conn_inner = g_object_get_data (G_OBJECT (self->connection_card), "inner");

  self->qr_widget = ND_QR_WIDGET (nd_qr_widget_new ());
  gtk_widget_set_halign (GTK_WIDGET (self->qr_widget), GTK_ALIGN_CENTER);
  gtk_box_append (GTK_BOX (conn_inner), GTK_WIDGET (self->qr_widget));

  GtkWidget *ep_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign (ep_row, GTK_ALIGN_CENTER);
  self->endpoint_label = GTK_LABEL (gtk_label_new (""));
  gtk_label_set_selectable (self->endpoint_label, TRUE);
  gtk_widget_add_css_class (GTK_WIDGET (self->endpoint_label), "title-2");
  gtk_widget_add_css_class (GTK_WIDGET (self->endpoint_label), "monospace");

  self->copy_button = GTK_BUTTON (gtk_button_new_from_icon_name ("edit-copy-symbolic"));
  gtk_widget_set_tooltip_text (GTK_WIDGET (self->copy_button), _("Copy receiver URL"));
  gtk_widget_add_css_class (GTK_WIDGET (self->copy_button), "flat");
  g_signal_connect (self->copy_button, "clicked", G_CALLBACK (copy_clicked), self);

  gtk_box_append (GTK_BOX (ep_row), GTK_WIDGET (self->endpoint_label));
  gtk_box_append (GTK_BOX (ep_row), GTK_WIDGET (self->copy_button));
  gtk_box_append (GTK_BOX (conn_inner), ep_row);

  self->ports_label = GTK_LABEL (gtk_label_new (""));
  gtk_label_set_wrap (self->ports_label, TRUE);
  gtk_label_set_justify (self->ports_label, GTK_JUSTIFY_CENTER);
  gtk_label_set_selectable (self->ports_label, TRUE);
  gtk_widget_add_css_class (GTK_WIDGET (self->ports_label), "caption");
  gtk_widget_add_css_class (GTK_WIDGET (self->ports_label), "dim-label");
  gtk_box_append (GTK_BOX (conn_inner), GTK_WIDGET (self->ports_label));

  self->web_hint_label = GTK_LABEL (gtk_label_new (""));
  gtk_label_set_wrap (self->web_hint_label, TRUE);
  gtk_label_set_justify (self->web_hint_label, GTK_JUSTIFY_CENTER);
  gtk_widget_add_css_class (GTK_WIDGET (self->web_hint_label), "dim-label");
  gtk_box_append (GTK_BOX (conn_inner), GTK_WIDGET (self->web_hint_label));

  gtk_box_append (GTK_BOX (self), self->connection_card);

  /* Multi-Stream & Multi-Relay Card */
  self->stream_card = make_card ();
  gtk_widget_set_visible (self->stream_card, FALSE);
  GtkWidget *stream_inner = g_object_get_data (G_OBJECT (self->stream_card), "inner");

  GtkWidget *streams_hdr = gtk_label_new (_("Incoming streams"));
  gtk_label_set_xalign (GTK_LABEL (streams_hdr), 0);
  gtk_widget_add_css_class (streams_hdr, "heading");
  gtk_box_append (GTK_BOX (stream_inner), streams_hdr);

  self->streams_list = GTK_LIST_BOX (gtk_list_box_new ());
  gtk_list_box_set_selection_mode (self->streams_list, GTK_SELECTION_SINGLE);
  gtk_widget_add_css_class (GTK_WIDGET (self->streams_list), "boxed-list");
  g_signal_connect (self->streams_list, "row-selected", G_CALLBACK (stream_row_selected), self);
  gtk_box_append (GTK_BOX (stream_inner), GTK_WIDGET (self->streams_list));

  self->relay_status_label = GTK_LABEL (gtk_label_new (_("No active relays")));
  gtk_label_set_xalign (self->relay_status_label, 0);
  gtk_label_set_wrap (self->relay_status_label, TRUE);
  gtk_widget_add_css_class (GTK_WIDGET (self->relay_status_label), "heading");
  gtk_box_append (GTK_BOX (stream_inner), GTK_WIDGET (self->relay_status_label));

  self->relays_list = GTK_LIST_BOX (gtk_list_box_new ());
  gtk_list_box_set_selection_mode (self->relays_list, GTK_SELECTION_NONE);
  gtk_widget_add_css_class (GTK_WIDGET (self->relays_list), "boxed-list");
  gtk_widget_set_visible (GTK_WIDGET (self->relays_list), FALSE);
  gtk_box_append (GTK_BOX (stream_inner), GTK_WIDGET (self->relays_list));

  GtkWidget *relay_btns = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  self->relay_now_btn = GTK_BUTTON (gtk_button_new_with_label (_("Relay to selected targets")));
  gtk_widget_add_css_class (GTK_WIDGET (self->relay_now_btn), "suggested-action");
  gtk_widget_set_sensitive (GTK_WIDGET (self->relay_now_btn), FALSE);
  g_signal_connect (self->relay_now_btn, "clicked", G_CALLBACK (relay_now_clicked), self);

  self->relay_stop_all_btn = GTK_BUTTON (gtk_button_new_with_label (_("Stop all relays")));
  gtk_widget_add_css_class (GTK_WIDGET (self->relay_stop_all_btn), "destructive-action");
  gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_all_btn), FALSE);
  g_signal_connect (self->relay_stop_all_btn, "clicked", G_CALLBACK (relay_stop_all_clicked), self);

  gtk_box_append (GTK_BOX (relay_btns), GTK_WIDGET (self->relay_now_btn));
  gtk_box_append (GTK_BOX (relay_btns), GTK_WIDGET (self->relay_stop_all_btn));
  gtk_box_append (GTK_BOX (stream_inner), relay_btns);
  gtk_box_append (GTK_BOX (self), self->stream_card);

  /* Multi-Target Selection Card */
  GtkWidget *target_card = make_card ();
  GtkWidget *target_inner = g_object_get_data (G_OBJECT (target_card), "inner");

  GtkWidget *target_hdr_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *target_hdr = gtk_label_new (_("Redirect to targets (multi-select)"));
  gtk_label_set_xalign (GTK_LABEL (target_hdr), 0);
  gtk_widget_set_hexpand (target_hdr, TRUE);
  gtk_widget_add_css_class (target_hdr, "heading");

  self->refresh_targets_btn = GTK_BUTTON (gtk_button_new_from_icon_name ("view-refresh-symbolic"));
  gtk_widget_set_tooltip_text (GTK_WIDGET (self->refresh_targets_btn), _("Refresh target devices"));
  gtk_widget_add_css_class (GTK_WIDGET (self->refresh_targets_btn), "flat");
  g_signal_connect (self->refresh_targets_btn, "clicked", G_CALLBACK (refresh_targets_clicked), self);

  gtk_box_append (GTK_BOX (target_hdr_row), target_hdr);
  gtk_box_append (GTK_BOX (target_hdr_row), GTK_WIDGET (self->refresh_targets_btn));
  gtk_box_append (GTK_BOX (target_inner), target_hdr_row);

  self->targets_list = GTK_LIST_BOX (gtk_list_box_new ());
  gtk_list_box_set_selection_mode (self->targets_list, GTK_SELECTION_NONE);
  gtk_widget_add_css_class (GTK_WIDGET (self->targets_list), "boxed-list");
  gtk_box_append (GTK_BOX (target_inner), GTK_WIDGET (self->targets_list));

  GtkWidget *auto_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *auto_lbl = gtk_label_new (_("Auto-relay incoming streams to all checked targets"));
  gtk_label_set_xalign (GTK_LABEL (auto_lbl), 0);
  gtk_label_set_wrap (GTK_LABEL (auto_lbl), TRUE);
  gtk_widget_set_hexpand (auto_lbl, TRUE);
  self->auto_relay_switch = GTK_SWITCH (gtk_switch_new ());
  gtk_switch_set_active (self->auto_relay_switch, TRUE);
  gtk_box_append (GTK_BOX (auto_row), auto_lbl);
  gtk_box_append (GTK_BOX (auto_row), GTK_WIDGET (self->auto_relay_switch));
  gtk_box_append (GTK_BOX (target_inner), auto_row);
  gtk_box_append (GTK_BOX (self), target_card);

  /* Receiver Settings Card */
  GtkWidget *cfg_card = make_card ();
  GtkWidget *cfg_inner = g_object_get_data (G_OBJECT (cfg_card), "inner");

  GtkWidget *cfg_hdr = gtk_label_new (_("Receiver Settings"));
  gtk_label_set_xalign (GTK_LABEL (cfg_hdr), 0);
  gtk_widget_add_css_class (cfg_hdr, "heading");
  gtk_box_append (GTK_BOX (cfg_inner), cfg_hdr);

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
  gtk_box_append (GTK_BOX (cfg_inner), name_row);

  GtkWidget *proto_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);
  self->chk_airplay = GTK_CHECK_BUTTON (gtk_check_button_new_with_label ("AirPlay"));
  self->chk_cast = GTK_CHECK_BUTTON (gtk_check_button_new_with_label ("Google Cast"));
  self->chk_dlna = GTK_CHECK_BUTTON (gtk_check_button_new_with_label ("DLNA / DIAL"));
  self->chk_miracast = GTK_CHECK_BUTTON (gtk_check_button_new_with_label ("Miracast"));
  gtk_check_button_set_active (self->chk_airplay, TRUE);
  gtk_check_button_set_active (self->chk_cast, TRUE);
  gtk_check_button_set_active (self->chk_dlna, TRUE);
  gtk_check_button_set_active (self->chk_miracast, TRUE);
  gtk_box_append (GTK_BOX (proto_row), GTK_WIDGET (self->chk_airplay));
  gtk_box_append (GTK_BOX (proto_row), GTK_WIDGET (self->chk_cast));
  gtk_box_append (GTK_BOX (proto_row), GTK_WIDGET (self->chk_dlna));
  gtk_box_append (GTK_BOX (proto_row), GTK_WIDGET (self->chk_miracast));
  gtk_box_append (GTK_BOX (cfg_inner), proto_row);

  gtk_box_append (GTK_BOX (self), cfg_card);

  nd_receiver_page_set_targets (self, NULL);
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
