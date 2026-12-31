/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <gst/gst.h>
#include "nd-dummy-provider.h"
#include "wfd/wfd-media-factory.h"
#include "nd-dummy-wfd-sink.h"
#include "framing.h"

static void
add_branch (GstElement *pipeline, NdSink *sink, gboolean audio)
{
  g_autoptr(GstElement) source = NULL;
  g_autoptr(GstCaps) caps = gst_caps_from_string (audio ?
    "audio/x-raw,rate=48000,channels=2" :
    "video/x-raw,width=640,height=360,framerate=30/1");
  GstElement *target = gst_element_factory_make ("fakesink", audio ? "audio" : "video");

  g_signal_emit_by_name (sink, audio ? "create-audio-source" : "create-source", &source);
  g_assert_nonnull (source);
  g_assert_nonnull (target);
  g_assert_cmpstr (GST_OBJECT_NAME (gst_element_get_factory (source)), ==,
                   audio ? "audiotestsrc" : "videotestsrc");
  if (audio)
    {
      gdouble volume = 0;
      g_object_get (source, "volume", &volume, NULL);
      g_assert_cmpfloat (volume, >, 0);
      g_assert_cmpfloat (volume, <=, 0.03);
    }
  g_object_set (source, "num-buffers", 3, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, target, NULL);
  g_assert_true (gst_element_link_filtered (source, target, caps));
}

static void
test_revoked (void)
{
  g_autoptr(WfdMediaFactory) factory = wfd_media_factory_new ();
  g_assert_null (wfd_media_factory_create_element (GST_RTSP_MEDIA_FACTORY (factory), NULL));
}

static void
test_pattern (void)
{
  g_autoptr(NdDummyProvider) provider = nd_dummy_provider_new_pattern ();
  g_autoptr(GList) sinks = nd_provider_get_sinks (ND_PROVIDER (provider));

  g_assert_cmpuint (g_list_length (sinks), ==, 1);
  g_assert_true (ND_IS_DUMMY_WFD_SINK (sinks->data));
  for (guint n = 0; n < 2; n++)
    {
      g_autoptr(GstElement) pipeline = gst_pipeline_new (NULL);
      g_autoptr(GstBus) bus = gst_element_get_bus (pipeline);
      g_autoptr(GstMessage) message = NULL;

      add_branch (pipeline, sinks->data, FALSE);
      add_branch (pipeline, sinks->data, TRUE);
      g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
      message = gst_bus_timed_pop_filtered (bus, 5 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
      g_assert_nonnull (message);
      g_assert_cmpint (GST_MESSAGE_TYPE (message), ==, GST_MESSAGE_EOS);
      for (guint i = 0; i < 2; i++)
        {
          g_autoptr(GstElement) target = gst_bin_get_by_name (GST_BIN (pipeline), i ? "audio" : "video");
          g_autoptr(GstSample) sample = NULL;
          g_object_get (target, "last-sample", &sample, NULL);
          g_assert_nonnull (sample);
          g_assert_true (GST_BUFFER_PTS_IS_VALID (gst_sample_get_buffer (sample)));
        }
      g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_NULL), ==, GST_STATE_CHANGE_SUCCESS);
    }
}

static GstElement *
pattern_source (GObject *factory, gpointer fill)
{
  GstElement *source = gst_element_factory_make ("videotestsrc", NULL);
  g_assert_nonnull (source);
  if (fill)
    g_object_set_data (G_OBJECT (source), "nd-fill", GINT_TO_POINTER (1));
  return g_object_ref_sink (source);
}

static void
check_crop (GstBin *bin, gboolean fill)
{
  g_autoptr(GstElement) crop = gst_bin_get_by_name (bin, "wfd-fill-crop");
  if (!fill)
    {
      g_assert_null (crop);
      return;
    }
  g_assert_nonnull (crop);
  g_assert_cmpstr (GST_OBJECT_NAME (gst_element_get_factory (crop)), ==, "aspectratiocrop");
  GValue ratio = G_VALUE_INIT;
  g_object_get_property (G_OBJECT (crop), "aspect-ratio", &ratio);
  g_assert_cmpint (gst_value_get_fraction_numerator (&ratio), ==, 16);
  g_assert_cmpint (gst_value_get_fraction_denominator (&ratio), ==, 9);
  g_value_unset (&ratio);
}

static void
test_fill (void)
{
  for (int fill = 0; fill <= 1; fill++)
    {
      g_autoptr(WfdMediaFactory) factory = wfd_media_factory_new ();
      g_auto(GStrv) video = NULL;
      g_auto(GStrv) audio = NULL;
      g_autoptr(GstElement) bin = gst_bin_new (NULL);
      g_signal_connect (factory, "create-source", G_CALLBACK (pattern_source), GINT_TO_POINTER (fill));
      g_assert_true (wfd_media_factory_lookup_encoders (factory, PROFILE_BASE_H264, &video, &audio));
      g_assert_nonnull (wfd_media_factory_create_video_element (factory, GST_BIN (bin)));
      check_crop (GST_BIN (bin), fill);
      check_framing (GST_BIN (bin), "wfd", fill);
    }
}

static void
test_economy (void)
{
  const struct {
    guint32 cea, vesa, hh;
    gboolean economy;
    gint width, height, rate;
  } cases[] = {
    { 0xe1, 0, 0, FALSE, 1920, 1080, 30 },
    { 0xe1, 0, 0, TRUE, 1280, 720, 30 },
    { 0xc0, 0, 0, TRUE, 1280, 720, 60 },
    { 0x8400, 0, 0, TRUE, 1280, 720, 25 },
    { 0x14, 0, 0, TRUE, 0, 0, 0 },
    { 0x220, 0, 0, FALSE, 1280, 720, 30 },
    { 0x20, 0, 0, FALSE, 1280, 720, 30 },
    { 0x1000, 0, 0, FALSE, 1920, 1080, 25 },
    { 0x1000, 0, 0, TRUE, 1920, 1080, 25 },
    { 0x1120, 0, 0, FALSE, 1920, 1080, 25 },
    { 0x10000, 0, 0, FALSE, 1920, 1080, 24 },
    { 0x200, 0, 0, FALSE, 0, 0, 0 },
    { 0, 0, 0, FALSE, 0, 0, 0 },
    { 0x80, 0, 0, TRUE, 1920, 1080, 30 },
    { 0, 0, 0, TRUE, 0, 0, 0 },
    { 0x15, 0, 0, TRUE, 640, 480, 60 },
    { 0x80, 5, 0, TRUE, 800, 600, 30 },
    { 0x80, 1, 0x100, TRUE, 960, 540, 30 },
  };
  for (guint i = 0; i < G_N_ELEMENTS (cases); i++)
    {
      WfdVideoCodec codec = { .cea_sup = cases[i].cea, .vesa_sup = cases[i].vesa,
                              .hh_sup = cases[i].hh };
      g_autoptr(WfdResolution) mode = wfd_video_codec_select_resolution (&codec, cases[i].economy);
      if (!cases[i].width)
        {
          g_assert_null (mode);
          continue;
        }
      g_assert_nonnull (mode);
      g_assert_cmpint (mode->width, ==, cases[i].width);
      g_assert_cmpint (mode->height, ==, cases[i].height);
      g_assert_cmpint (mode->refresh_rate, ==, cases[i].rate);
      g_assert_false (mode->interlaced);
      if (cases[i].cea == 0x10000)
        {
          g_autofree gchar *desc = wfd_video_codec_get_descriptor_for_resolution (&codec, mode);
          g_assert_nonnull (strstr (desc, "00010000 00000000 00000000"));
        }
      if (i == 1)
        {
          g_autofree gchar *desc = wfd_video_codec_get_descriptor_for_resolution (&codec, mode);
          g_assert_nonnull (strstr (desc, "00000020 00000000 00000000"));
        }
    }
}

static void
test_multiple_codecs (void)
{
  g_autoptr(GPtrArray) codecs = g_ptr_array_new ();
  g_autoptr(WfdVideoCodec) base = wfd_video_codec_new ();
  g_autoptr(WfdVideoCodec) high = wfd_video_codec_new ();
  base->profile = WFD_H264_PROFILE_BASE;
  high->profile = WFD_H264_PROFILE_HIGH;
  high->cea_sup = 1u << 5; /* 720p30 */
  g_ptr_array_add (codecs, base);
  g_ptr_array_add (codecs, high);

  for (guint i = 0; i < 4; i++)
    {
      base->cea_sup = i == 0 ? 1u << 9 : 1u << 7; /* 1080i60 or 1080p30 */
      if (i == 3)
        base->cea_sup |= 1u << 5;
      g_autoptr(WfdVideoCodec) selected = NULL;
      g_autoptr(WfdResolution) mode = wfd_video_codec_select_mode (
        codecs, WFD_H264_PROFILE_BASE, i >= 2, &selected);
      g_assert_true (selected == (i == 0 || i == 2 ? high : base));
      g_assert_nonnull (mode);
      g_assert_cmpint (mode->height, ==, i == 1 ? 1080 : 720);
    }
}

static struct {
  WfdH264ProfileFlags profile;
  WfdResolution mode;
} probes[8];
static guint n_probes;

static gint
baseline_720 (WfdH264ProfileFlags profile, const WfdResolution *mode)
{
  g_assert_false (mode->interlaced);
  g_assert_cmpuint (n_probes, <, G_N_ELEMENTS (probes));
  for (guint i = 0; i < n_probes; i++)
    g_assert_false (probes[i].profile == profile &&
                    probes[i].mode.width == mode->width &&
                    probes[i].mode.height == mode->height &&
                    probes[i].mode.refresh_rate == mode->refresh_rate);
  probes[n_probes].profile = profile;
  probes[n_probes++].mode = *mode;
  return profile == WFD_H264_PROFILE_BASE && mode->width == 1280 &&
         mode->height == 720 && mode->refresh_rate == 30 ? 7 : -1;
}

static void
test_encoder_fallback (void)
{
  g_autoptr(GPtrArray) codecs = g_ptr_array_new ();
  g_autoptr(WfdVideoCodec) high = wfd_video_codec_new ();
  g_autoptr(WfdVideoCodec) base = wfd_video_codec_new ();
  high->profile = WFD_H264_PROFILE_HIGH;
  high->cea_sup = 1u << 5;
  g_ptr_array_add (codecs, high);
  g_ptr_array_add (codecs, high);

  /* A preferred Baseline encoder must not widen a High-only offer. */
  n_probes = 0;
  WfdVideoCodec *rejected = high;
  gint index = 99;
  g_assert_null (wfd_video_codec_select_encoder (codecs, WFD_H264_PROFILE_BASE, FALSE,
                                                 &rejected, baseline_720, &index));
  g_assert_null (rejected);
  g_assert_cmpint (index, ==, -1);
  g_assert_cmpuint (n_probes, ==, 1);
  g_assert_cmpint (probes[0].profile, ==, WFD_H264_PROFILE_HIGH);

  /* The same mode may be retried under a separately advertised profile. */
  base->profile = WFD_H264_PROFILE_BASE;
  base->cea_sup = (1u << 7) | (1u << 5);
  g_ptr_array_add (codecs, base);
  n_probes = 0;
  g_autoptr(WfdVideoCodec) selected = NULL;
  g_autoptr(WfdResolution) result = wfd_video_codec_select_encoder (
    codecs, WFD_H264_PROFILE_HIGH, FALSE, &selected, baseline_720, &index);
  g_assert_nonnull (result);
  g_assert_cmpuint (n_probes, ==, 3);
  g_assert_cmpint (probes[0].profile, ==, WFD_H264_PROFILE_HIGH);
  g_assert_cmpint (probes[1].mode.height, ==, 1080);
  g_assert_cmpint (result->height, ==, 720);
  g_assert_cmpint (result->width, ==, 1280);
  g_assert_cmpint (result->refresh_rate, ==, 30);
  g_assert_true (selected == base);
  g_assert_cmpint (index, ==, 7);

  g_ptr_array_set_size (codecs, 2);
  high->cea_sup = 0x1ffff;
  n_probes = 0;
  g_assert_null (wfd_video_codec_select_encoder (codecs, WFD_H264_PROFILE_HIGH, TRUE,
                                                 &rejected, baseline_720, &index));
  g_assert_cmpuint (n_probes, ==, 8);
  g_assert_null (rejected);
  g_assert_cmpint (index, ==, -1);
}

static guint va_lookups, va_attempts, software_attempts;
static WfdH264ProfileFlags expected_profile;

static gboolean
fake_present (WfdGstElement element)
{
  if (element == ELEMENT_VAH264 || element == ELEMENT_VAAPIH264)
    va_lookups++;
  return element != ELEMENT_AAC_FDK;
}

static gboolean
fake_encode (WfdGstElement encoder, WfdH264ProfileFlags profile, const WfdResolution *mode)
{
  g_assert_cmpint (profile, ==, expected_profile);
  g_assert_cmpint (mode->width, ==, 1280);
  if (encoder == ELEMENT_VAH264 || encoder == ELEMENT_VAAPIH264)
    {
      va_attempts++;
      return FALSE;
    }
  software_attempts++;
  return encoder == ELEMENT_X264;
}

static void
test_software_policy (void)
{
  WfdResolution mode = { 1280, 720, 30, FALSE };
  for (guint i = 0; i < 4; i++)
    {
      gboolean software = i & 1;
      expected_profile = (i & 2) ? WFD_H264_PROFILE_HIGH : WFD_H264_PROFILE_BASE;
      va_lookups = va_attempts = software_attempts = 0;
      gint index = wfd_media_factory_choose_encoder (expected_profile, &mode, software,
                                                     fake_present, fake_encode);
      g_assert_cmpint (index, >=, 0);
      g_assert_cmpstr (wfd_media_factory_encoder_name (index), ==, "x264enc");
      g_assert_cmpint (wfd_media_factory_profiles[index].audio_encoder, ==, ELEMENT_AAC_AVENC);
      g_assert_cmpuint (va_lookups, ==, software ? 0 : 1);
      g_assert_cmpuint (va_attempts, ==, software ? 0 : 1);
      g_assert_cmpuint (software_attempts, ==, 1);
    }
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/wfd/revoked", test_revoked);
  g_test_add_func ("/wfd/pattern", test_pattern);
  g_test_add_func ("/wfd/fill", test_fill);
  g_test_add_func ("/wfd/economy", test_economy);
  g_test_add_func ("/wfd/multiple-codecs", test_multiple_codecs);
  g_test_add_func ("/wfd/encoder-fallback", test_encoder_fallback);
  g_test_add_func ("/wfd/software-policy", test_software_policy);
  return g_test_run ();
}
