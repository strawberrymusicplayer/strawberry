/***************************************************************************
*   Copyright (C) 2003-2005 by Mark Kretschmann <markey@web.de>           *
*   Copyright (C) 2005 by Jakub Stachowski <qbast@go2.pl>                 *
*   Copyright (C) 2006 Paul Cifarelli <paul@cifarelli.net>                *
*   Copyright (C) 2017-2026 Jonas Kvinge <jonas@jkvinge.net>              *
*                                                                         *
*   This program is free software; you can redistribute it and/or modify  *
*   it under the terms of the GNU General Public License as published by  *
*   the Free Software Foundation; either version 2 of the License, or     *
*   (at your option) any later version.                                   *
*                                                                         *
*   This program is distributed in the hope that it will be useful,       *
*   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
*   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
*   GNU General Public License for more details.                          *
*                                                                         *
*   You should have received a copy of the GNU General Public License     *
*   along with this program; if not, write to the                         *
*   Free Software Foundation, Inc.,                                       *
*   51 Franklin Steet, Fifth Floor, Boston, MA  02111-1307, USA.          *
***************************************************************************/

#include "config.h"

#include <cmath>
#include <algorithm>
#include <optional>
#include <utility>

#include <glib.h>
#include <glib-object.h>

#include <gst/gst.h>
#include <gst/pbutils/pbutils.h>

#include <QtGlobal>
#include <QFuture>
#include <QFutureWatcher>
#include <QMutexLocker>
#include <QTimer>
#include <QList>
#include <QByteArray>
#include <QChar>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QTimeLine>
#include <QEasingCurve>
#include <QMetaObject>
#include <QTimerEvent>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/taskmanager.h"
#include "core/signalchecker.h"
#include "core/enginemetadata.h"
#include "constants/timeconstants.h"
#include "utilities/urlutils.h"
#include "enginebase.h"
#include "gsturl.h"
#include "gstengine.h"
#include "gstenginepipeline.h"
#include "gstbufferconsumer.h"

using namespace Qt::Literals::StringLiterals;

#ifdef __clang__
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wunused-const-variable"
#endif

const char *GstEngine::kAutoSink = "autoaudiosink";
const char *GstEngine::kALSASink = "alsasink";
const char *GstEngine::kASIOSink = "asiosink";
const char *GstEngine::kOSXAudioSink = "osxaudiosink";

namespace {
constexpr char kOpenALSASink[] = "openalsink";
constexpr char kOSSSink[] = "osssink";
constexpr char kOSS4Sink[] = "oss4sink";
constexpr char kJackAudioSink[] = "jackaudiosink";
constexpr char kPulseSink[] = "pulsesink";
constexpr char kA2DPSink[] = "a2dpsink";
constexpr char kAVDTPSink[] = "avdtpsink";
constexpr char InterAudiosink[] = "interaudiosink";
constexpr char kDirectSoundSink[] = "directsoundsink";
constexpr char kWASAPISink[] = "wasapisink";
constexpr char kWASAPI2Sink[] = "wasapi2sink";
constexpr int kDiscoveryTimeoutS = 10;
constexpr qint64 kPreloadGapNanosec = 8000 * kNsecPerMsec;     // 8s
constexpr qint64 kSeekDelayNanosec = 100 * kNsecPerMsec;       // 100msec
constexpr GstClockTime kMaxScopeBuffersNanosec = 5 * kNsecPerSec;
}  // namespace

#ifdef __clang__
#  pragma clang diagnostic pop
#endif

GstEngine::GstEngine(SharedPtr<TaskManager> task_manager, QObject *parent)
    : EngineBase(parent),
      task_manager_(task_manager),
      discoverer_(nullptr),
      buffering_task_id_(-1),
      latest_buffer_(nullptr),
      stereo_balancer_enabled_(false),
      stereo_balance_(0.0F),
      equalizer_enabled_(false),
      equalizer_preamp_(0),
      seek_timer_(new QTimer(this)),
      waiting_to_seek_(false),
      seek_pos_(0),
      seek_pipeline_id_(-1),
      seek_track_changes_(0),
      timer_id_(-1),
      has_faded_out_to_pause_(false),
      scope_chunk_(0),
      have_new_buffer_(false),
      scope_chunks_(0),
      scope_pipeline_id_(-1),
      discovery_finished_cb_id_(-1),
      discovery_discovered_cb_id_(-1),
      discovery_source_setup_cb_id_(-1),
      discovery_decodebin_(nullptr),
      discovery_strict_ssl_enabled_(false),
      discovery_proxy_authentication_(false),
      delayed_state_(State::Empty),
      delayed_state_pause_(false),
      delayed_state_offset_nanosec_(0),
      play_request_id_(0),
      pause_request_id_(0) {

  seek_timer_->setSingleShot(true);
  seek_timer_->setInterval(kSeekDelayNanosec / kNsecPerMsec);
  QObject::connect(seek_timer_, &QTimer::timeout, this, &GstEngine::SeekNow);

  GstEngine::ReloadSettings();

}

GstEngine::~GstEngine() {

  current_pipeline_.reset();

  ClearScopeBuffers();

  if (latest_buffer_) {
    gst_buffer_unref(latest_buffer_);
    latest_buffer_ = nullptr;
  }

  if (discoverer_) {

    if (discovery_discovered_cb_id_ != -1) {
      g_signal_handler_disconnect(G_OBJECT(discoverer_), static_cast<gulong>(discovery_discovered_cb_id_));
    }
    if (discovery_finished_cb_id_ != -1) {
      g_signal_handler_disconnect(G_OBJECT(discoverer_), static_cast<gulong>(discovery_finished_cb_id_));
    }
    if (discovery_source_setup_cb_id_ != -1) {
      g_signal_handler_disconnect(G_OBJECT(discoverer_), static_cast<gulong>(discovery_source_setup_cb_id_));
    }

    StopDiscoverer();

  }

}

bool GstEngine::Init() {

  return true;

}

EngineBase::State GstEngine::state() const {

  // The pipeline is not started yet while waiting for an exclusive pipeline to finish, so report the state it will start in, so pausing and unpausing works.
  if (current_pipeline_ && (delayed_state_ == State::Playing || delayed_state_ == State::Paused)) {
    return delayed_state_;
  }

  // Paused while playback was waiting to start, also when the pipeline reached PLAYING before the pause is applied, so unpausing resumes it.
  if (current_pipeline_ && current_pipeline_->paused_before_playing()) {
    return State::Paused;
  }

  // The track is still playing while it fades out to pause, but it was already paused, so unpausing resumes it.
  if (current_pipeline_ && current_pipeline_ == fadeout_pause_pipeline_) {
    return State::Paused;
  }

  // Report playback that is waiting for the pipeline to preroll, the audio device to warm up or buffering to finish as playing, so pausing pauses it, instead of unpausing it.
  if (current_pipeline_ && current_pipeline_->state() != GST_STATE_PLAYING && current_pipeline_->play_pending()) {
    return State::Playing;
  }

  // Paused before or while the pipeline is reset for a seek, the state is READY until the pipeline prerolled again, so unpausing resumes it.
  if (current_pipeline_ && current_pipeline_->paused_during_seek_reset()) {
    return State::Paused;
  }

  // Paused, but the pipeline is not paused yet, so unpausing resumes it.
  if (current_pipeline_ && current_pipeline_->pause_pending()) {
    return State::Paused;
  }

  return actual_state();

}

EngineBase::State GstEngine::actual_state() const {

  if (!current_pipeline_) return stream_url_.isEmpty() ? State::Empty : State::Idle;

  switch (current_pipeline_->state()) {
    case GST_STATE_NULL:
      return State::Empty;
    case GST_STATE_READY:
      return State::Idle;
    case GST_STATE_PLAYING:
      return State::Playing;
    case GST_STATE_PAUSED:
      return State::Paused;
    default:
      return State::Empty;
  }

}

void GstEngine::StartPreloading(const QUrl &media_url, const QUrl &stream_url, const bool force_stop_at_end, const qint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const std::optional<double> ebur128_integrated_loudness_lufs) {

  const GstUrl gst_url = FixupUrl(stream_url);

  // No crossfading, so we can just queue the new URL in the existing pipeline and get gapless playback (hopefully)
  if (current_pipeline_) {
    if (!gst_url.source_device.isEmpty()) {
      current_pipeline_->SetSourceDevice(gst_url.source_device);
    }
    current_pipeline_->PrepareNextUrl(media_url, stream_url, gst_url.url, beginning_offset_nanosec, force_stop_at_end ? end_offset_nanosec : 0, EBUR128LoudnessNormalizingGain_dB(ebur128_integrated_loudness_lufs));
    DiscoverStream(media_url, gst_url);
  }

}

bool GstEngine::Load(const QUrl &media_url, const QUrl &stream_url, const EngineBase::TrackChangeFlags change, const bool force_stop_at_end, const quint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const std::optional<double> ebur128_integrated_loudness_lufs) {

  EngineBase::Load(media_url, stream_url, change, force_stop_at_end, beginning_offset_nanosec, end_offset_nanosec, ebur128_integrated_loudness_lufs);

  const GstUrl gst_url = FixupUrl(stream_url);

  bool crossfade = current_pipeline_ && ((crossfade_enabled_ && change & EngineBase::TrackChangeType::Manual) || (autocrossfade_enabled_ && change & EngineBase::TrackChangeType::Auto) || ((crossfade_enabled_ || autocrossfade_enabled_) && change & EngineBase::TrackChangeType::Scan));

  if (change & EngineBase::TrackChangeType::Auto && change & EngineBase::TrackChangeType::SameAlbum && !crossfade_same_album_) {
    crossfade = false;
  }

  if (!crossfade && current_pipeline_ && change & EngineBase::TrackChangeType::Auto && current_pipeline_->IsAtSection(stream_url, static_cast<qint64>(beginning_offset_nanosec), force_stop_at_end ? end_offset_nanosec : 0)) {
    // We're not crossfading, and the pipeline is already playing the URI we want, so just do nothing.
    current_pipeline_->SetEBUR128LoudnessNormalizingGain_dB(ebur128_loudness_normalizing_gain_db_);
    return true;
  }

  // A paused track is silent, so there is nothing to crossfade with.
  if (IsPausedWithoutFading()) {
    crossfade = false;
  }

  // There is no current track when it failed or was stopped, but an earlier track can still be fading out, so this track is faded in over it.
  if (!current_pipeline_ && (crossfade_enabled_ || autocrossfade_enabled_) && IsFadingOut()) {
    crossfade = true;
  }

  GstEnginePipelinePtr pipeline = CreatePipeline(media_url, stream_url, gst_url.url, static_cast<qint64>(beginning_offset_nanosec), force_stop_at_end ? end_offset_nanosec : 0, ebur128_loudness_normalizing_gain_db_);
  if (!pipeline) return false;

  // Set the source device if one was extracted from the URL
  if (!gst_url.source_device.isEmpty()) {
    pipeline->SetSourceDevice(gst_url.source_device);
  }

  // A delayed start was for the previous pipeline.
  delayed_state_ = State::Empty;
  delayed_state_pause_ = false;
  delayed_state_offset_nanosec_ = 0;

  GstEnginePipelinePtr old_pipeline = current_pipeline_;
  current_pipeline_ = pipeline;

  // A fade out to pause was for the previous pipeline, the new pipeline isn't faded out, so it's not faded in when it's unpaused.
  // The fade out to pause is stopped here, otherwise starting playback stops it later, and that marks the new pipeline as faded out.
  if (fadeout_pause_pipeline_) {
    StopFadeoutPause();
  }
  has_faded_out_to_pause_ = false;

  if (old_pipeline) {
    if (crossfade && old_pipeline->fading_enabled() && !old_pipeline->exclusive_mode() && !AnyExclusivePipelineActive() && !fadeout_pipelines_.contains(old_pipeline->id())) {
      StartFadeout(old_pipeline);
    }
    else {
      FinishPipeline(old_pipeline);
    }
  }

  BufferingFinished();

  SetVolume(volume_);
  SetMute(muted_);
  SetStereoBalance(stereo_balance_);
  SetEqualizerParameters(equalizer_preamp_, equalizer_gains_);

  // Maybe fade in this track
  if (crossfade && (!old_pipeline || !old_pipeline->exclusive_mode()) && !AnyExclusivePipelineActive()) {
    current_pipeline_->StartFader(CrossfadeDurationNanosec(), QTimeLine::Forward, QEasingCurve::Linear, true);
  }

  // Setting up stream discoverer
  if (!discoverer_) {
    discoverer_ = gst_discoverer_new(kDiscoveryTimeoutS * GST_SECOND, nullptr);
    if (discoverer_) {
      discovery_discovered_cb_id_ = static_cast<int>(CHECKED_GCONNECT(G_OBJECT(discoverer_), "discovered", &StreamDiscovered, this));
      discovery_finished_cb_id_ = static_cast<int>(CHECKED_GCONNECT(G_OBJECT(discoverer_), "finished", &StreamDiscoveryFinished, this));
      discovery_source_setup_cb_id_ = static_cast<int>(CHECKED_GCONNECT(G_OBJECT(discoverer_), "source-setup", &DiscovererSourceSetup, this));
      gst_discoverer_start(discoverer_);
    }
  }

  DiscoverStream(media_url, gst_url);

  return true;

}

bool GstEngine::Play(const bool pause, const quint64 offset_nanosec) {

  if (!current_pipeline_) {
    return false;
  }

  // The pipeline is kept when the next track has the same URL, like for another section of the same file, it can be buffering then, and playback continues when buffering finished.
  // Not when it was paused, but the pipeline is not paused yet, playback is then started like when it's paused.
  const bool playing = (current_pipeline_->state() == GST_STATE_PLAYING && !current_pipeline_->pause_pending()) || (current_pipeline_->is_buffering() && current_pipeline_->play_pending());

  // While the pipeline is reset for a seek, the state can still be PLAYING from before the reset, so the request is applied by the pipeline after the reset, otherwise the state from before the seek is restored over it, like over a request to start paused.
  // Also an offset, like the start of a CUE section of the next track, the seek of the engine can wait for the seek delay, and the pipeline then resumes playback before the offset.
  if (playing && !current_pipeline_->seek_reset_pending()) {
    if (offset_nanosec != 0 || beginning_offset_nanosec_ != 0) {
      // The completion of an older request to play is replaced by this.
      ++play_request_id_;
      Seek(offset_nanosec);
      PlayDone(GST_STATE_CHANGE_SUCCESS, false, current_pipeline_->id(), true);
    }
    return true;
  }

  // A seek which waits for the seek delay is older than this request, which starts from its own offset, otherwise it replaces that offset when the delay elapsed, like during a seek reset.
  // Also when this request is delayed for an exclusive pipeline, a seek while it is delayed changes the offset it starts from instead.
  waiting_to_seek_ = false;

  if (OldExclusivePipelineActive()) {
    qLog(Debug) << "Delaying play because a exclusive pipeline is already active...";
    delayed_state_ = pause ? State::Paused : State::Playing;
    delayed_state_pause_ = pause;
    delayed_state_offset_nanosec_ = offset_nanosec;
    // Report the state it will start in, so the player and playback controls show it, and pausing or unpausing changes it.
    Q_EMIT StateChanged(delayed_state_);
    return true;
  }

  if (fadeout_pause_pipeline_) {
    StopFadeoutPause();
  }

  delayed_state_ = State::Empty;
  delayed_state_pause_ = false;
  delayed_state_offset_nanosec_ = 0;

  // An older request to play on the same pipeline is replaced by this, its state change can finish after this one, like when this one is deferred while the next uri is reset.
  const int play_request_id = ++play_request_id_;
  // A pause or unpause before the state change finished, like while a deferred request waits for the next uri to be reset, already reported the newer state.
  const int pause_request_id = pause_request_id_;
  QFutureWatcher<GstStateChangeReturn> *watcher = new QFutureWatcher<GstStateChangeReturn>(this);
  const int pipeline_id = current_pipeline_->id();
  QObject::connect(watcher, &QFutureWatcher<GstStateChangeReturn>::finished, this, [this, watcher, pipeline_id, pause, play_request_id, pause_request_id]() {
    const GstStateChangeReturn ret = watcher->result();
    watcher->deleteLater();
    if (play_request_id != play_request_id_) {
      qLog(Debug) << "Not reporting the state change of pipeline" << pipeline_id << "a newer request to play was made";
      return;
    }
    PlayDone(ret, pause, pipeline_id, pause_request_id == pause_request_id_);
  });
  QFuture<GstStateChangeReturn> future = current_pipeline_->Play(pause, beginning_offset_nanosec_ + offset_nanosec);
  watcher->setFuture(future);

  return true;

}

void GstEngine::Stop(const bool stop_after) {

  // A paused track is silent, fading it out only keeps the audio device open.
  const bool fadeout = fadeout_enabled_ && !stop_after && !IsPausedWithoutFading();

  StopTimers();

  delayed_state_ = State::Empty;
  delayed_state_pause_ = false;
  delayed_state_offset_nanosec_ = 0;

  media_url_.clear();
  stream_url_.clear();  // To ensure we return Empty from state()
  beginning_offset_nanosec_ = 0;
  end_offset_nanosec_ = 0;

  // Check if we started a fade out. If it isn't finished yet and the user pressed stop, we cancel the fader and just stop the playback.
  if (fadeout_pause_pipeline_) {
    StopFadeoutPause();
  }
  // The pipeline is removed, so the next pipeline isn't faded in when it's unpaused.
  has_faded_out_to_pause_ = false;

  if (current_pipeline_) {
    if (fadeout && current_pipeline_->fading_enabled() && !AnyExclusivePipelineActive()) {
      GstEnginePipelinePtr old_pipeline = current_pipeline_;
      current_pipeline_ = GstEnginePipelinePtr();
      StartFadeout(old_pipeline);
    }
    else {
      GstEnginePipelinePtr old_pipeline = current_pipeline_;
      current_pipeline_ = GstEnginePipelinePtr();
      FinishPipeline(old_pipeline);
    }
  }

  BufferingFinished();

  Q_EMIT StateChanged(State::Empty);

}

// Also while buffering, like after a seek, playback is then held when buffering finished.
void GstEngine::Pause() {

  if (!current_pipeline_) return;

  // Playback is waiting for an exclusive pipeline to finish, so start it paused instead, and keep the offset, also when it was already going to start paused.
  if (delayed_state_ == State::Playing || delayed_state_ == State::Paused) {
    const bool changed = delayed_state_ != State::Paused;
    delayed_state_ = State::Paused;
    delayed_state_pause_ = true;
    ++pause_request_id_;
    if (changed) {
      Q_EMIT StateChanged(State::Paused);
    }
    return;
  }

  delayed_state_ = State::Empty;
  delayed_state_pause_ = false;
  delayed_state_offset_nanosec_ = 0;

  if (fadeout_pause_pipeline_) {
    return;
  }

  // Already paused while playback was waiting to start.
  if (current_pipeline_->paused_before_playing()) {
    return;
  }

  // Playback is waiting for the pipeline to preroll, the audio device to warm up or buffering to finish, so hold it, otherwise it starts playing when it is ready.
  if (current_pipeline_->state() != GST_STATE_PLAYING && current_pipeline_->play_pending()) {
    current_pipeline_->PauseBeforePlaying();
    FinishFadeouts();
    ++pause_request_id_;
    Q_EMIT StateChanged(State::Paused);
    StopTimers();
    return;
  }

  // Not when it was already paused, but the pipeline is not paused yet, otherwise it's faded out again.
  if (current_pipeline_->state() == GST_STATE_PLAYING && !current_pipeline_->pause_pending()) {
    ++pause_request_id_;
    // Buffering already pauses the pipeline, so there is nothing to fade out.
    if (fadeout_pause_enabled_ && current_pipeline_->fading_enabled() && !current_pipeline_->is_buffering() && !AnyExclusivePipelineActive()) {
      StartFadeoutPause();
    }
    else {
      current_pipeline_->SetState(GST_STATE_PAUSED);
      FinishFadeouts();
    }
    Q_EMIT StateChanged(State::Paused);
    StopTimers();
  }

}

void GstEngine::Unpause() {

  if (!current_pipeline_) return;

  // Playback is waiting for an exclusive pipeline to finish, so start it playing instead of paused.
  if (delayed_state_ == State::Paused) {
    delayed_state_ = State::Playing;
    delayed_state_pause_ = false;
    ++pause_request_id_;
    Q_EMIT StateChanged(State::Playing);
    return;
  }

  // Still fading out to pause, so fade in again from the current volume.
  if (current_pipeline_ == fadeout_pause_pipeline_) {
    StopFadeoutPause();
    has_faded_out_to_pause_ = false;
    current_pipeline_->StartFader(fadeout_pause_duration_nanosec_, QTimeLine::Forward, QEasingCurve::Linear, false);
    ++pause_request_id_;
    Q_EMIT StateChanged(State::Playing);
    StartTimers();
    return;
  }

  // Paused while playback was waiting to start, so let it start.
  if (current_pipeline_->paused_before_playing()) {
    current_pipeline_->UnpauseBeforePlaying();
    ++pause_request_id_;
    Q_EMIT StateChanged(State::Playing);
    StartTimers();
    return;
  }

  // Also when paused during a seek reset, the pipeline then starts playback after the reset.
  // Also when the pipeline is not paused yet, the state changes are applied in order.
  if (current_pipeline_->state() == GST_STATE_PAUSED || current_pipeline_->paused_during_seek_reset() || current_pipeline_->pause_pending()) {

    // Check if we faded out last time. If yes, fade in no matter what the settings say.
    // If we pause with fadeout, deactivate fadeout and resume playback, the player would be muted if not faded in.
    if (has_faded_out_to_pause_ && !AnyExclusivePipelineActive()) {
      QObject::disconnect(&*current_pipeline_, &GstEnginePipeline::FaderFinished, nullptr, nullptr);
      current_pipeline_->StartFader(fadeout_pause_duration_nanosec_, QTimeLine::Forward, QEasingCurve::Linear, false);
      has_faded_out_to_pause_ = false;
    }

    current_pipeline_->SetState(GST_STATE_PLAYING);
    ++pause_request_id_;

    Q_EMIT StateChanged(State::Playing);

    StartTimers();
  }

}

void GstEngine::Seek(const quint64 offset_nanosec) {

  if (!current_pipeline_) return;

  // Playback is waiting for an exclusive pipeline to finish, so it starts from this position, the seek is newer than the offset playback was requested from.
  if (delayed_state_ == State::Playing || delayed_state_ == State::Paused) {
    delayed_state_offset_nanosec_ = offset_nanosec;
    return;
  }

  seek_pos_ = beginning_offset_nanosec_ + offset_nanosec;
  seek_pipeline_id_ = current_pipeline_->id();
  seek_track_changes_ = current_pipeline_->track_changes();
  waiting_to_seek_ = true;

  if (!seek_timer_->isActive()) {
    SeekNow();
    seek_timer_->start();  // Stop us from seeking again for a little while
  }

}

void GstEngine::SetVolumeSW(const uint volume) {

  if (current_pipeline_) current_pipeline_->SetVolume(volume);

  // The previous track is still heard while it fades out.
  for (const GstEnginePipelinePtr &pipeline : std::as_const(fadeout_pipelines_)) {
    pipeline->SetVolume(volume);
  }

}

void GstEngine::SetMuteSW(const bool mute) {

  if (current_pipeline_) current_pipeline_->SetMute(mute);

  // The previous track is still heard while it fades out.
  for (const GstEnginePipelinePtr &pipeline : std::as_const(fadeout_pipelines_)) {
    pipeline->SetMute(mute);
  }

}

qint64 GstEngine::position_nanosec() const {

  if (!current_pipeline_) return 0;

  const qint64 result = current_pipeline_->position() - static_cast<qint64>(beginning_offset_nanosec_);
  return std::max(0LL, result);

}

qint64 GstEngine::length_nanosec() const {

  if (!current_pipeline_) return 0;

  const qint64 result = end_offset_nanosec_ - static_cast<qint64>(beginning_offset_nanosec_);

  if (result > 0) {
    return result;
  }
  else {
    // Get the length from the pipeline if we don't know.
    return current_pipeline_->length();
  }

}

// The buffers are received before the audio device plays them, so a buffer is used when it's heard.
// The scope is silent until the first buffer of a new pipeline is heard, otherwise the end of the previous track would be shown until then.
const EngineBase::Scope &GstEngine::scope(const int chunk_length) {

  const int pipeline_id = current_pipeline_ ? current_pipeline_->id() : -1;
  if (pipeline_id != scope_pipeline_id_) {
    scope_pipeline_id_ = pipeline_id;
    if (latest_buffer_) {
      gst_buffer_unref(latest_buffer_);
      latest_buffer_ = nullptr;
    }
    buffer_format_.clear();
    have_new_buffer_ = false;
    std::fill(scope_.begin(), scope_.end(), static_cast<Scope::value_type>(0));
  }

  if (!scope_buffers_.isEmpty() && pipeline_id != scope_buffers_.constFirst().pipeline_id) {
    ClearScopeBuffers();
  }

  GstClockTime played_nanosec = 0;
  if (!scope_buffers_.isEmpty()) {
    const GstClockTime running_time = current_pipeline_->RunningTime();
    RemovePlayedScopeBuffers(running_time);
    if (IsScopeBufferDue(scope_buffers_.constFirst(), running_time)) {
      const ScopeBuffer scope_buffer = scope_buffers_.takeFirst();
      if (latest_buffer_) {
        gst_buffer_unref(latest_buffer_);
      }
      latest_buffer_ = scope_buffer.buffer;
      buffer_format_ = scope_buffer.format;
      have_new_buffer_ = true;
      if (GST_CLOCK_TIME_IS_VALID(running_time) && GST_CLOCK_TIME_IS_VALID(scope_buffer.running_time)) {
        played_nanosec = running_time - scope_buffer.running_time;
      }
    }
  }

  // The new buffer could have a different size
  if (have_new_buffer_) {
    if (latest_buffer_) {
      scope_chunks_ = ceil((static_cast<double>(GST_BUFFER_DURATION(latest_buffer_) / static_cast<double>(chunk_length * kNsecPerMsec))));
    }

    // if the buffer is shorter than the chunk length
    if (scope_chunks_ <= 0) {
      scope_chunks_ = 1;
    }

    // Start with the part of the buffer which is heard now.
    scope_chunk_ = static_cast<int>(std::min(played_nanosec / static_cast<GstClockTime>(std::max(chunk_length, 1) * kNsecPerMsec), static_cast<GstClockTime>(scope_chunks_ - 1)));
    have_new_buffer_ = false;
  }

  if (latest_buffer_) {
    UpdateScope(chunk_length);
  }

  return scope_;

}

EngineBase::OutputDetailsList GstEngine::GetOutputsList() const {

  OutputDetailsList outputs;

  GstRegistry *registry = gst_registry_get();
  GList *const features = gst_registry_get_feature_list(registry, GST_TYPE_ELEMENT_FACTORY);
  for (GList *future = features; future; future = g_list_next(future)) {
    GstElementFactory *factory = GST_ELEMENT_FACTORY(future->data);
    const QString metadata = QString::fromUtf8(gst_element_factory_get_metadata(factory, GST_ELEMENT_METADATA_KLASS));
    const QString name = QString::fromUtf8(gst_plugin_feature_get_name(future->data));
    const QStringList classes = metadata.split(u'/');
    if (classes.contains("Audio"_L1, Qt::CaseInsensitive) && (classes.contains("Sink"_L1, Qt::CaseInsensitive) || (classes.contains("Source"_L1, Qt::CaseInsensitive) && name.contains("sink"_L1)))) {
      QString description = QString::fromUtf8(gst_element_factory_get_metadata(factory, GST_ELEMENT_METADATA_DESCRIPTION));
      if (name == QLatin1String(kWASAPI2Sink) && description == "Stream audio to an audio capture device through WASAPI"_L1) {
        description.append(u'2');
      }
      else if (name == "pipewiresink"_L1 && description == "Send video to PipeWire"_L1) {
        description = "Send audio to PipeWire"_L1;
      }
      OutputDetails output;
      output.name = name;
      output.description = description;
      if (output.name == QLatin1String(kAutoSink)) output.iconname = "soundcard"_L1;
      else if (output.name == QLatin1String(kALSASink) || output.name == QLatin1String(kOSS4Sink)) output.iconname = "alsa"_L1;
      else if (output.name == QLatin1String(kJackAudioSink)) output.iconname = "jack"_L1;
      else if (output.name == QLatin1String(kPulseSink)) output.iconname = "pulseaudio"_L1;
      else if (output.name == QLatin1String(kA2DPSink) || output.name == QLatin1String(kAVDTPSink)) output.iconname = "bluetooth"_L1;
      else output.iconname = "soundcard"_L1;
      outputs << output;
    }
  }

  gst_plugin_feature_list_free(features);

  return outputs;

}

bool GstEngine::ValidOutput(const QString &output) {

  const OutputDetailsList output_details = GetOutputsList();
  return std::any_of(output_details.begin(), output_details.end(), [output](const OutputDetails &output_detail) { return output_detail.name == output; });

}

bool GstEngine::CustomDeviceSupport(const QString &output) const {
  return output == QLatin1String(kALSASink) || output == QLatin1String(kOpenALSASink) || output == QLatin1String(kOSSSink) || output == QLatin1String(kOSS4Sink) || output == QLatin1String(kPulseSink) || output == QLatin1String(kA2DPSink) || output == QLatin1String(kAVDTPSink) || output == QLatin1String(kJackAudioSink);
}

bool GstEngine::ALSADeviceSupport(const QString &output) const {
  return output == QLatin1String(kALSASink);
}

bool GstEngine::ExclusiveModeSupport(const QString &output) const {
  return output == QLatin1String(kWASAPISink) || output == QLatin1String(kWASAPI2Sink);
}

bool GstEngine::FadingSupport(const QString &output) const {
  // ASIO drivers usually only allow one stream at a time, so fading between two pipelines doesn't work, and fading on a single pipeline breaks bit-perfect output.
  return output != QLatin1String(kASIOSink);
}

void GstEngine::ReloadSettings() {

#ifdef HAVE_SPOTIFY
  const QString old_spotify_access_token = spotify_access_token_;
  const SpotifySettings::Bitrate old_spotify_bitrate = spotify_bitrate_;
#endif

  EngineBase::ReloadSettings();

  if (output_.isEmpty()) output_ = QLatin1String(kAutoSink);

#ifdef HAVE_SPOTIFY
  if (current_pipeline_ && old_spotify_access_token != spotify_access_token_) {
    current_pipeline_->set_spotify_access_token(spotify_access_token_);
  }
  // Applies to the next track, the bitrate can't be changed for the track that is playing.
  if (current_pipeline_ && old_spotify_bitrate != spotify_bitrate_) {
    current_pipeline_->set_spotify_bitrate(spotify_bitrate_);
  }
#endif

}

void GstEngine::ConsumeBuffer(GstBuffer *buffer, const int pipeline_id, const QString &format, const quint64 running_time) {

  // Schedule this to run in the GUI thread.  The buffer gets added to the queue and unreffed by UpdateScope.
  if (!QMetaObject::invokeMethod(this, "AddBufferToScope", Q_ARG(GstBuffer*, buffer), Q_ARG(int, pipeline_id), Q_ARG(QString, format), Q_ARG(quint64, running_time))) {
    qLog(Warning) << "Failed to invoke AddBufferToScope on GstEngine";
    gst_buffer_unref(buffer);
  }

}

void GstEngine::SetStereoBalancerEnabled(const bool enabled) {

  stereo_balancer_enabled_ = enabled;
  if (current_pipeline_) current_pipeline_->set_stereo_balancer_enabled(enabled);

  // The previous track is still heard while it fades out.
  for (const GstEnginePipelinePtr &pipeline : std::as_const(fadeout_pipelines_)) {
    pipeline->set_stereo_balancer_enabled(enabled);
  }

}

// Set Stereo balance, range -1.0f..1.0f
void GstEngine::SetStereoBalance(const float value) {

  stereo_balance_ = value;
  if (current_pipeline_) current_pipeline_->SetStereoBalance(value);

  // The previous track is still heard while it fades out.
  for (const GstEnginePipelinePtr &pipeline : std::as_const(fadeout_pipelines_)) {
    pipeline->SetStereoBalance(value);
  }

}

void GstEngine::SetEqualizerEnabled(const bool enabled) {

  equalizer_enabled_ = enabled;
  if (current_pipeline_) current_pipeline_->set_equalizer_enabled(enabled);

  // The previous track is still heard while it fades out.
  for (const GstEnginePipelinePtr &pipeline : std::as_const(fadeout_pipelines_)) {
    pipeline->set_equalizer_enabled(enabled);
  }

}

// Set equalizer preamp and gains, range -100..100. Gains are 10 values.
void GstEngine::SetEqualizerParameters(const int preamp, const QList<int> &band_gains) {

  equalizer_preamp_ = preamp;
  equalizer_gains_ = band_gains;

  if (current_pipeline_) current_pipeline_->SetEqualizerParams(preamp, band_gains);

  // The previous track is still heard while it fades out.
  for (const GstEnginePipelinePtr &pipeline : std::as_const(fadeout_pipelines_)) {
    pipeline->SetEqualizerParams(preamp, band_gains);
  }

}

void GstEngine::AddBufferConsumer(GstBufferConsumer *consumer) {

  buffer_consumers_ << consumer;
  if (current_pipeline_) current_pipeline_->AddBufferConsumer(consumer);

}

void GstEngine::RemoveBufferConsumer(GstBufferConsumer *consumer) {

  buffer_consumers_.removeAll(consumer);
  if (current_pipeline_) current_pipeline_->RemoveBufferConsumer(consumer);

}

void GstEngine::timerEvent(QTimerEvent *e) {

  if (e->timerId() != timer_id_ || !current_pipeline_) return;

  // Only if we know the length of the current stream...
  const qint64 current_length = length_nanosec();
  if (current_length <= 0) return;

  const qint64 remaining = current_length - position_nanosec();

  if (!about_to_end_emitted_) {
    const qint64 fudge = kTimerIntervalNanosec + 100 * kNsecPerMsec;  // Mmm fudge
    const qint64 gap = static_cast<qint64>(buffer_duration_nanosec_) + kPreloadGapNanosec;
    // Emit TrackAboutToEnd when we're a few seconds away from finishing
    if (remaining < gap + fudge) {
      qLog(Debug) << "Stream from URL" << Utilities::UrlForLog(media_url_) << "about to end in" << remaining / kNsecPerSec << "seconds. Fudge:" << fudge / kNsecPerMsec << "+" << "Gap:" << gap / kNsecPerMsec;
      EmitAboutToFinish();
    }
  }

  CheckAutoCrossfade(remaining);

}

// A short track is faded in and out for at most a third of its length each, otherwise it's faded out before it reached full volume.
qint64 GstEngine::CrossfadeDurationNanosec() const {

  const qint64 current_length = length_nanosec();
  return current_length > 0 ? std::min(fadeout_duration_nanosec_, current_length / 3) : fadeout_duration_nanosec_;

}

// The next track is started when the rest of the current track is as long as the fade, so it's faded out when it ends.
// The timer is too coarse for that, so it's restarted with the time which is left until then, a seek in the meantime is handled when it elapsed.
void GstEngine::CheckAutoCrossfade(const qint64 remaining_nanosec) {

  // Without fading the track would only be cut off, so it's played to the end.
  if (!autocrossfade_enabled_ || !current_pipeline_ || !current_pipeline_->fading_enabled() || current_pipeline_->exclusive_mode()) return;

  const qint64 crossfade_nanosec = remaining_nanosec - CrossfadeDurationNanosec();
  if (crossfade_nanosec > 0) {
    // Seeked back after it was due, but no track was started, like when there was no next track.
    auto_crossfade_due_emitted_ = false;
    // The position doesn't change while buffering, so the timer is not restarted too often.
    StartTimers(std::clamp(crossfade_nanosec, 10 * kNsecPerMsec, kTimerIntervalNanosec));
    return;
  }

  if (auto_crossfade_due_emitted_) return;

  StartTimers();
  EmitAutoCrossfadeDue();

}

// The pipeline is about to finish when the track is completely read, which is before it's played, and can also happen while paused, like after a seek near the end, or when starting paused there.
// So the crossfade is only due here when the length is not known, and the timer can't be used for it.
void GstEngine::PipelineAboutToFinish(const int pipeline_id) {

  if (!current_pipeline_ || current_pipeline_->id() != pipeline_id) {
    return;
  }

  EmitAboutToFinish();

  if (length_nanosec() <= 0 && state() == State::Playing) {
    CheckAutoCrossfade(0);
  }

}

void GstEngine::EndOfStreamReached(const int pipeline_id, const bool has_next_track) {

  if (!current_pipeline_ || current_pipeline_->id() != pipeline_id) {
    return;
  }

  if (!has_next_track) {
    GstEnginePipelinePtr old_pipeline = current_pipeline_;
    FinishPipeline(old_pipeline);
    current_pipeline_ = GstEnginePipelinePtr();
    BufferingFinished();
  }

  Q_EMIT TrackEnded();

}

void GstEngine::HandlePipelineError(const int pipeline_id, const int domain, const int error_code, const QString &message, const QString &debugstr) {

  qLog(Error) << "GStreamer error:" << domain << error_code << message;

  Q_EMIT Error(message);

  if (!debugstr.isEmpty()) {
    Q_EMIT Error(debugstr);
  }

  if (fadeout_pause_pipeline_ && pipeline_id == fadeout_pause_pipeline_->id()) {
    StopFadeoutPause();
  }

  if (current_pipeline_ && current_pipeline_->id() == pipeline_id) {

    GstEnginePipelinePtr pipeline = current_pipeline_;
    current_pipeline_ = GstEnginePipelinePtr();
    FinishPipeline(pipeline);

    BufferingFinished();
    Q_EMIT StateChanged(State::Error);

    if (
        (domain == static_cast<int>(GST_RESOURCE_ERROR) && (
          error_code == static_cast<int>(GST_RESOURCE_ERROR_NOT_FOUND) ||
          error_code == static_cast<int>(GST_RESOURCE_ERROR_OPEN_READ) ||
          error_code == static_cast<int>(GST_RESOURCE_ERROR_NOT_AUTHORIZED)
        ))
        || (domain == static_cast<int>(GST_CORE_ERROR) && error_code == static_cast<int>(GST_CORE_ERROR_MISSING_PLUGIN))
        || (domain == static_cast<int>(GST_STREAM_ERROR))
        ) {
       Q_EMIT InvalidSongRequested(stream_url_);
     }
    else {
      Q_EMIT FatalError();
    }
  }

  else if (fadeout_pipelines_.contains(pipeline_id)) {
    GstEnginePipelinePtr pipeline = fadeout_pipelines_.take(pipeline_id);
    FinishPipeline(pipeline);
  }

}

void GstEngine::NewMetaData(const int pipeline_id, const EngineMetadata &engine_metadata) {

  if (!current_pipeline_ || current_pipeline_->id() != pipeline_id) return;
  Q_EMIT MetaData(engine_metadata);

}

void GstEngine::AddBufferToScope(GstBuffer *buf, const int pipeline_id, const QString &format, const quint64 running_time) {

  if (!current_pipeline_ || current_pipeline_->id() != pipeline_id) {
    gst_buffer_unref(buf);
    return;
  }

  // The running time starts again after a seek, the buffers from before it are not played.
  if (!scope_buffers_.isEmpty() && (scope_buffers_.constLast().pipeline_id != pipeline_id || running_time <= scope_buffers_.constLast().running_time)) {
    ClearScopeBuffers();
  }

  scope_buffers_.append(ScopeBuffer{buf, pipeline_id, format, running_time});

  // The scope is not used while the analyzer is hidden, so the buffers are also removed here.
  RemovePlayedScopeBuffers(current_pipeline_->RunningTime());
  while (scope_buffers_.count() > 1 && scope_buffers_.constLast().running_time - scope_buffers_.constFirst().running_time > kMaxScopeBuffersNanosec) {
    gst_buffer_unref(scope_buffers_.takeFirst().buffer);
  }

}

// Without a running time it's not known when the buffer is heard, then it's used right away.
bool GstEngine::IsScopeBufferDue(const ScopeBuffer &scope_buffer, const GstClockTime running_time) {

  return !GST_CLOCK_TIME_IS_VALID(running_time) || !GST_CLOCK_TIME_IS_VALID(scope_buffer.running_time) || scope_buffer.running_time <= running_time;

}

// Keeps the buffer which is heard now, and the buffers after it.
void GstEngine::RemovePlayedScopeBuffers(const GstClockTime running_time) {

  while (scope_buffers_.count() > 1 && IsScopeBufferDue(scope_buffers_.at(1), running_time)) {
    gst_buffer_unref(scope_buffers_.takeFirst().buffer);
  }

}

void GstEngine::ClearScopeBuffers() {

  for (const ScopeBuffer &scope_buffer : std::as_const(scope_buffers_)) {
    gst_buffer_unref(scope_buffer.buffer);
  }
  scope_buffers_.clear();

}

void GstEngine::FadeoutFinished(const int pipeline_id) {

  if (!fadeout_pipelines_.contains(pipeline_id)) {
    return;
  }

  GstEnginePipelinePtr pipeline = fadeout_pipelines_.take(pipeline_id);

  FinishPipeline(pipeline);

}

// Stops the tracks which are still fading out, they are not resumed when playback is.
void GstEngine::FinishFadeouts() {

  const QList<GstEnginePipelinePtr> pipelines = fadeout_pipelines_.values();
  fadeout_pipelines_.clear();
  for (const GstEnginePipelinePtr &pipeline : pipelines) {
    FinishPipeline(pipeline);
  }

}

// The tracks which are still fading out are not stopped here, the end of their fade can still be in the buffer of the audio device, they are removed when their fade finished.
void GstEngine::FadeoutPauseFinished() {

  if (!fadeout_pause_pipeline_) return;

  fadeout_pause_pipeline_->SetState(GST_STATE_PAUSED);
  has_faded_out_to_pause_ = true;
  fadeout_pause_pipeline_ = GstEnginePipelinePtr();

}

void GstEngine::SeekNow() {

  if (!waiting_to_seek_) return;
  waiting_to_seek_ = false;

  if (!current_pipeline_) return;

  // The seek was for the previous track, when another track was loaded or the pipeline moved on to the next track while the seek was waiting.
  if (current_pipeline_->id() != seek_pipeline_id_ || current_pipeline_->track_changes() != seek_track_changes_) {
    qLog(Debug) << "Not seeking, the track changed since the seek was requested";
    return;
  }

  // The pipeline checks the track again, it can move on to the next section of a multipart file on the streaming thread.
  if (!current_pipeline_->Seek(static_cast<qint64>(seek_pos_), seek_track_changes_)) {
    qLog(Warning) << "Seek failed";
  }

}

void GstEngine::PlayDone(const GstStateChangeReturn state_change_return, const bool pause, const int pipeline_id, const bool report_state) {

  if (!current_pipeline_ || pipeline_id != current_pipeline_->id()) {
    return;
  }

  if (state_change_return == GST_STATE_CHANGE_FAILURE) {
    // Don't tear the pipeline down or emit anything here: GStreamer guarantees that an element which fails a state change also posts a GST_MESSAGE_ERROR on the bus explaining why, and that message is still on its way to ErrorMessageReceived()/HandlePipelineError() via the normal bus watch.
    // Leaving current_pipeline_ (and its signal connections) untouched means that when it arrives, HandlePipelineError() finds current_pipeline_->id() == pipeline_id and does the full, correct job - FinishPipeline(), StateChanged(Error), InvalidSongRequested()/FatalError() - using the real GStreamer error text instead of a generic one synthesized here, and without racing FinishPipeline()'s QObject::disconnect() against that still-pending bus message.
    qLog(Warning) << "Could not set pipeline" << pipeline_id << "to" << (pause ? "Paused" : "Playing") << "- waiting for the GStreamer error message";
    return;
  }

  // A pause or unpause after the request to play already reported the state, and started or stopped the timers.
  if (report_state) {
    // Paused before the pipeline finished starting, so playback is held until unpaused, or still fading out to pause.
    const bool paused = pause || current_pipeline_->paused_before_playing() || current_pipeline_ == fadeout_pause_pipeline_;

    if (!paused) {
      StartTimers();
    }

    Q_EMIT StateChanged(paused ? State::Paused : State::Playing);
  }

  // We've successfully started playing a media stream with this URL
  Q_EMIT ValidSongRequested(stream_url_);

}

void GstEngine::BufferingStarted() {

  if (buffering_task_id_ != -1) {
    task_manager_->SetTaskFinished(buffering_task_id_);
  }

  buffering_task_id_ = task_manager_->StartTask(tr("Buffering"));
  task_manager_->SetTaskProgress(buffering_task_id_, 0, 100);

}

void GstEngine::BufferingProgress(const int percent) {
  task_manager_->SetTaskProgress(buffering_task_id_, static_cast<quint64>(percent), 100UL);
}

void GstEngine::BufferingFinished() {

  if (buffering_task_id_ != -1) {
    task_manager_->SetTaskFinished(buffering_task_id_);
    buffering_task_id_ = -1;
  }

}

GstUrl GstEngine::FixupUrl(const QUrl &url) {

  GstUrl gst_url;

  if (url.scheme() == "cdda"_L1) {
    QString str;
    if (url.path().isEmpty()) {
      str = url.toString();
      str.remove(str.lastIndexOf(u'a'), 1);
    }
    else {
      // Currently, Gstreamer can't handle input CD devices inside cdda URL.
      // So we handle them ourselves: we extract the track number and re-create a URL with only cdda:// + the track number (which can be handled by Gstreamer).
      // We keep the device in mind, and we will set it later using SourceSetupCallback
      QStringList path = url.path().split(u'/');
      str = QStringLiteral("cdda://%1").arg(path.takeLast());
      gst_url.source_device = Utilities::CDDADeviceFromUrlPath(path.join(u'/'));
    }
    gst_url.url = str.toUtf8();
  }
  else {
    gst_url.url = Utilities::UrlForGStreamer(url);
  }

  return gst_url;

}

void GstEngine::StartFadeout(GstEnginePipelinePtr pipeline) {

  if (fadeout_pipelines_.contains(pipeline->id())) {
    return;
  }

  QObject::disconnect(&*pipeline, &GstEnginePipeline::FaderFinished, this, &GstEngine::FadeoutPauseFinished);
  QObject::disconnect(&*pipeline, &GstEnginePipeline::EndOfStreamReached, this, &GstEngine::EndOfStreamReached);
  QObject::disconnect(&*pipeline, &GstEnginePipeline::MetadataFound, this, &GstEngine::NewMetaData);
  QObject::disconnect(&*pipeline, &GstEnginePipeline::BufferingStarted, this, &GstEngine::BufferingStarted);
  QObject::disconnect(&*pipeline, &GstEnginePipeline::BufferingProgress, this, &GstEngine::BufferingProgress);
  QObject::disconnect(&*pipeline, &GstEnginePipeline::BufferingFinished, this, &GstEngine::BufferingFinished);
  QObject::disconnect(&*pipeline, &GstEnginePipeline::VolumeChanged, this, &EngineBase::UpdateVolume);
  QObject::disconnect(&*pipeline, &GstEnginePipeline::MuteChanged, this, &EngineBase::UpdateMute);
  QObject::disconnect(&*pipeline, &GstEnginePipeline::AboutToFinish, this, &GstEngine::PipelineAboutToFinish);

  fadeout_pipelines_.insert(pipeline->id(), pipeline);
  pipeline->RemoveAllBufferConsumers();

  // The fade is not longer than the rest of the track, otherwise the track ends before it's faded out.
  const qint64 remaining_nanosec = pipeline->remaining_nanosec();
  const qint64 duration_nanosec = remaining_nanosec > 0 ? std::min(fadeout_duration_nanosec_, remaining_nanosec) : fadeout_duration_nanosec_;
  pipeline->StartFader(duration_nanosec, QTimeLine::Backward, QEasingCurve::Linear, true);
  QObject::connect(&*pipeline, &GstEnginePipeline::FaderFinished, this, &GstEngine::FadeoutFinished);

}

// Not while it's still fading out to pause, the track is still heard then.
bool GstEngine::IsPausedWithoutFading() const {

  return current_pipeline_ && current_pipeline_ != fadeout_pause_pipeline_ && state() == State::Paused;

}

// Not when only silent tracks are left, they are removed a while after their fade finished.
bool GstEngine::IsFadingOut() const {

  return std::any_of(fadeout_pipelines_.constBegin(), fadeout_pipelines_.constEnd(), [](const GstEnginePipelinePtr &pipeline) { return pipeline->fader_active(); });

}

// The tracks which are still fading out, like the previous track of a crossfade, are faded out as fast as the current track, unless their fade is already faster.
void GstEngine::StartFadeoutPause() {

  if (!current_pipeline_ || fadeout_pipelines_.contains(current_pipeline_->id())) return;

  fadeout_pause_pipeline_ = current_pipeline_;
  QObject::connect(&*fadeout_pause_pipeline_, &GstEnginePipeline::FaderFinished, this, &GstEngine::FadeoutPauseFinished);
  fadeout_pause_pipeline_->StartFader(fadeout_pause_duration_nanosec_, QTimeLine::Backward, QEasingCurve::Linear, false);

  for (const GstEnginePipelinePtr &pipeline : std::as_const(fadeout_pipelines_)) {
    // Already silent, a new fade would start from full volume.
    if (!pipeline->fader_active()) continue;
    qint64 duration_nanosec = std::min(fadeout_pause_duration_nanosec_, fadeout_duration_nanosec_);
    const qint64 remaining_nanosec = pipeline->remaining_nanosec();
    if (remaining_nanosec > 0) {
      duration_nanosec = std::min(duration_nanosec, remaining_nanosec);
    }
    pipeline->StartFader(duration_nanosec, QTimeLine::Backward, QEasingCurve::Linear, true);
  }

}

void GstEngine::StopFadeoutPause() {

  if (!fadeout_pause_pipeline_) return;

  QObject::disconnect(&*fadeout_pause_pipeline_, &GstEnginePipeline::FaderFinished, this, &GstEngine::FadeoutPauseFinished);
  has_faded_out_to_pause_ = true;
  fadeout_pause_pipeline_ = GstEnginePipelinePtr();

}

void GstEngine::StartTimers(const qint64 interval_nanosec) {

  StopTimers();
  // Rounded up, so it doesn't elapse too early.
  timer_id_ = startTimer(static_cast<int>((interval_nanosec + kNsecPerMsec - 1) / kNsecPerMsec), interval_nanosec < kTimerIntervalNanosec ? Qt::PreciseTimer : Qt::CoarseTimer);

}

void GstEngine::StopTimers() {

  if (timer_id_ != -1) {
    killTimer(timer_id_);
    timer_id_ = -1;
  }

}

GstEnginePipelinePtr GstEngine::CreatePipeline() {

  GstEnginePipelinePtr pipeline = GstEnginePipelinePtr(new GstEnginePipeline);
  pipeline->set_output_device(output_, device_);
  pipeline->set_playbin3_enabled(playbin3_enabled_);
  pipeline->set_exclusive_mode(exclusive_mode_);
  pipeline->set_volume_enabled(volume_control_);
  pipeline->set_volume_exponential(volume_exponential_);
  pipeline->set_stereo_balancer_enabled(stereo_balancer_enabled_);
  pipeline->set_equalizer_enabled(equalizer_enabled_);
  pipeline->set_replaygain(rg_enabled_, rg_mode_, rg_preamp_, rg_fallbackgain_, rg_compression_);
  pipeline->set_ebur128_loudness_normalization(ebur128_loudness_normalization_, ebur128_compression_);
  pipeline->set_buffer_duration_nanosec(buffer_duration_nanosec_);
  pipeline->set_buffer_low_watermark(buffer_low_watermark_);
  pipeline->set_buffer_high_watermark(buffer_high_watermark_);
  // The audio device is already active when the current pipeline is playing, so the warm-up is skipped for starting playback, it is still used when the pipeline opens the device again, like after a seek reset.
  // Not when the current pipeline is only prerolled, like when paused, the device has been idle, and the output can be suspended, or it is still warming up, like for unpausing.
  // A pipeline which was only loaded, and not started, did not open the device.
  const bool device_open = current_pipeline_ && current_pipeline_->state() == GST_STATE_PLAYING;
  pipeline->set_device_warmup_duration_ms(device_open ? 0 : device_warmup_duration_ms_, device_warmup_duration_ms_);
  pipeline->set_proxy_settings(proxy_address_, proxy_authentication_, proxy_user_, proxy_pass_);
  pipeline->set_channels(channels_enabled_, channels_);
  pipeline->set_bs2b_enabled(bs2b_enabled_);
  pipeline->set_strict_ssl_enabled(strict_ssl_enabled_);
  pipeline->set_fading_enabled(FadingSupport(output_) && (fadeout_enabled_ || crossfade_enabled_ || autocrossfade_enabled_ || fadeout_pause_enabled_));

#ifdef HAVE_SPOTIFY
  pipeline->set_spotify_access_token(spotify_access_token_);
  pipeline->set_spotify_bitrate(spotify_bitrate_);
#endif

  pipeline->AddBufferConsumer(this);
  for (GstBufferConsumer *consumer : std::as_const(buffer_consumers_)) {
    pipeline->AddBufferConsumer(consumer);
  }

  QObject::connect(&*pipeline, &GstEnginePipeline::EndOfStreamReached, this, &GstEngine::EndOfStreamReached);
  QObject::connect(&*pipeline, &GstEnginePipeline::Error, this, &GstEngine::HandlePipelineError);
  QObject::connect(&*pipeline, &GstEnginePipeline::MetadataFound, this, &GstEngine::NewMetaData);
  QObject::connect(&*pipeline, &GstEnginePipeline::BufferingStarted, this, &GstEngine::BufferingStarted);
  QObject::connect(&*pipeline, &GstEnginePipeline::BufferingProgress, this, &GstEngine::BufferingProgress);
  QObject::connect(&*pipeline, &GstEnginePipeline::BufferingFinished, this, &GstEngine::BufferingFinished);
  QObject::connect(&*pipeline, &GstEnginePipeline::VolumeChanged, this, &EngineBase::UpdateVolume);
  QObject::connect(&*pipeline, &GstEnginePipeline::MuteChanged, this, &EngineBase::UpdateMute);
  QObject::connect(&*pipeline, &GstEnginePipeline::AboutToFinish, this, &GstEngine::PipelineAboutToFinish);

  return pipeline;

}

GstEnginePipelinePtr GstEngine::CreatePipeline(const QUrl &media_url, const QUrl &stream_url, const QByteArray &gst_url, const qint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const double ebur128_loudness_normalizing_gain_db) {

  GstEnginePipelinePtr ret = CreatePipeline();
  QString error;
  if (!ret->InitFromUrl(media_url, stream_url, gst_url, beginning_offset_nanosec, end_offset_nanosec, ebur128_loudness_normalizing_gain_db, error)) {
    ret.reset();
    Q_EMIT Error(error);
    Q_EMIT StateChanged(State::Error);
    Q_EMIT FatalError();
  }

  return ret;

}

void GstEngine::FinishPipeline(GstEnginePipelinePtr pipeline) {

  const int pipeline_id = pipeline->id();

  QObject::disconnect(&*pipeline, nullptr, this, nullptr);

  if (pipeline->Finish()) {
    PipelineFinished(pipeline_id);
  }
  else if (!old_pipelines_.contains(pipeline->id())) {
    old_pipelines_.insert(pipeline_id, pipeline);
    QObject::connect(&*pipeline, &GstEnginePipeline::Finished, this, [this, pipeline_id]() {
      PipelineFinished(pipeline_id);
    });
  }

}

void GstEngine::PipelineFinished(const int pipeline_id) {

  qLog(Debug) << "Pipeline" << pipeline_id << "finished";

  if (old_pipelines_.contains(pipeline_id)) {
    GstEnginePipelinePtr pipeline = old_pipelines_.value(pipeline_id);
    old_pipelines_.remove(pipeline_id);
    if (pipeline == fadeout_pause_pipeline_) {
      StopFadeoutPause();
    }
  }

  qLog(Debug) << (current_pipeline_ ? 1 : 0) + old_pipelines_.count() << "pipelines are active";

  // A pipeline which is still fading out, like the previous track of a crossfade, is still playing, the application waits for this when it exits.
  if (!current_pipeline_ && old_pipelines_.isEmpty() && fadeout_pipelines_.isEmpty()) {
    Q_EMIT Finished();
  }

  if (current_pipeline_ && old_pipelines_.isEmpty() && delayed_state_ != State::Empty) {
    // The pipeline was not started yet, so a delayed paused start is started paused, Pause() does nothing for a pipeline which is not playing.
    const bool pause = delayed_state_ == State::Paused || delayed_state_pause_;
    const quint64 offset_nanosec = delayed_state_offset_nanosec_;
    delayed_state_ = State::Empty;
    delayed_state_pause_ = false;
    delayed_state_offset_nanosec_ = 0;
    Play(pause, offset_nanosec);
  }

}

void GstEngine::UpdateScope(const int chunk_length) {

  using sample_type = EngineBase::Scope::value_type;

  // Prevent dbz or invalid chunk size
  if (!GST_CLOCK_TIME_IS_VALID(GST_BUFFER_DURATION(latest_buffer_))) return;
  if (GST_BUFFER_DURATION(latest_buffer_) == 0) return;

  GstMapInfo map;
  if (!gst_buffer_map(latest_buffer_, &map, GST_MAP_READ)) {
    return;
  }

  // Determine where to split the buffer
  int chunk_density = static_cast<int>((map.size * kNsecPerMsec) / GST_BUFFER_DURATION(latest_buffer_));

  int chunk_size = chunk_length * chunk_density;

  // In case a buffer doesn't arrive in time
  if (scope_chunk_ >= scope_chunks_) {
    scope_chunk_ = 0;
    gst_buffer_unmap(latest_buffer_, &map);
    return;
  }

  const sample_type *source = reinterpret_cast<sample_type*>(map.data);
  sample_type *dest = scope_.data();

  // scope_chunks_ is derived from the buffer duration via ceil() while chunk_size is derived independently, so chunk_size * scope_chunk_ can exceed map.size.
  // Guard the offset so source never points past the mapped buffer (which would make the memcpy below read out of bounds).
  const size_t byte_offset = (chunk_size / sizeof(sample_type)) * static_cast<size_t>(scope_chunk_) * sizeof(sample_type);
  if (byte_offset >= map.size) {
    scope_chunk_ = 0;
    gst_buffer_unmap(latest_buffer_, &map);
    return;
  }
  source += byte_offset / sizeof(sample_type);

  // The scope is filled also when it's longer than the chunk, like with a low sample rate, but never read past the end of the buffer.
  const size_t scope_bytes = scope_.size() * sizeof(sample_type);
  size_t bytes = std::min(static_cast<size_t>(map.size - byte_offset), scope_bytes);

  scope_chunk_++;

  if (buffer_format_.startsWith("S16LE"_L1)) {
    memcpy(dest, source, bytes);
  }
  else {
    memset(dest, 0, bytes);
  }

  // The end of a buffer doesn't always fill the scope, so it continues with the buffers after it.
  if (byte_offset + bytes == map.size && buffer_format_.startsWith("S16LE"_L1)) {
    for (const ScopeBuffer &scope_buffer : std::as_const(scope_buffers_)) {
      GstMapInfo next_map;
      if (bytes >= scope_bytes || scope_buffer.format != buffer_format_ || !gst_buffer_map(scope_buffer.buffer, &next_map, GST_MAP_READ)) break;
      const size_t next_bytes = std::min(static_cast<size_t>(next_map.size), scope_bytes - bytes);
      memcpy(reinterpret_cast<unsigned char*>(dest) + bytes, next_map.data, next_bytes);
      bytes += next_bytes;
      gst_buffer_unmap(scope_buffer.buffer, &next_map);
    }
  }

  // The rest is cleared, otherwise it would keep the samples of the previous chunk.
  if (bytes < scope_bytes) {
    memset(reinterpret_cast<unsigned char*>(dest) + bytes, 0, scope_bytes - bytes);
  }

  gst_buffer_unmap(latest_buffer_, &map);

  if (scope_chunk_ == scope_chunks_) {
    gst_buffer_unref(latest_buffer_);
    latest_buffer_ = nullptr;
    buffer_format_.clear();
  }

}

// The settings are copied for DiscovererSourceSetup(), which is not always called from the thread of the engine.
void GstEngine::DiscoverStream(const QUrl &media_url, const GstUrl &gst_url) {

  if (!discoverer_ || media_url.scheme() == u"spotify"_s) return;

  {
    QMutexLocker locker(&mutex_discovery_source_);
    // A CD track can still be waiting to be discovered, so the device is kept for other streams.
    if (gst_url.url.startsWith("cdda:")) {
      discovery_source_device_ = gst_url.source_device;
    }
    discovery_strict_ssl_enabled_ = strict_ssl_enabled_;
    discovery_proxy_address_ = proxy_address_;
    discovery_proxy_authentication_ = proxy_authentication_;
    discovery_proxy_user_ = proxy_user_;
    discovery_proxy_pass_ = proxy_pass_;
  }

  if (!gst_discoverer_discover_uri_async(discoverer_, gst_url.url.constData())) {
    qLog(Error) << "Failed to start stream discovery for" << Utilities::UrlForLog(gst_url.url);
  }

}

// gst_discoverer_stop() holds the lock of the discoverer while it stops its pipeline.
// That waits for the thread reading the stream, which waits for the same lock when it adds or removes a pad, so it deadlocks when a stream is being discovered.
// The pipeline is stopped here first, without the lock.
// The state of the element which adds the pads is locked, so it's not started again when the discoverer continues with the next stream in the meantime.
// It's stopped after the rest of the pipeline, since it can be waiting for a full queue behind it, which is emptied when the pipeline is stopped.
void GstEngine::StopDiscoverer() {

  GstElement *decodebin = nullptr;
  {
    QMutexLocker locker(&mutex_discovery_source_);
    std::swap(decodebin, discovery_decodebin_);
  }

  if (decodebin) {
    gst_element_set_locked_state(decodebin, TRUE);
    GstObject *pipeline = gst_element_get_parent(decodebin);
    if (pipeline) {
      gst_element_set_state(GST_ELEMENT(pipeline), GST_STATE_READY);
      gst_object_unref(pipeline);
    }
    gst_element_set_state(decodebin, GST_STATE_NULL);
    gst_object_unref(decodebin);
  }

  gst_discoverer_stop(discoverer_);
  g_object_unref(discoverer_);
  discoverer_ = nullptr;

}

void GstEngine::DiscovererSourceSetup(GstDiscoverer *discoverer, GstElement *source, gpointer self) {

  Q_UNUSED(discoverer)

  GstEngine *instance = reinterpret_cast<GstEngine*>(self);

  QMutexLocker locker(&instance->mutex_discovery_source_);

  // The discoverer uses the same element for all streams, it's needed to stop the discoverer.
  if (!instance->discovery_decodebin_) {
    GstObject *parent = gst_element_get_parent(source);
    if (parent) {
      instance->discovery_decodebin_ = GST_ELEMENT(parent);
    }
  }

  GstEnginePipeline::SetSourceProperties(source, instance->discovery_source_device_, instance->discovery_strict_ssl_enabled_, instance->discovery_proxy_address_, instance->discovery_proxy_authentication_, instance->discovery_proxy_user_, instance->discovery_proxy_pass_);

}

void GstEngine::StreamDiscovered(GstDiscoverer *discoverer, GstDiscovererInfo *info, GError *error, gpointer self) {

  Q_UNUSED(discoverer)
  Q_UNUSED(error)

  // This is called from the thread running the GLib main loop, which is not always the thread of the engine.
  // Only the discovered info is read here, the pipelines are only used in StreamDiscoveredMetadata() in the thread of the engine.
  GstEngine *instance = reinterpret_cast<GstEngine*>(self);

  const QByteArray discovered_url = gst_discoverer_info_get_uri(info);

  // Also when discovery failed, like when the decoder for the video is missing.
  GList *video_streams = gst_discoverer_info_get_video_streams(info);
  if (video_streams) {
    gst_discoverer_stream_info_list_free(video_streams);
    QMetaObject::invokeMethod(instance, [instance, discovered_url]() {
      if (instance->current_pipeline_) {
        instance->current_pipeline_->RemoveNextUrlWithVideo(discovered_url);
      }
    }, Qt::AutoConnection);
  }

  GstDiscovererResult result = gst_discoverer_info_get_result(info);
  GList *audio_streams = gst_discoverer_info_get_audio_streams(info);

  // playbin stops the current track when the next URL has no audio.
  // Not when discovery failed for another reason, like a timeout, it's not known if there is audio then.
  if (!audio_streams && (result == GST_DISCOVERER_OK || result == GST_DISCOVERER_MISSING_PLUGINS)) {
    QMetaObject::invokeMethod(instance, [instance, discovered_url]() {
      if (instance->current_pipeline_) {
        instance->current_pipeline_->RemoveNextUrl(discovered_url);
      }
    }, Qt::AutoConnection);
  }

  if (result != GST_DISCOVERER_OK) {
    gst_discoverer_stream_info_list_free(audio_streams);
    const QString error_message = GSTdiscovererErrorMessage(result);
    qLog(Error) << QStringLiteral("Stream discovery for %1 failed: %2").arg(Utilities::UrlForLog(discovered_url), error_message);
    return;
  }

  if (!audio_streams) {
    qLog(Error) << "Could not detect an audio stream in" << Utilities::UrlForLog(discovered_url);
    return;
  }

  GstDiscovererStreamInfo *stream_info = reinterpret_cast<GstDiscovererStreamInfo*>(g_list_first(audio_streams)->data);

  EngineMetadata engine_metadata;
  engine_metadata.samplerate = static_cast<int>(gst_discoverer_audio_info_get_sample_rate(GST_DISCOVERER_AUDIO_INFO(stream_info)));
  engine_metadata.bitdepth = static_cast<int>(gst_discoverer_audio_info_get_depth(GST_DISCOVERER_AUDIO_INFO(stream_info)));
  engine_metadata.bitrate = static_cast<int>(gst_discoverer_audio_info_get_bitrate(GST_DISCOVERER_AUDIO_INFO(stream_info)) / 1000);

  GstCaps *caps = gst_discoverer_stream_info_get_caps(stream_info);

  if (caps) {
    const guint caps_size = gst_caps_get_size(caps);
    for (guint i = 0; i < caps_size; ++i) {
      GstStructure *gst_structure = gst_caps_get_structure(caps, i);
      if (!gst_structure) continue;
      QString mimetype = QString::fromUtf8(gst_structure_get_name(gst_structure));
      if (!mimetype.isEmpty() && mimetype != "audio/mpeg"_L1) {
        engine_metadata.filetype = Song::FiletypeByMimetype(mimetype);
        if (engine_metadata.filetype == Song::FileType::Unknown) {
          qLog(Error) << "Unknown mimetype" << mimetype;
        }
      }
    }

    if (engine_metadata.filetype == Song::FileType::Unknown) {
      gchar *codec_description = gst_pb_utils_get_codec_description(caps);
      QString filetype_description = (codec_description ? QString::fromUtf8(codec_description) : QString());
      g_free(codec_description);
      if (!filetype_description.isEmpty()) {
        engine_metadata.filetype = Song::FiletypeByDescription(filetype_description);
        if (engine_metadata.filetype == Song::FileType::Unknown) {
          qLog(Error) << "Unknown filetype" << filetype_description;
        }
      }
    }

    gst_caps_unref(caps);
  }

  gst_discoverer_stream_info_list_free(audio_streams);

  // Called directly when already in the thread of the engine, otherwise queued.
  QMetaObject::invokeMethod(instance, [instance, discovered_url, engine_metadata]() { instance->StreamDiscoveredMetadata(discovered_url, engine_metadata); }, Qt::AutoConnection);

}

void GstEngine::StreamDiscoveredMetadata(const QByteArray &discovered_url, EngineMetadata engine_metadata) {

  if (!current_pipeline_) return;

  {
    // Hold both locks, in the same order as the pipeline, so the next URL can't become the current URL between checking them.
    QMutexLocker lock_url(current_pipeline_->mutex_url());
    QMutexLocker lock_next_url(current_pipeline_->mutex_next_url());
    if (discovered_url == current_pipeline_->gst_url()) {
      engine_metadata.type = EngineMetadata::Type::Current;
      engine_metadata.media_url = current_pipeline_->media_url();
      engine_metadata.stream_url = current_pipeline_->stream_url();
    }
    else if (discovered_url == current_pipeline_->next_gst_url()) {
      engine_metadata.type = EngineMetadata::Type::Next;
      engine_metadata.media_url = current_pipeline_->next_media_url();
      engine_metadata.stream_url = current_pipeline_->next_stream_url();
    }
    else {
      // The stream is not playing or queued anymore, the metadata would not belong to any song.
      return;
    }
  }

  qLog(Debug) << "Got stream info for" << Utilities::UrlForLog(discovered_url) + u':' << Song::TextForFiletype(engine_metadata.filetype);

  Q_EMIT MetaData(engine_metadata);

}

void GstEngine::StreamDiscoveryFinished(GstDiscoverer *discoverer, gpointer self) {
  Q_UNUSED(discoverer)
  Q_UNUSED(self)
}

QString GstEngine::GSTdiscovererErrorMessage(GstDiscovererResult result) {

  switch (result) {
    case GST_DISCOVERER_URI_INVALID:     return u"The URI is invalid"_s;
    case GST_DISCOVERER_TIMEOUT:         return u"The discovery timed-out"_s;
    case GST_DISCOVERER_BUSY:            return u"The discoverer was already discovering a file"_s;
    case GST_DISCOVERER_MISSING_PLUGINS: return u"Some plugins are missing for full discovery"_s;
    case GST_DISCOVERER_ERROR:
    default:                             return u"An error happened and the GError is set"_s;
  }

}

bool GstEngine::OldExclusivePipelineActive() const {

  if (current_pipeline_ && current_pipeline_->exclusive_mode() && (!fadeout_pipelines_.isEmpty() || !old_pipelines_.isEmpty())) {
    return true;
  }

  for (const GstEnginePipelinePtr &pipeline : std::as_const(fadeout_pipelines_)) {
    if (pipeline->exclusive_mode()) {
      return true;
    }
  }

  for (const GstEnginePipelinePtr &pipeline : std::as_const(old_pipelines_)) {
    if (pipeline->exclusive_mode()) {
      return true;
    }
  }

  return false;

}

bool GstEngine::IsFileInUse(const QString &filename) const {

  const auto uses_file = [&filename](const GstEnginePipelinePtr &pipeline) {
    QMutexLocker l(pipeline->mutex_url());
    const QUrl media_url = pipeline->media_url();
    return media_url.isLocalFile() && media_url.toLocalFile() == filename;
  };

  return (current_pipeline_ && uses_file(current_pipeline_)) ||
         std::any_of(fadeout_pipelines_.cbegin(), fadeout_pipelines_.cend(), uses_file) ||
         std::any_of(old_pipelines_.cbegin(), old_pipelines_.cend(), uses_file);

}

bool GstEngine::AnyExclusivePipelineActive() const {

  return (current_pipeline_ && current_pipeline_->exclusive_mode()) || OldExclusivePipelineActive();

}

#ifdef HAVE_SPOTIFY
void GstEngine::SetSpotifyAccessToken() {

  if (current_pipeline_) {
    current_pipeline_->set_spotify_access_token(spotify_access_token_);
  }

}
#endif  // HAVE_SPOTIFY
