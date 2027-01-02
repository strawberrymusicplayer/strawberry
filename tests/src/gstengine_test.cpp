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

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <thread>
#include <utility>

#include "gtest_include.h"

#include <gst/gst.h>
#include <gst/pbutils/pbutils.h>

#include <QAbstractEventDispatcher>
#include <QFile>
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFuture>
#include <QFutureWatcher>
#include <QList>
#include <QMutexLocker>
#include <QScopeGuard>
#include <QSemaphore>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QString>
#include <QTimeLine>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "constants/timeconstants.h"
#include "constants/backendsettings.h"
#include "core/taskmanager.h"
#include "settings/settings.h"
#include "engine/enginebase.h"
#include "engine/gstengine.h"
#include "engine/gstenginepipeline.h"
#include "engine/gststartup.h"
#include "gststartup_test_utils.h"

#include "test_utils.h"
#include "environmentvariablerestorer.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

// Declared at file scope so that GstEngine's "friend class GstEngineTest;" resolves to this class.
class GstEngineTest {
 public:
  static void SetOutput(GstEngine &engine, const QString &output) { engine.output_ = output; }

  // Sets the buffer the scope is taken from, like when a buffer was received from the pipeline, the engine takes the reference.
  static void SetScopeBuffer(GstEngine &engine, GstBuffer *buffer, const QString &format) {
    if (engine.latest_buffer_) gst_buffer_unref(engine.latest_buffer_);
    engine.latest_buffer_ = buffer;
    engine.buffer_format_ = format;
    engine.have_new_buffer_ = true;
  }

  // Adds a buffer with one sample value, like when it was received from the current pipeline.
  static void AddScopeBuffer(GstEngine &engine, const int16_t sample, const GstClockTime running_time, const GstClockTime duration) {
    AddScopeBuffer(engine, QList<int16_t>(EngineBase::kScopeSize, sample), running_time, duration);
  }
  static void AddScopeBuffer(GstEngine &engine, const QList<int16_t> &samples, const GstClockTime running_time, const GstClockTime duration) {
    const gsize size = static_cast<gsize>(samples.size()) * sizeof(int16_t);
    GstBuffer *buffer = gst_buffer_new_allocate(nullptr, size, nullptr);
    gst_buffer_fill(buffer, 0, samples.constData(), size);
    GST_BUFFER_DURATION(buffer) = duration;
    engine.AddBufferToScope(buffer, engine.current_pipeline_->id(), u"S16LE"_s, running_time);
  }
  static void ClearScopeBuffers(GstEngine &engine) { engine.ClearScopeBuffers(); }
  static qsizetype ScopeBuffers(const GstEngine &engine) { return engine.scope_buffers_.count(); }
  // The pipeline is not playing, so this is the running time it's paused at.
  static void SetRunningTime(GstEngine &engine, const GstClockTime running_time) { gst_element_set_start_time(engine.current_pipeline_->pipeline_, running_time); }

  static void SetPlaybin3Enabled(GstEngine &engine, const bool enabled) { engine.playbin3_enabled_ = enabled; }
  // Blocks about-to-finish, playbin, which is used before GStreamer 1.24.11, emits it again after each seek, since the short track is read to the end, and then the position is stored as the last known position and buffering near the end of the track is ignored.
  static void BlockAboutToFinish(GstEngine &engine) {
    GstEnginePipelinePtr pipeline = engine.current_pipeline_;
    g_signal_handler_block(G_OBJECT(pipeline->pipeline_), pipeline->about_to_finish_cb_id_.value());
  }
  static void SetFadingEnabled(GstEngine &engine, const bool enabled) {
    engine.fadeout_enabled_ = enabled;
    engine.crossfade_enabled_ = enabled;
    engine.autocrossfade_enabled_ = enabled;
    engine.fadeout_pause_enabled_ = enabled;
  }

  static void SetAutoCrossfadeEnabled(GstEngine &engine, const bool enabled) { engine.autocrossfade_enabled_ = enabled; }
  static void StartTimers(GstEngine &engine) { engine.StartTimers(); }
  static void CheckAutoCrossfade(GstEngine &engine, const qint64 remaining_nanosec) { engine.CheckAutoCrossfade(remaining_nanosec); }
  static int TimerRemainingMsec(const GstEngine &engine) { return QAbstractEventDispatcher::instance()->remainingTime(engine.timer_id_); }
  static GstEnginePipeline *Pipeline(const GstEngine &engine) { return &*engine.current_pipeline_; }
  static void SetFadeoutDuration(GstEngine &engine, const qint64 nanosec) { engine.fadeout_duration_nanosec_ = nanosec; }
  static qsizetype FadingOutPipelines(const GstEngine &engine) { return engine.fadeout_pipelines_.count(); }
  static int FadingOutDurationMsec(const GstEngine &engine) { return engine.fadeout_pipelines_.first()->fader_->duration(); }
  static double FadingOutBalance(const GstEngine &engine) {
    gfloat panorama = -2.0F;
    g_object_get(G_OBJECT(engine.fadeout_pipelines_.first()->audiopanorama_), "panorama", &panorama, nullptr);
    return static_cast<double>(panorama);
  }
  static double FadingOutEqualizerPreamp(const GstEngine &engine) {
    gdouble volume = -1.0;
    g_object_get(G_OBJECT(engine.fadeout_pipelines_.first()->equalizer_preamp_), "volume", &volume, nullptr);
    return volume;
  }
  static double FadingOutEqualizerGain(const GstEngine &engine, const guint band) {
    gdouble gain = -100.0;
    GObject *object = gst_child_proxy_get_child_by_index(GST_CHILD_PROXY(engine.fadeout_pipelines_.first()->equalizer_), band);
    if (!object) return gain;
    g_object_get(object, "gain", &gain, nullptr);
    g_object_unref(object);
    return gain;
  }
  static void SetLoudnessNormalization(GstEngine &engine, const double target_level_lufs) {
    engine.ebur128_loudness_normalization_ = true;
    engine.ebur128_target_level_lufs_ = target_level_lufs;
  }
  // The volume of the element for the loudness normalization.
  static double LoudnessNormalizingVolume(const GstEngine &engine) {
    gdouble volume = -1.0;
    g_object_get(G_OBJECT(engine.current_pipeline_->volume_ebur128_), "volume", &volume, nullptr);
    return volume;
  }
  // Like with GStreamer before 1.24, where the volume element has no "volume-full-range" property.
  static void DisableVolumeFullRange(GstEngine &engine) { engine.current_pipeline_->volume_full_range_support_ = false; }
  static void SetFadeoutPauseEnabled(GstEngine &engine, const bool enabled) { engine.fadeout_pause_enabled_ = enabled; }
  // The volume in percent and mute of the pipeline which is fading out.
  static uint FadingOutVolume(const GstEngine &engine) { return engine.fadeout_pipelines_.first()->volume_percent_.load(); }
  static bool FadingOutMuted(const GstEngine &engine) { return engine.fadeout_pipelines_.first()->muted_.load(); }
  static qsizetype OldPipelines(const GstEngine &engine) { return engine.old_pipelines_.count(); }
  // Finishes the fade outs like when the faders finished.
  static void FinishFadeouts(GstEngine &engine) {
    const QList<int> pipeline_ids = engine.fadeout_pipelines_.keys();
    for (const int pipeline_id : pipeline_ids) {
      engine.FadeoutFinished(pipeline_id);
    }
  }
  static bool FadingOutToPause(const GstEngine &engine) { return engine.fadeout_pause_pipeline_ != nullptr; }
  // Whether the pipeline is faded in when it's unpaused.
  static bool HasFadedOutToPause(const GstEngine &engine) { return engine.has_faded_out_to_pause_; }
  // The volume of the fader, and whether it's fading in.
  static double FaderVolume(const GstEngine &engine) {
    return engine.current_pipeline_->fader_volume_.load();
  }
  static bool FadingIn(const GstEngine &engine) { return engine.current_pipeline_->fader_ && engine.current_pipeline_->fader_->direction() == QTimeLine::Forward; }
  static int FadingInDurationMsec(const GstEngine &engine) { return engine.current_pipeline_->fader_->duration(); }
  static void SetFadeoutPauseDuration(GstEngine &engine, const qint64 nanosec) { engine.fadeout_pause_duration_nanosec_ = nanosec; }
  // Moves the fader to the time, like when it was running until then.
  static void SetFaderTime(const GstEngine &engine, const int msec) { engine.current_pipeline_->fader_->setCurrentTime(msec); }
  // The fader of the pipeline which is fading out.
  static int CurrentPipelineId(const GstEngine &engine) { return engine.current_pipeline_->id(); }
  // Like when the file of the current track is missing.
  static void FailCurrentPipeline(GstEngine &engine) {
    engine.HandlePipelineError(CurrentPipelineId(engine), static_cast<int>(GST_RESOURCE_ERROR), static_cast<int>(GST_RESOURCE_ERROR_NOT_FOUND), u"Not found"_s, QString());
  }
  static double FadingOutFaderVolume(const GstEngine &engine) { return engine.fadeout_pipelines_.first()->fader_volume_.load(); }
  static int FadingOutFaderDuration(const GstEngine &engine) { return engine.fadeout_pipelines_.first()->fader_->duration(); }
  static void SetFadingOutFaderTime(const GstEngine &engine, const int msec) { engine.fadeout_pipelines_.first()->fader_->setCurrentTime(msec); }
  static bool FadingOutFaderActive(const GstEngine &engine) { return engine.fadeout_pipelines_.first()->fader_active(); }
  static void FinishFadingOutFader(const GstEngine &engine) { engine.fadeout_pipelines_.first()->FinishFaderImmediately(QTimeLine::Backward, true); }
  // Finishes the fade out to pause like when the fader finished.
  static void FinishFadeoutPause(GstEngine &engine) { engine.FadeoutPauseFinished(); }
  static void SetNetworkSettings(GstEngine &engine, const bool strict_ssl_enabled, const QString &proxy_address, const QString &proxy_user, const QString &proxy_pass) {
    engine.strict_ssl_enabled_ = strict_ssl_enabled;
    engine.proxy_address_ = proxy_address;
    engine.proxy_authentication_ = !proxy_user.isEmpty();
    engine.proxy_user_ = proxy_user;
    engine.proxy_pass_ = proxy_pass;
  }
  static GstDiscoverer *Discoverer(const GstEngine &engine) { return engine.discoverer_; }
  // Sets the state like a state changed message does, the test file would finish playing before it could be paused.
  static void SetPipelinePlaying(GstEngine &engine) { engine.current_pipeline_->current_state_ = GST_STATE_PLAYING; }
  static void SetPipelineState(GstEngine &engine, const GstState state) { engine.current_pipeline_->current_state_ = state; }

  // The pipeline is not playing in the tests, so the seek position is stored as its pending seek, -1 when there is none.
  static qint64 PendingSeek(const GstEngine &engine) { return engine.current_pipeline_->pending_seek_nanosec_.load(); }

  // Moves the pipeline to the next track like gapless playback does, when the next stream starts.
  static void StartNextTrack(GstEngine &engine, const QUrl &url) {
    GstEnginePipelinePtr pipeline = engine.current_pipeline_;
    pipeline->PrepareNextUrl(url, url, url.toEncoded(), 0, 0, 0.0);
    pipeline->next_uri_set_ = true;
    pipeline->StreamStartMessageReceived();
  }

  static int TrackChanges(const GstEngine &engine) { return engine.current_pipeline_->track_changes(); }
  // Counts a track change like the next stream starting does.
  static void ChangeTrack(GstEngine &engine) { ++engine.current_pipeline_->track_changes_; }
  static void SetIgnoreNextSeek(GstEngine &engine) { engine.current_pipeline_->ignore_next_seek_ = true; }
  // Takes the pending seek, like when the pad of the next pipeline was added on a streaming thread, it is queued with QueueTakenSeek().
  struct TakenSeek {
    qint64 nanosec;
    int expected_track_changes;
    int seek_generation;
  };
  static TakenSeek TakePendingSeek(GstEngine &engine, const qint64 nanosec) {
    engine.current_pipeline_->SetPendingSeek(nanosec, -1);
    return TakeRequestedPendingSeek(engine);
  }
  // Takes the pending seek which was already requested, like by Play() from an offset.
  static TakenSeek TakeRequestedPendingSeek(GstEngine &engine) {
    TakenSeek taken_seek{};
    taken_seek.nanosec = engine.current_pipeline_->TakePendingSeek(taken_seek.expected_track_changes, taken_seek.seek_generation);
    return taken_seek;
  }
  static void QueueTakenSeek(GstEngine &engine, const TakenSeek &taken_seek) { engine.current_pipeline_->SeekAsync(taken_seek.nanosec, taken_seek.expected_track_changes, taken_seek.seek_generation); }
  static void SetPendingSeek(GstEngine &engine, const qint64 nanosec) { engine.current_pipeline_->SetPendingSeek(nanosec, -1); }
  static void QueueTakenSeekDelayed(GstEngine &engine, const TakenSeek &taken_seek) { engine.current_pipeline_->SeekDelayed(taken_seek.nanosec, taken_seek.expected_track_changes, taken_seek.seek_generation); }
  // A seek while the next uri is set moves the pipeline to READY, so it waits for the preroll then.
  static bool PipelineSeek(GstEngine &engine, const qint64 nanosec, const int expected_track_changes) {
    if (engine.current_pipeline_->next_uri_set_.load() && !WaitForPreroll(engine)) return false;
    return engine.current_pipeline_->Seek(nanosec, expected_track_changes);
  }
  // Retries the pending seek like when the pipeline became active, the retry is queued.
  static void ProcessPendingSeek(GstEngine &engine) { engine.current_pipeline_->ProcessPendingSeek(GST_STATE_PAUSED); }
  // Like after the next URL was reverted for the seek, the retry is delayed.
  static void ProcessPendingSeekAfterNextUrlReset(GstEngine &engine) {
    engine.current_pipeline_->next_uri_reset_ = true;
    engine.current_pipeline_->pending_seek_ready_previous_state_ = GST_STATE_PAUSED;
    engine.current_pipeline_->ProcessPendingSeek(GST_STATE_PAUSED);
  }
  // Sets the pipeline up like a seek did while the next URL was set for gapless playback, the seek is pending until the next URL is reverted when the pipeline is in READY.
  // The helpers which assert only return from the helper when an assertion fails, so the tests call them with ASSERT_NO_FATAL_FAILURE().
  static void SeekWhileNextUrlIsSet(GstEngine &engine, const QUrl &url, const qint64 nanosec, const GstState previous_state, const bool wait_for_preroll = true) {
    if (wait_for_preroll) {
      ASSERT_TRUE(WaitForPreroll(engine));
    }
    GstEnginePipelinePtr pipeline = engine.current_pipeline_;
    pipeline->PrepareNextUrl(url, url, url.toEncoded(), 0, 0, 0.0);
    pipeline->next_uri_set_ = true;
    ASSERT_TRUE(pipeline->Seek(nanosec, pipeline->track_changes()));
    ASSERT_TRUE(pipeline->next_uri_need_reset_.load());
    // The pipeline is not playing in the tests, so the state from before the seek is set like it was.
    pipeline->pending_seek_ready_previous_state_ = previous_state;
  }

  // The test track is short, so the pipeline is about to finish when it prerolled again after the next uri was reverted, and sets the prepared next uri again, then the seek after the reset is reset again, clearing the prepared next uri avoids that.
  static void ClearNextUrl(GstEngine &engine) {
    GstEnginePipelinePtr pipeline = engine.current_pipeline_;
    QMutexLocker l(&pipeline->mutex_next_url_);
    pipeline->next_media_url_.clear();
    pipeline->next_stream_url_.clear();
    pipeline->next_gst_url_.clear();
  }

  // Requests a state like pausing does while the pipeline is going to READY.
  static void RequestState(GstEngine &engine, const GstState state) { engine.current_pipeline_->SetState(state); }
  // Starts the next track from an offset, like for a CUE section.
  static void PlayFromOffset(GstEngine &engine, const quint64 offset_nanosec, const bool pause = false) { engine.current_pipeline_->Play(pause, offset_nanosec); }
  static void SetDeviceWarmup(GstEngine &engine, const int duration_ms) { engine.current_pipeline_->set_device_warmup_duration_ms(duration_ms, duration_ms); }
  // Skips the warm-up for starting playback, like for a pipeline created while another pipeline is active.
  static void SetDeviceWarmupSkipped(GstEngine &engine, const int reopen_duration_ms) { engine.current_pipeline_->set_device_warmup_duration_ms(0, reopen_duration_ms); }
  static void SetDeviceWarmupWaiting(GstEngine &engine) { engine.current_pipeline_->device_warmup_waiting_ = true; }
  // Sets the state which is requested, like when a request is queued, but not applied yet.
  static void SetTargetState(GstEngine &engine, const GstState state) { engine.current_pipeline_->target_state_ = state; }
  static int DeviceWarmupDuration(const GstEngine &engine) { return engine.current_pipeline_->device_warmup_duration_ms_; }
  // Queues the pending seek like when a pad is added.
  static void QueuePendingSeek(GstEngine &engine) { engine.current_pipeline_->QueuePendingSeek(); }
  static bool PlayHeld(const GstEngine &engine) { return engine.current_pipeline_->play_held_.load(); }
  static bool DeviceWarmupPending(const GstEngine &engine) { return engine.current_pipeline_->device_warmup_pending_.load(); }

  // Sets the next URL like gapless playback does, before the next stream starts.
  static void SetNextUrl(GstEngine &engine, const QUrl &url) {
    GstEnginePipelinePtr pipeline = engine.current_pipeline_;
    pipeline->PrepareNextUrl(url, url, url.toEncoded(), 0, 0, 0.0);
    pipeline->next_uri_set_ = true;
  }
  static GstState SeekResetPreviousState(const GstEngine &engine) { return engine.current_pipeline_->pending_seek_ready_previous_state_.load(); }

  enum class SegmentSinkState {
    NotReached,
    NotPlaying,
    Playing,
  };
  // Whether the audio sink was already playing when the first segment with the expected start reached it.
  // After a flushing seek while paused, the sink only reaches PLAYING after the segment of the seek, so when it was playing, playback started before the seek.
  // A flush makes a playing sink lose its state, so it is paused again when the segment of the seek reaches it, the sink is also recorded as playing when it received a buffer or a flush while playing before that.
  // Only the first matching segment is recorded, so a later segment can't replace the sink state of the segment of the seek.
  struct SegmentObservation {
    explicit SegmentObservation(const qint64 _expected_start) : expected_start(_expected_start) {}
    const qint64 expected_start;
    std::atomic<bool> played{false};
    std::atomic<SegmentSinkState> sink_state{SegmentSinkState::NotReached};
  };
  // Records each segment which reaches the audio sink, like the segment after a seek, also when the track ends, and the pipeline is removed right after that.
  // The probe shares the observation with the test, the probe stays until the pipeline is removed, and can still run on a streaming thread after the test ended, also when the test fails early.
  static void ObserveSegments(GstEngine &engine, const SharedPtr<SegmentObservation> &segments) {
    GstPad *pad = gst_element_get_static_pad(engine.current_pipeline_->audiosink_, "sink");
    // Flush events are only probed when they are requested.
    gst_pad_add_probe(pad, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH | GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST), SegmentProbeCallback, new SharedPtr<SegmentObservation>(segments), SegmentProbeDestroy);
    gst_object_unref(pad);
  }
  static bool SinkPlaying(GstPad *pad) {
    GstState sink_state = GST_STATE_NULL;
    GstElement *sink = gst_pad_get_parent_element(pad);
    if (sink) {
      GST_OBJECT_LOCK(sink);
      sink_state = GST_STATE(sink);
      GST_OBJECT_UNLOCK(sink);
      gst_object_unref(sink);
    }
    return sink_state == GST_STATE_PLAYING;
  }
  static GstPadProbeReturn SegmentProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer data) {
    const SharedPtr<SegmentObservation> &segments = *static_cast<SharedPtr<SegmentObservation>*>(data);
    if ((GST_PAD_PROBE_INFO_TYPE(info) & (GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST)) != 0) {
      if (SinkPlaying(pad)) segments->played = true;
      return GST_PAD_PROBE_OK;
    }
    GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
    if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_START) {
      // The flush makes the sink lose the state, so it is checked before that.
      if (SinkPlaying(pad)) segments->played = true;
    }
    else if (GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT) {
      const GstSegment *segment = nullptr;
      gst_event_parse_segment(event, &segment);
      if (static_cast<qint64>(segment->start) == segments->expected_start) {
        const bool playing = SinkPlaying(pad) || segments->played.load();
        SegmentSinkState not_reached = SegmentSinkState::NotReached;
        segments->sink_state.compare_exchange_strong(not_reached, playing ? SegmentSinkState::Playing : SegmentSinkState::NotPlaying);
      }
    }
    return GST_PAD_PROBE_OK;
  }
  static void SegmentProbeDestroy(gpointer data) { delete static_cast<SharedPtr<SegmentObservation>*>(data); }
  // The positions of the seeks which reach the audio sink, a seek which is not applied doesn't reach it.
  struct SeekObservation {
    QMutex mutex;
    QList<qint64> starts;
  };
  // The seek is sent upstream from the audio sink when it is applied, the probe stays until the pipeline is removed, like the segment probe.
  static void ObserveSeeks(GstEngine &engine, const SharedPtr<SeekObservation> &seeks) {
    GstPad *pad = gst_element_get_static_pad(engine.current_pipeline_->audiosink_, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_UPSTREAM, SeekProbeCallback, new SharedPtr<SeekObservation>(seeks), SeekProbeDestroy);
    gst_object_unref(pad);
  }
  static GstPadProbeReturn SeekProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer data) {
    Q_UNUSED(pad)
    GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
    if (GST_EVENT_TYPE(event) == GST_EVENT_SEEK) {
      gint64 start = -1;
      gst_event_parse_seek(event, nullptr, nullptr, nullptr, nullptr, &start, nullptr, nullptr);
      const SharedPtr<SeekObservation> &seeks = *static_cast<SharedPtr<SeekObservation>*>(data);
      QMutexLocker locker(&seeks->mutex);
      seeks->starts << start;
    }
    return GST_PAD_PROBE_OK;
  }
  static void SeekProbeDestroy(gpointer data) { delete static_cast<SharedPtr<SeekObservation>*>(data); }
  static QList<qint64> ObservedSeeks(const SharedPtr<SeekObservation> &seeks) {
    QMutexLocker locker(&seeks->mutex);
    return seeks->starts;
  }
  // Sets the uri of playbin, like when the next uri is set when the stream is about to finish.
  static void SetPlaybinUri(GstEngine &engine, const QUrl &url) { g_object_set(G_OBJECT(engine.current_pipeline_->pipeline_), "uri", url.toEncoded().constData(), nullptr); }
  // The uri which playbin opened.
  static QUrl PlaybinCurrentUri(const GstEngine &engine) {
    gchar *uri = nullptr;
    g_object_get(G_OBJECT(engine.current_pipeline_->pipeline_), "current-uri", &uri, nullptr);
    const QUrl url = uri ? QUrl::fromEncoded(QByteArray(uri)) : QUrl();
    g_free(uri);
    return url;
  }
  // The files of the sources which playbin sets up, in order.
  // The location of the source is used, not the current uri of playbin, since playbin holds its lock while it sets up a source.
  struct SourceObservation {
    QMutex mutex;
    QList<QUrl> urls;
  };
  static void ObserveSources(GstEngine &engine, const SharedPtr<SourceObservation> &sources) {
    g_signal_connect_data(G_OBJECT(engine.current_pipeline_->pipeline_), "source-setup", G_CALLBACK(SourceSetupCallback), new SharedPtr<SourceObservation>(sources), SourceObservationDestroy, static_cast<GConnectFlags>(0));
  }
  static void SourceSetupCallback(GstElement *playbin, GstElement *source, gpointer data) {
    Q_UNUSED(playbin)
    gchar *location = nullptr;
    g_object_get(G_OBJECT(source), "location", &location, nullptr);
    const QUrl url = location ? QUrl::fromLocalFile(QString::fromUtf8(location)) : QUrl();
    g_free(location);
    const SharedPtr<SourceObservation> &sources = *static_cast<SharedPtr<SourceObservation>*>(data);
    QMutexLocker locker(&sources->mutex);
    sources->urls << url;
  }
  static void SourceObservationDestroy(gpointer data, GClosure *closure) {
    Q_UNUSED(closure)
    delete static_cast<SharedPtr<SourceObservation>*>(data);
  }
  static QList<QUrl> ObservedSources(const SharedPtr<SourceObservation> &sources) {
    QMutexLocker locker(&sources->mutex);
    return sources->urls;
  }
  static QUrl PipelineStreamUrl(const GstEngine &engine) { return engine.current_pipeline_->stream_url(); }
  // Blocks the state changes of the pipeline until the semaphore is released, the state changes run one at a time, so the next state change waits for this.
  static void BlockStateChanges(GstEngine &engine, const SharedPtr<QSemaphore> &semaphore) {
    engine.current_pipeline_->state_threadpool_.start([semaphore]() { semaphore->acquire(); });
  }
  // The state changes which were applied, and did not finish yet, like while they are blocked with BlockStateChanges(), a request which is skipped is not applied.
  static qsizetype StateChangesInProgress(GstEngine &engine) {
    QMutexLocker locker(&engine.current_pipeline_->mutex_pending_state_changes_);
    return engine.current_pipeline_->pending_state_changes_.count();
  }
  // The state requests which are queued, and not handled yet.
  static int QueuedStateRequests(GstEngine &engine) {
    QMutexLocker locker(&engine.current_pipeline_->mutex_set_state_async_);
    return engine.current_pipeline_->set_state_async_in_progress_.load();
  }
  // Handles the stream start of the next stream, like when the next URL started before the pipeline went to READY.
  static void StartNextStream(GstEngine &engine) { engine.current_pipeline_->StreamStartMessageReceived(); }
  // Sets the start offset of the track, like for a CUE section.
  static void SetBeginningOffset(GstEngine &engine, const quint64 nanosec) { engine.beginning_offset_nanosec_ = nanosec; }
  // Starts the seek delay of the engine, like right after a seek, a seek of the engine then waits for it.
  static void StartSeekTimer(GstEngine &engine) { engine.seek_timer_->start(); }
  // Applies the seek which waited for the seek delay of the engine, like when the delay elapsed.
  static void SeekDelayElapsed(GstEngine &engine) { engine.SeekNow(); }
  // Whether a seek of the engine waits for the seek delay, and the position it seeks to.
  static bool WaitingToSeek(const GstEngine &engine) { return engine.waiting_to_seek_; }
  static quint64 EngineSeekPosition(const GstEngine &engine) { return engine.seek_pos_; }
  // Playback waits for an exclusive pipeline to finish, like after changing tracks with an exclusive output, the current pipeline is added as the old pipeline, so no other pipeline is needed.
  static constexpr int kOldExclusivePipelineId = -1;
  static void SetOldExclusivePipeline(GstEngine &engine) {
    engine.current_pipeline_->exclusive_mode_ = true;
    engine.old_pipelines_.insert(kOldExclusivePipelineId, engine.current_pipeline_);
  }
  // The delayed request to play is retried when the old pipeline finished.
  static void OldExclusivePipelineFinished(GstEngine &engine) { engine.PipelineFinished(kOldExclusivePipelineId); }
  // The request to play which waits for the exclusive pipeline to finish, and the offset it starts from.
  static EngineBase::State DelayedState(const GstEngine &engine) { return engine.delayed_state_; }
  static quint64 DelayedStateOffset(const GstEngine &engine) { return engine.delayed_state_offset_nanosec_; }
  // Sets up a new source, like when the pipeline prerolls for a newer state request, buffering is finished in a queued call.
  static void SourceSetupQueued(GstEngine &engine) {
    GstElement *source = gst_element_factory_make("fakesrc", nullptr);
    ASSERT_NE(nullptr, source);
    gst_object_ref_sink(source);
    GstEnginePipeline::SourceSetupCallback(engine.current_pipeline_->pipeline_, source, &*engine.current_pipeline_);
    gst_object_unref(source);
  }
  // Sets up a new source, then processes the queued calls, which finish buffering, but not the messages of the pipeline.
  static void SourceSetup(GstEngine &engine) {
    SourceSetupQueued(engine);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  }

  // Handles a state changed message of the pipeline going to READY.
  static void PipelineReady(GstEngine &engine) {
    GstEnginePipelinePtr pipeline = engine.current_pipeline_;
    GstMessage *msg = gst_message_new_state_changed(GST_OBJECT(pipeline->pipeline_), GST_STATE_PAUSED, GST_STATE_READY, GST_STATE_VOID_PENDING);
    pipeline->StateChangedMessageReceived(msg);
    gst_message_unref(msg);
  }

  // Handles a state changed message of the pipeline going from READY to PAUSED.
  static void PipelinePaused(GstEngine &engine) {
    GstEnginePipelinePtr pipeline = engine.current_pipeline_;
    GstMessage *msg = gst_message_new_state_changed(GST_OBJECT(pipeline->pipeline_), GST_STATE_READY, GST_STATE_PAUSED, GST_STATE_VOID_PENDING);
    pipeline->StateChangedMessageReceived(msg);
    gst_message_unref(msg);
  }

  // Handles a state changed message of the pipeline going down from PLAYING to PAUSED on the way to READY.
  static void PipelinePausedOnTheWayToReady(GstEngine &engine) {
    GstEnginePipelinePtr pipeline = engine.current_pipeline_;
    GstMessage *msg = gst_message_new_state_changed(GST_OBJECT(pipeline->pipeline_), GST_STATE_PLAYING, GST_STATE_PAUSED, GST_STATE_READY);
    pipeline->StateChangedMessageReceived(msg);
    gst_message_unref(msg);
  }

  // Handles a state changed message of the pipeline going from PAUSED to PLAYING.
  static void PipelinePlaying(GstEngine &engine) {
    GstEnginePipelinePtr pipeline = engine.current_pipeline_;
    GstMessage *msg = gst_message_new_state_changed(GST_OBJECT(pipeline->pipeline_), GST_STATE_PAUSED, GST_STATE_PLAYING, GST_STATE_VOID_PENDING);
    pipeline->StateChangedMessageReceived(msg);
    gst_message_unref(msg);
  }

  static void SetBuffering(GstEngine &engine, const bool buffering) { engine.current_pipeline_->buffering_ = buffering; }
  // Sets that the audio device warm-up elapsed while buffering, like when the warm-up timer elapsed while buffering.
  static void StartPlaybackAfterWarmup(GstEngine &engine) { engine.current_pipeline_->StartPlaybackAfterWarmup(); }
  // Queues a pause for buffering, like when buffering started while playing.
  static void BufferingPause(GstEngine &engine) { engine.current_pipeline_->SetStateAsync(GST_STATE_PAUSED, true); }
  // Waits for the state changes which are requested, without handling the state messages, returns false when they didn't finish.
  static bool WaitForStateChanges(GstEngine &engine) {
    GstEnginePipelinePtr pipeline = engine.current_pipeline_;
    QList<QFuture<GstStateChangeReturn>> pending_state_changes;
    {
      QMutexLocker locker(&pipeline->mutex_pending_state_changes_);
      pending_state_changes = pipeline->pending_state_changes_;
    }
    // QFuture::waitForFinished() runs a state change which is still queued on the calling thread, while the pool can start a later one, so the state changes are only waited for here, and they stay on the single state worker in the order they were requested.
    for (const QFuture<GstStateChangeReturn> &future : std::as_const(pending_state_changes)) {
      QElapsedTimer timer;
      timer.start();
      while (!future.isFinished()) {
        if (timer.elapsed() > 10000) return false;
        QThread::msleep(1);
      }
    }
    return true;
  }
  // Waits until the requested state changes are applied, and a preroll which is in progress finished, without handling the state messages or the queued calls.
  // Playbin3 deadlocks when it goes to READY or NULL while its typefind sets up parsebin when prerolling, the state change holds the state lock of urisourcebin and waits for the streaming thread of the typefind, which waits for that state lock.
  // So the tests don't move the pipeline to READY for the seek reset, or delete it, before the preroll finished.
  static bool WaitForPreroll(GstEngine &engine) {
    if (!WaitForStateChanges(engine)) return false;
    return gst_element_get_state(engine.current_pipeline_->pipeline_, nullptr, nullptr, 10 * GST_SECOND) != GST_STATE_CHANGE_ASYNC;
  }
  // Waits for the state changes which are applied, without handling the state messages, and returns the state of the pipeline element.
  static GstState AppliedState(GstEngine &engine) {
    if (!WaitForStateChanges(engine)) return GST_STATE_VOID_PENDING;
    GstEnginePipelinePtr pipeline = engine.current_pipeline_;
    GstState state = GST_STATE_VOID_PENDING;
    GstState pending_state = GST_STATE_VOID_PENDING;
    const GstStateChangeReturn state_change_return = gst_element_get_state(pipeline->pipeline_, &state, &pending_state, 2 * GST_SECOND);
    // A state change which is still in progress, like a preroll to PAUSED from READY, is not applied, the state is then still the state before it.
    if (state_change_return == GST_STATE_CHANGE_ASYNC || state_change_return == GST_STATE_CHANGE_FAILURE || pending_state != GST_STATE_VOID_PENDING) {
      return GST_STATE_VOID_PENDING;
    }
    return state;
  }
  // Prints the state of the pipeline and of each element in it, like when a wait timed out, so a stalled preroll shows which element didn't reach the state.
  // Pending bus messages show whether the state messages were posted, but not handled.
  static void PrintPipelineState(const GstEngine &engine) {
    GstElement *pipeline = engine.current_pipeline_->pipeline_;
    GstBus *bus = gst_element_get_bus(pipeline);
    const bool bus_messages_pending = bus && gst_bus_have_pending(bus);
    if (bus) gst_object_unref(bus);
    qWarning() << "Pipeline" << ElementStateText(pipeline) << "bus messages pending:" << bus_messages_pending;
    GstIterator *iterator = gst_bin_iterate_recurse(GST_BIN(pipeline));
    GValue value = G_VALUE_INIT;
    bool done = false;
    while (!done) {
      switch (gst_iterator_next(iterator, &value)) {
        case GST_ITERATOR_OK:
          qWarning() << "  Element" << ElementStateText(GST_ELEMENT(g_value_get_object(&value)));
          g_value_reset(&value);
          break;
        case GST_ITERATOR_RESYNC:
          gst_iterator_resync(iterator);
          break;
        case GST_ITERATOR_ERROR:
        case GST_ITERATOR_DONE:
          done = true;
          break;
      }
    }
    g_value_unset(&value);
    gst_iterator_free(iterator);
  }
  static QString ElementStateText(GstElement *element) {
    GstState state = GST_STATE_VOID_PENDING;
    GstState pending_state = GST_STATE_VOID_PENDING;
    const GstStateChangeReturn state_change_return = gst_element_get_state(element, &state, &pending_state, 0);
    gchar *name = gst_element_get_name(element);
    const QString text = QStringLiteral("%1 (%2): %3, pending %4, %5").arg(QString::fromUtf8(name), QString::fromUtf8(G_OBJECT_TYPE_NAME(element)), QString::fromUtf8(gst_element_state_get_name(state)), QString::fromUtf8(gst_element_state_get_name(pending_state)), QString::fromUtf8(gst_element_state_change_return_get_name(state_change_return)));
    g_free(name);
    return text;
  }
  static void SetDeviceWarmupElapsedWhileBuffering(GstEngine &engine) { engine.current_pipeline_->device_warmup_elapsed_while_buffering_ = true; }
  static bool Buffering(const GstEngine &engine) { return engine.current_pipeline_->buffering_.load(); }
  // Handles a message of the buffering queue with the percentage.
  static void BufferingMessage(GstEngine &engine, const int percent) {
    GstEnginePipelinePtr pipeline = engine.current_pipeline_;
    GstMessage *msg = gst_message_new_buffering(GST_OBJECT(pipeline->audioqueue_), percent);
    pipeline->BufferingMessageReceived(msg);
    gst_message_unref(msg);
  }
  static void BufferingFinished(GstEngine &engine) { BufferingMessage(engine, 100); }
  static void SetPendingState(GstEngine &engine, const GstState state) { engine.current_pipeline_->pending_state_ = state; }
  // The pipeline is finished and removed when the track played to the end.
  static int QueuedSeeks(const GstEngine &engine) { return engine.current_pipeline_->queued_seeks_.load(); }
  static bool PendingStateFromBuffering(const GstEngine &engine) { return engine.current_pipeline_->pending_state_from_buffering_.load(); }
  static void PipelineError(GstEngine &engine, const int domain, const int error_code) { engine.HandlePipelineError(engine.current_pipeline_->id(), domain, error_code, u"Error"_s, QString()); }
  static bool HasPipeline(const GstEngine &engine) { return engine.current_pipeline_ != nullptr; }
  static GstEnginePipelinePtr CurrentPipeline(const GstEngine &engine) { return engine.current_pipeline_; }

  // Emits about-to-finish of the pipeline from another thread, like the streaming thread does, so it's queued to the engine.
  static void EmitAboutToFinishFromStreamingThread(const GstEnginePipelinePtr &pipeline) {
    std::thread thread([&pipeline]() { Q_EMIT pipeline->AboutToFinish(pipeline->id()); });
    thread.join();
  }
  static bool DeviceWarmupAfterSeek(const GstEngine &engine) { return engine.current_pipeline_->device_warmup_after_seek_.load(); }
  static bool PlayPending(const GstEngine &engine) { return engine.current_pipeline_->play_pending(); }
  static void Play(GstEngine &engine) { engine.current_pipeline_->Play(false, 0); }
  // Requests to start playback after the warm-up from a seek, like Play() with a seek requested while prerolling.
  static void SetSeekAfterDeviceWarmup(GstEngine &engine, const qint64 nanosec) {
    engine.current_pipeline_->SetPendingSeek(nanosec, -1);
    engine.current_pipeline_->device_warmup_pending_ = true;
  }
  static GstState PipelineState(const GstEngine &engine) { return engine.current_pipeline_->state(); }
  static qint64 LastKnownPosition(const GstEngine &engine) { return engine.current_pipeline_->last_known_position_ns_.load(); }
  static GstState PendingState(const GstEngine &engine) { return engine.current_pipeline_->pending_state_.load(); }
  static bool DeviceWarmupWaiting(const GstEngine &engine) { return engine.current_pipeline_->device_warmup_waiting_.load(); }

  static bool NextUrlNeedsReset(const GstEngine &engine) { return engine.current_pipeline_->next_uri_need_reset_.load(); }
  static GstState TargetState(const GstEngine &engine) { return engine.current_pipeline_->target_state_.load(); }

  // Sets the section of the file which the pipeline plays, like after it moved on to the next section.
  static void SetSection(GstEngine &engine, const qint64 beginning_offset_nanosec, const qint64 end_offset_nanosec) {
    engine.current_pipeline_->beginning_offset_nanosec_ = beginning_offset_nanosec;
    engine.current_pipeline_->end_offset_nanosec_ = end_offset_nanosec;
  }

  static void LockSeekSection(GstEngine &engine) { engine.current_pipeline_->mutex_seek_section_.lock(); }
  static void UnlockSeekSection(GstEngine &engine) { engine.current_pipeline_->mutex_seek_section_.unlock(); }

  // Passes a buffer which ends after the end of the section to the buffer probe, when the next section of the same file is queued, like playing a multipart file does.
  static void ProbeBufferAfterSectionEnd(GstEngine &engine, const QUrl &url, const qint64 section_end_nanosec) {
    GstEnginePipelinePtr pipeline = engine.current_pipeline_;
    pipeline->end_offset_nanosec_ = section_end_nanosec;
    pipeline->PrepareNextUrl(url, url, url.toEncoded(), section_end_nanosec, 0, 0.0);
    GstPad *pad = gst_pad_new("src", GST_PAD_SRC);
    GstBuffer *buffer = gst_buffer_new();
    GST_BUFFER_TIMESTAMP(buffer) = static_cast<GstClockTime>(section_end_nanosec);
    GST_BUFFER_DURATION(buffer) = 100 * GST_MSECOND;
    GstPadProbeInfo info {};
    info.type = GST_PAD_PROBE_TYPE_BUFFER;
    info.data = buffer;
    GstEnginePipeline::BufferProbeCallback(pad, &info, &*pipeline);
    gst_buffer_unref(buffer);
    gst_object_unref(pad);
  }
};

namespace {

class GstEngineFadingTest : public ::testing::Test {
 protected:
  void SetUp() override {

    InitializeGStreamer();

    ASSERT_TRUE(QFile::exists(resource_.fileName()));
    url_ = QUrl::fromLocalFile(resource_.fileName());

    engine_ = std::make_unique<GstEngine>(make_shared<TaskManager>());
    GstEngineTest::SetOutput(*engine_, u"fakesink"_s);
    GstEngineTest::SetFadingEnabled(*engine_, false);
    // The tests use playbin, playbin3 can't be tested reliably, it has races which can deadlock or stall the tests, also in GStreamer 1.28 and main.
    // It deadlocks when it goes to READY or NULL while uridecodebin3 switches to the next uri, the streaming thread switching holds the lock of the play items and waits for the state lock of uridecodebin3, which the state change holds while it waits for the lock of the play items.
    // The short track is read to the end right away, so the switch happens right after a next uri is set, also when the uri is reverted.
    // The preroll can also stall, uridecodebin3 starts the source before decodebin3 goes to PAUSED, and the element decodebin3 adds for the stream is still in READY when it gets the first data, which is then dropped.
    GstEngineTest::SetPlaybin3Enabled(*engine_, false);
    // A track ended when the pipeline was removed, not at a gapless transition to the next track, where the pipeline is kept.
    QObject::connect(&*engine_, &EngineBase::TrackEnded, &*engine_, [this]() {
      if (!GstEngineTest::HasPipeline(*engine_)) {
        track_ended_ = true;
      }
    });

  }

  // The discoverer is only stopped while it's discovering in the test for that.
  void TearDown() override {
    WaitFor([this]() { return !discovering_; });
    // The pipeline is set to NULL when it is deleted, which deadlocks in playbin3 while it prerolls.
    // A state change which doesn't finish shows where the pipeline is stuck, like when it didn't reach PLAYING.
    if (engine_ && GstEngineTest::HasPipeline(*engine_) && !GstEngineTest::WaitForPreroll(*engine_)) {
      GstEngineTest::PrintPipelineState(*engine_);
    }
  }

  bool Load() {
    discovering_ = true;
    const bool success = engine_->Load(url_, url_, EngineBase::TrackChangeType::Manual, false, 0, 0, std::nullopt);
    GstDiscoverer *discoverer = GstEngineTest::Discoverer(*engine_);
    if (discoverer && !discovery_connected_) {
      discovery_connected_ = true;
      g_signal_connect(G_OBJECT(discoverer), "finished", G_CALLBACK(DiscoveryFinished), &discovering_);
    }
    return success;
  }

  static void DiscoveryFinished(GstDiscoverer *discoverer, gpointer self) {
    Q_UNUSED(discoverer)
    *static_cast<bool*>(self) = false;
  }

  // Processes Qt events and the default GLib context, which receives the discoverer signals, until the condition is true, returns false on timeout.
  template <typename Condition>
  static bool WaitFor(Condition condition) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
      if (timer.elapsed() > 10000) return false;
      QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
      while (g_main_context_iteration(nullptr, FALSE)) {}
    }
    return true;
  }

  // Like WaitFor(), for a condition of the pipeline, which fails when the pipeline was removed, like after an error.
  template <typename Condition>
  bool WaitForPipeline(Condition condition) {
    const bool success = WaitFor([this, &condition]() { return !GstEngineTest::HasPipeline(*engine_) || condition(); }) && GstEngineTest::HasPipeline(*engine_);
    // A timeout shows where the pipeline is stuck, like when a preroll stalled.
    if (!success && GstEngineTest::HasPipeline(*engine_)) {
      GstEngineTest::PrintPipelineState(*engine_);
    }
    return success;
  }

  // Processes events for the time, like the time a resume can be delayed by.
  // Also the default GLib context like WaitFor(), the Qt event loop doesn't process it on all platforms.
  static void ProcessEventsFor(const int msec) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < msec) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
      while (g_main_context_iteration(nullptr, FALSE)) {}
    }
  }

  // The pipeline is playing, or the track played to the end, and the pipeline was removed, a pipeline removed after an error is not counted.
  bool PlaybackStarted() const {
    if (GstEngineTest::HasPipeline(*engine_)) return GstEngineTest::TargetState(*engine_) == GST_STATE_PLAYING && GstEngineTest::PipelineState(*engine_) == GST_STATE_PLAYING;
    return track_ended_;
  }

  TemporaryResource resource_{u":/audio/strawberry.wav"_s};
  // A second file, for a test which needs another track, it is destroyed after the engine, which keeps it open, otherwise it can't be removed on all platforms.
  std::unique_ptr<TemporaryResource> next_resource_;
  QUrl url_;
  bool track_ended_ = false;
  bool discovering_ = false;
  bool discovery_connected_ = false;
  std::unique_ptr<GstEngine> engine_;
};

// Regression test: about-to-finish is queued from the streaming thread, one of a pipeline which was replaced since was handled as about-to-finish of the track loaded after it, which started the next track right away when crossfading automatically.
TEST_F(GstEngineFadingTest, AboutToFinishOfReplacedPipelineIsIgnored) {

  ASSERT_TRUE(Load());
  const GstEnginePipelinePtr previous_pipeline = GstEngineTest::CurrentPipeline(*engine_);
  ASSERT_NE(nullptr, previous_pipeline);

  int track_about_to_end = 0;
  QObject::connect(&*engine_, &EngineBase::TrackAboutToEnd, &*engine_, [&track_about_to_end]() { ++track_about_to_end; });

  // The previous track is about to finish, and another track is loaded before the queued signal is handled.
  GstEngineTest::EmitAboutToFinishFromStreamingThread(previous_pipeline);
  ASSERT_TRUE(Load());
  const GstEnginePipelinePtr pipeline = GstEngineTest::CurrentPipeline(*engine_);
  ASSERT_NE(nullptr, pipeline);
  ASSERT_NE(previous_pipeline, pipeline);
  ProcessEventsFor(200);
  EXPECT_EQ(0, track_about_to_end);

  // About-to-finish of the current pipeline is still handled.
  GstEngineTest::EmitAboutToFinishFromStreamingThread(pipeline);
  EXPECT_TRUE(WaitFor([&track_about_to_end]() { return track_about_to_end > 0; }));
  EXPECT_EQ(1, track_about_to_end);

}

// Fading out needs the pipeline to be built while fading was enabled.
// Regression test: the stream discoverer ignored the proxy and strict SSL settings, so it connected directly, and failed for servers which can be played.
TEST_F(GstEngineFadingTest, DiscovererUsesNetworkSettings) {

  GstElement *source = gst_element_factory_make("souphttpsrc", nullptr);
  if (!source) {
    GTEST_SKIP() << "souphttpsrc is not available";
  }
  gst_object_ref_sink(source);
  const auto cleanup = qScopeGuard([source]() { gst_object_unref(source); });

  for (const bool strict_ssl_enabled : {false, true}) {
    GstEngineTest::SetNetworkSettings(*engine_, strict_ssl_enabled, u"127.0.0.1:3128"_s, u"user"_s, u"pass"_s);
    ASSERT_TRUE(Load());
    ASSERT_NE(nullptr, GstEngineTest::Discoverer(*engine_));

    g_signal_emit_by_name(GstEngineTest::Discoverer(*engine_), "source-setup", source);

    gboolean strict_ssl = FALSE;
    gchar *proxy = nullptr;
    gchar *proxy_user = nullptr;
    gchar *proxy_pass = nullptr;
    g_object_get(source, "ssl-strict", &strict_ssl, "proxy", &proxy, "proxy-id", &proxy_user, "proxy-pw", &proxy_pass, nullptr);
    EXPECT_EQ(strict_ssl_enabled, strict_ssl == TRUE);
    EXPECT_TRUE(QByteArray(proxy).contains("127.0.0.1:3128")) << QByteArray(proxy).toStdString();
    EXPECT_STREQ("user", proxy_user);
    EXPECT_STREQ("pass", proxy_pass);
    g_free(proxy);
    g_free(proxy_user);
    g_free(proxy_pass);
  }

}

namespace {

struct StreamingThread {
  static void SourceSetup(GstDiscoverer *discoverer, GstElement *source, gpointer self) {
    Q_UNUSED(discoverer)
    GstObject *decodebin = gst_element_get_parent(source);
    g_signal_connect(G_OBJECT(decodebin), "pad-added", G_CALLBACK(PadAdded), self);
    gst_object_unref(decodebin);
  }

  static void PadAdded(GstElement *element, GstPad *pad, gpointer self) {
    Q_UNUSED(element)
    Q_UNUSED(pad)
    StreamingThread *instance = static_cast<StreamingThread*>(self);
    instance->pad_added.release();
    instance->engine_deleted.acquire();
    QThread::msleep(100);
  }

  QSemaphore pad_added;
  QSemaphore engine_deleted;
};

}  // namespace

// Regression test: deleting the engine while a stream was being discovered deadlocked in gst_discoverer_stop(), so Strawberry didn't quit.
TEST_F(GstEngineFadingTest, EngineIsDeletedWhileDiscovering) {

  ASSERT_TRUE(Load());
  ASSERT_TRUE(WaitFor([this]() { return !discovering_; }));
  ASSERT_NE(nullptr, GstEngineTest::Discoverer(*engine_));

  // Keeps the streaming thread of the discoverer in the pad added signal until the engine is being deleted.
  StreamingThread streaming_thread;
  g_signal_connect(G_OBJECT(GstEngineTest::Discoverer(*engine_)), "source-setup", G_CALLBACK(StreamingThread::SourceSetup), &streaming_thread);

  ASSERT_TRUE(Load());
  const bool pad_added = WaitFor([&streaming_thread]() { return streaming_thread.pad_added.available() > 0; });
  EXPECT_TRUE(pad_added);
  EXPECT_TRUE(GstEngineTest::WaitForPreroll(*engine_));

  streaming_thread.engine_deleted.release();
  engine_.reset();
  discovering_ = false;

}

// Regression test: the stream discoverer always used the default CD device, also when the CD is in another one.
TEST_F(GstEngineFadingTest, DiscovererUsesCDDevice) {

  GstElement *source = gst_element_factory_make("cdiocddasrc", nullptr);
  if (!source) {
    source = gst_element_factory_make("cdparanoiasrc", nullptr);
  }
  if (!source) {
    GTEST_SKIP() << "There is no CD source available";
  }
  gst_object_ref_sink(source);
  const auto cleanup = qScopeGuard([source]() { gst_object_unref(source); });

  url_ = QUrl(u"cdda:///dev/strawberry-test/1"_s);
  ASSERT_TRUE(Load());
  ASSERT_NE(nullptr, GstEngineTest::Discoverer(*engine_));

  g_signal_emit_by_name(GstEngineTest::Discoverer(*engine_), "source-setup", source);

  gchar *device = nullptr;
  g_object_get(source, "device", &device, nullptr);
  EXPECT_STREQ("/dev/strawberry-test", device);
  g_free(device);

}

// Regression test: a missing plugin always stopped playback, also when it's set to continue with the next song on errors.
TEST_F(GstEngineFadingTest, MissingPluginIsAnErrorForTheSong) {

  int invalid_songs = 0;
  int fatal_errors = 0;
  QObject::connect(&*engine_, &EngineBase::InvalidSongRequested, &*engine_, [&invalid_songs]() { ++invalid_songs; });
  QObject::connect(&*engine_, &EngineBase::FatalError, &*engine_, [&fatal_errors]() { ++fatal_errors; });

  ASSERT_TRUE(Load());
  GstEngineTest::PipelineError(*engine_, static_cast<int>(GST_CORE_ERROR), GST_CORE_ERROR_MISSING_PLUGIN);
  EXPECT_EQ(1, invalid_songs);
  EXPECT_EQ(0, fatal_errors);

  ASSERT_TRUE(Load());
  GstEngineTest::PipelineError(*engine_, static_cast<int>(GST_CORE_ERROR), GST_CORE_ERROR_STATE_CHANGE);
  EXPECT_EQ(1, invalid_songs);
  EXPECT_EQ(1, fatal_errors);

}

// Regression test: an infinite loudness, or a gain above the maximum volume, was refused by the volume element, which kept the gain of the previous track after a gapless transition.
TEST_F(GstEngineFadingTest, LoudnessNormalizationDoesNotKeepGainOfPreviousTrack) {

  GstEngineTest::SetLoudnessNormalization(*engine_, -23.0);
  ASSERT_TRUE(engine_->Load(url_, url_, EngineBase::TrackChangeType::Manual, false, 0, 0, -3.0));
  EXPECT_NEAR(0.1, GstEngineTest::LoudnessNormalizingVolume(*engine_), 0.0001);

  // The pipeline already has the URL, like after a gapless transition.
  for (const double loudness_lufs : {-std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
    ASSERT_TRUE(engine_->Load(url_, url_, EngineBase::TrackChangeType::Auto, false, 0, 0, -3.0));
    ASSERT_TRUE(engine_->Load(url_, url_, EngineBase::TrackChangeType::Auto, false, 0, 0, loudness_lufs));
    EXPECT_NEAR(1.0, GstEngineTest::LoudnessNormalizingVolume(*engine_), 0.0001);
  }

  GstEngineTest::DisableVolumeFullRange(*engine_);
  ASSERT_TRUE(engine_->Load(url_, url_, EngineBase::TrackChangeType::Auto, false, 0, 0, -3.0));
  EXPECT_NEAR(0.1, GstEngineTest::LoudnessNormalizingVolume(*engine_), 0.0001);
  ASSERT_TRUE(engine_->Load(url_, url_, EngineBase::TrackChangeType::Auto, false, 0, 0, -63.0));
  EXPECT_NEAR(10.0, GstEngineTest::LoudnessNormalizingVolume(*engine_), 0.0001);

}

TEST_F(GstEngineFadingTest, StopFadesOutPipelineWithFadingElement) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  ASSERT_TRUE(Load());

  engine_->Stop();

  EXPECT_EQ(1, GstEngineTest::FadingOutPipelines(*engine_));

}

// Regression test: with fading enabled after the pipeline was built, stopping played on at full volume for the fade duration and then cut off.
TEST_F(GstEngineFadingTest, StopDoesNotFadeOutPipelineWithoutFadingElement) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetFadingEnabled(*engine_, true);

  engine_->Stop();

  EXPECT_EQ(0, GstEngineTest::FadingOutPipelines(*engine_));

}

TEST_F(GstEngineFadingTest, CrossfadeFadesOutPipelineWithFadingElement) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  ASSERT_TRUE(Load());

  ASSERT_TRUE(Load());

  EXPECT_EQ(1, GstEngineTest::FadingOutPipelines(*engine_));

}

// Regression test: the fade out was longer than the rest of the track, so the track ended before it was faded out.
TEST_F(GstEngineFadingTest, FadeoutIsNotLongerThanRestOfTrack) {

  constexpr qint64 kPositionNanosec = 1000 * kNsecPerMsec;
  constexpr qint64 kSectionEndNanosec = 1200 * kNsecPerMsec;
  GstEngineTest::SetFadingEnabled(*engine_, true);

  // The end of the section is 0 for a track which is the whole file.
  for (const qint64 section_end_nanosec : {static_cast<qint64>(0), kSectionEndNanosec}) {
    for (const int fade_msec : {100, 60000}) {
      SCOPED_TRACE(section_end_nanosec);
      SCOPED_TRACE(fade_msec);
      GstEngineTest::SetFadeoutDuration(*engine_, fade_msec * kNsecPerMsec);
      ASSERT_TRUE(Load());
      ASSERT_TRUE(engine_->Play(true, kPositionNanosec));
      ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::Pipeline(*engine_)->position() == kPositionNanosec; }));
      GstEngineTest::SetSection(*engine_, 0, section_end_nanosec);
      const qint64 end_nanosec = section_end_nanosec > 0 ? section_end_nanosec : GstEngineTest::Pipeline(*engine_)->length();
      ASSERT_GT(end_nanosec, kPositionNanosec);
      // It's only paused to keep the position, a paused track isn't faded out.
      GstEngineTest::SetPipelinePlaying(*engine_);
      GstEngineTest::SetTargetState(*engine_, GST_STATE_PLAYING);
      engine_->Stop();
      ASSERT_EQ(1, GstEngineTest::FadingOutPipelines(*engine_));
      EXPECT_EQ(std::min(static_cast<qint64>(fade_msec), (end_nanosec - kPositionNanosec) / kNsecPerMsec), GstEngineTest::FadingOutDurationMsec(*engine_));
      GstEngineTest::FinishFadeouts(*engine_);
    }
  }

}

// Regression test: when Strawberry was quit during a crossfade, it exited while the previous track was still fading out, since the engine reported that all pipelines were finished when the current pipeline was finished.
// Regression test: the volume and mute were only set for the current track, the previous track was still heard while it faded out.
TEST_F(GstEngineFadingTest, VolumeAndMuteAreSetForPipelineFadingOut) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  GstEngineTest::SetFadeoutDuration(*engine_, 60 * kNsecPerSec);
  engine_->SetVolume(80);
  ASSERT_TRUE(Load());
  ASSERT_TRUE(Load());
  ASSERT_EQ(1, GstEngineTest::FadingOutPipelines(*engine_));
  EXPECT_EQ(80, GstEngineTest::FadingOutVolume(*engine_));
  EXPECT_FALSE(GstEngineTest::FadingOutMuted(*engine_));

  engine_->SetVolume(30);
  EXPECT_EQ(30, GstEngineTest::FadingOutVolume(*engine_));

  engine_->SetMute(true);
  EXPECT_TRUE(GstEngineTest::FadingOutMuted(*engine_));

  engine_->SetMute(false);
  EXPECT_FALSE(GstEngineTest::FadingOutMuted(*engine_));

}

// Regression test: the equalizer and balance were only set for the current track, the previous track was still heard with the old settings while it faded out.
TEST_F(GstEngineFadingTest, EqualizerAndBalanceAreSetForPipelineFadingOut) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  GstEngineTest::SetFadeoutDuration(*engine_, 60 * kNsecPerSec);
  engine_->SetStereoBalancerEnabled(true);
  engine_->SetEqualizerEnabled(true);
  engine_->SetEqualizerParameters(0, QList<int>(10, 0));
  ASSERT_TRUE(Load());
  ASSERT_TRUE(Load());
  ASSERT_EQ(1, GstEngineTest::FadingOutPipelines(*engine_));
  EXPECT_DOUBLE_EQ(0.0, GstEngineTest::FadingOutBalance(*engine_));
  EXPECT_DOUBLE_EQ(1.0, GstEngineTest::FadingOutEqualizerPreamp(*engine_));
  EXPECT_DOUBLE_EQ(0.0, GstEngineTest::FadingOutEqualizerGain(*engine_, 3));

  engine_->SetStereoBalance(-0.5F);
  EXPECT_DOUBLE_EQ(-0.5, GstEngineTest::FadingOutBalance(*engine_));

  // -100 is -24 dB, and 100 is +12 dB.
  engine_->SetEqualizerParameters(-100, QList<int>(10, 100));
  EXPECT_NEAR(std::pow(10.0, -24.0 / 20.0), GstEngineTest::FadingOutEqualizerPreamp(*engine_), 1e-6);
  EXPECT_NEAR(12.0, GstEngineTest::FadingOutEqualizerGain(*engine_, 3), 1e-6);

  engine_->SetEqualizerEnabled(false);
  EXPECT_DOUBLE_EQ(1.0, GstEngineTest::FadingOutEqualizerPreamp(*engine_));
  EXPECT_DOUBLE_EQ(0.0, GstEngineTest::FadingOutEqualizerGain(*engine_, 3));

  engine_->SetStereoBalancerEnabled(false);
  EXPECT_DOUBLE_EQ(0.0, GstEngineTest::FadingOutBalance(*engine_));

}

// Regression test: the previous track was still playing while it faded out when playback was paused.
TEST_F(GstEngineFadingTest, PauseStopsPipelineFadingOut) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  GstEngineTest::SetFadeoutDuration(*engine_, 60 * kNsecPerSec);

  for (const bool fadeout_pause : {false, true}) {
    GstEngineTest::SetFadeoutPauseEnabled(*engine_, fadeout_pause);
    ASSERT_TRUE(Load());
    ASSERT_TRUE(Load());
    ASSERT_EQ(1, GstEngineTest::FadingOutPipelines(*engine_));

    GstEngineTest::SetPipelinePlaying(*engine_);
    engine_->Pause();
    if (fadeout_pause) {
      // Both are fading out.
      EXPECT_EQ(1, GstEngineTest::FadingOutPipelines(*engine_));
      GstEngineTest::FinishFadeoutPause(*engine_);
      GstEngineTest::FinishFadeouts(*engine_);
    }
    EXPECT_EQ(0, GstEngineTest::FadingOutPipelines(*engine_));
    EXPECT_TRUE(GstEngineTest::HasPipeline(*engine_));
    EXPECT_TRUE(WaitFor([this]() { return GstEngineTest::OldPipelines(*engine_) == 0; }));

    engine_->Stop(true);
    EXPECT_EQ(0, GstEngineTest::FadingOutPipelines(*engine_));
  }

}

// Regression test: when pausing with a fade during a crossfade, the previous track was not faded out with the current track, it was cut off at a high volume.
TEST_F(GstEngineFadingTest, PauseFadesOutPipelineFadingOut) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  GstEngineTest::SetFadeoutPauseEnabled(*engine_, true);
  GstEngineTest::SetFadeoutPauseDuration(*engine_, 100 * kNsecPerMsec);

  // The fade of the previous track is only made shorter.
  for (const int fadeout_duration_msec : {60000, 40}) {
    SCOPED_TRACE(fadeout_duration_msec);
    GstEngineTest::SetFadeoutDuration(*engine_, fadeout_duration_msec * kNsecPerMsec);
    ASSERT_TRUE(Load());
    ASSERT_TRUE(Load());
    ASSERT_EQ(1, GstEngineTest::FadingOutPipelines(*engine_));
    GstEngineTest::SetFadingOutFaderTime(*engine_, GstEngineTest::FadingOutFaderDuration(*engine_) * 3 / 4);

    GstEngineTest::SetPipelinePlaying(*engine_);
    engine_->Pause();
    ASSERT_TRUE(GstEngineTest::FadingOutToPause(*engine_));
    EXPECT_EQ(std::min(fadeout_duration_msec, 100), GstEngineTest::FadingOutFaderDuration(*engine_));
    EXPECT_NEAR(0.75, GstEngineTest::FadingOutFaderVolume(*engine_), 0.02);

    // It's not cut off when the current track is paused, it's removed when its own fade finished.
    GstEngineTest::FinishFadeoutPause(*engine_);
    EXPECT_EQ(1, GstEngineTest::FadingOutPipelines(*engine_));
    EXPECT_TRUE(WaitFor([this]() { return GstEngineTest::FadingOutPipelines(*engine_) == 0; }));

    engine_->Stop(true);
  }

}

// Regression test: a paused track was faded out when stopping or changing track, although it's silent, so the audio device was kept open, and the next track was faded in from silence.
TEST_F(GstEngineFadingTest, PausedTrackIsNotFadedOut) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  GstEngineTest::SetFadeoutDuration(*engine_, 60 * kNsecPerSec);

  for (const bool stop : {false, true}) {
    for (const bool fading_to_pause : {false, true}) {
      SCOPED_TRACE(QStringLiteral("stop: %1 fading to pause: %2").arg(stop).arg(fading_to_pause).toStdString());
      GstEngineTest::SetFadeoutPauseEnabled(*engine_, fading_to_pause);
      ASSERT_TRUE(Load());
      GstEngineTest::SetPipelinePlaying(*engine_);
      engine_->Pause();
      if (!fading_to_pause) {
        GstEngineTest::SetPipelineState(*engine_, GST_STATE_PAUSED);
      }
      ASSERT_EQ(EngineBase::State::Paused, engine_->state());
      ASSERT_EQ(fading_to_pause, GstEngineTest::FadingOutToPause(*engine_));

      if (stop) {
        engine_->Stop();
      }
      else {
        ASSERT_TRUE(Load());
        EXPECT_EQ(fading_to_pause, GstEngineTest::FadingIn(*engine_));
      }

      // It's still heard while it's fading out to pause.
      EXPECT_EQ(fading_to_pause ? 1 : 0, GstEngineTest::FadingOutPipelines(*engine_));

      engine_->Stop(true);
      GstEngineTest::FinishFadeouts(*engine_);
      ASSERT_TRUE(WaitFor([this]() { return GstEngineTest::OldPipelines(*engine_) == 0; }));
    }
  }

}

// A previous track which already faded out must not be heard again when pausing.
TEST_F(GstEngineFadingTest, PauseDoesNotFadeOutSilentPipelineAgain) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  GstEngineTest::SetFadeoutPauseEnabled(*engine_, true);
  GstEngineTest::SetFadeoutDuration(*engine_, 60 * kNsecPerSec);
  ASSERT_TRUE(Load());
  ASSERT_TRUE(Load());
  ASSERT_EQ(1, GstEngineTest::FadingOutPipelines(*engine_));
  GstEngineTest::FinishFadingOutFader(*engine_);
  ASSERT_FALSE(GstEngineTest::FadingOutFaderActive(*engine_));

  GstEngineTest::SetPipelinePlaying(*engine_);
  engine_->Pause();
  ASSERT_TRUE(GstEngineTest::FadingOutToPause(*engine_));
  EXPECT_FALSE(GstEngineTest::FadingOutFaderActive(*engine_));
  EXPECT_DOUBLE_EQ(0.0, GstEngineTest::FadingOutFaderVolume(*engine_));

}

TEST_F(GstEngineFadingTest, FinishedIsEmittedAfterCrossfadeFadeOut) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  // The fade out is finished by the test.
  GstEngineTest::SetFadeoutDuration(*engine_, 60 * kNsecPerSec);
  ASSERT_TRUE(Load());
  ASSERT_TRUE(Load());
  ASSERT_EQ(1, GstEngineTest::FadingOutPipelines(*engine_));

  int finished = 0;
  QObject::connect(&*engine_, &EngineBase::Finished, &*engine_, [&finished]() { ++finished; });

  // Stopped without fading out the current pipeline.
  engine_->Stop(true);
  ASSERT_TRUE(WaitFor([this]() { return GstEngineTest::OldPipelines(*engine_) == 0; }));
  ProcessEventsFor(100);
  EXPECT_EQ(0, finished);

  GstEngineTest::FinishFadeouts(*engine_);
  ASSERT_TRUE(WaitFor([this]() { return GstEngineTest::OldPipelines(*engine_) == 0; }));
  ProcessEventsFor(100);
  EXPECT_EQ(1, finished);

}

// Regression test: with crossfading enabled after the pipeline was built, the old track played on at full volume over the new track and then cut off.
TEST_F(GstEngineFadingTest, CrossfadeDoesNotFadeOutPipelineWithoutFadingElement) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetFadingEnabled(*engine_, true);

  ASSERT_TRUE(Load());

  EXPECT_EQ(0, GstEngineTest::FadingOutPipelines(*engine_));

}

TEST_F(GstEngineFadingTest, PauseFadesOutPipelineWithFadingElement) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelinePlaying(*engine_);

  engine_->Pause();

  EXPECT_TRUE(GstEngineTest::FadingOutToPause(*engine_));

}

// Regression test: with pause fading enabled after the pipeline was built, pausing played on at full volume for the fade duration and then cut off.
TEST_F(GstEngineFadingTest, PauseDoesNotFadeOutPipelineWithoutFadingElement) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::SetFadingEnabled(*engine_, true);

  engine_->Pause();

  EXPECT_FALSE(GstEngineTest::FadingOutToPause(*engine_));

}

// Regression test: with automatic crossfading, the player started the next track for a track which is paused near the end, since it was completely read.
TEST_F(GstEngineFadingTest, AutoCrossfadeIsNotDueWhilePaused) {

  GstEngineTest::SetAutoCrossfadeEnabled(*engine_, true);
  int auto_crossfade_due = 0;
  QObject::connect(&*engine_, &EngineBase::AutoCrossfadeDue, &*engine_, [&auto_crossfade_due]() { ++auto_crossfade_due; });

  ASSERT_TRUE(Load());
  int pipeline_about_to_finish = 0;
  QObject::connect(GstEngineTest::Pipeline(*engine_), &GstEnginePipeline::AboutToFinish, &*engine_, [&pipeline_about_to_finish]() { ++pipeline_about_to_finish; });

  // The track is short, so it's completely read when the pipeline is paused.
  ASSERT_TRUE(engine_->Play(true, 1300 * kNsecPerMsec));
  ASSERT_TRUE(WaitForPipeline([this, &pipeline_about_to_finish]() { return engine_->state() == EngineBase::State::Paused && pipeline_about_to_finish > 0; }));
  ProcessEventsFor(200);
  EXPECT_EQ(EngineBase::State::Paused, engine_->state());
  EXPECT_EQ(0, auto_crossfade_due);

  // It's due when the timer is started, like when playback is resumed, the rest of the track is shorter than the fade.
  // Playback isn't resumed here, since the fake output isn't synchronized, so the short track would end before the timer.
  GstEngineTest::StartTimers(*engine_);
  EXPECT_TRUE(WaitFor([&auto_crossfade_due]() { return auto_crossfade_due > 0; }));
  EXPECT_EQ(1, auto_crossfade_due);

}

// Regression test: with automatic crossfading, the next track was started seconds before the current track had to fade out, so the end of the track was never heard.
TEST_F(GstEngineFadingTest, AutoCrossfadeIsDueWhenRestOfTrackIsFade) {

  constexpr qint64 kFadeNanosec = 2 * kNsecPerSec;
  GstEngineTest::SetAutoCrossfadeEnabled(*engine_, true);
  GstEngineTest::SetFadeoutDuration(*engine_, kFadeNanosec);
  int auto_crossfade_due = 0;
  QObject::connect(&*engine_, &EngineBase::AutoCrossfadeDue, &*engine_, [&auto_crossfade_due]() { ++auto_crossfade_due; });
  ASSERT_TRUE(Load());

  GstEngineTest::CheckAutoCrossfade(*engine_, kFadeNanosec + 5 * kNsecPerSec);
  EXPECT_EQ(0, auto_crossfade_due);
  EXPECT_GT(GstEngineTest::TimerRemainingMsec(*engine_), 500);

  // The timer elapses when it's due.
  GstEngineTest::CheckAutoCrossfade(*engine_, kFadeNanosec + 200 * kNsecPerMsec);
  EXPECT_EQ(0, auto_crossfade_due);
  EXPECT_LE(GstEngineTest::TimerRemainingMsec(*engine_), 200);

  GstEngineTest::CheckAutoCrossfade(*engine_, kFadeNanosec);
  EXPECT_EQ(1, auto_crossfade_due);
  GstEngineTest::CheckAutoCrossfade(*engine_, kFadeNanosec - kNsecPerSec);
  EXPECT_EQ(1, auto_crossfade_due);

  // It's due again after seeking back.
  GstEngineTest::CheckAutoCrossfade(*engine_, kFadeNanosec + 5 * kNsecPerSec);
  GstEngineTest::CheckAutoCrossfade(*engine_, kFadeNanosec);
  EXPECT_EQ(2, auto_crossfade_due);

  // Not without automatic crossfading.
  GstEngineTest::SetAutoCrossfadeEnabled(*engine_, false);
  GstEngineTest::CheckAutoCrossfade(*engine_, kFadeNanosec + 5 * kNsecPerSec);
  GstEngineTest::CheckAutoCrossfade(*engine_, kFadeNanosec);
  EXPECT_EQ(2, auto_crossfade_due);

}

// Regression test: with automatic crossfading, a track shorter than about twice the fade was faded out before it reached full volume.
TEST_F(GstEngineFadingTest, CrossfadeIsShorterForShortTrack) {

  constexpr qint64 kFadeNanosec = 2 * kNsecPerSec;
  GstEngineTest::SetFadingEnabled(*engine_, true);
  GstEngineTest::SetFadeoutDuration(*engine_, kFadeNanosec);
  int auto_crossfade_due = 0;
  QObject::connect(&*engine_, &EngineBase::AutoCrossfadeDue, &*engine_, [&auto_crossfade_due]() { ++auto_crossfade_due; });
  ASSERT_TRUE(Load());

  // The fade is at most a third of the track, the length is not known when it's 0.
  const QList<std::pair<qint64, qint64>> tracks{{3 * kNsecPerSec, kNsecPerSec}, {60 * kNsecPerSec, kFadeNanosec}, {0, kFadeNanosec}};
  for (const auto &[length_nanosec, expected_fade_nanosec] : tracks) {
    SCOPED_TRACE(length_nanosec);
    ASSERT_TRUE(engine_->Load(url_, url_, EngineBase::TrackChangeType::Auto, false, 0, length_nanosec, std::nullopt));
    ASSERT_TRUE(GstEngineTest::FadingIn(*engine_));
    EXPECT_EQ(expected_fade_nanosec / kNsecPerMsec, GstEngineTest::FadingInDurationMsec(*engine_));
    auto_crossfade_due = 0;
    GstEngineTest::CheckAutoCrossfade(*engine_, expected_fade_nanosec + 100 * kNsecPerMsec);
    EXPECT_EQ(0, auto_crossfade_due);
    GstEngineTest::CheckAutoCrossfade(*engine_, expected_fade_nanosec);
    EXPECT_EQ(1, auto_crossfade_due);
  }

}

// Regression test: when a track failed during a crossfade, like for a missing file, the track after it was not faded in, although the track before it was still fading out.
TEST_F(GstEngineFadingTest, TrackAfterFailedTrackIsFadedIn) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  GstEngineTest::SetFadeoutDuration(*engine_, 60 * kNsecPerSec);

  for (const bool silent : {false, true}) {
    SCOPED_TRACE(silent);
    ASSERT_TRUE(Load());
    ASSERT_TRUE(Load());
    ASSERT_EQ(1, GstEngineTest::FadingOutPipelines(*engine_));
    if (silent) {
      GstEngineTest::FinishFadingOutFader(*engine_);
    }
    GstEngineTest::FailCurrentPipeline(*engine_);
    ASSERT_FALSE(GstEngineTest::HasPipeline(*engine_));

    ASSERT_TRUE(Load());
    // Not when the track before it already faded out, there is nothing to crossfade with then.
    EXPECT_EQ(!silent, GstEngineTest::FadingIn(*engine_));

    engine_->Stop(true);
    GstEngineTest::FinishFadeouts(*engine_);
    ASSERT_TRUE(WaitFor([this]() { return GstEngineTest::OldPipelines(*engine_) == 0; }));
  }

}

// Regression test: the analyzer got the audio when it was sent to the audio device, before the buffer of the device was played, so it was ahead of the audio by the length of that buffer.
TEST_F(GstEngineFadingTest, ScopeIsTheAudioHeardNow) {

  ASSERT_TRUE(Load());
  ASSERT_TRUE(GstEngineTest::WaitForPreroll(*engine_));
  QCoreApplication::processEvents();
  GstEngineTest::ClearScopeBuffers(*engine_);

  constexpr int kChunkLengthMsec = 40;
  constexpr GstClockTime kDuration = 40 * GST_MSECOND;
  GstEngineTest::SetRunningTime(*engine_, GST_SECOND);
  for (int16_t i = 0; i < 5; ++i) {
    GstEngineTest::AddScopeBuffer(*engine_, static_cast<int16_t>(i + 1), GST_SECOND + (static_cast<GstClockTime>(i) * kDuration), kDuration);
  }

  EXPECT_EQ(1, engine_->scope(kChunkLengthMsec).front());

  // The second buffer is not heard yet.
  GstEngineTest::SetRunningTime(*engine_, GST_SECOND + kDuration - 1);
  EXPECT_EQ(1, engine_->scope(kChunkLengthMsec).front());

  GstEngineTest::SetRunningTime(*engine_, GST_SECOND + kDuration);
  EXPECT_EQ(2, engine_->scope(kChunkLengthMsec).front());

  // The third buffer was already played.
  GstEngineTest::SetRunningTime(*engine_, GST_SECOND + (3 * kDuration));
  EXPECT_EQ(4, engine_->scope(kChunkLengthMsec).front());

  // The running time starts again after a seek, and the fifth buffer is not played.
  GstEngineTest::AddScopeBuffer(*engine_, 6, 0, kDuration);
  EXPECT_EQ(1, GstEngineTest::ScopeBuffers(*engine_));
  GstEngineTest::SetRunningTime(*engine_, 0);
  EXPECT_EQ(6, engine_->scope(kChunkLengthMsec).front());

}

// The analyzer can start in the middle of a long buffer, like when it's shown while playing.
TEST_F(GstEngineFadingTest, ScopeStartsInTheMiddleOfBuffer) {

  ASSERT_TRUE(Load());
  ASSERT_TRUE(GstEngineTest::WaitForPreroll(*engine_));
  QCoreApplication::processEvents();
  GstEngineTest::ClearScopeBuffers(*engine_);

  // 400 ms with 100 samples per ms, each sample is the chunk of 40 ms it's in.
  constexpr int kChunkLengthMsec = 40;
  QList<int16_t> samples;
  for (int i = 0; i < 40000; ++i) {
    samples << static_cast<int16_t>(i / 4000);
  }
  GstEngineTest::SetRunningTime(*engine_, GST_SECOND + (210 * GST_MSECOND));
  GstEngineTest::AddScopeBuffer(*engine_, samples, GST_SECOND, 400 * GST_MSECOND);

  EXPECT_EQ(5, engine_->scope(kChunkLengthMsec).front());
  EXPECT_EQ(6, engine_->scope(kChunkLengthMsec).front());

}

// Regression test: only the samples of one frame of the analyzer were used, so with a low sample rate, the rest of the scope was silent.
TEST_F(GstEngineFadingTest, ScopeIsFilledWithLowSampleRate) {

  ASSERT_TRUE(Load());
  ASSERT_TRUE(GstEngineTest::WaitForPreroll(*engine_));
  QCoreApplication::processEvents();

  for (const int sample_rate : { 8000, 11025, 22050, 44100 }) {
    for (const int chunk_length_msec : { 16, 40 }) {
      SCOPED_TRACE(testing::Message() << "Sample rate " << sample_rate << " chunk length " << chunk_length_msec);
      GstEngineTest::ClearScopeBuffers(*engine_);
      GstEngineTest::SetRunningTime(*engine_, GST_SECOND);

      // Two buffers of 200 ms with two channels, each sample is its position, starting with 1.
      const int buffer_samples = sample_rate / 5 * 2;
      for (int buffer = 0; buffer < 2; ++buffer) {
        QList<int16_t> samples;
        for (int i = 0; i < buffer_samples; ++i) {
          samples << static_cast<int16_t>((buffer * buffer_samples) + i + 1);
        }
        GstEngineTest::AddScopeBuffer(*engine_, samples, GST_SECOND + (static_cast<GstClockTime>(buffer) * 200 * GST_MSECOND), 200 * GST_MSECOND);
      }

      // Each chunk starts after the length of a chunk, and has all the samples from there, also when it continues in the next buffer.
      int previous_first_sample = 0;
      for (int chunk = 0; chunk < 200 / chunk_length_msec; ++chunk) {
        const EngineBase::Scope scope = engine_->scope(chunk_length_msec);
        ASSERT_EQ(static_cast<size_t>(EngineBase::kScopeSize), scope.size());
        const int first_sample = scope.front();
        if (chunk == 0) {
          ASSERT_EQ(1, first_sample);
        }
        else {
          ASSERT_NEAR(sample_rate * 2 * chunk_length_msec / 1000, first_sample - previous_first_sample, chunk_length_msec);
        }
        previous_first_sample = first_sample;
        for (size_t i = 0; i < scope.size(); ++i) {
          ASSERT_EQ(static_cast<int16_t>(first_sample + static_cast<int>(i)), scope[i]) << "Chunk " << chunk << " sample " << i;
        }
      }
    }
  }

}

// Regression test: the rest of the scope was silent when a buffer was shorter than the scope, like with a high sample rate, where the buffers have fewer samples after the sample rate is reduced.
TEST_F(GstEngineFadingTest, ScopeContinuesWithNextBuffers) {

  ASSERT_TRUE(Load());
  ASSERT_TRUE(GstEngineTest::WaitForPreroll(*engine_));
  QCoreApplication::processEvents();
  GstEngineTest::ClearScopeBuffers(*engine_);

  constexpr int kChunkLengthMsec = 40;
  constexpr int kSamples = 400;
  constexpr GstClockTime kDuration = 4 * GST_MSECOND;
  GstEngineTest::SetRunningTime(*engine_, GST_SECOND);
  for (int16_t i = 0; i < 4; ++i) {
    GstEngineTest::AddScopeBuffer(*engine_, QList<int16_t>(kSamples, static_cast<int16_t>(i + 1)), GST_SECOND + (static_cast<GstClockTime>(i) * kDuration), kDuration);
  }

  const EngineBase::Scope scope = engine_->scope(kChunkLengthMsec);
  ASSERT_EQ(static_cast<size_t>(EngineBase::kScopeSize), scope.size());
  for (size_t i = 0; i < scope.size(); ++i) {
    ASSERT_EQ(static_cast<int16_t>((i / kSamples) + 1), scope[i]) << "Sample " << i;
  }

  // The next buffers are still used when they are heard.
  EXPECT_EQ(3, GstEngineTest::ScopeBuffers(*engine_));
  GstEngineTest::SetRunningTime(*engine_, GST_SECOND + (3 * kDuration));
  const EngineBase::Scope last_scope = engine_->scope(kChunkLengthMsec);
  EXPECT_EQ(4, last_scope.front());
  // There is no buffer after the last one.
  EXPECT_EQ(0, last_scope.back());

}

// Regression test: the scope kept the samples of the previous track until the first audio of the next track was heard, so the analyzer showed the end of the previous track.
TEST_F(GstEngineFadingTest, ScopeIsSilentUntilNextTrackIsHeard) {

  ASSERT_TRUE(Load());
  ASSERT_TRUE(GstEngineTest::WaitForPreroll(*engine_));
  QCoreApplication::processEvents();
  GstEngineTest::ClearScopeBuffers(*engine_);

  // The buffer has more chunks which are not used yet.
  constexpr int kChunkLengthMsec = 40;
  constexpr GstClockTime kDuration = 400 * GST_MSECOND;
  const QList<int16_t> samples(40000, 1);
  GstEngineTest::SetRunningTime(*engine_, GST_SECOND);
  GstEngineTest::AddScopeBuffer(*engine_, samples, GST_SECOND, kDuration);
  EXPECT_EQ(1, engine_->scope(kChunkLengthMsec).front());

  ASSERT_TRUE(Load());
  ASSERT_TRUE(GstEngineTest::WaitForPreroll(*engine_));
  QCoreApplication::processEvents();
  GstEngineTest::ClearScopeBuffers(*engine_);

  // The first buffer of the next track is waiting in the buffer of the audio device.
  GstEngineTest::SetRunningTime(*engine_, 0);
  GstEngineTest::AddScopeBuffer(*engine_, QList<int16_t>(40000, 2), 200 * GST_MSECOND, kDuration);
  for (int i = 0; i < 3; ++i) {
    const EngineBase::Scope scope = engine_->scope(kChunkLengthMsec);
    ASSERT_EQ(static_cast<size_t>(EngineBase::kScopeSize), scope.size());
    EXPECT_EQ(scope.size(), static_cast<size_t>(std::count(scope.cbegin(), scope.cend(), 0)));
  }
  EXPECT_EQ(1, GstEngineTest::ScopeBuffers(*engine_));

  GstEngineTest::SetRunningTime(*engine_, 200 * GST_MSECOND);
  EXPECT_EQ(2, engine_->scope(kChunkLengthMsec).front());

  // The scope is kept between two buffers of the same track.
  GstEngineTest::SetRunningTime(*engine_, 610 * GST_MSECOND);
  for (int i = 0; i < 20; ++i) {
    EXPECT_EQ(2, engine_->scope(kChunkLengthMsec).front());
  }

}

// The scope is not used while the analyzer is hidden.
TEST_F(GstEngineFadingTest, ScopeBuffersAreLimitedWithoutAnalyzer) {

  ASSERT_TRUE(Load());
  ASSERT_TRUE(GstEngineTest::WaitForPreroll(*engine_));
  QCoreApplication::processEvents();
  GstEngineTest::ClearScopeBuffers(*engine_);

  // 200 ms is waiting in the buffer of the audio device.
  constexpr GstClockTime kDuration = 40 * GST_MSECOND;
  for (int i = 0; i < 500; ++i) {
    const GstClockTime running_time = static_cast<GstClockTime>(i) * kDuration;
    GstEngineTest::SetRunningTime(*engine_, running_time > 200 * GST_MSECOND ? running_time - (200 * GST_MSECOND) : 0);
    GstEngineTest::AddScopeBuffer(*engine_, 1, running_time, kDuration);
    ASSERT_LE(GstEngineTest::ScopeBuffers(*engine_), 6);
  }

  // Also when the clock doesn't advance.
  GstEngineTest::ClearScopeBuffers(*engine_);
  GstEngineTest::SetRunningTime(*engine_, 0);
  for (int i = 0; i < 500; ++i) {
    GstEngineTest::AddScopeBuffer(*engine_, 1, static_cast<GstClockTime>(i) * kDuration, kDuration);
  }
  EXPECT_EQ(126, GstEngineTest::ScopeBuffers(*engine_));

}

// The next track is preloaded when the track is completely read, also while paused.
TEST_F(GstEngineFadingTest, PausedTrackIsAboutToEnd) {

  int track_about_to_end = 0;
  QObject::connect(&*engine_, &EngineBase::TrackAboutToEnd, &*engine_, [&track_about_to_end]() { ++track_about_to_end; });

  ASSERT_TRUE(Load());
  ASSERT_TRUE(engine_->Play(true, 1000 * kNsecPerMsec));
  EXPECT_TRUE(WaitForPipeline([&track_about_to_end]() { return track_about_to_end > 0; }));
  EXPECT_EQ(EngineBase::State::Paused, engine_->state());

}

// Buffering pauses the pipeline, so pausing while buffering doesn't fade out.
TEST_F(GstEngineFadingTest, PauseWhileBufferingDoesNotFadeOut) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::SetBuffering(*engine_, true);

  engine_->Pause();

  EXPECT_FALSE(GstEngineTest::FadingOutToPause(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: the pipeline of the next track was faded in from silence when it was unpaused after a pause without fading, since the previous track was faded out to pause.
TEST_F(GstEngineFadingTest, LoadAfterFadeOutToPauseDoesNotFadeInNextTrack) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelinePlaying(*engine_);
  engine_->Pause();
  ASSERT_TRUE(GstEngineTest::FadingOutToPause(*engine_));
  GstEngineTest::FinishFadeoutPause(*engine_);
  ASSERT_TRUE(GstEngineTest::HasFadedOutToPause(*engine_));

  ASSERT_TRUE(Load());

  EXPECT_FALSE(GstEngineTest::HasFadedOutToPause(*engine_));

}

// Regression test: loading the next track while the previous one faded out to pause, starting playback stopped the fade out, which marked the next track as faded out.
TEST_F(GstEngineFadingTest, LoadDuringFadeOutToPauseDoesNotFadeInNextTrack) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelinePlaying(*engine_);
  engine_->Pause();
  ASSERT_TRUE(GstEngineTest::FadingOutToPause(*engine_));

  ASSERT_TRUE(Load());
  EXPECT_FALSE(GstEngineTest::FadingOutToPause(*engine_));

  ASSERT_TRUE(engine_->Play(false, 0));

  EXPECT_FALSE(GstEngineTest::HasFadedOutToPause(*engine_));

}

// Regression test: after stopping a track while it faded out to pause, the next track was faded in from silence when it was unpaused.
TEST_F(GstEngineFadingTest, StopAfterFadeOutToPauseDoesNotFadeInNextTrack) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelinePlaying(*engine_);
  engine_->Pause();
  ASSERT_TRUE(GstEngineTest::FadingOutToPause(*engine_));

  // Stopping during the fade out to pause stops it.
  engine_->Stop();

  EXPECT_FALSE(GstEngineTest::FadingOutToPause(*engine_));
  EXPECT_FALSE(GstEngineTest::HasFadedOutToPause(*engine_));

}

// The pipeline which was faded out to pause is faded in again when it's unpaused.
TEST_F(GstEngineFadingTest, UnpauseAfterFadeOutToPauseFadesIn) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelinePlaying(*engine_);
  engine_->Pause();
  GstEngineTest::FinishFadeoutPause(*engine_);
  ASSERT_TRUE(GstEngineTest::HasFadedOutToPause(*engine_));

  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PAUSED);
  engine_->Unpause();

  EXPECT_FALSE(GstEngineTest::HasFadedOutToPause(*engine_));

}

// Regression test: the engine still reported playing after a pause until the pipeline was paused, so resuming right after pausing was ignored, or paused it again.
TEST_F(GstEngineFadingTest, UnpauseBeforePipelineIsPausedResumes) {

  for (const bool fade : {false, true}) {
    SCOPED_TRACE(fade);
    GstEngineTest::SetFadingEnabled(*engine_, fade);
    ASSERT_TRUE(Load());
    GstEngineTest::SetPipelinePlaying(*engine_);
    GstEngineTest::SetTargetState(*engine_, GST_STATE_PLAYING);
    ASSERT_EQ(EngineBase::State::Playing, engine_->state());

    engine_->Pause();
    if (fade) {
      GstEngineTest::FinishFadeoutPause(*engine_);
    }

    // The state changed message for the pause is not handled yet.
    ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PipelineState(*engine_));
    ASSERT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
    EXPECT_EQ(EngineBase::State::Paused, engine_->state());

    // Pausing again changes nothing, it doesn't fade out again.
    QList<EngineBase::State> states;
    const QMetaObject::Connection connection = QObject::connect(&*engine_, &EngineBase::StateChanged, &*engine_, [&states](const EngineBase::State state) { states << state; });
    engine_->Pause();
    EXPECT_FALSE(GstEngineTest::FadingOutToPause(*engine_));
    EXPECT_TRUE(states.isEmpty());

    engine_->Unpause();
    EXPECT_EQ(EngineBase::State::Playing, engine_->state());
    EXPECT_EQ(QList<EngineBase::State>() << EngineBase::State::Playing, states);
    EXPECT_FALSE(GstEngineTest::HasFadedOutToPause(*engine_));
    QObject::disconnect(connection);
  }

}

// Regression test: starting a track with the same URL right after a pause was ignored, since the pipeline was not paused yet.
TEST_F(GstEngineFadingTest, PlayBeforePipelineIsPausedStartsPlayback) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::SetTargetState(*engine_, GST_STATE_PLAYING);
  engine_->Pause();
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PipelineState(*engine_));

  ASSERT_TRUE(engine_->Play(false, 0));
  EXPECT_EQ(EngineBase::State::Playing, engine_->state());
  EXPECT_TRUE(GstEngineTest::PlayPending(*engine_) || GstEngineTest::TargetState(*engine_) == GST_STATE_PLAYING);

}

// Regression test: resuming while the track faded out to pause was ignored, and the track was paused when it had faded out.
TEST_F(GstEngineFadingTest, UnpauseDuringFadeOutToPauseFadesInAgain) {

  GstEngineTest::SetFadingEnabled(*engine_, true);
  GstEngineTest::SetFadeoutPauseDuration(*engine_, 10 * kNsecPerSec);
  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelinePlaying(*engine_);

  QList<EngineBase::State> states;
  QObject::connect(&*engine_, &EngineBase::StateChanged, &*engine_, [&states](const EngineBase::State state) { states << state; });

  // The state is paused right away, so the play and pause buttons and the media keys resume the track.
  engine_->Pause();
  ASSERT_TRUE(GstEngineTest::FadingOutToPause(*engine_));
  EXPECT_EQ(EngineBase::State::Paused, engine_->state());

  // Pausing again changes nothing.
  engine_->Pause();
  EXPECT_TRUE(GstEngineTest::FadingOutToPause(*engine_));

  GstEngineTest::SetFaderTime(*engine_, 6000);
  EXPECT_NEAR(0.6, GstEngineTest::FaderVolume(*engine_), 0.05);

  engine_->Unpause();
  EXPECT_FALSE(GstEngineTest::FadingOutToPause(*engine_));
  EXPECT_FALSE(GstEngineTest::HasFadedOutToPause(*engine_));
  EXPECT_TRUE(GstEngineTest::FadingIn(*engine_));
  EXPECT_NEAR(0.6, GstEngineTest::FaderVolume(*engine_), 0.05);
  EXPECT_EQ(EngineBase::State::Playing, engine_->state());

  // It can be paused again while it fades in.
  engine_->Pause();
  EXPECT_TRUE(GstEngineTest::FadingOutToPause(*engine_));
  EXPECT_FALSE(GstEngineTest::FadingIn(*engine_));
  GstEngineTest::FinishFadeoutPause(*engine_);
  EXPECT_FALSE(GstEngineTest::FadingOutToPause(*engine_));
  EXPECT_TRUE(GstEngineTest::HasFadedOutToPause(*engine_));

  EXPECT_EQ(QList<EngineBase::State>() << EngineBase::State::Paused << EngineBase::State::Playing << EngineBase::State::Paused, states);

}

class GstEngineSeekTest : public GstEngineFadingTest {
 protected:
  // Processes events for longer than the seek delay, so a waiting seek is applied.
  static void ProcessEventsForSeekDelay() {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 500) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
  }

  // The pipeline is not active before the bus messages are processed, so about-to-finish is blocked before it has any effect.
  bool Load() {
    if (!GstEngineFadingTest::Load()) return false;
    GstEngineTest::BlockAboutToFinish(*engine_);
    return true;
  }

  static constexpr qint64 kFirstSeekNanosec = 1000 * kNsecPerMsec;
  static constexpr qint64 kSecondSeekNanosec = 2000 * kNsecPerMsec;
  static constexpr qint64 kThirdSeekNanosec = 1500 * kNsecPerMsec;
  static constexpr qint64 kFourthSeekNanosec = 500 * kNsecPerMsec;
};

// A seek right after another one waits, and is applied after the seek delay.
TEST_F(GstEngineSeekTest, WaitingSeekIsApplied) {

  ASSERT_TRUE(Load());

  engine_->Seek(kFirstSeekNanosec);
  ASSERT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));
  engine_->Seek(kSecondSeekNanosec);
  ASSERT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));

  ProcessEventsForSeekDelay();

  EXPECT_EQ(kSecondSeekNanosec, GstEngineTest::PendingSeek(*engine_));

}

// Regression test: a seek waiting when the next track was loaded was applied to the next track.
TEST_F(GstEngineSeekTest, WaitingSeekIsNotAppliedToNextLoadedTrack) {

  ASSERT_TRUE(Load());
  engine_->Seek(kFirstSeekNanosec);
  engine_->Seek(kSecondSeekNanosec);

  ASSERT_TRUE(Load());
  ASSERT_EQ(-1, GstEngineTest::PendingSeek(*engine_));

  ProcessEventsForSeekDelay();

  EXPECT_EQ(-1, GstEngineTest::PendingSeek(*engine_));

}

// Regression test: the pipeline can move on to the next section of a multipart file on the streaming thread after the engine checked the track, the pipeline checks it again.
TEST_F(GstEngineSeekTest, PipelineSeekForPreviousTrackIsNotApplied) {

  ASSERT_TRUE(Load());
  const int track_changes = GstEngineTest::TrackChanges(*engine_);

  EXPECT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, track_changes + 1));
  EXPECT_EQ(-1, GstEngineTest::PendingSeek(*engine_));

  EXPECT_TRUE(GstEngineTest::PipelineSeek(*engine_, kSecondSeekNanosec, track_changes));
  EXPECT_EQ(kSecondSeekNanosec, GstEngineTest::PendingSeek(*engine_));

}

// A pending seek is retried when the pipeline is ready, the pipeline is not active in the test, so the retry stores it as pending seek again.
TEST_F(GstEngineSeekTest, PendingSeekIsRetried) {

  ASSERT_TRUE(Load());
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  ASSERT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));

  GstEngineTest::ProcessPendingSeek(*engine_);
  ASSERT_EQ(-1, GstEngineTest::PendingSeek(*engine_));
  ProcessEventsForSeekDelay();

  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));

}

// Regression test: the track the pending seek was for was not kept, so a retry after the pipeline moved on to the next track was applied to the next track.
TEST_F(GstEngineSeekTest, PendingSeekForPreviousTrackIsNotRetried) {

  ASSERT_TRUE(Load());
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  ASSERT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));

  GstEngineTest::StartNextTrack(*engine_, url_);
  GstEngineTest::ProcessPendingSeek(*engine_);
  ProcessEventsForSeekDelay();

  EXPECT_EQ(-1, GstEngineTest::PendingSeek(*engine_));

}

// Regression test: the same for the delayed retry after the next URL was reverted for the seek.
TEST_F(GstEngineSeekTest, PendingSeekForPreviousTrackIsNotRetriedAfterNextUrlReset) {

  ASSERT_TRUE(Load());
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  ASSERT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));

  GstEngineTest::StartNextTrack(*engine_, url_);
  GstEngineTest::ProcessPendingSeekAfterNextUrlReset(*engine_);
  ProcessEventsForSeekDelay();

  EXPECT_EQ(-1, GstEngineTest::PendingSeek(*engine_));

}

// Regression test: when the next stream started before the pipeline went to READY for a seek while the next URL was set, the next URL was not reverted, and the pipeline was not resumed either, so it stayed in READY.
TEST_F(GstEngineSeekTest, NextStreamStartedBeforeSeekResetResumesNextTrack) {

  ASSERT_TRUE(Load());
  // The next track is another file, so the test can tell which track is opened.
  next_resource_ = std::make_unique<TemporaryResource>(u":/audio/strawberry.wav"_s);
  const QUrl next_url = QUrl::fromLocalFile(next_resource_->fileName());
  ASSERT_NE(url_, next_url);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, next_url, kFirstSeekNanosec, GST_STATE_PAUSED));
  // Playbin gets the next uri in READY, like it had it from when the stream was about to finish, playbin3 sets up a source for a uri set while paused, which deadlocks when the pipeline goes to READY at the same time.
  ASSERT_EQ(GST_STATE_READY, GstEngineTest::AppliedState(*engine_));
  GstEngineTest::SetPlaybinUri(*engine_, next_url);
  const int track_changes = GstEngineTest::TrackChanges(*engine_);

  GstEngineTest::StartNextStream(*engine_);
  ASSERT_EQ(track_changes + 1, GstEngineTest::TrackChanges(*engine_));
  // The seek for the previous track is not applied to the next track, also not after the seek delay.
  SharedPtr<GstEngineTest::SeekObservation> seeks = make_shared<GstEngineTest::SeekObservation>();
  GstEngineTest::ObserveSeeks(*engine_, seeks);
  // Records whether the audio sink plays, no segment is expected.
  SharedPtr<GstEngineTest::SegmentObservation> sink_observation = make_shared<GstEngineTest::SegmentObservation>(-1);
  GstEngineTest::ObserveSegments(*engine_, sink_observation);
  GstEngineTest::PipelineReady(*engine_);

  // The seek was for the previous track, the next track is played from the start, in the state from before the seek.
  EXPECT_FALSE(GstEngineTest::NextUrlNeedsReset(*engine_));
  EXPECT_EQ(-1, GstEngineTest::PendingSeek(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(next_url, GstEngineTest::PipelineStreamUrl(*engine_));

  // The pipeline prerolls the next track, the uri is not reverted to the previous track.
  EXPECT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && !GstEngineTest::PlaybinCurrentUri(*engine_).isEmpty(); }));
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_EQ(next_url, GstEngineTest::PlaybinCurrentUri(*engine_));
  ProcessEventsForSeekDelay();
  // A seek which is taken for the delayed dispatch is counted until it was dispatched, so the seeks are only checked after that.
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::QueuedSeeks(*engine_) == 0; }));
  EXPECT_TRUE(GstEngineTest::ObservedSeeks(seeks).isEmpty());
  // The pipeline stays paused, and the audio sink didn't play in between.
  EXPECT_FALSE(sink_observation->played.load());
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::PipelineState(*engine_));

}

// Regression test: a pause requested while the pipeline went to READY was overridden by restoring the state from before the seek.
TEST_F(GstEngineSeekTest, PauseDuringSeekResetIsNotOverridden) {

  ASSERT_TRUE(Load());
  // Without the warm-up, restoring PLAYING goes to PLAYING right away.
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));

  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::PipelineReady(*engine_);

  EXPECT_FALSE(GstEngineTest::NextUrlNeedsReset(*engine_));
  EXPECT_EQ(-1, GstEngineTest::PendingSeek(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: the start offset of the next track requested while the pipeline went to READY, like for a CUE section, was dropped with the seek for the previous track.
TEST_F(GstEngineSeekTest, StartOffsetDuringSeekResetIsKept) {

  ASSERT_TRUE(Load());
  // Without the warm-up, restoring PLAYING goes to PLAYING right away.
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));

  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec);
  GstEngineTest::PipelineReady(*engine_);

  EXPECT_FALSE(GstEngineTest::NextUrlNeedsReset(*engine_));
  EXPECT_EQ(kSecondSeekNanosec, GstEngineTest::PendingSeek(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: playback was resumed without the audio device warm-up, although going to READY closed the audio device.
TEST_F(GstEngineSeekTest, ResumeAfterSeekResetWaitsForDeviceWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));

  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::PipelineReady(*engine_);

  EXPECT_FALSE(GstEngineTest::NextUrlNeedsReset(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: a seek requested while the pipeline was prerolling for the warm-up was not applied before playback started, so playback started from the wrong position.
TEST_F(GstEngineSeekTest, SeekDuringWarmupPrerollIsApplied) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));
  SharedPtr<GstEngineTest::SegmentObservation> segments = make_shared<GstEngineTest::SegmentObservation>(kThirdSeekNanosec);
  GstEngineTest::ObserveSegments(*engine_, segments);

  // The pipeline is not prerolled yet, so the seek is pending, the state changes are handled when the events are processed below.
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kThirdSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  ASSERT_EQ(kThirdSeekNanosec, GstEngineTest::PendingSeek(*engine_));

  // The pipeline prerolls, the queued seek is applied, and the warm-up starts after it.
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::DeviceWarmupWaiting(*engine_); }));
  // The state is checked before the events are processed again, otherwise the warm-up can elapse, and start playback.
  EXPECT_EQ(-1, GstEngineTest::PendingSeek(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::PipelineState(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  // The segment of the seek reaches the audio sink before playback starts.
  // The segment is recorded also when the track ended right after it, and the pipeline was removed, so only the observation is read after the wait.
  ASSERT_TRUE(WaitFor([&segments]() { return segments->sink_state.load() != GstEngineTest::SegmentSinkState::NotReached; }));
  EXPECT_EQ(GstEngineTest::SegmentSinkState::NotPlaying, segments->sink_state.load());

  // Playback starts when the warm-up elapsed.
  // The track is short, so when it plays, it can play to the end, and the pipeline is removed.
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: when buffering lasted longer than the audio device warm-up, the warm-up started playback while still buffering.
TEST_F(GstEngineSeekTest, DeviceWarmupElapsedWhileBufferingWaitsForBuffering) {

  ASSERT_TRUE(Load());
  // The warm-up is longer than the time between the checks of the wait, so the wait sees it, and buffering starts before it elapsed.
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::Play(*engine_);

  // The pipeline prerolls, and the warm-up starts.
  // The buffering of the preroll finished, otherwise its message ends the buffering below, and the warm-up starts playback.
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::DeviceWarmupWaiting(*engine_) && !GstEngineTest::Buffering(*engine_); }));
  ASSERT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  // Buffering started, and lasts longer than the warm-up.
  GstEngineTest::SetBuffering(*engine_, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return !GstEngineTest::DeviceWarmupWaiting(*engine_); }));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_TRUE(GstEngineTest::PlayPending(*engine_));

  // Playback starts when buffering finished.
  GstEngineTest::BufferingFinished(*engine_);
  EXPECT_FALSE(GstEngineTest::Buffering(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

}

// A state requested after the warm-up elapsed while buffering replaces starting playback when buffering finished.
TEST_F(GstEngineSeekTest, NewerStateReplacesPlaybackAfterBuffering) {

  ASSERT_TRUE(Load());
  // The warm-up is longer than the time between the checks of the wait, so the wait sees it, and buffering starts before it elapsed.
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::Play(*engine_);
  // The buffering of the preroll finished, otherwise its message ends the buffering below, and the warm-up starts playback.
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::DeviceWarmupWaiting(*engine_) && !GstEngineTest::Buffering(*engine_); }));
  GstEngineTest::SetBuffering(*engine_, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return !GstEngineTest::DeviceWarmupWaiting(*engine_); }));
  ASSERT_TRUE(GstEngineTest::PlayPending(*engine_));

  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  EXPECT_FALSE(GstEngineTest::PlayPending(*engine_));

  GstEngineTest::BufferingFinished(*engine_);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: when buffering started while playing before a seek reset, the request to play when buffering finished was kept, and started playback before the audio device warm-up elapsed.
TEST_F(GstEngineSeekTest, BufferingFromBeforeSeekResetDoesNotSkipDeviceWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::StartNextStream(*engine_);

  // Buffering started while playing, so playback is resumed when buffering finished.
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

  GstEngineTest::PipelineReady(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));

  GstEngineTest::BufferingFinished(*engine_);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));

}

// A request to play when buffering finished doesn't start playback while waiting for the audio device warm-up, the warm-up starts it.
TEST_F(GstEngineSeekTest, BufferingFinishedDuringDeviceWarmupDoesNotStartPlayback) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::DeviceWarmupWaiting(*engine_); }));

  GstEngineTest::SetBuffering(*engine_, true);
  GstEngineTest::SetPendingState(*engine_, GST_STATE_PLAYING);
  GstEngineTest::BufferingFinished(*engine_);

  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  // Playback starts when the warm-up elapsed.
  // The track is short, so when it plays, it can play to the end, and the pipeline is removed.
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: when buffering paused playback before a seek, the pause for buffering was taken as a pause, so the next track stayed paused after the seek reset.
TEST_F(GstEngineSeekTest, PausedForBufferingResumesAfterSeekReset) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);

  // Buffering started while playing, which pauses playback until buffering finished.
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PAUSED);

  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  ASSERT_TRUE(GstEngineTest::NextUrlNeedsReset(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::SeekResetPreviousState(*engine_));

  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::PipelineReady(*engine_);

  // Paused until buffering finished, then playing.
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  GstEngineTest::BufferingFinished(*engine_);
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

}

// A track which was paused, not for buffering, stays paused after the seek reset, also when buffering.
TEST_F(GstEngineSeekTest, PausedWhileBufferingIsRestoredAsPaused) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::SetBuffering(*engine_, true);
  ASSERT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));

  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  ASSERT_TRUE(GstEngineTest::NextUrlNeedsReset(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::SeekResetPreviousState(*engine_));

  // The READY handler reverts the uri, the pipeline prerolls again, and buffering finishes.
  GstEngineTest::PipelineReady(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_FALSE(GstEngineTest::NextUrlNeedsReset(*engine_));
  GstEngineTest::PipelinePaused(*engine_);
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_FALSE(GstEngineTest::Buffering(*engine_));

  // The seek is applied after the seek delay, and the track stays paused, the track is short, so the pipeline is removed if it plays.
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::LastKnownPosition(*engine_) == kFirstSeekNanosec; }));
  ProcessEventsFor(200);
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_NE(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  EXPECT_FALSE(GstEngineTest::PlayPending(*engine_));
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// Regression test: pausing while the pipeline went to READY for a seek reset did nothing, since playback was not pending, and the seek reset resumed playback.
TEST_F(GstEngineSeekTest, PauseDuringSeekResetIsHeld) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::SeekResetPreviousState(*engine_));

  // The pipeline is in PAUSED on the way to READY.
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PAUSED);
  engine_->Pause();
  EXPECT_EQ(EngineBase::State::Paused, engine_->state());

  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::PipelineReady(*engine_);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(EngineBase::State::Paused, engine_->state());

  // Playback is held when the pipeline is prerolled, and unpausing starts it.
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(EngineBase::State::Paused, engine_->state());
  engine_->Unpause();
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

}

// Regression test: unpausing after the seek reset, before the pipeline was prerolled, started the warm-up in READY, and when prerolling took longer than the warm-up, playback was not started.
TEST_F(GstEngineSeekTest, UnpauseBeforePrerollAfterSeekResetWarmsUpAfterPreroll) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PAUSED);
  engine_->Pause();
  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::PipelineReady(*engine_);

  engine_->Unpause();
  EXPECT_EQ(EngineBase::State::Playing, engine_->state());
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));

  // The warm-up starts when the pipeline is prerolled.
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// Regression test: the request to play after the audio device warm-up during the reset of the next uri was taken when going down to PAUSED on the way to READY, so the warm-up could elapse before the pipeline prerolled again, and playback was not started.
TEST_F(GstEngineSeekTest, DeviceWarmupIsNotStartedOnTheWayToReady) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PAUSED));
  GstEngineTest::RequestState(*engine_, GST_STATE_PLAYING);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));

  // Going down to PAUSED on the way to READY.
  GstEngineTest::PipelinePausedOnTheWayToReady(*engine_);
  EXPECT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));

  // The next uri is reverted, and the pipeline prerolls again, the seek is applied, and then starts the warm-up.
  GstEngineTest::PipelineReady(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_FALSE(GstEngineTest::DeviceWarmupPending(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

}

// Regression test: a seek for the next track after the next stream started, but before the pipeline went to READY for the reset, was applied right away, and lost when the pipeline went to READY.
TEST_F(GstEngineSeekTest, SeekAfterNextStreamStartedIsAppliedAfterReset) {

  // The seek for the next track is within the track, so the segment of the seek starts there.
  constexpr qint64 kNextTrackSeekNanosec = kFirstSeekNanosec / 2;
  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kThirdSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kThirdSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::StartNextStream(*engine_);
  SharedPtr<GstEngineTest::SegmentObservation> segments = make_shared<GstEngineTest::SegmentObservation>(kNextTrackSeekNanosec);
  GstEngineTest::ObserveSegments(*engine_, segments);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kNextTrackSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  EXPECT_EQ(kNextTrackSeekNanosec, GstEngineTest::PendingSeek(*engine_));
  EXPECT_EQ(kThirdSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));

  // The pipeline prerolls after READY, also without the warm-up, and the seek is applied before playback starts.
  GstEngineTest::PipelineReady(*engine_);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(kNextTrackSeekNanosec, GstEngineTest::PendingSeek(*engine_));
  // The queued request to preroll is applied, then the pipeline is prerolled, the seek is only accepted by the pipeline after that.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  ASSERT_EQ(GST_STATE_PAUSED, GstEngineTest::AppliedState(*engine_));
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  // Only the queued calls are processed, not the messages of the pipeline, the seek is applied, then the request to play after it.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kNextTrackSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

  // The seek reached the audio sink before playback started, also when the seek is cached after it failed.
  EXPECT_TRUE(WaitFor([&segments]() { return segments->sink_state.load() != GstEngineTest::SegmentSinkState::NotReached; }));
  EXPECT_EQ(GstEngineTest::SegmentSinkState::NotPlaying, segments->sink_state.load());
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: when the pipeline prerolled for Play() with the warm-up while buffering, with a pending seek, the warm-up started, and could elapse before buffering finished and the seek was applied, so playback started from the old position.
TEST_F(GstEngineSeekTest, PrerolledWhileBufferingKeepsPlaybackForSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));
  GstEngineTest::SetPendingSeek(*engine_, kFirstSeekNanosec);
  GstEngineTest::SetBuffering(*engine_, true);

  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));

  // The seek is taken when buffering finished.
  GstEngineTest::BufferingFinished(*engine_);
  EXPECT_EQ(-1, GstEngineTest::PendingSeek(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

}

// Regression test: unpausing while the seek after the next uri was reset waited for the seek delay started playback before the seek.
TEST_F(GstEngineSeekTest, UnpauseDuringDelayedResetSeekPlaysAfterSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::QueueTakenSeekDelayed(*engine_, GstEngineTest::TakePendingSeek(*engine_, kFirstSeekNanosec));
  GstEngineTest::RequestState(*engine_, GST_STATE_PLAYING);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

  // The seek is applied after the seek delay, and starts the warm-up, the track is short, so when it plays, it can play to the end, and the pipeline is removed.
  ASSERT_TRUE(WaitFor([this]() { return !GstEngineTest::HasPipeline(*engine_) || GstEngineTest::LastKnownPosition(*engine_) == kFirstSeekNanosec; }));
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// Regression test: a pause while the next uri was reverted for the seek was replaced by the state from before the seek, so playback was resumed after the seek.
TEST_F(GstEngineSeekTest, PauseDuringNextUriRevertStaysPausedAfterSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::PipelineReady(*engine_);
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));

}

// Without a newer request, the state from before the seek is restored after the next uri was reverted.
TEST_F(GstEngineSeekTest, PlayingBeforeNextUriRevertResumesAfterSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::PipelineReady(*engine_);
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

}

// Regression test: a pipeline created while another pipeline was only loaded skipped the warm-up, but the loaded pipeline did not open the audio device.
TEST_F(GstEngineSeekTest, PipelineAfterLoadedPipelineUsesDeviceWarmup) {

  ASSERT_TRUE(Load());
  ASSERT_TRUE(Load());
  EXPECT_EQ(500, GstEngineTest::DeviceWarmupDuration(*engine_));

}

// Regression test: a pipeline created while another pipeline was only prerolled, like when paused, skipped the warm-up, but the audio device has been idle, and the output can be suspended.
TEST_F(GstEngineSeekTest, PipelineAfterPrerolledPipelineUsesDeviceWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && !GstEngineTest::Buffering(*engine_); }));
  ASSERT_TRUE(Load());
  EXPECT_EQ(500, GstEngineTest::DeviceWarmupDuration(*engine_));

}

// A pipeline created while another pipeline is playing skips the warm-up, the audio device is already active.
TEST_F(GstEngineSeekTest, PipelineAfterPlayingPipelineSkipsDeviceWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelinePlaying(*engine_);
  ASSERT_TRUE(Load());
  EXPECT_EQ(0, GstEngineTest::DeviceWarmupDuration(*engine_));

}

// Regression test: unpausing a track which was paused before it started playing, while the pipeline was reset for a seek, started the warm-up right away, the reset replaced it, and playback never started.
TEST_F(GstEngineSeekTest, UnpauseHeldPlaybackDuringSeekResetPlays) {

  for (const int device_warmup_ms : {0, 200}) {
    SCOPED_TRACE(device_warmup_ms);
    ASSERT_TRUE(Load());
    GstEngineTest::BlockAboutToFinish(*engine_);
    GstEngineTest::SetDeviceWarmup(*engine_, device_warmup_ms);
    ASSERT_TRUE(engine_->Play(false, 0));
    engine_->Pause();
    ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::PlayHeld(*engine_); }));

    GstEngineTest::SetNextUrl(*engine_, url_);
    ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
    engine_->Unpause();
    EXPECT_EQ(EngineBase::State::Playing, engine_->state());
    EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));
  }

}

// Regression test: unpausing while the next uri was reset requested PLAYING, and skipped the warm-up, but the reset closed the audio device, so the start of the track was cut off.
TEST_F(GstEngineSeekTest, UnpauseDuringSeekResetWaitsForDeviceWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PAUSED));
  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::RequestState(*engine_, GST_STATE_PLAYING);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));
  EXPECT_TRUE(GstEngineTest::PlayPending(*engine_));

  // The newer request replaces restoring the state from before the seek, the warm-up starts when the pipeline is prerolled.
  GstEngineTest::PipelineReady(*engine_);
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_FALSE(GstEngineTest::DeviceWarmupPending(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// Regression test: Play() during a seek reset on a pipeline created while another pipeline was active skipped the warm-up, but the reset closed the audio device, so the start of the track was cut off.
TEST_F(GstEngineSeekTest, PlayDuringSeekResetUsesSkippedDeviceWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmupSkipped(*engine_, 500);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PAUSED));
  // The reset closes the audio device, so the warm-up for opening it again is used.
  EXPECT_EQ(500, GstEngineTest::DeviceWarmupDuration(*engine_));
  GstEngineTest::Play(*engine_);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));

  // The pipeline prerolls again, and the seek starts the warm-up before playing.
  GstEngineTest::PipelineReady(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  GstEngineTest::PipelinePaused(*engine_);
  // The seek is applied after the seek delay, the warm-up is longer than the time between the checks.
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::LastKnownPosition(*engine_) == kFirstSeekNanosec && GstEngineTest::DeviceWarmupWaiting(*engine_); }));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// A request to play while the next uri is reset without the warm-up is applied.
// Regression test: the request to play was replaced by prerolling paused after the next uri was reverted, so the pipeline stayed paused after the seek.
TEST_F(GstEngineSeekTest, UnpauseDuringSeekResetWithoutDeviceWarmupPlays) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  SharedPtr<GstEngineTest::SegmentObservation> segments = make_shared<GstEngineTest::SegmentObservation>(kFirstSeekNanosec);
  GstEngineTest::ObserveSegments(*engine_, segments);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PAUSED));
  GstEngineTest::ClearNextUrl(*engine_);
  // The pipeline doesn't go to PLAYING before the uri is reverted and the seek is applied.
  GstEngineTest::RequestState(*engine_, GST_STATE_PLAYING);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));

  // The next uri is reverted, and the pipeline prerolls paused, the request to play is kept for the seek.
  GstEngineTest::PipelineReady(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));
  // The pipeline is prerolled before the state message is handled, the seek is only accepted by the pipeline after that.
  ASSERT_EQ(GST_STATE_PAUSED, GstEngineTest::AppliedState(*engine_));
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

  // The seek is applied after the seek delay, and starts playback, the segment of the seek is recorded also when the track ended right after it.
  EXPECT_TRUE(WaitFor([&segments]() { return segments->sink_state.load() != GstEngineTest::SegmentSinkState::NotReached; }));
  EXPECT_EQ(GstEngineTest::SegmentSinkState::NotPlaying, segments->sink_state.load());
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: when the pipeline prerolled for Play() with the warm-up, a seek which was taken by the pad callback, but not applied yet, was not waited for, so the warm-up started, and playback could start from the old position.
TEST_F(GstEngineSeekTest, DeviceWarmupWaitsForTakenSeekWhenPrerolled) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));

  // The pad callback took the seek, and the pipeline prerolled before it is queued.
  const GstEngineTest::TakenSeek taken_seek = GstEngineTest::TakePendingSeek(*engine_, kFirstSeekNanosec);
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

  // The seek starts the warm-up.
  GstEngineTest::QueueTakenSeek(*engine_, taken_seek);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// Regression test: when buffering finished before the pause for buffering was applied, and left the request to play to a pending seek, the pause replaced the request, so the seek did not start playback.
TEST_F(GstEngineSeekTest, PauseForBufferingKeepsPlaybackAfterSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kThirdSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kThirdSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // Buffering starts while playing, and the pause for it is queued, buffering finishes with a pending seek before the pause is applied.
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::SetTargetState(*engine_, GST_STATE_PLAYING);
  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  GstEngineTest::SetPendingSeek(*engine_, kFirstSeekNanosec);
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  // Only the queued calls are processed, not the messages of the pipeline, the pause is applied, then the seek starts the warm-up.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// An explicit pause still replaces the request to play after a seek.
TEST_F(GstEngineSeekTest, PauseReplacesPlaybackAfterSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::SetPendingSeek(*engine_, kFirstSeekNanosec);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  EXPECT_FALSE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));

}

// Regression test: the warm-up was skipped after a seek reset on a pipeline created while another pipeline was active, the reset closed the audio device, so the start of the track was cut off.
TEST_F(GstEngineSeekTest, SkippedDeviceWarmupIsUsedAfterSeekReset) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmupSkipped(*engine_, 500);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::PipelineReady(*engine_);
  EXPECT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: when buffering started before the request to play after a seek reset was applied, playback was started while buffering.
TEST_F(GstEngineSeekTest, BufferingBeforeQueuedPlayingAfterSeekResetDefersPlayback) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::PipelineReady(*engine_);
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

  // The target state is set when a request is queued, so the state changes are blocked, and each request which is applied is counted.
  SharedPtr<QSemaphore> state_changes_blocked = make_shared<QSemaphore>();
  const auto release_state_changes = qScopeGuard([state_changes_blocked]() { state_changes_blocked->release(); });
  GstEngineTest::BlockStateChanges(*engine_, state_changes_blocked);
  const qsizetype state_changes = GstEngineTest::StateChangesInProgress(*engine_);

  GstEngineTest::BufferingMessage(*engine_, 50);
  // Only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  // Only the pause for buffering is applied, not the request to play which was queued before it.
  EXPECT_EQ(state_changes + 1, GstEngineTest::StateChangesInProgress(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  // The target state is also set by a request which is skipped, so the state the pipeline reached tells which request was applied.
  state_changes_blocked->release();
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::AppliedState(*engine_));

  // Playback is requested when buffering finished, and started when the pipeline prerolled.
  GstEngineTest::BlockStateChanges(*engine_, state_changes_blocked);
  const qsizetype state_changes_after_pause = GstEngineTest::StateChangesInProgress(*engine_);
  GstEngineTest::BufferingFinished(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(state_changes_after_pause + 1, GstEngineTest::StateChangesInProgress(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));
  state_changes_blocked->release();
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: when buffering finished after the next uri was reset, but before the pipeline was paused again, Play() from an offset was replaced by going to PAUSED for the reset.
TEST_F(GstEngineSeekTest, BufferingFinishedAfterNextUriResetKeepsPlayFromOffset) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PAUSED));
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec);
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

  // The next uri is reset, and the pipeline goes to PAUSED, buffering finishes before that.
  GstEngineTest::PipelineReady(*engine_);
  GstEngineTest::SetBuffering(*engine_, true);
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_FALSE(GstEngineTest::Buffering(*engine_));
  EXPECT_FALSE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  // Only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  EXPECT_EQ(kSecondSeekNanosec, GstEngineTest::PendingSeek(*engine_));

}

// Regression test: when a pad was added before READY was handled for the seek reset, the seek was taken, so the reset found no seek, and the pipeline stayed in READY.
TEST_F(GstEngineSeekTest, SeekWaitingForNextUriResetIsNotTakenWhenPadAdded) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::QueuePendingSeek(*engine_);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));

  // The next uri is reset, the seek is still not taken until the pipeline is paused again.
  GstEngineTest::PipelineReady(*engine_);
  GstEngineTest::QueuePendingSeek(*engine_);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));

}

// Without a reset of the next uri, the pending seek is taken when a pad is added.
TEST_F(GstEngineSeekTest, PendingSeekIsTakenWhenPadAdded) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetPendingSeek(*engine_, kFirstSeekNanosec);
  ASSERT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));
  GstEngineTest::QueuePendingSeek(*engine_);
  EXPECT_EQ(-1, GstEngineTest::PendingSeek(*engine_));

}

// Regression test: a seek while waiting for the audio device warm-up when the next uri was set saved PAUSED, the reset cancelled the warm-up, so playback was not resumed.
TEST_F(GstEngineSeekTest, DeviceWarmupWaitingBeforeSeekResetIsResumed) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::SetDeviceWarmupWaiting(*engine_);
  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::SeekResetPreviousState(*engine_));

}

// Regression test: a seek when the audio device warm-up elapsed while buffering and the next uri was set saved PAUSED, the reset cancelled starting playback, so playback was not resumed.
TEST_F(GstEngineSeekTest, DeviceWarmupElapsedWhileBufferingBeforeSeekResetIsResumed) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::SetDeviceWarmupElapsedWhileBuffering(*engine_);
  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::SeekResetPreviousState(*engine_));

}

// Regression test: a seek when the request to play after buffering was queued, but not applied yet, and the next uri was set saved PAUSED, the reset replaced the request, so the next track stayed paused.
TEST_F(GstEngineSeekTest, QueuedPlayingBeforeSeekResetIsResumed) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::SetBuffering(*engine_, true);
  GstEngineTest::SetPendingState(*engine_, GST_STATE_PLAYING);
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));
  ASSERT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));
  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::SeekResetPreviousState(*engine_));

}

// Regression test: a seek when playback was requested, and the state was still READY, like before the state message after prerolling was handled, kept READY, so the reset did not resume playback.
TEST_F(GstEngineSeekTest, ReadyWithPlayingRequestedBeforeSeekResetIsResumed) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_READY);
  GstEngineTest::RequestState(*engine_, GST_STATE_PLAYING);
  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::SeekResetPreviousState(*engine_));

}

// Regression test: a seek reset while the pipeline was still READY, and prerolling paused, restored READY, so the pipeline stayed in READY after the next stream started, and the pause was lost.
TEST_F(GstEngineSeekTest, ReadyWithPauseRequestedBeforeSeekResetIsPaused) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_READY);
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::SeekResetPreviousState(*engine_));

  // The next stream started before the reset reached READY, the pipeline prerolls paused, and is still paused.
  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::PipelineReady(*engine_);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(EngineBase::State::Paused, engine_->state());

}

// Without a request to play, READY is kept after the seek reset.
TEST_F(GstEngineSeekTest, ReadyBeforeSeekResetStaysReady) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_READY);
  GstEngineTest::RequestState(*engine_, GST_STATE_READY);
  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  EXPECT_EQ(GST_STATE_READY, GstEngineTest::SeekResetPreviousState(*engine_));

  // The next stream started before the reset reached READY, the reset is finished, the seek for the previous track is dropped, and the pipeline stays in READY.
  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::PipelineReady(*engine_);
  EXPECT_FALSE(GstEngineTest::NextUrlNeedsReset(*engine_));
  EXPECT_EQ(-1, GstEngineTest::PendingSeek(*engine_));
  EXPECT_EQ(GST_STATE_READY, GstEngineTest::TargetState(*engine_));

}

// When buffering finished after the next uri was reverted, a pause before the pipeline prerolled holds playback, the request to resume from the buffering doesn't start it after the seek.
TEST_F(GstEngineSeekTest, PauseAfterBufferingFinishedDuringNextUriRevertHoldsPlayback) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

  GstEngineTest::PipelineReady(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_FALSE(GstEngineTest::Buffering(*engine_));
  engine_->Pause();

  GstEngineTest::PipelinePaused(*engine_);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::LastKnownPosition(*engine_) == kFirstSeekNanosec; }));
  // The seek doesn't start playback, also not after the warm-up of reopening the audio device.
  EXPECT_FALSE(GstEngineTest::PlayPending(*engine_));
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  ProcessEventsFor(200);
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_NE(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

}

// Regression test: a state requested while the pipeline went to READY for the reset of the next uri, like a request to play, which prerolls paused, or a pause, was applied before READY was handled, so the pipeline prerolled the next uri, and the uri was reverted while the state change was in progress.
TEST_F(GstEngineSeekTest, RequestBeforeNextUriRevertIsAppliedAfterReady) {

  ASSERT_TRUE(Load());
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // The next track is another file, and playbin has its uri, so the test can tell whether the uri is reverted.
  next_resource_ = std::make_unique<TemporaryResource>(u":/audio/strawberry.wav"_s);
  const QUrl next_url = QUrl::fromLocalFile(next_resource_->fileName());
  ASSERT_NE(url_, next_url);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, next_url, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::ClearNextUrl(*engine_);
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  // A queued state request reaches the worker, the bus messages are not handled, so the READY handler is held back.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  ASSERT_EQ(GST_STATE_READY, GstEngineTest::AppliedState(*engine_));
  // Playbin gets the next uri in READY, like it had it from when the stream was about to finish, playbin3 sets up a source for a uri set while paused, which deadlocks when the pipeline goes to READY at the same time.
  GstEngineTest::SetPlaybinUri(*engine_, next_url);
  const SharedPtr<GstEngineTest::SourceObservation> sources = make_shared<GstEngineTest::SourceObservation>();
  GstEngineTest::ObserveSources(*engine_, sources);

  // The READY message reverts the uri, and the pipeline prerolls, applies the seek, and stays paused, the track is short, so the pipeline is removed if it plays.
  EXPECT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kFirstSeekNanosec; }));
  ProcessEventsFor(200);
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::PipelineState(*engine_));
  // The pipeline prerolled the reverted uri.
  // The current uri of playbin is not checked, playbin, which is used before GStreamer 1.24.11, still has the next uri in its other source group, and switches to it when the short track is read to the end.
  // Playbin also prerolls the source group from before the reset without the revert, so only playbin3 tells whether the uri is reverted.
  const QList<QUrl> source_urls = GstEngineTest::ObservedSources(sources);
  ASSERT_FALSE(source_urls.isEmpty());
  EXPECT_EQ(url_, source_urls.first());

}

// Regression test: a pause after unpausing while the next uri was reset kept the request to play after the warm-up, so playback started after the pipeline prerolled again.
TEST_F(GstEngineSeekTest, PauseAfterUnpauseDuringSeekResetStaysPaused) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PAUSED));
  GstEngineTest::RequestState(*engine_, GST_STATE_PLAYING);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  EXPECT_FALSE(GstEngineTest::DeviceWarmupPending(*engine_));

  GstEngineTest::PipelineReady(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: when buffering started and finished while the next uri was reset, a pause before READY was handled was replaced by the request to resume from the buffering, so the seek started playback.
TEST_F(GstEngineSeekTest, PauseAfterBufferingFinishedBeforeNextUriRevertStaysPaused) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_FALSE(GstEngineTest::Buffering(*engine_));
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  // The pipeline is still playing, so this pauses it.
  engine_->Pause();
  ASSERT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  GstEngineTest::PipelineReady(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));
  EXPECT_TRUE(WaitForPipeline([this]() { return GstEngineTest::LastKnownPosition(*engine_) == kFirstSeekNanosec; }));
  ProcessEventsFor(200);
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_NE(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

}

// A request to play after buffering started and finished while the next uri was reset is kept, it is not the request to resume from the buffering, which a newer request replaces.
TEST_F(GstEngineSeekTest, PlayAfterBufferingFinishedBeforeNextUriRevertPlaysAfterSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::BufferingMessage(*engine_, 50);
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_FALSE(GstEngineTest::Buffering(*engine_));
  // The request to resume is still from buffering while the next uri is reset, the request to play replaces it, so it is not restored as the state from before the seek.
  ASSERT_TRUE(GstEngineTest::PendingStateFromBuffering(*engine_));
  GstEngineTest::RequestState(*engine_, GST_STATE_PLAYING);
  EXPECT_FALSE(GstEngineTest::PendingStateFromBuffering(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));

  GstEngineTest::PipelineReady(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

}

// Regression test: a pause for buffering cancelled the warm-up which a seek started, so playback was not started when buffering finished.
TEST_F(GstEngineSeekTest, BufferingPauseKeepsDeviceWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::SetDeviceWarmup(*engine_, 100);
  GstEngineTest::StartPlaybackAfterWarmup(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  GstEngineTest::BufferingPause(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

  // The warm-up still starts playback, when it elapses while buffering, playback is started when buffering finished.
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: a pause during the seek reset while the pipeline was still playing kept playing as the state to restore, so playback still counted as pending, and the pipeline was reported as playing.
TEST_F(GstEngineSeekTest, PauseDuringSeekResetIsNotPlayPending) {

  ASSERT_TRUE(Load());
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::SetPipelinePlaying(*engine_);
  engine_->Pause();
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::SeekResetPreviousState(*engine_));
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PAUSED);
  EXPECT_FALSE(GstEngineTest::PlayPending(*engine_));

}

// Regression test: when the pad callback took the seek before the message for prerolling was handled, the request to play was applied by that message, so playback started before the seek.
TEST_F(GstEngineSeekTest, PrerolledWithTakenSeekPlaysAfterSeek) {

  ASSERT_TRUE(Load());
  const GstEngineTest::TakenSeek taken_seek = GstEngineTest::TakePendingSeek(*engine_, kFirstSeekNanosec);
  GstEngineTest::SetPendingState(*engine_, GST_STATE_PLAYING);

  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_NE(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  // The seek starts playback after the warm-up.
  GstEngineTest::QueueTakenSeek(*engine_, taken_seek);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// Regression test: when buffering started during the seek reset, and finished after the next uri was reverted, a pause before READY was handled was replaced by the request to resume from the buffering, so the seek started playback.
TEST_F(GstEngineSeekTest, PauseBeforeBufferingFinishedAfterNextUriRevertStaysPaused) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);

  GstEngineTest::PipelineReady(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_FALSE(GstEngineTest::Buffering(*engine_));
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));
  EXPECT_TRUE(WaitForPipeline([this]() { return GstEngineTest::LastKnownPosition(*engine_) == kFirstSeekNanosec; }));
  ProcessEventsFor(200);
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_NE(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

}

// When buffering finished after the next uri was reverted, the state from before the seek is restored, and the request is not from buffering any more when the reset finished, otherwise a later request replaces it as a request from buffering.
TEST_F(GstEngineSeekTest, BufferingFinishedAfterNextUriRevertResumesAfterSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::BufferingMessage(*engine_, 50);

  GstEngineTest::PipelineReady(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_TRUE(GstEngineTest::PendingStateFromBuffering(*engine_));
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  EXPECT_FALSE(GstEngineTest::PendingStateFromBuffering(*engine_));

}

// Regression test: when the section changed before the seek after the next uri was reverted was applied, the seek was skipped, and the restored request to play was not applied, so the pipeline stayed paused.
TEST_F(GstEngineSeekTest, SkippedSeekAfterNextUriRevertResumesPlayback) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // The state messages are not faked, the message for prerolling again after the revert is the only one which can start playback.
  // A segment of the seek would be recorded also when the pipeline was removed after that.
  SharedPtr<GstEngineTest::SegmentObservation> segments = make_shared<GstEngineTest::SegmentObservation>(kFirstSeekNanosec);
  GstEngineTest::ObserveSegments(*engine_, segments);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::ClearNextUrl(*engine_);
  // The section changes before the seek is applied, the seek is queued with a delay after the revert, so the section is changed before that, and the test doesn't depend on seeing the queued seek before it is applied.
  // The revert takes the seek without checking the section, the seek checks it when it is applied.
  GstEngineTest::ChangeTrack(*engine_);

  // The seek is taken after the revert, it is not pending any more after that, also when it was applied.
  // The track is short, so it can end, and the pipeline can be removed before the wait sees that, the check of the playback tells whether it ended or failed.
  ASSERT_TRUE(WaitFor([this]() { return !GstEngineTest::HasPipeline(*engine_) || GstEngineTest::PendingSeek(*engine_) == -1; }));

  // The seek is skipped, and playback is started, the track is short, so it can play to the end, and the pipeline is removed.
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));
  EXPECT_EQ(GstEngineTest::SegmentSinkState::NotReached, segments->sink_state.load());

}

// Regression test: a request to play while the seek to the offset of Play() on a prerolled pipeline was queued started playback before the seek.
TEST_F(GstEngineSeekTest, PlayWhileSeekIsQueuedPlaysAfterSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec, true);
  GstEngineTest::RequestState(*engine_, GST_STATE_PLAYING);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

  // The seek is applied, and starts playback.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

}

// Regression test: when the next stream started before the seek reset, a seek for the next track which was taken, but not applied yet, like by the pad callback right after the flag for the reset was cleared, was not waited for without the warm-up, so playback started before the seek.
TEST_F(GstEngineSeekTest, TakenSeekAfterNextStreamStartedBeforeSeekResetPlaysAfterSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::StartNextStream(*engine_);
  // The seek is taken in the READY handler, after the flag for the reset was cleared, and before the reasons to preroll paused are checked, which the test can't interleave, so it is taken before the handler, the state is the same.
  const GstEngineTest::TakenSeek taken_seek = GstEngineTest::TakePendingSeek(*engine_, kThirdSeekNanosec);
  ASSERT_EQ(kThirdSeekNanosec, taken_seek.nanosec);
  ASSERT_EQ(-1, GstEngineTest::PendingSeek(*engine_));

  // The pipeline prerolls paused, and doesn't play before the taken seek is applied.
  GstEngineTest::PipelineReady(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::DeviceWarmupAfterSeek(*engine_); }));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

  // The taken seek is applied, and then starts playback, the segment of the seek is recorded also when the track ended right after it.
  SharedPtr<GstEngineTest::SegmentObservation> segments = make_shared<GstEngineTest::SegmentObservation>(kThirdSeekNanosec);
  GstEngineTest::ObserveSegments(*engine_, segments);
  GstEngineTest::QueueTakenSeek(*engine_, taken_seek);
  EXPECT_TRUE(WaitFor([&segments]() { return segments->sink_state.load() != GstEngineTest::SegmentSinkState::NotReached; }));
  EXPECT_EQ(GstEngineTest::SegmentSinkState::NotPlaying, segments->sink_state.load());
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: when a pause was requested right before a seek reset, the state was still PLAYING, so buffering requested to resume playback, and that request resumed playback over the pause after the next stream started.
TEST_F(GstEngineSeekTest, BufferingAfterPauseBeforeSeekResetStaysPaused) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PAUSED));

  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));
  EXPECT_NE(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  GstEngineTest::BufferingFinished(*engine_);

  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::PipelineReady(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  GstEngineTest::PipelinePaused(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));

}

// Regression test: a pause after Play() from an offset while the next uri was reset did not replace the request to play of Play(), so the seek to the offset started playback over the pause after the next stream started.
TEST_F(GstEngineSeekTest, PauseAfterPlayFromOffsetDuringSeekResetStaysPaused) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::PlayFromOffset(*engine_, kThirdSeekNanosec);
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  // The state is still PLAYING until the pipeline went to READY, so the pipeline is paused.
  GstEngineTest::SetPipelinePlaying(*engine_);
  engine_->Pause();
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));

  // The offset is still applied, and the pipeline stays paused, the segment of the offset reaches the audio sink while it is paused.
  SharedPtr<GstEngineTest::SegmentObservation> segments = make_shared<GstEngineTest::SegmentObservation>(kThirdSeekNanosec);
  GstEngineTest::ObserveSegments(*engine_, segments);
  GstEngineTest::PipelineReady(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kThirdSeekNanosec, GstEngineTest::PendingSeek(*engine_));
  EXPECT_TRUE(WaitForPipeline([this, &segments]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && segments->sink_state.load() != GstEngineTest::SegmentSinkState::NotReached; }));
  EXPECT_EQ(GstEngineTest::SegmentSinkState::NotPlaying, segments->sink_state.load());
  ProcessEventsFor(200);
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: a pause before the pipeline left PLAYING for a seek reset was reported as idle after READY, until the pipeline prerolled again, so resuming in between was ignored.
TEST_F(GstEngineSeekTest, UnpauseAfterPauseDuringSeekResetBeforePrerollPlays) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  // The state is still PLAYING until the pipeline went to READY, so the pipeline is paused.
  GstEngineTest::SetPipelinePlaying(*engine_);
  engine_->Pause();
  EXPECT_EQ(EngineBase::State::Paused, engine_->state());

  // The next stream started, and the pipeline went to READY, it is still paused.
  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::PipelineReady(*engine_);
  EXPECT_EQ(EngineBase::State::Paused, engine_->state());

  // Resuming before the pipeline prerolled again starts playback after the preroll.
  engine_->Unpause();
  EXPECT_EQ(EngineBase::State::Playing, engine_->state());
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: a request to play paused while the next uri was reset finished right away, before an older request to play whose state change was still running, so the older request reported playing after the pause.
TEST_F(GstEngineSeekTest, OlderPlayIsNotReportedAfterDeferredPlayPaused) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  // The pipeline is prerolled, like when the next uri is set while playing, otherwise the older request to play goes through READY, and the READY handler of the reset handles that.
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));
  QList<EngineBase::State> states;
  bool older_play_finished = false;
  GstStateChangeReturn older_play_result = GST_STATE_CHANGE_FAILURE;
  // Disconnects the callbacks before the variables they use are destroyed, also when the test fails early, and the fixture still processes events after that.
  QObject callbacks_context;
  QObject::connect(&*engine_, &EngineBase::StateChanged, &callbacks_context, [&states](const EngineBase::State state) { states << state; });
  // The state change of the older request to play is still running.
  SharedPtr<QSemaphore> state_changes_blocked = make_shared<QSemaphore>();
  const auto release_state_changes = qScopeGuard([state_changes_blocked]() { state_changes_blocked->release(); });
  GstEngineTest::BlockStateChanges(*engine_, state_changes_blocked);
  ASSERT_TRUE(engine_->Play(false, 0));
  // The completion of the older request is delivered by its watcher, the engine handles it first, it was connected first.
  // The watcher is the one of the request to play, QFutureWatcher has the meta-object of QFutureWatcherBase, so it is found by that.
  const QList<QFutureWatcherBase*> watchers = engine_->findChildren<QFutureWatcherBase*>(Qt::FindDirectChildrenOnly);
  ASSERT_EQ(1, watchers.count());
  QFutureWatcher<GstStateChangeReturn> *older_play_watcher = static_cast<QFutureWatcher<GstStateChangeReturn>*>(watchers.first());
  QObject::connect(older_play_watcher, &QFutureWatcherBase::finished, &callbacks_context, [&older_play_finished, &older_play_result, older_play_watcher]() {
    older_play_result = older_play_watcher->result();
    older_play_finished = true;
  });
  // The state changes are blocked, so the seek doesn't wait for them, the pipeline prerolled, and the request to play doesn't set up a source.
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING, false));
  GstEngineTest::ClearNextUrl(*engine_);

  // The newer request is deferred until READY, and finishes first.
  ASSERT_TRUE(engine_->Play(true, 0));
  EXPECT_TRUE(WaitFor([&states]() { return !states.isEmpty(); }));
  ASSERT_EQ(QList<EngineBase::State>{EngineBase::State::Paused}, states);

  // The older request finishes, it is not reported.
  state_changes_blocked->release();
  ASSERT_TRUE(WaitFor([&older_play_finished]() { return older_play_finished; }));
  // The state change succeeded, so the older request would report playing if it was not replaced.
  EXPECT_NE(GST_STATE_CHANGE_FAILURE, older_play_result);
  EXPECT_FALSE(states.contains(EngineBase::State::Playing));

}

// Regression test: a preroll which was queued before the pipeline went to READY for a seek reset ended the reset, so after the reset went to READY, the pause was reported as idle, and unpausing was ignored.
TEST_F(GstEngineSeekTest, PrerollQueuedBeforeSeekResetKeepsPause) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_READY);
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));

  // The preroll from before the reset, then the next stream started, and the pipeline went to READY.
  GstEngineTest::PipelinePaused(*engine_);
  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::PipelineReady(*engine_);
  EXPECT_EQ(EngineBase::State::Paused, engine_->state());

  engine_->Unpause();
  EXPECT_EQ(EngineBase::State::Playing, engine_->state());

}

// Regression test: when buffering finished after the next stream started, the request to play of Play() from an offset during the reset was handed to the seek, then the restored pause, which was queued before, replaced it, so the pipeline stayed paused after the seek.
TEST_F(GstEngineSeekTest, BufferingFinishedAfterNextStreamStartedKeepsPlayFromOffset) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::PlayFromOffset(*engine_, kThirdSeekNanosec);
  SharedPtr<GstEngineTest::SegmentObservation> segments = make_shared<GstEngineTest::SegmentObservation>(kThirdSeekNanosec);
  GstEngineTest::ObserveSegments(*engine_, segments);
  GstEngineTest::PipelineReady(*engine_);

  // The source of the next track buffers, and finishes before the queued state request is applied.
  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  // Playback starts at the offset, the segment of the offset is recorded also when the track ended right after it.
  EXPECT_TRUE(WaitFor([&segments]() { return segments->sink_state.load() != GstEngineTest::SegmentSinkState::NotReached; }));
  EXPECT_EQ(GstEngineTest::SegmentSinkState::NotPlaying, segments->sink_state.load());
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: an unpause right after a request to play paused, which was deferred while the next uri was reset, was reported first, then the completion of the request to play reported paused, although playback resumes.
TEST_F(GstEngineSeekTest, UnpauseAfterDeferredPlayPausedIsReported) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  QList<EngineBase::State> states;
  bool valid_song_requested = false;
  // Disconnects the callbacks before the variables they use are destroyed, also when the test fails early, and the fixture still processes events after that.
  QObject callbacks_context;
  QObject::connect(&*engine_, &EngineBase::StateChanged, &callbacks_context, [&states](const EngineBase::State state) { states << state; });
  QObject::connect(&*engine_, &EngineBase::ValidSongRequested, &callbacks_context, [&valid_song_requested](const QUrl &url) {
    Q_UNUSED(url)
    valid_song_requested = true;
  });
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::ClearNextUrl(*engine_);

  // The request to play paused is deferred until READY, and unpaused before its completion is reported.
  ASSERT_TRUE(engine_->Play(true, 0));
  ASSERT_EQ(EngineBase::State::Paused, engine_->state());
  engine_->Unpause();
  ASSERT_EQ(QList<EngineBase::State>{EngineBase::State::Playing}, states);

  // The completion still reports the started song, but not the older paused state.
  EXPECT_TRUE(WaitFor([&valid_song_requested]() { return valid_song_requested; }));
  EXPECT_EQ(QList<EngineBase::State>{EngineBase::State::Playing}, states);

}

// Regression test: when the next stream started while the pipeline was reset for a seek, and the state was still PLAYING, the start offset of the next track, like for a CUE section, waited for the seek delay of the engine, so without the warm-up, the pipeline resumed playback before the offset.
TEST_F(GstEngineSeekTest, PlayWithOffsetAfterNextStreamStartedDuringSeekResetPlaysFromOffset) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::StartNextStream(*engine_);
  // The state is still PLAYING, and the seek which started the reset was just made, so a seek of the engine waits for the seek delay.
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PLAYING);
  GstEngineTest::StartSeekTimer(*engine_);

  // The player starts the next track from the start of its CUE section.
  SharedPtr<GstEngineTest::SegmentObservation> segments = make_shared<GstEngineTest::SegmentObservation>(kThirdSeekNanosec);
  GstEngineTest::ObserveSegments(*engine_, segments);
  GstEngineTest::SetBeginningOffset(*engine_, static_cast<quint64>(kThirdSeekNanosec));
  ASSERT_TRUE(engine_->Play(false, 0));
  EXPECT_EQ(kThirdSeekNanosec, GstEngineTest::PendingSeek(*engine_));

  // The pipeline prerolls paused after READY, and plays from the offset.
  GstEngineTest::PipelineReady(*engine_);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_TRUE(WaitFor([&segments]() { return segments->sink_state.load() != GstEngineTest::SegmentSinkState::NotReached; }));
  EXPECT_EQ(GstEngineTest::SegmentSinkState::NotPlaying, segments->sink_state.load());
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: a request to start paused, when the next stream started while the pipeline was reset for a seek, and the state was still PLAYING, was ignored like for a pipeline which is already playing, so the state from before the seek was restored over it, and playback resumed.
TEST_F(GstEngineSeekTest, PlayPausedAfterNextStreamStartedDuringSeekResetStaysPaused) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  QList<EngineBase::State> states;
  // Disconnects the callback before the variable it uses is destroyed, also when the test fails early, and the fixture still processes events after that.
  QObject callbacks_context;
  QObject::connect(&*engine_, &EngineBase::StateChanged, &callbacks_context, [&states](const EngineBase::State state) { states << state; });
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::StartNextStream(*engine_);
  // The state is still PLAYING from before the reset.
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PLAYING);

  // The player starts the next track paused, the pipeline prerolls paused after READY, instead of restoring playback.
  ASSERT_TRUE(engine_->Play(true, 0));
  GstEngineTest::PipelineReady(*engine_);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_TRUE(WaitFor([&states]() { return states.contains(EngineBase::State::Paused); }));
  // The pipeline is removed when the track played to the end.
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED; }));
  ProcessEventsFor(200);
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_FALSE(states.contains(EngineBase::State::Playing));

}

// Regression test: a seek which waited for the seek delay of the engine replaced the start offset of a newer request to play for the next track during a seek reset, like for a CUE section, when the delay elapsed.
TEST_F(GstEngineSeekTest, OlderEngineSeekDoesNotReplaceOffsetOfPlayDuringSeekReset) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::StartNextStream(*engine_);
  // The state is still PLAYING from before the reset.
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PLAYING);

  // A seek in the next track waits for the seek delay of the engine, then the player starts the next track from the start of its CUE section.
  GstEngineTest::StartSeekTimer(*engine_);
  engine_->Seek(static_cast<quint64>(kSecondSeekNanosec));
  ASSERT_TRUE(GstEngineTest::WaitingToSeek(*engine_));
  ASSERT_EQ(static_cast<quint64>(kSecondSeekNanosec), GstEngineTest::EngineSeekPosition(*engine_));
  GstEngineTest::SetBeginningOffset(*engine_, static_cast<quint64>(kThirdSeekNanosec));
  ASSERT_TRUE(engine_->Play(false, 0));
  ASSERT_EQ(kThirdSeekNanosec, GstEngineTest::PendingSeek(*engine_));

  // The delay elapses before the pipeline went to READY, the older seek doesn't replace the offset.
  GstEngineTest::SeekDelayElapsed(*engine_);
  EXPECT_EQ(kThirdSeekNanosec, GstEngineTest::PendingSeek(*engine_));

}

// Regression test: when the pipeline prerolled, and queued a seek which replaced the offset of Play(), and the section changed before the seek was applied, the seek was skipped without starting playback, so the pipeline stayed paused.
TEST_F(GstEngineSeekTest, SeekQueuedByPrerollSkippedAfterSectionChangeStartsPlayback) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec);
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  // A seek in the track replaces the offset before the pipeline prerolled.
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  ASSERT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));

  // The pipeline prerolled and queued the seek, then the section changed before it was applied.
  // The state message is handled after the pipeline prerolled, otherwise the pipeline counts as prerolled before it is, and goes to PLAYING while it prerolls, which GstBin can lose when buffering pauses it.
  ASSERT_TRUE(GstEngineTest::WaitForPreroll(*engine_));
  GstEngineTest::PipelinePaused(*engine_);
  ASSERT_EQ(-1, GstEngineTest::PendingSeek(*engine_));
  ASSERT_NE(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  GstEngineTest::ChangeTrack(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_NE(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// A pause which is applied is kept after the seek reset.
TEST_F(GstEngineSeekTest, PausedBeforeSeekResetStaysPaused) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::SeekResetPreviousState(*engine_));

}

// Regression test: when buffering finished before the seek reset, the request to resume playback waited for the reset, and a newer pause superseding the reset did not replace it, so playback was resumed over the pause.
TEST_F(GstEngineSeekTest, NewerPauseAfterBufferingStaysPausedAfterSeekReset) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::StartNextStream(*engine_);
  // Buffering starts while the pipeline is still playing, and finishes before the reset, the request to resume playback waits for the reset.
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PLAYING);
  GstEngineTest::BufferingMessage(*engine_, 50);
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_FALSE(GstEngineTest::Buffering(*engine_));
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::PipelineReady(*engine_);
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));

}

// Regression test: when Play() from an offset queued the seek when the pipeline prerolled, and buffering finished before the seek was applied, playback was started before the seek and the warm-up.
TEST_F(GstEngineSeekTest, BufferingFinishedBeforeQueuedOffsetSeekKeepsPlaybackForSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec);
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  ASSERT_FALSE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  // The pipeline prerolled, and the seek to the offset is taken and queued, buffering starts and finishes before it is applied.
  const GstEngineTest::TakenSeek taken_seek = GstEngineTest::TakeRequestedPendingSeek(*engine_);
  ASSERT_EQ(kSecondSeekNanosec, taken_seek.nanosec);
  GstEngineTest::QueueTakenSeek(*engine_, taken_seek);
  GstEngineTest::SetBuffering(*engine_, true);
  GstEngineTest::BufferingFinished(*engine_);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

}

// Regression test: a pause which was requested, but not applied yet when seeking while the next uri was set, was not kept, the state was still PLAYING, so playback was resumed after the reset.
TEST_F(GstEngineSeekTest, PauseBeforeSeekResetIsKept) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PLAYING);
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::SeekResetPreviousState(*engine_));

}

// Playback requested by Play() from an offset, which is not applied yet when seeking while the next uri was set, is resumed after the reset.
// The state is still READY, so the request to play is restored, not the state, like for a pause in ReadyWithPauseRequestedBeforeSeekResetIsPaused.
TEST_F(GstEngineSeekTest, PlayFromOffsetBeforeSeekResetIsResumed) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_READY);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec);
  ASSERT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::SeekResetPreviousState(*engine_));

}

// Playback requested by Play() waiting for the audio device warm-up, which is not applied yet when seeking while the next uri was set, is resumed after the reset.
TEST_F(GstEngineSeekTest, PlayWithDeviceWarmupBeforeSeekResetIsResumed) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  // The state is still READY, so the request to play is restored, not the state.
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_READY);
  GstEngineTest::Play(*engine_);
  ASSERT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  ASSERT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));
  GstEngineTest::SetNextUrl(*engine_, url_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kFirstSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::SeekResetPreviousState(*engine_));

}

// Regression test: when a newer pause superseded the seek reset while buffering, the source for the next track ended the buffering of the previous source and started playback over the pause.
TEST_F(GstEngineSeekTest, NewerPauseWhileBufferingStaysPausedAfterSeekReset) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::StartNextStream(*engine_);
  // Buffering starts while the pipeline is still playing, so it requests to resume playback when buffering finished.
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PLAYING);
  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);

  // Records whether the audio sink plays, no segment is expected.
  SharedPtr<GstEngineTest::SegmentObservation> sink_observation = make_shared<GstEngineTest::SegmentObservation>(-1);
  GstEngineTest::ObserveSegments(*engine_, sink_observation);
  GstEngineTest::PipelineReady(*engine_);
  EXPECT_FALSE(GstEngineTest::Buffering(*engine_));
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));

  // The pipeline prerolls with a new source, and stays paused, the track is short, so when it plays, it plays to the end and the pipeline is removed.
  ASSERT_TRUE(WaitFor([this]() { return !GstEngineTest::HasPipeline(*engine_) || GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED || GstEngineTest::TargetState(*engine_) == GST_STATE_PLAYING; }));
  ProcessEventsFor(200);
  // The audio sink didn't play in between, like when the pipeline played briefly, and was paused again.
  EXPECT_FALSE(sink_observation->played.load());
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  // The pipeline prerolled, it didn't stay in READY.
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::PipelineState(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::AppliedState(*engine_));

}

// Regression test: when buffering started and finished after prerolling for the warm-up, before the queued seek was applied, buffering finished started playback, and the seek didn't start the warm-up.
TEST_F(GstEngineSeekTest, BufferingBeforeQueuedSeekDoesNotSkipDeviceWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kSecondSeekNanosec, GstEngineTest::TrackChanges(*engine_)));

  // Prerolled, the seek is queued.
  GstEngineTest::PipelinePaused(*engine_);
  ASSERT_EQ(-1, GstEngineTest::PendingSeek(*engine_));
  ASSERT_TRUE(GstEngineTest::PlayPending(*engine_));

  // Buffering starts and finishes before the queued seek is applied.
  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_FALSE(GstEngineTest::Buffering(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  // The queued seek is applied, and starts the warm-up, only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_FALSE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: when the track changed after prerolling for the warm-up, before the queued seek was applied, the seek was not applied, and playback was not started.
TEST_F(GstEngineSeekTest, TrackChangeBeforeQueuedSeekStartsPlaybackAfterWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kSecondSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  GstEngineTest::PipelinePaused(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  GstEngineTest::ChangeTrack(*engine_);
  // Only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_NE(kSecondSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));

}

// When the queued seek is ignored, since the pipeline is already at the start of the next section, playback is still started after the warm-up.
TEST_F(GstEngineSeekTest, IgnoredQueuedSeekStartsPlaybackAfterWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kSecondSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  GstEngineTest::PipelinePaused(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  GstEngineTest::SetIgnoreNextSeek(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_NE(kSecondSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// A seek for the previous track doesn't start playback which is waiting for the seek to a start offset.
TEST_F(GstEngineSeekTest, SeekForPreviousTrackKeepsPlaybackFromOffsetPending) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  // The pipeline is not prerolled yet, so the offset and playback are pending.
  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec);
  const int track_changes = GstEngineTest::TrackChanges(*engine_);
  GstEngineTest::ChangeTrack(*engine_);

  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kSecondSeekNanosec, track_changes));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// A newer pause before the queued seek for the previous track keeps the pipeline paused.
TEST_F(GstEngineSeekTest, NewerPauseBeforeQueuedSeekForPreviousTrackStaysPaused) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kSecondSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  GstEngineTest::PipelinePaused(*engine_);

  GstEngineTest::ChangeTrack(*engine_);
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// A newer state request replaces starting playback from the queued seek after the warm-up.
TEST_F(GstEngineSeekTest, NewerStateReplacesPlaybackAfterQueuedSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kSecondSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  GstEngineTest::PipelinePaused(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  EXPECT_FALSE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));

  // The queued seek is applied, and doesn't start playback, only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Starting playback from an offset while an older queued seek is going to start playback keeps the request to play from the offset.
TEST_F(GstEngineSeekTest, PlayFromOffsetReplacesPlaybackAfterQueuedSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  // The pipeline is prerolled first, otherwise GStreamer doesn't apply the seeks.
  GstEngineTest::PlayFromOffset(*engine_, kThirdSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kThirdSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // The seeks which are applied after the seek of the setup are recorded.
  SharedPtr<GstEngineTest::SeekObservation> seeks = make_shared<GstEngineTest::SeekObservation>();
  GstEngineTest::ObserveSeeks(*engine_, seeks);

  // The segment of the seek to the offset is recorded when it reaches the audio sink, also when the track ended right after it.
  SharedPtr<GstEngineTest::SegmentObservation> segments = make_shared<GstEngineTest::SegmentObservation>(kFirstSeekNanosec);
  GstEngineTest::ObserveSegments(*engine_, segments);

  // The older seek is queued, and it starts playback.
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  // The seek to the offset is queued too, and it starts playback.
  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec);
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

  // The older queued seek is not applied, the seek to the offset is, and it starts playback after the warm-up, only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(QList<qint64>{kFirstSeekNanosec}, GstEngineTest::ObservedSeeks(seeks));
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_EQ(-1, GstEngineTest::PendingSeek(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

  // GStreamer applied the seek to the offset, not the older seek, before playback started, and playback starts there.
  EXPECT_TRUE(WaitFor([&segments]() { return segments->sink_state.load() != GstEngineTest::SegmentSinkState::NotReached; }));
  EXPECT_EQ(GstEngineTest::SegmentSinkState::NotPlaying, segments->sink_state.load());
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: starting paused from an offset while an older queued seek was going to start playback kept its request to play, so playback started after the warm-up.
TEST_F(GstEngineSeekTest, PlayPausedFromOffsetReplacesPlaybackAfterQueuedSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kSecondSeekNanosec, GstEngineTest::TrackChanges(*engine_)));
  // The queued request to preroll is applied, then the pipeline is prerolled, the seeks are only accepted by the pipeline after that, the older seek is queued when the state message is handled.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  ASSERT_EQ(GST_STATE_PAUSED, GstEngineTest::AppliedState(*engine_));
  GstEngineTest::PipelinePaused(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

  SharedPtr<GstEngineTest::SegmentObservation> segments = make_shared<GstEngineTest::SegmentObservation>(kFirstSeekNanosec);
  GstEngineTest::ObserveSegments(*engine_, segments);
  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec, true);
  EXPECT_FALSE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));

  // The offset is applied, its segment reaches the audio sink while it is paused, and playback stays paused.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  ASSERT_TRUE(WaitForPipeline([&segments]() { return segments->sink_state.load() != GstEngineTest::SegmentSinkState::NotReached; }));
  EXPECT_EQ(GstEngineTest::SegmentSinkState::NotPlaying, segments->sink_state.load());
  ProcessEventsFor(700);
  // The track is short, so when it plays, it plays to the end and the pipeline is removed.
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: starting playback from an offset when the pipeline was already prerolled didn't change the state, so the offset was not applied, and a seek queued after prerolling for the warm-up was dropped, so playback was not started.
TEST_F(GstEngineSeekTest, PlayFromOffsetWhenPrerolledReplacesQueuedSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);

  // The pipeline really prerolls.
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // A seek is queued after prerolling for the warm-up, only the queued calls are processed below, not the messages of the pipeline.
  GstEngineTest::SetSeekAfterDeviceWarmup(*engine_, kSecondSeekNanosec);
  GstEngineTest::PipelinePaused(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_EQ(-1, GstEngineTest::PendingSeek(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

  // Playback starts after the warm-up, the track is short, so when it plays, it plays to the end and the pipeline is removed.
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Starting paused from an offset when the pipeline is already prerolled applies the offset, and playback stays paused.
TEST_F(GstEngineSeekTest, PlayPausedFromOffsetWhenPrerolled) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // The segment of the seek reaches the audio sink while it is paused.
  SharedPtr<GstEngineTest::SegmentObservation> segments = make_shared<GstEngineTest::SegmentObservation>(kFirstSeekNanosec);
  GstEngineTest::ObserveSegments(*engine_, segments);
  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this, &segments]() { return GstEngineTest::LastKnownPosition(*engine_) == kFirstSeekNanosec && segments->sink_state.load() != GstEngineTest::SegmentSinkState::NotReached; }));
  EXPECT_EQ(GstEngineTest::SegmentSinkState::NotPlaying, segments->sink_state.load());
  ProcessEventsFor(200);
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::PipelineState(*engine_));

}

// Starting playback from an offset while the prerolled pipeline is buffering applies the offset and starts playback when buffering finished.
TEST_F(GstEngineSeekTest, PlayFromOffsetWhenPrerolledWaitsForBuffering) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::SetBuffering(*engine_, true);
  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec);
  // Only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  GstEngineTest::BufferingFinished(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

}

// Regression test: starting paused from an offset on a prerolled pipeline, before the seek to an older offset was applied, kept the older request to play, so playback started.
TEST_F(GstEngineSeekTest, PlayPausedFromOffsetReplacesOlderOffset) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // Both are requested before the queued seeks are applied, only the queued calls are processed, not the messages of the pipeline.
  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec);
  GstEngineTest::PlayFromOffset(*engine_, kThirdSeekNanosec, true);
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kThirdSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: starting paused from an offset while an older Play() was waiting to preroll for the warm-up kept the warm-up, so playback started after it.
TEST_F(GstEngineSeekTest, PlayPausedFromOffsetReplacesWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));

  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec, true);
  EXPECT_FALSE(GstEngineTest::DeviceWarmupPending(*engine_));

  // The pipeline prerolls, the offset is applied, and playback stays paused.
  ASSERT_TRUE(WaitFor([this]() { return GstEngineTest::HasPipeline(*engine_) && GstEngineTest::LastKnownPosition(*engine_) == kFirstSeekNanosec; }));
  ProcessEventsFor(700);
  // The track is short, so when it plays, it plays to the end and the pipeline is removed.
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: without a warm-up, the seek to an offset started playback while buffering, which started after the seek was queued.
TEST_F(GstEngineSeekTest, PlayFromOffsetWithoutWarmupWaitsForBuffering) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // The seek is queued, then buffering starts before it is applied, only the queued calls are processed, not the messages of the pipeline.
  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec);
  GstEngineTest::BufferingMessage(*engine_, 50);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_TRUE(GstEngineTest::PlayPending(*engine_));

  // Playback starts when buffering finished.
  GstEngineTest::BufferingFinished(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

}

// Regression test: when buffering started and finished before the seek to an offset on a prerolled pipeline was applied, buffering finished started playback without the warm-up.
TEST_F(GstEngineSeekTest, PlayFromOffsetWhenPrerolledWarmsUpAfterBuffering) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // Buffering starts and finishes before the queued seek is applied, only the queued calls are processed, not the messages of the pipeline.
  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec);
  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_FALSE(GstEngineTest::Buffering(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: the seek to ignore after a section change of the same file was still ignored when Play() requested a seek to an offset, so the offset was not applied and playback was not started.
TEST_F(GstEngineSeekTest, PlayFromOffsetAfterSectionChangeIsApplied) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::SetIgnoreNextSeek(*engine_);
  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec);
  // Only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

}

// Regression test: another PAUSED message before the queued seek to an offset was applied started playback without the warm-up.
TEST_F(GstEngineSeekTest, PausedMessageBeforeQueuedSeekKeepsWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec);
  GstEngineTest::PipelinePaused(*engine_);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  // Only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: Play() with the warm-up on a prerolled pipeline didn't change the state, so the warm-up was not started, and playback stayed paused.
TEST_F(GstEngineSeekTest, PlayWhenPrerolledStartsWarmupAfterQueuedSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // The seek to the offset is queued, then playback is requested without an offset.
  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec);
  GstEngineTest::Play(*engine_);
  EXPECT_TRUE(GstEngineTest::PlayPending(*engine_));

  // The queued seek is applied first, then the warm-up starts, only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  // Playback starts when the warm-up elapsed, the track is short, so when it plays, it can play to the end, and the pipeline is removed.
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// A newer pause replaces starting the warm-up of Play() on a prerolled pipeline.
TEST_F(GstEngineSeekTest, PauseReplacesWarmupWhenPrerolled) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // The pipeline is prerolled, so the warm-up starts right away.
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  GstEngineTest::RequestState(*engine_, GST_STATE_PAUSED);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  // The warm-up elapses, and doesn't start playback, the track is short, so when it plays, it plays to the end and the pipeline is removed.
  ProcessEventsFor(700);
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::PipelineState(*engine_));

}

// Regression test: the seek taken when the pad of the next pipeline was added was queued after a newer seek to an offset, and was applied after it, so playback started at the older offset.
TEST_F(GstEngineSeekTest, QueuedPendingSeekIsReplacedByNewerOffset) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kThirdSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kThirdSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // The streaming thread took the seek, then the newer seek is requested and queued before the streaming thread queued the older seek.
  const GstEngineTest::TakenSeek taken_seek = GstEngineTest::TakePendingSeek(*engine_, kFirstSeekNanosec);
  ASSERT_EQ(kFirstSeekNanosec, taken_seek.nanosec);
  // The segments of the newer and the older seek are recorded, also when the track ended right after them.
  SharedPtr<GstEngineTest::SegmentObservation> segments = make_shared<GstEngineTest::SegmentObservation>(kFourthSeekNanosec);
  GstEngineTest::ObserveSegments(*engine_, segments);
  SharedPtr<GstEngineTest::SegmentObservation> older_segments = make_shared<GstEngineTest::SegmentObservation>(kFirstSeekNanosec);
  GstEngineTest::ObserveSegments(*engine_, older_segments);
  GstEngineTest::PlayFromOffset(*engine_, kFourthSeekNanosec);
  GstEngineTest::QueueTakenSeek(*engine_, taken_seek);
  // Only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFourthSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

  // Playback starts at the newer offset, and the older seek is not applied after it.
  EXPECT_TRUE(WaitFor([&segments]() { return segments->sink_state.load() != GstEngineTest::SegmentSinkState::NotReached; }));
  EXPECT_EQ(GstEngineTest::SegmentSinkState::NotPlaying, segments->sink_state.load());
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));
  EXPECT_EQ(GstEngineTest::SegmentSinkState::NotReached, older_segments->sink_state.load());

}

// The seek taken when the pad of the next pipeline was added doesn't replace a newer seek to an offset which waits for the pipeline.
TEST_F(GstEngineSeekTest, TakenSeekDoesNotReplaceNewerPendingSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kThirdSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kThirdSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // The newer seek waits for buffering to finish, and the older seek is queued after it was requested.
  const GstEngineTest::TakenSeek taken_seek = GstEngineTest::TakePendingSeek(*engine_, kFirstSeekNanosec);
  GstEngineTest::SetBuffering(*engine_, true);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec);
  GstEngineTest::QueueTakenSeek(*engine_, taken_seek);
  // Only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kThirdSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_EQ(kSecondSeekNanosec, GstEngineTest::PendingSeek(*engine_));

}

// Starting paused from an offset replaces the request to resume playback when buffering, which started while playing, finished.
TEST_F(GstEngineSeekTest, PlayPausedFromOffsetReplacesPlaybackAfterBuffering) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::SetPipelineState(*engine_, GST_STATE_PLAYING);
  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec, true);
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));

}

// Regression test: when the track was paused and buffering before a seek reset, the source for the next track ended buffering and started playback.
TEST_F(GstEngineSeekTest, PausedWhileBufferingStaysPausedAfterSeekReset) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PAUSED));
  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::SetBuffering(*engine_, true);

  // Records whether the audio sink plays, no segment is expected.
  SharedPtr<GstEngineTest::SegmentObservation> sink_observation = make_shared<GstEngineTest::SegmentObservation>(-1);
  GstEngineTest::ObserveSegments(*engine_, sink_observation);
  GstEngineTest::PipelineReady(*engine_);
  EXPECT_FALSE(GstEngineTest::Buffering(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  // The pipeline prerolls with a new source, and stays paused, the track is short, so when it plays, it plays to the end and the pipeline is removed.
  ASSERT_TRUE(WaitFor([this]() { return !GstEngineTest::HasPipeline(*engine_) || GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED || GstEngineTest::TargetState(*engine_) == GST_STATE_PLAYING; }));
  ProcessEventsFor(200);
  // The audio sink didn't play in between, like when the pipeline played briefly, and was paused again.
  EXPECT_FALSE(sink_observation->played.load());
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  // The pipeline prerolled, it didn't stay in READY.
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::PipelineState(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::AppliedState(*engine_));

}

// Regression test: Play() paused while going to READY for a seek reset while buffering, the source for the newer request was set up before the READY message was handled, and it ended buffering and started playback over the pause.
TEST_F(GstEngineSeekTest, SourceSetupBeforeSeekResetReadyKeepsPlayPaused) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  GstEngineTest::StartNextStream(*engine_);
  // Buffering started while playing, so it resumes playback when it finished, the request to play paused replaces that.
  GstEngineTest::SetPipelinePlaying(*engine_);
  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));
  ASSERT_TRUE(GstEngineTest::PendingStateFromBuffering(*engine_));

  GstEngineTest::PlayFromOffset(*engine_, 0, true);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SourceSetup(*engine_));
  EXPECT_FALSE(GstEngineTest::Buffering(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  GstEngineTest::PipelineReady(*engine_);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  // Playback is not resumed when the pipeline prerolled.
  EXPECT_FALSE(GstEngineTest::PendingStateFromBuffering(*engine_));
  EXPECT_NE(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

  // The queued state is applied, the pipeline prerolls, and stays paused, the track is short, so the pipeline is removed if it plays.
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED; }));
  ProcessEventsFor(200);
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::PipelineState(*engine_));
  EXPECT_FALSE(GstEngineTest::PlayPending(*engine_));

}

// Regression test: Play() with the warm-up after buffering paused the prerolled pipeline didn't change the state, so the warm-up was not started, and playback stayed paused when buffering finished.
TEST_F(GstEngineSeekTest, PlayWhileBufferingStartsWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 200);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::SetBuffering(*engine_, true);
  GstEngineTest::Play(*engine_);
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  // Playback starts when buffering finished and the warm-up elapsed, the track is short, so when it plays, it can play to the end, and the pipeline is removed.
  GstEngineTest::BufferingFinished(*engine_);
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: a message of an older transition to PLAYING handled before the queued seek of Play() from an offset was applied made the seek skip starting playback, and playback stayed paused.
TEST_F(GstEngineSeekTest, PlayingMessageBeforeQueuedSeekKeepsPlayback) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec);
  GstEngineTest::PipelinePlaying(*engine_);
  // Only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// Regression test: the warm-up elapsed while buffering, then a new source ended buffering without starting playback, and the message for buffering finished was ignored after that, so playback stayed paused.
TEST_F(GstEngineSeekTest, SourceSetupAfterWarmupElapsedWhileBufferingStartsPlayback) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::SetBuffering(*engine_, true);
  GstEngineTest::SetDeviceWarmupElapsedWhileBuffering(*engine_);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SourceSetup(*engine_));
  EXPECT_FALSE(GstEngineTest::Buffering(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

}

// Regression test: a new source which ended buffering before the seek of Play() from an offset was applied started playback without the warm-up of the seek.
TEST_F(GstEngineSeekTest, SourceSetupKeepsWarmupOfQueuedSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // The seek to the offset is taken, but not applied until after the new source finished buffering.
  GstEngineTest::SetBuffering(*engine_, true);
  GstEngineTest::PlayFromOffset(*engine_, kFirstSeekNanosec);
  const GstEngineTest::TakenSeek taken_seek = GstEngineTest::TakeRequestedPendingSeek(*engine_);
  ASSERT_EQ(kFirstSeekNanosec, taken_seek.nanosec);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SourceSetup(*engine_));
  EXPECT_FALSE(GstEngineTest::Buffering(*engine_));
  EXPECT_EQ(kSecondSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  // The seek starts the warm-up.
  GstEngineTest::QueueTakenSeek(*engine_, taken_seek);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Seeks while playback waits for an exclusive pipeline to finish are newer than the offset playback was requested from, so it starts from the last seek.
// Regression test: the retried request to play discarded the seek which was waiting for the seek delay, and replaced the seek before it with its offset.
TEST_F(GstEngineSeekTest, SeekWhilePlayWaitsForExclusivePipelineStartsFromLastSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::SetOldExclusivePipeline(*engine_);
  ASSERT_TRUE(engine_->Play(false, kThirdSeekNanosec));
  EXPECT_EQ(EngineBase::State::Playing, engine_->state());
  // Play() waits for the exclusive pipeline, the state is reported as playing also when playback started.
  ASSERT_EQ(EngineBase::State::Playing, GstEngineTest::DelayedState(*engine_));
  ASSERT_EQ(static_cast<quint64>(kThirdSeekNanosec), GstEngineTest::DelayedStateOffset(*engine_));

  SharedPtr<GstEngineTest::SegmentObservation> segments = make_shared<GstEngineTest::SegmentObservation>(kFirstSeekNanosec);
  GstEngineTest::ObserveSegments(*engine_, segments);
  // Each seek changes the offset the delayed request to play starts from, the test track is shorter than the second seek position of the other tests.
  engine_->Seek(kFirstSeekNanosec / 2);
  EXPECT_EQ(static_cast<quint64>(kFirstSeekNanosec / 2), GstEngineTest::DelayedStateOffset(*engine_));
  engine_->Seek(kFirstSeekNanosec);
  EXPECT_EQ(static_cast<quint64>(kFirstSeekNanosec), GstEngineTest::DelayedStateOffset(*engine_));

  // The old pipeline finished, and the request to play is retried from the offset of the last seek.
  GstEngineTest::OldExclusivePipelineFinished(*engine_);
  EXPECT_TRUE(WaitFor([&segments]() { return segments->sink_state.load() != GstEngineTest::SegmentSinkState::NotReached; }));
  EXPECT_EQ(GstEngineTest::SegmentSinkState::NotPlaying, segments->sink_state.load());
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: Play() on a prerolled pipeline started the warm-up while a delayed seek was not applied yet, so playback could start at the old position.
TEST_F(GstEngineSeekTest, PlayWhenPrerolledWaitsForDelayedSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::QueueTakenSeekDelayed(*engine_, GstEngineTest::TakePendingSeek(*engine_, kFirstSeekNanosec));
  GstEngineTest::Play(*engine_);
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  // The warm-up starts when the seek was applied.
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::LastKnownPosition(*engine_) == kFirstSeekNanosec; }));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Play() on a prerolled pipeline with a pending seek starts the warm-up after the seek was applied.
TEST_F(GstEngineSeekTest, PlayWhenPrerolledWaitsForPendingSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::SetPendingSeek(*engine_, kFirstSeekNanosec);
  GstEngineTest::Play(*engine_);
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  // Only the queued calls are processed, not the messages of the pipeline.
  GstEngineTest::ProcessPendingSeek(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

}

// Regression test: a seek which was not applied, because the track changed since it was requested, started playback while Play() waited for a newer seek, so the old position was played first.
TEST_F(GstEngineSeekTest, SeekAfterTrackChangeKeepsPlaybackForTakenSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // Play() waits for the seek, which is taken, but not queued yet.
  const GstEngineTest::TakenSeek taken_seek = GstEngineTest::TakePendingSeek(*engine_, kFirstSeekNanosec);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  // A seek requested before a track change is not applied, and leaves starting playback to the taken seek.
  const int track_changes = GstEngineTest::TrackChanges(*engine_);
  GstEngineTest::ChangeTrack(*engine_);
  GstEngineTest::PipelineSeek(*engine_, kThirdSeekNanosec, track_changes);
  EXPECT_EQ(kSecondSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));

  // The taken seek starts the warm-up.
  GstEngineTest::QueueTakenSeek(*engine_, taken_seek);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// Regression test: a seek which was ignored, like the seek to the start of a section, started playback while Play() waited for a newer seek, so the old position was played first.
TEST_F(GstEngineSeekTest, IgnoredSeekKeepsPlaybackForPendingSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // Play() waits for the pending seek.
  GstEngineTest::SetPendingSeek(*engine_, kFirstSeekNanosec);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  // An ignored seek leaves starting playback to the pending seek.
  GstEngineTest::SetIgnoreNextSeek(*engine_);
  GstEngineTest::PipelineSeek(*engine_, kThirdSeekNanosec, -1);
  EXPECT_EQ(kSecondSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));

  // The pending seek starts the warm-up.
  GstEngineTest::ProcessPendingSeek(*engine_);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// Regression test: buffering started with the state of an older transition to PLAYING while Play() waited for a seek, the pause for buffering was applied before the seek, and replaced the request to play after the seek.
TEST_F(GstEngineSeekTest, BufferingBeforeSeekKeepsPlaybackAfterSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // Play() waits for the seek, which is taken, but not queued yet, the message of an older transition to PLAYING is received, and buffering starts.
  const GstEngineTest::TakenSeek taken_seek = GstEngineTest::TakePendingSeek(*engine_, kFirstSeekNanosec);
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  ASSERT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  GstEngineTest::SetPipelinePlaying(*engine_);
  const int queued_state_requests = GstEngineTest::QueuedStateRequests(*engine_);
  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));
  // PAUSED is already requested for the seek, so buffering doesn't queue another pause, which is applied before the seek.
  EXPECT_EQ(queued_state_requests, GstEngineTest::QueuedStateRequests(*engine_));

  // Only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  // The seek starts the warm-up.
  GstEngineTest::QueueTakenSeek(*engine_, taken_seek);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// Regression test: buffering started with the state of an older transition to PLAYING while Play() waited for a seek, the pause for buffering was applied after the seek, and cancelled the warm-up.
TEST_F(GstEngineSeekTest, BufferingAfterSeekKeepsDeviceWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // Play() waits for the queued seek, the message of an older transition to PLAYING is received, and buffering starts, the seek is applied first.
  GstEngineTest::QueueTakenSeek(*engine_, GstEngineTest::TakePendingSeek(*engine_, kFirstSeekNanosec));
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  ASSERT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  GstEngineTest::SetPipelinePlaying(*engine_);
  const int queued_state_requests = GstEngineTest::QueuedStateRequests(*engine_);
  GstEngineTest::BufferingMessage(*engine_, 50);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));
  // PAUSED is already requested for the seek, so buffering doesn't queue another pause, which is applied after the seek.
  EXPECT_EQ(queued_state_requests, GstEngineTest::QueuedStateRequests(*engine_));

  // Only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// Regression test: a newer seek, which was taken on a streaming thread, but not queued yet, was not counted, so an older replaced seek which was applied in between started playback before the newer seek.
TEST_F(GstEngineSeekTest, ReplacedSeekWaitsForTakenSeek) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // The older seek is queued, Play() waits for it.
  GstEngineTest::QueueTakenSeek(*engine_, GstEngineTest::TakePendingSeek(*engine_, kThirdSeekNanosec));
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  // The newer seek replaces it, and is taken, the older seek is applied before the newer seek is queued, only the queued calls are processed, not the messages of the pipeline.
  const GstEngineTest::TakenSeek taken_seek = GstEngineTest::TakePendingSeek(*engine_, kFirstSeekNanosec);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kSecondSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  EXPECT_FALSE(GstEngineTest::DeviceWarmupWaiting(*engine_));

  // The newer seek starts playback after the warm-up.
  GstEngineTest::QueueTakenSeek(*engine_, taken_seek);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// A queued seek which Play() waits for, but which was replaced by a seek applied before Play(), still starts playback.
TEST_F(GstEngineSeekTest, ReplacedQueuedSeekStillStartsPlayback) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::QueueTakenSeek(*engine_, GstEngineTest::TakePendingSeek(*engine_, kFirstSeekNanosec));
  ASSERT_TRUE(GstEngineTest::PipelineSeek(*engine_, kThirdSeekNanosec, -1));
  GstEngineTest::Play(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));

  // Only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kThirdSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_FALSE(GstEngineTest::DeviceWarmupAfterSeek(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));

}

// Regression test: buffering which finished during a seek reset, after Play() from an offset, started playback before the seek to the offset was applied.
TEST_F(GstEngineSeekTest, BufferingFinishedDuringSeekResetKeepsPlaybackForOffset) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));
  ASSERT_TRUE(GstEngineTest::NextUrlNeedsReset(*engine_));

  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec);
  GstEngineTest::SetBuffering(*engine_, true);
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_FALSE(GstEngineTest::Buffering(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));
  EXPECT_EQ(kSecondSeekNanosec, GstEngineTest::PendingSeek(*engine_));

}

// Regression test: when buffering finished with a pending seek which was not applied, like the seek to the start of a section, playback was not resumed.
TEST_F(GstEngineSeekTest, BufferingFinishedResumesPlaybackWhenPendingSeekIsIgnored) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // Buffering started while playing, and a seek is pending when it finished, which is ignored.
  GstEngineTest::SetBuffering(*engine_, true);
  GstEngineTest::SetPendingState(*engine_, GST_STATE_PLAYING);
  GstEngineTest::SetPendingSeek(*engine_, kFirstSeekNanosec);
  GstEngineTest::SetIgnoreNextSeek(*engine_);
  GstEngineTest::BufferingFinished(*engine_);
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  // Only the queued calls are processed, not the messages of the pipeline.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_EQ(kSecondSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));

}

// A new source which is set up while buffering finishes buffering, the tests after this check that a newer buffering message replaces it.
TEST_F(GstEngineSeekTest, SourceSetupFinishesBuffering) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::SetBuffering(*engine_, true);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SourceSetupQueued(*engine_));
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_FALSE(GstEngineTest::Buffering(*engine_));

}

// Regression test: a buffering message received after a new source was set up, but before buffering was finished for it, was ended by the source, while the queue was not filled.
TEST_F(GstEngineSeekTest, BufferingMessageAfterSourceSetupKeepsBuffering) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::SetBuffering(*engine_, true);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SourceSetupQueued(*engine_));
  GstEngineTest::BufferingMessage(*engine_, 50);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_TRUE(GstEngineTest::Buffering(*engine_));

}

// Regression test: buffering which finished and started again after a new source was set up, before buffering was finished for it, was ended by the source.
TEST_F(GstEngineSeekTest, BufferingStartedAgainAfterSourceSetupKeepsBuffering) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::SetBuffering(*engine_, true);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SourceSetupQueued(*engine_));
  GstEngineTest::BufferingFinished(*engine_);
  // The first buffering finished, otherwise the next message is only progress, and doesn't start buffering again.
  ASSERT_FALSE(GstEngineTest::Buffering(*engine_));
  GstEngineTest::BufferingMessage(*engine_, 30);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
  EXPECT_TRUE(GstEngineTest::Buffering(*engine_));

}

// Regression test: when buffering after going to READY for a seek reset, the source for the next track ended buffering and started playback without the audio device warm-up.
TEST_F(GstEngineSeekTest, ResumeAfterSeekResetWhileBufferingWaitsForDeviceWarmup) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 500);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));

  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::SetBuffering(*engine_, true);
  GstEngineTest::PipelineReady(*engine_);
  ASSERT_TRUE(GstEngineTest::DeviceWarmupPending(*engine_));

  // The pipeline prerolls with a new source, which ends buffering, and the warm-up starts, playback is not requested before it.
  // The preroll can also post buffering messages, so it also waits for those to finish.
  ASSERT_TRUE(WaitForPipeline([this]() { return (GstEngineTest::DeviceWarmupWaiting(*engine_) && !GstEngineTest::Buffering(*engine_)) || GstEngineTest::TargetState(*engine_) == GST_STATE_PLAYING; }));
  EXPECT_FALSE(GstEngineTest::Buffering(*engine_));
  EXPECT_TRUE(GstEngineTest::DeviceWarmupWaiting(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  // Playback starts when the warm-up elapsed.
  // The track is short, so when it plays, it can play to the end, and the pipeline is removed.
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: playback was resumed after going to READY while buffering, so it played while still buffering.
TEST_F(GstEngineSeekTest, ResumeAfterSeekResetWaitsForBuffering) {

  ASSERT_TRUE(Load());
  GstEngineTest::SetDeviceWarmup(*engine_, 0);
  ASSERT_NO_FATAL_FAILURE(GstEngineTest::SeekWhileNextUrlIsSet(*engine_, url_, kFirstSeekNanosec, GST_STATE_PLAYING));

  GstEngineTest::StartNextStream(*engine_);
  GstEngineTest::SetBuffering(*engine_, true);
  const int queued_state_requests = GstEngineTest::QueuedStateRequests(*engine_);
  GstEngineTest::PipelineReady(*engine_);

  // Only PAUSED is requested while buffering, the queued requests are not handled yet, so the buffering can't be ended by the source for the next track before this is checked.
  EXPECT_FALSE(GstEngineTest::NextUrlNeedsReset(*engine_));
  EXPECT_EQ(queued_state_requests + 1, GstEngineTest::QueuedStateRequests(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::PendingState(*engine_));

  // Playback is resumed when buffering finished.
  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_FALSE(GstEngineTest::Buffering(*engine_));
  EXPECT_EQ(GST_STATE_NULL, GstEngineTest::PendingState(*engine_));
  EXPECT_EQ(GST_STATE_PLAYING, GstEngineTest::TargetState(*engine_));
  // The requested state is applied, the track is short, so when it plays, it can play to the end, and the pipeline is removed.
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: pausing while buffering, like after a seek in a long MP3 file, was ignored, and the engine was reported as paused, so the play/pause button resumed playback instead.
TEST_F(GstEngineSeekTest, PausedWhileBufferingStaysPausedWhenBufferingFinished) {

  ASSERT_TRUE(Load());
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // Buffering starts while playing.
  GstEngineTest::SetTargetState(*engine_, GST_STATE_PLAYING);
  GstEngineTest::BufferingMessage(*engine_, 0);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));
  EXPECT_EQ(EngineBase::State::Playing, engine_->state());

  engine_->Pause();
  EXPECT_EQ(EngineBase::State::Paused, engine_->state());

  GstEngineTest::BufferingFinished(*engine_);
  ASSERT_FALSE(GstEngineTest::Buffering(*engine_));
  ProcessEventsFor(200);
  ASSERT_TRUE(GstEngineTest::HasPipeline(*engine_));
  EXPECT_EQ(EngineBase::State::Paused, engine_->state());
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::PipelineState(*engine_));

  engine_->Unpause();
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Pausing and unpausing while buffering keeps the request to play when buffering finished.
TEST_F(GstEngineSeekTest, PausedAndUnpausedWhileBufferingPlaysWhenBufferingFinished) {

  ASSERT_TRUE(Load());
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::SetTargetState(*engine_, GST_STATE_PLAYING);
  GstEngineTest::BufferingMessage(*engine_, 0);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));

  engine_->Pause();
  EXPECT_EQ(EngineBase::State::Paused, engine_->state());
  engine_->Unpause();
  EXPECT_EQ(EngineBase::State::Playing, engine_->state());
  // Playback waits for buffering.
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  GstEngineTest::BufferingFinished(*engine_);
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: unpausing while buffering, like after a seek in a long MP3 file while paused, was ignored, so playback stayed paused.
TEST_F(GstEngineSeekTest, UnpausedWhileBufferingPlaysWhenBufferingFinished) {

  ASSERT_TRUE(Load());
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // Buffering starts while paused.
  GstEngineTest::BufferingMessage(*engine_, 0);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));
  EXPECT_EQ(EngineBase::State::Paused, engine_->state());

  engine_->Unpause();
  EXPECT_EQ(EngineBase::State::Playing, engine_->state());
  // Playback waits for buffering.
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  GstEngineTest::BufferingFinished(*engine_);
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: starting the next track with the same URL, like another section of the same file, was ignored while buffering, so playback continued without seeking to the section, and the track was not reported as started.
TEST_F(GstEngineSeekTest, PlaySectionOfSameUrlWhileBufferingSeeksToSection) {

  ASSERT_TRUE(Load());
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  // Buffering starts while playing.
  GstEngineTest::SetTargetState(*engine_, GST_STATE_PLAYING);
  GstEngineTest::BufferingMessage(*engine_, 0);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));

  int valid_song_requested = 0;
  QObject::connect(&*engine_, &EngineBase::ValidSongRequested, &*engine_, [&valid_song_requested]() { ++valid_song_requested; });
  EngineBase *engine = &*engine_;
  GstEngineTest::SetSection(*engine_, kFirstSeekNanosec, 0);
  EXPECT_TRUE(engine->Play(url_, url_, false, EngineBase::TrackChangeType::Auto, false, kFirstSeekNanosec, 0, 0, std::nullopt));
  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_EQ(1, valid_song_requested);
  EXPECT_EQ(EngineBase::State::Playing, engine_->state());
  // Playback waits for buffering.
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  GstEngineTest::BufferingFinished(*engine_);
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Starting the next track with the same URL from the beginning while buffering doesn't change playback, the pipeline already plays it.
TEST_F(GstEngineSeekTest, PlaySameUrlWhileBufferingPlaysWhenBufferingFinished) {

  ASSERT_TRUE(Load());
  GstEngineTest::PlayFromOffset(*engine_, kSecondSeekNanosec, true);
  ASSERT_TRUE(WaitForPipeline([this]() { return GstEngineTest::PipelineState(*engine_) == GST_STATE_PAUSED && GstEngineTest::LastKnownPosition(*engine_) == kSecondSeekNanosec && !GstEngineTest::Buffering(*engine_); }));

  GstEngineTest::SetTargetState(*engine_, GST_STATE_PLAYING);
  GstEngineTest::BufferingMessage(*engine_, 0);
  ASSERT_TRUE(GstEngineTest::Buffering(*engine_));

  EngineBase *engine = &*engine_;
  EXPECT_TRUE(engine->Play(url_, url_, false, EngineBase::TrackChangeType::Auto, false, 0, 0, 0, std::nullopt));
  EXPECT_EQ(kSecondSeekNanosec, GstEngineTest::LastKnownPosition(*engine_));
  EXPECT_EQ(EngineBase::State::Playing, engine_->state());
  EXPECT_EQ(GST_STATE_PAUSED, GstEngineTest::TargetState(*engine_));

  GstEngineTest::BufferingFinished(*engine_);
  EXPECT_TRUE(WaitFor([this]() { return PlaybackStarted(); }));

}

// Regression test: the buffer probe moved on to the next section of a multipart file while a seek for the current section was being submitted.
TEST_F(GstEngineSeekTest, SectionChangeWaitsForSeek) {

  ASSERT_TRUE(Load());
  const int track_changes = GstEngineTest::TrackChanges(*engine_);

  // Locked like while a seek is submitted, the section is not changed for this buffer.
  GstEngineTest::LockSeekSection(*engine_);
  GstEngineTest::ProbeBufferAfterSectionEnd(*engine_, url_, kFirstSeekNanosec);
  GstEngineTest::UnlockSeekSection(*engine_);
  EXPECT_EQ(track_changes, GstEngineTest::TrackChanges(*engine_));

  // The next buffer after the seek changes it.
  GstEngineTest::ProbeBufferAfterSectionEnd(*engine_, url_, kFirstSeekNanosec);
  EXPECT_EQ(track_changes + 1, GstEngineTest::TrackChanges(*engine_));

}

// Regression test: when the next track was changed to another section of the same file after the next section was prepared, the prepared section was played instead, since the seek to the other section was ignored.
TEST_F(GstEngineSeekTest, PlayOtherSectionThanPreparedUsesNewPipeline) {

  struct Section {
    qint64 beginning_offset_nanosec;
    qint64 end_offset_nanosec;
    bool prepared;
  };
  const QList<Section> sections = QList<Section>() << Section{kFirstSeekNanosec, 0, true} << Section{kSecondSeekNanosec, 0, false} << Section{0, kFirstSeekNanosec, false} << Section{kFirstSeekNanosec, kFirstSeekNanosec + 100 * kNsecPerMsec, false};
  for (const Section &section : sections) {
    SCOPED_TRACE(section.beginning_offset_nanosec);
    SCOPED_TRACE(section.end_offset_nanosec);
    ASSERT_TRUE(Load());
    const int pipeline_id = GstEngineTest::Pipeline(*engine_)->id();
    GstEngineTest::ProbeBufferAfterSectionEnd(*engine_, url_, kFirstSeekNanosec);

    ASSERT_TRUE(engine_->Load(url_, url_, EngineBase::TrackChangeType::Auto, section.end_offset_nanosec > 0, static_cast<quint64>(section.beginning_offset_nanosec), section.end_offset_nanosec, std::nullopt));
    EXPECT_EQ(section.prepared, GstEngineTest::Pipeline(*engine_)->id() == pipeline_id);
    EXPECT_TRUE(GstEngineTest::Pipeline(*engine_)->IsAtSection(url_, section.beginning_offset_nanosec, section.end_offset_nanosec));
  }

}

// Regression test: a seek waiting when the pipeline moved on to the next track in gapless playback was applied to the next track.
TEST_F(GstEngineSeekTest, WaitingSeekIsNotAppliedAfterGaplessTrackChange) {

  ASSERT_TRUE(Load());
  engine_->Seek(kFirstSeekNanosec);
  engine_->Seek(kSecondSeekNanosec);

  GstEngineTest::StartNextTrack(*engine_, url_);

  ProcessEventsForSeekDelay();

  EXPECT_EQ(kFirstSeekNanosec, GstEngineTest::PendingSeek(*engine_));

}

// Regression test: the last chunk of a buffer can be shorter than the scope, then only its samples were copied, and the rest of the scope kept the samples of the previous chunk, which the analyzer showed together with the new samples.
TEST(GstEngineScopeTest, ShortChunkClearsTheRestOfTheScope) {

  InitializeGStreamer();

  GstEngine engine(make_shared<TaskManager>());

  // 2500 samples in 50 ms is 100 bytes per ms, so a chunk of 40 ms is 4000 bytes, the first chunk fills the scope and the second chunk is the last 1000 bytes.
  constexpr gsize kSampleCount = 2500;
  constexpr int kChunkLengthMsec = 40;
  constexpr int kScopeSize = EngineBase::kScopeSize;
  GstBuffer *buffer = gst_buffer_new_allocate(nullptr, kSampleCount * sizeof(int16_t), nullptr);
  ASSERT_TRUE(buffer);
  GstMapInfo map_info;
  ASSERT_TRUE(gst_buffer_map(buffer, &map_info, GST_MAP_WRITE));
  int16_t *samples = reinterpret_cast<int16_t*>(map_info.data);
  for (gsize i = 0; i < kSampleCount; ++i) {
    samples[i] = static_cast<int16_t>(i + 1);
  }
  gst_buffer_unmap(buffer, &map_info);
  GST_BUFFER_DURATION(buffer) = 50 * GST_MSECOND;

  GstEngineTest::SetScopeBuffer(engine, buffer, u"S16LE"_s);

  const EngineBase::Scope first_chunk = engine.scope(kChunkLengthMsec);
  ASSERT_EQ(static_cast<size_t>(kScopeSize), first_chunk.size());
  EXPECT_EQ(1, first_chunk.front());
  EXPECT_EQ(kScopeSize, first_chunk.back());

  // The second chunk starts at sample 2000, and has 500 samples.
  const EngineBase::Scope &second_chunk = engine.scope(kChunkLengthMsec);
  ASSERT_EQ(static_cast<size_t>(kScopeSize), second_chunk.size());
  EXPECT_EQ(2001, second_chunk.at(0));
  EXPECT_EQ(2500, second_chunk.at(499));
  for (size_t i = 500; i < second_chunk.size(); ++i) {
    EXPECT_EQ(0, second_chunk.at(i)) << "Sample " << i << " was kept from the previous chunk.";
    if (second_chunk.at(i) != 0) break;
  }

}

// Regression test: SOUP_FORCE_HTTP1 was set when the engine settings were loaded, after other threads were started, and enabling HTTP/2 set it to an empty value, which libsoup reads as set, so HTTP/1 was still forced.
TEST(GstStartupTest, HTTPEnvironmentIsOnlySetAtStartup) {

  InitializeGStreamer();

  const EnvironmentVariableRestorer restorer("SOUP_FORCE_HTTP1");
  const auto set_http2_enabled = [](const bool http2_enabled) {
    Settings s;
    s.beginGroup(BackendSettings::kSettingsGroup);
    s.setValue(BackendSettings::kHTTP2, http2_enabled);
    s.endGroup();
  };
  const auto cleanup = qScopeGuard([]() {
    Settings s;
    s.beginGroup(BackendSettings::kSettingsGroup);
    s.remove(BackendSettings::kHTTP2);
    s.endGroup();
  });

  // HTTP/1 is forced when HTTP/2 is disabled.
  qunsetenv("SOUP_FORCE_HTTP1");
  set_http2_enabled(false);
  GstStartup::SetHTTPEnvironment();
  EXPECT_EQ("1", qgetenv("SOUP_FORCE_HTTP1"));

  // When HTTP/2 is enabled, the variable is not set.
  qunsetenv("SOUP_FORCE_HTTP1");
  set_http2_enabled(true);
  GstStartup::SetHTTPEnvironment();
  EXPECT_FALSE(qEnvironmentVariableIsSet("SOUP_FORCE_HTTP1"));

  // The variable from the environment Strawberry is started with is kept.
  qputenv("SOUP_FORCE_HTTP1", "1");
  GstStartup::SetHTTPEnvironment();
  EXPECT_EQ("1", qgetenv("SOUP_FORCE_HTTP1"));

  // Loading the engine settings doesn't change the environment, the other threads are running then.
  GstEngine engine(make_shared<TaskManager>());
  qunsetenv("SOUP_FORCE_HTTP1");
  set_http2_enabled(false);
  engine.ReloadSettings();
  EXPECT_FALSE(qEnvironmentVariableIsSet("SOUP_FORCE_HTTP1"));
  qputenv("SOUP_FORCE_HTTP1", "1");
  set_http2_enabled(true);
  engine.ReloadSettings();
  EXPECT_EQ("1", qgetenv("SOUP_FORCE_HTTP1"));

}

}  // namespace
