/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "nd-capture-source.h"
#include <fcntl.h>
#include <sys/socket.h>
#include <gst/base/gstbasesrc.h>
#include <unistd.h>

struct _NdCaptureSource
{
  GObject parent_instance;
  GMutex lock;
  GstElement *video;
  GstElement *audio;
  gboolean window;
};

G_DEFINE_TYPE (NdCaptureSource, nd_capture_source, G_TYPE_OBJECT)

static void
nd_capture_source_finalize (GObject *object)
{
  NdCaptureSource *self = ND_CAPTURE_SOURCE (object);

  gst_clear_object (&self->video);
  gst_clear_object (&self->audio);
  g_mutex_clear (&self->lock);
  G_OBJECT_CLASS (nd_capture_source_parent_class)->finalize (object);
}

static void
nd_capture_source_class_init (NdCaptureSourceClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = nd_capture_source_finalize;
}

static void
nd_capture_source_init (NdCaptureSource *self)
{
  g_mutex_init (&self->lock);
}

static gboolean
valid_stream (guint32 node, guint32 type)
{
  return node && node != G_MAXUINT32 && (type == 1 || type == 2 || type == 4);
}

gboolean
nd_capture_source_parse_streams (GVariant *streams, guint32 *node,
                                 guint32 *type, GError **error)
{
  g_autoptr (GVariant) props = NULL;
  g_autoptr (GVariant) kind = NULL;
  guint32 id = 0, source_type = 1;

  if (!node || !streams || !g_variant_is_of_type (streams, G_VARIANT_TYPE ("a(ua{sv})")) ||
      g_variant_n_children (streams) != 1)
    goto invalid;

  g_variant_get_child (streams, 0, "(u@a{sv})", &id, &props);
  kind = g_variant_lookup_value (props, "source_type", NULL);
  if (kind)
    {
      if (!g_variant_is_of_type (kind, G_VARIANT_TYPE_UINT32))
        goto invalid;
      source_type = g_variant_get_uint32 (kind);
    }
  if (!valid_stream (id, source_type))
    goto invalid;

  *node = id;
  if (type)
    *type = source_type;
  return TRUE;

invalid:
  g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                       "Expected one valid portal stream");
  return FALSE;
}

gboolean
nd_capture_source_valid_fd (int fd)
{
  struct sockaddr_storage peer;
  socklen_t length = sizeof peer;
  int type = 0;
  socklen_t size = sizeof type;
  return fd >= 0 && getpeername (fd, (struct sockaddr *) &peer, &length) == 0 &&
         peer.ss_family == AF_UNIX &&
         getsockopt (fd, SOL_SOCKET, SO_TYPE, &type, &size) == 0 &&
         type == SOCK_STREAM && fcntl (fd, F_SETFD, FD_CLOEXEC) == 0;
}

static void
release_fd (gpointer data)
{
  int *fd = data;
  close (*fd);
  g_free (fd);
}

static GstElement *
add_element (GstElement *bin, const gchar *factory, const gchar *name, GError **error)
{
  GstElement *element = gst_element_factory_make (factory, name);
  if (!element || !gst_bin_add (GST_BIN (bin), element))
    {
      gst_clear_object (&element);
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                   "Cannot create capture element %s", factory);
      return NULL;
    }
  return element;
}

static NdCaptureSource *
prepare (gboolean x11, int fd, guint32 node, guint32 type, GstElement *audio, GError **error)
{
  g_autoptr (NdCaptureSource) self = g_object_new (ND_TYPE_CAPTURE_SOURCE, NULL);
  g_autofree gchar *channel = g_uuid_string_random ();
  g_autoptr (GstPad) target = NULL;
  GstElement *src, *sink, *bridge;
  GstPad *ghost;

  self->window = !x11 && type == 2;
  self->audio = audio;
  if (audio && g_object_is_floating (audio))
    gst_object_ref_sink (audio);

  if (!x11 && (!valid_stream (node, type) || !nd_capture_source_valid_fd (fd)))
    {
      if (fd >= 0)
        close (fd);
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                           "Invalid PipeWire descriptor or stream");
      return NULL;
    }

  self->video = gst_object_ref_sink (gst_bin_new ("screencast source bin"));
  src = add_element (self->video, x11 ? "ximagesrc" : "pipewiresrc",
                     x11 ? "X11 screencast source" : "portal-pipewire-source", error);
  if (!src)
    {
      if (fd >= 0)
        close (fd);
      return NULL;
    }
  if (!x11)
    {
      g_autofree gchar *path = g_strdup_printf ("%u", node);
      int *owned = g_new (int, 1);
      *owned = fd;
      /* The source may outlive the session when an RTSP client is draining. */
      g_object_set_data_full (G_OBJECT (src), "nd-portal-fd", owned, release_fd);
      g_object_set (src, "fd", fd, "path", path, "do-timestamp", TRUE, NULL);
      gst_base_src_set_live (GST_BASE_SRC (src), TRUE);
    }

  sink = add_element (self->video, "intervideosink", "inter video sink", error);
  if (!sink)
    return NULL;
  bridge = add_element (self->video, "intervideosrc", "screencastsrc", error);
  if (!bridge)
    return NULL;
  g_object_set (sink, "channel", channel, "max-lateness", (gint64) -1, "sync", FALSE, NULL);
  g_object_set (bridge, "channel", channel, "do-timestamp", FALSE, "timeout", G_MAXUINT64, NULL);

  if (!x11 && type == 4)
    {
      g_autoptr (GstCaps) caps = gst_caps_new_simple ("video/x-raw",
        "max-framerate", GST_TYPE_FRACTION, 30, 1, "width", G_TYPE_INT, 1920,
        "height", G_TYPE_INT, 1080, NULL);
      GstElement *filter = add_element (self->video, "capsfilter", "srcfilter", error);
      if (!filter)
        return NULL;
      g_object_set (filter, "caps", caps, NULL);
      if (!gst_element_link (src, filter))
        goto failed;
      src = filter;
    }
  if (!gst_element_link (src, sink))
    goto failed;
  target = gst_element_get_static_pad (bridge, "src");
  if (!target)
    goto failed;
  ghost = gst_ghost_pad_new ("src", target);
  if (!ghost || !gst_element_add_pad (self->video, ghost))
    {
      gst_clear_object (&ghost);
      goto failed;
    }
  return g_steal_pointer (&self);

failed:
  g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED, "Cannot link capture pipeline");
  return NULL;
}

NdCaptureSource *
nd_capture_source_new_pipewire (int fd, guint32 node, guint32 type, GstElement *audio, GError **error)
{
  return prepare (FALSE, fd, node, type, audio, error);
}

NdCaptureSource *
nd_capture_source_new_x11 (GstElement *audio, GError **error)
{
  return prepare (TRUE, -1, 0, 0, audio, error);
}

void
nd_capture_source_set_fill (NdCaptureSource *self, gboolean fill)
{
  g_autoptr (GMutexLocker) locker = g_mutex_locker_new (&self->lock);
  if (self->window && self->video)
    g_object_set_data (G_OBJECT (self->video), "nd-fill", GINT_TO_POINTER (!!fill));
}

GstElement *
nd_capture_source_take_video (NdCaptureSource *self)
{
  g_autoptr (GMutexLocker) locker = g_mutex_locker_new (&self->lock);
  return g_steal_pointer (&self->video);
}

GstElement *
nd_capture_source_take_audio (NdCaptureSource *self)
{
  g_autoptr (GMutexLocker) locker = g_mutex_locker_new (&self->lock);
  return g_steal_pointer (&self->audio);
}
