/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <glib/gi18n.h>
#include "nd-receiver-page.h"
#include "nd-cast-receiver.h"
#include "nd-qr-widget.h"

enum {
  SIG_REFRESH_TARGETS,
  SIG_RELAY_NATIVE_START,
  SIG_RELAY_NATIVE_STOP,
  SIG_RUNNING_CHANGED,
  N_SIGNALS
};

static guint signals[N_SIGNALS];

struct _NdReceiverPage
{
  GtkBox parent_instance;

  NdCastReceiver *receiver;
  gchar          *iface;
  gboolean        economy;
  gboolean        software;
  GPtrArray      *targets; /* element-type NdRelayTarget */
  gboolean        native_relay_active;

  /* UI widgets */
  GtkButton      *toggle_button;
  GtkLabel       *status_pill;
  GtkWidget      *connection_card;
  NdQrWidget     *qr_widget;
  GtkLabel       *endpoint_label;
  GtkButton      *copy_button;
  GtkLabel       *ports_label;
  GtkLabel       *web_hint_label;

  /* Settings */
  GtkEntry       *name_entry;
  GtkSpinButton  *port_spin;
  GtkCheckButton *chk_airplay;
  GtkCheckButton *chk_cast;
  GtkCheckButton *chk_dlna;
  GtkCheckButton *chk_miracast;

  /* Relay target controls */
  GtkDropDown    *target_dropdown;
  GtkButton      *refresh_targets_btn;
  GtkSwitch      *auto_relay_switch;

  /* Live stream & relay status */
  GtkWidget      *stream_card;
  GtkLabel       *incoming_title;
  GtkLabel       *incoming_detail;
  GtkLabel       *relay_status_label;
  GtkButton      *relay_now_btn;
  GtkButton      *relay_stop_btn;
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

static NdRelayTarget *
selected_target (NdReceiverPage *self)
{
  if (!self->targets || self->targets->len == 0)
    return NULL;
  guint idx = gtk_drop_down_get_selected (self->target_dropdown);
  if (idx == GTK_INVALID_LIST_POSITION || idx >= self->targets->len)
    return NULL;
  return g_ptr_array_index (self->targets, idx);
}

static void
update_relay_buttons (NdReceiverPage *self)
{
  gboolean has_stream = nd_cast_receiver_get_stream_id (self->receiver) != NULL;
  gboolean has_target = selected_target (self) != NULL;
  gtk_widget_set_sensitive (GTK_WIDGET (self->relay_now_btn), has_stream && has_target);
}

static void
stop_active_relay (NdReceiverPage *self)
{
  nd_cast_receiver_stop_relay (self->receiver);
  if (self->native_relay_active)
    {
      self->native_relay_active = FALSE;
      g_signal_emit (self, signals[SIG_RELAY_NATIVE_STOP], 0);
    }
  gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_btn), FALSE);
}

static void
trigger_relay (NdReceiverPage *self)
{
  const gchar *stream_id = nd_cast_receiver_get_stream_id (self->receiver);
  const gchar *media_url = nd_cast_receiver_get_stream_url (self->receiver);
  gboolean live = nd_cast_receiver_get_stream_live (self->receiver);
  NdRelayTarget *target = selected_target (self);

  if (!stream_id || !media_url || !target)
    return;

  stop_active_relay (self);

  if (target->route)
    {
      if (nd_cast_receiver_start_relay (self->receiver, target->route, stream_id,
                                        self->economy, self->software))
        {
          g_autofree gchar *msg = g_strdup_printf (_("Relaying to %s…"), target->label);
          gtk_label_set_text (self->relay_status_label, msg);
          gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_btn), TRUE);
        }
    }
  else if (target->sink)
    {
      self->native_relay_active = TRUE;
      g_autofree gchar *msg = g_strdup_printf (_("Relaying to %s (native)…"), target->label);
      gtk_label_set_text (self->relay_status_label, msg);
      gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_btn), TRUE);
      g_signal_emit (self, signals[SIG_RELAY_NATIVE_START], 0, target->sink, media_url, live);
    }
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
  g_autofree gchar *ep = g_strdup_printf ("%s:%u", ip, port);
  gtk_label_set_text (self->endpoint_label, ep);
  nd_qr_widget_set_text (self->qr_widget, web_url && *web_url ? web_url : ep);

  g_autoptr(GString) ports = g_string_new ("");
  if (gtk_check_button_get_active (self->chk_airplay))
    g_string_append_printf (ports, "AirPlay :%u  ·  ", port);
  if (gtk_check_button_get_active (self->chk_dlna))
    g_string_append_printf (ports, "DLNA :%u  ·  ", port);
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
  gtk_label_set_text (self->status_pill, _("Listening"));
  gtk_button_set_label (self->toggle_button, _("Stop Receiver"));
  gtk_widget_remove_css_class (GTK_WIDGET (self->toggle_button), "suggested-action");
  gtk_widget_add_css_class (GTK_WIDGET (self->toggle_button), "destructive-action");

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
  g_autofree gchar *proto_upper = g_ascii_strup (protocol ? protocol : "cast", -1);
  g_autofree gchar *heading = g_strdup_printf (_("Incoming %s: %s"),
                                               proto_upper,
                                               (title && *title) ? title : _("Live stream"));
  g_autofree gchar *sub = g_strdup_printf (_("From %s · %s"),
                                           (sender && *sender) ? sender : _("local network"),
                                           live ? _("Live") : _("Media"));
  gtk_label_set_text (self->incoming_title, heading);
  gtk_label_set_text (self->incoming_detail, sub);
  gtk_label_set_text (self->status_pill, _("Receiving"));
  update_relay_buttons (self);

  if (gtk_switch_get_active (self->auto_relay_switch) && selected_target (self) != NULL)
    trigger_relay (self);
  else
    gtk_label_set_text (self->relay_status_label,
                        _("Select a target above and click Relay, or enable Auto-relay."));
}

static void
on_stream_stopped (NdCastReceiver *receiver,
                   const gchar    *stream_id,
                   const gchar    *reason,
                   NdReceiverPage *self)
{
  if (self->native_relay_active)
    {
      self->native_relay_active = FALSE;
      g_signal_emit (self, signals[SIG_RELAY_NATIVE_STOP], 0);
    }
  gtk_label_set_text (self->incoming_title, _("Waiting for an incoming cast…"));
  gtk_label_set_text (self->incoming_detail, _("AirPlay, Google Cast, DLNA, Miracast or Web QR"));
  gtk_label_set_text (self->relay_status_label, _("Relay idle"));
  gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_btn), FALSE);
  if (nd_cast_receiver_is_running (self->receiver))
    gtk_label_set_text (self->status_pill, _("Listening"));
  update_relay_buttons (self);
}

static void
on_relay_state (NdCastReceiver *receiver,
                const gchar    *state,
                const gchar    *target_name,
                const gchar    *protocol,
                const gchar    *detail,
                NdReceiverPage *self)
{
  if (g_strcmp0 (state, "relaying") == 0)
    {
      g_autofree gchar *msg = g_strdup_printf (_("Relaying active → %s (%s)"),
                                               target_name, protocol);
      gtk_label_set_text (self->relay_status_label, msg);
      gtk_label_set_text (self->status_pill, _("Relaying"));
      gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_btn), TRUE);
    }
  else if (g_strcmp0 (state, "connecting") == 0)
    {
      g_autofree gchar *msg = g_strdup_printf (_("Connecting to %s…"), target_name);
      gtk_label_set_text (self->relay_status_label, msg);
      gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_btn), TRUE);
    }
  else if (g_strcmp0 (state, "error") == 0)
    {
      g_autofree gchar *msg = g_strdup_printf (_("Relay error: %s"),
                                               (detail && *detail) ? detail : _("connection failed"));
      gtk_label_set_text (self->relay_status_label, msg);
      gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_btn), FALSE);
    }
  else
    {
      gtk_label_set_text (self->relay_status_label, _("Relay idle"));
      gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_btn), FALSE);
      if (nd_cast_receiver_is_running (self->receiver))
        gtk_label_set_text (self->status_pill,
                            nd_cast_receiver_get_stream_id (self->receiver) ? _("Receiving") : _("Listening"));
    }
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
  if (self->native_relay_active)
    {
      self->native_relay_active = FALSE;
      g_signal_emit (self, signals[SIG_RELAY_NATIVE_STOP], 0);
    }
  gtk_widget_set_visible (self->connection_card, FALSE);
  gtk_widget_set_visible (self->stream_card, FALSE);
  gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_btn), FALSE);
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
  trigger_relay (self);
}

static void
relay_stop_clicked (GtkButton *button, NdReceiverPage *self)
{
  stop_active_relay (self);
}

static void
target_selection_changed (GObject *obj, GParamSpec *pspec, NdReceiverPage *self)
{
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

  g_autofree gchar *prev_label = NULL;
  NdRelayTarget *cur = selected_target (self);
  if (cur)
    prev_label = g_strdup (cur->label);

  g_clear_pointer (&self->targets, g_ptr_array_unref);
  self->targets = g_ptr_array_new_with_free_func ((GDestroyNotify) nd_relay_target_free);

  g_autoptr(GtkStringList) model = gtk_string_list_new (NULL);
  guint restore_idx = 0;
  if (targets && targets->len > 0)
    {
      for (guint i = 0; i < targets->len; i++)
        {
          NdRelayTarget *src = g_ptr_array_index (targets, i);
          NdRelayTarget *copy = src->route
            ? nd_relay_target_new_route (src->label, src->route)
            : nd_relay_target_new_sink (src->label, src->protocol, src->sink);
          g_ptr_array_add (self->targets, copy);
          gtk_string_list_append (model, copy->label);
          if (prev_label && g_strcmp0 (prev_label, copy->label) == 0)
            restore_idx = i;
        }
    }
  else
    {
      gtk_string_list_append (model, _("No target device found — click Refresh"));
    }

  gtk_drop_down_set_model (self->target_dropdown, G_LIST_MODEL (model));
  gtk_drop_down_set_selected (self->target_dropdown, restore_idx);
  gtk_widget_set_sensitive (GTK_WIDGET (self->target_dropdown), self->targets->len > 0);
  update_relay_buttons (self);
}

void
nd_receiver_page_set_native_state (NdReceiverPage *self, const gchar *state, const gchar *detail)
{
  g_return_if_fail (ND_IS_RECEIVER_PAGE (self));
  if (g_strcmp0 (state, "relaying") == 0)
    {
      gtk_label_set_text (self->status_pill, _("Relaying"));
      gtk_label_set_text (self->relay_status_label, detail ? detail : _("Native relay active"));
      gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_btn), TRUE);
    }
  else if (g_strcmp0 (state, "error") == 0)
    {
      self->native_relay_active = FALSE;
      gtk_label_set_text (self->relay_status_label, detail ? detail : _("Native relay failed"));
      gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_btn), FALSE);
    }
  else
    {
      self->native_relay_active = FALSE;
      gtk_label_set_text (self->relay_status_label, _("Relay idle"));
      gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_btn), FALSE);
      if (nd_cast_receiver_is_running (self->receiver))
        gtk_label_set_text (self->status_pill,
                            nd_cast_receiver_get_stream_id (self->receiver) ? _("Receiving") : _("Listening"));
    }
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
  nd_cast_receiver_stop (self->receiver);
}

static GtkWidget *
make_card (void)
{
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_add_css_class (box, "card");
  gtk_widget_set_margin_top (box, 2);
  gtk_widget_set_margin_bottom (box, 2);
  gtk_widget_set_size_request (box, -1, -1);
  /* Inner padding via margins on a wrapper is cleaner, or direct padding */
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
  if (self->receiver)
    nd_cast_receiver_stop (self->receiver);
  g_clear_object (&self->receiver);
  g_clear_pointer (&self->targets, g_ptr_array_unref);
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
                                                  G_TYPE_NONE, 3,
                                                  ND_TYPE_SINK, G_TYPE_STRING, G_TYPE_BOOLEAN);
  signals[SIG_RELAY_NATIVE_STOP] = g_signal_new ("relay-native-stop", ND_TYPE_RECEIVER_PAGE,
                                                 G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                                 G_TYPE_NONE, 0);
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
  GtkWidget *subtitle = gtk_label_new (_("Receive AirPlay, Cast, DLNA or Miracast and redirect to any target"));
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

  /* Live Stream & Relay Status Card */
  self->stream_card = make_card ();
  gtk_widget_set_visible (self->stream_card, FALSE);
  GtkWidget *stream_inner = g_object_get_data (G_OBJECT (self->stream_card), "inner");

  self->incoming_title = GTK_LABEL (gtk_label_new (_("Waiting for an incoming cast…")));
  gtk_label_set_xalign (self->incoming_title, 0);
  gtk_label_set_wrap (self->incoming_title, TRUE);
  gtk_widget_add_css_class (GTK_WIDGET (self->incoming_title), "heading");
  gtk_box_append (GTK_BOX (stream_inner), GTK_WIDGET (self->incoming_title));

  self->incoming_detail = GTK_LABEL (gtk_label_new (_("AirPlay, Google Cast, DLNA, Miracast or Web QR")));
  gtk_label_set_xalign (self->incoming_detail, 0);
  gtk_label_set_wrap (self->incoming_detail, TRUE);
  gtk_widget_add_css_class (GTK_WIDGET (self->incoming_detail), "dim-label");
  gtk_box_append (GTK_BOX (stream_inner), GTK_WIDGET (self->incoming_detail));

  self->relay_status_label = GTK_LABEL (gtk_label_new (_("Relay idle")));
  gtk_label_set_xalign (self->relay_status_label, 0);
  gtk_label_set_wrap (self->relay_status_label, TRUE);
  gtk_box_append (GTK_BOX (stream_inner), GTK_WIDGET (self->relay_status_label));

  GtkWidget *relay_btns = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  self->relay_now_btn = GTK_BUTTON (gtk_button_new_with_label (_("Relay to target")));
  gtk_widget_add_css_class (GTK_WIDGET (self->relay_now_btn), "suggested-action");
  gtk_widget_set_sensitive (GTK_WIDGET (self->relay_now_btn), FALSE);
  g_signal_connect (self->relay_now_btn, "clicked", G_CALLBACK (relay_now_clicked), self);

  self->relay_stop_btn = GTK_BUTTON (gtk_button_new_with_label (_("Stop relay")));
  gtk_widget_add_css_class (GTK_WIDGET (self->relay_stop_btn), "destructive-action");
  gtk_widget_set_visible (GTK_WIDGET (self->relay_stop_btn), FALSE);
  g_signal_connect (self->relay_stop_btn, "clicked", G_CALLBACK (relay_stop_clicked), self);

  gtk_box_append (GTK_BOX (relay_btns), GTK_WIDGET (self->relay_now_btn));
  gtk_box_append (GTK_BOX (relay_btns), GTK_WIDGET (self->relay_stop_btn));
  gtk_box_append (GTK_BOX (stream_inner), relay_btns);
  gtk_box_append (GTK_BOX (self), self->stream_card);

  /* Target Selection Card ("Redirect to") */
  GtkWidget *target_card = make_card ();
  GtkWidget *target_inner = g_object_get_data (G_OBJECT (target_card), "inner");

  GtkWidget *target_hdr = gtk_label_new (_("Redirect incoming cast to"));
  gtk_label_set_xalign (GTK_LABEL (target_hdr), 0);
  gtk_widget_add_css_class (target_hdr, "heading");
  gtk_box_append (GTK_BOX (target_inner), target_hdr);

  GtkWidget *target_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  self->target_dropdown = GTK_DROP_DOWN (gtk_drop_down_new (NULL, NULL));
  gtk_widget_set_hexpand (GTK_WIDGET (self->target_dropdown), TRUE);
  g_signal_connect (self->target_dropdown, "notify::selected",
                    G_CALLBACK (target_selection_changed), self);

  self->refresh_targets_btn = GTK_BUTTON (gtk_button_new_from_icon_name ("view-refresh-symbolic"));
  gtk_widget_set_tooltip_text (GTK_WIDGET (self->refresh_targets_btn), _("Refresh target devices"));
  g_signal_connect (self->refresh_targets_btn, "clicked", G_CALLBACK (refresh_targets_clicked), self);

  gtk_box_append (GTK_BOX (target_row), GTK_WIDGET (self->target_dropdown));
  gtk_box_append (GTK_BOX (target_row), GTK_WIDGET (self->refresh_targets_btn));
  gtk_box_append (GTK_BOX (target_inner), target_row);

  GtkWidget *auto_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *auto_lbl = gtk_label_new (_("Auto-relay when a device connects"));
  gtk_label_set_xalign (GTK_LABEL (auto_lbl), 0);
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
  self->chk_dlna = GTK_CHECK_BUTTON (gtk_check_button_new_with_label ("DLNA"));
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
nd_receiver_page_new (void)
{
  return g_object_new (ND_TYPE_RECEIVER_PAGE, NULL);
}
