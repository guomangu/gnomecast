#include "../nd-crop-query.h"
#include "gnome-network-displays-config.h"
#include "wfd-media-factory.h"
#include "wfd-media.h"
#include <gst/rtsp-server/rtsp-context.h>

static const gchar * wfd_gst_elements[ELEMENT_NONE + 1] = {
  [ELEMENT_OPENH264] = "openh264enc",
  [ELEMENT_X264] = "x264enc",
  [ELEMENT_VAH264] = "vah264enc",
  [ELEMENT_VAAPIH264] = "vaapih264enc",
  [ELEMENT_VIDEO_NONE] = NULL,

  [ELEMENT_AAC_FDK] = "fdkaacenc",
  [ELEMENT_AAC_AVENC] = "avenc_aac",
  [ELEMENT_AAC_FAAC] = "faac",
  [ELEMENT_AUDIO_NONE] = NULL,

  [ELEMENT_MPEGTS] = "mpegtsmux",

  [ELEMENT_NONE] = NULL,
};

struct _WfdMediaFactory
{
  GstRTSPMediaFactory parent_instance;

  gint                factory_profile;
};

G_DEFINE_TYPE (WfdMediaFactory, wfd_media_factory, GST_TYPE_RTSP_MEDIA_FACTORY)

typedef struct
{
  GstSegment *segment;
} QOSData;

enum {
  SIGNAL_CREATE_SOURCE,
  SIGNAL_CREATE_AUDIO_SOURCE,
  NR_SIGNALS
};

static guint signals[NR_SIGNALS];

static void
encoding_perf_handoff_cb (GstElement *elem, GstBuffer *buf, gpointer user_data)
{
  g_autoptr(GstClock) clock = NULL;
  QOSData *qos_data = user_data;
  GstClockTimeDiff now;

  clock = gst_element_get_clock (elem);
  if (!clock)
    return;

  now = MAX (0, GST_CLOCK_DIFF (gst_element_get_base_time (elem), gst_clock_get_time (clock)));
  if (buf->pts != GST_CLOCK_TIME_NONE)
    {
      GstEvent *qos_event;
      gdouble proportion;
      GstClockTimeDiff pts;
      GstClockTimeDiff late;

      if (qos_data->segment)
        pts = gst_segment_to_running_time (qos_data->segment, GST_FORMAT_TIME, buf->pts);
      else
        pts = buf->pts;

      late = MAX (0, now - pts);

      /* Ignore the first few frames. */
      if (pts > 100 * GST_MSECOND && (late - 50 * GST_MSECOND >= 0 || -(late - 50 * GST_MSECOND) <= pts))
        {
          /* We stop accepting things at more than 50ms delay;
           * Just use late / 50ms for the long term proportion. */
          proportion = late / (gdouble) (50 * GST_MSECOND);

          /* g_debug ("Sending QOS event with proportion %.2f", proportion); */
          qos_event = gst_event_new_qos (GST_QOS_TYPE_UNDERFLOW,
                                         proportion,
                                         late - 50 * GST_MSECOND,
                                         pts);

          gst_element_send_event (elem, qos_event);
        }
    }
}

GstPadProbeReturn
encoding_perf_probe_cb (GstPad          *pad,
                        GstPadProbeInfo *info,
                        gpointer         user_data)
{
  const GstSegment *segment;
  QOSData *qos_data = user_data;
  GstEvent *event;

  if (!(info->type & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM))
    return GST_PAD_PROBE_OK;

  event = gst_pad_probe_info_get_event (info);

  if (GST_EVENT_TYPE (event) != GST_EVENT_SEGMENT)
    return GST_PAD_PROBE_OK;

  gst_event_parse_segment (event, &segment);

  g_clear_pointer (&qos_data->segment, gst_segment_free);
  qos_data->segment = gst_segment_copy (segment);

  return GST_PAD_PROBE_OK;
}

static void
free_qos_data (QOSData *qos_data)
{
  g_clear_pointer (&qos_data->segment, gst_segment_free);
  g_free (qos_data);
}

/* Transfer floating elements to the bin immediately so that a later
 * missing plugin or failed link cannot leak a partially built branch. */
static GstElement *
make_in_bin (GstBin *bin, const gchar *plugin, const gchar *name)
{
  GstElement *element = gst_element_factory_make (plugin, name);
  if (element && !gst_bin_add (bin, element))
    gst_clear_object (&element);
  return element;
}

static gboolean
add_ghost_pad (GstElement *bin, GstElement *element, const gchar *name)
{
  g_autoptr(GstPad) target = gst_element_get_static_pad (element, name);
  if (!target)
    return FALSE;
  GstPad *ghost = gst_ghost_pad_new (name, target);
  if (!ghost)
    return FALSE;
  if (gst_element_add_pad (bin, ghost))
    return TRUE;
  gst_object_unref (ghost);
  return FALSE;
}

static GstElement *
create_video (WfdMediaFactory *self, GstBin *bin, gint index)
{
  g_autoptr(GstCaps) caps = NULL;
  g_autoptr(GstPad) encoding_perf_sink = NULL;
  g_autoptr(GstElement) source = NULL;

  QOSData *qos_data;

  GstElement *scale;
  GstElement *sinkfilter;
  GstElement *convert;
  GstElement *queue_pre_encoder;
  GstElement *encoder;
  GstElement *encoder_elem;
  GstElement *encoding_perf;
  GstElement *parse;
  GstElement *codecfilter;
  GstElement *queue_mpegmux_video;

  gboolean success = TRUE;

  /* Each sink supplies a separate source with a static src pad. */
  g_signal_emit (self, signals[SIGNAL_CREATE_SOURCE], 0, &source);
  if (!source)
    return NULL;
  if (g_object_is_floating (source))
    gst_object_ref_sink (source);
  if (!gst_bin_add (bin, source))
    return NULL;

  /* The file bridge has a fixed cadence. The receiver chooses the final
   * refresh rate, which can differ from the initial RTSP profile. */
  GstElement *input = source;
  GstElementFactory *factory = gst_element_get_factory (source);
  if (factory && g_str_equal (GST_OBJECT_NAME (factory), "appsrc"))
    {
      input = make_in_bin (bin, "videorate", "wfd-file-rate");
      if (!input)
        return NULL;
      success &= gst_element_link (source, input);
    }

  gboolean cropped = FALSE;
  gboolean fill = g_object_get_data (G_OBJECT (source), "nd-fill") != NULL;
  if (fill)
    {
      GstElement *crop = make_in_bin (bin, "aspectratiocrop", "wfd-fill-crop");
      if (crop)
        {
          g_object_set (crop, "aspect-ratio", 16, 9, NULL);
          g_autoptr(GstPad) sink = gst_element_get_static_pad (crop, "sink");
          gst_pad_add_probe (sink, GST_PAD_PROBE_TYPE_QUERY_DOWNSTREAM,
                             nd_crop_query_resize, NULL, NULL);
          if (!gst_element_link (input, crop))
            return NULL;
          input = crop;
          cropped = TRUE;
        }
      else
        g_message ("Missing aspectratiocrop; preserving the complete frame");
    }

  scale = make_in_bin (bin, "videoscale", "wfd-scale");
  if (!scale)
    return NULL;
  /* Integer crop rounding on odd dimensions must not reintroduce bars.
   * Keep letterboxing when the optional crop plugin is missing. */
  g_object_set (scale, "add-borders", !cropped, NULL);
  g_object_set (scale,
                "qos", TRUE,
                NULL);

  caps = gst_caps_new_simple ("video/x-raw",
                              "framerate", GST_TYPE_FRACTION, 30, 1,
                              "width", G_TYPE_INT, 1920,
                              "height", G_TYPE_INT, 1080,
                              NULL);
  /* Fix square pixels so videoscale letterboxes instead of signalling
   * a non-square display ratio that the receiver may ignore. */
  gst_caps_set_simple (caps, "pixel-aspect-ratio", GST_TYPE_FRACTION, 1, 1, NULL);
  sinkfilter = make_in_bin (bin, "capsfilter", "wfd-sinkfilter");
  if (!sinkfilter)
    return NULL;
  g_object_set (sinkfilter,
                "caps", caps,
                NULL);
  g_clear_pointer (&caps, gst_caps_unref);

  /* The VA encoder only accepts NV12, so convert on the GPU when it is in use.
   * vapostproc is absent if the driver has no VideoProc entrypoint. */
  convert = NULL;
  if (wfd_media_factory_profiles[index].video_encoder == ELEMENT_VAH264)
    convert = make_in_bin (bin, "vapostproc", "wfd-videoconvert");
  if (!convert)
    convert = make_in_bin (bin, "videoconvert", "wfd-videoconvert");
  if (!convert)
    return NULL;
  g_object_set (convert,
                "qos", TRUE,
                NULL);

  queue_pre_encoder = make_in_bin (bin, "queue", "wfd-pre-encoder-queue");
  if (!queue_pre_encoder)
    return NULL;
  g_object_set (queue_pre_encoder,
                "max-size-buffers", (guint) 1,
                "leaky", 0,
                NULL);

  switch (wfd_media_factory_profiles[index].video_encoder)
    {
    case ELEMENT_OPENH264:
      encoder = make_in_bin (bin, "openh264enc", "wfd-encoder");
      if (!encoder)
        return NULL;
      encoder_elem = encoder;
      g_object_set (encoder,
                    "qos", TRUE,
                    "multi-thread", 1,
                    "usage-type", 1, /* screen */
                    "slice-mode", 1, /* n-slices */
                    "num-slices", 1,
                    "rate-control", 1, /* bitrate */
                    "gop-size", 30,
                    /* If frame skipping is too aggressive, then audio will
                     * drop out. So don't enable it. */
                    "enable-frame-skip", FALSE,
                    "scene-change-detection", TRUE,
                    "background-detection", TRUE,
                    /*"adaptive-quantization", FALSE,*/
                    /*"max-slice-size", 5000,*/
                    "complexity", 0,
                    /*"deblocking", 2,*/
                    NULL);

      /* Maybe try:
       *  - rate-control: 2, buffer*/
      break;

    case ELEMENT_X264:
      encoder = make_in_bin (bin, "x264enc", "wfd-encoder");
      if (!encoder)
        return NULL;
      encoder_elem = encoder;

      gst_preset_load_preset (GST_PRESET (encoder), "Profile Baseline");
      break;

    case ELEMENT_VAH264:
      encoder = make_in_bin (bin, "vah264enc", "wfd-encoder");
      if (!encoder)
        return NULL;
      encoder_elem = encoder;
      g_object_set (encoder,
                    "qos", TRUE,
                    "key-int-max", 30,
                    "num-slices", 1,
                    "cabac", FALSE,
                    "dct8x8", FALSE,
                    NULL);

      break;

    case ELEMENT_VAAPIH264:
      {
        GstElement *vaapi_encoder;
        GstElement *vaapi_convert;

        encoder = gst_bin_new ("wfd-encoder-bin");
        if (!gst_bin_add (bin, encoder))
          {
            gst_object_unref (encoder);
            return NULL;
          }

        vaapi_convert = make_in_bin (GST_BIN (encoder), "vaapipostproc", "wfd-vaapi-convert");
        if (!vaapi_convert)
          return NULL;

        vaapi_encoder = make_in_bin (GST_BIN (encoder), "vaapih264enc", "wfd-encoder");
        if (!vaapi_encoder)
          return NULL;
        encoder_elem = vaapi_encoder;

        g_object_set (vaapi_encoder,
                      "qos", TRUE,
                      "rate-control", 2, /* constant bitrate */
                      "keyframe-period", 30,
                      "max-bframes", 0,
                      "refs", 1,
                      "num-slices", 1,
                      "cabac", FALSE,
                      "dct8x8", FALSE,
                      "compliance-mode", 0, /* strict */
                      NULL);

        if (!gst_element_link (vaapi_convert, vaapi_encoder) ||
            !add_ghost_pad (encoder, vaapi_convert, "sink") ||
            !add_ghost_pad (encoder, vaapi_encoder, "src"))
          return NULL;
        break;
      }

    default:
      return NULL;
    }
  g_object_set_data (G_OBJECT (encoder_elem), "wfd-encoder-impl", GINT_TO_POINTER (wfd_media_factory_profiles[index].video_encoder));

  encoding_perf = make_in_bin (bin, "identity", "wfd-measure-encoder-realtime");
  if (!encoding_perf)
    return NULL;
  qos_data = g_new0 (QOSData, 1);
  g_object_set_data_full (G_OBJECT (encoding_perf), "wfd-qos-data", qos_data, (GDestroyNotify) free_qos_data);
  g_signal_connect (encoding_perf, "handoff", G_CALLBACK (encoding_perf_handoff_cb), qos_data);
  encoding_perf_sink = gst_element_get_static_pad (encoding_perf, "sink");
  if (!encoding_perf_sink)
    return NULL;
  gst_pad_add_probe (encoding_perf_sink,
                     GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                     encoding_perf_probe_cb,
                     qos_data,
                     NULL);

  /* Repeat SPS/PPS with every IDR, including after PLAY and resume. */
  parse = make_in_bin (bin, "h264parse", "wfd-h264parse");
  if (!parse)
    return NULL;
  g_object_set (parse,
                "config-interval", -1,
                "disable-passthrough", TRUE,
                NULL);

  /* Constrain the encoder itself before the parser and before preroll. */
  GstRTSPContext *ctx = gst_rtsp_context_get_current ();
  gboolean high = ctx && ctx->client && g_object_get_data (G_OBJECT (ctx->client), "wfd-encoder-high");
  GstElement *profile_filter = make_in_bin (bin, "capsfilter", "wfd-encoder-profile");
  if (!profile_filter)
    return NULL;
  caps = gst_caps_from_string (high ? "video/x-h264,profile=(string){ high, constrained-high }" :
                                     "video/x-h264,profile=(string){ constrained-baseline, baseline }");
  g_object_set (profile_filter, "caps", caps, NULL);
  caps = gst_caps_make_writable (g_steal_pointer (&caps));
  gst_caps_set_simple (caps, "stream-format", G_TYPE_STRING, "byte-stream", NULL);
  codecfilter = make_in_bin (bin, "capsfilter", "wfd-codecfilter");
  if (!codecfilter)
    return NULL;
  g_object_set (codecfilter,
                "caps", caps,
                NULL);
  g_clear_pointer (&caps, gst_caps_unref);

  queue_mpegmux_video = make_in_bin (bin, "queue", "wfd-mpegmux-video-queue");
  if (!queue_mpegmux_video)
    return NULL;
  g_object_set (queue_mpegmux_video,
                "max-size-buffers", (guint) 1000,
                "max-size-time", 500 * GST_MSECOND,
                NULL);

  success &= gst_element_link_many (input,
                                    scale,
                                    sinkfilter,
                                    convert,
                                    queue_pre_encoder,
                                    encoder,
                                    profile_filter,
                                    encoding_perf,
                                    parse,
                                    codecfilter,
                                    queue_mpegmux_video,
                                    NULL);

  if (!success)
    {
      GST_DEBUG_BIN_TO_DOT_FILE (bin,
                                 GST_DEBUG_GRAPH_SHOW_MEDIA_TYPE,
                                 "wfd-video-encoder-bin");
      return NULL;
    }

  return (GstElement *) g_steal_pointer (&queue_mpegmux_video);
}

static GstBin *
create_audio (WfdMediaFactory *self, gint index)
{
  g_autoptr(GstElement) audio_source = NULL;
  gboolean success = TRUE;

  if (wfd_media_factory_profiles[index].audio_encoder == ELEMENT_AUDIO_NONE)
    return NULL;

  g_signal_emit (self, signals[SIGNAL_CREATE_AUDIO_SOURCE], 0, &audio_source);

  if (!audio_source)
    return NULL;

  g_autoptr(GstCaps) caps = NULL;
  g_autoptr(GstBin) audio_pipeline = NULL;

  GstElement *audioencoder;
  GstElement *audioresample;
  GstElement *audioconvert;
  GstElement *queue_mpegmux_audio;

  audio_pipeline = GST_BIN (gst_bin_new ("wfd-audio"));
  /* The audio pipeline is disabled by default, we hook it up and
   * enable it during configuration. */
  gst_element_set_locked_state (GST_ELEMENT (audio_pipeline), TRUE);

  if (g_object_is_floating (audio_source))
    gst_object_ref_sink (audio_source);
  if (!gst_bin_add (audio_pipeline, audio_source))
    return NULL;

  audioresample = make_in_bin (audio_pipeline, "audioresample", "wfd-audio-resample");
  if (!audioresample)
    return NULL;

  audioconvert = make_in_bin (audio_pipeline, "audioconvert", "wfd-audio-convert");
  if (!audioconvert)
    return NULL;

  switch (wfd_media_factory_profiles[index].audio_encoder)
    {
    case ELEMENT_AAC_FDK:
      audioencoder = make_in_bin (audio_pipeline, "fdkaacenc", "wfd-audio-aac-enc");
      if (!audioencoder)
        return NULL;
      break;

    case ELEMENT_AAC_FAAC:
      audioencoder = make_in_bin (audio_pipeline, "faac", "wfd-audio-aac-enc");
      if (!audioencoder)
        return NULL;
      break;

    case ELEMENT_AAC_AVENC:
      audioencoder = make_in_bin (audio_pipeline, "avenc_aac", "wfd-audio-aac-enc");
      if (!audioencoder)
        return NULL;
      break;

    default:
      return NULL;
    }

  queue_mpegmux_audio = make_in_bin (audio_pipeline, "queue", "wfd-mpegmux-audio-queue");
  if (!queue_mpegmux_audio)
    return NULL;
  g_object_set (queue_mpegmux_audio,
                "max-size-buffers", (guint) 100000,
                "max-size-time", 500 * GST_MSECOND,
                "leaky", 0,
                NULL);

  g_autoptr(GstCaps) raw_caps = gst_caps_new_simple ("audio/x-raw",
                                                     "channels", G_TYPE_INT, 2,
                                                     "rate", G_TYPE_INT, 48000,
                                                     NULL);
  caps = gst_caps_new_simple ("audio/mpeg",
                              "mpegversion", G_TYPE_INT, 4,
                              "stream-format", G_TYPE_STRING, "adts",
                              "channels", G_TYPE_INT, 2,
                              "rate", G_TYPE_INT, 48000,
                              NULL);

  success &= gst_element_link_many (audio_source, audioresample, audioconvert, NULL);
  success &= gst_element_link_filtered (audioconvert, audioencoder, raw_caps);
  GstElement *aacparse = make_in_bin (audio_pipeline, "aacparse", "wfd-audio-aac-parse");
  if (aacparse)
    {
      success &= gst_element_link (audioencoder, aacparse);
      success &= gst_element_link_filtered (aacparse, queue_mpegmux_audio, caps);
    }
  else
    {
      success &= gst_element_link_filtered (audioencoder, queue_mpegmux_audio, caps);
    }
  g_clear_pointer (&caps, gst_caps_unref);

  success &= add_ghost_pad (GST_ELEMENT (audio_pipeline), queue_mpegmux_audio, "src");

  if (!success)
    {
      GST_DEBUG_BIN_TO_DOT_FILE (audio_pipeline,
                                 GST_DEBUG_GRAPH_SHOW_MEDIA_TYPE,
                                 "wfd-audio-encoder-bin");
      return NULL;
    }

  return (GstBin *) g_steal_pointer (&audio_pipeline);
}

GstElement *
wfd_media_factory_create_video_element (WfdMediaFactory *self, GstBin *bin)
{
  return create_video (self, bin, g_atomic_int_get (&self->factory_profile));
}

GstBin *
wfd_media_factory_create_audio_element (WfdMediaFactory *self)
{
  return create_audio (self, g_atomic_int_get (&self->factory_profile));
}

GstElement *
wfd_media_factory_create_element (GstRTSPMediaFactory *factory, const GstRTSPUrl *url)
{
  g_autoptr(GstBin) bin = NULL;
  g_autoptr(GstBin) audio_pipeline = NULL;
  WfdMediaFactory *self = WFD_MEDIA_FACTORY (factory);

  GstElement *queue_mpegmux_video;
  GstElement *mpegmux;
  GstElement *queue_pre_payloader;
  GstElement *payloader;
  gboolean success = TRUE;

  GstRTSPContext *ctx = gst_rtsp_context_get_current ();
  gint index = g_atomic_int_get (&self->factory_profile);
  if (ctx && ctx->client)
    {
      gint selected = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (ctx->client), "wfd-encoder-index"));
      if (selected < 0 || selected > (gint) G_N_ELEMENTS (wfd_media_factory_profiles))
        return NULL;
      if (selected)
        index = selected - 1;
    }

  bin = GST_BIN (gst_bin_new ("nd-wfd-pipeline"));

  queue_mpegmux_video = create_video (self, bin, index);
  if (!queue_mpegmux_video)
    return NULL;

  /* TODO: With gstreamer 1.17 we should be able to set things up so
   *       that audio frames are still send even if there are no new
   *       video frames. At that point, some semantics should be
   *       changed like doing proper variable framerate and such.
   *       This is possible as mpegtsmux was being ported to GstAggregator.
   */
  mpegmux = make_in_bin (bin, "mpegtsmux", "wfd-mpegtsmux");
  if (!mpegmux)
    return NULL;
  g_object_set (mpegmux,
                /* Allow both encoders to announce their PIDs before the initial PMT. */
                "latency", (guint64) (150 * GST_MSECOND),
                "alignment", (gint) 7, /* Force the correct alignment for UDP */
                NULL);


  queue_pre_payloader = make_in_bin (bin, "queue", "wfd-pre-payloader-queue");
  if (!queue_pre_payloader)
    return NULL;
  g_object_set (queue_pre_payloader,
                "max-size-buffers", (guint) 1,
                "leaky", 0,
                NULL);

  payloader = make_in_bin (bin, "rtpmp2tpay", "pay0");
  if (!payloader)
    return NULL;
  g_object_set (payloader,
                "ssrc", 1,
                /* Perfect is in relation to the input buffers, but we want the
                 * proper clock from when the packet was sent. */
                "perfect-rtptime", FALSE,
                "timestamp-offset", (guint) 0,
                "seqnum-offset", (gint) 0,
                NULL);

  /* The WFD specification says we should use stream ID 0x1011. */
  success &= gst_element_link_pads (queue_mpegmux_video, "src", mpegmux, "sink_4113");
  success &= gst_element_link_many (mpegmux,
                                    queue_pre_payloader,
                                    payloader,
                                    NULL);


  /* Add audio elements */
  audio_pipeline = create_audio (self, index);
  if (audio_pipeline != NULL)
    {
      gst_object_ref_sink (audio_pipeline);
      if (!gst_bin_add (bin, GST_ELEMENT (audio_pipeline)))
        return NULL;
    }

  GST_DEBUG_BIN_TO_DOT_FILE (bin,
                             GST_DEBUG_GRAPH_SHOW_MEDIA_TYPE,
                             "nd-wfd-pipeline");
  if (!success)
    {
      return NULL;
    }

  return (GstElement *) g_steal_pointer (&bin);
}

static GstElement *
wfd_media_factory_create_pipeline (GstRTSPMediaFactory *factory, GstRTSPMedia *media)
{
  GstElement *pipeline;

  pipeline = GST_RTSP_MEDIA_FACTORY_CLASS (wfd_media_factory_parent_class)->create_pipeline (factory, media);

  /* We need a high latency for the openh264 encoder at least when the
   * usage-type is set to "screen". After e.g. scene changes the latency will
   * be very high for short periods of time, and this prevents further issues. */
  if (!pipeline)
    return NULL;
  gst_pipeline_set_latency (GST_PIPELINE (pipeline), 500 * GST_MSECOND);

  return pipeline;
}

WfdMediaQuirks
wfd_configure_media_element (GstBin *bin, WfdParams *params)
{
  g_autoptr(GstCaps) caps = NULL;
  g_autoptr(GstElement) srcfilter = NULL;
  g_autoptr(GstElement) sinkfilter = NULL;
  g_autoptr(GstElement) codecfilter = NULL;
  g_autoptr(GstElement) encoder = NULL;
  g_autoptr(GstElement) audio_pipeline = NULL;
  g_autoptr(GstElement) mpegmux = NULL;
  WfdMediaQuirks quirks = 0;
  if (!bin || !params || !params->selected_codec || !params->selected_resolution)
    return WFD_MEDIA_CONFIG_FAILED;
  WfdVideoCodec *codec = params->selected_codec;
  WfdResolution *resolution = params->selected_resolution;
  WfdGstElement encoder_impl;
  WfdH264ProfileFlags profile;
  /* Limit the wait to half a second at the negotiated frame rate even
   * when an encoder ignores key-unit requests or the first IDR is lost. */
  guint gop_size = MAX (1u, resolution->refresh_rate / 2u);
  guint bitrate_kbit = wfd_video_codec_get_max_bitrate_kbit (codec);

  /* Limit initial video bitrate to 512kBit/s to ensure we don't
   * saturate the wifi link.
   * This is a rather bad method, but it kind of works. */
  bitrate_kbit = MIN (bitrate_kbit, 512 * 8);

  if (resolution->interlaced)
    g_warning ("Resolution should never be set to interlaced as that is not supported with all codecs.");

  encoder = gst_bin_get_by_name (bin, "wfd-encoder");
  if (!encoder)
    return WFD_MEDIA_CONFIG_FAILED;
  encoder_impl = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (encoder), "wfd-encoder-impl"));

  if (encoder_impl == ELEMENT_VAAPIH264)
    quirks = WFD_QUIRK_NO_IDR;

  if (params->rtcp_port_invalid)
    {
      g_debug ("WfdMediaFactory: Detected potential RTCP port issue, disabling keep-alive");
      quirks |= WFD_QUIRK_NO_KEEPALIVE;
    }

  srcfilter = gst_bin_get_by_name (bin, "srcfilter");
  if (srcfilter != NULL)
    {
      caps = gst_caps_new_simple ("video/x-raw",
                                  "max-framerate", GST_TYPE_FRACTION, resolution->refresh_rate, 1,
                                  "width", G_TYPE_INT, resolution->width,
                                  "height", G_TYPE_INT, resolution->height,
                                  NULL);

      g_object_set (srcfilter,
                    "caps", caps,
                    NULL);
      g_clear_pointer (&caps, gst_caps_unref);
    }

  caps = gst_caps_new_simple ("video/x-raw",
                              "framerate", GST_TYPE_FRACTION, resolution->refresh_rate, 1,
                              "width", G_TYPE_INT, resolution->width,
                              "height", G_TYPE_INT, resolution->height,
                              NULL);

  /* The negotiated display may be 4:3 or 16:10. Match its actual
   * geometry rather than cropping every capture to the initial 16:9. */
  g_autoptr (GstElement) crop = gst_bin_get_by_name (bin, "wfd-fill-crop");
  if (crop)
    {
      if (resolution->width <= 0 || resolution->height <= 0)
        return WFD_MEDIA_CONFIG_FAILED;
      g_object_set (crop, "aspect-ratio", resolution->width, resolution->height, NULL);
    }
  gst_caps_set_simple (caps, "pixel-aspect-ratio", GST_TYPE_FRACTION, 1, 1, NULL);
  sinkfilter = gst_bin_get_by_name (bin, "wfd-sinkfilter");
  if (!sinkfilter)
    return WFD_MEDIA_CONFIG_FAILED;
  g_object_set (sinkfilter,
                "caps", caps,
                NULL);
  g_clear_pointer (&caps, gst_caps_unref);

  switch (encoder_impl)
    {
    case ELEMENT_OPENH264:
      /* We could set multi-thread/num-slices to codec->max_slice_num; but not sure
       * if that works realiably, and simply using one slice is on the safe side
       */
      profile = codec->profile;
      g_object_set (encoder,
                    "max-bitrate", (guint) bitrate_kbit * 1024,
                    "bitrate", (guint) bitrate_kbit * 1024,
                    "gop-size", gop_size,
                    NULL);
      break;

    case ELEMENT_X264:
      if (codec->profile == WFD_H264_PROFILE_HIGH)
        {
          profile = codec->profile;
          gst_preset_load_preset (GST_PRESET (encoder), "Profile High");
        }
      else
        {
          profile = WFD_H264_PROFILE_BASE;
          gst_preset_load_preset (GST_PRESET (encoder), "Profile Baseline");
        }

      g_object_set (encoder,
                    "qos", TRUE,
                    "pass", 4, /* constant bit rate encoding */
                    "tune", 0x4, /* zero latency */
                    "speed-preset", 1, /* ultrafast */
                    "rc-lookahead", 1,
                    "threads", 1,
                    "vbv-buf-capacity", 50,
                    "dct8x8", profile == WFD_H264_PROFILE_HIGH,
                    "ref", 1,
                    "cabac", FALSE,
                    "sync-lookahead", 0,
                    "b-adapt", FALSE,
                    "bframes", (guint) 0,
                    "rc-lookahead", 0,
                    "key-int-max", (guint) gop_size,
                    "interlaced", resolution->interlaced,
                    "bitrate",  bitrate_kbit,
                    "insert-vui", TRUE,
                    "sliced-threads", FALSE,
                    NULL);
      break;

    case ELEMENT_VAH264:
      if (codec->profile == WFD_H264_PROFILE_HIGH)
        profile = WFD_H264_PROFILE_HIGH;
      else
        profile = WFD_H264_PROFILE_BASE;

      g_object_set (encoder,
                    "dct8x8", profile == WFD_H264_PROFILE_HIGH,
                    "key-int-max", (guint) gop_size,
                    "bitrate",  bitrate_kbit,
                    NULL);
      break;

    case ELEMENT_VAAPIH264:
      if (codec->profile == WFD_H264_PROFILE_HIGH)
        profile = WFD_H264_PROFILE_HIGH;
      else
        profile = WFD_H264_PROFILE_BASE;

      g_object_set (encoder,
                    "dct8x8", profile == WFD_H264_PROFILE_HIGH,
                    "keyframe-period", (guint) gop_size,
                    "bitrate",  bitrate_kbit,
                    NULL);
      break;

    default:
      return WFD_MEDIA_CONFIG_FAILED;
    }

  if (profile == WFD_H264_PROFILE_HIGH)
    caps = gst_caps_from_string ("video/x-h264,stream-format=byte-stream,profile=(string){ high, constrained-high }");
  else
    {
      /* Permit both constrained-baseline and baseline. Would constrained-baseline be sufficient? */
      caps = gst_caps_from_string ("video/x-h264,stream-format=byte-stream,profile=constrained-baseline");
      gst_caps_append (caps,
                       gst_caps_from_string ("video/x-h264,stream-format=byte-stream,profile=baseline"));
    }

  codecfilter = gst_bin_get_by_name (bin, "wfd-codecfilter");
  if (!codecfilter)
    return WFD_MEDIA_CONFIG_FAILED;
  g_object_set (codecfilter,
                "caps", caps,
                NULL);
  g_clear_pointer (&caps, gst_caps_unref);

  g_debug ("An audiocodec has been selected: %s", params->selected_audio_codec ? "yes" : "no");
  audio_pipeline = gst_bin_get_by_name (bin, "wfd-audio");
  mpegmux = gst_bin_get_by_name (bin, "wfd-mpegtsmux");
  if (!mpegmux)
    return WFD_MEDIA_CONFIG_FAILED;
  if (audio_pipeline)
    {
      gst_element_unlink (audio_pipeline, mpegmux);

      if (params->selected_audio_codec)
        {
          /* We currently only handle AAC with 2 channels and 48kHz */
          if (params->selected_audio_codec->type != WFD_AUDIO_AAC ||
              params->selected_audio_codec->modes != 0x1 ||
              !gst_element_link_pads (audio_pipeline, "src", mpegmux, "sink_4352"))
            return WFD_MEDIA_CONFIG_FAILED;
          gst_element_set_locked_state (audio_pipeline, FALSE);
          gst_element_sync_state_with_parent (audio_pipeline);
        }
      else
        {
          gst_element_set_locked_state (GST_ELEMENT (audio_pipeline), TRUE);
          gst_element_set_state (GST_ELEMENT (audio_pipeline), GST_STATE_NULL);
        }
    }

  GST_DEBUG_BIN_TO_DOT_FILE (bin,
                             GST_DEBUG_GRAPH_SHOW_ALL,
                             "nd-wfd-pipeline-configured");

  return quirks;
}

GstRTSPMedia *
wfd_media_factory_construct (GstRTSPMediaFactory *factory, const GstRTSPUrl *url)
{
  GstRTSPMedia *res;
  GstRTSPStream *stream;

  res = GST_RTSP_MEDIA_FACTORY_CLASS (wfd_media_factory_parent_class)->construct (factory, url);

  if (!res)
    return NULL;
  stream = gst_rtsp_media_get_stream (res, 0);
  if (!stream)
    {
      g_object_unref (res);
      return NULL;
    }
  gst_rtsp_stream_set_control (stream, "streamid=0");
  g_debug ("WfdMedia init: Got %d streams", gst_rtsp_media_n_streams (res));

  return res;
}

WfdMediaFactory *
wfd_media_factory_new (void)
{
  return g_object_new (WFD_TYPE_MEDIA_FACTORY, NULL);
}

void
wfd_media_factory_finalize (GObject *object)
{
  g_debug ("WfdMediaFactory: Finalize");

  G_OBJECT_CLASS (wfd_media_factory_parent_class)->finalize (object);
}

static void
wfd_media_factory_class_init (WfdMediaFactoryClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GstRTSPMediaFactoryClass *media_factory_class = GST_RTSP_MEDIA_FACTORY_CLASS (klass);

  object_class->finalize = wfd_media_factory_finalize;

  media_factory_class->create_element = wfd_media_factory_create_element;
  media_factory_class->create_pipeline = wfd_media_factory_create_pipeline;
  media_factory_class->construct = wfd_media_factory_construct;

  signals[SIGNAL_CREATE_SOURCE] =
    g_signal_new ("create-source", WFD_TYPE_MEDIA_FACTORY, G_SIGNAL_RUN_LAST,
                  0,
                  g_signal_accumulator_first_wins, NULL,
                  NULL,
                  GST_TYPE_ELEMENT, 0);

  signals[SIGNAL_CREATE_AUDIO_SOURCE] =
    g_signal_new ("create-audio-source", WFD_TYPE_MEDIA_FACTORY, G_SIGNAL_RUN_LAST,
                  0,
                  g_signal_accumulator_first_wins, NULL,
                  NULL,
                  GST_TYPE_ELEMENT, 0);
}

static gboolean
wfd_gst_element_present (WfdGstElement element)
{
  g_autoptr(GstElementFactory) encoder_factory = NULL;

  if (element == ELEMENT_VIDEO_NONE || element == ELEMENT_AUDIO_NONE)
    return TRUE;
  encoder_factory = gst_element_factory_find (wfd_gst_elements[element]);
  return encoder_factory != NULL;
}

static gboolean
is_va (WfdGstElement encoder)
{
  return encoder == ELEMENT_VAH264 || encoder == ELEMENT_VAAPIH264;
}

static gint
wfd_gst_media_profile_present (WfdMediaProfile media_profile, gboolean software)
{
  gint factory_profile;

  g_debug ("WfdMediaFactory: Checking profile: %d", media_profile);

  if (media_profile < 0 || media_profile >= PROFILE_LAST)
    return -1;

  for (factory_profile = 0; factory_profile < (sizeof (wfd_media_factory_profiles) / sizeof (wfd_media_factory_profiles[0])); ++factory_profile)
    {
      if (wfd_media_factory_profiles[factory_profile].media_profile == media_profile &&
          !(software && is_va (wfd_media_factory_profiles[factory_profile].video_encoder)) &&
          wfd_gst_element_present (wfd_media_factory_profiles[factory_profile].video_encoder) &&
          wfd_gst_element_present (wfd_media_factory_profiles[factory_profile].audio_encoder) &&
          wfd_gst_element_present (wfd_media_factory_profiles[factory_profile].muxer))
        {
          g_debug ("WfdMediaFactory: Found elements for media profile: %d", media_profile);
          return factory_profile;
        }
    }

  return -1;
}

gboolean
wfd_media_factory_lookup_encoders (WfdMediaFactory *self,
                                   WfdMediaProfile  media_profile,
                                   GStrv           *missing_video,
                                   GStrv           *missing_audio)
{
  gint factory_profile;

  gboolean software = g_object_get_data (G_OBJECT (self), "nd-software") != NULL;
  *missing_video = NULL;
  *missing_audio = NULL;

  /* check for particular profile */
  if (media_profile != PROFILE_LAST)
    {
      factory_profile = wfd_gst_media_profile_present (media_profile, software);
      if (factory_profile == -1)
        goto missing_elements;

      g_atomic_int_set (&self->factory_profile, factory_profile);
      return TRUE;
    }

  /* PROFILE_HIGH_H264 */
  if ((factory_profile = wfd_gst_media_profile_present (PROFILE_HIGH_H264, software)) != -1)
    {
      g_atomic_int_set (&self->factory_profile, factory_profile);
      return TRUE;
    }

  /* PROFILE_BASE_H264 */
  if ((factory_profile = wfd_gst_media_profile_present (PROFILE_BASE_H264, software)) != -1)
    {
      g_atomic_int_set (&self->factory_profile, factory_profile);
      return TRUE;
    }

missing_elements:
  switch (media_profile)
    {
    case PROFILE_LAST:
    case PROFILE_BASE_H264:
      if  (!wfd_gst_element_present (ELEMENT_OPENH264) &&
           !wfd_gst_element_present (ELEMENT_X264) &&
           (software || (!wfd_gst_element_present (ELEMENT_VAH264) &&
                         !wfd_gst_element_present (ELEMENT_VAAPIH264))))
        {
          gchar *missing[5] = { (gchar *) wfd_gst_elements[ELEMENT_OPENH264],
                                (gchar *) wfd_gst_elements[ELEMENT_X264],
                                software ? NULL : (gchar *) wfd_gst_elements[ELEMENT_VAH264],
                                (gchar *) wfd_gst_elements[ELEMENT_VAAPIH264],
                                NULL };
          *missing_video = (GStrv) g_strdupv (missing);
        }
      /* use missing_video for muxer as well (legacy reasons) */
      else if (!wfd_gst_element_present (ELEMENT_MPEGTS))
        {
          gchar *missing[2] = { (gchar *) wfd_gst_elements[ELEMENT_MPEGTS], NULL };
          *missing_video = (GStrv) g_strdupv (missing);
        }

      break;

    case PROFILE_HIGH_H264:
      if (!wfd_gst_element_present (ELEMENT_X264) &&
          (software || (!wfd_gst_element_present (ELEMENT_VAH264) &&
                        !wfd_gst_element_present (ELEMENT_VAAPIH264))))
        {
          gchar *missing[4] = { (gchar *) wfd_gst_elements[ELEMENT_X264],
                                software ? NULL : (gchar *) wfd_gst_elements[ELEMENT_VAH264],
                                (gchar *) wfd_gst_elements[ELEMENT_VAAPIH264],
                                NULL };
          *missing_video = (GStrv) g_strdupv (missing);
        }
      /* use missing_video for muxer as well (legacy reasons) */
      else if (!wfd_gst_element_present (ELEMENT_MPEGTS))
        {
          gchar *missing[2] = { (gchar *) wfd_gst_elements[ELEMENT_MPEGTS], NULL };
          *missing_video = (GStrv) g_strdupv (missing);
        }

      break;

    default:
      break;
    }

  if (!wfd_gst_element_present (ELEMENT_AAC_FDK) &&
      !wfd_gst_element_present (ELEMENT_AAC_AVENC) &&
      !wfd_gst_element_present (ELEMENT_AAC_FAAC))
    {
      gchar *missing[4] = { (gchar *) wfd_gst_elements[ELEMENT_AAC_FDK],
                            (gchar *) wfd_gst_elements[ELEMENT_AAC_AVENC],
                            (gchar *) wfd_gst_elements[ELEMENT_AAC_FAAC],
                            NULL };
      *missing_audio = (GStrv) g_strdupv (missing);
    }

  return FALSE;
}

static void
wfd_media_factory_init (WfdMediaFactory *self)
{
  GstRTSPMediaFactory *media_factory = GST_RTSP_MEDIA_FACTORY (self);

  gst_rtsp_media_factory_set_media_gtype (media_factory, WFD_TYPE_MEDIA);
  gst_rtsp_media_factory_set_suspend_mode (media_factory, GST_RTSP_SUSPEND_MODE_RESET);
  gst_rtsp_media_factory_set_buffer_size (media_factory, 65536);
}

/* Caps can advertise a compatible superset. Inspect profile_idc in the
 * emitted Annex B SPS as well, before offering the encoder to a peer. */
static gboolean
probe_sample (GstSample *sample, WfdH264ProfileFlags profile, const WfdResolution *mode)
{
  GstCaps *caps = gst_sample_get_caps (sample);
  GstBuffer *buffer = gst_sample_get_buffer (sample);
  GstMapInfo map = GST_MAP_INFO_INIT;
  gint width, height, num, den;
  gboolean valid = FALSE;

  if (!caps || !gst_caps_is_fixed (caps) || !buffer)
    return FALSE;
  const GstStructure *s = gst_caps_get_structure (caps, 0);
  if (!gst_structure_get_int (s, "width", &width) || width != mode->width ||
      !gst_structure_get_int (s, "height", &height) || height != mode->height ||
      !gst_structure_get_fraction (s, "framerate", &num, &den) ||
      num != (gint64) mode->refresh_rate * den ||
      !gst_buffer_map (buffer, &map, GST_MAP_READ))
    return FALSE;

  for (gsize i = 0; i + 4 < map.size; i++)
    if (map.data[i] == 0 && map.data[i + 1] == 0 && map.data[i + 2] == 1 &&
        (map.data[i + 3] & 0x1f) == 7)
      {
        valid = map.data[i + 4] == (profile == WFD_H264_PROFILE_HIGH ? 100 : 66);
        break;
      }
  gst_buffer_unmap (buffer, &map);
  return valid;
}

static gboolean
probe_encoder (WfdGstElement encoder, WfdH264ProfileFlags profile, const WfdResolution *mode)
{
  gboolean high = profile == WFD_H264_PROFILE_HIGH;
  const char *options;
  switch (encoder)
    {
    case ELEMENT_VAH264:
      options = high ? "cabac=false dct8x8=true" : "cabac=false dct8x8=false";
      break;
    case ELEMENT_VAAPIH264:
      options = high ? "cabac=false dct8x8=true max-bframes=0" : "cabac=false dct8x8=false max-bframes=0";
      break;
    case ELEMENT_X264:
      options = high ? "threads=1 tune=zerolatency speed-preset=ultrafast cabac=false dct8x8=true" :
                       "threads=1 tune=zerolatency speed-preset=ultrafast cabac=false dct8x8=false";
      break;
    case ELEMENT_OPENH264:
      options = "enable-frame-skip=false";
      break;
    default:
      return FALSE;
    }

  g_autofree char *description = g_strdup_printf (
    "videotestsrc num-buffers=1 pattern=black ! "
    "video/x-raw,format=%s,width=%d,height=%d,framerate=%d/1 ! %s %s ! "
    "video/x-h264,profile=%s ! h264parse config-interval=-1 disable-passthrough=true ! "
    "video/x-h264,stream-format=byte-stream,alignment=au ! fakesink name=result sync=false",
    encoder == ELEMENT_VAH264 || encoder == ELEMENT_VAAPIH264 ? "NV12" : "I420",
    mode->width, mode->height, mode->refresh_rate, wfd_gst_elements[encoder], options,
    high ? "high" : "(string){constrained-baseline,baseline}");
  g_autoptr(GError) error = NULL;
  g_autoptr(GstElement) pipeline = gst_parse_launch (description, &error);
  if (error || !GST_IS_PIPELINE (pipeline))
    return FALSE;
  g_autoptr(GstElement) sink = gst_bin_get_by_name (GST_BIN (pipeline), "result");
  g_autoptr(GstBus) bus = gst_element_get_bus (pipeline);
  g_autoptr(GstSample) sample = NULL;
  if (sink && bus && gst_element_set_state (pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE)
    {
      g_autoptr(GstMessage) message =
        gst_bus_timed_pop_filtered (bus, GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
      if (message && GST_MESSAGE_TYPE (message) == GST_MESSAGE_EOS)
        g_object_get (sink, "last-sample", &sample, NULL);
    }
  gst_element_set_state (pipeline, GST_STATE_NULL);
  return sample && probe_sample (sample, profile, mode);
}

const gchar *
wfd_media_factory_encoder_name (gint index)
{
  if (index < 0 || index >= (gint) G_N_ELEMENTS (wfd_media_factory_profiles))
    return NULL;
  return wfd_gst_elements[wfd_media_factory_profiles[index].video_encoder];
}

gint
wfd_media_factory_probe_profile (WfdH264ProfileFlags profile, const WfdResolution *mode)
{
  return wfd_media_factory_choose_encoder (profile, mode, FALSE, wfd_gst_element_present, probe_encoder);
}

gint
wfd_media_factory_probe_software (WfdH264ProfileFlags profile, const WfdResolution *mode)
{
  return wfd_media_factory_choose_encoder (profile, mode, TRUE, wfd_gst_element_present, probe_encoder);
}

gint
wfd_media_factory_choose_encoder (WfdH264ProfileFlags profile, const WfdResolution *mode,
                                  gboolean software, gboolean (*present) (WfdGstElement),
                                  WfdTryEncoder probe)
{
  if (!mode || mode->interlaced || mode->width < 2 || mode->height < 2 ||
      mode->width > 4096 || mode->height > 2160 || mode->width % 2 || mode->height % 2 ||
      mode->refresh_rate < 1 || mode->refresh_rate > 60 ||
      (profile != WFD_H264_PROFILE_HIGH && profile != WFD_H264_PROFILE_BASE))
    return -1;

  /* Profiles are ordered VA, legacy VA, x264, OpenH264. Keep the best
   * installed AAC option without re-probing video for each audio codec. */
  gboolean tried_va = software;
  for (guint i = 0; i < G_N_ELEMENTS (wfd_media_factory_profiles); i++)
    {
      const WfdMediaFactoryProfile *candidate = &wfd_media_factory_profiles[i];
      WfdGstElement encoder = candidate->video_encoder;
      gboolean va = is_va (encoder);
      if ((va && tried_va) ||
          !present (candidate->muxer) ||
          !present (candidate->audio_encoder) ||
          !present (encoder))
        continue;
      if (probe (encoder, profile, mode))
        return i;
      if (!va)
        break;
      tried_va = TRUE;
    }
  return -1;
}
