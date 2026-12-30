/*
 * Strawberry Music Player
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
 *
 * Strawberry is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Strawberry is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Strawberry.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#include <vector>

#include "gtest_include.h"

#include <glib.h>
#include <glib-object.h>
#include <gst/gst.h>

#include <QtGlobal>

#include "engine/gstfastspectrum.h"
#include "gststartup_test_utils.h"

// clazy:excludeall=non-pod-global-static,returning-void-expression

namespace {

constexpr int kRate = 44100;
constexpr guint kBands = 128;
constexpr gint16 kLoudSample = 20000;

struct TestAudio {
  gsize frames;
  gint16 sample;
  bool discont;
};

GstBuffer *CreateBuffer(const TestAudio &audio) {

  const std::vector<gint16> samples(audio.frames, audio.sample);
  GstBuffer *buffer = gst_buffer_new_allocate(nullptr, samples.size() * sizeof(gint16), nullptr);
  gst_buffer_fill(buffer, 0, samples.data(), samples.size() * sizeof(gint16));
  if (audio.discont) {
    GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DISCONT);
  }

  return buffer;

}

// Returns the sum of the magnitudes of each output of the element for the audio.
std::vector<double> RunFastSpectrum(const guint64 interval, const std::vector<TestAudio> &audio) {

  std::vector<double> outputs;

  GstElement *pipeline = gst_pipeline_new("pipeline");
  GstElement *source = gst_element_factory_make("appsrc", nullptr);
  GstElement *spectrum = gst_element_factory_make("strawberry-fastspectrum", nullptr);
  GstElement *sink = gst_element_factory_make("fakesink", nullptr);
  if (!source || !spectrum || !sink) {
    ADD_FAILURE() << "Could not create the elements.";
    return outputs;
  }

  GstCaps *caps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S16LE", "layout", G_TYPE_STRING, "interleaved", "channels", G_TYPE_INT, 1, "rate", G_TYPE_INT, kRate, nullptr);
  g_object_set(source, "caps", caps, "format", GST_FORMAT_TIME, nullptr);
  gst_caps_unref(caps);
  g_object_set(spectrum, "bands", kBands, "interval", interval, nullptr);

  // Called in the streaming thread, which is stopped before the outputs are read.
  reinterpret_cast<GstStrawberryFastSpectrum*>(spectrum)->output_callback = [&outputs](double *magnitudes, const int size) {
    double sum = 0.0;
    for (int i = 0; i < size; ++i) {
      sum += magnitudes[i];
    }
    outputs.push_back(sum);
  };

  gst_bin_add_many(GST_BIN(pipeline), source, spectrum, sink, nullptr);
  EXPECT_TRUE(gst_element_link_many(source, spectrum, sink, nullptr));
  gst_element_set_state(pipeline, GST_STATE_PLAYING);

  GstFlowReturn flow_return = GST_FLOW_OK;
  for (const TestAudio &test_audio : audio) {
    GstBuffer *buffer = CreateBuffer(test_audio);
    g_signal_emit_by_name(source, "push-buffer", buffer, &flow_return);
    EXPECT_EQ(GST_FLOW_OK, flow_return);
    gst_buffer_unref(buffer);
  }
  g_signal_emit_by_name(source, "end-of-stream", &flow_return);

  GstBus *bus = gst_element_get_bus(pipeline);
  GstMessage *msg = gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
  if (msg) {
    EXPECT_EQ(GST_MESSAGE_EOS, GST_MESSAGE_TYPE(msg));
    gst_message_unref(msg);
  }
  else {
    ADD_FAILURE() << "Timed out waiting for the end of the audio.";
  }
  gst_object_unref(bus);

  gst_element_set_state(pipeline, GST_STATE_NULL);
  gst_object_unref(pipeline);

  return outputs;

}

// Regression test: the magnitudes collected before a discontinuity, like after a seek, were part of the first output after it.
TEST(GstFastSpectrumTest, MagnitudesAreClearedOnDiscontinuity) {

  InitializeGStreamer();

  // The loud audio is long enough for the FFT, but shorter than the interval of 4410 frames.
  const std::vector<double> outputs = RunFastSpectrum(100 * GST_MSECOND, { { 2540, kLoudSample, false }, { 4410, 0, true } });

  ASSERT_EQ(1U, outputs.size());
  EXPECT_EQ(0.0, outputs.at(0));

}

// Regression test: with an interval shorter than the FFT, the audio from before a discontinuity was still used for the FFT after it.
TEST(GstFastSpectrumTest, AudioIsClearedOnDiscontinuity) {

  InitializeGStreamer();

  // The interval is 44 frames, and the FFT uses 254 frames.
  const std::vector<double> outputs = RunFastSpectrum(GST_MSECOND, { { 30, kLoudSample, false }, { 44, 0, true } });

  ASSERT_EQ(1U, outputs.size());
  EXPECT_EQ(0.0, outputs.at(0));

}

// Without a discontinuity, all the audio in the interval is used.
TEST(GstFastSpectrumTest, AudioIsKeptWithoutDiscontinuity) {

  InitializeGStreamer();

  const std::vector<double> outputs = RunFastSpectrum(100 * GST_MSECOND, { { 2540, kLoudSample, false }, { 1870, 0, false } });

  ASSERT_EQ(1U, outputs.size());
  EXPECT_GT(outputs.at(0), 0.0);

}

}  // namespace
