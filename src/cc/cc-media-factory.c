#include "../nd-crop-query.h"
#include "gnome-network-displays-config.h"
#include "cc-media-factory.h"

G_DEFINE_TYPE (CcMediaFactory, cc_media_factory, G_TYPE_OBJECT)

static const gchar * cc_gst_elements[ELEMENT_NONE + 1] = {
  [ELEMENT_VP8] = "vp8enc",
  [ELEMENT_X264] = "x264enc",
  [ELEMENT_VAH264] = "vah264enc",
  [ELEMENT_VAAPIH264] = "vaapih264enc",
  [ELEMENT_VIDEO_NONE] = NULL,

  [ELEMENT_AAC_FDK] = "fdkaacenc",
  [ELEMENT_AAC_AVENC] = "avenc_aac",
  [ELEMENT_AAC_FAAC] = "faac",
  [ELEMENT_VORBIS] = "vorbisenc",
  [ELEMENT_OPUS] = "opusenc",
  [ELEMENT_AUDIO_NONE] = NULL,

  [ELEMENT_WEBM] = "webmmux",
  [ELEMENT_MATROSKA] = "matroskamux",
  [ELEMENT_MP4] = "mp4mux",

  [ELEMENT_NONE] = NULL,
};

/* TODO: lookup if this is needed in Cc */
/*
   typedef struct
   {
   GstSegment *segment;
   } QOSData;
 */

enum {
  SIGNAL_CREATE_SOURCE,
  SIGNAL_CREATE_AUDIO_SOURCE,
  SIGNAL_END_STREAM,
  NR_SIGNALS,
};

static guint signals[NR_SIGNALS];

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

GstBin *
cc_media_factory_create_video_element (CcMediaFactory *self)
{
  g_autoptr(GstBin) bin = NULL;
  g_autoptr(GstCaps) caps = NULL;
  g_autoptr(GstElement) source = NULL;

  GstElement *scale;
  GstElement *sinkfilter;
  GstElement *convert;
  GstElement *queue_pre_encoder;
  GstElement *encoder;
  GstElement *parser = NULL;
  GstElement *codecfilter;
  GstElement *queue_post_encoder;

  gboolean success = TRUE;

  if (cc_media_factory_profiles[self->factory_profile].video_encoder == ELEMENT_VIDEO_NONE)
    return NULL;

  /* Test input, will be replaced by real source */
  g_signal_emit (self, signals[SIGNAL_CREATE_SOURCE], 0, &source);

  if (!source)
    return NULL;

  bin = GST_BIN (gst_bin_new ("cc-video-bin"));

  if (g_object_is_floating (source))
    gst_object_ref_sink (source);
  if (!gst_bin_add (bin, source))
    return NULL;

  GstElement *input = source;
  gboolean economy = g_object_get_data (G_OBJECT (source), "nd-economy") != NULL;
  gboolean cropped = FALSE;
  gboolean fill = g_object_get_data (G_OBJECT (source), "nd-fill") != NULL;
  if (fill)
    {
      GstElement *crop = make_in_bin (bin, "aspectratiocrop", "cc-fill-crop");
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

  scale = make_in_bin (bin, "videoscale", "cc-scale");
  if (!scale)
    return NULL;
  /* Integer crop rounding on odd dimensions must not reintroduce bars.
   * Keep letterboxing when the optional crop plugin is missing. */
  g_object_set (scale, "add-borders", !cropped, NULL);

  /* TODO: this is the initial config, change it once the info is
   * available from the source in gst bus events
   */
  caps = gst_caps_new_simple ("video/x-raw",
                              "framerate", GST_TYPE_FRACTION, 30, 1,
                              "width", G_TYPE_INT, economy ? 1280 : 1920,
                              "height", G_TYPE_INT, economy ? 720 : 1080,
                              NULL);
  /* Fix square pixels so videoscale letterboxes instead of signalling
   * a non-square display ratio that the receiver may ignore. */
  gst_caps_set_simple (caps, "pixel-aspect-ratio", GST_TYPE_FRACTION, 1, 1, NULL);
  sinkfilter = make_in_bin (bin, "capsfilter", "cc-sinkfilter");
  if (!sinkfilter)
    return NULL;
  g_object_set (sinkfilter,
                "caps", caps,
                NULL);
  g_clear_pointer (&caps, gst_caps_unref);

  convert = make_in_bin (bin, "videoconvert", "cc-videoconvert");
  if (!convert)
    return NULL;

  queue_pre_encoder = make_in_bin (bin, "queue", "cc-pre-encoder-queue");
  if (!queue_pre_encoder)
    return NULL;
  /* TODO: play with the queue max buffers */

  switch (cc_media_factory_profiles[self->factory_profile].video_encoder)
    {
    case ELEMENT_X264:
      encoder = make_in_bin (bin, "x264enc", "cc-video-encoder");
      if (!encoder)
        return NULL;
      gst_preset_load_preset (GST_PRESET (encoder), "Zero Latency");
      gst_preset_load_preset (GST_PRESET (encoder), "Profile High");
      g_object_set (encoder,
                    "ref", (guint) 2,
                    "key-int-max", (guint) 30,
                    "bframes", (guint) 0,
                    "dct8x8", TRUE,
                    "speed-preset", (guint) 1,
                    "tune", 0x00000004,
                    NULL);

      parser = make_in_bin (bin, "h264parse", "cc-h264parse");
      if (!parser)
        return NULL;
      caps = gst_caps_from_string ("video/x-h264,stream-format=avc,alignment=au,profile=(string){ high, constrained-high }");
      break;

    case ELEMENT_VAH264:
      encoder = make_in_bin (bin, "vah264enc", "cc-video-encoder");
      if (!encoder)
        return NULL;
      g_object_set (encoder,
                    "rate-control", 2,
                    "key-int-max", (guint) 30,
                    NULL);

      parser = make_in_bin (bin, "h264parse", "cc-h264parse");
      if (!parser)
        return NULL;
      caps = gst_caps_from_string ("video/x-h264,stream-format=avc,alignment=au,profile=(string){ high, constrained-high }");
      break;

    case ELEMENT_VAAPIH264:
      encoder = make_in_bin (bin, "vaapih264enc", "cc-video-encoder");
      if (!encoder)
        return NULL;
      g_object_set (encoder,
                    "prediction-type", 1,
                    "keyframe-period", (guint) 30,
                    "max-bframes", (guint) 0,
                    "rate-control", 2,
                    "compliance-mode", 0,
                    NULL);

      parser = make_in_bin (bin, "h264parse", "cc-h264parse");
      if (!parser)
        return NULL;
      caps = gst_caps_from_string ("video/x-h264,stream-format=avc,alignment=au,profile=(string){ high, constrained-high }");
      break;

    case ELEMENT_VP8:
      encoder = make_in_bin (bin, "vp8enc", "cc-video-encoder");
      if (!encoder)
        return NULL;

      /* Profile 0, no lookahead and at most one second between keyframes
       * at the negotiated 30 fps. */
      g_object_set (encoder,
                    "auto-alt-ref", FALSE,
                    "cpu-used", 8,
                    "threads", 2,
                    "end-usage", 1,
                    "keyframe-mode", 1,
                    "keyframe-max-dist", 30,
                    "target-bitrate", economy ? 1800000 : 3000000,
                    "deadline", (gint64) 1,
                    "lag-in-frames", 0,
                    "resize-allowed", FALSE,
                    NULL);
      caps = gst_caps_from_string ("video/x-vp8,profile=(string)0");
      break;

    default:
      return NULL;
    }

  if (parser)
    g_object_set (parser, "config-interval", -1, NULL);
  codecfilter = make_in_bin (bin, "capsfilter", "cc-codecfilter");
  if (!codecfilter)
    return NULL;
  g_object_set (codecfilter,
                "caps", caps,
                NULL);
  g_clear_pointer (&caps, gst_caps_unref);

  queue_post_encoder = make_in_bin (bin, "queue", "cc-post-encoder-queue");
  if (!queue_post_encoder)
    return NULL;

  success &= gst_element_link_many (input,
                                    scale,
                                    sinkfilter,
                                    convert,
                                    queue_pre_encoder,
                                    encoder,
                                    NULL);

  if (parser != NULL)
    {
      success &= gst_element_link_many (encoder,
                                        parser,
                                        codecfilter,
                                        queue_post_encoder,
                                        NULL);
    }
  else
    success &= gst_element_link_many (encoder,
                                      codecfilter,
                                      queue_post_encoder,
                                      NULL);

  success &= add_ghost_pad (GST_ELEMENT (bin), queue_post_encoder, "src");

  GST_DEBUG_BIN_TO_DOT_FILE (bin,
                             GST_DEBUG_GRAPH_SHOW_ALL,
                             "cc-video-encoder-bin");
  if (!success)
    return NULL;

  return (GstBin *) g_steal_pointer (&bin);
}

GstBin *
cc_media_factory_create_audio_element (CcMediaFactory *self)
{
  g_autoptr(GstElement) audio_source = NULL;
  g_autoptr(GstCaps) caps = NULL;
  g_autoptr(GstBin) bin = NULL;

  GstElement *audioencoder;
  GstElement *audioresample;
  GstElement *audioconvert;
  GstElement *queue_post_encoder;

  gboolean success = TRUE;

  if (cc_media_factory_profiles[self->factory_profile].audio_encoder == ELEMENT_AUDIO_NONE)
    return NULL;

  g_signal_emit (self, signals[SIGNAL_CREATE_AUDIO_SOURCE], 0, &audio_source);

  if (!audio_source)
    return NULL;

  bin = GST_BIN (gst_bin_new ("cc-audio-bin"));

  if (g_object_is_floating (audio_source))
    gst_object_ref_sink (audio_source);
  if (!gst_bin_add (bin, audio_source))
    return NULL;

  audioresample = make_in_bin (bin, "audioresample", "cc-audio-resample");
  if (!audioresample)
    return NULL;
  g_object_set (audioresample,
                "quality", (guint) 8, /* 10 is best */
                NULL);

  audioconvert = make_in_bin (bin, "audioconvert", "cc-audio-convert");
  if (!audioconvert)
    return NULL;

  switch (cc_media_factory_profiles[self->factory_profile].audio_encoder)
    {
    case ELEMENT_AAC_FDK:
      audioencoder = make_in_bin (bin, "fdkaacenc", "cc-audio-encoder");
      if (!audioencoder)
        return NULL;
      g_object_set (audioencoder,
                    "bitrate", (gint) 128000,
                    NULL);
      break;

    case ELEMENT_AAC_AVENC:
      audioencoder = make_in_bin (bin, "avenc_aac", "cc-audio-encoder");
      if (!audioencoder)
        return NULL;
      g_object_set (audioencoder,
                    "bitrate", (gint) 128000,
                    NULL);
      break;

    case ELEMENT_AAC_FAAC:
      audioencoder = make_in_bin (bin, "faac", "cc-audio-encoder");
      if (!audioencoder)
        return NULL;
      /* default bitrate is 128000 */
      break;

    case ELEMENT_VORBIS:
      audioencoder = make_in_bin (bin, "vorbisenc", "cc-audio-encoder");
      if (!audioencoder)
        return NULL;
      g_object_set (audioencoder,
                    "quality", (gfloat) 0.8,
                    NULL);
      break;

    case ELEMENT_OPUS:
      audioencoder = make_in_bin (bin, "opusenc", "cc-audio-encoder");
      if (!audioencoder)
        return NULL;
      g_object_set (audioencoder,
                    "bitrate", (gint) 128000,
                    "bitrate-type", (guint) 0, /* CBR */
                    NULL);
      break;

    default:
      return NULL;
    }

  queue_post_encoder = make_in_bin (bin, "queue", "cc-post-audio-encoder-queue");
  if (!queue_post_encoder)
    return NULL;

  /* no caps, we use the provided channels and rate */
  success &= gst_element_link_many (audio_source,
                                    audioresample,
                                    audioconvert,
                                    audioencoder,
                                    queue_post_encoder,
                                    NULL);

  success &= add_ghost_pad (GST_ELEMENT (bin), queue_post_encoder, "src");

  if (!success)
    {
      GST_DEBUG_BIN_TO_DOT_FILE (bin,
                                 GST_DEBUG_GRAPH_SHOW_ALL,
                                 "cc-audio-encoder-bin");
      return NULL;
    }

  return (GstBin *) g_steal_pointer (&bin);
}

static gboolean
cc_media_factory_create_element (CcMediaFactory *self)
{
  g_autoptr(GstBin) video_pipeline = NULL;
  g_autoptr(GstBin) audio_pipeline = NULL;

  GstBin *bin;

  GstElement *muxer;
  GstElement *queue_post_muxer;
  GstElement *multisocketsink;

  gboolean success = TRUE;

  bin = GST_BIN (self->pipeline);

  video_pipeline = cc_media_factory_create_video_element (self);
  /* A failed video source must not silently turn into an audio cast. */
  if (!video_pipeline && cc_media_factory_profiles[self->factory_profile].video_encoder != ELEMENT_VIDEO_NONE)
    return FALSE;
  if (video_pipeline != NULL)
    {
      gst_object_ref_sink (video_pipeline);
      if (!gst_bin_add (bin, GST_ELEMENT (video_pipeline)))
        return FALSE;
    }

  audio_pipeline = cc_media_factory_create_audio_element (self);
  if (audio_pipeline != NULL)
    {
      gst_object_ref_sink (audio_pipeline);
      if (!gst_bin_add (bin, GST_ELEMENT (audio_pipeline)))
        return FALSE;
    }

  if (video_pipeline == NULL && audio_pipeline == NULL)
    return FALSE;

  switch (cc_media_factory_profiles[self->factory_profile].muxer)
    {
    /* TODO: some muxer settings? */
    case ELEMENT_WEBM:
      muxer = make_in_bin (bin, "webmmux", "cc-muxer");
      if (!muxer)
        return FALSE;
      g_object_set (muxer,
                    "streamable", TRUE,
                    NULL);
      break;

    case ELEMENT_MATROSKA:
      muxer = make_in_bin (bin, "matroskamux", "cc-muxer");
      if (!muxer)
        return FALSE;
      g_object_set (muxer,
                    "streamable", TRUE,
                    NULL);
      break;

    case ELEMENT_MP4:
      muxer = make_in_bin (bin, "mp4mux", "cc-muxer");
      if (!muxer)
        return FALSE;
      g_object_set (muxer,
                    "streamable", TRUE,
                    NULL);
      break;

    default:
      return FALSE;
    }


  /* Start a new WebM/Matroska cluster at each keyframe. A reconnecting
   * decoder needs both the container header and an independent picture. */
  if (video_pipeline && cc_media_factory_profiles[self->factory_profile].muxer != ELEMENT_MP4)
    g_object_set (muxer, "min-cluster-duration", (gint64) 0, NULL);

  queue_post_muxer = make_in_bin (bin, "queue", "cc-queue-post-muxer");
  if (!queue_post_muxer)
    return FALSE;

  multisocketsink = make_in_bin (bin, "multisocketsink", "cc-multisocketsink");
  if (!multisocketsink)
    return FALSE;

  g_object_set (multisocketsink,
                "blocksize", (guint) 32768, /* 32 KiB */
                "burst-format", (guint) 4, /* buffers */
                "recover-policy", 3, /* most recent keyframe */
                "resend-streamheader", TRUE,
                "sync-method", video_pipeline ? 1 : 2, /* next video keyframe or latest audio */
                NULL);

  if (video_pipeline != NULL)
    success &= gst_element_link_pads (GST_ELEMENT (video_pipeline), "src", muxer, "video_%u");
  if (audio_pipeline != NULL)
    success &= gst_element_link_pads (GST_ELEMENT (audio_pipeline), "src", muxer, "audio_%u");

  success &= gst_element_link_many (muxer,
                                    queue_post_muxer,
                                    multisocketsink,
                                    NULL);

  GST_DEBUG_BIN_TO_DOT_FILE (bin,
                             GST_DEBUG_GRAPH_SHOW_ALL,
                             "nd-cc-bin");

  if (!success)
    return FALSE;

  return TRUE;
}

/* TODO: pipeline configuration */

gboolean
cc_media_factory_set_pipeline_state (CcMediaFactory *self, GstState state)
{
  GError *error;
  gboolean success;

  if (!self->pipeline)
    {
      g_warning ("CcMediaFactory: Pipeline state change requested when the pipeline is invalid, ignoring.");
      return FALSE;
    }

  success = gst_element_set_state (self->pipeline, state) != GST_STATE_CHANGE_FAILURE;

  if (!success)
    {
      error = g_error_new (CC_ERROR,
                           CC_ERROR_GST_PIPELINE_SET_STATE_FAILED,
                           "Unable to set the pipeline to %s state.",
                           gst_element_state_get_name (state));
      g_warning ("CcMediaFactory: Pipeline state change failure: %s", error->message);
      g_signal_emit_by_name (self, "end-stream", error);
      g_clear_error (&error);
      return FALSE;
    }

  return TRUE;
}

/* TODO: get media caps after starting it for a bit and configure the pipeline */
static void
cc_media_factory_gst_bus_message_cb (GstBus *bus, GstMessage *msg, CcMediaFactory *self)
{
  switch (GST_MESSAGE_TYPE (msg))
    {
    case GST_MESSAGE_STATE_CHANGED:
      {
        if (GST_MESSAGE_SRC (msg) != GST_OBJECT (self->pipeline))
          break;

        GstState old_state, new_state;
        gst_message_parse_state_changed (msg, &old_state, &new_state, NULL);

        g_debug ("CcMediaFactory: State changed: from %s to %s",
                 gst_element_state_get_name (old_state),
                 gst_element_state_get_name (new_state));

        break;
      }

    case GST_MESSAGE_EOS:
      cc_media_factory_clear_pipeline (self);
      g_signal_emit (self, signals[SIGNAL_END_STREAM], 0, NULL);
      break;

    case GST_MESSAGE_INFO:
    case GST_MESSAGE_WARNING:
    case GST_MESSAGE_ERROR:
      {
        /* GStreamer debug strings can include complete media URLs. */
        g_debug ("CcMediaFactory: pipeline message %s", GST_MESSAGE_TYPE_NAME (msg));
        if (GST_MESSAGE_TYPE (msg) == GST_MESSAGE_ERROR)
          {
            g_autoptr(GError) error = g_error_new_literal (CC_ERROR, CC_ERROR_GST_PIPELINE_FAULT,
                                                           "Cast media pipeline failed");
            cc_media_factory_clear_pipeline (self);
            g_signal_emit_by_name (self, "end-stream", error);
          }
        break;
      }

    case GST_MESSAGE_REQUEST_STATE:
      {
        GstState requested_state;
        gst_message_parse_request_state (msg, &requested_state);

        g_debug ("CcMediaFactory: State change to %s was requested by %s",
                 gst_element_state_get_name (requested_state),
                 GST_MESSAGE_SRC_NAME (msg));

        cc_media_factory_set_pipeline_state (self, requested_state);
        break;
      }

    case GST_MESSAGE_LATENCY:
      {
        g_debug ("CcMediaFactory: Redistributing latency");
        gst_bin_recalculate_latency (GST_BIN (self->pipeline));
        break;
      }

    default:
      break;
    }
}

gboolean
cc_media_factory_create_pipeline (CcMediaFactory *self)
{
  GstBus *bus;

  self->pipeline = gst_pipeline_new ("nd-cc-pipeline");
  if (!cc_media_factory_create_element (self))
    {
      gst_clear_object (&self->pipeline);
      return FALSE;
    }

  bus = gst_element_get_bus (self->pipeline);
  gst_bus_add_signal_watch (bus);
  g_signal_connect_object (bus, "message",
                           G_CALLBACK (cc_media_factory_gst_bus_message_cb),
                           self, 0);
  gst_object_unref (bus);

  return cc_media_factory_set_pipeline_state (self, GST_STATE_READY);
}

CcMediaFactory *
cc_media_factory_new (void)
{
  return g_object_new (CC_TYPE_MEDIA_FACTORY, NULL);
}

void
cc_media_factory_clear_pipeline (CcMediaFactory *self)
{
  g_autoptr(GstElement) pipeline = g_steal_pointer (&self->pipeline);
  if (!pipeline)
    return;
  g_autoptr(GstBus) bus = gst_element_get_bus (pipeline);
  g_signal_handlers_disconnect_by_data (bus, self);
  gst_bus_remove_signal_watch (bus);
  gst_element_set_state (pipeline, GST_STATE_NULL);
}

static void
cc_media_factory_finalize (GObject *object)
{
  cc_media_factory_clear_pipeline (CC_MEDIA_FACTORY (object));
  G_OBJECT_CLASS (cc_media_factory_parent_class)->finalize (object);
}

static gboolean
cc_gst_element_present (CcGstElement element)
{
  g_autoptr(GstElementFactory) encoder_factory = NULL;

  /* -1 = not found
   *  0 = not checked
   *  1 = found
   */
  static gint8 found_elements[ELEMENT_NONE] = {0};

  if (element == ELEMENT_VIDEO_NONE || element == ELEMENT_AUDIO_NONE)
    return TRUE; /* is "nothing" found? yes! */

  if (found_elements[element] != 0)
    return found_elements[element] == 1;

  encoder_factory = gst_element_factory_find (cc_gst_elements[element]);

  if (encoder_factory != NULL)
    {
      g_debug ("CcMediaFactory: Found %s gst element.", cc_gst_elements[element]);
      found_elements[element] = 1;
      return TRUE;
    }

  found_elements[element] = -1;
  return FALSE;
}

static gint
cc_gst_media_profile_present (CcMediaProfile media_profile, gboolean software)
{
  gint factory_profile;

  g_debug ("CcMediaFactory: Checking profile %d", media_profile);

  if (media_profile < 0 || media_profile >= PROFILE_LAST)
    return -1;

  if (media_profile == PROFILE_HIGH_H264)
    {
      g_autoptr (GstElementFactory) parser = gst_element_factory_find ("h264parse");
      if (!parser)
        return -1;
    }

  for (factory_profile = 0; factory_profile < (sizeof (cc_media_factory_profiles) / sizeof (cc_media_factory_profiles[0])); ++factory_profile)
    {
      CcGstElement encoder = cc_media_factory_profiles[factory_profile].video_encoder;
      if (software && (encoder == ELEMENT_VAH264 || encoder == ELEMENT_VAAPIH264))
        continue;
      if (cc_media_factory_profiles[factory_profile].media_profile == media_profile &&
          cc_gst_element_present (cc_media_factory_profiles[factory_profile].video_encoder) &&
          cc_gst_element_present (cc_media_factory_profiles[factory_profile].audio_encoder) &&
          cc_gst_element_present (cc_media_factory_profiles[factory_profile].muxer))
        return factory_profile;
    }

  return -1;
}

gboolean
cc_media_factory_lookup_encoders (CcMediaFactory *self,
                                  CcMediaProfile  media_profile,
                                  GStrv          *missing_video,
                                  GStrv          *missing_audio)
{
  gint factory_profile;

  /* check for particular profile */
  if (media_profile != PROFILE_LAST)
    {
      factory_profile = cc_gst_media_profile_present (media_profile, FALSE);
      if (factory_profile == -1)
        goto missing_elements;

      self->factory_profile = factory_profile;
      return TRUE;
    }

  /* PROFILE_HIGH_H264 */
  if ((factory_profile = cc_gst_media_profile_present (PROFILE_HIGH_H264, FALSE)) != -1)
    {
      self->factory_profile = factory_profile;
      g_debug ("CcMediaFactory: Selected media profile PROFILE_HIGH_H264. Set factory profile to %d", factory_profile);
      return TRUE;
    }

  /* PROFILE_BASE_VP8 */
  if ((factory_profile = cc_gst_media_profile_present (PROFILE_BASE_VP8, FALSE)) != -1)
    {
      self->factory_profile = factory_profile;
      g_debug ("CcMediaFactory: Selected media profile PROFILE_BASE_VP8. Set factory profile to %d", factory_profile);
      return TRUE;
    }

  /* Only explicitly selected audio-only profiles may omit video.
   * Auto-selection for desktop casting requires a video encoder. */
  /* no usage profile found */
missing_elements:
  switch (media_profile)
    {
    case PROFILE_LAST:
    case PROFILE_HIGH_H264:
      if (!cc_gst_element_present (ELEMENT_X264))
        {
          gchar *missing[2] = { (gchar *) cc_gst_elements[ELEMENT_X264], NULL };
          *missing_video = (GStrv) g_strdupv (missing);
        }
      else if (!cc_gst_element_present (ELEMENT_MATROSKA))
        {
          gchar *missing[2] = { (gchar *) cc_gst_elements[ELEMENT_MATROSKA], NULL };
          *missing_video = (GStrv) g_strdupv (missing);
        }

      break;

    case PROFILE_BASE_VP8:
      if (!cc_gst_element_present (ELEMENT_VP8))
        {
          gchar *missing[2] = { (gchar *) cc_gst_elements[ELEMENT_VP8], NULL };
          *missing_video = (GStrv) g_strdupv (missing);
        }
      else if (!cc_gst_element_present (ELEMENT_WEBM))
        {
          gchar *missing[2] = { (gchar *) cc_gst_elements[ELEMENT_WEBM], NULL };
          *missing_video = (GStrv) g_strdupv (missing);
        }

      break;

    default:
      break;
    }

  if (!cc_gst_element_present (ELEMENT_VORBIS) &&
      !cc_gst_element_present (ELEMENT_OPUS) &&
      !cc_gst_element_present (ELEMENT_AAC_FDK))
    {
      gchar *missing[4] = { (gchar *) cc_gst_elements[ELEMENT_VORBIS],
                            (gchar *) cc_gst_elements[ELEMENT_OPUS],
                            (gchar *) cc_gst_elements[ELEMENT_AAC_FDK],
                            NULL };
      *missing_audio = (GStrv) g_strdupv (missing);
    }

  return FALSE;
}

static void
cc_media_factory_init (CcMediaFactory *self)
{
}

static void
cc_media_factory_class_init (CcMediaFactoryClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);

  signals[SIGNAL_CREATE_SOURCE] =
    g_signal_new ("create-source", CC_TYPE_MEDIA_FACTORY, G_SIGNAL_RUN_LAST,
                  0,
                  g_signal_accumulator_first_wins, NULL,
                  NULL,
                  GST_TYPE_ELEMENT, 0);

  signals[SIGNAL_CREATE_AUDIO_SOURCE] =
    g_signal_new ("create-audio-source", CC_TYPE_MEDIA_FACTORY, G_SIGNAL_RUN_LAST,
                  0,
                  g_signal_accumulator_first_wins, NULL,
                  NULL,
                  GST_TYPE_ELEMENT, 0);

  signals[SIGNAL_END_STREAM] =
    g_signal_new ("end-stream", CC_TYPE_MEDIA_FACTORY, G_SIGNAL_RUN_LAST,
                  0,
                  NULL, NULL, NULL,
                  G_TYPE_NONE,
                  1, G_TYPE_ERROR);

  object_class->finalize = cc_media_factory_finalize;
}

const gchar *
cc_media_factory_encoder_name (CcMediaFactory *self)
{
  return cc_gst_elements[cc_media_factory_profiles[self->factory_profile].video_encoder];
}

gboolean
cc_media_factory_is_hardware (CcMediaFactory *self)
{
  CcGstElement encoder = cc_media_factory_profiles[self->factory_profile].video_encoder;
  return encoder == ELEMENT_VAH264 || encoder == ELEMENT_VAAPIH264;
}

gboolean
cc_media_factory_select_software (CcMediaFactory *self, GStrv *missing_video, GStrv *missing_audio)
{
  gint index = cc_gst_media_profile_present (PROFILE_HIGH_H264, TRUE);
  if (index < 0)
    return cc_media_factory_lookup_encoders (self, PROFILE_BASE_VP8, missing_video, missing_audio);
  self->factory_profile = index;
  return TRUE;
}

static GstElement *
probe_source (CcMediaFactory *probe, gpointer data)
{
  GstElement *src = gst_element_factory_make ("videotestsrc", NULL);
  if (src)
    {
      g_object_set (src, "num-buffers", 1, "pattern", 2, NULL);
      g_object_set_data (G_OBJECT (src), "nd-economy", data);
    }
  return src;
}

/* Executed by a worker with a private factory. Never pull a portal frame,
 * create a socket or touch the session's real source to test the driver. */
gboolean
cc_media_factory_probe (gint index, gboolean economy)
{
  if (index < 0 || index >= (gint) G_N_ELEMENTS (cc_media_factory_profiles))
    return FALSE;
  g_autoptr(CcMediaFactory) probe = cc_media_factory_new ();
  probe->factory_profile = index;
  g_signal_connect (probe, "create-source", G_CALLBACK (probe_source), GINT_TO_POINTER (economy));
  g_autoptr(GstElement) pipeline = gst_pipeline_new (NULL);
  GstBin *video = cc_media_factory_create_video_element (probe);
  if (!video)
    return FALSE;
  if (!gst_bin_add (GST_BIN (pipeline), GST_ELEMENT (video)))
    {
      gst_object_unref (video);
      return FALSE;
    }
  GstElement *sink = make_in_bin (GST_BIN (pipeline), "fakesink", "probe-output");
  if (!sink || !gst_element_link (GST_ELEMENT (video), sink))
    return FALSE;
  g_object_set (sink, "sync", FALSE, NULL);
  g_autoptr(GstBus) bus = gst_element_get_bus (pipeline);
  g_autoptr(GstSample) sample = NULL;
  if (gst_element_set_state (pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE)
    {
      g_autoptr(GstMessage) message = gst_bus_timed_pop_filtered (bus, GST_SECOND,
                                                                  GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
      if (message && GST_MESSAGE_TYPE (message) == GST_MESSAGE_EOS)
        g_object_get (sink, "last-sample", &sample, NULL);
    }
  gst_element_set_state (pipeline, GST_STATE_NULL);
  return sample && gst_sample_get_buffer (sample) && gst_buffer_get_size (gst_sample_get_buffer (sample)) > 0;
}
