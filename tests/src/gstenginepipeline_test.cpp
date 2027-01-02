/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <gst/gst.h>
#include <gst/audio/audio.h>
#include <gst/pbutils/pbutils.h>

#include <taglib/fileref.h>
#include <taglib/tpropertymap.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <initializer_list>
#include <utility>

#include <QtGlobal>

#ifndef Q_OS_WIN32
#  include <unistd.h>
#  include <csignal>
#  include <thread>
#endif

#include "gtest_include.h"

#include <QByteArray>
#include <QString>
#include <QTest>
#include <QUrl>
#include <QVariant>
#include <QCoreApplication>
#include <QDataStream>
#include <QElapsedTimer>
#include <QFile>
#include <QList>
#include <QMutex>
#include <QMutexLocker>
#include <QTemporaryFile>
#include <QThread>
#include <QTimeLine>
#include <QEasingCurve>
#include <QtEndian>

#include "constants/timeconstants.h"
#include "gststartup_test_utils.h"
#include "engine/gstenginepipeline.h"
#include "engine/gstbufferconsumer.h"

#include "test_utils.h"

using namespace Qt::Literals::StringLiterals;

// Declared at file scope so that GstEnginePipeline's "friend class GstEnginePipelineTest;" resolves to this class.
class GstEnginePipelineTest {
 public:
  static GstClockTime BufferRunningTime(GstPad *pad, const GstClockTime timestamp) { return GstEnginePipeline::BufferRunningTime(pad, timestamp); }
  // Waits until the GStreamer pipeline itself is in the state, without processing the bus messages, so the cached state in the GstEnginePipeline is not updated.
  static bool WaitForPipelineState(GstEnginePipeline &pipeline, const GstState state, const int timeout_msec = 10000) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeout_msec) {
      GstState current_state = GST_STATE_NULL;
      if (gst_element_get_state(pipeline.pipeline_, &current_state, nullptr, 100 * GST_MSECOND) == GST_STATE_CHANGE_SUCCESS && current_state == state) {
        return true;
      }
    }
    return false;
  }

  // Seeks while playing, pauses when the pipeline is about to go back to PLAYING, and returns the start time.
  static GstClockTime PauseBeforePlayingAfterSeek(GstEnginePipeline &pipeline, const qint64 nanosec) {
    // The pipeline can't go back to PLAYING while this is locked.
    GST_STATE_LOCK(pipeline.pipeline_);
    EXPECT_TRUE(pipeline.Seek(nanosec));
    GstState next_state = GST_STATE_VOID_PENDING;
    QElapsedTimer timer;
    timer.start();
    while (next_state != GST_STATE_PLAYING && timer.elapsed() < 10000) {
      QThread::msleep(1);
      GST_OBJECT_LOCK(pipeline.pipeline_);
      next_state = GST_STATE_NEXT(pipeline.pipeline_);
      GST_OBJECT_UNLOCK(pipeline.pipeline_);
    }
    EXPECT_EQ(GST_STATE_PLAYING, next_state);
    pipeline.SetPipelineState(GST_STATE_PAUSED);
    GST_STATE_UNLOCK(pipeline.pipeline_);
    return gst_element_get_start_time(pipeline.pipeline_);
  }

  // Plays for the duration, pauses, and returns the start time.
  static GstClockTime PlayAndPause(GstEnginePipeline &pipeline, const unsigned long duration_msec) {
    pipeline.SetPipelineState(GST_STATE_PLAYING);
    EXPECT_TRUE(WaitForPipelineState(pipeline, GST_STATE_PLAYING));
    QThread::msleep(duration_msec);
    pipeline.SetPipelineState(GST_STATE_PAUSED);
    return gst_element_get_start_time(pipeline.pipeline_);
  }

  // Removes a uridecodebin which is READY from playbin, like playbin does, and returns the state it has after that.
  static GstState RemoveSource(GstEnginePipeline &pipeline, const bool reset) {
    GstElement *uridecodebin = gst_element_factory_make("uridecodebin", nullptr);
    if (!uridecodebin) return GST_STATE_VOID_PENDING;
    gst_object_ref_sink(uridecodebin);
    gst_element_set_state(uridecodebin, GST_STATE_READY);
    gst_bin_add(GST_BIN(pipeline.pipeline_), uridecodebin);
    pipeline.next_uri_need_reset_ = reset;
    gst_bin_remove(GST_BIN(pipeline.pipeline_), uridecodebin);
    pipeline.next_uri_need_reset_ = false;
    GstState state = GST_STATE_VOID_PENDING;
    gst_element_get_state(uridecodebin, &state, nullptr, GST_SECOND);
    gst_element_set_state(uridecodebin, GST_STATE_NULL);
    gst_object_unref(uridecodebin);
    return state;
  }

  static void StartPlaybackAfterWarmup(GstEnginePipeline &pipeline) {
    pipeline.StartPlaybackAfterWarmup();
  }

  static void StartFader(GstEnginePipeline &pipeline, const qint64 duration_msec, const QTimeLine::Direction direction) {
    pipeline.StartFader(duration_msec * kNsecPerMsec, direction, QEasingCurve::Linear, false);
  }

  static double FaderVolume(const GstEnginePipeline &pipeline) {
    return pipeline.fader_volume_.load();
  }

  static double EqualizerPreampVolume(const GstEnginePipeline &pipeline) {
    gdouble volume = -1.0;
    g_object_get(G_OBJECT(pipeline.equalizer_preamp_), "volume", &volume, nullptr);
    return volume;
  }

  static GstState TargetState(const GstEnginePipeline &pipeline) {
    return pipeline.target_state_.load();
  }

  // Runs the current warm-up timer callback now.
  static void DeviceWarmupElapsed(GstEnginePipeline &pipeline) {
    pipeline.DeviceWarmupElapsed(pipeline.device_warmup_generation_.load());
  }

  // Sets whether the pipeline is buffering, like a buffering message from the queue does.
  static void SetBuffering(GstEnginePipeline &pipeline, const bool buffering) {
    pipeline.buffering_ = buffering;
  }

  // Collects every MetadataFound bundle emitted by pipeline in metadata.
  // Keep metadata alive until this connection is disconnected, normally when pipeline is destroyed.
  static void CaptureMetadata(GstEnginePipeline &pipeline, QList<EngineMetadata> &metadata) {
    QObject::connect(&pipeline, &GstEnginePipeline::MetadataFound, &pipeline, [&metadata](const int pipeline_id, const EngineMetadata &bundle) {
      Q_UNUSED(pipeline_id)
      metadata.append(bundle);
    });
  }

  // Builds and synchronously dispatches a synthetic GST_MESSAGE_TAG containing strings and, when nonnegative, bitrate.
  // String values are UTF-8 encoded, bitrate is in bits per second, zero is included, and a negative value omits the bitrate tag.
  // The message takes ownership of its tag list and is unreferenced after dispatch.
  static void DispatchTags(GstEnginePipeline &pipeline, const std::initializer_list<std::pair<const char *, QString>> &strings = {}, const int bitrate = -1) {
    GstTagList *tags = gst_tag_list_new_empty();
    for (const auto &[tag, value] : strings) {
      const QByteArray utf8 = value.toUtf8();
      gst_tag_list_add(tags, GST_TAG_MERGE_REPLACE, tag, utf8.isNull() ? "" : utf8.constData(), nullptr);
    }
    if (bitrate >= 0) gst_tag_list_add(tags, GST_TAG_MERGE_REPLACE, GST_TAG_BITRATE, static_cast<guint>(bitrate), nullptr);

    // gst_message_new_tag() takes ownership of the tag list; HandleBusMessage() does not own the message.
    GstMessage *message = gst_message_new_tag(nullptr, tags);
    pipeline.HandleBusMessage(message);
    gst_message_unref(message);
  }

  // Dispatches and unreferences a synthetic GST_MESSAGE_STREAM_START to exercise stream transition and metadata-reset handling.
  // This calls the handler directly and does not start playback or create a real stream.
  static void DispatchStreamStart(GstEnginePipeline &pipeline) {
    GstMessage *message = gst_message_new_stream_start(nullptr);
    pipeline.HandleBusMessage(message);
    gst_message_unref(message);
  }

  // Dispatches the message GStreamer sends when there is no decoder for the caps.
  static void DispatchMissingDecoder(GstEnginePipeline &pipeline, const char *media_type) {
    GstElement *element = gst_bin_new(nullptr);
    gst_object_ref_sink(element);
    GstCaps *caps = gst_caps_new_empty_simple(media_type);
    GstMessage *message = gst_missing_decoder_message_new(element, caps);
    pipeline.HandleBusMessage(message);
    gst_message_unref(message);
    gst_caps_unref(caps);
    gst_object_unref(element);
  }

  // Dispatches the message GStreamer sends when nothing in the file can be played because a plugin is missing.
  static void DispatchMissingPluginError(GstEnginePipeline &pipeline) {
    GError *error = g_error_new_literal(GST_CORE_ERROR, GST_CORE_ERROR_MISSING_PLUGIN, "Your GStreamer installation is missing a plug-in.");
    GstMessage *message = gst_message_new_error(nullptr, error, nullptr);
    pipeline.HandleBusMessage(message);
    gst_message_unref(message);
    g_error_free(error);
  }

  // Dispatches a resource error from the element.
  static void DispatchResourceError(GstEnginePipeline &pipeline, GstElement *element) {
    GError *error = g_error_new_literal(GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_WRITE, "Resource error.");
    GstMessage *message = gst_message_new_error(GST_OBJECT(element), error, nullptr);
    pipeline.HandleBusMessage(message);
    gst_message_unref(message);
    g_error_free(error);
  }

  // Dispatches a message of the buffering queue with the percentage.
  static void DispatchBuffering(GstEnginePipeline &pipeline, const int percent) {
    GstMessage *message = gst_message_new_buffering(GST_OBJECT(pipeline.audioqueue_), percent);
    pipeline.HandleBusMessage(message);
    gst_message_unref(message);
  }

  // Dispatches the EOS message of the audio sink like when the pipeline forwards it.
  static void DispatchForwardedEos(GstEnginePipeline &pipeline) {
    GstMessage *eos_message = gst_message_new_eos(GST_OBJECT(pipeline.audiosink_));
    GstMessage *message = gst_message_new_element(GST_OBJECT(pipeline.pipeline_), gst_structure_new("GstBinForwarded", "message", GST_TYPE_MESSAGE, eos_message, nullptr));
    pipeline.HandleBusMessage(message);
    gst_message_unref(message);
    gst_message_unref(eos_message);
  }

  // Sets the prepared next URL, like the about-to-finish callback does.
  static void AboutToFinish(GstEnginePipeline &pipeline) {
    pipeline.about_to_finish_ = true;
    pipeline.SetNextUrl();
  }

  // Sets the next URL like when the current track is about to finish while it's playing.
  static void SetNextUrlWhenAboutToFinish(GstEnginePipeline &pipeline, const QUrl &url) {
    pipeline.current_state_ = GST_STATE_PLAYING;
    pipeline.PrepareNextUrl(url, url, url.toEncoded(), 0, 0, 0.0);
    AboutToFinish(pipeline);
  }

  // Dispatches the message playbin3 sends when the streams of a file are known.
  static void DispatchStreamCollection(GstEnginePipeline &pipeline, const GstStreamType stream_types) {
    GstStreamCollection *collection = gst_stream_collection_new(nullptr);
    for (const GstStreamType stream_type : {GST_STREAM_TYPE_VIDEO, GST_STREAM_TYPE_AUDIO}) {
      if (stream_types & stream_type) {
        gst_stream_collection_add_stream(collection, gst_stream_new(nullptr, nullptr, stream_type, GST_STREAM_FLAG_NONE));
      }
    }
    GstMessage *message = gst_message_new_stream_collection(nullptr, collection);
    pipeline.HandleBusMessage(message);
    gst_message_unref(message);
    gst_object_unref(collection);
  }

  static bool NextUriSet(const GstEnginePipeline &pipeline) { return pipeline.next_uri_set_.load(); }
  static GstElement *Pipeline(GstEnginePipeline &pipeline) { return pipeline.pipeline_; }
  static GstElement *AudioSink(GstEnginePipeline &pipeline) { return pipeline.audiosink_; }
  static GstElement *AudioBin(GstEnginePipeline &pipeline) { return pipeline.audiobin_; }
  // Sets the state of the audio sink without the rest of the pipeline, the sink doesn't wait for audio.
  static void SetAudioSinkState(GstEnginePipeline &pipeline, const GstState state) {
    g_object_set(G_OBJECT(pipeline.audiosink_), "async", FALSE, nullptr);
    gst_element_set_state(pipeline.audiosink_, state);
    pipeline.target_state_ = state;
  }
  // Stops the audio bin while the pipeline is still active, like playbin does when the next uri has no audio.
  static void StopAudioBin(GstEnginePipeline &pipeline) {
    gst_element_set_locked_state(pipeline.audiobin_, TRUE);
    gst_element_set_state(pipeline.audiobin_, GST_STATE_NULL);
  }
  static void SetTargetState(GstEnginePipeline &pipeline, const GstState state) { pipeline.target_state_ = state; }
  static GstElement *AudioQueue(GstEnginePipeline &pipeline) { return pipeline.audioqueue_; }

  static void SetPipelineActive(GstEnginePipeline &pipeline, const bool pipeline_active) {
    pipeline.pipeline_active_ = pipeline_active;
  }

  // Sets the current URLs reported with metadata while holding the pipeline's URL mutex.
  // This only prepares synthetic-test state and does not initialize the pipeline or start playback.
  static void SetCurrentUrls(GstEnginePipeline &pipeline, const QUrl &media_url, const QUrl &stream_url) {
    QMutexLocker lock(&pipeline.mutex_url_);
    pipeline.media_url_ = media_url;
    pipeline.stream_url_ = stream_url;
  }

  // Passes the buffer to the buffer probe, the pad has the format, layout and number of channels in its caps.
  static void ProbeAudioBuffer(GstEnginePipeline &pipeline, const char *format, const char *layout, const int channels, GstBuffer *buffer, const int rate = 44100) {
    GstPad *pad = gst_pad_new("src", GST_PAD_SRC);
    gst_pad_set_active(pad, TRUE);
    GstEvent *stream_start_event = gst_event_new_stream_start("test");
    gst_pad_store_sticky_event(pad, stream_start_event);
    gst_event_unref(stream_start_event);
    GstCaps *caps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, format, "layout", G_TYPE_STRING, layout, "channels", G_TYPE_INT, channels, "rate", G_TYPE_INT, rate, nullptr);
    GstEvent *caps_event = gst_event_new_caps(caps);
    gst_caps_unref(caps);
    gst_pad_store_sticky_event(pad, caps_event);
    gst_event_unref(caps_event);

    GstPadProbeInfo info {};
    info.type = GST_PAD_PROBE_TYPE_BUFFER;
    info.data = buffer;
    GstEnginePipeline::BufferProbeCallback(pad, &info, &pipeline);
    gst_pad_set_active(pad, FALSE);
    gst_object_unref(pad);
  }

  // Passes an S16LE buffer with the interleaved samples to the buffer probe.
  static void ProbeInt16Buffer(GstEnginePipeline &pipeline, const int channels, const QList<int16_t> &samples, const int rate = 44100) {
    const gsize size = static_cast<gsize>(samples.size()) * sizeof(int16_t);
    GstBuffer *buffer = gst_buffer_new_allocate(nullptr, size, nullptr);
    gst_buffer_fill(buffer, 0, samples.constData(), size);
    ProbeAudioBuffer(pipeline, "S16LE", "interleaved", channels, buffer, rate);
    gst_buffer_unref(buffer);
  }

  // Passes a buffer to the buffer probe, which has all the samples of the first channel, then the samples of the second channel and so on, with a gap after each channel.
  template <typename SampleType>
  static void ProbeNonInterleavedBuffer(GstEnginePipeline &pipeline, const GstAudioFormat format, const QList<QList<SampleType>> &channels) {
    const int frames = static_cast<int>(channels.first().size());
    const gsize channel_size = static_cast<gsize>(frames) * sizeof(SampleType);
    const gsize channel_distance = channel_size + 16;
    GstBuffer *buffer = gst_buffer_new_allocate(nullptr, channel_distance * static_cast<gsize>(channels.size()), nullptr);
    gst_buffer_memset(buffer, 0, 0x11, channel_distance * static_cast<gsize>(channels.size()));
    QList<gsize> offsets;
    for (const QList<SampleType> &samples : channels) {
      offsets << static_cast<gsize>(offsets.size()) * channel_distance;
      gst_buffer_fill(buffer, offsets.last(), samples.constData(), channel_size);
    }
    GstAudioInfo audio_info;
    gst_audio_info_set_format(&audio_info, format, 44100, static_cast<gint>(channels.size()), nullptr);
    audio_info.layout = GST_AUDIO_LAYOUT_NON_INTERLEAVED;
    gst_buffer_add_audio_meta(buffer, &audio_info, static_cast<gsize>(frames), offsets.data());
    ProbeAudioBuffer(pipeline, gst_audio_format_to_string(format), "non-interleaved", static_cast<int>(channels.size()), buffer);
    gst_buffer_unref(buffer);
  }

  static bool UsesPlaybin3(const GstEnginePipeline &pipeline) {
    return pipeline.playbin3_support_ && pipeline.playbin3_enabled_;
  }

  // Connects a handler to a signal of the playbin, the handler runs after the handler of the pipeline, which was connected first.
  // The pipeline doesn't disconnect it, so the data must be kept until the pipeline is deleted.
  static void ConnectPlaybinSignal(GstEnginePipeline &pipeline, const char *signal_name, GCallback callback, gpointer data) {
    g_signal_connect(G_OBJECT(pipeline.pipeline_), signal_name, callback, data);
  }

  // The fakesink output doesn't sync to the clock by default, so the stream is played right away instead of in real time.
  static void SyncAudioSink(GstEnginePipeline &pipeline) {
    g_object_set(G_OBJECT(pipeline.audiosink_), "sync", TRUE, nullptr);
  }

  static void SetSinkBufferTime(GstEnginePipeline &pipeline, const qint64 msec) {
    g_object_set(G_OBJECT(pipeline.audiosink_), "buffer-time", static_cast<gint64>(msec * 1000), nullptr);
  }

  static void SetupSource(GstEnginePipeline &pipeline, GstElement *source) {
    GstEnginePipeline::SourceSetupCallback(pipeline.pipeline_, source, &pipeline);
  }

  // Sets the next URL like when the current section is the last one which is played from the file, which has the length.
  static void SetNextUrlAfterSection(GstEnginePipeline &pipeline, const QUrl &url, const qint64 next_beginning_offset_nanosec, const qint64 end_offset_nanosec, const qint64 length_nanosec) {
    pipeline.end_offset_nanosec_ = end_offset_nanosec;
    pipeline.about_to_finish_length_nanosec_ = length_nanosec;
    pipeline.PrepareNextUrl(url, url, url.toEncoded(), next_beginning_offset_nanosec, 0, 0.0);
    pipeline.next_uri_set_ = true;
  }

  // Passes a buffer which ends at the time to the section end probe, returns true when the stream is held, since the track is ended.
  static bool SectionEndsWithBufferUntil(GstEnginePipeline &pipeline, const qint64 end_nanosec) {
    GstPad *pad = gst_pad_new("src", GST_PAD_SRC);
    GstBuffer *buffer = gst_buffer_new();
    GST_BUFFER_TIMESTAMP(buffer) = static_cast<GstClockTime>(end_nanosec) - 10 * GST_MSECOND;
    GST_BUFFER_DURATION(buffer) = 10 * GST_MSECOND;
    GstPadProbeInfo info {};
    info.type = GST_PAD_PROBE_TYPE_BUFFER;
    info.data = buffer;
    const GstPadProbeReturn result = GstEnginePipeline::SectionEndProbeCallback(pad, &info, &pipeline);
    gst_buffer_unref(buffer);
    gst_object_unref(pad);
    return result == GST_PAD_PROBE_OK;
  }

  // What the audio sink received since the start or the last seek.
  struct SinkStream {
    std::atomic<quint64> frames = 0;
    std::atomic<bool> eos = false;
  };

  static GstPadProbeReturn SinkStreamProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer data) {
    SinkStream *sink_stream = static_cast<SinkStream*>(data);
    if (info->type & GST_PAD_PROBE_TYPE_BUFFER) {
      GstBuffer *buffer = gst_pad_probe_info_get_buffer(info);
      GstAudioInfo audio_info;
      gst_audio_info_init(&audio_info);
      GstCaps *caps = gst_pad_get_current_caps(pad);
      if (caps && gst_audio_info_from_caps(&audio_info, caps)) {
        sink_stream->frames += gst_buffer_get_size(buffer) / static_cast<gsize>(GST_AUDIO_INFO_BPF(&audio_info));
      }
      if (caps) gst_caps_unref(caps);
    }
    else {
      GstEvent *event = gst_pad_probe_info_get_event(info);
      if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_STOP) {
        sink_stream->frames = 0;
        sink_stream->eos = false;
      }
      else if (GST_EVENT_TYPE(event) == GST_EVENT_EOS) {
        sink_stream->eos = true;
      }
    }
    return GST_PAD_PROBE_OK;
  }

  static void RepeatUriCallback(GstElement *playbin, gpointer data) {
    std::atomic<bool> *repeated = static_cast<std::atomic<bool>*>(data);
    if (repeated->exchange(true)) return;
    gchar *uri = nullptr;
    g_object_get(G_OBJECT(playbin), "current-uri", &uri, nullptr);
    g_object_set(G_OBJECT(playbin), "uri", uri, nullptr);
    g_free(uri);
  }

  // Plays the same URI again after the current stream.
  static void RepeatUriOnce(GstEnginePipeline &pipeline, std::atomic<bool> &repeated) {
    g_signal_connect(G_OBJECT(pipeline.pipeline_), "about-to-finish", G_CALLBACK(&RepeatUriCallback), &repeated);
  }

  // The timestamps of the audio which the audio sink received.
  struct SinkTimestamps {
    std::atomic<int> streams = 0;
    std::atomic<quint64> end = 0;
    std::atomic<quint64> max_difference = 0;
  };

  // Keeps the largest difference between the end of a buffer and the start of the next buffer in the same stream.
  static GstPadProbeReturn SinkTimestampsProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer data) {
    Q_UNUSED(pad)
    SinkTimestamps *timestamps = static_cast<SinkTimestamps*>(data);
    if (info->type & GST_PAD_PROBE_TYPE_BUFFER) {
      const GstBuffer *buffer = gst_pad_probe_info_get_buffer(info);
      const quint64 start = GST_BUFFER_PTS(buffer);
      const quint64 end = timestamps->end;
      timestamps->max_difference = std::max(timestamps->max_difference.load(), start > end ? start - end : end - start);
      timestamps->end = start + GST_BUFFER_DURATION(buffer);
    }
    else if (GST_EVENT_TYPE(gst_pad_probe_info_get_event(info)) == GST_EVENT_STREAM_START) {
      ++timestamps->streams;
      timestamps->end = 0;
    }
    return GST_PAD_PROBE_OK;
  }

  static void WatchSinkTimestamps(GstEnginePipeline &pipeline, SinkTimestamps &timestamps) {
    GstPad *pad = gst_element_get_static_pad(pipeline.audiosink_, "sink");
    ASSERT_TRUE(pad);
    gst_pad_add_probe(pad, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM), &SinkTimestampsProbeCallback, &timestamps, nullptr);
    gst_object_unref(pad);
  }

  static quint64 SinkRate(GstEnginePipeline &pipeline) {
    GstPad *pad = gst_element_get_static_pad(pipeline.audiosink_, "sink");
    if (!pad) return 0;
    GstAudioInfo audio_info;
    gst_audio_info_init(&audio_info);
    GstCaps *caps = gst_pad_get_current_caps(pad);
    const bool valid = caps && gst_audio_info_from_caps(&audio_info, caps);
    if (caps) gst_caps_unref(caps);
    gst_object_unref(pad);
    return valid ? static_cast<quint64>(GST_AUDIO_INFO_RATE(&audio_info)) : 0;
  }

  static void WatchSinkStream(GstEnginePipeline &pipeline, SinkStream &sink_stream) {
    GstPad *pad = gst_element_get_static_pad(pipeline.audiosink_, "sink");
    ASSERT_TRUE(pad);
    gst_pad_add_probe(pad, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH), &SinkStreamProbeCallback, &sink_stream, nullptr);
    gst_object_unref(pad);
  }

  // The frames which the audio sink received, by whether they are louder than the limit.
  struct SinkLevels {
    std::atomic<quint64> loud_frames = 0;
    std::atomic<quint64> quiet_frames = 0;
    std::atomic<quint64> loud_frames_after_quiet_frames = 0;
    std::atomic<double> min_level = 100.0;
    std::atomic<double> max_level = 0.0;
  };

  static constexpr double kLoudLevel = 0.1;

  static GstPadProbeReturn SinkLevelsProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer data) {
    SinkLevels *sink_levels = static_cast<SinkLevels*>(data);
    GstAudioInfo audio_info;
    gst_audio_info_init(&audio_info);
    GstCaps *caps = gst_pad_get_current_caps(pad);
    const bool audio_info_valid = caps && gst_audio_info_from_caps(&audio_info, caps);
    if (caps) gst_caps_unref(caps);
    GstMapInfo map_info;
    if (!audio_info_valid || !gst_buffer_map(gst_pad_probe_info_get_buffer(info), &map_info, GST_MAP_READ)) return GST_PAD_PROBE_OK;
    const gsize bytes_per_frame = static_cast<gsize>(GST_AUDIO_INFO_BPF(&audio_info));
    for (gsize pos = 0; pos + bytes_per_frame <= map_info.size; pos += bytes_per_frame) {
      double level = 0.0;
      if (GST_AUDIO_INFO_FORMAT(&audio_info) == GST_AUDIO_FORMAT_F64LE) {
        memcpy(&level, map_info.data + pos, sizeof(level));
      }
      else if (GST_AUDIO_INFO_FORMAT(&audio_info) == GST_AUDIO_FORMAT_F32LE) {
        float sample = 0.0F;
        memcpy(&sample, map_info.data + pos, sizeof(sample));
        level = static_cast<double>(sample);
      }
      sink_levels->min_level = std::min(sink_levels->min_level.load(), level);
      sink_levels->max_level = std::max(sink_levels->max_level.load(), level);
      if (level > kLoudLevel) {
        ++sink_levels->loud_frames;
        if (sink_levels->quiet_frames > 0) ++sink_levels->loud_frames_after_quiet_frames;
      }
      else {
        ++sink_levels->quiet_frames;
      }
    }
    gst_buffer_unmap(gst_pad_probe_info_get_buffer(info), &map_info);
    return GST_PAD_PROBE_OK;
  }

  static void WatchSinkLevels(GstEnginePipeline &pipeline, SinkLevels &sink_levels) {
    GstPad *pad = gst_element_get_static_pad(pipeline.audiosink_, "sink");
    ASSERT_TRUE(pad);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, &SinkLevelsProbeCallback, &sink_levels, nullptr);
    gst_object_unref(pad);
  }

  struct SinkSteps {
    double level = -1.0;
    double min_level = 1.0;
    double max_step = 0.0;
    quint64 frames = 0;
  };

  // Records the differences between the samples, of the first channel.
  static GstPadProbeReturn SinkStepsProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer data) {
    SinkSteps *sink_steps = static_cast<SinkSteps*>(data);
    GstAudioInfo audio_info;
    gst_audio_info_init(&audio_info);
    GstCaps *caps = gst_pad_get_current_caps(pad);
    const bool audio_info_valid = caps && gst_audio_info_from_caps(&audio_info, caps);
    if (caps) gst_caps_unref(caps);
    GstMapInfo map_info;
    if (!audio_info_valid || GST_AUDIO_INFO_FORMAT(&audio_info) != GST_AUDIO_FORMAT_S16LE || !gst_buffer_map(gst_pad_probe_info_get_buffer(info), &map_info, GST_MAP_READ)) return GST_PAD_PROBE_OK;
    const gsize bytes_per_frame = static_cast<gsize>(GST_AUDIO_INFO_BPF(&audio_info));
    for (gsize pos = 0; pos + bytes_per_frame <= map_info.size; pos += bytes_per_frame) {
      const double level = static_cast<double>(qFromLittleEndian<qint16>(map_info.data + pos)) / 32768.0;
      if (sink_steps->frames > 0) {
        sink_steps->max_step = std::max(sink_steps->max_step, std::abs(level - sink_steps->level));
      }
      sink_steps->level = level;
      sink_steps->min_level = std::min(sink_steps->min_level, level);
      ++sink_steps->frames;
    }
    gst_buffer_unmap(gst_pad_probe_info_get_buffer(info), &map_info);
    return GST_PAD_PROBE_OK;
  }

  // The steps are written from the streaming thread, so they are read after playback finished.
  static void WatchFaderSteps(GstEnginePipeline &pipeline, SinkSteps &sink_steps) {
    GstPad *pad = gst_element_get_static_pad(pipeline.volume_fading_, "src");
    ASSERT_TRUE(pad);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, &SinkStepsProbeCallback, &sink_steps, nullptr);
    gst_object_unref(pad);
  }

  static GstPadProbeReturn ReplayGainResultProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer data) {
    Q_UNUSED(info)
    QList<double> *gains = static_cast<QList<double>*>(data);
    GstElement *element = gst_pad_get_parent_element(pad);
    gdouble gain = 0.0;
    g_object_get(G_OBJECT(element), "result-gain", &gain, nullptr);
    gst_object_unref(element);
    if (gains->isEmpty() || !qFuzzyCompare(gains->constLast(), gain)) *gains << gain;
    return GST_PAD_PROBE_OK;
  }

  // Adds the gain for each buffer which is played with another ReplayGain than the last one, the list is written from the streaming thread, so it's read after playback finished.
  static void WatchReplayGain(GstEnginePipeline &pipeline, QList<double> &gains) {
    GstPad *pad = gst_element_get_static_pad(pipeline.rgvolume_, "src");
    ASSERT_TRUE(pad);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, &ReplayGainResultProbeCallback, &gains, nullptr);
    gst_object_unref(pad);
  }

  static void SetNextUrlCallback(GstElement *playbin, gpointer data) {
    Q_UNUSED(playbin)
    GstEnginePipeline *pipeline = static_cast<GstEnginePipeline*>(data);
    if (!pipeline->HasNextUrl()) return;
    // The time is measured, since each sleep takes longer on some systems, like about 20 ms on OpenBSD.
    QElapsedTimer timer;
    timer.start();
    while (pipeline->position() == 0 && timer.elapsed() < 2000) {
      QThread::msleep(5);
    }
    AboutToFinish(*pipeline);
  }

  // Short files are about to finish at the start, which the pipeline ignores, so the next URL is set here when playback started.
  static void SetNextUrlWhenAboutToFinishAtStart(GstEnginePipeline &pipeline) {
    g_signal_connect(G_OBJECT(pipeline.pipeline_), "about-to-finish", G_CALLBACK(&SetNextUrlCallback), &pipeline);
  }

  static QMutex *MutexNextUrl(GstEnginePipeline &pipeline) {
    return &pipeline.mutex_next_url_;
  }

  // Marks the current stream as about to finish, like the about-to-finish callback does, which ignores it at the start of the stream, where playbin3 can emit it for short files.
  static void SetAboutToFinish(GstEnginePipeline &pipeline) {
    pipeline.about_to_finish_ = true;
  }

  // Prepares next-track URLs and the GStreamer URI under the next-URL mutex, then marks the URI pending for stream-start promotion.
  // This simulates queued gapless state without preloading a pipeline or starting playback.
  static void SetNextUrlsAndMarkSet(GstEnginePipeline &pipeline, const QUrl &media_url, const QUrl &stream_url) {
    {
      QMutexLocker lock(&pipeline.mutex_next_url_);
      pipeline.next_media_url_ = media_url;
      pipeline.next_stream_url_ = stream_url;
      pipeline.next_gst_url_ = stream_url.toEncoded();
    }
    pipeline.next_uri_set_ = true;
  }
};

namespace {

// Processes Qt events, and the default GLib context, which receives the pipeline bus messages, Qt only processes it when it uses the GLib event dispatcher.
void ProcessEvents() {
  QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  while (g_main_context_iteration(nullptr, FALSE)) {}
}

// Processes events until the condition is true, returns false on timeout.
template <typename Condition>
bool WaitFor(Condition condition, const int timeout_msec = 10000) {
  QElapsedTimer timer;
  timer.start();
  while (!condition()) {
    if (timer.elapsed() > timeout_msec) return false;
    ProcessEvents();
  }
  return true;
}

// Processes events for the duration.
void ProcessEventsFor(const int duration_msec) {
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < duration_msec) {
    ProcessEvents();
  }
}

// Keeps the samples and the format of the last buffer, which the analyzer would get.
class TestBufferConsumer : public GstBufferConsumer {
 public:
  void ConsumeBuffer(GstBuffer *buffer, const int pipeline_id, const QString &format, const quint64 running_time) override {

    Q_UNUSED(pipeline_id)
    Q_UNUSED(running_time)

    format_ = format;
    samples_.clear();
    GstMapInfo map_info;
    if (gst_buffer_map(buffer, &map_info, GST_MAP_READ)) {
      samples_.resize(static_cast<qsizetype>(map_info.size / sizeof(int16_t)));
      memcpy(samples_.data(), map_info.data, static_cast<size_t>(samples_.size()) * sizeof(int16_t));
      gst_buffer_unmap(buffer, &map_info);
    }
    gst_buffer_unref(buffer);

  }

  QString format_;
  QList<int16_t> samples_;
};

class PeakBufferConsumer : public GstBufferConsumer {
 public:
  void ConsumeBuffer(GstBuffer *buffer, const int pipeline_id, const QString &format, const quint64 running_time) override {

    Q_UNUSED(pipeline_id)
    Q_UNUSED(format)
    Q_UNUSED(running_time)

    GstMapInfo map_info;
    if (gst_buffer_map(buffer, &map_info, GST_MAP_READ)) {
      for (gsize i = 0; i + sizeof(int16_t) <= map_info.size; i += sizeof(int16_t)) {
        int16_t sample = 0;
        memcpy(&sample, map_info.data + i, sizeof(int16_t));
        peak_ = std::max(peak_.load(), std::abs(static_cast<int>(sample)));
      }
      gst_buffer_unmap(buffer, &map_info);
    }
    gst_buffer_unref(buffer);

  }

  std::atomic<int> peak_ = 0;
};

TEST(GstEnginePipelineTest, PartialTagUpdatesPreserveMetadataAndExplicitTagsWin) {

  InitializeGStreamer();

  const QUrl media_url(u"https://example.test/media"_s);
  const QUrl stream_url(u"https://example.test/stream"_s);

  QList<EngineMetadata> forward_metadata;
  GstEnginePipeline forward_pipeline;
  GstEnginePipelineTest::SetCurrentUrls(forward_pipeline, media_url, stream_url);
  GstEnginePipelineTest::CaptureMetadata(forward_pipeline, forward_metadata);

  GstEnginePipelineTest::DispatchTags(forward_pipeline, {{GST_TAG_ARTIST, u"Explicit Artist"_s}, {GST_TAG_ALBUM, u"Explicit Album"_s}});
  GstEnginePipelineTest::DispatchTags(forward_pipeline, {{GST_TAG_TITLE, uR"({"title":"JSON Title","artist":"JSON Artist","album":"JSON Album"})"_s}});

  ASSERT_EQ(2, forward_metadata.size());
  EXPECT_EQ(u"JSON Title"_s, forward_metadata[1].title);
  EXPECT_EQ(u"Explicit Artist"_s, forward_metadata[1].artist);
  EXPECT_EQ(u"Explicit Album"_s, forward_metadata[1].album);
  EXPECT_EQ(EngineMetadata::Type::Current, forward_metadata[1].type);
  EXPECT_EQ(media_url, forward_metadata[1].media_url);
  EXPECT_EQ(stream_url, forward_metadata[1].stream_url);

  QList<EngineMetadata> reverse_metadata;
  GstEnginePipeline reverse_pipeline;
  GstEnginePipelineTest::SetCurrentUrls(reverse_pipeline, media_url, stream_url);
  GstEnginePipelineTest::CaptureMetadata(reverse_pipeline, reverse_metadata);

  GstEnginePipelineTest::DispatchTags(reverse_pipeline, {{GST_TAG_TITLE, uR"({"title":"JSON Title","artist":"JSON Artist","album":"JSON Album"})"_s}});
  GstEnginePipelineTest::DispatchTags(reverse_pipeline, {{GST_TAG_ARTIST, u"Explicit Artist"_s}, {GST_TAG_ALBUM, u"Explicit Album"_s}});
  GstEnginePipelineTest::DispatchTags(reverse_pipeline, {{GST_TAG_COMMENT, u"Station comment"_s}, {GST_TAG_LYRICS, u"Lyrics"_s}}, 128000);

  ASSERT_EQ(3, reverse_metadata.size());
  const EngineMetadata &metadata = reverse_metadata[2];
  EXPECT_EQ(u"JSON Title"_s, metadata.title);
  EXPECT_EQ(u"Explicit Artist"_s, metadata.artist);
  EXPECT_EQ(u"Explicit Album"_s, metadata.album);
  EXPECT_EQ(u"Station comment"_s, metadata.comment);
  EXPECT_EQ(u"Lyrics"_s, metadata.lyrics);
  EXPECT_EQ(128, metadata.variable_bitrate);
  EXPECT_EQ(-1, metadata.bitrate);
  EXPECT_EQ(EngineMetadata::Type::Current, metadata.type);
  EXPECT_EQ(media_url, metadata.media_url);
  EXPECT_EQ(stream_url, metadata.stream_url);

  GstEnginePipelineTest::DispatchTags(reverse_pipeline, {}, 192001);
  ASSERT_EQ(4, reverse_metadata.size());
  EXPECT_EQ(u"JSON Title"_s, reverse_metadata[3].title);
  EXPECT_EQ(u"Explicit Artist"_s, reverse_metadata[3].artist);
  EXPECT_EQ(u"Explicit Album"_s, reverse_metadata[3].album);
  EXPECT_EQ(u"Station comment"_s, reverse_metadata[3].comment);
  EXPECT_EQ(u"Lyrics"_s, reverse_metadata[3].lyrics);
  EXPECT_EQ(192, reverse_metadata[3].variable_bitrate);

  GstEnginePipelineTest::DispatchTags(reverse_pipeline, {}, 0);
  GstEnginePipelineTest::DispatchTags(reverse_pipeline);
  ASSERT_EQ(6, reverse_metadata.size());
  EXPECT_EQ(reverse_metadata[4].title, reverse_metadata[5].title);
  EXPECT_EQ(reverse_metadata[4].artist, reverse_metadata[5].artist);
  EXPECT_EQ(reverse_metadata[4].album, reverse_metadata[5].album);
  EXPECT_EQ(reverse_metadata[4].comment, reverse_metadata[5].comment);
  EXPECT_EQ(reverse_metadata[4].lyrics, reverse_metadata[5].lyrics);
  EXPECT_EQ(0, reverse_metadata[4].variable_bitrate);
  EXPECT_EQ(0, reverse_metadata[5].variable_bitrate);
  EXPECT_EQ(EngineMetadata::Type::Current, reverse_metadata[5].type);
  EXPECT_EQ(media_url, reverse_metadata[5].media_url);
  EXPECT_EQ(stream_url, reverse_metadata[5].stream_url);

}

TEST(GstEnginePipelineTest, ReplacedTitlesReparseJsonAndLegacyMetadata) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, uR"({"title":"First title","artist":"First artist","album":"First album"})"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, uR"({"title":"Second title","artist":"Second artist","album":"Second album"})"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"A - T - Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"B - U - Other"_s}});

  ASSERT_EQ(4, metadata.size());
  EXPECT_EQ(u"First title"_s, metadata[0].title);
  EXPECT_EQ(u"First artist"_s, metadata[0].artist);
  EXPECT_EQ(u"First album"_s, metadata[0].album);
  EXPECT_EQ(u"Second title"_s, metadata[1].title);
  EXPECT_EQ(u"Second artist"_s, metadata[1].artist);
  EXPECT_EQ(u"Second album"_s, metadata[1].album);
  EXPECT_EQ(u"T"_s, metadata[2].title);
  EXPECT_EQ(u"A"_s, metadata[2].artist);
  EXPECT_EQ(u"Album"_s, metadata[2].album);
  EXPECT_EQ(u"U"_s, metadata[3].title);
  EXPECT_EQ(u"B"_s, metadata[3].artist);
  EXPECT_EQ(u"Other"_s, metadata[3].album);

}

TEST(GstEnginePipelineTest, NewTitleDoesNotKeepPreviousArtistAndAlbum) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First title"_s}, {GST_TAG_ARTIST, u"First artist"_s}, {GST_TAG_ALBUM, u"First album"_s}});
  // The same title again, like with a bitrate update, keeps the artist and album.
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First title"_s}}, 128000);
  // A new title without artist and album is split again.
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second artist - Second title"_s}});
  // A new title with only an artist keeps the new artist, but not the previous album.
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First title"_s}, {GST_TAG_ARTIST, u"First artist"_s}, {GST_TAG_ALBUM, u"First album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Third title"_s}, {GST_TAG_ARTIST, u"Third artist"_s}});

  ASSERT_EQ(5, metadata.size());
  EXPECT_EQ(u"First title"_s, metadata[1].title);
  EXPECT_EQ(u"First artist"_s, metadata[1].artist);
  EXPECT_EQ(u"First album"_s, metadata[1].album);
  EXPECT_EQ(u"Second title"_s, metadata[2].title);
  EXPECT_EQ(u"Second artist"_s, metadata[2].artist);
  EXPECT_EQ(QString(), metadata[2].album);
  EXPECT_EQ(u"Third title"_s, metadata[4].title);
  EXPECT_EQ(u"Third artist"_s, metadata[4].artist);
  EXPECT_EQ(QString(), metadata[4].album);

}

// Regression test: when the artist and album of the next song came before its title, in a separate message, the title cleared them.
TEST(GstEnginePipelineTest, NewTitleKeepsArtistAndAlbumJustReceived) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ARTIST, u"First Artist"_s}, {GST_TAG_ALBUM, u"First Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"Second Artist"_s}, {GST_TAG_ALBUM, u"Second Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second"_s}});

  ASSERT_EQ(3, metadata.size());
  EXPECT_EQ(u"Second"_s, metadata[2].title);
  EXPECT_EQ(u"Second Artist"_s, metadata[2].artist);
  EXPECT_EQ(u"Second Album"_s, metadata[2].album);

}

// A received artist and album only belong to the next title.
TEST(GstEnginePipelineTest, ReceivedArtistAndAlbumAreOnlyKeptForOneTitle) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ARTIST, u"First Artist"_s}, {GST_TAG_ALBUM, u"First Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"Second Artist"_s}, {GST_TAG_ALBUM, u"Second Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Third"_s}});

  ASSERT_EQ(4, metadata.size());
  EXPECT_EQ(u"Third"_s, metadata[3].title);
  EXPECT_TRUE(metadata[3].artist.isEmpty());
  EXPECT_TRUE(metadata[3].album.isEmpty());

}

// An artist and album sent again for the current song are not those of the next song.
TEST(GstEnginePipelineTest, RepeatedArtistAndAlbumAreNotKeptForNewTitle) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ARTIST, u"First Artist"_s}, {GST_TAG_ALBUM, u"First Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"First Artist"_s}, {GST_TAG_ALBUM, u"First Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second"_s}});

  ASSERT_EQ(3, metadata.size());
  EXPECT_TRUE(metadata[2].artist.isEmpty());
  EXPECT_TRUE(metadata[2].album.isEmpty());

}

// An artist or album received after the title of a song belongs to that song.
TEST(GstEnginePipelineTest, ArtistAndAlbumAfterTitleAreNotKeptForNewTitle) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"First Artist"_s}, {GST_TAG_ALBUM, u"First Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second"_s}});

  ASSERT_EQ(3, metadata.size());
  EXPECT_EQ(u"Second"_s, metadata[2].title);
  EXPECT_TRUE(metadata[2].artist.isEmpty());
  EXPECT_TRUE(metadata[2].album.isEmpty());

}

// The artist and album of the next title are parsed from it when the artist and album received belong to the previous title.
TEST(GstEnginePipelineTest, ArtistAndAlbumAfterJsonTitleDoNotReplaceNextJsonTitle) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, uR"({"title":"First","artist":"First Artist","album":"First Album"})"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"First Artist"_s}, {GST_TAG_ALBUM, u"First Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, uR"({"title":"Second","artist":"Second Artist","album":"Second Album"})"_s}});

  ASSERT_EQ(3, metadata.size());
  EXPECT_EQ(u"Second"_s, metadata[2].title);
  EXPECT_EQ(u"Second Artist"_s, metadata[2].artist);
  EXPECT_EQ(u"Second Album"_s, metadata[2].album);

}

// An artist and album replacing those parsed from the current title belong to the next title.
TEST(GstEnginePipelineTest, ArtistAndAlbumReplacingJsonTitleValuesAreKeptForNewTitle) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, uR"({"title":"First","artist":"First Artist","album":"First Album"})"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"Second Artist"_s}, {GST_TAG_ALBUM, u"Second Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second"_s}});

  ASSERT_EQ(3, metadata.size());
  EXPECT_EQ(u"Second"_s, metadata[2].title);
  EXPECT_EQ(u"Second Artist"_s, metadata[2].artist);
  EXPECT_EQ(u"Second Album"_s, metadata[2].album);

}

// A title with an artist and album in it is still split when the artist and album of the song came before it.
TEST(GstEnginePipelineTest, NewTitleIsSplitWhenArtistAndAlbumAreKept) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"A - First - Album A"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"B"_s}, {GST_TAG_ALBUM, u"Album B"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"B - Second - Album B"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {}, 128000);
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"B - Second - Album B"_s}});

  ASSERT_EQ(5, metadata.size());
  EXPECT_EQ(u"Second"_s, metadata[2].title);
  EXPECT_EQ(u"B"_s, metadata[2].artist);
  EXPECT_EQ(u"Album B"_s, metadata[2].album);
  // Also for the messages after the title.
  EXPECT_EQ(u"Second"_s, metadata[3].title);
  EXPECT_EQ(u"B"_s, metadata[3].artist);
  EXPECT_EQ(u"Album B"_s, metadata[3].album);
  // Also for the same title again.
  EXPECT_EQ(u"Second"_s, metadata[4].title);

}

// The kept value wins over the one in the title, a value which wasn't kept comes from the title.
TEST(GstEnginePipelineTest, SplitTitleOnlyFillsInMissingValues) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"A - First - Album A"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"Kept"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"B - Second - Album B"_s}});

  ASSERT_EQ(3, metadata.size());
  EXPECT_EQ(u"Second"_s, metadata[2].title);
  EXPECT_EQ(u"Kept"_s, metadata[2].artist);
  EXPECT_EQ(u"Album B"_s, metadata[2].album);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"A - First - Album A"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ALBUM, u"Kept"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"B - Second - Album B"_s}});

  ASSERT_EQ(6, metadata.size());
  EXPECT_EQ(u"Second"_s, metadata[5].title);
  EXPECT_EQ(u"B"_s, metadata[5].artist);
  EXPECT_EQ(u"Kept"_s, metadata[5].album);

}

// A title sent together with an artist or album is the real title, so it's not split, as always.
TEST(GstEnginePipelineTest, TitleWithExplicitArtistOrAlbumIsNotSplit) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"A - First - Album A"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"B"_s}, {GST_TAG_ALBUM, u"Album B"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"C - Third"_s}, {GST_TAG_ARTIST, u"Explicit"_s}});

  ASSERT_EQ(3, metadata.size());
  EXPECT_EQ(u"C - Third"_s, metadata[2].title);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"A - First - Album A"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"B"_s}, {GST_TAG_ALBUM, u"Album B"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"D - Fourth"_s}, {GST_TAG_ALBUM, u"Explicit"_s}});

  ASSERT_EQ(6, metadata.size());
  EXPECT_EQ(u"D - Fourth"_s, metadata[5].title);

}

// An artist and album in separate messages are both kept, in either order, also when the first one stops the current title from being split.
TEST(GstEnginePipelineTest, ArtistAndAlbumInSeparateMessagesAreBothKept) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"A - First - Album A"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"B"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ALBUM, u"Album B"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second"_s}});

  ASSERT_EQ(4, metadata.size());
  EXPECT_EQ(u"Second"_s, metadata[3].title);
  EXPECT_EQ(u"B"_s, metadata[3].artist);
  EXPECT_EQ(u"Album B"_s, metadata[3].album);

  GstEnginePipeline reverse_pipeline;
  QList<EngineMetadata> reverse_metadata;
  GstEnginePipelineTest::CaptureMetadata(reverse_pipeline, reverse_metadata);

  GstEnginePipelineTest::DispatchTags(reverse_pipeline, {{GST_TAG_TITLE, u"A - First - Album A"_s}});
  GstEnginePipelineTest::DispatchTags(reverse_pipeline, {{GST_TAG_ALBUM, u"Album B"_s}});
  GstEnginePipelineTest::DispatchTags(reverse_pipeline, {{GST_TAG_ARTIST, u"B"_s}});
  GstEnginePipelineTest::DispatchTags(reverse_pipeline, {{GST_TAG_TITLE, u"Second"_s}});

  ASSERT_EQ(4, reverse_metadata.size());
  EXPECT_EQ(u"Second"_s, reverse_metadata[3].title);
  EXPECT_EQ(u"B"_s, reverse_metadata[3].artist);
  EXPECT_EQ(u"Album B"_s, reverse_metadata[3].album);

}

// The same title again doesn't lose what the current song's artist and album are, while the title can't be split.
TEST(GstEnginePipelineTest, RepeatedTitleKeepsCurrentSongComparison) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"A - First - Album A"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"B"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"A - First - Album A"_s}}, 128000);
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ALBUM, u"Album B"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second"_s}});

  ASSERT_EQ(5, metadata.size());
  EXPECT_EQ(u"B"_s, metadata[4].artist);
  EXPECT_EQ(u"Album B"_s, metadata[4].album);

}

// The same title again, like with a bitrate update, doesn't use up the artist and album received for the next title.
TEST(GstEnginePipelineTest, RepeatedTitleKeepsReceivedArtistAndAlbum) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ARTIST, u"First Artist"_s}, {GST_TAG_ALBUM, u"First Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"Second Artist"_s}, {GST_TAG_ALBUM, u"Second Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}}, 128000);
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second"_s}});

  ASSERT_EQ(4, metadata.size());
  EXPECT_EQ(u"Second"_s, metadata[3].title);
  EXPECT_EQ(u"Second Artist"_s, metadata[3].artist);
  EXPECT_EQ(u"Second Album"_s, metadata[3].album);

}

// The same title again with an artist or album says that value belongs to the current title.
TEST(GstEnginePipelineTest, RepeatedTitleWithArtistOrAlbumUsesUpOnlyThatValue) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ARTIST, u"First Artist"_s}, {GST_TAG_ALBUM, u"First Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"Received Artist"_s}, {GST_TAG_ALBUM, u"Received Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ARTIST, u"First Artist"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second"_s}});

  ASSERT_EQ(4, metadata.size());
  EXPECT_TRUE(metadata[3].artist.isEmpty());
  EXPECT_EQ(u"Received Album"_s, metadata[3].album);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ARTIST, u"First Artist"_s}, {GST_TAG_ALBUM, u"First Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"Received Artist"_s}, {GST_TAG_ALBUM, u"Received Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ALBUM, u"First Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second"_s}});

  ASSERT_EQ(8, metadata.size());
  EXPECT_EQ(u"Received Artist"_s, metadata[7].artist);
  EXPECT_TRUE(metadata[7].album.isEmpty());

}

// Only the value which was received is kept for the new title.
TEST(GstEnginePipelineTest, ReceivedArtistAndAlbumAreKeptIndependently) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ARTIST, u"First Artist"_s}, {GST_TAG_ALBUM, u"First Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"Second Artist"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second"_s}});

  ASSERT_EQ(3, metadata.size());
  EXPECT_EQ(u"Second Artist"_s, metadata[2].artist);
  EXPECT_TRUE(metadata[2].album.isEmpty());

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ARTIST, u"First Artist"_s}, {GST_TAG_ALBUM, u"First Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ALBUM, u"Second Album"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second"_s}});

  ASSERT_EQ(6, metadata.size());
  EXPECT_TRUE(metadata[5].artist.isEmpty());
  EXPECT_EQ(u"Second Album"_s, metadata[5].album);

}

// The same title again with an explicit artist or album is not split, like a new title with an explicit artist or album.
TEST(GstEnginePipelineTest, RepeatedTitleWithExplicitArtistOrAlbumIsNotSplit) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ARTIST, u"A"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"B"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"B - Second"_s}});
  ASSERT_EQ(3, metadata.size());
  EXPECT_EQ(u"Second"_s, metadata[2].title);

  // A bitrate update repeats the title without any explicit tags, so it's still split.
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"B - Second"_s}});
  ASSERT_EQ(4, metadata.size());
  EXPECT_EQ(u"Second"_s, metadata[3].title);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"B - Second"_s}, {GST_TAG_ARTIST, u"Explicit"_s}});
  ASSERT_EQ(5, metadata.size());
  EXPECT_EQ(u"B - Second"_s, metadata[4].title);
  EXPECT_EQ(u"Explicit"_s, metadata[4].artist);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ARTIST, u"A"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"B"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"B - Third"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"B - Third"_s}, {GST_TAG_ALBUM, u"Explicit"_s}});
  ASSERT_EQ(9, metadata.size());
  EXPECT_EQ(u"Third"_s, metadata[7].title);
  EXPECT_EQ(u"B - Third"_s, metadata[8].title);

}

// An artist or album changed back to the value of the current song is not kept for the next song.
TEST(GstEnginePipelineTest, ArtistAndAlbumChangedBackAreNotKeptForNewTitle) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ARTIST, u"A"_s}, {GST_TAG_ALBUM, u"Album A"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"B"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"A"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ALBUM, u"Album B"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ALBUM, u"Album A"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second"_s}});

  ASSERT_EQ(6, metadata.size());
  EXPECT_EQ(u"Second"_s, metadata[5].title);
  EXPECT_TRUE(metadata[5].artist.isEmpty()) << metadata[5].artist.toStdString();
  EXPECT_TRUE(metadata[5].album.isEmpty()) << metadata[5].album.toStdString();

}

// The last different value received is the one kept for the next song.
TEST(GstEnginePipelineTest, LastReceivedArtistAndAlbumAreKeptForNewTitle) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ARTIST, u"A"_s}, {GST_TAG_ALBUM, u"Album A"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"B"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"C"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ALBUM, u"Album B"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ALBUM, u"Album C"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"Second"_s}});

  ASSERT_EQ(6, metadata.size());
  EXPECT_EQ(u"C"_s, metadata[5].artist);
  EXPECT_EQ(u"Album C"_s, metadata[5].album);

}

// A title from JSON is only parsed once, so a separator in it is not split as an artist and title.
TEST(GstEnginePipelineTest, SplitJsonTitleIsNotSplitAgain) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, u"First"_s}, {GST_TAG_ARTIST, u"A"_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u"   "_s}});
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, uR"({"title":"Love - Hate"})"_s}});

  ASSERT_EQ(3, metadata.size());
  EXPECT_EQ(u"Love - Hate"_s, metadata[2].title);
  EXPECT_TRUE(metadata[2].artist.isEmpty()) << metadata[2].artist.toStdString();

}

TEST(GstEnginePipelineTest, StreamStartResetsMetadataOnOrdinaryAndGaplessPaths) {

  InitializeGStreamer();

  const QUrl current_media_url(u"https://example.test/current-media"_s);
  const QUrl current_stream_url(u"https://example.test/current-stream"_s);
  QList<EngineMetadata> ordinary_metadata;
  GstEnginePipeline ordinary_pipeline;
  GstEnginePipelineTest::SetCurrentUrls(ordinary_pipeline, current_media_url, current_stream_url);
  GstEnginePipelineTest::CaptureMetadata(ordinary_pipeline, ordinary_metadata);

  GstEnginePipelineTest::DispatchTags(ordinary_pipeline, {{GST_TAG_TITLE, uR"({"title":"Old title","artist":"JSON old artist","album":"JSON old album"})"_s}, {GST_TAG_ARTIST, u"Explicit old artist"_s}, {GST_TAG_ALBUM, u"Explicit old album"_s}, {GST_TAG_COMMENT, u"Old comment"_s}, {GST_TAG_LYRICS, u"Old lyrics"_s}}, 256000);
  // This is the ordinary first STREAM_START path: there is no initialized GstPipeline and no next URI to promote.
  GstEnginePipelineTest::DispatchStreamStart(ordinary_pipeline);
  GstEnginePipelineTest::DispatchTags(ordinary_pipeline, {{GST_TAG_TITLE, uR"({"title":"New title","artist":"New artist","album":"New album"})"_s}});

  ASSERT_EQ(2, ordinary_metadata.size());
  EXPECT_EQ(u"New title"_s, ordinary_metadata[1].title);
  EXPECT_EQ(u"New artist"_s, ordinary_metadata[1].artist);
  EXPECT_EQ(u"New album"_s, ordinary_metadata[1].album);
  EXPECT_TRUE(ordinary_metadata[1].comment.isEmpty());
  EXPECT_TRUE(ordinary_metadata[1].lyrics.isEmpty());
  EXPECT_EQ(0, ordinary_metadata[1].variable_bitrate);
  EXPECT_EQ(EngineMetadata::Type::Current, ordinary_metadata[1].type);
  EXPECT_EQ(current_media_url, ordinary_metadata[1].media_url);
  EXPECT_EQ(current_stream_url, ordinary_metadata[1].stream_url);

  const QUrl next_media_url(u"https://example.test/next-media"_s);
  const QUrl next_stream_url(u"https://example.test/next-stream"_s);
  QList<EngineMetadata> gapless_metadata;
  GstEnginePipeline gapless_pipeline;
  GstEnginePipelineTest::SetCurrentUrls(gapless_pipeline, current_media_url, current_stream_url);
  GstEnginePipelineTest::CaptureMetadata(gapless_pipeline, gapless_metadata);

  GstEnginePipelineTest::DispatchTags(gapless_pipeline, {{GST_TAG_TITLE, uR"({"title":"Old title","artist":"JSON old artist","album":"JSON old album"})"_s}, {GST_TAG_ARTIST, u"Explicit old artist"_s}, {GST_TAG_ALBUM, u"Explicit old album"_s}, {GST_TAG_COMMENT, u"Old comment"_s}, {GST_TAG_LYRICS, u"Old lyrics"_s}}, 256000);
  GstEnginePipelineTest::SetNextUrlsAndMarkSet(gapless_pipeline, next_media_url, next_stream_url);
  GstEnginePipelineTest::DispatchStreamStart(gapless_pipeline);
  GstEnginePipelineTest::DispatchTags(gapless_pipeline, {{GST_TAG_TITLE, uR"({"title":"Gapless title","artist":"Gapless artist","album":"Gapless album"})"_s}});

  ASSERT_EQ(2, gapless_metadata.size());
  EXPECT_EQ(u"Gapless title"_s, gapless_metadata[1].title);
  EXPECT_EQ(u"Gapless artist"_s, gapless_metadata[1].artist);
  EXPECT_EQ(u"Gapless album"_s, gapless_metadata[1].album);
  EXPECT_TRUE(gapless_metadata[1].comment.isEmpty());
  EXPECT_TRUE(gapless_metadata[1].lyrics.isEmpty());
  EXPECT_EQ(0, gapless_metadata[1].variable_bitrate);
  EXPECT_EQ(EngineMetadata::Type::Current, gapless_metadata[1].type);
  EXPECT_EQ(next_media_url, gapless_metadata[1].media_url);
  EXPECT_EQ(next_stream_url, gapless_metadata[1].stream_url);

}

// Regression test: a missing plugin for the next track stopped the track which was still playing.
TEST(GstEnginePipelineTest, MissingPluginForNextTrackIsIgnored) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());
  const QUrl next_url(u"https://example.test/next"_s);

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  GstEnginePipelineTest::SetPipelineActive(pipeline, true);
  int errors = 0;
  QObject::connect(&pipeline, &GstEnginePipeline::Error, &pipeline, [&errors]() { ++errors; });

  // The plugin is missing for the current track.
  GstEnginePipelineTest::DispatchMissingDecoder(pipeline, "audio/x-opus");
  EXPECT_EQ(1, errors);

  // The plugin is missing for the next track, the current track is still playing.
  GstEnginePipelineTest::SetNextUrlsAndMarkSet(pipeline, next_url, next_url);
  GstEnginePipelineTest::DispatchMissingDecoder(pipeline, "audio/x-opus");
  EXPECT_EQ(1, errors);

  // The next track started, so it's the current track now.
  GstEnginePipelineTest::DispatchStreamStart(pipeline);
  GstEnginePipelineTest::DispatchMissingDecoder(pipeline, "audio/x-opus");
  EXPECT_EQ(2, errors);

}

// Regression test: the end of the current track was dropped when the next track failed, since the track was ended before all of it arrived in the queue.
TEST(GstEnginePipelineTest, CurrentTrackIsNotCutOffWhenNextTrackFails) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());
  const QUrl next_url(u"https://example.test/next"_s);

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  GstEnginePipelineTest::SetPipelineActive(pipeline, true);
  int buffering_started = 0;
  QObject::connect(&pipeline, &GstEnginePipeline::BufferingStarted, &pipeline, [&buffering_started]() { ++buffering_started; });

  GstPad *audiobin_pad = gst_element_get_static_pad(GstEnginePipelineTest::AudioBin(pipeline), "sink");
  GstPad *audioqueue_pad = gst_element_get_static_pad(GstEnginePipelineTest::AudioQueue(pipeline), "sink");
  ASSERT_TRUE(audiobin_pad && audioqueue_pad);
  gst_pad_set_active(audioqueue_pad, TRUE);
  gst_pad_set_active(audiobin_pad, TRUE);

  // The current track starts, and some of it is in the queue.
  EXPECT_TRUE(gst_pad_send_event(audiobin_pad, gst_event_new_stream_start("current")));
  GstSegment segment;
  gst_segment_init(&segment, GST_FORMAT_TIME);
  EXPECT_TRUE(gst_pad_send_event(audiobin_pad, gst_event_new_segment(&segment)));
  EXPECT_EQ(GST_FLOW_OK, gst_pad_chain(audiobin_pad, gst_buffer_new_allocate(nullptr, 1024, nullptr)));

  // The next track fails, the rest of the current track still arrives.
  GstEnginePipelineTest::SetNextUrlsAndMarkSet(pipeline, next_url, next_url);
  GstEnginePipelineTest::DispatchMissingDecoder(pipeline, "audio/x-opus");
  QTest::qWait(200);
  EXPECT_FALSE(GST_PAD_IS_EOS(audioqueue_pad));
  EXPECT_EQ(GST_FLOW_OK, gst_pad_chain(audiobin_pad, gst_buffer_new_allocate(nullptr, 1024, nullptr)));

  // Playback is not paused when the queue runs low, otherwise the track never ends.
  GstEnginePipelineTest::DispatchBuffering(pipeline, 10);
  EXPECT_EQ(0, buffering_started);

  gst_object_unref(audioqueue_pad);
  gst_object_unref(audiobin_pad);

}

// Regression test: an error from the audio device was ignored when the next track was already set, so playback stopped without an error, but was still shown as playing.
TEST(GstEnginePipelineTest, AudioDeviceErrorIsNotIgnoredWhenNextTrackIsSet) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());
  const QUrl next_url(u"https://example.test/next"_s);

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  GstEnginePipelineTest::SetPipelineActive(pipeline, true);
  GstEnginePipelineTest::SetNextUrlsAndMarkSet(pipeline, next_url, next_url);
  int errors = 0;
  QObject::connect(&pipeline, &GstEnginePipeline::Error, &pipeline, [&errors]() { ++errors; });

  // The next track can't be loaded, the current track is still playing.
  GstEnginePipelineTest::DispatchResourceError(pipeline, GstEnginePipelineTest::Pipeline(pipeline));
  EXPECT_EQ(0, errors);

  // The current track can't be played any more, also when the next track already failed.
  GstEnginePipelineTest::DispatchResourceError(pipeline, GstEnginePipelineTest::AudioSink(pipeline));
  EXPECT_EQ(1, errors);

}

// Regression test: the current track was paused before its end until the next stream arrived, since the queue ran low while waiting for it.
TEST(GstEnginePipelineTest, WaitingForNextStreamIsNotBuffering) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  int buffering_started = 0;
  QObject::connect(&pipeline, &GstEnginePipeline::BufferingStarted, &pipeline, [&buffering_started]() { ++buffering_started; });

  // The next stream didn't arrive yet, the current track plays to the end.
  GstEnginePipelineTest::SetNextUrlWhenAboutToFinish(pipeline, url);
  GstEnginePipelineTest::DispatchBuffering(pipeline, 10);
  EXPECT_EQ(0, buffering_started);

  // The queue is empty, but the next stream arrives before the remaining audio is played.
  GstEnginePipelineTest::DispatchBuffering(pipeline, 0);
  GstEnginePipelineTest::DispatchBuffering(pipeline, 1);
  QTest::qWait(50);
  EXPECT_EQ(0, buffering_started);

  // The next stream started, but the queue is not filled.
  GstEnginePipelineTest::DispatchStreamStart(pipeline);
  GstEnginePipelineTest::DispatchBuffering(pipeline, 10);
  EXPECT_EQ(1, buffering_started);

}

// The current track played to the end before the next stream arrived, the clock must not continue without audio, otherwise the start of the next track is skipped.
TEST(GstEnginePipelineTest, LateNextStreamIsBufferedAfterCurrentTrack) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  int buffering_started = 0;
  int buffering_finished = 0;
  QObject::connect(&pipeline, &GstEnginePipeline::BufferingStarted, &pipeline, [&buffering_started]() { ++buffering_started; });
  QObject::connect(&pipeline, &GstEnginePipeline::BufferingFinished, &pipeline, [&buffering_finished]() { ++buffering_finished; });

  // With playbin, playback is only paused for the next stream while the audio sink is playing.
  GstEnginePipelineTest::SetAudioSinkState(pipeline, GST_STATE_PLAYING);
  GstEnginePipelineTest::SetNextUrlWhenAboutToFinish(pipeline, url);
  GstEnginePipelineTest::DispatchBuffering(pipeline, 0);
  EXPECT_TRUE(WaitFor([&buffering_started]() { return buffering_started == 1; }));

  GstEnginePipelineTest::DispatchBuffering(pipeline, 50);
  EXPECT_EQ(0, buffering_finished);
  GstEnginePipelineTest::DispatchBuffering(pipeline, 100);
  EXPECT_EQ(1, buffering_started);
  EXPECT_EQ(1, buffering_finished);

  GstEnginePipelineTest::SetAudioSinkState(pipeline, GST_STATE_NULL);

}

// Regression test: with playbin, playback got stuck at the end of the current track when it was paused and resumed after the next track failed.
TEST(GstEnginePipelineTest, CurrentTrackEndsWithoutEosMessageWhenNextTrackFailed) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_playbin3_enabled(false);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  int track_ended = 0;
  QObject::connect(&pipeline, &GstEnginePipeline::EndOfStreamReached, &pipeline, [&track_ended](const int pipeline_id, const bool has_next_track) {
    Q_UNUSED(pipeline_id)
    if (!has_next_track) ++track_ended;
  });

  // The next track didn't fail, so it's played after the current track.
  GstEnginePipelineTest::SetNextUrlsAndMarkSet(pipeline, url, url);
  GstEnginePipelineTest::DispatchForwardedEos(pipeline);
  EXPECT_EQ(0, track_ended);

  GstEnginePipelineTest::SetPipelineActive(pipeline, true);
  GstEnginePipelineTest::DispatchResourceError(pipeline, GstEnginePipelineTest::Pipeline(pipeline));
  gboolean message_forward = FALSE;
  g_object_get(G_OBJECT(GstEnginePipelineTest::Pipeline(pipeline)), "message-forward", &message_forward, nullptr);
  EXPECT_TRUE(message_forward);
  EXPECT_EQ(0, track_ended);
  GstEnginePipelineTest::DispatchForwardedEos(pipeline);
  EXPECT_EQ(1, track_ended);

  GstEnginePipelineTest::SetPipelineActive(pipeline, false);

}

// Regression test: like LateNextStreamIsBufferedAfterCurrentTrack, but playbin doesn't send the message that the queue is empty before the next stream started.
TEST(GstEnginePipelineTest, LateNextStreamIsBufferedWithoutMessage) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_playbin3_enabled(false);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  int buffering_started = 0;
  int buffering_finished = 0;
  QObject::connect(&pipeline, &GstEnginePipeline::BufferingStarted, &pipeline, [&buffering_started]() { ++buffering_started; });
  QObject::connect(&pipeline, &GstEnginePipeline::BufferingFinished, &pipeline, [&buffering_finished]() { ++buffering_finished; });

  // The queue is empty, but playback is paused.
  GstEnginePipelineTest::SetNextUrlWhenAboutToFinish(pipeline, url);
  GstEnginePipelineTest::SetAudioSinkState(pipeline, GST_STATE_PAUSED);
  QTest::qWait(300);
  EXPECT_EQ(0, buffering_started);

  GstEnginePipelineTest::SetAudioSinkState(pipeline, GST_STATE_PLAYING);
  EXPECT_TRUE(WaitFor([&buffering_started]() { return buffering_started == 1; }));

  GstEnginePipelineTest::DispatchStreamStart(pipeline);
  GstEnginePipelineTest::DispatchBuffering(pipeline, 100);
  EXPECT_EQ(1, buffering_started);
  EXPECT_EQ(1, buffering_finished);

  GstEnginePipelineTest::SetAudioSinkState(pipeline, GST_STATE_NULL);

}

// Regression test: with playbin3, playback stopped before the end of the current track when the next track has video.
TEST(GstEnginePipelineTest, NextUrlWithVideoIsNotSet) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());
  const QUrl next_url(u"file:///next.mkv"_s);

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  if (!GstEnginePipelineTest::UsesPlaybin3(pipeline)) GTEST_SKIP() << "playbin3 is not used";

  // The next URL is prepared, but the current track is not about to finish.
  pipeline.PrepareNextUrl(next_url, next_url, next_url.toEncoded(), 0, 0, 0.0);
  EXPECT_TRUE(pipeline.HasNextUrl());

  // Another file, like the current track, has video.
  pipeline.RemoveNextUrlWithVideo(url.toEncoded());
  EXPECT_TRUE(pipeline.HasNextUrl());

  pipeline.RemoveNextUrlWithVideo(next_url.toEncoded());
  EXPECT_FALSE(pipeline.HasNextUrl());
  GstEnginePipelineTest::SetNextUrlWhenAboutToFinish(pipeline, QUrl());
  EXPECT_FALSE(GstEnginePipelineTest::NextUriSet(pipeline));

}

// Regression test: like NextUrlWithVideoIsNotSet, but the next URL was already set when it was known that it has video.
TEST(GstEnginePipelineTest, CurrentTrackEndsWhenNextStreamHasVideo) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());
  const QUrl next_url(u"file:///next.mkv"_s);

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  if (!GstEnginePipelineTest::UsesPlaybin3(pipeline)) GTEST_SKIP() << "playbin3 is not used";

  GstPad *audiobin_pad = gst_element_get_static_pad(GstEnginePipelineTest::AudioBin(pipeline), "sink");
  GstPad *audioqueue_pad = gst_element_get_static_pad(GstEnginePipelineTest::AudioQueue(pipeline), "sink");
  ASSERT_TRUE(audiobin_pad && audioqueue_pad);
  gst_pad_set_active(audioqueue_pad, TRUE);
  gst_pad_set_active(audiobin_pad, TRUE);
  EXPECT_TRUE(gst_pad_send_event(audiobin_pad, gst_event_new_stream_start("current")));

  // The streams of the current track.
  GstEnginePipelineTest::DispatchStreamCollection(pipeline, static_cast<GstStreamType>(GST_STREAM_TYPE_VIDEO | GST_STREAM_TYPE_AUDIO));
  // The next track has no video.
  GstEnginePipelineTest::SetNextUrlsAndMarkSet(pipeline, next_url, next_url);
  GstEnginePipelineTest::DispatchStreamCollection(pipeline, GST_STREAM_TYPE_AUDIO);
  QTest::qWait(100);
  EXPECT_FALSE(GST_PAD_IS_EOS(audioqueue_pad));

  GstEnginePipelineTest::DispatchStreamCollection(pipeline, static_cast<GstStreamType>(GST_STREAM_TYPE_VIDEO | GST_STREAM_TYPE_AUDIO));
  EXPECT_TRUE(WaitFor([audioqueue_pad]() { return GST_PAD_IS_EOS(audioqueue_pad); }));

  gst_object_unref(audioqueue_pad);
  gst_object_unref(audiobin_pad);

}

// Regression test: with playbin, playback stopped before the end of the current track when the next track has no audio, and it never continued.
TEST(GstEnginePipelineTest, NextUrlWithoutAudioIsNotSet) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());
  const QUrl next_url(u"file:///next.mkv"_s);

  for (const bool playbin3 : {false, true}) {
    SCOPED_TRACE(playbin3);
    GstEnginePipeline pipeline;
    pipeline.set_playbin3_enabled(playbin3);
    pipeline.set_output_device(u"fakesink"_s, QVariant());
    QString error;
    ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

    pipeline.PrepareNextUrl(next_url, next_url, next_url.toEncoded(), 0, 0, 0.0);
    pipeline.RemoveNextUrl(url.toEncoded());
    EXPECT_TRUE(pipeline.HasNextUrl());

    pipeline.RemoveNextUrl(next_url.toEncoded());
    EXPECT_FALSE(pipeline.HasNextUrl());
  }

}

// Regression test: like NextUrlWithoutAudioIsNotSet, but the next URL was already set when it was known that it has no audio.
TEST(GstEnginePipelineTest, CurrentTrackEndsWhenAudioBinIsStopped) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());
  const QUrl next_url(u"file:///next.mkv"_s);

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  pipeline.SetState(GST_STATE_PAUSED);
  ASSERT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PAUSED; }));

  int track_ended = 0;
  QObject::connect(&pipeline, &GstEnginePipeline::EndOfStreamReached, &pipeline, [&track_ended](const int, const bool has_next_track) {
    EXPECT_FALSE(has_next_track);
    ++track_ended;
  });

  GstEnginePipelineTest::SetNextUrlsAndMarkSet(pipeline, next_url, next_url);
  GstEnginePipelineTest::StopAudioBin(pipeline);
  GstEnginePipelineTest::DispatchResourceError(pipeline, GstEnginePipelineTest::Pipeline(pipeline));

  // Not while paused.
  QTest::qWait(200);
  EXPECT_EQ(0, track_ended);

  GstEnginePipelineTest::SetTargetState(pipeline, GST_STATE_PLAYING);
  EXPECT_TRUE(WaitFor([&track_ended]() { return track_ended > 0; }));
  QTest::qWait(200);
  EXPECT_EQ(1, track_ended);

}

// Regression test: a video file was stopped when only the decoder for the video was missing, the audio can still be played.
TEST(GstEnginePipelineTest, MissingVideoDecoderIsNotAnError) {

  InitializeGStreamer();

  GstEnginePipeline pipeline;
  QStringList errors;
  QObject::connect(&pipeline, &GstEnginePipeline::Error, &pipeline, [&errors](const int pipeline_id, const int domain, const int error_code, const QString &message) {
    Q_UNUSED(pipeline_id)
    EXPECT_EQ(static_cast<int>(GST_CORE_ERROR), domain);
    EXPECT_EQ(static_cast<int>(GST_CORE_ERROR_MISSING_PLUGIN), error_code);
    errors << message;
  });

  GstEnginePipelineTest::DispatchMissingDecoder(pipeline, "video/x-theora");
  EXPECT_TRUE(errors.isEmpty());

  // There is nothing else to play in the file, the error says which plugin is missing.
  GstEnginePipelineTest::DispatchMissingPluginError(pipeline);
  ASSERT_EQ(1, errors.count());
  EXPECT_TRUE(errors.first().contains(u"video/x-theora"_s)) << errors.first().toStdString();

  // The audio can't be played.
  GstEnginePipelineTest::DispatchMissingDecoder(pipeline, "audio/x-opus");
  ASSERT_EQ(2, errors.count());
  EXPECT_TRUE(errors.last().contains(u"audio/x-opus"_s)) << errors.last().toStdString();

}

// Regression test: playbin3 can start the stream of the next track also when its plugin is missing, which removed the EOS for the current track, so playback never ended.
TEST(GstEnginePipelineTest, NextStreamDoesNotStartWhenPluginIsMissing) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());
  const QUrl next_url(u"https://example.test/next"_s);

  for (const bool plugin_missing : {false, true}) {
    GstEnginePipeline pipeline;
    pipeline.set_output_device(u"fakesink"_s, QVariant());
    QString error;
    ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
    GstEnginePipelineTest::SetPipelineActive(pipeline, true);

    GstPad *audiobin_pad = gst_element_get_static_pad(GstEnginePipelineTest::AudioBin(pipeline), "sink");
    GstPad *audioqueue_pad = gst_element_get_static_pad(GstEnginePipelineTest::AudioQueue(pipeline), "sink");
    ASSERT_TRUE(audiobin_pad && audioqueue_pad);
    gst_pad_set_active(audioqueue_pad, TRUE);
    gst_pad_set_active(audiobin_pad, TRUE);

    // The current track starts.
    EXPECT_TRUE(gst_pad_send_event(audiobin_pad, gst_event_new_stream_start("current")));
    EXPECT_FALSE(GST_PAD_IS_EOS(audioqueue_pad));

    GstEnginePipelineTest::SetNextUrlsAndMarkSet(pipeline, next_url, next_url);
    if (plugin_missing) {
      GstEnginePipelineTest::DispatchMissingDecoder(pipeline, "audio/x-opus");
      EXPECT_TRUE(WaitFor([audioqueue_pad]() { return GST_PAD_IS_EOS(audioqueue_pad); }));
    }

    // The next track starts.
    gst_pad_send_event(audiobin_pad, gst_event_new_stream_start("next"));
    EXPECT_EQ(plugin_missing, GST_PAD_IS_EOS(audioqueue_pad));

    gst_object_unref(audioqueue_pad);
    gst_object_unref(audiobin_pad);
  }

}

TEST(GstEnginePipelineTest, InitFromUrlResetsRetainedMetadata) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, uR"({"title":"Old title","artist":"JSON old artist","album":"JSON old album"})"_s}, {GST_TAG_ARTIST, u"Explicit old artist"_s}, {GST_TAG_ALBUM, u"Explicit old album"_s}, {GST_TAG_COMMENT, u"Old comment"_s}, {GST_TAG_LYRICS, u"Old lyrics"_s}}, 256000);

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, uR"({"title":"New title","artist":"New artist","album":"New album"})"_s}});

  ASSERT_EQ(1, metadata.size());
  EXPECT_EQ(u"New title"_s, metadata[0].title);
  EXPECT_EQ(u"New artist"_s, metadata[0].artist);
  EXPECT_EQ(u"New album"_s, metadata[0].album);
  EXPECT_TRUE(metadata[0].comment.isEmpty());
  EXPECT_TRUE(metadata[0].lyrics.isEmpty());
  EXPECT_EQ(0, metadata[0].variable_bitrate);
  EXPECT_EQ(EngineMetadata::Type::Current, metadata[0].type);
  EXPECT_EQ(url, metadata[0].media_url);
  EXPECT_EQ(url, metadata[0].stream_url);

}

TEST(GstEnginePipelineTest, WhitespaceTagsClearValuesButAbsentTagsRetainThem) {

  InitializeGStreamer();

  QList<EngineMetadata> metadata;
  GstEnginePipeline pipeline;
  GstEnginePipelineTest::CaptureMetadata(pipeline, metadata);

  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_TITLE, uR"({"title":"JSON title","artist":"JSON artist","album":"JSON album"})"_s}, {GST_TAG_ARTIST, u"Explicit artist"_s}, {GST_TAG_ALBUM, u"Explicit album"_s}});
  // GStreamer omits zero-length string tags, so whitespace represents present values that ParseStrTag trims to empty.
  GstEnginePipelineTest::DispatchTags(pipeline, {{GST_TAG_ARTIST, u" "_s}, {GST_TAG_ALBUM, u" \t "_s}});
  GstEnginePipelineTest::DispatchTags(pipeline);

  ASSERT_EQ(3, metadata.size());
  EXPECT_EQ(u"Explicit artist"_s, metadata[0].artist);
  EXPECT_EQ(u"Explicit album"_s, metadata[0].album);
  EXPECT_EQ(u"JSON title"_s, metadata[1].title);
  EXPECT_EQ(u"JSON artist"_s, metadata[1].artist);
  EXPECT_EQ(u"JSON album"_s, metadata[1].album);
  EXPECT_EQ(metadata[1].title, metadata[2].title);
  EXPECT_EQ(metadata[1].artist, metadata[2].artist);
  EXPECT_EQ(metadata[1].album, metadata[2].album);
  EXPECT_EQ(EngineMetadata::Type::Current, metadata[2].type);

}

// Regression test: pausing while playback was waiting for the audio device warm-up was ignored, and the warm-up timer then started playback anyway.
TEST(GstEnginePipelineTest, PauseDuringDeviceWarmupHoldsPlayback) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_device_warmup_duration_ms(500, 500);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

  pipeline.Play(false, 0);
  EXPECT_TRUE(pipeline.play_pending());

  // Pause while the pipeline is prerolling or waiting for the warm-up.
  ASSERT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PAUSED; }));
  ASSERT_NE(GST_STATE_PLAYING, pipeline.state());
  pipeline.PauseBeforePlaying();
  EXPECT_TRUE(pipeline.paused_before_playing());

  // The warm-up has elapsed, but playback is held.
  ProcessEventsFor(1000);
  EXPECT_EQ(GST_STATE_PAUSED, pipeline.state());

  // Unpausing starts playback.
  pipeline.UnpauseBeforePlaying();
  EXPECT_FALSE(pipeline.paused_before_playing());
  EXPECT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PLAYING; }));

}

// Regression test: without a warm-up, playback goes straight to PLAYING, and pausing before the pipeline was PLAYING was ignored.
TEST(GstEnginePipelineTest, PauseDuringDirectStartHoldsPlayback) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_device_warmup_duration_ms(0, 0);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

  // Pause while going to PLAYING is in progress.
  pipeline.Play(false, 0);
  ASSERT_NE(GST_STATE_PLAYING, pipeline.state());
  EXPECT_TRUE(pipeline.play_pending());
  pipeline.PauseBeforePlaying();

  ProcessEventsFor(1000);
  EXPECT_EQ(GST_STATE_PAUSED, pipeline.state());

  // Unpausing starts playback.
  pipeline.UnpauseBeforePlaying();
  EXPECT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PLAYING; }));

}

// Regression test: playback was not pending anymore after the warm-up delay elapsed, before the pipeline was PLAYING, so pausing then was ignored.
TEST(GstEnginePipelineTest, PlayPendingUntilPlaying) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  for (const int device_warmup_duration_ms : {0, 300}) {
    GstEnginePipeline pipeline;
    pipeline.set_output_device(u"fakesink"_s, QVariant());
    pipeline.set_device_warmup_duration_ms(device_warmup_duration_ms, device_warmup_duration_ms);
    QString error;
    ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

    pipeline.Play(false, 0);
    bool always_pending = true;
    EXPECT_TRUE(WaitFor([&pipeline, &always_pending]() {
      if (pipeline.state() == GST_STATE_PLAYING) return true;
      // Pausing is not possible while buffering, so playback is not pending then.
      if (!pipeline.play_pending() && !pipeline.is_buffering()) always_pending = false;
      return false;
    }));
    EXPECT_TRUE(always_pending) << "Warm-up " << device_warmup_duration_ms << " ms";
  }

}

// Regression test: when the pipeline was PLAYING before the pause requested in PauseBeforePlaying() was applied, unpausing before the pause was applied did nothing, since the state was still PLAYING, so playback stayed paused.
TEST(GstEnginePipelineTest, UnpauseBeforePauseIsAppliedResumesPlayback) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_device_warmup_duration_ms(0, 0);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

  // PLAYING is only applied after the pipeline prerolled, so it prerolls first, the state messages of going to PLAYING are not processed after that.
  // Also until buffering finished, playback is not pending while buffering.
  pipeline.Play(true, 0);
  ASSERT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PAUSED && !pipeline.is_buffering(); }));
  // Let the pipeline reach PLAYING without processing the state messages, then pause while going to PLAYING is still in progress for the pipeline.
  pipeline.Play(false, 0);
  ASSERT_TRUE(GstEnginePipelineTest::WaitForPipelineState(pipeline, GST_STATE_PLAYING));
  ASSERT_NE(GST_STATE_PLAYING, pipeline.state());
  ASSERT_TRUE(pipeline.play_pending());
  pipeline.PauseBeforePlaying();
  ASSERT_TRUE(GstEnginePipelineTest::WaitForPipelineState(pipeline, GST_STATE_PAUSED));

  // Process the bus messages one by one until the PLAYING state message is processed, the PAUSED state message is processed after it.
  // The test drives the GLib default context on the pipeline's thread, so the bus messages are handled directly on all platforms, they are only posted as Qt events when a separate GLib thread drives the context.
  QElapsedTimer timer;
  timer.start();
  while (pipeline.state() != GST_STATE_PLAYING && timer.elapsed() < 10000) {
    g_main_context_iteration(nullptr, FALSE);
  }
  ASSERT_EQ(GST_STATE_PLAYING, pipeline.state());
  // Still paused, so the engine reports it as paused, and unpauses it.
  EXPECT_TRUE(pipeline.paused_before_playing());

  // Unpause before the PAUSED state message is processed.
  pipeline.UnpauseBeforePlaying();

  // The queued PAUSED state message from the pause is processed before the PLAYING state message from unpausing, playback is still pending then, so pausing is not missed.
  timer.restart();
  while (pipeline.state() != GST_STATE_PAUSED && timer.elapsed() < 10000) {
    g_main_context_iteration(nullptr, FALSE);
  }
  ASSERT_EQ(GST_STATE_PAUSED, pipeline.state());
  // A buffering message processed with the state messages, which happens on slow machines, reports buffering instead of playback pending, playback is resumed when buffering finishes.
  EXPECT_TRUE(pipeline.play_pending() || pipeline.is_buffering());

  // The pause is applied, then playback is resumed, and playback is pending until PLAYING is received, so pausing in between is not missed.
  bool always_pending = true;
  EXPECT_TRUE(WaitFor([&pipeline, &always_pending]() {
    if (pipeline.state() == GST_STATE_PLAYING) return true;
    if (!pipeline.play_pending() && !pipeline.is_buffering()) always_pending = false;
    return false;
  }));
  EXPECT_TRUE(always_pending);
  ProcessEventsFor(500);
  EXPECT_EQ(GST_STATE_PLAYING, pipeline.state());

}

// Regression test: a request to go to PLAYING which was superseded by a request to go to PAUSED, like a pause while going back to PLAYING after buffering, stayed pending, so the paused pipeline was reported as playing.
TEST(GstEnginePipelineTest, SupersededPlayingRequestIsNotPending) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_device_warmup_duration_ms(0, 0);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

  pipeline.Play(false, 0);
  ASSERT_TRUE(pipeline.play_pending());
  pipeline.SetState(GST_STATE_PAUSED);

  ProcessEventsFor(1000);
  EXPECT_EQ(GST_STATE_PAUSED, pipeline.state());
  EXPECT_FALSE(pipeline.play_pending());

}

// Regression test: the PLAYING state message from before pausing cleared the request to go to PLAYING when unpausing, so playback was not pending after the PAUSED state message from the pause, and pausing was missed.
TEST(GstEnginePipelineTest, StaleStateMessagesKeepPlaybackPending) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_device_warmup_duration_ms(0, 0);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

  // PLAYING is only applied after the pipeline prerolled, so it prerolls first, the state messages of going to PLAYING are not processed after that.
  // Also until buffering finished, playback is not pending while buffering.
  pipeline.Play(true, 0);
  ASSERT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PAUSED && !pipeline.is_buffering(); }));
  // Let the pipeline reach PLAYING, then PAUSED, without processing the state messages, and unpause before any of them are processed.
  pipeline.Play(false, 0);
  ASSERT_TRUE(GstEnginePipelineTest::WaitForPipelineState(pipeline, GST_STATE_PLAYING));
  pipeline.PauseBeforePlaying();
  ASSERT_TRUE(GstEnginePipelineTest::WaitForPipelineState(pipeline, GST_STATE_PAUSED));
  pipeline.UnpauseBeforePlaying();
  EXPECT_TRUE(pipeline.play_pending());

  // Process the state messages one by one, playback is pending until the PLAYING state message from unpausing is processed.
  // Unpausing requests PLAYING with a queued call to the pipeline, which is only delivered by iterating the GLib context when Qt uses the GLib event dispatcher, so also deliver the queued calls to the pipeline, they don't process bus messages.
  bool seen_playing = false;
  bool seen_paused_after_playing = false;
  bool always_pending = true;
  QElapsedTimer timer;
  timer.start();
  while (!(seen_paused_after_playing && pipeline.state() == GST_STATE_PLAYING) && timer.elapsed() < 10000) {
    QCoreApplication::sendPostedEvents(&pipeline, QEvent::MetaCall);
    g_main_context_iteration(nullptr, FALSE);
    if (pipeline.state() == GST_STATE_PLAYING) {
      seen_playing = true;
    }
    else if (seen_playing && pipeline.state() == GST_STATE_PAUSED) {
      seen_paused_after_playing = true;
      if (!pipeline.play_pending() && !pipeline.is_buffering()) always_pending = false;
    }
  }
  EXPECT_TRUE(seen_paused_after_playing);
  EXPECT_TRUE(always_pending);
  EXPECT_EQ(GST_STATE_PLAYING, pipeline.state());

}

// Regression test: a state change cancelled the warm-up timer, but playback stayed pending until the timer elapsed, so the paused pipeline was reported as playing.
TEST(GstEnginePipelineTest, CancelledWarmupIsNotPending) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_device_warmup_duration_ms(2000, 2000);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

  // Wait until the pipeline is prerolled and waiting for the warm-up.
  pipeline.Play(false, 0);
  ASSERT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PAUSED; }));
  ASSERT_TRUE(pipeline.play_pending());

  // Pause, like a normal pause, which cancels the warm-up, playback is not pending, also before the warm-up timer elapsed.
  pipeline.SetState(GST_STATE_PAUSED);
  EXPECT_FALSE(pipeline.play_pending());
  ProcessEventsFor(500);
  EXPECT_FALSE(pipeline.play_pending());
  EXPECT_EQ(GST_STATE_PAUSED, pipeline.state());

  // Resuming starts a new warm-up, the old warm-up timer elapses before it, and does not clear it.
  GstEnginePipelineTest::StartPlaybackAfterWarmup(pipeline);
  EXPECT_TRUE(pipeline.play_pending());
  ProcessEventsFor(1700);
  EXPECT_EQ(GST_STATE_PAUSED, pipeline.state());
  EXPECT_TRUE(pipeline.play_pending());
  EXPECT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PLAYING; }));

}

// Gets the state of decodebin3 when the source is set up, before the source is started.
void Decodebin3StateSourceSetupCallback(GstElement *playbin, GstElement *source, gpointer data) {

  Q_UNUSED(source)

  GstIterator *iterator = gst_bin_iterate_all_by_element_factory_name(GST_BIN(playbin), "decodebin3");
  GValue value = G_VALUE_INIT;
  if (gst_iterator_next(iterator, &value) == GST_ITERATOR_OK) {
    *reinterpret_cast<std::atomic<GstState>*>(data) = GST_STATE(GST_ELEMENT(g_value_get_object(&value)));
    g_value_unset(&value);
  }
  gst_iterator_free(iterator);

}

// Regression test: the source was started before decodebin3 was set to PAUSED, when the stream reached decodebin3 before that, it was discarded, so the pipeline never prerolled and playback didn't start.
TEST(GstEnginePipelineTest, Decodebin3IsPausedBeforeSourceStarts) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  // The handler isn't disconnected by the pipeline, so this is declared before it, and is deleted after it.
  std::atomic<GstState> decodebin3_state(GST_STATE_VOID_PENDING);

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  if (!GstEnginePipelineTest::UsesPlaybin3(pipeline)) {
    GTEST_SKIP() << "playbin3 is not supported by this GStreamer version.";
  }
  GstEnginePipelineTest::ConnectPlaybinSignal(pipeline, "source-setup", G_CALLBACK(Decodebin3StateSourceSetupCallback), &decodebin3_state);

  pipeline.Play(true, 0);
  ASSERT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PAUSED; }));
  EXPECT_EQ(GST_STATE_PAUSED, decodebin3_state.load());

}

// Regression test: a buffering message from the queue while waiting for the warm-up made playback not pending, although the warm-up still starts playback, so pausing then was ignored, this made CancelledWarmupIsNotPending fail when the buffering finished after the preroll.
TEST(GstEnginePipelineTest, WarmupIsPendingWhileBuffering) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_device_warmup_duration_ms(2000, 2000);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

  // Wait until the pipeline is prerolled, waiting for the warm-up, and no longer buffering.
  pipeline.Play(false, 0);
  ASSERT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PAUSED && pipeline.play_pending() && !pipeline.is_buffering(); }));

  // Buffering while waiting for the warm-up, playback is still pending, the events are not processed in between, so no buffering message changes it.
  GstEnginePipelineTest::SetBuffering(pipeline, true);
  EXPECT_TRUE(pipeline.play_pending());

  // The warm-up starts playback.
  GstEnginePipelineTest::SetBuffering(pipeline, false);
  GstEnginePipelineTest::DeviceWarmupElapsed(pipeline);
  EXPECT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PLAYING; }));

}

// Regression test: when unpausing quickly with a warm-up, before the pause was applied, the warm-up timer did not start playback when the PLAYING state message from before the pause was processed but not the PAUSED state message, so playback stayed paused.
TEST(GstEnginePipelineTest, WarmupAfterQuickUnpauseResumesPlayback) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  // The warm-up timers don't elapse during the test, the test elapses the warm-up itself, so it controls the order of the state messages.
  pipeline.set_device_warmup_duration_ms(600000, 600000);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

  // Wait for the preroll and for buffering to finish, elapse the warm-up, which requests PLAYING, then apply the request without processing the bus messages, and let the pipeline reach PLAYING.
  pipeline.Play(false, 0);
  ASSERT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PAUSED && pipeline.play_pending() && !pipeline.is_buffering(); }));
  GstEnginePipelineTest::DeviceWarmupElapsed(pipeline);
  ASSERT_EQ(GST_STATE_PLAYING, GstEnginePipelineTest::TargetState(pipeline));
  ASSERT_EQ(GST_STATE_PAUSED, pipeline.state());
  QCoreApplication::sendPostedEvents(&pipeline, QEvent::MetaCall);
  ASSERT_TRUE(GstEnginePipelineTest::WaitForPipelineState(pipeline, GST_STATE_PLAYING));

  // Pause and unpause before the state messages are processed, unpausing starts a new warm-up.
  pipeline.PauseBeforePlaying();
  ASSERT_TRUE(GstEnginePipelineTest::WaitForPipelineState(pipeline, GST_STATE_PAUSED));
  ASSERT_EQ(GST_STATE_PAUSED, pipeline.state());
  pipeline.UnpauseBeforePlaying();
  EXPECT_TRUE(pipeline.play_pending());

  // Process the PLAYING state message from before the pause, but not the PAUSED state message, then the warm-up elapses.
  QElapsedTimer timer;
  timer.start();
  while (pipeline.state() != GST_STATE_PLAYING && timer.elapsed() < 10000) {
    g_main_context_iteration(nullptr, FALSE);
  }
  ASSERT_EQ(GST_STATE_PLAYING, pipeline.state());
  GstEnginePipelineTest::DeviceWarmupElapsed(pipeline);

  // The PAUSED state message is processed, playback is still pending then, and playback is resumed.
  // Process the bus messages one by one, and deliver the queued calls to the pipeline, which request PLAYING.
  bool seen_paused = false;
  bool always_pending = true;
  timer.restart();
  while (!(seen_paused && pipeline.state() == GST_STATE_PLAYING) && timer.elapsed() < 10000) {
    QCoreApplication::sendPostedEvents(&pipeline, QEvent::MetaCall);
    g_main_context_iteration(nullptr, FALSE);
    if (pipeline.state() == GST_STATE_PAUSED) {
      seen_paused = true;
      if (!pipeline.play_pending() && !pipeline.is_buffering()) always_pending = false;
    }
  }
  EXPECT_TRUE(seen_paused);
  EXPECT_TRUE(always_pending);
  EXPECT_EQ(GST_STATE_PLAYING, pipeline.state());

}

#ifndef Q_OS_WIN32
// Regression test: when the seek to the offset failed when starting playback, like for a stream which is not seekable, playback never started, and pausing and unpausing did not start it either.
TEST(GstEnginePipelineTest, FailedStartupSeekStartsPlayback) {

  InitializeGStreamer();

  QFile wav_file(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(wav_file.open(QIODevice::ReadOnly));
  const QByteArray wav_data = wav_file.readAll();
  ASSERT_FALSE(wav_data.isEmpty());

  // A pipe is not seekable, so the seek to the offset fails.
  int pipe_fds[2] = { -1, -1 };
  ASSERT_EQ(0, pipe(pipe_fds));

  // Write the file to the pipe, writing fails when the pipe is closed for reading, SIGPIPE is ignored, so it fails with EPIPE instead.
  std::signal(SIGPIPE, SIG_IGN);
  std::thread writer([write_fd = pipe_fds[1], wav_data]() {
    qint64 written = 0;
    while (written < wav_data.size()) {
      const ssize_t result = write(write_fd, wav_data.constData() + written, static_cast<size_t>(wav_data.size() - written));
      if (result <= 0) break;
      written += result;
    }
    close(write_fd);
  });

  // The pipeline is tested in a lambda, so a fatal assertion only returns from the lambda, and the writer is still stopped and joined below.
  const auto test_playback = [&pipe_fds]() {
    const QByteArray gst_url = "fd://" + QByteArray::number(pipe_fds[0]);
    const QUrl url(QString::fromLatin1(gst_url));
    GstEnginePipeline pipeline;
    pipeline.set_output_device(u"fakesink"_s, QVariant());
    pipeline.set_device_warmup_duration_ms(0, 0);
    QString error;
    ASSERT_TRUE(pipeline.InitFromUrl(url, url, gst_url, 0, 0, 0.0, error)) << error.toStdString();

    // Start playback from an offset, and pause while it is prerolling, the pause holds playback when the seek fails, and unpausing starts it.
    pipeline.Play(false, 1 * GST_SECOND);
    EXPECT_TRUE(pipeline.play_pending());
    pipeline.PauseBeforePlaying();
    ProcessEventsFor(1000);
    EXPECT_EQ(GST_STATE_PAUSED, pipeline.state());
    pipeline.UnpauseBeforePlaying();
    EXPECT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PLAYING; }));
    EXPECT_FALSE(pipeline.play_pending());
  };
  test_playback();

  // Close the read end of the pipe, so the writer stops if it has not written everything.
  close(pipe_fds[0]);
  writer.join();

}
#endif

// Regression test: pressing Next again before the next track was playing started fading out that track from full volume, since its fade-in was not running yet, so the skipped track was audible.
TEST(GstEnginePipelineTest, FaderContinuesFromFaderNotRunningYet) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_fading_enabled(true);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

  // The fade-in only runs when the pipeline is playing.
  GstEnginePipelineTest::StartFader(pipeline, 2000, QTimeLine::Direction::Forward);
  EXPECT_DOUBLE_EQ(0.0, GstEnginePipelineTest::FaderVolume(pipeline));

  for (const qint64 duration_msec : {2000, 3000}) {
    SCOPED_TRACE(duration_msec);
    GstEnginePipelineTest::StartFader(pipeline, duration_msec, QTimeLine::Direction::Backward);
    EXPECT_DOUBLE_EQ(0.0, GstEnginePipelineTest::FaderVolume(pipeline));
  }

  // The other way around, a fade-in replacing a fade-out which is not running yet continues from full volume.
  GstEnginePipeline pipeline_fadeout;
  pipeline_fadeout.set_output_device(u"fakesink"_s, QVariant());
  pipeline_fadeout.set_fading_enabled(true);
  ASSERT_TRUE(pipeline_fadeout.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  GstEnginePipelineTest::StartFader(pipeline_fadeout, 2000, QTimeLine::Direction::Backward);
  EXPECT_DOUBLE_EQ(1.0, GstEnginePipelineTest::FaderVolume(pipeline_fadeout));
  GstEnginePipelineTest::StartFader(pipeline_fadeout, 2000, QTimeLine::Direction::Forward);
  EXPECT_DOUBLE_EQ(1.0, GstEnginePipelineTest::FaderVolume(pipeline_fadeout));

}

// Regression test: a fade duration of 0 is not supported by QTimeLine, which kept its default duration, so the track was faded in for a second.
TEST(GstEnginePipelineTest, FadeWithoutDurationIsAppliedImmediately) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_fading_enabled(true);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  int finished = 0;
  QObject::connect(&pipeline, &GstEnginePipeline::FaderFinished, &pipeline, [&finished]() { ++finished; });

  GstEnginePipelineTest::StartFader(pipeline, 0, QTimeLine::Direction::Backward);
  EXPECT_DOUBLE_EQ(0.0, GstEnginePipelineTest::FaderVolume(pipeline));
  // It's still reported, the pipeline is paused or removed then.
  EXPECT_EQ(0, finished);
  EXPECT_TRUE(WaitFor([&finished]() { return finished > 0; }));

  GstEnginePipelineTest::StartFader(pipeline, 0, QTimeLine::Direction::Forward);
  EXPECT_DOUBLE_EQ(1.0, GstEnginePipelineTest::FaderVolume(pipeline));

  // It replaces a fade which is not finished, that isn't reported anymore.
  GstEnginePipelineTest::StartFader(pipeline, 2000, QTimeLine::Direction::Backward);
  GstEnginePipelineTest::StartFader(pipeline, 0, QTimeLine::Direction::Backward);
  EXPECT_DOUBLE_EQ(0.0, GstEnginePipelineTest::FaderVolume(pipeline));
  QTest::qWait(600);
  EXPECT_EQ(2, finished);
  EXPECT_DOUBLE_EQ(0.0, GstEnginePipelineTest::FaderVolume(pipeline));

}

// The source-setup handler of the test, it tries to lock the next URL lock while the source of the next URI is set up.
struct NextUrlSourceSetup {
  QMutex *mutex_next_url = nullptr;
  // Set when playbin3 emitted about-to-finish, playbin3 only sets up the source of the next URI right away after it.
  std::atomic<bool> about_to_finish {false};
  // Set from the main thread while the next URL is set, the source of the current URI is set up before.
  std::atomic<bool> setting_next_url {false};
  std::thread::id setting_next_url_thread_id;
  std::atomic<int> source_setups {0};
  // The source setups in the thread setting the next URL, while it's set.
  std::atomic<int> source_setups_while_setting_next_url {0};
  std::atomic<int> locked_source_setups {0};
};

void NextUrlAboutToFinishCallback(GstElement *playbin, gpointer data) {

  Q_UNUSED(playbin)

  reinterpret_cast<NextUrlSourceSetup*>(data)->about_to_finish = true;

}

void NextUrlSourceSetupCallback(GstElement *playbin, GstElement *source, gpointer data) {

  Q_UNUSED(playbin)
  Q_UNUSED(source)

  NextUrlSourceSetup *next_url_source_setup = reinterpret_cast<NextUrlSourceSetup*>(data);
  if (!next_url_source_setup->setting_next_url.load()) return;

  if (std::this_thread::get_id() == next_url_source_setup->setting_next_url_thread_id) {
    ++next_url_source_setup->source_setups_while_setting_next_url;
  }

  // Another thread only holds the lock briefly, the thread setting the next URI held it until the source was set up, which never happens while waiting in the same thread.
  if (next_url_source_setup->mutex_next_url->tryLock(2000)) {
    next_url_source_setup->mutex_next_url->unlock();
    ++next_url_source_setup->locked_source_setups;
  }
  ++next_url_source_setup->source_setups;

}

// Regression test: the next URI was set while holding the next URL lock, playbin3 sets up the source of the next URI right away when the current stream is about to finish, and the source setup took the URL lock, which is taken before the next URL lock elsewhere, so the locks were taken in the opposite order, which could deadlock.
TEST(GstEnginePipelineTest, NextUrlIsSetWithoutHoldingNextUrlLock) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  // The handlers aren't disconnected by the pipeline, so this is declared before it, and is deleted after it.
  NextUrlSourceSetup next_url_source_setup;

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  if (!GstEnginePipelineTest::UsesPlaybin3(pipeline)) {
    GTEST_SKIP() << "playbin3 is not supported by this GStreamer version.";
  }

  // The stream is played in real time, so it doesn't finish right away, and playbin3 has time to set up the next stream before the pipeline is deleted.
  GstEnginePipelineTest::SyncAudioSink(pipeline);

  next_url_source_setup.mutex_next_url = GstEnginePipelineTest::MutexNextUrl(pipeline);
  GstEnginePipelineTest::ConnectPlaybinSignal(pipeline, "about-to-finish", G_CALLBACK(NextUrlAboutToFinishCallback), &next_url_source_setup);
  GstEnginePipelineTest::ConnectPlaybinSignal(pipeline, "source-setup", G_CALLBACK(NextUrlSourceSetupCallback), &next_url_source_setup);

  bool end_of_stream = false;
  QObject::connect(&pipeline, &GstEnginePipeline::EndOfStreamReached, &pipeline, [&end_of_stream](const int pipeline_id, const bool has_next_track) {
    Q_UNUSED(pipeline_id)
    if (!has_next_track) end_of_stream = true;
  });

  // The test file is so short that playbin3 emits about-to-finish while prerolling, the pipeline ignores it at the start of the stream.
  pipeline.Play(false, 0);
  ASSERT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PLAYING; }));
  ASSERT_TRUE(WaitFor([&next_url_source_setup]() { return next_url_source_setup.about_to_finish.load(); }));

  // The next URL is set when the current stream is about to finish, like the player does.
  next_url_source_setup.setting_next_url_thread_id = std::this_thread::get_id();
  next_url_source_setup.setting_next_url = true;
  GstEnginePipelineTest::SetAboutToFinish(pipeline);
  pipeline.PrepareNextUrl(url, url, url.toEncoded(), 0, 0, 0.0);
  const int source_setups_while_setting_next_url = next_url_source_setup.source_setups_while_setting_next_url.load();
  next_url_source_setup.setting_next_url = false;

  // playbin3 set up the source of the next URI while it was set, in the same thread, so the source setup ran while the next URL was set.
  ASSERT_GT(source_setups_while_setting_next_url, 0);
  EXPECT_EQ(next_url_source_setup.source_setups.load(), next_url_source_setup.locked_source_setups.load());

  // playbin3 is still setting up the next stream, setting the pipeline to NULL while it's set up can deadlock in GStreamer, so the pipeline is only deleted after the stream finished.
  EXPECT_TRUE(WaitFor([&end_of_stream]() { return end_of_stream; }));

}

// Regression test: the equalizer shows the preamp in dB like the bands, from -24 dB to +12 dB, but it was applied as a volume from 0.0 to 2.0, so -100 was silence, and +100 was +6 dB.
TEST(GstEnginePipelineTest, EqualizerPreampIsAppliedInDecibels) {

  InitializeGStreamer();

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_equalizer_enabled(true);

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  ASSERT_TRUE(QFile::exists(res.fileName()));
  const QUrl url = QUrl::fromLocalFile(res.fileName());
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

  const QList<int> band_gains = QList<int>(10, 0);

  pipeline.SetEqualizerParams(0, band_gains);
  EXPECT_DOUBLE_EQ(1.0, GstEnginePipelineTest::EqualizerPreampVolume(pipeline));

  // -100 is -24 dB.
  pipeline.SetEqualizerParams(-100, band_gains);
  EXPECT_NEAR(std::pow(10.0, -24.0 / 20.0), GstEnginePipelineTest::EqualizerPreampVolume(pipeline), 1e-6);

  // -50 is -12 dB.
  pipeline.SetEqualizerParams(-50, band_gains);
  EXPECT_NEAR(std::pow(10.0, -12.0 / 20.0), GstEnginePipelineTest::EqualizerPreampVolume(pipeline), 1e-6);

  // 100 is +12 dB.
  pipeline.SetEqualizerParams(100, band_gains);
  EXPECT_NEAR(std::pow(10.0, 12.0 / 20.0), GstEnginePipelineTest::EqualizerPreampVolume(pipeline), 1e-6);

  // The preamp is not applied when the equalizer is disabled.
  pipeline.set_equalizer_enabled(false);
  EXPECT_DOUBLE_EQ(1.0, GstEnginePipelineTest::EqualizerPreampVolume(pipeline));

}

}  // namespace

// Regression test: the analyzer reads interleaved stereo, but the buffers were passed on with the channels of the stream, so the samples of the other channels were read as later samples, and mono and surround sound showed a wrong spectrum.
TEST(GstEnginePipelineTest, MonoAnalyzerBufferIsMixedToStereo) {

  InitializeGStreamer();

  TestBufferConsumer consumer;
  GstEnginePipeline pipeline;
  pipeline.AddBufferConsumer(&consumer);

  GstEnginePipelineTest::ProbeInt16Buffer(pipeline, 1, { 100, -200, 300 });

  EXPECT_EQ(u"S16LE"_s, consumer.format_);
  EXPECT_EQ(QList<int16_t>({ 100, 100, -200, -200, 300, 300 }), consumer.samples_);

}

TEST(GstEnginePipelineTest, SurroundAnalyzerBufferIsMixedToStereo) {

  InitializeGStreamer();

  TestBufferConsumer consumer;
  GstEnginePipeline pipeline;
  pipeline.AddBufferConsumer(&consumer);

  // Two frames with 6 channels, like 5.1 surround sound.
  GstEnginePipelineTest::ProbeInt16Buffer(pipeline, 6, { 600, 0, 0, 0, 0, 0, 60, 60, 60, 60, -60, -60 });

  EXPECT_EQ(u"S16LE"_s, consumer.format_);
  EXPECT_EQ(QList<int16_t>({ 100, 100, 20, 20 }), consumer.samples_);

}

// Regression test: the analyzer always uses the same number of samples, so with a high sample rate it showed frequencies far above what can be heard, and the others squeezed together.
TEST(GstEnginePipelineTest, HighSampleRateAnalyzerBufferIsReduced) {

  InitializeGStreamer();

  TestBufferConsumer consumer;
  GstEnginePipeline pipeline;
  pipeline.AddBufferConsumer(&consumer);

  const QList<int16_t> samples { 100, 300, 200, 400, -100, -100, -300, -300, 32767, 32767, 32767, 32767, -32768, -32768, -32768, -32768 };

  for (const int rate : { 44100, 48000, 64000 }) {
    SCOPED_TRACE(rate);
    consumer.samples_.clear();
    GstEnginePipelineTest::ProbeInt16Buffer(pipeline, 2, samples, rate);
    EXPECT_EQ(samples, consumer.samples_);
  }

  for (const int rate : { 88200, 96000 }) {
    SCOPED_TRACE(rate);
    consumer.samples_.clear();
    GstEnginePipelineTest::ProbeInt16Buffer(pipeline, 2, samples, rate);
    EXPECT_EQ(QList<int16_t>({ 250, 250, -200, -200, 32767, 32767, -32768, -32768 }), consumer.samples_);
  }

  for (const int rate : { 176400, 192000 }) {
    SCOPED_TRACE(rate);
    consumer.samples_.clear();
    GstEnginePipelineTest::ProbeInt16Buffer(pipeline, 2, samples, rate);
    EXPECT_EQ(QList<int16_t>({ 25, 25, 0, 0 }), consumer.samples_);
  }

}

// The analyzer uses the running time to show the audio when it's heard.
TEST(GstEnginePipelineTest, AnalyzerBufferHasRunningTime) {

  InitializeGStreamer();

  // Like after a seek to 2 seconds, in a stream which already played for 5 seconds.
  GstPad *pad = gst_pad_new("src", GST_PAD_SRC);
  ASSERT_TRUE(gst_pad_set_active(pad, true));
  EXPECT_EQ(GST_CLOCK_TIME_NONE, GstEnginePipelineTest::BufferRunningTime(pad, 3 * GST_SECOND));
  GstSegment segment;
  gst_segment_init(&segment, GST_FORMAT_TIME);
  segment.start = 2 * GST_SECOND;
  segment.base = 5 * GST_SECOND;
  gst_pad_push_event(pad, gst_event_new_stream_start("test"));
  gst_pad_push_event(pad, gst_event_new_segment(&segment));

  EXPECT_EQ(6 * GST_SECOND, GstEnginePipelineTest::BufferRunningTime(pad, 3 * GST_SECOND));
  EXPECT_EQ(GST_CLOCK_TIME_NONE, GstEnginePipelineTest::BufferRunningTime(pad, GST_CLOCK_TIME_NONE));

  gst_pad_set_active(pad, false);
  gst_object_unref(pad);

}

TEST(GstEnginePipelineTest, StereoAnalyzerBufferIsUnchanged) {

  InitializeGStreamer();

  TestBufferConsumer consumer;
  GstEnginePipeline pipeline;
  pipeline.AddBufferConsumer(&consumer);

  GstEnginePipelineTest::ProbeInt16Buffer(pipeline, 2, { 1, 2, 3, 4 });

  EXPECT_EQ(u"S16LE"_s, consumer.format_);
  EXPECT_EQ(QList<int16_t>({ 1, 2, 3, 4 }), consumer.samples_);

}

// Regression test: the channels of a non-interleaved buffer, like for M4A when volume control is off, were read one after the other, so the analyzer showed the wrong frequencies.
TEST(GstEnginePipelineTest, NonInterleavedAnalyzerBufferIsInterleaved) {

  InitializeGStreamer();

  TestBufferConsumer consumer;
  GstEnginePipeline pipeline;
  pipeline.AddBufferConsumer(&consumer);

  GstEnginePipelineTest::ProbeNonInterleavedBuffer<int16_t>(pipeline, GST_AUDIO_FORMAT_S16LE, { { 1, 2, 3 }, { -1, -2, -3 } });
  EXPECT_EQ(u"S16LE"_s, consumer.format_);
  EXPECT_EQ(QList<int16_t>({ 1, -1, 2, -2, 3, -3 }), consumer.samples_);

  GstEnginePipelineTest::ProbeNonInterleavedBuffer<float>(pipeline, GST_AUDIO_FORMAT_F32LE, { { 0.5F, 0.25F }, { -0.5F, -0.25F } });
  EXPECT_EQ(u"S16LE"_s, consumer.format_);
  EXPECT_EQ(QList<int16_t>({ 16384, -16384, 8192, -8192 }), consumer.samples_);

  GstEnginePipelineTest::ProbeNonInterleavedBuffer<int16_t>(pipeline, GST_AUDIO_FORMAT_S16LE, { { 7, 8 } });
  EXPECT_EQ(QList<int16_t>({ 7, 7, 8, 8 }), consumer.samples_);

  GstEnginePipelineTest::ProbeNonInterleavedBuffer<int16_t>(pipeline, GST_AUDIO_FORMAT_S16LE, { { 300, 30 }, { 0, 30 }, { 0, -30 } });
  EXPECT_EQ(QList<int16_t>({ 100, 100, 10, 10 }), consumer.samples_);

}

TEST(GstEnginePipelineTest, StartTimeIsKeptWhenPausedBeforePlayingAfterSeek) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  for (const bool playbin3 : {true, false}) {
    GstEnginePipeline pipeline;
    pipeline.set_output_device(u"fakesink"_s, QVariant());
    pipeline.set_playbin3_enabled(playbin3);
    QString error;
    ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
    GstEnginePipelineTest::SyncAudioSink(pipeline);
    pipeline.SetState(GST_STATE_PLAYING);
    ASSERT_TRUE(WaitFor([&pipeline]() { return pipeline.state() == GST_STATE_PLAYING; }));
    QThread::msleep(300);

    EXPECT_LT(GstEnginePipelineTest::PauseBeforePlayingAfterSeek(pipeline, 0), 100 * GST_MSECOND);

    // The start time is updated when it's paused after it was playing.
    EXPECT_GE(GstEnginePipelineTest::PlayAndPause(pipeline, 200), 200 * GST_MSECOND);
  }

}

TEST(GstEnginePipelineTest, SourceIsOnlyStoppedWhenNextUriIsReset) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_playbin3_enabled(false);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

  EXPECT_EQ(GST_STATE_READY, GstEnginePipelineTest::RemoveSource(pipeline, false));
  EXPECT_EQ(GST_STATE_NULL, GstEnginePipelineTest::RemoveSource(pipeline, true));

}

#ifdef HAVE_SPOTIFY

namespace {

// A source with the properties of the Spotify source, which can have any URI.
struct TestUriSource {
  GstElement element;
  gchar *uri;
  gchar *access_token;
  gchar *bitrate;
};

struct TestUriSourceClass {
  GstElementClass element_class;
};

GstURIType TestUriSourceUriType(const GType type) {

  Q_UNUSED(type)

  return GST_URI_SRC;

}

const gchar *const *TestUriSourceProtocols(const GType type) {

  Q_UNUSED(type)

  static const gchar *const protocols[] = {"spotify", "file", nullptr};
  return protocols;

}

gchar *TestUriSourceUri(GstURIHandler *handler) {
  return g_strdup(reinterpret_cast<TestUriSource*>(handler)->uri);
}

gboolean TestUriSourceSetUri(GstURIHandler *handler, const gchar *uri, GError **error) {

  Q_UNUSED(error)

  TestUriSource *source = reinterpret_cast<TestUriSource*>(handler);
  g_free(source->uri);
  source->uri = g_strdup(uri);

  return TRUE;

}

void TestUriSourceUriHandlerInit(gpointer iface, gpointer data) {

  Q_UNUSED(data)

  GstURIHandlerInterface *uri_handler = static_cast<GstURIHandlerInterface*>(iface);
  uri_handler->get_type = TestUriSourceUriType;
  uri_handler->get_protocols = TestUriSourceProtocols;
  uri_handler->get_uri = TestUriSourceUri;
  uri_handler->set_uri = TestUriSourceSetUri;

}

void TestUriSourceSetProperty(GObject *object, const guint property_id, const GValue *value, GParamSpec *param_spec) {

  Q_UNUSED(param_spec)

  TestUriSource *source = reinterpret_cast<TestUriSource*>(object);
  gchar **property = property_id == 1 ? &source->access_token : &source->bitrate;
  g_free(*property);
  *property = g_value_dup_string(value);

}

void TestUriSourceFinalize(GObject *object) {

  TestUriSource *source = reinterpret_cast<TestUriSource*>(object);
  g_free(source->uri);
  g_free(source->access_token);
  g_free(source->bitrate);

  G_OBJECT_CLASS(g_type_class_peek(GST_TYPE_ELEMENT))->finalize(object);

}

void TestUriSourceClassInit(gpointer source_class, gpointer data) {

  Q_UNUSED(data)

  GObjectClass *object_class = G_OBJECT_CLASS(source_class);
  object_class->set_property = TestUriSourceSetProperty;
  object_class->finalize = TestUriSourceFinalize;
  g_object_class_install_property(object_class, 1, g_param_spec_string("access-token", nullptr, nullptr, nullptr, G_PARAM_WRITABLE));
  g_object_class_install_property(object_class, 2, g_param_spec_string("bitrate", nullptr, nullptr, nullptr, G_PARAM_WRITABLE));

}

// The members are zero when the source is created.
GType TestUriSourceType() {

  static const GType type = []() {
    const GType source_type = g_type_register_static_simple(GST_TYPE_ELEMENT, "TestUriSource", sizeof(TestUriSourceClass), TestUriSourceClassInit, sizeof(TestUriSource), nullptr, static_cast<GTypeFlags>(0));
    const GInterfaceInfo uri_handler_info = {TestUriSourceUriHandlerInit, nullptr, nullptr};
    g_type_add_interface_static(source_type, GST_TYPE_URI_HANDLER, &uri_handler_info);
    return source_type;
  }();
  return type;

}

}  // namespace

// Regression test: the source of a preloaded Spotify song got no access token when the current song was not from Spotify, so the song failed to preload.
TEST(GstEnginePipelineTest, SpotifyAccessTokenIsSetForSourceOfNextUrl) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());
  const QUrl spotify_url(u"spotify:track:test"_s);

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_spotify_access_token(u"token"_s);
  pipeline.set_spotify_bitrate(SpotifySettings::Bitrate::Bitrate320);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

  // The next song is from Spotify, the current song isn't.
  TestUriSource *spotify_source = static_cast<TestUriSource*>(g_object_new(TestUriSourceType(), nullptr));
  gst_object_ref_sink(spotify_source);
  ASSERT_TRUE(gst_uri_handler_set_uri(GST_URI_HANDLER(spotify_source), "spotify:track:test", nullptr));
  GstEnginePipelineTest::SetupSource(pipeline, GST_ELEMENT(spotify_source));
  EXPECT_STREQ("token", spotify_source->access_token);
  EXPECT_STREQ("320", spotify_source->bitrate);
  gst_object_unref(spotify_source);

  // The current song is from Spotify, the next song isn't.
  GstEnginePipelineTest::SetCurrentUrls(pipeline, spotify_url, spotify_url);
  TestUriSource *file_source = static_cast<TestUriSource*>(g_object_new(TestUriSourceType(), nullptr));
  gst_object_ref_sink(file_source);
  ASSERT_TRUE(gst_uri_handler_set_uri(GST_URI_HANDLER(file_source), "file:///next.wav", nullptr));
  GstEnginePipelineTest::SetupSource(pipeline, GST_ELEMENT(file_source));
  EXPECT_EQ(nullptr, file_source->access_token);
  EXPECT_EQ(nullptr, file_source->bitrate);
  gst_object_unref(file_source);

}

#endif  // HAVE_SPOTIFY

// Regression test: when the last section of a file with a CUE sheet was short, the file was set as the next uri before that section started, and was played again from the start after it.
TEST(GstEnginePipelineTest, NextSectionOfSameFileIsNotSetAsNextUri) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());
  const QByteArray gst_url = url.toEncoded();
  const qint64 end_offset_nanosec = 5 * kNsecPerSec;

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, gst_url, 0, end_offset_nanosec, 0.0, error)) << error.toStdString();

  // The next section continues where the current section ends.
  pipeline.PrepareNextUrl(url, url, gst_url, end_offset_nanosec, 8 * kNsecPerSec, 0.0);
  GstEnginePipelineTest::AboutToFinish(pipeline);
  EXPECT_TRUE(pipeline.NextUrlContinuesCurrentUrl());
  EXPECT_FALSE(GstEnginePipelineTest::NextUriSet(pipeline));

  // The stream was already completely read, so another file is not set either.
  const QUrl next_url(u"file:///next.wav"_s);
  pipeline.PrepareNextUrl(next_url, next_url, next_url.toEncoded(), 0, 0, 0.0);
  EXPECT_FALSE(GstEnginePipelineTest::NextUriSet(pipeline));

  // Another section of the same file doesn't continue the current section.
  pipeline.PrepareNextUrl(url, url, gst_url, 0, 3 * kNsecPerSec, 0.0);
  GstEnginePipelineTest::AboutToFinish(pipeline);
  EXPECT_FALSE(pipeline.NextUrlContinuesCurrentUrl());
  EXPECT_TRUE(GstEnginePipelineTest::NextUriSet(pipeline));

}

// Regression test: the end of the current track was cut off when the next track started later in its file, like a CUE section, the next URI was set, and the seek to the start of the section dropped the audio which was still in the buffer of the audio device.
TEST(GstEnginePipelineTest, NextUrlWithOffsetIsNotSetAsNextUri) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());
  const QUrl next_url(u"file:///next.wav"_s);

  for (const bool playbin3 : {true, false}) {
    SCOPED_TRACE(playbin3);
    GstEnginePipeline pipeline;
    pipeline.set_output_device(u"fakesink"_s, QVariant());
    pipeline.set_playbin3_enabled(playbin3);
    QString error;
    ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

    pipeline.PrepareNextUrl(next_url, next_url, next_url.toEncoded(), 3 * kNsecPerSec, 8 * kNsecPerSec, 0.0);
    GstEnginePipelineTest::AboutToFinish(pipeline);
    EXPECT_FALSE(GstEnginePipelineTest::NextUriSet(pipeline));

    // The next track changed to the start of a file.
    pipeline.PrepareNextUrl(next_url, next_url, next_url.toEncoded(), 0, 3 * kNsecPerSec, 0.0);
    GstEnginePipelineTest::AboutToFinish(pipeline);
    EXPECT_TRUE(GstEnginePipelineTest::NextUriSet(pipeline));
  }

}

// Regression test: with playbin, playback stopped at the end of the current track when the next URL was prepared after the track was about to finish.
TEST(GstEnginePipelineTest, NextUriIsNotSetAfterAboutToFinishWithPlaybin) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  for (const bool playbin3 : {true, false}) {
    GstEnginePipeline pipeline;
    pipeline.set_output_device(u"fakesink"_s, QVariant());
    pipeline.set_playbin3_enabled(playbin3);
    QString error;
    ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();

    // The callback already returned, playbin3 still starts the next stream then.
    GstEnginePipelineTest::SetAboutToFinish(pipeline);
    pipeline.PrepareNextUrl(url, url, url.toEncoded(), 0, 0, 0.0);
    EXPECT_EQ(GstEnginePipelineTest::UsesPlaybin3(pipeline), GstEnginePipelineTest::NextUriSet(pipeline));

    // The current track can be about to finish again after seeking back, the prepared URL is set then.
    GstEnginePipelineTest::AboutToFinish(pipeline);
    EXPECT_TRUE(GstEnginePipelineTest::NextUriSet(pipeline));
  }

}

// Regression test: the change from the last section of a file to the next song wasn't gapless when the file was a fraction of a millisecond longer than the end of the section, which is rounded to milliseconds.
TEST(GstEnginePipelineTest, LastSectionIsPlayedToEndOfStream) {

  InitializeGStreamer();

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());
  const QUrl next_url(u"file:///next.wav"_s);
  const qint64 end_offset_nanosec = 20 * kNsecPerSec;
  const qint64 length_nanosec = end_offset_nanosec + 400000;

  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, end_offset_nanosec, 0.0, error)) << error.toStdString();

  // The next song isn't set, so the section ends at its end.
  EXPECT_TRUE(GstEnginePipelineTest::SectionEndsWithBufferUntil(pipeline, length_nanosec));

  // The next song starts when the stream ended.
  GstEnginePipelineTest::SetNextUrlAfterSection(pipeline, next_url, 0, end_offset_nanosec, length_nanosec);
  EXPECT_FALSE(GstEnginePipelineTest::SectionEndsWithBufferUntil(pipeline, length_nanosec));

  // The next song starts later in its file.
  GstEnginePipelineTest::SetNextUrlAfterSection(pipeline, next_url, 5 * kNsecPerSec, end_offset_nanosec, length_nanosec);
  EXPECT_TRUE(GstEnginePipelineTest::SectionEndsWithBufferUntil(pipeline, length_nanosec));

  // There is another section after the current section.
  GstEnginePipelineTest::SetNextUrlAfterSection(pipeline, next_url, 0, end_offset_nanosec, end_offset_nanosec + 2 * kNsecPerSec);
  EXPECT_TRUE(GstEnginePipelineTest::SectionEndsWithBufferUntil(pipeline, length_nanosec));

}

// Regression test: the end of a CUE section was cut off when the next song wasn't the next section of the same file, the track was ended when the last audio was still in the pipeline and the audio device.
TEST(GstEnginePipelineTest, SectionIsPlayedToItsEnd) {

  InitializeGStreamer();

  // The end of the section is inside a buffer.
  constexpr qint64 kEndOffsetMsec = 437;
  constexpr qint64 kSeekMsec = 200;
  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  for (const bool playbin3 : {false, true}) {
    SCOPED_TRACE(playbin3);
    GstEnginePipelineTest::SinkStream sink_stream;
    GstEnginePipeline pipeline;
    pipeline.set_output_device(u"fakesink"_s, QVariant());
    pipeline.set_playbin3_enabled(playbin3);
    pipeline.set_device_warmup_duration_ms(0, 0);
    QString error;
    ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, kEndOffsetMsec * kNsecPerMsec, 0.0, error)) << error.toStdString();
    GstEnginePipelineTest::SyncAudioSink(pipeline);
    GstEnginePipelineTest::WatchSinkStream(pipeline, sink_stream);
    int track_ended = 0;
    QObject::connect(&pipeline, &GstEnginePipeline::EndOfStreamReached, &pipeline, [&track_ended, &sink_stream](const int pipeline_id, const bool has_next_track) {
      Q_UNUSED(pipeline_id)
      EXPECT_FALSE(has_next_track);
      EXPECT_TRUE(sink_stream.eos);
      ++track_ended;
    });

    pipeline.Play(false, 0);
    ASSERT_TRUE(WaitFor([&track_ended]() { return track_ended > 0; }));
    const quint64 rate = GstEnginePipelineTest::SinkRate(pipeline);
    ASSERT_GT(rate, 0U);
    EXPECT_NEAR(static_cast<double>(kEndOffsetMsec) / 1000.0, static_cast<double>(sink_stream.frames) / static_cast<double>(rate), 0.001);

    // Seeking back continues the stream, which was held at the end of the section.
    ProcessEventsFor(100);
    track_ended = 0;
    EXPECT_TRUE(pipeline.Seek(kSeekMsec * kNsecPerMsec));
    ASSERT_TRUE(WaitFor([&track_ended]() { return track_ended > 0; }));
    EXPECT_NEAR(static_cast<double>(kEndOffsetMsec - kSeekMsec) / 1000.0, static_cast<double>(sink_stream.frames) / static_cast<double>(rate), 0.001);
  }

}

// Regression test: the start of the next track was played with the gain for the loudness normalization of the previous track, the gain was only changed after the next track started.
TEST(GstEnginePipelineTest, LoudnessNormalizingGainChangesWithTheTrack) {

  InitializeGStreamer();

  constexpr quint32 kRate = 44100;
  constexpr qint64 kSectionEndMsec = 437;
  constexpr double kNextGain = -20.0;

  // One second with the same level.
  QTemporaryFile file;
  ASSERT_TRUE(file.open());
  QDataStream stream(&file);
  stream.setByteOrder(QDataStream::LittleEndian);
  constexpr quint32 kDataSize = kRate * 2;
  stream.writeRawData("RIFF", 4);
  stream << static_cast<quint32>(36 + kDataSize);
  stream.writeRawData("WAVEfmt ", 8);
  stream << static_cast<quint32>(16) << static_cast<quint16>(1) << static_cast<quint16>(1) << kRate << static_cast<quint32>(kRate * 2) << static_cast<quint16>(2) << static_cast<quint16>(16);
  stream.writeRawData("data", 4);
  stream << kDataSize;
  for (quint32 i = 0; i < kRate; ++i) {
    stream << static_cast<qint16>(8000);
  }
  file.close();
  const QUrl url = QUrl::fromLocalFile(file.fileName());

  for (const bool playbin3 : {false, true}) {
    for (const bool section : {false, true}) {
      SCOPED_TRACE(QStringLiteral("playbin3: %1 section: %2").arg(playbin3).arg(section).toStdString());
      const qint64 section_end_nanosec = section ? kSectionEndMsec * kNsecPerMsec : 0;
      GstEnginePipelineTest::SinkLevels sink_levels;
      GstEnginePipeline pipeline;
      pipeline.set_output_device(u"fakesink"_s, QVariant());
      pipeline.set_playbin3_enabled(playbin3);
      pipeline.set_device_warmup_duration_ms(0, 0);
      pipeline.set_ebur128_loudness_normalization(true, true);
      QString error;
      ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, section_end_nanosec, 0.0, error)) << error.toStdString();
      GstEnginePipelineTest::SyncAudioSink(pipeline);
      GstEnginePipelineTest::WatchSinkLevels(pipeline, sink_levels);
      bool finished = false;
      QObject::connect(&pipeline, &GstEnginePipeline::EndOfStreamReached, &pipeline, [&finished](const int pipeline_id, const bool has_next_track) {
        Q_UNUSED(pipeline_id)
        if (!has_next_track) finished = true;
      });

      pipeline.PrepareNextUrl(url, url, url.toEncoded(), section_end_nanosec, 0, kNextGain);
      if (!section) {
        GstEnginePipelineTest::SetNextUrlWhenAboutToFinishAtStart(pipeline);
      }
      pipeline.Play(false, 0);
      ASSERT_TRUE(WaitFor([&finished]() { return finished; }));

      const quint64 first_frames = section ? static_cast<quint64>(kSectionEndMsec) * kRate / 1000 : kRate;
      const quint64 next_frames = section ? kRate - first_frames : kRate;
      EXPECT_NEAR(static_cast<double>(first_frames), static_cast<double>(sink_levels.loud_frames), 2.0);
      EXPECT_NEAR(static_cast<double>(next_frames), static_cast<double>(sink_levels.quiet_frames), 2.0);
      EXPECT_EQ(0U, sink_levels.loud_frames_after_quiet_frames);
      EXPECT_DOUBLE_EQ(kNextGain, pipeline.ebur128_loudness_normalizing_gain_db());
    }
  }

}

// Regression test: tracks which are made louder by the loudness normalization were clipped.
TEST(GstEnginePipelineTest, LoudnessNormalizationDoesNotClip) {

  InitializeGStreamer();

  constexpr quint32 kRate = 44100;
  constexpr double kLevel = 29491.0 / 32768.0;
  constexpr double kGain = 6.0;

  // One second with the same level.
  QTemporaryFile file;
  ASSERT_TRUE(file.open());
  QDataStream stream(&file);
  stream.setByteOrder(QDataStream::LittleEndian);
  constexpr quint32 kDataSize = kRate * 2;
  stream.writeRawData("RIFF", 4);
  stream << static_cast<quint32>(36 + kDataSize);
  stream.writeRawData("WAVEfmt ", 8);
  stream << static_cast<quint32>(16) << static_cast<quint16>(1) << static_cast<quint16>(1) << kRate << static_cast<quint32>(kRate * 2) << static_cast<quint16>(2) << static_cast<quint16>(16);
  stream.writeRawData("data", 4);
  stream << kDataSize;
  for (quint32 i = 0; i < kRate; ++i) {
    stream << static_cast<qint16>(29491);
  }
  file.close();
  const QUrl url = QUrl::fromLocalFile(file.fileName());

  for (const bool playbin3 : {false, true}) {
    for (const bool compression : {false, true}) {
      SCOPED_TRACE(QStringLiteral("playbin3: %1 compression: %2").arg(playbin3).arg(compression).toStdString());
      GstEnginePipelineTest::SinkLevels sink_levels;
      GstEnginePipeline pipeline;
      pipeline.set_output_device(u"fakesink"_s, QVariant());
      pipeline.set_playbin3_enabled(playbin3);
      pipeline.set_device_warmup_duration_ms(0, 0);
      pipeline.set_ebur128_loudness_normalization(true, compression);
      QString error;
      ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, kGain, error)) << error.toStdString();
      GstEnginePipelineTest::SyncAudioSink(pipeline);
      GstEnginePipelineTest::WatchSinkLevels(pipeline, sink_levels);
      bool finished = false;
      QObject::connect(&pipeline, &GstEnginePipeline::EndOfStreamReached, &pipeline, [&finished](const int pipeline_id, const bool has_next_track) {
        Q_UNUSED(pipeline_id)
        if (!has_next_track) finished = true;
      });

      // The peaks of the next track are not changed, since it's not made louder.
      pipeline.PrepareNextUrl(url, url, url.toEncoded(), 0, 0, 0.0);
      GstEnginePipelineTest::SetNextUrlWhenAboutToFinishAtStart(pipeline);
      pipeline.Play(false, 0);
      ASSERT_TRUE(WaitFor([&finished]() { return finished; }));

      EXPECT_NEAR(static_cast<double>(kRate * 2), static_cast<double>(sink_levels.loud_frames), 2.0);
      EXPECT_NEAR(kLevel, sink_levels.min_level, 0.0001);
      if (compression) {
        EXPECT_GT(sink_levels.max_level, 0.95);
        EXPECT_LE(sink_levels.max_level, 1.0);
      }
      else {
        EXPECT_NEAR(kLevel * std::pow(10.0, kGain / 20.0), sink_levels.max_level, 0.001);
      }
    }
  }

}

// Regression test: the volume was only changed once for each buffer, so a short fade, like when pausing, only had a few large steps.
TEST(GstEnginePipelineTest, ShortFadeIsSmooth) {

  InitializeGStreamer();

  constexpr quint32 kRate = 44100;
  constexpr quint32 kFrames = kRate * 3;
  constexpr double kLevel = 8000.0 / 32768.0;

  // Three seconds with the same level.
  QTemporaryFile file;
  ASSERT_TRUE(file.open());
  QDataStream stream(&file);
  stream.setByteOrder(QDataStream::LittleEndian);
  constexpr quint32 kDataSize = kFrames * 2;
  stream.writeRawData("RIFF", 4);
  stream << static_cast<quint32>(36 + kDataSize);
  stream.writeRawData("WAVEfmt ", 8);
  stream << static_cast<quint32>(16) << static_cast<quint16>(1) << static_cast<quint16>(1) << kRate << static_cast<quint32>(kRate * 2) << static_cast<quint16>(2) << static_cast<quint16>(16);
  stream.writeRawData("data", 4);
  stream << kDataSize;
  for (quint32 i = 0; i < kFrames; ++i) {
    stream << static_cast<qint16>(8000);
  }
  file.close();
  const QUrl url = QUrl::fromLocalFile(file.fileName());

  GstEnginePipelineTest::SinkSteps sink_steps;
  GstEnginePipelineTest::SinkTimestamps timestamps;
  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_device_warmup_duration_ms(0, 0);
  pipeline.set_fading_enabled(true);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  GstEnginePipelineTest::SyncAudioSink(pipeline);
  GstEnginePipelineTest::WatchFaderSteps(pipeline, sink_steps);
  GstEnginePipelineTest::WatchSinkTimestamps(pipeline, timestamps);
  int faded = 0;
  QObject::connect(&pipeline, &GstEnginePipeline::FaderFinished, &pipeline, [&faded]() { ++faded; });
  bool finished = false;
  QObject::connect(&pipeline, &GstEnginePipeline::EndOfStreamReached, &pipeline, [&finished]() { finished = true; });

  pipeline.Play(false, 0);
  ASSERT_TRUE(WaitFor([&pipeline]() { return pipeline.position() > 300 * kNsecPerMsec; }));
  GstEnginePipelineTest::StartFader(pipeline, 250, QTimeLine::Direction::Backward);
  ASSERT_TRUE(WaitFor([&faded]() { return faded == 1; }));
  GstEnginePipelineTest::StartFader(pipeline, 250, QTimeLine::Direction::Forward);
  ASSERT_TRUE(WaitFor([&finished]() { return finished; }));

  // Each step is at most 4 % of the volume.
  EXPECT_LT(sink_steps.max_step, kLevel * 0.05);
  EXPECT_NEAR(0.0, sink_steps.min_level, 0.001);
  EXPECT_NEAR(kLevel, sink_steps.level, 0.001);
  // Nothing is lost when the buffers are split.
  EXPECT_EQ(static_cast<quint64>(kFrames), sink_steps.frames);
  EXPECT_LT(timestamps.max_difference, 5 * GST_MSECOND);

}

namespace {

// The last sample which was played by the audio sink of the test.
std::atomic<int> g_last_played_sample = 0;

// When the last sample passed to the audio sink of the test is played.
std::chrono::steady_clock::time_point g_sink_end_time;

gboolean TestAudioSinkOpen(GstAudioSink *sink) {
  Q_UNUSED(sink)
  return TRUE;
}

gboolean TestAudioSinkPrepare(GstAudioSink *sink, GstAudioRingBufferSpec *spec) {
  Q_UNUSED(sink)
  Q_UNUSED(spec)
  return TRUE;
}

// Plays the samples in real time, a sleep which takes too long, like on macOS, makes the next one shorter, otherwise the audio is played too slowly.
gint TestAudioSinkWrite(GstAudioSink *sink, gpointer data, guint length) {
  Q_UNUSED(sink)
  const guint frames = length / 2;
  const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
  // Nothing was played for a while, like at the start.
  if (now - g_sink_end_time > std::chrono::milliseconds(200)) g_sink_end_time = now;
  g_sink_end_time += std::chrono::microseconds(static_cast<qint64>(frames) * 1000000LL / 44100LL);
  std::this_thread::sleep_until(g_sink_end_time);
  g_last_played_sample = std::abs(static_cast<int>(static_cast<const gint16*>(data)[frames - 1]));
  return static_cast<gint>(length);
}

guint TestAudioSinkDelay(GstAudioSink *sink) {
  Q_UNUSED(sink)
  return 0;
}

void TestAudioSinkReset(GstAudioSink *sink) {
  Q_UNUSED(sink)
}

void TestAudioSinkClassInit(gpointer klass, gpointer class_data) {
  Q_UNUSED(class_data)
  GstAudioSinkClass *audio_sink_class = GST_AUDIO_SINK_CLASS(klass);
  audio_sink_class->open = TestAudioSinkOpen;
  audio_sink_class->close = TestAudioSinkOpen;
  audio_sink_class->prepare = TestAudioSinkPrepare;
  audio_sink_class->unprepare = TestAudioSinkOpen;
  audio_sink_class->write = TestAudioSinkWrite;
  audio_sink_class->delay = TestAudioSinkDelay;
  audio_sink_class->reset = TestAudioSinkReset;
  GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
  gst_element_class_set_static_metadata(element_class, "Test audio sink", "Sink/Audio", "Plays the audio in real time", "Strawberry");
  GstCaps *caps = gst_caps_from_string("audio/x-raw, format = (string) S16LE, layout = (string) interleaved, rate = (int) 44100, channels = (int) 1");
  gst_element_class_add_pad_template(element_class, gst_pad_template_new("sink", GST_PAD_SINK, GST_PAD_ALWAYS, caps));
  gst_caps_unref(caps);
}

}  // namespace

// Regression test: a short fade out, like when pausing while the track is fading in, finished before it was played by the audio device, so the track was cut off instead.
TEST(GstEnginePipelineTest, FadeoutIsPlayedBeforeItFinishes) {

  InitializeGStreamer();

  static const GType type = g_type_register_static_simple(GST_TYPE_AUDIO_SINK, "StrawberryTestAudioSink", sizeof(GstAudioSinkClass), TestAudioSinkClassInit, sizeof(GstAudioSink), nullptr, static_cast<GTypeFlags>(0));
  ASSERT_TRUE(gst_element_register(nullptr, "strawberrytestaudiosink", GST_RANK_NONE, type));

  constexpr quint32 kRate = 44100;
  constexpr quint32 kFrames = kRate * 6;

  // Six seconds with the same level.
  QTemporaryFile file;
  ASSERT_TRUE(file.open());
  QDataStream stream(&file);
  stream.setByteOrder(QDataStream::LittleEndian);
  constexpr quint32 kDataSize = kFrames * 2;
  stream.writeRawData("RIFF", 4);
  stream << static_cast<quint32>(36 + kDataSize);
  stream.writeRawData("WAVEfmt ", 8);
  stream << static_cast<quint32>(16) << static_cast<quint16>(1) << static_cast<quint16>(1) << kRate << static_cast<quint32>(kRate * 2) << static_cast<quint16>(2) << static_cast<quint16>(16);
  stream.writeRawData("data", 4);
  stream << kDataSize;
  for (quint32 i = 0; i < kFrames; ++i) {
    stream << static_cast<qint16>(8000);
  }
  file.close();
  const QUrl url = QUrl::fromLocalFile(file.fileName());

  g_last_played_sample = 0;
  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"strawberrytestaudiosink"_s, QVariant());
  pipeline.set_device_warmup_duration_ms(0, 0);
  pipeline.set_fading_enabled(true);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  // More than the time which is always waited after a fade.
  GstEnginePipelineTest::SetSinkBufferTime(pipeline, 1000);
  bool faded = false;
  QObject::connect(&pipeline, &GstEnginePipeline::FaderFinished, &pipeline, [&faded]() { faded = true; });

  pipeline.Play(false, 0);
  ASSERT_TRUE(WaitFor([&pipeline]() { return pipeline.position() > kNsecPerSec; }));
  EXPECT_NEAR(8000, g_last_played_sample, 10);
  GstEnginePipelineTest::StartFader(pipeline, 30, QTimeLine::Direction::Backward);
  ASSERT_TRUE(WaitFor([&faded]() { return faded; }));
  EXPECT_LT(g_last_played_sample, 100);

}

// Regression test: a track without ReplayGain tags was played with the gain of the previous track when it was played gapless.
TEST(GstEnginePipelineTest, ReplayGainOfPreviousTrackIsNotUsed) {

  InitializeGStreamer();

  constexpr double kFallbackGain = -6.0;
  const auto set_replaygain = [](const QString &filename, const TagLib::PropertyMap &properties) {
    TagLib::FileRef fileref(QFile::encodeName(filename).constData());
    if (fileref.isNull()) return false;
    fileref.file()->setProperties(properties);
    return fileref.save();
  };

  for (const QString &resource : {u":/audio/strawberry.flac"_s, u":/audio/strawberry.ogg"_s}) {
    if (!HasGStreamerDecoder(resource.endsWith(".flac"_L1) ? "audio/x-flac" : "audio/x-vorbis")) continue;
    TemporaryResource res(resource);
    TemporaryResource res_track_gain(resource);
    TemporaryResource res_album_gain(resource);
    TagLib::PropertyMap properties;
    properties["REPLAYGAIN_TRACK_GAIN"] = TagLib::StringList("-3.00 dB");
    ASSERT_TRUE(set_replaygain(res_track_gain.fileName(), properties));
    properties["REPLAYGAIN_ALBUM_GAIN"] = TagLib::StringList("-12.00 dB");
    ASSERT_TRUE(set_replaygain(res_album_gain.fileName(), properties));
    const QUrl url = QUrl::fromLocalFile(res.fileName());
    const QUrl url_track_gain = QUrl::fromLocalFile(res_track_gain.fileName());
    const QUrl url_album_gain = QUrl::fromLocalFile(res_album_gain.fileName());

    for (const bool playbin3 : {false, true}) {
      for (const bool next_has_track_gain : {false, true}) {
        SCOPED_TRACE(QStringLiteral("%1 playbin3: %2 next has track gain: %3").arg(resource).arg(playbin3).arg(next_has_track_gain).toStdString());
        const QUrl next_url = next_has_track_gain ? url_track_gain : url;
        QList<double> gains;
        GstEnginePipeline pipeline;
        pipeline.set_output_device(u"fakesink"_s, QVariant());
        pipeline.set_playbin3_enabled(playbin3);
        pipeline.set_device_warmup_duration_ms(0, 0);
        pipeline.set_replaygain(true, 1, 0.0, kFallbackGain, true);
        QString error;
        ASSERT_TRUE(pipeline.InitFromUrl(url_album_gain, url_album_gain, url_album_gain.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
        GstEnginePipelineTest::SyncAudioSink(pipeline);
        GstEnginePipelineTest::WatchReplayGain(pipeline, gains);
        int next_tracks = 0;
        bool finished = false;
        QObject::connect(&pipeline, &GstEnginePipeline::EndOfStreamReached, &pipeline, [&next_tracks, &finished](const int pipeline_id, const bool has_next_track) {
          Q_UNUSED(pipeline_id)
          if (has_next_track) ++next_tracks;
          else finished = true;
        });

        pipeline.PrepareNextUrl(next_url, next_url, next_url.toEncoded(), 0, 0, 0.0);
        GstEnginePipelineTest::SetNextUrlWhenAboutToFinishAtStart(pipeline);
        pipeline.Play(false, 0);
        ASSERT_TRUE(WaitFor([&finished]() { return finished; }));
        EXPECT_EQ(1, next_tracks);
        ASSERT_EQ(2, gains.count());
        EXPECT_NEAR(-12.0, gains.at(0), 0.001);
        EXPECT_NEAR(next_has_track_gain ? -3.0 : kFallbackGain, gains.at(1), 0.001);
      }
    }
  }

}

// Regression test: with playbin3, audio was missing in a FLAC file which was played twice in a row, like when repeating a track, the decoder handled the headers of the file as audio the second time, so the timestamps were wrong.
TEST(GstEnginePipelineTest, SameFlacFileIsPlayedTwiceWithoutWrongTimestamps) {

  InitializeGStreamer();
  if (!HasGStreamerDecoder("audio/x-flac")) GTEST_SKIP() << "No FLAC decoder";

  TemporaryResource res(u":/audio/strawberry.flac"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  GstEnginePipelineTest::SinkTimestamps timestamps;
  std::atomic<bool> repeated = false;
  GstEnginePipeline pipeline;
  pipeline.set_output_device(u"fakesink"_s, QVariant());
  pipeline.set_playbin3_enabled(true);
  pipeline.set_device_warmup_duration_ms(0, 0);
  QString error;
  ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
  if (!GstEnginePipelineTest::UsesPlaybin3(pipeline)) {
    GTEST_SKIP() << "Only playbin3 uses the same decoder for the next track";
  }
  GstEnginePipelineTest::SyncAudioSink(pipeline);
  GstEnginePipelineTest::WatchSinkTimestamps(pipeline, timestamps);
  bool finished = false;
  QObject::connect(&pipeline, &GstEnginePipeline::EndOfStreamReached, &pipeline, [&finished](const int pipeline_id, const bool has_next_track) {
    Q_UNUSED(pipeline_id)
    if (!has_next_track) finished = true;
  });

  // The file is short, so it's about to finish at the start, which the pipeline ignores, so the URI is set here.
  GstEnginePipelineTest::RepeatUriOnce(pipeline, repeated);
  pipeline.Play(false, 0);
  ASSERT_TRUE(WaitFor([&finished]() { return finished; }));
  EXPECT_EQ(2, timestamps.streams);
  EXPECT_LT(timestamps.max_difference, 5 * GST_MSECOND);

}

// Regression test: the position in an MP3 file was estimated from the bitrate, so playback started in the loud part, which is before the offset.
TEST(GstEnginePipelineTest, SeeksToPositionInMp3WithVariableBitrate) {

  InitializeGStreamer();
  if (!HasGStreamerDecoder("audio/mpeg, mpegversion=(int)1, layer=(int)3")) GTEST_SKIP() << "No MP3 decoder";

  const TemporaryDataFile file(u"mp3"_s, CreateVariableBitrateMp3());
  const QUrl url = QUrl::fromLocalFile(file.fileName());

  // The loud part is from 64.8 to 97.2 seconds.
  for (const qint64 offset_sec : { 70, 110 }) {
    PeakBufferConsumer consumer;
    GstEnginePipeline pipeline;
    pipeline.set_output_device(u"fakesink"_s, QVariant());
    pipeline.set_device_warmup_duration_ms(0, 0);
    pipeline.AddBufferConsumer(&consumer);
    QString error;
    ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
    bool track_ended = false;
    QObject::connect(&pipeline, &GstEnginePipeline::EndOfStreamReached, &pipeline, [&track_ended]() { track_ended = true; });

    pipeline.Play(false, static_cast<quint64>(offset_sec) * GST_SECOND);
    ASSERT_TRUE(WaitFor([&track_ended]() { return track_ended; }));

    EXPECT_GT(consumer.peak_.load(), 0);
    if (offset_sec == 70) {
      EXPECT_GT(consumer.peak_.load(), 8000);
    }
    else {
      EXPECT_LT(consumer.peak_.load(), 2000);
    }
  }

}

#ifndef Q_OS_WIN32

namespace {

struct TestVolumeSinkValues {
  double volume = 1.0;
  gboolean mute = FALSE;
};

GQuark TestVolumeSinkQuark() {
  return g_quark_from_static_string("strawberry-test-volume-sink");
}

void TestVolumeSinkDeleteValues(gpointer data) {
  delete static_cast<TestVolumeSinkValues*>(data);
}

void TestVolumeSinkInit(GTypeInstance *instance, gpointer sink_class) {

  Q_UNUSED(sink_class)

  g_object_set_qdata_full(reinterpret_cast<GObject*>(instance), TestVolumeSinkQuark(), new TestVolumeSinkValues, TestVolumeSinkDeleteValues);

}

void TestVolumeSinkSetProperty(GObject *object, const guint property_id, const GValue *value, GParamSpec *param_spec) {

  Q_UNUSED(param_spec)

  TestVolumeSinkValues *values = static_cast<TestVolumeSinkValues*>(g_object_get_qdata(object, TestVolumeSinkQuark()));
  if (property_id == 1) {
    values->volume = g_value_get_double(value);
  }
  else {
    values->mute = g_value_get_boolean(value);
  }

}

void TestVolumeSinkGetProperty(GObject *object, const guint property_id, GValue *value, GParamSpec *param_spec) {

  Q_UNUSED(param_spec)

  const TestVolumeSinkValues *values = static_cast<TestVolumeSinkValues*>(g_object_get_qdata(object, TestVolumeSinkQuark()));
  if (property_id == 1) {
    g_value_set_double(value, values->volume);
  }
  else {
    g_value_set_boolean(value, values->mute);
  }

}

void TestVolumeSinkClassInit(gpointer sink_class, gpointer data) {

  Q_UNUSED(data)

  GObjectClass *object_class = G_OBJECT_CLASS(sink_class);
  object_class->set_property = TestVolumeSinkSetProperty;
  object_class->get_property = TestVolumeSinkGetProperty;
  g_object_class_install_property(object_class, 1, g_param_spec_double("volume", nullptr, nullptr, 0.0, 10.0, 1.0, G_PARAM_READWRITE));
  g_object_class_install_property(object_class, 2, g_param_spec_boolean("mute", nullptr, nullptr, FALSE, G_PARAM_READWRITE));

}

// Registers a fakesink which has its own volume, like pulsesink.
bool RegisterTestVolumeSink() {

  static const bool registered = []() {
    GstElement *fakesink = gst_element_factory_make("fakesink", nullptr);
    if (!fakesink) return false;
    const GType fakesink_type = G_OBJECT_TYPE(fakesink);
    gst_object_unref(fakesink);
    GTypeQuery type_query;
    g_type_query(fakesink_type, &type_query);
    const GType type = g_type_register_static_simple(fakesink_type, "TestVolumeSink", type_query.class_size, TestVolumeSinkClassInit, type_query.instance_size, TestVolumeSinkInit, static_cast<GTypeFlags>(0));
    return static_cast<bool>(gst_element_register(nullptr, "testvolumesink", GST_RANK_NONE, type));
  }();
  return registered;

}

}  // namespace

// Regression test: the volume was still set on an output which has its own volume, like PulseAudio, when the volume control was turned off, so the sound was reduced without a way to change it.
TEST(GstEnginePipelineTest, VolumeOfOutputIsOnlySetWithVolumeControl) {

  InitializeGStreamer();
  ASSERT_TRUE(RegisterTestVolumeSink());

  TemporaryResource res(u":/audio/strawberry.wav"_s);
  const QUrl url = QUrl::fromLocalFile(res.fileName());

  for (const bool volume_enabled : {false, true}) {
    SCOPED_TRACE(volume_enabled);
    GstEnginePipeline pipeline;
    pipeline.set_output_device(u"testvolumesink"_s, QVariant());
    pipeline.set_volume_enabled(volume_enabled);
    pipeline.set_volume_exponential(false);
    QString error;
    ASSERT_TRUE(pipeline.InitFromUrl(url, url, url.toEncoded(), 0, 0, 0.0, error)) << error.toStdString();
    pipeline.SetVolume(40);
    pipeline.SetMute(true);

    double volume = 0.0;
    gboolean mute = FALSE;
    g_object_get(G_OBJECT(GstEnginePipelineTest::AudioSink(pipeline)), "volume", &volume, "mute", &mute, nullptr);
    EXPECT_DOUBLE_EQ(volume_enabled ? 0.4 : 1.0, volume);
    EXPECT_EQ(volume_enabled, static_cast<bool>(mute));

    // The volume of the output is only followed with the volume control.
    int volume_changed = 0;
    QObject::connect(&pipeline, &GstEnginePipeline::VolumeChanged, &pipeline, [&volume_changed]() { ++volume_changed; });
    pipeline.Play(true, 0);
    ASSERT_TRUE(GstEnginePipelineTest::WaitForPipelineState(pipeline, GST_STATE_PAUSED));
    ProcessEventsFor(100);
    pipeline.SetVolume(40);
    g_object_set(G_OBJECT(GstEnginePipelineTest::AudioSink(pipeline)), "volume", 0.7, nullptr);
    EXPECT_EQ(volume_enabled ? 1 : 0, volume_changed);
  }

}

#endif  // Q_OS_WIN32
