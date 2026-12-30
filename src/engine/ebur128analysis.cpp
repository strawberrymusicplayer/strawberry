/*
 * Strawberry Music Player
 * Copyright 2023 Roman Lebedev
 * Copyright 2023-2026, Jonas Kvinge <jonas@jkvinge.net>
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
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <optional>
#include <atomic>
#include <tuple>
#include <vector>
#include <memory>

#include <glib-object.h>
#include <glib.h>
#include <gst/gst.h>
#include <gst/audio/audio-channels.h>
#include <gst/app/gstappsink.h>
#include <gst/pbutils/pbutils.h>
#include <ebur128.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QString>
#include <QThread>
#include <QtGlobal>

#include "core/logging.h"
#include "core/signalchecker.h"
#include "engine/gstpadutils.h"
#include "engine/gstseekutils.h"
#include "engine/gstthreadtaskpool.h"

#include "ebur128analysis.h"

using namespace Qt::Literals::StringLiterals;
using std::unique_ptr;

namespace {

constexpr int kTimeoutSecs = 60;
constexpr int kSeekIntervalSecs = 2;

struct ebur128_state_deleter {
  void operator()(ebur128_state *p) const { ebur128_destroy(&p); };
};

struct GstSampleDeleter {
  void operator()(GstSample *s) const { gst_sample_unref(s); };
};

// Remap from the channels defined in SMPTE 2036-2-2008
// to the channels defined in ITU R-REC-BS 1770-4.
//
// As specified in ITU R-REC-BS 1770-4, TABLE 4,
// "Position-dependent weightings of the channels",
// if the nominal position of the speaker is:
// *     |Elevation (phi)| < 30deg
// * and 60deg <= |Azimuth (theta)| <= 120° (i.e. +-90deg +- 30deg)
// ... then the channel is weighted at +1.5 dB.
//
// ITU R-REC-BS 1770-4 upper and bottom position channels are at +-45deg,
// So only the middle-position channels are affected.
channel gst_channel_to_ebur_channel(GstAudioChannelPosition pos) {

  switch (pos) {
    case GST_AUDIO_CHANNEL_POSITION_NONE:
    case GST_AUDIO_CHANNEL_POSITION_INVALID:
    case GST_AUDIO_CHANNEL_POSITION_LFE1:
    case GST_AUDIO_CHANNEL_POSITION_LFE2:
      return EBUR128_UNUSED;

    case GST_AUDIO_CHANNEL_POSITION_MONO:
      return EBUR128_DUAL_MONO; // +6 dB

    case GST_AUDIO_CHANNEL_POSITION_SURROUND_LEFT:
      return EBUR128_LEFT_SURROUND;
    case GST_AUDIO_CHANNEL_POSITION_SURROUND_RIGHT:
      return EBUR128_RIGHT_SURROUND;

#if (GST_PLUGINS_BASE_VERSION_MAJOR > 1 || (GST_PLUGINS_BASE_VERSION_MAJOR == 1 && GST_PLUGINS_BASE_VERSION_MINOR >= 25))
    case GST_AUDIO_CHANNEL_POSITION_TOP_SURROUND_LEFT:
      return EBUR128_LEFT_SURROUND;
    case GST_AUDIO_CHANNEL_POSITION_TOP_SURROUND_RIGHT:
      return EBUR128_RIGHT_SURROUND;
#endif

    case GST_AUDIO_CHANNEL_POSITION_BOTTOM_FRONT_CENTER:
      return EBUR128_Bp000;

    case GST_AUDIO_CHANNEL_POSITION_BOTTOM_FRONT_LEFT:
      return EBUR128_Bm045;
    case GST_AUDIO_CHANNEL_POSITION_BOTTOM_FRONT_RIGHT:
      return EBUR128_Bp045;

    case GST_AUDIO_CHANNEL_POSITION_TOP_CENTER:
    case GST_AUDIO_CHANNEL_POSITION_TOP_FRONT_CENTER:
      return EBUR128_Up000;

    case GST_AUDIO_CHANNEL_POSITION_TOP_REAR_CENTER:
      return EBUR128_Up180;

    case GST_AUDIO_CHANNEL_POSITION_TOP_SIDE_LEFT:
      return EBUR128_Um090;
    case GST_AUDIO_CHANNEL_POSITION_TOP_SIDE_RIGHT:
      return EBUR128_Up090;

    case GST_AUDIO_CHANNEL_POSITION_TOP_FRONT_LEFT:
      return EBUR128_Um045;
    case GST_AUDIO_CHANNEL_POSITION_TOP_FRONT_RIGHT:
      return EBUR128_Up045;

    case GST_AUDIO_CHANNEL_POSITION_TOP_REAR_LEFT:
      return EBUR128_Um135;
    case GST_AUDIO_CHANNEL_POSITION_TOP_REAR_RIGHT:
      return EBUR128_Up135;

    case GST_AUDIO_CHANNEL_POSITION_FRONT_CENTER:
      return EBUR128_Mp000;

    case GST_AUDIO_CHANNEL_POSITION_REAR_CENTER:
      return EBUR128_Mp180;

    case GST_AUDIO_CHANNEL_POSITION_FRONT_LEFT:
      return EBUR128_Mm030;
    case GST_AUDIO_CHANNEL_POSITION_FRONT_RIGHT:
      return EBUR128_Mp030;

    case GST_AUDIO_CHANNEL_POSITION_FRONT_LEFT_OF_CENTER:
      return EBUR128_MmSC;
    case GST_AUDIO_CHANNEL_POSITION_FRONT_RIGHT_OF_CENTER:
      return EBUR128_MpSC;

    case GST_AUDIO_CHANNEL_POSITION_WIDE_LEFT:
      return EBUR128_Mm060; // +1.5 dB
    case GST_AUDIO_CHANNEL_POSITION_WIDE_RIGHT:
      return EBUR128_Mp060; // +1.5 dB

    case GST_AUDIO_CHANNEL_POSITION_SIDE_LEFT:
      return EBUR128_Mm090; // +1.5 dB
    case GST_AUDIO_CHANNEL_POSITION_SIDE_RIGHT:
      return EBUR128_Mp090; // +1.5 dB

    case GST_AUDIO_CHANNEL_POSITION_REAR_LEFT:
      return EBUR128_Mm110; // +1.5 dB
    case GST_AUDIO_CHANNEL_POSITION_REAR_RIGHT:
      return EBUR128_Mp110; // +1.5 dB
  }

  Q_UNREACHABLE();

}

struct FrameFormat {
  enum class DataFormat {
    S16,
    S32,
    FP32,
    FP64
  };

  int channels;
  guint64 channel_mask;
  int samplerate;
  DataFormat format;

  explicit FrameFormat(GstCaps *caps);
};

class EBUR128State {
 public:
  EBUR128State() = delete;
  EBUR128State(const EBUR128State&) = delete;
  EBUR128State(EBUR128State&&) = delete;

  EBUR128State &operator=(const EBUR128State&) = delete;
  EBUR128State &operator=(EBUR128State&&) = delete;

  explicit EBUR128State(const FrameFormat &_dsc);
  const FrameFormat dsc;

  int BytesPerFrame() const;
  void AddFrames(const char *data, size_t size);

  static std::optional<EBUR128Measures> Finalize(EBUR128State &&state);

 private:
  unique_ptr<ebur128_state, ebur128_state_deleter> st;
};

class EBUR128AnalysisImpl {
  EBUR128AnalysisImpl() = default;

 public:
  static std::optional<EBUR128Measures> Compute(const Song &song);

 private:
  GstElement *convert_element_ = nullptr;

  std::optional<EBUR128State> state;

  // The end of the section in the file, or zero or less to analyze to the end of the file.
  qint64 end_nanosec_ = 0;
  bool end_reached_ = false;

  // Monotonic time of the last buffer, set in the streaming thread, so the analysis only times out when decoding stops making progress, not when a long song takes long to decode.
  std::atomic<gint64> last_buffer_time_usec_{0};

  static void SeekToBeginning(GstElement *pipeline, const qint64 beginning_nanosec);
  static void NewPadCallback(GstElement *elt, GstPad *pad, gpointer data);
  static GstFlowReturn NewBufferCallback(GstAppSink *app_sink, gpointer self);
  size_t SizeBeforeEnd(GstSample *sample, const size_t size) const;
};

FrameFormat::FrameFormat(GstCaps *caps) : channels(0), channel_mask(0), samplerate(0) {

  GstStructure *structure = gst_caps_get_structure(caps, 0);
  QString format_str = QString::fromUtf8(gst_structure_get_string(structure, "format"));
  gst_structure_get_int(structure, "rate", &samplerate);
  gst_structure_get_int(structure, "channels", &channels);
  const GValue *value = gst_structure_get_value(structure, "channel-mask");
  if (value) {
    channel_mask = gst_value_get_bitmask(value);
  }

  if (format_str == "S16LE"_L1) {
    format = DataFormat::S16;
  }
  else if (format_str == "S32LE"_L1) {
    format = DataFormat::S32;
  }
  else if (format_str == "F32LE"_L1) {
    format = DataFormat::FP32;
  }
  else if (format_str == "F64LE"_L1) {
    format = DataFormat::FP64;
  }
  else {
    qLog(Error) << "EBUR128AnalysisImpl: got unexpected format " << format_str;
    Q_ASSERT(false && "Unexpected format. How did you get here?");
  }

}

bool operator==(const FrameFormat &lhs, const FrameFormat &rhs) {

  return std::tie(lhs.channels, lhs.channel_mask, lhs.samplerate, lhs.format) == std::tie(rhs.channels, rhs.channel_mask, rhs.samplerate, rhs.format);

}
bool operator!=(const FrameFormat &lhs, const FrameFormat &rhs) {

  return !(lhs == rhs);

}

EBUR128State::EBUR128State(const FrameFormat &_dsc) : dsc(_dsc) {

  st.reset(ebur128_init(static_cast<uint>(dsc.channels), static_cast<ulong>(dsc.samplerate), EBUR128_MODE_I | EBUR128_MODE_LRA));
  Q_ASSERT(st);

  std::vector<GstAudioChannelPosition> positions(static_cast<uint>(dsc.channels), GST_AUDIO_CHANNEL_POSITION_INVALID);
  gboolean success = gst_audio_channel_positions_from_mask(dsc.channels, dsc.channel_mask, positions.data());
  Q_ASSERT(success);

  // Propagate our knowledge of audio channel mapping to libebur128, doing so
  // is important because loudness measurement is channel-position dependent.
  for (int channel_number = 0; channel_number != dsc.channels; ++channel_number) {
    ebur128_set_channel(&*st, static_cast<uint>(channel_number), gst_channel_to_ebur_channel(positions[static_cast<uint>(channel_number)]));
  }

}

int EBUR128State::BytesPerFrame() const {

  int bytes_per_sample = -1;
  switch (dsc.format) {
    case FrameFormat::DataFormat::S16:
      bytes_per_sample = sizeof(int16_t);
      break;
    case FrameFormat::DataFormat::S32:
      bytes_per_sample = sizeof(int32_t);
      break;
    case FrameFormat::DataFormat::FP32:
      bytes_per_sample = sizeof(float);
      break;
    case FrameFormat::DataFormat::FP64:
      bytes_per_sample = sizeof(double);
      break;
  }

  return dsc.channels * bytes_per_sample;

}

void EBUR128State::AddFrames(const char *data, size_t size) {

  Q_ASSERT(st);

  const int bytes_per_frame = BytesPerFrame();
  Q_ASSERT(size % bytes_per_frame == 0);
  size_t num_frames = size / bytes_per_frame;

  int ebur_error = 0;
  switch (dsc.format) {
    case FrameFormat::DataFormat::S16:
      ebur_error = ebur128_add_frames_short(&*st, reinterpret_cast<const int16_t*>(data), num_frames);
      break;
    case FrameFormat::DataFormat::S32:
      ebur_error = ebur128_add_frames_int(&*st, reinterpret_cast<const int32_t*>(data), num_frames);
      break;
    case FrameFormat::DataFormat::FP32:
      ebur_error = ebur128_add_frames_float(&*st, reinterpret_cast<const float*>(data), num_frames);
      break;
    case FrameFormat::DataFormat::FP64:
      ebur_error = ebur128_add_frames_double(&*st, reinterpret_cast<const double*>(data), num_frames);
      break;
  }
  Q_ASSERT(ebur_error == EBUR128_SUCCESS);

}

// The loudness is negative infinity when nothing is louder than -70 LUFS, or when the song is shorter than 400 ms, then there is nothing to normalize.
std::optional<EBUR128Measures> EBUR128State::Finalize(EBUR128State &&state) {

  ebur128_state *ebur128 = &*state.st;

  EBUR128Measures result;

  double out = NAN;
  int ebur_error = ebur128_loudness_global(ebur128, &out);
  Q_ASSERT(ebur_error == EBUR128_SUCCESS);
  result.loudness_lufs = out;

  out = NAN;
  ebur_error = ebur128_loudness_range(ebur128, &out);
  Q_ASSERT(ebur_error == EBUR128_SUCCESS);
  result.range_lu = out;

  if (!std::isfinite(*result.loudness_lufs) || !std::isfinite(*result.range_lu)) {
    return std::nullopt;
  }

  return result;

}

// Waits until the pipeline is paused, and seeks to the beginning of the song.
// Loading an AIFF file sometimes stops when the parser starts before decodebin has linked it, decodebin hides that error, so the pipeline is never paused.
// The seek starts the parser again, so it's also tried while waiting, it's not accepted before the audio is linked.
// The seek has no stop position, since the FFmpeg decoders for Musepack and Monkey's Audio can fail with it, NewBufferCallback() ends the analysis instead.
void EBUR128AnalysisImpl::SeekToBeginning(GstElement *pipeline, const qint64 beginning_nanosec) {

  for (int i = 0; i < kTimeoutSecs / kSeekIntervalSecs; ++i) {
    const GstStateChangeReturn state_change = gst_element_get_state(pipeline, nullptr, nullptr, kSeekIntervalSecs * GST_SECOND);
    const bool seek_accepted = gst_element_seek(pipeline, 1.0, GST_FORMAT_TIME, GstSeekFlagsForPipeline(pipeline), GST_SEEK_TYPE_SET, beginning_nanosec * GST_NSECOND, GST_SEEK_TYPE_NONE, 0);
    if (seek_accepted || state_change != GST_STATE_CHANGE_ASYNC) return;
  }

}

void EBUR128AnalysisImpl::NewPadCallback(GstElement *elt, GstPad *pad, gpointer data) {

  Q_UNUSED(elt);

  EBUR128AnalysisImpl *me = reinterpret_cast<EBUR128AnalysisImpl*>(data);

  // Only link the audio, not pads for video or subtitles, which would otherwise replace the audio pad.
  if (!GstPadIsAudio(pad)) return;

  GstPad *const audiopad = gst_element_get_static_pad(me->convert_element_, "sink");
  if (!audiopad) return;

  if (GST_PAD_IS_LINKED(audiopad)) {
    qLog(Warning) << "audiopad is already linked, unlinking old pad";
    GstUnlinkSinkPad(audiopad);
  }

  gst_pad_link(pad, audiopad);
  gst_object_unref(audiopad);

}

// Returns how much of the buffer is before the end of the section.
size_t EBUR128AnalysisImpl::SizeBeforeEnd(GstSample *sample, const size_t size) const {

  const GstClockTime timestamp = GST_BUFFER_PTS(gst_sample_get_buffer(sample));
  if (end_nanosec_ <= 0 || !GST_CLOCK_TIME_IS_VALID(timestamp)) return size;

  const GstClockTime position = gst_segment_to_stream_time(gst_sample_get_segment(sample), GST_FORMAT_TIME, timestamp);
  if (!GST_CLOCK_TIME_IS_VALID(position)) return size;

  const GstClockTime end = static_cast<GstClockTime>(end_nanosec_);
  if (position >= end) return 0;

  const guint64 frames = gst_util_uint64_scale_round(end - position, static_cast<guint64>(state->dsc.samplerate), GST_SECOND);
  return static_cast<size_t>(std::min(static_cast<guint64>(size), frames * static_cast<guint64>(state->BytesPerFrame())));

}

// Adds the audio before the end of the section, and posts an application message when the end is reached, which ends the analysis.
// GST_FLOW_EOS is not returned, since the decoder is then drained, where the FFmpeg decoders for Musepack and Monkey's Audio can fail.
GstFlowReturn EBUR128AnalysisImpl::NewBufferCallback(GstAppSink *app_sink, gpointer self) {

  EBUR128AnalysisImpl *me = reinterpret_cast<EBUR128AnalysisImpl*>(self);

  unique_ptr<GstSample, GstSampleDeleter> sample(gst_app_sink_pull_sample(app_sink));
  if (!sample) return GST_FLOW_ERROR;

  // The rest of the file is ignored until the pipeline is stopped.
  if (me->end_reached_) return GST_FLOW_OK;

  const FrameFormat dsc(gst_sample_get_caps(&*sample));
  if (!me->state) {
    me->state.emplace(dsc);
  }
  else if (me->state->dsc != dsc) {
    return GST_FLOW_ERROR;
  }

  // Recorded when the buffer arrives, before processing it, so the time processing takes doesn't count as time without progress.
  me->last_buffer_time_usec_ = g_get_monotonic_time();

  GstBuffer *buffer = gst_sample_get_buffer(&*sample);
  if (buffer) {
    GstMapInfo map;
    if (gst_buffer_map(buffer, &map, GST_MAP_READ)) {
      const size_t size = me->SizeBeforeEnd(&*sample, map.size);
      if (size > 0) {
        me->state->AddFrames(reinterpret_cast<const char*>(map.data), size);
      }
      me->end_reached_ = size < map.size;
      gst_buffer_unmap(buffer, &map);
    }
  }

  if (me->end_reached_) {
    gst_element_post_message(GST_ELEMENT(app_sink), gst_message_new_application(GST_OBJECT(app_sink), gst_structure_new_empty("end-reached")));
  }

  return GST_FLOW_OK;

}

GstElement *CreateElement(const QString &factory_name, GstElement *bin) {

  GstElement *ret = gst_element_factory_make(factory_name.toLatin1().constData(), factory_name.toLatin1().constData());

  if (ret && bin) gst_bin_add(GST_BIN(bin), ret);

  if (!ret) {
    qLog(Warning) << "Couldn't create the gstreamer element" << factory_name;
  }

  return ret;

}

std::optional<EBUR128Measures> EBUR128AnalysisImpl::Compute(const Song &song) {

  EBUR128AnalysisImpl impl;

  GstElement *pipeline = gst_pipeline_new("pipeline");
  if (!pipeline) {
    return std::nullopt;
  }

  GstElement *src = CreateElement(u"filesrc"_s, pipeline);
  GstElement *decode = CreateElement(u"decodebin"_s, pipeline);
  GstElement *convert = CreateElement(u"audioconvert"_s, pipeline);
  GstElement *queue = CreateElement(u"queue2"_s, pipeline);
  GstElement *sink = CreateElement(u"appsink"_s, pipeline);

  if (!src || !decode || !convert || !queue || !sink) {
    gst_object_unref(pipeline);
    return std::nullopt;
  }

  impl.convert_element_ = convert;
  impl.end_nanosec_ = song.end_nanosec();

  // Connect the elements
  if (!gst_element_link_many(src, decode, nullptr)) {
    qLog(Error) << "Failed to link filesrc to decodebin.";
    gst_object_unref(pipeline);
    return std::nullopt;
  }

  GstCaps *caps = gst_caps_from_string("audio/x-raw, format = (string) { S16LE, S32LE, F32LE, F64LE }, layout = (string) interleaved");
  if (!caps) {
    qLog(Error) << "Failed to create caps for EBU R 128 analysis.";
    gst_object_unref(pipeline);
    return std::nullopt;
  }
  // Place a queue before the sink. It really does matter for performance.
  const bool convert_to_queue_linked = gst_element_link_filtered(convert, queue, caps);
  gst_caps_unref(caps);
  if (!convert_to_queue_linked) {
    qLog(Error) << "Failed to link audioconvert to queue2 with filter.";
    gst_object_unref(pipeline);
    return std::nullopt;
  }
  if (!gst_element_link_many(queue, sink, nullptr)) {
    qLog(Error) << "Failed to link queue2 to appsink.";
    gst_object_unref(pipeline);
    return std::nullopt;
  }

  // Allow the queue to contain up to 60s of audio. It is a magical number,
  // going higher does not appear to be beneficial for performance,
  // and while it can be lower, that generally restricts decoding parallelizm.
  g_object_set(G_OBJECT(queue), "max-size-time", 60 * GST_SECOND, nullptr);
  // And disable the default buffer and byte limits.
  g_object_set(G_OBJECT(queue), "max-size-buffers", 0, nullptr);
  g_object_set(G_OBJECT(queue), "max-size-bytes", 0, nullptr);

  GstAppSinkCallbacks callbacks;
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.new_sample = NewBufferCallback;
  gst_app_sink_set_callbacks(reinterpret_cast<GstAppSink*>(sink), &callbacks, &impl, nullptr);
  g_object_set(G_OBJECT(sink), "buffer-list", FALSE, nullptr);
  g_object_set(G_OBJECT(sink), "sync", FALSE, nullptr);
  g_object_set(G_OBJECT(sink), "emit-signals", TRUE, nullptr);

  // Disable in-appsink buffering, since we place a proper queue before it.
  g_object_set(G_OBJECT(sink), "max-buffers", 1, nullptr);

  // Set the filename
  g_object_set(src, "location", song.url().toLocalFile().toUtf8().constData(), nullptr);

  // Connect signals
  GstBus *bus = gst_pipeline_get_bus(GST_PIPELINE(pipeline));
  // The songs are analyzed in the collection watcher thread, which has the idle priority, so with older GLib the streaming threads need their own threads.
  gst_bus_set_sync_handler(bus, GstBackgroundTaskPoolBusSyncHandler, nullptr, nullptr);
  CHECKED_GCONNECT(decode, "pad-added", &NewPadCallback, &impl);

  // Play only the specified song!
  gst_element_set_state(pipeline, GST_STATE_PAUSED);
  SeekToBeginning(pipeline, song.beginning_nanosec());

  QElapsedTimer time;
  time.start();

  // Start playing, the time without progress is counted from here until the first buffer.
  impl.last_buffer_time_usec_ = g_get_monotonic_time();
  gst_element_set_state(pipeline, GST_STATE_PLAYING);

  // Wait until EOS, the end of the section or error, as long as decoding makes progress, so long songs on slow storage are still analyzed.
  bool hadError = false;
  GstMessage *msg = nullptr;
  while (true) {
    // Only wait for what remains of the timeout since the last buffer, so it times out the same time after the last buffer, however the buffers arrived.
    const gint64 remaining_usec = (kTimeoutSecs * G_USEC_PER_SEC) - (g_get_monotonic_time() - impl.last_buffer_time_usec_);
    if (remaining_usec <= 0) break;
    msg = gst_bus_timed_pop_filtered(bus, static_cast<GstClockTime>(remaining_usec) * GST_USECOND, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR | GST_MESSAGE_APPLICATION));
    if (msg) break;
  }
  if (!msg) {
    // The song is not completely analyzed, so the result would be wrong.
    hadError = true;
    qLog(Error) << "Timed out processing" << song.url() << "after" << kTimeoutSecs << "seconds without progress";
  }
  else {
    if (msg->type == GST_MESSAGE_ERROR) {
      hadError = true;
      // Report error
      GError *error = nullptr;
      gchar *debugs = nullptr;
      gst_message_parse_error(msg, &error, &debugs);
      if (error) {
        QString message = QString::fromUtf8(error->message);
        g_error_free(error);
        qLog(Debug) << "Error processing " << song.url() << ":" << message;
      }
      g_free(debugs);
    }
    gst_message_unref(msg);
  }

  const qint64 decode_time = time.restart();

  // Stop the pipeline before using the state, this waits for the streaming threads, which still add frames to it after a timeout.
  gst_element_set_state(pipeline, GST_STATE_NULL);

  std::optional<EBUR128Measures> result;
  if (!hadError && impl.state) {
    // Generate loudness characteristics from sampled data.
    result = EBUR128State::Finalize(std::move(impl.state.value()));

    if (!result) {
      qLog(Debug) << "The loudness of" << song.url() << "can't be measured, it's too short or too quiet";
    }

    const qint64 finalize_time = time.elapsed();

    qLog(Debug) << "Decode time:" << decode_time << "Finalization time:" << finalize_time;
  }

  // Cleanup
  gst_object_unref(bus);
  gst_object_unref(pipeline);

  return result;

}

}  // namespace

// Performs an EBU R 128 analysis on the given song.
// Returns `std::nullopt` if the analysis fails.
//
// This method is blocking, so you want to call it in another thread.
std::optional<EBUR128Measures> EBUR128Analysis::Compute(const Song &song) {

  Q_ASSERT(QThread::currentThread() != qApp->thread());

  return EBUR128AnalysisImpl::Compute(song);

}
