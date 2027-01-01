/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <glib/gi18n.h>
#include <gst/gst.h>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include "nd-local-player.h"

struct _NdLocalPlayer
{
  GtkBox parent_instance;

  GstElement  *pipeline;
  guint        bus_watch_id;
  gchar       *uri;
  gchar       *title;
  gboolean     live;
  gboolean     muted;
  gboolean     has_video_frame;

  /* Thread-safe frame handoff from GStreamer streaming thread to GTK main thread */
  GMutex       frame_lock;
  GBytes      *pending_bytes;
  gint         pending_w;
  gint         pending_h;
  gsize        pending_stride;
  guint        frame_idle_id;

  /* Inline UI widgets */
  GtkLabel    *title_label;
  GtkStack    *view_stack;
  GtkImage    *status_icon;
  GtkLabel    *status_label;
  GtkPicture  *inline_picture;
  GtkButton   *mute_btn;
  GtkButton   *fullscreen_btn;
  GtkButton   *stop_btn;

  /* Dedicated Fedora 44 receiver window (popout / fullscreen) */
  GtkWindow   *popout_window;
  GtkPicture  *popout_picture;
  gboolean     popout_fullscreen;
};

G_DEFINE_TYPE (NdLocalPlayer, nd_local_player, GTK_TYPE_BOX)

static gboolean
apply_frame_idle (gpointer user_data)
{
  NdLocalPlayer *self = ND_LOCAL_PLAYER (user_data);
  g_autoptr(GBytes) bytes = NULL;
  gint w = 0, h = 0;
  gsize stride = 0;

  g_mutex_lock (&self->frame_lock);
  bytes = g_steal_pointer (&self->pending_bytes);
  w = self->pending_w;
  h = self->pending_h;
  stride = self->pending_stride;
  self->frame_idle_id = 0;
  g_mutex_unlock (&self->frame_lock);

  if (!bytes || w <= 0 || h <= 0)
    return G_SOURCE_REMOVE;

  g_autoptr(GdkTexture) tex = gdk_memory_texture_new (
    w, h, GDK_MEMORY_B8G8R8A8_PREMULTIPLIED, bytes, stride);

  self->has_video_frame = TRUE;
  if (self->view_stack && GTK_IS_STACK (self->view_stack))
    gtk_stack_set_visible_child_name (self->view_stack, "video");
  if (self->inline_picture && GTK_IS_PICTURE (self->inline_picture))
    gtk_picture_set_paintable (self->inline_picture, GDK_PAINTABLE (tex));
  if (self->popout_picture && GTK_IS_PICTURE (self->popout_picture))
    gtk_picture_set_paintable (self->popout_picture, GDK_PAINTABLE (tex));

  return G_SOURCE_REMOVE;
}

static GstFlowReturn
on_new_video_sample (GstAppSink *sink, gpointer user_data)
{
  NdLocalPlayer *self = ND_LOCAL_PLAYER (user_data);
  g_autoptr(GstSample) sample = gst_app_sink_pull_sample (sink);
  if (!sample)
    return GST_FLOW_OK;

  GstCaps *caps = gst_sample_get_caps (sample);
  GstBuffer *buf = gst_sample_get_buffer (sample);
  if (!caps || !buf)
    return GST_FLOW_OK;

  GstVideoInfo vinfo;
  if (!gst_video_info_from_caps (&vinfo, caps))
    return GST_FLOW_OK;

  GstMapInfo map;
  if (!gst_buffer_map (buf, &map, GST_MAP_READ))
    return GST_FLOW_OK;

  gsize expected = (gsize) vinfo.height * (gsize) vinfo.stride[0];
  if (map.size >= expected)
    {
      GBytes *copy = g_bytes_new (map.data, expected);
      g_mutex_lock (&self->frame_lock);
      g_clear_pointer (&self->pending_bytes, g_bytes_unref);
      self->pending_bytes = copy;
      self->pending_w = vinfo.width;
      self->pending_h = vinfo.height;
      self->pending_stride = (gsize) vinfo.stride[0];
      if (self->frame_idle_id == 0)
        self->frame_idle_id = g_idle_add_full (G_PRIORITY_DEFAULT_IDLE,
                                               apply_frame_idle,
                                               g_object_ref (self),
                                               g_object_unref);
      g_mutex_unlock (&self->frame_lock);
    }

  gst_buffer_unmap (buf, &map);
  return GST_FLOW_OK;
}

static void
update_mute_ui (NdLocalPlayer *self)
{
  if (self->mute_btn && GTK_IS_BUTTON (self->mute_btn))
    {
      gtk_button_set_icon_name (self->mute_btn,
                                self->muted ? "audio-volume-muted-symbolic" : "audio-volume-high-symbolic");
      gtk_widget_set_tooltip_text (GTK_WIDGET (self->mute_btn),
                                   self->muted ? _("Unmute local audio on Fedora") : _("Mute local audio on Fedora"));
    }
  if (self->pipeline)
    g_object_set (self->pipeline, "mute", self->muted, NULL);
}

static void
mute_clicked (GtkButton *btn, NdLocalPlayer *self)
{
  nd_local_player_set_muted (self, !self->muted);
}

static gboolean
popout_close_request (GtkWindow *win, NdLocalPlayer *self)
{
  self->popout_window = NULL;
  self->popout_picture = NULL;
  self->popout_fullscreen = FALSE;
  return FALSE;
}

static void
popout_fullscreen_clicked (GtkButton *btn, NdLocalPlayer *self)
{
  if (!self->popout_window)
    return;
  self->popout_fullscreen = !self->popout_fullscreen;
  if (self->popout_fullscreen)
    gtk_window_fullscreen (self->popout_window);
  else
    gtk_window_unfullscreen (self->popout_window);
}

static void
open_popout_clicked (GtkButton *btn, NdLocalPlayer *self)
{
  if (self->popout_window)
    {
      gtk_window_present (self->popout_window);
      return;
    }

  GtkWidget *win = gtk_window_new ();
  g_autofree gchar *wtitle = g_strdup_printf (_("Gnomecast Display — %s"),
                                              self->title ? self->title : _("Incoming Stream"));
  gtk_window_set_title (GTK_WINDOW (win), wtitle);
  gtk_window_set_default_size (GTK_WINDOW (win), 960, 540);

  GtkWidget *header = gtk_header_bar_new ();
  GtkWidget *fs_btn = gtk_button_new_from_icon_name ("view-fullscreen-symbolic");
  gtk_widget_set_tooltip_text (fs_btn, _("Toggle fullscreen"));
  g_signal_connect (fs_btn, "clicked", G_CALLBACK (popout_fullscreen_clicked), self);
  gtk_header_bar_pack_end (GTK_HEADER_BAR (header), fs_btn);
  gtk_window_set_titlebar (GTK_WINDOW (win), header);

  GtkWidget *pic = gtk_picture_new ();
  gtk_picture_set_content_fit (GTK_PICTURE (pic), GTK_CONTENT_FIT_CONTAIN);
  gtk_widget_set_hexpand (pic, TRUE);
  gtk_widget_set_vexpand (pic, TRUE);
  if (self->inline_picture)
    {
      GdkPaintable *cur = gtk_picture_get_paintable (self->inline_picture);
      if (cur)
        gtk_picture_set_paintable (GTK_PICTURE (pic), cur);
    }
  gtk_window_set_child (GTK_WINDOW (win), pic);

  self->popout_window = GTK_WINDOW (win);
  self->popout_picture = GTK_PICTURE (pic);
  self->popout_fullscreen = FALSE;
  g_signal_connect (win, "close-request", G_CALLBACK (popout_close_request), self);
  gtk_window_present (self->popout_window);
}

static void
stop_clicked (GtkButton *btn, NdLocalPlayer *self)
{
  nd_local_player_stop (self);
}

void
nd_local_player_set_muted (NdLocalPlayer *self, gboolean muted)
{
  g_return_if_fail (ND_IS_LOCAL_PLAYER (self));
  self->muted = muted;
  update_mute_ui (self);
}

gboolean
nd_local_player_get_muted (NdLocalPlayer *self)
{
  g_return_val_if_fail (ND_IS_LOCAL_PLAYER (self), FALSE);
  return self->muted;
}

static gboolean
on_bus_message (GstBus *bus, GstMessage *msg, gpointer user_data)
{
  NdLocalPlayer *self = ND_LOCAL_PLAYER (user_data);
  switch (GST_MESSAGE_TYPE (msg))
    {
    case GST_MESSAGE_ERROR:
      {
        g_autoptr(GError) err = NULL;
        g_autofree gchar *dbg = NULL;
        gst_message_parse_error (msg, &err, &dbg);
        g_warning ("NdLocalPlayer error: %s (%s)",
                   err ? err->message : "unknown", dbg ? dbg : "");
        g_autofree gchar *txt = g_strdup_printf (_("Local preview error: %s"),
                                                 err ? err->message : _("unplayable stream"));
        if (self->title_label)
          gtk_label_set_text (self->title_label, txt);
        if (self->status_icon)
          gtk_image_set_from_icon_name (self->status_icon, "dialog-warning-symbolic");
        if (self->status_label)
          gtk_label_set_text (self->status_label, txt);
        if (self->view_stack && !self->has_video_frame)
          gtk_stack_set_visible_child_name (self->view_stack, "status");
        break;
      }
    case GST_MESSAGE_BUFFERING:
      {
        gint pct = 0;
        gst_message_parse_buffering (msg, &pct);
        if (!self->has_video_frame && self->status_label)
          {
            g_autofree gchar *txt = g_strdup_printf (_("Buffering stream… %d%%"), pct);
            gtk_label_set_text (self->status_label, txt);
          }
        break;
      }
    case GST_MESSAGE_TAG:
      {
        GstTagList *tags = NULL;
        gst_message_parse_tag (msg, &tags);
        if (tags)
          {
            g_autofree gchar *tag_title = NULL;
            g_autofree gchar *audio_codec = NULL;
            if (gst_tag_list_get_string (tags, GST_TAG_TITLE, &tag_title) && tag_title && *tag_title)
              {
                g_free (self->title);
                self->title = g_strdup (tag_title);
                if (self->title_label)
                  {
                    g_autofree gchar *txt = g_strdup_printf (_("Local preview (Fedora): %s"), self->title);
                    gtk_label_set_text (self->title_label, txt);
                  }
              }
            if (!self->has_video_frame &&
                gst_tag_list_get_string (tags, GST_TAG_AUDIO_CODEC, &audio_codec) && audio_codec &&
                self->status_label)
              {
                g_autofree gchar *txt = g_strdup_printf (_("Audio playing (%s) — %s"),
                                                         audio_codec,
                                                         self->title ? self->title : _("Incoming Stream"));
                gtk_label_set_text (self->status_label, txt);
                if (self->status_icon)
                  gtk_image_set_from_icon_name (self->status_icon, "audio-x-generic-symbolic");
              }
            gst_tag_list_unref (tags);
          }
        break;
      }
    case GST_MESSAGE_STATE_CHANGED:
      if (GST_MESSAGE_SRC (msg) == GST_OBJECT (self->pipeline))
        {
          GstState new_state;
          gst_message_parse_state_changed (msg, NULL, &new_state, NULL);
          if (new_state == GST_STATE_PLAYING)
            {
              if (self->title_label && self->title)
                {
                  g_autofree gchar *txt = g_strdup_printf (_("Local preview (Fedora): %s"), self->title);
                  gtk_label_set_text (self->title_label, txt);
                }
              if (!self->has_video_frame && self->status_label)
                {
                  if (self->status_icon)
                    gtk_image_set_from_icon_name (self->status_icon, "audio-x-generic-symbolic");
                  g_autofree gchar *txt = g_strdup_printf (_("Playing on Fedora — %s"),
                                                           self->title ? self->title : _("Incoming Stream"));
                  gtk_label_set_text (self->status_label, txt);
                }
            }
        }
      break;
    case GST_MESSAGE_EOS:
      if (!self->has_video_frame && self->status_label)
        gtk_label_set_text (self->status_label, _("Stream ended"));
      break;
    default:
      break;
    }
  return TRUE;
}

void
nd_local_player_stop (NdLocalPlayer *self)
{
  g_return_if_fail (ND_IS_LOCAL_PLAYER (self));
  g_clear_handle_id (&self->bus_watch_id, g_source_remove);
  if (self->pipeline)
    {
      gst_element_set_state (self->pipeline, GST_STATE_NULL);
      g_clear_pointer (&self->pipeline, gst_object_unref);
    }
  g_mutex_lock (&self->frame_lock);
  g_clear_pointer (&self->pending_bytes, g_bytes_unref);
  g_clear_handle_id (&self->frame_idle_id, g_source_remove);
  g_mutex_unlock (&self->frame_lock);

  self->has_video_frame = FALSE;
  g_clear_pointer (&self->uri, g_free);
  g_clear_pointer (&self->title, g_free);
  if (self->inline_picture && GTK_IS_PICTURE (self->inline_picture))
    gtk_picture_set_paintable (self->inline_picture, NULL);
  if (self->popout_picture && GTK_IS_PICTURE (self->popout_picture))
    gtk_picture_set_paintable (self->popout_picture, NULL);
  if (self->view_stack && GTK_IS_STACK (self->view_stack))
    gtk_stack_set_visible_child_name (self->view_stack, "status");
  if (GTK_IS_WIDGET (self))
    gtk_widget_set_visible (GTK_WIDGET (self), FALSE);
}

void
nd_local_player_play (NdLocalPlayer *self,
                      const gchar   *uri,
                      const gchar   *title,
                      gboolean       live,
                      gboolean       muted)
{
  g_return_if_fail (ND_IS_LOCAL_PLAYER (self));
  nd_local_player_stop (self);
  if (!uri || !*uri)
    return;

  self->uri = g_strdup (uri);
  self->title = g_strdup (title ? title : _("Incoming Stream"));
  self->live = live;
  self->muted = muted;
  self->has_video_frame = FALSE;

  g_autofree gchar *lbl = g_strdup_printf (_("Local preview (Fedora): %s"), self->title);
  gtk_label_set_text (self->title_label, lbl);
  if (self->status_icon)
    gtk_image_set_from_icon_name (self->status_icon, "media-playback-start-symbolic");
  if (self->status_label)
    gtk_label_set_text (self->status_label, _("Connecting to incoming stream…"));
  if (self->view_stack)
    gtk_stack_set_visible_child_name (self->view_stack, "status");
  update_mute_ui (self);

  /* Build GStreamer playbin -> BGRA appsink (zero extra GTK4 plugin dependency). */
  GstElement *playbin = gst_element_factory_make ("playbin", "nd-local-playbin");
  GstElement *vbin = gst_bin_new ("nd-local-vsink-bin");
  GstElement *conv = gst_element_factory_make ("videoconvert", NULL);
  GstElement *capsf = gst_element_factory_make ("capsfilter", NULL);
  GstElement *appsink = gst_element_factory_make ("appsink", NULL);

  if (!playbin || !vbin || !conv || !capsf || !appsink)
    {
      g_clear_pointer (&playbin, gst_object_unref);
      g_clear_pointer (&vbin, gst_object_unref);
      g_clear_pointer (&conv, gst_object_unref);
      g_clear_pointer (&capsf, gst_object_unref);
      g_clear_pointer (&appsink, gst_object_unref);
      return;
    }

  g_autoptr(GstCaps) caps = gst_caps_from_string ("video/x-raw,format=BGRA");
  g_object_set (capsf, "caps", caps, NULL);
  /* VLC sends Matroska clusters in bursts. Pace these frames against the
   * pipeline clock instead of replacing all but the last frame in GTK. */
  g_object_set (appsink,
                "emit-signals", FALSE,
                "sync", !live || g_str_has_suffix (uri, ".mkv"),
                "drop", TRUE,
                "max-buffers", 2,
                NULL);

  GstAppSinkCallbacks cbs = { 0 };
  cbs.new_sample = on_new_video_sample;
  gst_app_sink_set_callbacks (GST_APP_SINK (appsink), &cbs, self, NULL);

  gst_bin_add_many (GST_BIN (vbin), conv, capsf, appsink, NULL);
  gst_element_link_many (conv, capsf, appsink, NULL);
  g_autoptr(GstPad) pad = gst_element_get_static_pad (conv, "sink");
  gst_element_add_pad (vbin, gst_ghost_pad_new ("sink", pad));

  g_object_set (playbin,
                "uri", self->uri,
                "video-sink", vbin,
                "mute", self->muted,
                NULL);

  self->pipeline = playbin;
  g_autoptr(GstBus) bus = gst_element_get_bus (self->pipeline);
  if (bus)
    self->bus_watch_id = gst_bus_add_watch (bus, on_bus_message, self);
  gst_element_set_state (self->pipeline, GST_STATE_PLAYING);
  gtk_widget_set_visible (GTK_WIDGET (self), TRUE);
}

static void
nd_local_player_dispose (GObject *object)
{
  NdLocalPlayer *self = ND_LOCAL_PLAYER (object);
  g_clear_handle_id (&self->bus_watch_id, g_source_remove);
  if (self->pipeline)
    {
      gst_element_set_state (self->pipeline, GST_STATE_NULL);
      g_clear_pointer (&self->pipeline, gst_object_unref);
    }
  g_mutex_lock (&self->frame_lock);
  g_clear_pointer (&self->pending_bytes, g_bytes_unref);
  g_clear_handle_id (&self->frame_idle_id, g_source_remove);
  g_mutex_unlock (&self->frame_lock);
  if (self->popout_window)
    {
      GtkWindow *win = g_steal_pointer (&self->popout_window);
      self->popout_picture = NULL;
      gtk_window_destroy (win);
    }
  self->inline_picture = NULL;
  self->view_stack = NULL;
  self->status_icon = NULL;
  self->status_label = NULL;
  self->title_label = NULL;
  self->mute_btn = NULL;
  G_OBJECT_CLASS (nd_local_player_parent_class)->dispose (object);
}

static void
nd_local_player_finalize (GObject *object)
{
  NdLocalPlayer *self = ND_LOCAL_PLAYER (object);
  g_clear_pointer (&self->uri, g_free);
  g_clear_pointer (&self->title, g_free);
  g_mutex_clear (&self->frame_lock);
  G_OBJECT_CLASS (nd_local_player_parent_class)->finalize (object);
}

static void
nd_local_player_class_init (NdLocalPlayerClass *klass)
{
  G_OBJECT_CLASS (klass)->dispose = nd_local_player_dispose;
  G_OBJECT_CLASS (klass)->finalize = nd_local_player_finalize;
}

static void
nd_local_player_init (NdLocalPlayer *self)
{
  g_mutex_init (&self->frame_lock);
  gtk_orientable_set_orientation (GTK_ORIENTABLE (self), GTK_ORIENTATION_VERTICAL);
  gtk_box_set_spacing (GTK_BOX (self), 6);
  gtk_widget_set_visible (GTK_WIDGET (self), FALSE);

  GtkWidget *bar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  self->title_label = GTK_LABEL (gtk_label_new (_("Local preview")));
  gtk_label_set_xalign (self->title_label, 0);
  gtk_label_set_ellipsize (self->title_label, PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand (GTK_WIDGET (self->title_label), TRUE);
  gtk_widget_add_css_class (GTK_WIDGET (self->title_label), "caption-heading");

  self->mute_btn = GTK_BUTTON (gtk_button_new_from_icon_name ("audio-volume-high-symbolic"));
  gtk_widget_add_css_class (GTK_WIDGET (self->mute_btn), "flat");
  g_signal_connect (self->mute_btn, "clicked", G_CALLBACK (mute_clicked), self);

  self->fullscreen_btn = GTK_BUTTON (gtk_button_new_from_icon_name ("view-fullscreen-symbolic"));
  gtk_widget_add_css_class (GTK_WIDGET (self->fullscreen_btn), "flat");
  gtk_widget_set_tooltip_text (GTK_WIDGET (self->fullscreen_btn), _("Open in dedicated Fedora display window"));
  g_signal_connect (self->fullscreen_btn, "clicked", G_CALLBACK (open_popout_clicked), self);

  self->stop_btn = GTK_BUTTON (gtk_button_new_from_icon_name ("window-close-symbolic"));
  gtk_widget_add_css_class (GTK_WIDGET (self->stop_btn), "flat");
  gtk_widget_set_tooltip_text (GTK_WIDGET (self->stop_btn), _("Close local preview"));
  g_signal_connect (self->stop_btn, "clicked", G_CALLBACK (stop_clicked), self);

  gtk_box_append (GTK_BOX (bar), GTK_WIDGET (self->title_label));
  gtk_box_append (GTK_BOX (bar), GTK_WIDGET (self->mute_btn));
  gtk_box_append (GTK_BOX (bar), GTK_WIDGET (self->fullscreen_btn));
  gtk_box_append (GTK_BOX (bar), GTK_WIDGET (self->stop_btn));
  gtk_box_append (GTK_BOX (self), bar);

  GtkWidget *frame = gtk_frame_new (NULL);
  self->view_stack = GTK_STACK (gtk_stack_new ());
  gtk_widget_set_size_request (GTK_WIDGET (self->view_stack), 320, 180);

  GtkWidget *status_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_halign (status_box, GTK_ALIGN_CENTER);
  gtk_widget_set_valign (status_box, GTK_ALIGN_CENTER);
  gtk_widget_set_margin_top (status_box, 16);
  gtk_widget_set_margin_bottom (status_box, 16);
  gtk_widget_set_margin_start (status_box, 16);
  gtk_widget_set_margin_end (status_box, 16);
  self->status_icon = GTK_IMAGE (gtk_image_new_from_icon_name ("media-playback-start-symbolic"));
  gtk_image_set_pixel_size (self->status_icon, 40);
  self->status_label = GTK_LABEL (gtk_label_new (_("Waiting for media…")));
  gtk_label_set_wrap (self->status_label, TRUE);
  gtk_label_set_justify (self->status_label, GTK_JUSTIFY_CENTER);
  gtk_widget_add_css_class (GTK_WIDGET (self->status_label), "dim-label");
  gtk_box_append (GTK_BOX (status_box), GTK_WIDGET (self->status_icon));
  gtk_box_append (GTK_BOX (status_box), GTK_WIDGET (self->status_label));
  gtk_stack_add_named (self->view_stack, status_box, "status");

  self->inline_picture = GTK_PICTURE (gtk_picture_new ());
  gtk_picture_set_content_fit (self->inline_picture, GTK_CONTENT_FIT_CONTAIN);
  gtk_stack_add_named (self->view_stack, GTK_WIDGET (self->inline_picture), "video");
  gtk_stack_set_visible_child_name (self->view_stack, "status");

  gtk_frame_set_child (GTK_FRAME (frame), GTK_WIDGET (self->view_stack));
  gtk_box_append (GTK_BOX (self), frame);
}

GtkWidget *
nd_local_player_new (void)
{
  return g_object_new (ND_TYPE_LOCAL_PLAYER, NULL);
}

void
nd_local_player_control (NdLocalPlayer *self, const gchar *uri, const gchar *action, double value)
{
  if (!self->pipeline || !uri || g_strcmp0 (self->uri, uri) != 0)
    return;
  if (g_str_equal (action, "play"))
    gst_element_set_state (self->pipeline, GST_STATE_PLAYING);
  else if (g_str_equal (action, "pause"))
    gst_element_set_state (self->pipeline, GST_STATE_PAUSED);
  else if (g_str_equal (action, "volume") && value >= 0 && value <= 100)
    g_object_set (self->pipeline, "volume", value / 100.0, NULL);
  else if (g_str_equal (action, "mute"))
    nd_local_player_set_muted (self, value != 0);
  else if (g_str_equal (action, "seek") && !self->live && value >= 0 && value < 1e9)
    gst_element_seek_simple (self->pipeline, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT,
                             (gint64) (value * GST_SECOND));
}
