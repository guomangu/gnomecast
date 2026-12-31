#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#include "gst/rtsp-server/rtsp-media.h"
#pragma GCC diagnostic pop
#include "wfd-media.h"

struct _WfdMedia
{
  GstRTSPMedia parent_instance;
  gboolean playing_started;
};

G_DEFINE_TYPE (WfdMedia, wfd_media, GST_TYPE_RTSP_MEDIA)

WfdMedia *
wfd_media_new (void)
{
  return g_object_new (WFD_TYPE_MEDIA, NULL);
}

static void
wfd_media_finalize (GObject *object)
{
  g_debug ("WfdMedia: Finalize");

  G_OBJECT_CLASS (wfd_media_parent_class)->finalize (object);
}

static gboolean
wfd_media_setup_rtpbin (GstRTSPMedia *media, GstElement *rtpbin)
{
  g_object_set (rtpbin,
                "rtp-profile", 1, /* avp */
                "do-retransmission", TRUE,
                "ntp-time-source", 3, /* clock time */
                "max-misorder-time", 50,
                "buffer-mode", 0,
                "latency", 40,
                NULL);

  return TRUE;
}

/* RESET is required after DESCRIBE, before SETUP selects the audio PID.
 * A second RESET on PAUSE would restart the mux clock and RTP sequence.
 * The RTSP server has already paused the pipeline before calling suspend.
 * Change modes only during the matching unsuspend, when the media is
 * SUSPENDED and the public setter accepts the change. */
static gboolean
wfd_media_suspend (GstRTSPMedia *media)
{
  if (WFD_MEDIA (media)->playing_started)
    return TRUE;
  return GST_RTSP_MEDIA_CLASS (wfd_media_parent_class)->suspend (media);
}

static gboolean
wfd_media_unsuspend (GstRTSPMedia *media)
{
  if (WFD_MEDIA (media)->playing_started)
    gst_rtsp_media_set_suspend_mode (media, GST_RTSP_SUSPEND_MODE_PAUSE);
  return GST_RTSP_MEDIA_CLASS (wfd_media_parent_class)->unsuspend (media);
}

static void
on_new_state (WfdMedia *media, GstState state, gpointer data)
{
  if (state == GST_STATE_PLAYING)
    media->playing_started = TRUE;
}

static void
wfd_media_class_init (WfdMediaClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GstRTSPMediaClass *media_class = GST_RTSP_MEDIA_CLASS (klass);

  object_class->finalize = wfd_media_finalize;

  media_class->suspend = wfd_media_suspend;
  media_class->unsuspend = wfd_media_unsuspend;
  media_class->setup_rtpbin = wfd_media_setup_rtpbin;
}

static void
wfd_media_init (WfdMedia *self)
{
  g_signal_connect (self, "new-state", G_CALLBACK (on_new_state), NULL);
  gst_rtsp_media_set_stop_on_disconnect (GST_RTSP_MEDIA (self), TRUE);
}
