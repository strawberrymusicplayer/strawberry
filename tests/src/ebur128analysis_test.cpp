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

#include "config.h"

#include <cmath>
#include <cstdint>
#include <atomic>
#include <optional>

#include <gst/gst.h>

#include "gtest_include.h"

#include <QByteArray>
#include <QDataStream>
#include <QIODevice>
#include <QElapsedTimer>
#include <QScopedPointer>
#include <QString>
#include <QThread>
#include <QUrl>

#include "constants/timeconstants.h"
#include "core/song.h"
#include "engine/ebur128analysis.h"
#include "gststartup_test_utils.h"
#include "test_utils.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr int kSampleRate = 44100;
constexpr int kDurationSecs = 6;

// The loudness of the quiet and the loud parts of the songs, which are a tone of 1 kHz.
constexpr double kQuietLoudness = -39.0;
constexpr double kLoudLoudness = -19.0;

// A mono WAV file with a tone, which is quiet, except from 2 to 4 seconds.
QByteArray CreateWav() {

  QByteArray samples;
  QDataStream samples_stream(&samples, QIODevice::WriteOnly);
  samples_stream.setByteOrder(QDataStream::LittleEndian);
  for (int i = 0; i < kSampleRate * kDurationSecs; ++i) {
    const bool loud = i >= kSampleRate * 2 && i < kSampleRate * 4;
    const double amplitude = 32768.0 * std::pow(10.0, (loud ? kLoudLoudness : kQuietLoudness) / 20.0);
    samples_stream << static_cast<qint16>(std::lround(amplitude * std::sin(2.0 * 3.14159265358979 * 1000.0 * i / kSampleRate)));
  }

  QByteArray wav;
  QDataStream stream(&wav, QIODevice::WriteOnly);
  stream.setByteOrder(QDataStream::LittleEndian);
  stream.writeRawData("RIFF", 4);
  stream << static_cast<quint32>(36 + samples.size());
  stream.writeRawData("WAVEfmt ", 8);
  stream << static_cast<quint32>(16) << static_cast<quint16>(1) << static_cast<quint16>(1) << static_cast<quint32>(kSampleRate) << static_cast<quint32>(kSampleRate * 2) << static_cast<quint16>(2) << static_cast<quint16>(16);
  stream.writeRawData("data", 4);
  stream << static_cast<quint32>(samples.size());
  wav.append(samples);

  return wav;

}

bool HasMusepackDecoder() {

  for (const char *name : {"avdec_mpc8", "musepackdec"}) {
    if (GstElementFactory *factory = gst_element_factory_find(name)) {
      gst_object_unref(factory);
      return true;
    }
  }

  return false;

}

// Analyzes a section of the file in another thread, since it can't be used in the main thread, an end of -1 is the end of the file.
std::optional<double> Loudness(const QString &filename, const qint64 beginning_msec, const qint64 end_msec) {

  Song song(Song::Source::Collection);
  song.set_url(QUrl::fromLocalFile(filename));
  song.set_beginning_nanosec(beginning_msec * kNsecPerMsec);
  song.set_end_nanosec(end_msec < 0 ? -1 : end_msec * kNsecPerMsec);

  std::optional<EBUR128Measures> measures;
  const QScopedPointer<QThread> thread(QThread::create([&song, &measures]() { measures = EBUR128Analysis::Compute(song); }));
  thread->start();
  thread->wait();
  if (!measures) return std::nullopt;

  return measures->loudness_lufs;

}

void ExpectLoudness(const double expected, const std::optional<double> &loudness, const double tolerance) {

  ASSERT_TRUE(loudness.has_value());
  EXPECT_NEAR(expected, *loudness, tolerance);

}

// Drops the audio until the pipeline is flushed by a seek.
GstPadProbeReturn DropUntilFlushed(GstPad *pad, GstPadProbeInfo *info, gpointer data) {

  Q_UNUSED(pad)
  Q_UNUSED(data)

  if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) return GST_PAD_PROBE_DROP;

  switch (GST_EVENT_TYPE(GST_PAD_PROBE_INFO_EVENT(info))) {
    case GST_EVENT_FLUSH_STOP:
      return GST_PAD_PROBE_REMOVE;
    case GST_EVENT_EOS:
      return GST_PAD_PROBE_DROP;
    default:
      return GST_PAD_PROBE_OK;
  }

}

gboolean StallWavParser(GSignalInvocationHint *hint, const guint n_param_values, const GValue *param_values, gpointer data) {

  Q_UNUSED(hint)
  Q_UNUSED(n_param_values)

  GstElement *element = GST_ELEMENT(g_value_get_object(&param_values[1]));
  GstElementFactory *factory = gst_element_get_factory(element);
  if (factory && qstrcmp(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)), "wavparse") == 0) {
    if (GstPad *pad = gst_element_get_static_pad(element, "src")) {
      gst_pad_add_probe(pad, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH), DropUntilFlushed, nullptr, nullptr);
      gst_object_unref(pad);
      ++*static_cast<std::atomic<int>*>(data);
    }
  }

  return TRUE;

}

TEST(EBUR128AnalysisTest, OnlyTheSectionIsAnalyzed) {

  InitializeGStreamer();

  const TemporaryDataFile file(u"wav"_s, CreateWav());

  ExpectLoudness(kQuietLoudness, Loudness(file.fileName(), 0, 2000), 0.2);
  ExpectLoudness(kLoudLoudness, Loudness(file.fileName(), 2000, 4000), 0.2);
  ExpectLoudness(kQuietLoudness, Loudness(file.fileName(), 4000, 6000), 0.2);
  // The quiet parts are more than 10 LU below the loud part, so they don't count.
  ExpectLoudness(kLoudLoudness, Loudness(file.fileName(), 0, -1), 1.0);
  ExpectLoudness(kLoudLoudness, Loudness(file.fileName(), 0, 6000), 1.0);

}

// The end is not at the end of a buffer, and only 100 ms of the loud part would already change the loudness.
TEST(EBUR128AnalysisTest, SectionEndsInTheMiddleOfABuffer) {

  InitializeGStreamer();

  const TemporaryDataFile file(u"wav"_s, CreateWav());

  ExpectLoudness(kQuietLoudness, Loudness(file.fileName(), 0, 1999), 0.2);
  ExpectLoudness(kQuietLoudness, Loudness(file.fileName(), 7, 1983), 0.2);

}

TEST(EBUR128AnalysisTest, Musepack) {

  InitializeGStreamer();
  if (!HasMusepackDecoder()) GTEST_SKIP() << "No Musepack decoder";

  const TemporaryResource file(u":/audio/loudness.mpc"_s);

  const std::optional<double> loudness = Loudness(file.fileName(), 0, -1);
  ASSERT_TRUE(loudness.has_value());

  // Songs from the collection always have an end, which is the length of the file.
  ExpectLoudness(*loudness, Loudness(file.fileName(), 0, 4000), 0.5);

  // The first 2 seconds are quiet.
  ExpectLoudness(*loudness - 20.0, Loudness(file.fileName(), 0, 1900), 1.0);

}

// Regression test: the section was looked for by the bitrate, so the loud part was analyzed instead.
TEST(EBUR128AnalysisTest, SectionOfMp3WithVariableBitrate) {

  InitializeGStreamer();

  const TemporaryDataFile file(u"mp3"_s, CreateVariableBitrateMp3());

  const std::optional<double> loud_loudness = Loudness(file.fileName(), 0, -1);
  const std::optional<double> quiet_loudness = Loudness(file.fileName(), 0, 50000);
  ASSERT_TRUE(loud_loudness.has_value());
  ASSERT_TRUE(quiet_loudness.has_value());
  ASSERT_LT(*quiet_loudness, *loud_loudness - 20.0);

  ExpectLoudness(*quiet_loudness, Loudness(file.fileName(), 110000, 130000), 0.5);
  ExpectLoudness(*loud_loudness, Loudness(file.fileName(), 70000, 90000), 0.5);

}

// Regression test: loading an AIFF file sometimes stopped without an error, and the analysis then waited for 60 seconds before the seek, which starts it again.
TEST(EBUR128AnalysisTest, SeeksWhenLoadingStops) {

  InitializeGStreamer();

  const TemporaryDataFile file(u"wav"_s, CreateWav());

  std::atomic<int> stalled = 0;
  const guint signal_id = g_signal_lookup("element-added", GST_TYPE_BIN);
  const gulong hook_id = g_signal_add_emission_hook(signal_id, 0, StallWavParser, &stalled, nullptr);

  QElapsedTimer timer;
  timer.start();
  const std::optional<double> loudness = Loudness(file.fileName(), 2000, 4000);
  const qint64 elapsed = timer.elapsed();

  g_signal_remove_emission_hook(signal_id, hook_id);

  EXPECT_EQ(1, stalled.load());
  ExpectLoudness(kLoudLoudness, loudness, 0.2);
  EXPECT_LT(elapsed, 30000);

}

}  // namespace
