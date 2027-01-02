/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QtGlobal>

#include <cstdint>
#include <cstring>
#include <cmath>
#include <mutex>
#include <algorithm>
#include <limits>

#include <glib.h>
#include <glib-object.h>
#include <gst/gst.h>
#include <gst/audio/audio.h>
#include <gst/audio/gstaudiodecoder.h>

#ifdef Q_OS_UNIX
#  include <pthread.h>
#endif
#ifdef Q_OS_WIN32
#  include <windows.h>
#endif

#include <QObject>
#include <QCoreApplication>
#include <QThread>
#include <QEvent>
#include <QtConcurrentRun>
#include <QThreadPool>
#include <QFuture>
#include <QFutureWatcher>
#include <QPromise>
#include <QMutex>
#include <QMutexLocker>
#include <QMetaType>
#include <QByteArray>
#include <QList>
#include <QVariant>
#include <QString>
#include <QUrl>
#include <QVersionNumber>
#include <QTimer>
#include <QTimeLine>
#include <QEasingCurve>
#include <QMetaObject>
#include <QUuid>
#include <QVersionNumber>

#include "constants/timeconstants.h"
#include "constants/equalizerconstants.h"
#include "constants/backendsettings.h"
#include "utilities/useragent.h"
#include "core/logging.h"
#include "core/signalchecker.h"
#include "utilities/urlutils.h"
#include "gstengine.h"
#include "gstenginepipeline.h"
#include "gstbusmessageevent.h"
#include "gstbufferconsumer.h"
#include "gstseekutils.h"
#include "streammetadataparser.h"

#ifdef Q_OS_MACOS
#  include "macosaudiodevicelister.h"
#endif

#ifdef HAVE_SPOTIFY
#  include "constants/spotifysettings.h"
#endif

using namespace std::chrono_literals;
using namespace Qt::Literals::StringLiterals;

#ifdef __clang__
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wunused-const-variable"
#endif

namespace {

constexpr int GST_PLAY_FLAG_VIDEO = 0x00000001;
constexpr int GST_PLAY_FLAG_AUDIO = 0x00000002;
constexpr int GST_PLAY_FLAG_TEXT = 0x00000004;
constexpr int GST_PLAY_FLAG_DOWNLOAD = 0x00000080;
constexpr int GST_PLAY_FLAG_BUFFERING = 0x00000100;
constexpr int GST_PLAY_FLAG_SOFT_VOLUME = 0x00000010;

constexpr int kGstStateTimeoutNanosecs = 10000000;
constexpr std::chrono::milliseconds kFaderFudgeMsec = 2000ms;
constexpr std::chrono::milliseconds kFaderTimeoutMsec = 3000ms;
constexpr qint64 kFadeoutPlayedMaxWaitMsec = 2000;
constexpr qint64 kFadeoutPlayedIntervalMsec = 10;
constexpr int kFaderUpdateIntervalMsec = 10;
constexpr quint64 kFaderBufferDurationMsec = 5;

// The maximum of the "volume" property of the volume element.
constexpr double kMaxVolume = 10.0;

constexpr int kEqBandCount = EqualizerConstants::kBandCount;

// When within this many seconds of track end during gapless playback, ignore buffering messages
constexpr int kIgnoreBufferingNearEndSeconds = 5;
constexpr int kMaxNextStreamWaitDelayMsec = 1000;
constexpr int kQueueEmptyCheckIntervalMsec = 50;
constexpr int kSectionEndToleranceMsec = 100;
constexpr int kAnalyzerSampleRate = 44100;

}  // namespace

#ifdef __clang__
#  pragma clang diagnostic pop
#endif

std::atomic<int> GstEnginePipeline::sId{1};

// Separate shared thread pool for manufactured-EOS pad sends (see SendEosWhenQueueIsEmpty()).
// These can block for as long as the current track takes to finish draining, so they must not share the per-pipeline state-change thread pool with gst_element_set_state() calls, which are expected to complete quickly and whose timely completion drives playback control (pause/stop/seek); sharing would let a long-blocked pad send starve state changes.
QThreadPool *GstEnginePipeline::shared_pad_send_threadpool() {

  // C++11 guarantees thread-safe initialization of static local variables
  static QThreadPool threadpool;
  static const auto init = []() {
    // Kept separate from the per-pipeline state-change thread pool: a pad send here can block for as long as the current track takes to drain, and must never be able to starve the (normally fast) state-change tasks.
    threadpool.setMaxThreadCount(2);
    return true;
  }();

  Q_UNUSED(init);

  return &threadpool;

}

GstEnginePipeline::GstEnginePipeline(QObject *parent)
    : QObject(parent),
      id_(sId++),
      playbin3_support_(false),
      volume_full_range_support_(false),
      playbin3_enabled_(true),
      exclusive_mode_(false),
      volume_enabled_(true),
      volume_exponential_(false),
      fading_enabled_(false),
      strict_ssl_enabled_(false),
      buffer_duration_nanosec_(BackendSettings::kDefaultBufferDuration * kNsecPerMsec),
      buffer_low_watermark_(BackendSettings::kDefaultBufferLowWatermark),
      buffer_high_watermark_(BackendSettings::kDefaultBufferHighWatermark),
      device_warmup_duration_ms_(BackendSettings::kDefaultDeviceWarmupDuration),
      device_warmup_reopen_duration_ms_(BackendSettings::kDefaultDeviceWarmupDuration),
      device_warmup_pending_(false),
      device_warmup_generation_(0),
      device_warmup_waiting_(false),
      device_warmup_elapsed_while_buffering_(false),
      device_warmup_after_seek_(false),
      pending_state_from_buffering_(false),
      seek_generation_(0),
      queued_seeks_(0),
      buffering_generation_(0),
      next_stream_wait_generation_(0),
      paused_before_playing_(false),
      play_held_(false),
      target_state_(GST_STATE_NULL),
      proxy_authentication_(false),
      channels_enabled_(false),
      channels_(0),
      bs2b_enabled_(false),
      stereo_balancer_enabled_(false),
      stereo_balance_(0.0F),
      eq_enabled_(false),
      eq_preamp_(0),
      rg_enabled_(false),
      rg_mode_(0),
      rg_preamp_(0.0),
      rg_fallbackgain_(0.0),
      rg_compression_(true),
      ebur128_loudness_normalization_(false),
      ebur128_compression_(true),
#ifdef HAVE_SPOTIFY
      spotify_bitrate_(SpotifySettings::kDefaultBitrate),
#endif
      raw_stream_artist_received_(false),
      raw_stream_album_received_(false),
      raw_stream_split_title_(false),
      ebur128_loudness_normalizing_gain_db_(0.0),
      next_ebur128_loudness_normalizing_gain_db_(0.0),
      beginning_offset_nanosec_(-1),
      end_offset_nanosec_(-1),
      next_beginning_offset_nanosec_(-1),
      next_end_offset_nanosec_(-1),
      ignore_next_seek_(false),
      track_changes_(0),
      ignore_tags_(false),
      pipeline_connected_(false),
      pipeline_active_(false),
      buffering_(false),
      current_state_(GST_STATE_NULL),
      pending_state_(GST_STATE_NULL),
      pending_seek_nanosec_(-1),
      pending_seek_track_changes_(-1),
      pending_seek_ready_previous_state_(GST_STATE_NULL),
      seek_reset_preroll_pending_(false),
      last_known_position_ns_(0),
      seek_base_time_(GST_CLOCK_TIME_NONE),
      next_uri_set_(false),
      next_uri_need_reset_(false),
      next_uri_reset_(false),
      next_uri_eos_manufactured_(false),
      section_ended_(false),
      volume_set_(false),
      volume_internal_(-1.0),
      volume_percent_(100),
      mute_set_(false),
      muted_(false),
      fader_active_(false),
      fader_running_(false),
      fader_use_fudge_timer_(false),
      fader_generation_(0),
      fader_timeout_interval_msec_(0),
      fader_volume_(1.0),
      fader_duration_nanosec_(0),
      fader_start_volume_(-1.0),
      applied_fader_volume_(1.0),
      fadeout_end_running_time_(GST_CLOCK_TIME_NONE),
      pipeline_(nullptr),
      audiobin_(nullptr),
      audiosink_(nullptr),
      audioqueue_(nullptr),
      volume_(nullptr),
      volume_sw_(nullptr),
      volume_fading_(nullptr),
      rgvolume_(nullptr),
      volume_ebur128_(nullptr),
      limiter_ebur128_(nullptr),
      audiopanorama_(nullptr),
      equalizer_(nullptr),
      equalizer_preamp_(nullptr),
      eventprobe_(nullptr),
      bufferprobe_(nullptr),
      logged_unsupported_analyzer_format_(false),
      about_to_finish_(false),
      about_to_finish_length_nanosec_(0),
      gapless_transition_(false),
      finish_requested_(false),
      finished_(false),
      bus_message_generation_(0),
      set_state_async_in_progress_(0),
      set_state_request_generation_(0),
      pending_seek_ready_state_request_generation_(0) {

  guint version_major = 0, version_minor = 0, version_micro = 0;
  gst_plugins_base_version(&version_major, &version_minor, &version_micro, nullptr);
  // The earlier 1.24 releases have races and deadlocks in playbin3, decodebin3, parsebin and urisourcebin, which were fixed up to 1.24.11, playback could stall during preroll.
  playbin3_support_ = QVersionNumber::compare(QVersionNumber(static_cast<int>(version_major), static_cast<int>(version_minor), static_cast<int>(version_micro)), QVersionNumber(1, 24, 11)) >= 0;
  volume_full_range_support_ = QVersionNumber::compare(QVersionNumber(static_cast<int>(version_major), static_cast<int>(version_minor)), QVersionNumber(1, 24)) >= 0;

  // A single thread, so gst_element_set_state() calls for this pipeline are always applied in the order they were requested.
  // Two of them running concurrently would let the pipeline settle in whichever state happened to be applied last rather than the one requested last.
  state_threadpool_.setMaxThreadCount(1);
  // Let idle threads expire sooner than the 30 second default: with one pool per pipeline, an idle thread per pipeline would otherwise be kept around for that long whenever several pipelines exist concurrently (the current one, a fadeout and any pipeline still on its way to NULL).
  state_threadpool_.setExpiryTimeout(2000);

  eq_band_gains_.reserve(kEqBandCount);
  for (int i = 0; i < kEqBandCount; ++i) eq_band_gains_ << 0;

}

GstEnginePipeline::~GstEnginePipeline() {

  DisconnectCallbacks();

  if (pipeline_) {

    // Wait for any ongoing state changes for this pipeline to complete before setting to NULL.
    // This prevents race conditions with async state transitions.
    // It is also what makes state_threadpool_ safe to hold as a member: each task captured the raw pipeline_ pointer that is unreffed below, and while ~QThreadPool() does block until its runnables have completed, it only runs after this destructor body has already unreffed the pipeline.
    // So the pool must be empty by the time we get there, and waiting on the futures here is what guarantees that.
    {
      // Copy futures to local list to avoid holding mutex during waitForFinished()
      QList<QFuture<GstStateChangeReturn>> futures_to_wait;
      {
        QMutexLocker locker(&mutex_pending_state_changes_);
        futures_to_wait = pending_state_changes_;
        pending_state_changes_.clear();
      }

      // Wait for all pending futures to complete
      for (QFuture<GstStateChangeReturn> &future : futures_to_wait) {
        future.waitForFinished();
      }
    }

    // Setting the pipeline to NULL flushes it, which releases any pad still blocked in a serialized event (e.g. a manufactured-EOS gst_pad_send_event() call from SendEosWhenQueueIsEmpty(), still running on a worker thread).
    // This must happen with pipeline_ still referenced/valid but before we wait for those pad-send futures below, otherwise waitForFinished() could block forever: nothing else would ever unblock that pad.
    gst_element_set_state(pipeline_, GST_STATE_NULL);

    // Now wait for any manufactured-EOS pad sends still running on a worker thread, since they act directly on audiobin_'s pad and must not race with tearing it down below.
    {
      QList<QFuture<gboolean>> futures_to_wait;
      {
        QMutexLocker locker(&mutex_pending_pad_send_events_);
        futures_to_wait = pending_pad_send_events_;
        pending_pad_send_events_.clear();
      }

      for (QFuture<gboolean> &future : futures_to_wait) {
        future.waitForFinished();
      }
    }

    GstElement *audiobin = nullptr;
    g_object_get(GST_OBJECT(pipeline_), "audio-sink", &audiobin, nullptr);

    gst_object_unref(GST_OBJECT(pipeline_));
    pipeline_ = nullptr;

    if (audiobin_ && audiobin_ != audiobin) {
      gst_object_unref(GST_OBJECT(audiobin_));
    }
    audiobin_ = nullptr;
    if (audiobin) {
      gst_object_unref(GST_OBJECT(audiobin));
    }
  }

  qLog(Debug) << "Pipeline" << id() << "deleted";

}

// The setters must be called before InitFromUrl().
void GstEnginePipeline::set_output_device(const QString &output, const QVariant &device) {

  output_ = output;
  device_ = device;

}

void GstEnginePipeline::set_playbin3_enabled(const bool playbin3_enabled) {
  playbin3_enabled_ = playbin3_enabled;
}

void GstEnginePipeline::set_exclusive_mode(const bool exclusive_mode) {
  exclusive_mode_ = exclusive_mode;
}

void GstEnginePipeline::set_volume_enabled(const bool enabled) {
  volume_enabled_ = enabled;
}

void GstEnginePipeline::set_volume_exponential(const bool enabled) {
  volume_exponential_ = enabled;
}

void GstEnginePipeline::set_stereo_balancer_enabled(const bool enabled) {

  stereo_balancer_enabled_ = enabled;
  if (!enabled) stereo_balance_ = 0.0F;
  if (pipeline_) UpdateStereoBalance();

}

void GstEnginePipeline::set_equalizer_enabled(const bool enabled) {
  eq_enabled_ = enabled;
  if (pipeline_) UpdateEqualizer();
}

void GstEnginePipeline::set_replaygain(const bool enabled, const int mode, const double preamp, const double fallbackgain, const bool compression) {

  rg_enabled_ = enabled;
  rg_mode_ = mode;
  rg_preamp_ = preamp;
  rg_fallbackgain_ = fallbackgain;
  rg_compression_ = compression;

}

void GstEnginePipeline::set_ebur128_loudness_normalization(const bool enabled, const bool compression) {

  ebur128_loudness_normalization_ = enabled;
  ebur128_compression_ = compression;

}

void GstEnginePipeline::set_buffer_duration_nanosec(const quint64 buffer_duration_nanosec) {
  buffer_duration_nanosec_ = buffer_duration_nanosec;
}

void GstEnginePipeline::set_buffer_low_watermark(const double value) {
  buffer_low_watermark_ = value;
}

void GstEnginePipeline::set_buffer_high_watermark(const double value) {
  buffer_high_watermark_ = value;
}

void GstEnginePipeline::set_device_warmup_duration_ms(const int duration_ms, const int reopen_duration_ms) {
  device_warmup_duration_ms_ = duration_ms;
  device_warmup_reopen_duration_ms_ = reopen_duration_ms;
}

void GstEnginePipeline::set_proxy_settings(const QString &address, const bool authentication, const QString &user, const QString &pass) {

  QMutexLocker l(&mutex_proxy_);
  proxy_address_ = address;
  proxy_authentication_ = authentication;
  proxy_user_ = user;
  proxy_pass_ = pass;

}

void GstEnginePipeline::set_channels(const bool enabled, const int channels) {
  channels_enabled_ = enabled;
  channels_ = channels;
}

void GstEnginePipeline::set_bs2b_enabled(const bool enabled) {
  bs2b_enabled_ = enabled;
}

void GstEnginePipeline::set_strict_ssl_enabled(const bool enabled) {
  strict_ssl_enabled_ = enabled;
}

void GstEnginePipeline::set_fading_enabled(const bool enabled) {
  fading_enabled_ = enabled;
}

#ifdef HAVE_SPOTIFY
void GstEnginePipeline::set_spotify_access_token(const QString &spotify_access_token) {
  QMutexLocker l(&mutex_spotify_access_token_);
  spotify_access_token_ = spotify_access_token;
}

void GstEnginePipeline::set_spotify_bitrate(const SpotifySettings::Bitrate spotify_bitrate) {
  spotify_bitrate_ = spotify_bitrate;
}
#endif  // HAVE_SPOTIFY

QString GstEnginePipeline::GstStateText(const GstState state) {

  switch (state) {
    case GST_STATE_VOID_PENDING:
      return u"Pending"_s;
    case GST_STATE_NULL:
      return u"Null"_s;
    case GST_STATE_READY:
      return u"Ready"_s;
    case GST_STATE_PAUSED:
      return u"Paused"_s;
    case GST_STATE_PLAYING:
      return u"Playing"_s;
    default:
      return u"Unknown"_s;
  }

}

GstElement *GstEnginePipeline::CreateElement(const QString &factory_name, const QString &name, GstElement *bin, QString &error) const {

  QString unique_name = "pipeline"_L1 + u'-' + QString::number(id()) + u'-' + (name.isEmpty() ? factory_name : name);

  GstElement *element = gst_element_factory_make(factory_name.toUtf8().constData(), unique_name.toUtf8().constData());
  if (!element) {
    qLog(Error) << "GStreamer could not create the element" << factory_name << "with name" << unique_name;
    error = QStringLiteral("GStreamer could not create the element %1 with name %2.").arg(factory_name, unique_name);
  }

  if (bin && element) gst_bin_add(GST_BIN(bin), element);

  return element;

}

void GstEnginePipeline::DisconnectCallbacks() {

  if (pipeline_) {

    SharedPtr<QTimeLine> fader;
    {
      QMutexLocker l(&mutex_fader_);
      fader = fader_;
    }
    if (fader) {
      QMetaObject::invokeMethod(&*fader, [fader]() { fader->stop(); }, Qt::AutoConnection);
    }

    // Clear whatever fader_ holds now rather than only the fade that was current when it was read above: another thread may have published a replacement while that one was being stopped, and tearing the pipeline down ends all fading, that replacement included.
    // Leaving it live would be worse than clearing it, because the bump here strips it of both its fade timeout and its fudge delay, so nothing would be left to finish it.
    // Bump unconditionally: a fade timeout or a fudge delay may already be pending in the event queue even if there is no live fader_ (e.g. it fired concurrently and is about to run FaderTimelineTimeout()/ClearFaderState()), and either would otherwise emit FaderFinished for a pipeline that is being torn down.
    // Both carry the generation they were armed with, so bumping is what discards them, and it takes effect immediately and from any thread rather than only once the pipeline's thread gets back to its event loop.
    SharedPtr<QTimeLine> replacement_fader;
    {
      QMutexLocker l(&mutex_fader_);
      replacement_fader = fader_;
      fader_.reset();
      fader_active_ = false;
      fader_running_ = false;
      ++fader_generation_;
    }
    if (replacement_fader && replacement_fader != fader) {
      QMetaObject::invokeMethod(&*replacement_fader, [replacement_fader]() { replacement_fader->stop(); }, Qt::AutoConnection);
    }

    if (element_added_cb_id_.has_value()) {
      g_signal_handler_disconnect(G_OBJECT(audiobin_), element_added_cb_id_.value());
      element_added_cb_id_.reset();
    }

    if (element_removed_cb_id_.has_value()) {
      g_signal_handler_disconnect(G_OBJECT(audiobin_), element_removed_cb_id_.value());
      element_removed_cb_id_.reset();
    }

    if (notify_source_cb_id_.has_value()) {
      g_signal_handler_disconnect(G_OBJECT(pipeline_), notify_source_cb_id_.value());
      notify_source_cb_id_.reset();
    }

    if (about_to_finish_cb_id_.has_value()) {
      g_signal_handler_disconnect(G_OBJECT(pipeline_), about_to_finish_cb_id_.value());
      about_to_finish_cb_id_.reset();
    }

    if (source_removed_cb_id_.has_value()) {
      g_signal_handler_disconnect(G_OBJECT(pipeline_), source_removed_cb_id_.value());
      source_removed_cb_id_.reset();
    }

    if (decoder_added_cb_id_.has_value()) {
      g_signal_handler_disconnect(G_OBJECT(pipeline_), decoder_added_cb_id_.value());
      decoder_added_cb_id_.reset();
    }

    {
      // volume_, notify_volume_cb_id_ and notify_mute_cb_id_ are mutated together under mutex_volume_.
      QMutexLocker locker(&mutex_volume_);
      if (notify_volume_cb_id_.has_value() && volume_) {
        g_signal_handler_disconnect(G_OBJECT(volume_), notify_volume_cb_id_.value());
        notify_volume_cb_id_.reset();
      }
      if (notify_mute_cb_id_.has_value() && volume_) {
        g_signal_handler_disconnect(G_OBJECT(volume_), notify_mute_cb_id_.value());
        notify_mute_cb_id_.reset();
      }
    }

    if (upstream_events_probe_cb_id_.has_value()) {
      GstPad *pad = gst_element_get_static_pad(eventprobe_, "src");
      if (pad) {
        gst_pad_remove_probe(pad, upstream_events_probe_cb_id_.value());
        gst_object_unref(pad);
      }
      upstream_events_probe_cb_id_.reset();
    }

    if (stream_start_probe_cb_id_.has_value()) {
      GstPad *pad = gst_element_get_static_pad(audiobin_, "sink");
      if (pad) {
        gst_pad_remove_probe(pad, stream_start_probe_cb_id_.value());
        gst_object_unref(pad);
      }
      stream_start_probe_cb_id_.reset();
    }

    if (replaygain_probe_cb_id_.has_value()) {
      GstPad *pad = gst_element_get_static_pad(rgvolume_, "sink");
      if (pad) {
        gst_pad_remove_probe(pad, replaygain_probe_cb_id_.value());
        gst_object_unref(pad);
      }
      replaygain_probe_cb_id_.reset();
    }

    if (loudness_normalization_probe_cb_id_.has_value()) {
      GstPad *pad = gst_element_get_static_pad(volume_ebur128_, "sink");
      if (pad) {
        gst_pad_remove_probe(pad, loudness_normalization_probe_cb_id_.value());
        gst_object_unref(pad);
      }
      loudness_normalization_probe_cb_id_.reset();
    }

    if (fader_probe_cb_id_.has_value()) {
      GstPad *pad = gst_element_get_static_pad(volume_fading_, "sink");
      if (pad) {
        gst_pad_remove_probe(pad, fader_probe_cb_id_.value());
        gst_object_unref(pad);
      }
      fader_probe_cb_id_.reset();
    }

    if (buffer_probe_cb_id_.has_value()) {
      GstPad *pad = gst_element_get_static_pad(bufferprobe_, "src");
      if (pad) {
        gst_pad_remove_probe(pad, buffer_probe_cb_id_.value());
        if (section_end_probe_cb_id_.has_value()) {
          gst_pad_remove_probe(pad, section_end_probe_cb_id_.value());
        }
        gst_object_unref(pad);
      }
      buffer_probe_cb_id_.reset();
      section_end_probe_cb_id_.reset();
    }

    {
      GstBus *bus = gst_pipeline_get_bus(GST_PIPELINE(pipeline_));
      if (bus) {
        gst_bus_remove_watch(bus);
        gst_bus_set_sync_handler(bus, nullptr, nullptr, nullptr);
        gst_object_unref(bus);
      }
    }

    // End this bus-watch session: bump the generation so any GstBusMessageEvent already posted from the GLib thread (Windows/macOS) is dropped on delivery instead of handled after teardown, and remove any such events still sitting in this object's event queue.
    bus_message_generation_.fetch_add(1);
    QCoreApplication::removePostedEvents(this, GstBusMessageEvent::EventType());

  }

}

bool GstEnginePipeline::Finish() {

  qLog(Debug) << "Finishing pipeline" << id();

  finish_requested_ = true;

  DisconnectCallbacks();

  if (IsStateNull() && !StateChangeInProgress()) {
    // Already stopped and nothing in flight, so we are done immediately.
    finished_ = true;
  }
  else {
    // Drive the pipeline to NULL without blocking; SetStateFinishedSlot() emits Finished() once it settles.
    // Routing through the async queue orders this NULL request after any state change already queued, and SetStateAsyncSlot() drops those queued non-NULL requests now that finishing has been requested.
    SetStateAsync(GST_STATE_NULL);
  }

  return finished_.load();

}

// Creates the pipeline, returns false on error
bool GstEnginePipeline::InitFromUrl(const QUrl &media_url, const QUrl &stream_url, const QByteArray &gst_url, const qint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const double ebur128_loudness_normalizing_gain_db, QString &error) {

  raw_stream_metadata_ = EngineMetadata();

  {
    QMutexLocker l(&mutex_url_);
    media_url_ = media_url;
    stream_url_ = stream_url;
    gst_url_ = gst_url;
  }

  beginning_offset_nanosec_.store(beginning_offset_nanosec);
  end_offset_nanosec_.store(end_offset_nanosec);

  ebur128_loudness_normalizing_gain_db_ = ebur128_loudness_normalizing_gain_db;

  const QString playbin_name = UsesPlaybin3() ? u"playbin3"_s : u"playbin"_s;
  qLog(Debug) << "Using" << playbin_name << "for pipeline";
  pipeline_ = CreateElement(playbin_name, u"pipeline"_s, nullptr, error);
  if (!pipeline_) return false;

  notify_source_cb_id_ = CHECKED_GCONNECT(G_OBJECT(pipeline_), "source-setup", &SourceSetupCallback, this);
  about_to_finish_cb_id_ = CHECKED_GCONNECT(G_OBJECT(pipeline_), "about-to-finish", &AboutToFinishCallback, this);
  if (UsesPlaybin3()) {
    decoder_added_cb_id_ = CHECKED_GCONNECT(G_OBJECT(pipeline_), "deep-element-added", &DecoderAddedCallback, this);
  }
  else {
    source_removed_cb_id_ = CHECKED_GCONNECT(G_OBJECT(pipeline_), "element-removed", &SourceRemovedCallback, this);
  }

  if (!InitAudioBin(error)) return false;

#ifdef Q_OS_WIN32
  if (volume_enabled_ && !volume_ && volume_sw_) {
    SetupVolume(volume_sw_);
  }
#else
  if (volume_enabled_ && !volume_) {
    if (output_ == QLatin1String(GstEngine::kAutoSink)) {
      element_added_cb_id_ = CHECKED_GCONNECT(G_OBJECT(audiobin_), "deep-element-added", &ElementAddedCallback, this);
      element_removed_cb_id_ = CHECKED_GCONNECT(G_OBJECT(audiobin_), "deep-element-removed", &ElementRemovedCallback, this);
    }
    else if (volume_sw_) {
      qLog(Debug) << output_ << "does not have volume, using own volume.";
      SetupVolume(volume_sw_);
    }
  }
#endif

  // Set playbin's sink to be our custom audio-sink.
  g_object_set(GST_OBJECT(pipeline_), "audio-sink", audiobin_, nullptr);

  gint flags = 0;
  g_object_get(G_OBJECT(pipeline_), "flags", &flags, nullptr);
  flags |= GST_PLAY_FLAG_AUDIO;
  flags &= ~GST_PLAY_FLAG_VIDEO;
  flags &= ~GST_PLAY_FLAG_TEXT;
  flags &= ~GST_PLAY_FLAG_SOFT_VOLUME;
  g_object_set(G_OBJECT(pipeline_), "flags", flags, nullptr);

  {
    QMutexLocker l(&mutex_url_);
    g_object_set(G_OBJECT(pipeline_), "uri", gst_url.constData(), nullptr);
  }

  pipeline_connected_ = true;

  return true;

}

bool GstEnginePipeline::InitAudioBin(QString &error) {

  // Audio bin
  audiobin_ = gst_bin_new("audiobin");
  if (!audiobin_) return false;

  // Create the sink
  audiosink_ = CreateElement(output_, output_, audiobin_, error);
  if (!audiosink_) {
    return false;
  }

  if (device_.isValid()) {
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(audiosink_), "device")) {
      switch (device_.metaType().id()) {
        case QMetaType::QString:{
          const QString device = device_.toString();
#ifdef Q_OS_MACOS
          // The UID of the device is saved, but the sink needs the current ID, its "unique-id" property can only be set with GStreamer 1.28 or later.
          if (!device.isEmpty() && output_ == QLatin1String(GstEngine::kOSXAudioSink)) {
            const std::optional<int> device_id = MacOsAudioDeviceLister::DeviceIDFromUID(device);
            if (!device_id) {
              qLog(Error) << "Audio device" << device << "is not available";
              error = u"The selected audio device is not available."_s;
              return false;
            }
            qLog(Debug) << "Setting device" << device << "with ID" << *device_id << "for" << output_;
            g_object_set(G_OBJECT(audiosink_), "device", *device_id, nullptr);
            break;
          }
#endif
          if (!device.isEmpty()) {
            qLog(Debug) << "Setting device" << device << "for" << output_;
            g_object_set(G_OBJECT(audiosink_), "device", device.toUtf8().constData(), nullptr);
            if (output_ == QLatin1String(GstEngine::kALSASink) && (device.startsWith("hw:"_L1) || device.startsWith("plughw:"_L1))) {
              exclusive_mode_ = true;
            }
          }
          break;
        }
        case QMetaType::QByteArray:{
          QByteArray device = device_.toByteArray();
          if (!device.isEmpty()) {
            qLog(Debug) << "Setting device" << device_ << "for" << output_;
            g_object_set(G_OBJECT(audiosink_), "device", device.constData(), nullptr);
          }
          break;
        }
        case QMetaType::LongLong:{
          qint64 device = device_.toLongLong();
          qLog(Debug) << "Setting device" << device << "for" << output_;
          g_object_set(G_OBJECT(audiosink_), "device", device, nullptr);
          break;
        }
        case QMetaType::Int:{
          int device = device_.toInt();
          qLog(Debug) << "Setting device" << device << "for" << output_;
          g_object_set(G_OBJECT(audiosink_), "device", device, nullptr);
          break;
        }
        case QMetaType::QUuid:{
          QUuid device = device_.toUuid();
          qLog(Debug) << "Setting device" << device << "for" << output_;
          g_object_set(G_OBJECT(audiosink_), "device", device, nullptr);
          break;
        }
        default:
          qLog(Warning) << "Unknown device type" << device_;
          break;
      }
    }
    else if (g_object_class_find_property(G_OBJECT_GET_CLASS(audiosink_), "device-clsid")) {
      switch (device_.metaType().id()) {
        case QMetaType::QString:{
          QString device = device_.toString();
          if (!device.isEmpty()) {
            qLog(Debug) << "Setting device-clsid" << device << "for" << output_;
            g_object_set(G_OBJECT(audiosink_), "device-clsid", device.toUtf8().constData(), nullptr);
          }
          break;
        }
        case QMetaType::QByteArray:{
          QByteArray device = device_.toByteArray();
          if (!device.isEmpty()) {
            qLog(Debug) << "Setting device-clsid" << device_ << "for" << output_;
            g_object_set(G_OBJECT(audiosink_), "device-clsid", device.constData(), nullptr);
          }
          break;
        }
        default:
          qLog(Warning) << "Unknown device clsid" << device_;
          break;
      }
    }
    else if (g_object_class_find_property(G_OBJECT_GET_CLASS(audiosink_), "port-pattern")) {
      switch (device_.metaType().id()) {
        case QMetaType::QString:{
          QString port_pattern = device_.toString();
          if (!port_pattern.isEmpty()) {
            qLog(Debug) << "Setting port pattern" << port_pattern << "for" << output_;
            g_object_set(G_OBJECT(audiosink_), "port-pattern", port_pattern.toUtf8().constData(), nullptr);
          }
          break;
        }

        case QMetaType::QByteArray:{
          QByteArray port_pattern = device_.toByteArray();
          if (!port_pattern.isEmpty()) {
            qLog(Debug) << "Setting port pattern" << port_pattern << "for" << output_;
            g_object_set(G_OBJECT(audiosink_), "port-pattern", port_pattern.constData(), nullptr);
          }
          break;
        }

        default:
          break;

      }
    }

  }

  // ASIO drivers usually only allow one stream at a time, treat it as exclusive so the engine never runs two pipelines at once (crossfading, fading out).
  if (output_ == QLatin1String(GstEngine::kASIOSink)) {
    exclusive_mode_ = true;
  }

  if (g_object_class_find_property(G_OBJECT_GET_CLASS(audiosink_), "exclusive")) {
    if (exclusive_mode_) {
      qLog(Debug) << "Setting exclusive mode for" << output_;
    }
    g_object_set(G_OBJECT(audiosink_), "exclusive", exclusive_mode_, nullptr);
  }

#ifndef Q_OS_WIN32
  if (volume_enabled_ && g_object_class_find_property(G_OBJECT_GET_CLASS(audiosink_), "volume")) {
    qLog(Debug) << output_ << "has volume, enabling volume synchronization.";
    SetupVolume(audiosink_);
  }
#endif

  // Create all the other elements

  audioqueue_ = CreateElement(u"queue2"_s, u"audioqueue"_s, audiobin_, error);
  if (!audioqueue_) {
    return false;
  }

  GstElement *audioqueueconverter = CreateElement(u"audioconvert"_s, u"audioqueueconverter"_s, audiobin_, error);
  if (!audioqueueconverter) {
    return false;
  }

  GstElement *audioqueueresampler = CreateElement(u"audioresample"_s, u"audioqueueresampler"_s, audiobin_, error);
  if (!audioqueueresampler) {
    return false;
  }

  GstElement *audiosinkconverter = CreateElement(u"audioconvert"_s, u"audiosinkconverter"_s, audiobin_, error);
  if (!audiosinkconverter) {
    return false;
  }

  GstElement *audiosinkresampler = CreateElement(u"audioresample"_s, u"audiosinkresampler"_s, audiobin_, error);
  if (!audiosinkresampler) {
    return false;
  }

  // Create the volume element if it's enabled.
  if (volume_enabled_ && !volume_) {
    volume_sw_ = CreateElement(u"volume"_s, u"volume_sw"_s, audiobin_, error);
    if (!volume_sw_) {
      return false;
    }
  }

  if (fading_enabled_) {
    volume_fading_ = CreateElement(u"volume"_s, u"volume_fading"_s, audiobin_, error);
    if (!volume_fading_) {
      return false;
    }
    SharedPtr<QTimeLine> fader;
    {
      QMutexLocker l(&mutex_fader_);
      fader = fader_;
    }
    if (fader) {
      ResetFaderVolume(fader->currentValue());
    }
    GstPad *pad = gst_element_get_static_pad(volume_fading_, "sink");
    if (pad) {
      fader_probe_cb_id_ = gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, &FaderProbeCallback, this, nullptr);
      gst_object_unref(pad);
    }
  }

  // Create the stereo balancer elements if it's enabled.
  if (stereo_balancer_enabled_) {
    audiopanorama_ = CreateElement(u"audiopanorama"_s, u"audiopanorama"_s, audiobin_, error);
    if (!audiopanorama_) {
      return false;
    }
    // Set the stereo balance.
    g_object_set(G_OBJECT(audiopanorama_), "panorama", stereo_balance_, nullptr);
  }

  // Create the equalizer elements if it's enabled.
  if (eq_enabled_) {
    equalizer_preamp_ = CreateElement(u"volume"_s, u"equalizer_preamp"_s, audiobin_, error);
    if (!equalizer_preamp_) {
      return false;
    }
    equalizer_ = CreateElement(u"equalizer-nbands"_s, u"equalizer_nbands"_s, audiobin_, error);
    if (!equalizer_) {
      return false;
    }
    // Setting the equalizer bands:
    //
    // GstIirEqualizerNBands uses a low shelf filter for the first band and a high shelf filter for the last band, which boost or cut everything below or above them, that was causing the "inverted slider" bug.
    // Set all bands to peak filters, so the first and last bands only change the frequencies around them like the others.
    // The band properties are doubles, and g_object_set() reads the arguments as the type of the property, so the values have to be passed as doubles.

    g_object_set(G_OBJECT(equalizer_), "num-bands", kEqBandCount, nullptr);

    int last_band_frequency = 0;
    for (int i = 0; i < kEqBandCount; ++i) {
      GstObject *band = GST_OBJECT(gst_child_proxy_get_child_by_index(GST_CHILD_PROXY(equalizer_), static_cast<guint>(i)));
      if (band) {
        const float frequency = static_cast<float>(EqualizerConstants::kBandFrequencies[i]);
        const float bandwidth = frequency - static_cast<float>(last_band_frequency);
        last_band_frequency = static_cast<int>(frequency);
        gst_util_set_object_arg(G_OBJECT(band), "type", "peak");
        g_object_set(G_OBJECT(band), "freq", static_cast<double>(frequency), "bandwidth", static_cast<double>(bandwidth), "gain", 0.0, nullptr);
        g_object_unref(G_OBJECT(band));
      }

    }  // for

  }

  eventprobe_ = audioqueueconverter;
  bufferprobe_ = audioqueueconverter;

  // Create the replaygain elements if it's enabled.
  GstElement *rglimiter = nullptr;
  GstElement *rgconverter = nullptr;
  if (rg_enabled_) {
    rgvolume_ = CreateElement(u"rgvolume"_s, u"rgvolume"_s, audiobin_, error);
    if (!rgvolume_) {
      return false;
    }
    rglimiter = CreateElement(u"rglimiter"_s, u"rglimiter"_s, audiobin_, error);
    if (!rglimiter) {
      return false;
    }
    rgconverter = CreateElement(u"audioconvert"_s, u"rgconverter"_s, audiobin_, error);
    if (!rgconverter) {
      return false;
    }
    eventprobe_ = rgconverter;
    // Set replaygain settings
    g_object_set(G_OBJECT(rgvolume_), "album-mode", rg_mode_, nullptr);
    g_object_set(G_OBJECT(rgvolume_), "pre-amp", rg_preamp_, nullptr);
    g_object_set(G_OBJECT(rgvolume_), "fallback-gain", rg_fallbackgain_, nullptr);
    g_object_set(G_OBJECT(rglimiter), "enabled", static_cast<int>(rg_compression_), nullptr);

    GstPad *pad = gst_element_get_static_pad(rgvolume_, "sink");
    if (pad) {
      replaygain_probe_cb_id_ = gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, &ReplayGainProbeCallback, this, nullptr);
      gst_object_unref(pad);
    }
  }

  // Create the EBU R 128 loudness normalization volume element if enabled.
  if (ebur128_loudness_normalization_) {
    volume_ebur128_ = CreateElement(u"volume"_s, u"ebur128_volume"_s, audiobin_, error);
    if (!volume_ebur128_) {
      return false;
    }
    if (ebur128_compression_) {
      limiter_ebur128_ = CreateElement(u"rglimiter"_s, u"ebur128_limiter"_s, audiobin_, error);
      if (!limiter_ebur128_) {
        return false;
      }
    }

    UpdateEBUR128LoudnessNormalizingGaindB(ebur128_loudness_normalizing_gain_db_.load());

    GstPad *pad = gst_element_get_static_pad(volume_ebur128_, "sink");
    if (pad) {
      loudness_normalization_probe_cb_id_ = gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, &LoudnessNormalizationProbeCallback, this, nullptr);
      gst_object_unref(pad);
    }

    eventprobe_ = volume_ebur128_;
  }

  GstElement *bs2b = nullptr;
  if (bs2b_enabled_) {
    bs2b = CreateElement(u"bs2b"_s, u"bs2b"_s, audiobin_, error);
    if (!bs2b) {
      return false;
    }
  }

  {  // Create a pad on the outside of the audiobin and connect it to the pad of the first element.
    GstPad *pad = gst_element_get_static_pad(audioqueue_, "sink");
    if (pad) {
      GstPad *audiobin_pad = gst_ghost_pad_new("sink", pad);
      stream_start_probe_cb_id_ = gst_pad_add_probe(audiobin_pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, &StreamStartProbeCallback, this, nullptr);
      gst_element_add_pad(audiobin_, audiobin_pad);
      gst_object_unref(pad);
    }
  }

  // Add a data probe on the src pad of the audioconvert element for our scope.
  // We do it here because we want pre-equalized and pre-volume samples so that our visualization are not be affected by them.
  {
    GstPad *pad = gst_element_get_static_pad(eventprobe_, "src");
    if (pad) {
      upstream_events_probe_cb_id_ = gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_UPSTREAM, &UpstreamEventsProbeCallback, this, nullptr);
      gst_object_unref(pad);
    }
  }

  // Set the buffer duration.
  // We set this on this queue instead of the playbin because setting it on the playbin only affects network sources.
  // Disable the default buffer and byte limits, so we only buffer based on time.

  g_object_set(G_OBJECT(audioqueue_), "use-buffering", true, nullptr);

  if (buffer_duration_nanosec_ > 0) {
    qLog(Debug) << "Setting buffer duration:" << buffer_duration_nanosec_ << "low watermark:" << buffer_low_watermark_ << "high watermark:" << buffer_high_watermark_;
    g_object_set(G_OBJECT(audioqueue_), "max-size-buffers", 0, nullptr);
    g_object_set(G_OBJECT(audioqueue_), "max-size-bytes", 0, nullptr);
    g_object_set(G_OBJECT(audioqueue_), "max-size-time", buffer_duration_nanosec_, nullptr);
  }
  else {
    qLog(Debug) << "Setting low watermark:" << buffer_low_watermark_ << "high watermark:" << buffer_high_watermark_;
  }

  g_object_set(G_OBJECT(audioqueue_), "low-watermark", buffer_low_watermark_, nullptr);
  g_object_set(G_OBJECT(audioqueue_), "high-watermark", buffer_high_watermark_, nullptr);

  // Link all elements

  if (!gst_element_link(audioqueue_, audioqueueconverter)) {
    error = u"Failed to link audio queue to audio queue converter."_s;
    return false;
  }

  if (!gst_element_link(audioqueueconverter, audioqueueresampler)) {
    error = u"Failed to link audio queue converter to audio queue resampler."_s;
    return false;
  }

  GstElement *element_link = audioqueueresampler;  // The next element to link from.

  // Link replaygain elements if enabled.
  if (rg_enabled_ && rgvolume_ && rglimiter && rgconverter) {
    if (!gst_element_link_many(element_link, rgvolume_, rglimiter, rgconverter, nullptr)) {
      error = "Failed to link replaygain volume, limiter and converter elements."_L1;
      return false;
    }
    element_link = rgconverter;
  }

  // Link EBU R 128 loudness normalization volume element if enabled.
  if (ebur128_loudness_normalization_ && volume_ebur128_) {
    GstCaps *caps = gst_caps_from_string("audio/x-raw, format = (string) { F32LE, F64LE }");
    if (!caps) {
      error = "Failed to create caps for EBU R 128 volume element."_L1;
      return false;
    }
    const bool link_filtered_result = gst_element_link_filtered(element_link, volume_ebur128_, caps);
    gst_caps_unref(caps);
    if (!link_filtered_result) {
      error = "Failed to link EBU R 128 volume element."_L1;
      return false;
    }
    element_link = volume_ebur128_;

    if (limiter_ebur128_) {
      if (!gst_element_link(element_link, limiter_ebur128_)) {
        error = "Failed to link EBU R 128 limiter element."_L1;
        return false;
      }
      element_link = limiter_ebur128_;
    }
  }

  // Link equalizer elements if enabled.
  if (eq_enabled_ && equalizer_ && equalizer_preamp_) {
    if (!gst_element_link_many(element_link, equalizer_preamp_, equalizer_, nullptr)) {
      error = "Failed to link equalizer and equalizer preamp elements."_L1;
      return false;
    }
    element_link = equalizer_;
  }

  // Link stereo balancer elements if enabled.
  if (stereo_balancer_enabled_ && audiopanorama_) {
    if (!gst_element_link(element_link, audiopanorama_)) {
      error = "Failed to link audio panorama (stereo balancer)."_L1;
      return false;
    }
    element_link = audiopanorama_;
  }

  // Link software volume element if enabled.
  if (volume_enabled_ && volume_sw_) {
    if (!gst_element_link(element_link, volume_sw_)) {
      error = "Failed to link software volume."_L1;
      return false;
    }
    element_link = volume_sw_;
  }

  // Link fading volume element if enabled.
  if (fading_enabled_ && volume_fading_) {
    if (!gst_element_link(element_link, volume_fading_)) {
      error = "Failed to link fading volume."_L1;
      return false;
    }
    element_link = volume_fading_;
  }

  // Link bs2b element if enabled.
  if (bs2b_enabled_ && bs2b) {
    qLog(Debug) << "Enabling bs2b";
    if (!gst_element_link(element_link, bs2b)) {
      error = "Failed to link bs2b."_L1;
      return false;
    }
    element_link = bs2b;
  }

  if (!gst_element_link(element_link, audiosinkconverter)) {
    error = "Failed to link audio sink converter."_L1;
    return false;
  }

  if (!gst_element_link(audiosinkconverter, audiosinkresampler)) {
    error = "Failed to link audio sink converter to audio sink resampler."_L1;
    return false;
  }

  {
    GstCaps *caps = gst_caps_new_empty_simple("audio/x-raw");
    if (!caps) {
      error = "Failed to create caps for raw audio."_L1;
      return false;
    }
    if (channels_enabled_ && channels_ > 0) {
      qLog(Debug) << "Setting channels to" << channels_;
      gst_caps_set_simple(caps, "channels", G_TYPE_INT, channels_, nullptr);
    }
    const bool link_filtered_result = gst_element_link_filtered(audiosinkresampler, audiosink_, caps);
    gst_caps_unref(caps);
    if (!link_filtered_result) {
      error = "Failed to link audio sink resampler to audio sink with filter for "_L1 + output_;
      return false;
    }
  }

  {  // Add probes and handlers.
    GstPad *pad = gst_element_get_static_pad(bufferprobe_, "src");
    if (pad) {
      buffer_probe_cb_id_ = gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, BufferProbeCallback, this, nullptr);
      section_end_probe_cb_id_ = gst_pad_add_probe(pad, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BLOCK | GST_PAD_PROBE_TYPE_BUFFER), SectionEndProbeCallback, this, nullptr);
      gst_object_unref(pad);
    }
  }

  {
    GstBus *bus = gst_pipeline_get_bus(GST_PIPELINE(pipeline_));
    if (bus) {
      gst_bus_set_sync_handler(bus, BusSyncCallback, this, nullptr);
      gst_bus_add_watch(bus, BusWatchCallback, this);
      gst_object_unref(bus);
    }
  }

  logged_unsupported_analyzer_format_ = false;

  return true;

}

void GstEnginePipeline::SetupVolume(GstElement *element) {

  GstElement *previous_volume = nullptr;
  std::optional<gulong> previous_volume_cb_id;
  std::optional<gulong> previous_mute_cb_id;
  {
    QMutexLocker locker(&mutex_volume_);
    previous_volume = volume_;
    previous_volume_cb_id = notify_volume_cb_id_;
    previous_mute_cb_id = notify_mute_cb_id_;
    notify_volume_cb_id_.reset();
    notify_mute_cb_id_.reset();
    volume_ = nullptr;
  }
  if (previous_volume && previous_volume_cb_id.has_value()) {
    qLog(Debug) << "Disconnecting volume notify on" << previous_volume;
    g_signal_handler_disconnect(G_OBJECT(previous_volume), previous_volume_cb_id.value());
  }
  if (previous_volume && previous_mute_cb_id.has_value()) {
    qLog(Debug) << "Disconnecting mute notify on" << previous_volume;
    g_signal_handler_disconnect(G_OBJECT(previous_volume), previous_mute_cb_id.value());
  }

  qLog(Debug) << "Connecting volume notify on" << element;
  const gulong new_volume_cb_id = CHECKED_GCONNECT(G_OBJECT(element), "notify::volume", &NotifyVolumeCallback, this);
  qLog(Debug) << "Connecting mute notify on" << element;
  const gulong new_mute_cb_id = CHECKED_GCONNECT(G_OBJECT(element), "notify::mute", &NotifyMuteCallback, this);
  {
    QMutexLocker locker(&mutex_volume_);
    notify_volume_cb_id_ = new_volume_cb_id;
    notify_mute_cb_id_ = new_mute_cb_id;
    volume_ = element;
    volume_set_ = false;
    mute_set_ = false;
  }

  // Make sure the unused volume element is set to 1.0 and unmuted.
  if (volume_sw_ && volume_sw_ != element) {
    double volume_internal = 1.0;
    g_object_get(G_OBJECT(volume_sw_), "volume", &volume_internal, nullptr);
    if (volume_internal != 1.0) {
      volume_internal = 1.0;
      g_object_set(G_OBJECT(volume_sw_), "volume", volume_internal, nullptr);
    }
    gboolean volume_sw_muted = FALSE;
    g_object_get(G_OBJECT(volume_sw_), "mute", &volume_sw_muted, nullptr);
    if (volume_sw_muted) {
      g_object_set(G_OBJECT(volume_sw_), "mute", FALSE, nullptr);
    }
  }

}

GstPadProbeReturn GstEnginePipeline::UpstreamEventsProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer self) {

  Q_UNUSED(pad)

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  GstEvent *e = gst_pad_probe_info_get_event(info);

  qLog(Debug) << instance->id() << "event" << GST_EVENT_TYPE_NAME(e);

  return GST_PAD_PROBE_OK;

}

void GstEnginePipeline::ElementAddedCallback(GstBin *bin, GstBin *sub_bin, GstElement *element, gpointer self) {

  Q_UNUSED(sub_bin)

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  gchar *element_name_char = gst_element_get_name(element);
  const QString element_name = QString::fromUtf8(element_name_char);
  g_free(element_name_char);

  if (bin != GST_BIN(instance->audiobin_) || element_name == "fake-audio-sink"_L1) return;

  // gst_element_get_parent() returns a new reference, which must be released.
  GstObject *parent = gst_element_get_parent(element);
  const bool parent_is_audiosink = parent && GST_ELEMENT(parent) == instance->audiosink_;
  if (parent) gst_object_unref(parent);
  if (!parent_is_audiosink) return;

  GstElement *volume = nullptr;
  if (GST_IS_STREAM_VOLUME(element)) {
    qLog(Debug) << element_name << "has volume, enabling volume synchronization.";
    volume = element;
  }
  else {
    qLog(Debug) << element_name << "does not have volume, using own volume.";
    volume = instance->volume_sw_;
  }

  instance->SetupVolume(volume);
  instance->SetVolume(instance->volume_percent_.load());
  instance->SetMute(instance->muted_.load());

}

void GstEnginePipeline::ElementRemovedCallback(GstBin *bin, GstBin *sub_bin, GstElement *element, gpointer self) {

  Q_UNUSED(sub_bin)

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  if (bin != GST_BIN(instance->audiobin_)) return;

  GstElement *to_disconnect = nullptr;
  std::optional<gulong> volume_cb_id;
  std::optional<gulong> mute_cb_id;
  {
    QMutexLocker locker(&instance->mutex_volume_);
    if ((instance->notify_volume_cb_id_.has_value() || instance->notify_mute_cb_id_.has_value()) && element == instance->volume_) {
      to_disconnect = instance->volume_;
      volume_cb_id = instance->notify_volume_cb_id_;
      mute_cb_id = instance->notify_mute_cb_id_;
      instance->notify_volume_cb_id_.reset();
      instance->notify_mute_cb_id_.reset();
      instance->volume_ = nullptr;
      instance->volume_set_ = false;
      instance->mute_set_ = false;
    }
  }
  if (to_disconnect && volume_cb_id.has_value()) {
    qLog(Debug) << "Disconnecting volume notify on" << to_disconnect;
    g_signal_handler_disconnect(G_OBJECT(to_disconnect), volume_cb_id.value());
  }
  if (to_disconnect && mute_cb_id.has_value()) {
    qLog(Debug) << "Disconnecting mute notify on" << to_disconnect;
    g_signal_handler_disconnect(G_OBJECT(to_disconnect), mute_cb_id.value());
  }

}

// playbin removes the uridecodebin when going to READY for the reset of the next uri, and uses it again for the current track.
// When the next track failed while the state was changing, the uridecodebin can still have the source for it, and starts reading that before it's replaced, so the error for the next track is then handled as an error for the current track.
// Setting the uridecodebin to NULL removes the source.
void GstEnginePipeline::SourceRemovedCallback(GstBin *bin, GstElement *element, gpointer self) {

  Q_UNUSED(bin)

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  // Not when switching to the next track while playing, this is then called from the streaming thread of the uridecodebin.
  if (!instance->next_uri_need_reset_.load() || GST_STATE(element) != GST_STATE_READY) return;

  GstElementFactory *factory = gst_element_get_factory(element);
  if (factory && g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)), "uridecodebin") == 0) {
    gst_element_set_state(element, GST_STATE_NULL);
  }

}

// playbin3 uses the same decoder for the next track, see FlacHeaderProbeCallback() and DecoderTagsProbeCallback().
void GstEnginePipeline::DecoderAddedCallback(GstBin *bin, GstBin *sub_bin, GstElement *element, gpointer self) {

  Q_UNUSED(bin)
  Q_UNUSED(sub_bin)
  Q_UNUSED(self)

  GstElementFactory *factory = gst_element_get_factory(element);
  if (!factory) return;

  const gchar *name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory));
  const bool is_flacdec = g_strcmp0(name, "flacdec") == 0;
  const bool is_vorbisdec = g_strcmp0(name, "vorbisdec") == 0;
  if (!is_flacdec && !is_vorbisdec) return;

  GstPad *pad = gst_element_get_static_pad(element, "sink");
  if (pad) {
    if (is_flacdec) {
      gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, &FlacHeaderProbeCallback, nullptr, nullptr);
    }
    else {
      gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, &DecoderTagsProbeCallback, nullptr, nullptr);
    }
    gst_object_unref(pad);
  }

}

// flacdec only skips the headers at the start of the stream after the caps changed, and the caps don't change when the same file is played again, like when repeating a track.
// It then handles the headers as audio, so the timestamps are wrong, and the audio sink drops audio to correct that.
// The headers are also in the caps, so flacdec doesn't need them in the stream.
GstPadProbeReturn GstEnginePipeline::FlacHeaderProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer data) {

  Q_UNUSED(pad)
  Q_UNUSED(data)

  GstBuffer *buffer = gst_pad_probe_info_get_buffer(info);
  return buffer && GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_HEADER) ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;

}

// vorbisdec reads the tags from the headers in the stream, and sends them again for the next track until it has read its headers.
// The ReplayGain of the current track would then be used for a next track without ReplayGain tags.
GstPadProbeReturn GstEnginePipeline::DecoderTagsProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer data) {

  Q_UNUSED(data)

  if (GST_EVENT_TYPE(gst_pad_probe_info_get_event(info)) == GST_EVENT_STREAM_START) {
    GstElement *element = gst_pad_get_parent_element(pad);
    if (element) {
      gst_audio_decoder_merge_tags(GST_AUDIO_DECODER(element), nullptr, GST_TAG_MERGE_REPLACE);
      gst_object_unref(element);
    }
  }

  return GST_PAD_PROBE_OK;

}

void GstEnginePipeline::PauseDecodebin3(GstElement *playbin) {

  // uridecodebin3 starts the source before it sets decodebin3 to PAUSED.
  // When the stream reaches decodebin3 before that, the elements decodebin3 adds for the stream only go to READY, so they discard the stream, and the pipeline never prerolls.
  GstIterator *iterator = gst_bin_iterate_all_by_element_factory_name(GST_BIN(playbin), "decodebin3");
  if (!iterator) return;

  GValue value = G_VALUE_INIT;
  if (gst_iterator_next(iterator, &value) == GST_ITERATOR_OK) {
    GstElement *decodebin3 = GST_ELEMENT(g_value_get_object(&value));
    GstObject *uridecodebin3 = gst_element_get_parent(decodebin3);
    // The source for the next track is also set up while playing, or when the pipeline is stopped, the state is not changed then.
    if (uridecodebin3 && GST_STATE(decodebin3) == GST_STATE_READY && GST_STATE_NEXT(uridecodebin3) == GST_STATE_PAUSED) {
      gst_element_set_state(decodebin3, GST_STATE_PAUSED);
    }
    if (uridecodebin3) gst_object_unref(uridecodebin3);
    g_value_unset(&value);
  }
  gst_iterator_free(iterator);

}

// Also used by GstEngine for the stream discoverer, so the stream is opened in the same way as for playback.
void GstEnginePipeline::SetSourceProperties(GstElement *source, const QString &source_device, const bool strict_ssl_enabled, const QString &proxy_address, const bool proxy_authentication, const QString &proxy_user, const QString &proxy_pass) {

  if (!source_device.isEmpty() && g_object_class_find_property(G_OBJECT_GET_CLASS(source), "device")) {
    // Gstreamer is not able to handle device in URL (referring to Gstreamer documentation, this might be added in the future).
    // Despite that, for now we include device inside URL: we decompose it during Init and set device here, when this callback is called.
    qLog(Debug) << "Setting device";
    g_object_set(source, "device", source_device.toLocal8Bit().constData(), nullptr);
  }

  if (g_object_class_find_property(G_OBJECT_GET_CLASS(source), "user-agent")) {
    qLog(Debug) << "Setting user-agent";
    const QByteArray user_agent = Utilities::UserAgent();
    g_object_set(source, "user-agent", user_agent.constData(), nullptr);
  }

  if (g_object_class_find_property(G_OBJECT_GET_CLASS(source), "ssl-strict")) {
    qLog(Debug) << "Turning" << (strict_ssl_enabled ? "on" : "off") << "strict SSL";
    g_object_set(source, "ssl-strict", strict_ssl_enabled ? TRUE : FALSE, nullptr);
  }

  if (g_object_class_find_property(G_OBJECT_GET_CLASS(source), "automatic-redirect")) {
    qLog(Debug) << "Enabling automatic redirect";
    g_object_set(source, "automatic-redirect", TRUE, nullptr);
  }

  if (!proxy_address.isEmpty() && g_object_class_find_property(G_OBJECT_GET_CLASS(source), "proxy")) {
    qLog(Debug) << "Setting proxy to" << proxy_address;
    g_object_set(source, "proxy", proxy_address.toUtf8().constData(), nullptr);
    if (proxy_authentication &&
        g_object_class_find_property(G_OBJECT_GET_CLASS(source), "proxy-id") &&
        g_object_class_find_property(G_OBJECT_GET_CLASS(source), "proxy-pw") &&
        !proxy_user.isEmpty() &&
        !proxy_pass.isEmpty())
    {
      g_object_set(source, "proxy-id", proxy_user.toUtf8().constData(), "proxy-pw", proxy_pass.toUtf8().constData(), nullptr);
    }
  }

}

// The source can be for the next URL while the current track is still playing, so what is set for it depends on the URI of the source, not on the current URL.
void GstEnginePipeline::SourceSetupCallback(GstElement *playbin, GstElement *source, gpointer self) {

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  qLog(Debug) << "Pipeline" << instance->id() << "source-setup, source element is" << G_OBJECT_TYPE_NAME(source);

  PauseDecodebin3(playbin);

  {
    QMutexLocker locker_source_device(&instance->mutex_source_device_);
    QMutexLocker locker_proxy(&instance->mutex_proxy_);
    SetSourceProperties(source, instance->source_device_, instance->strict_ssl_enabled_.load(), instance->proxy_address_, instance->proxy_authentication_, instance->proxy_user_, instance->proxy_pass_);
  }

#ifdef HAVE_SPOTIFY
  if (GST_IS_URI_HANDLER(source)) {
    gchar *source_uri = gst_uri_handler_get_uri(GST_URI_HANDLER(source));
    const bool spotify_source = source_uri && gst_uri_has_protocol(source_uri, "spotify");
    g_free(source_uri);
    if (spotify_source) {
      if (g_object_class_find_property(G_OBJECT_GET_CLASS(source), "bitrate")) {
        // Set the bitrate enum by its nick, which is the bitrate in kbit/s ("96", "160" or "320").
        gst_util_set_object_arg(G_OBJECT(source), "bitrate", QByteArray::number(static_cast<int>(instance->spotify_bitrate_.load())).constData());
      }
      QMutexLocker mutex_locker_spotify_access_token(&instance->mutex_spotify_access_token_);
      if (!instance->spotify_access_token_.isEmpty() && g_object_class_find_property(G_OBJECT_GET_CLASS(source), "access-token")) {
        const QByteArray access_token = instance->spotify_access_token_.toUtf8();
        g_object_set(source, "access-token", access_token.constData(), nullptr);
      }
    }
  }
#endif

  // If the pipeline was buffering we stop that now.
  // This can run on a streaming thread, so buffering is finished on the pipeline's own thread, like when the message for it is received, so it is not finished between the checks of the audio device warm-up when it elapsed.
  // Like for the message, a pending seek is applied first, playback is only resumed when it is still requested, and the warm-up is not skipped.
  // A newer buffering message, which is received before, replaces it, like when buffering finished and started again, otherwise buffering is finished while the queue is not filled.
  // The generation is taken before checking for buffering, so a buffering message received in between replaces it too, the message changes the generation before buffering.
  const quint64 buffering_generation = instance->buffering_generation_.load();
  if (instance->buffering_.load()) {
    QMetaObject::invokeMethod(instance, [instance, buffering_generation]() {
      if (buffering_generation == instance->buffering_generation_.load()) {
        instance->FinishBuffering();
      }
    }, Qt::QueuedConnection);
  }

}

void GstEnginePipeline::NotifyVolumeCallback(GstElement *element, GParamSpec *param_spec, gpointer self) {

  Q_UNUSED(param_spec)

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  // Ignore device-originated volume changes during a gapless transition.
  // When the next track has a different sample rate the sink renegotiates in place and can reset the (device) stream volume; that is not a user action, so adopting it here would clobber the slider (and the stored volume).
  // StreamStartMessageReceived re-asserts the correct volume once the new stream has started.
  // This is not about_to_finish_, since that is cleared when the next URL is set, before the transition.
  if (instance->gapless_transition_.load()) return;

  // Read the property from the element that actually fired the signal, not from instance->volume_
  // SetupVolume may have swapped volume_ between the signal being queued and this callback running,
  // in which case we'd otherwise read from the wrong element.
  double volume_internal = 0.0;
  g_object_get(G_OBJECT(element), "volume", &volume_internal, nullptr);

  const uint volume_percent = instance->InternalVolumeToPercent(volume_internal);
  bool changed = false;
  {
    // Only publish the new value if `element` is still the active volume source.
    // If SetupVolume swapped to a different element, this notify is stale and must not overwrite the new element's published state.
    QMutexLocker locker(&instance->mutex_volume_);
    if (!instance->volume_set_.load() || instance->volume_ != element) return;
    if (volume_percent != instance->volume_percent_.load()) {
      instance->volume_internal_.store(volume_internal);
      instance->volume_percent_.store(volume_percent);
      changed = true;
    }
  }

  if (changed) {
    Q_EMIT instance->VolumeChanged(volume_percent);
  }

}

void GstEnginePipeline::NotifyMuteCallback(GstElement *element, GParamSpec *param_spec, gpointer self) {

  Q_UNUSED(param_spec)

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  // Ignore device-originated mute changes during a gapless transition, for the same reason NotifyVolumeCallback does: a sink renegotiation is not a user action.
  // StreamStartMessageReceived re-asserts the correct mute state once the new stream has started.
  if (instance->gapless_transition_.load()) return;

  // Read the property from the element that actually fired the signal, not from instance->volume_ - see NotifyVolumeCallback for why.
  gboolean mute = FALSE;
  g_object_get(G_OBJECT(element), "mute", &mute, nullptr);

  const bool muted = static_cast<bool>(mute);
  bool changed = false;
  {
    // Only publish the new value if `element` is still the active volume/mute source.
    QMutexLocker locker(&instance->mutex_volume_);
    if (!instance->mute_set_.load() || instance->volume_ != element) return;
    if (muted != instance->muted_.load()) {
      instance->muted_.store(muted);
      changed = true;
    }
  }

  if (changed) {
    Q_EMIT instance->MuteChanged(muted);
  }

}

namespace {

// Reads uniformly-strided PCM samples from a mapped GstBuffer, converts each to int16_t via convert_sample, and returns a new int16 GstBuffer with matching duration (or nullptr if the buffer could not be mapped, or is too large to represent in the int-based sizes used below and by the GstBuffer/g_malloc APIs).
// The loop below writes every element of the returned buffer unconditionally, so callers don't need to zero-fill it first.
// Only suitable for formats where every SourceSampleT-sized slot is directly one sample (S24LE-style packed/sub-word formats need their own bespoke reader with early-exit boundary handling).
// Callers must ensure channels > 0 (it's used as a divisor and multiplier below).
template <typename SourceSampleType, typename ConvertFn>
GstBuffer *ConvertSamplesToInt16(GstBuffer *buf, const int channels, const int rate, ConvertFn convert_sample) {

  if (channels <= 0 || rate <= 0) {
    return nullptr;
  }

  GstMapInfo map_info;
  if (!gst_buffer_map(buf, &map_info, GST_MAP_READ)) {
    return nullptr;
  }

  // Compute in gsize (unsigned, at least 64-bit) first: samples/buf16_size are narrowed to int below (required by g_malloc()'s gsize parameter being used as a signed size and by the int-based loop), and an abnormally large or malformed buffer must not be allowed to silently overflow/truncate that signed int arithmetic into an undersized allocation with an out-of-bounds write.
  const gsize total_samples = (map_info.size / sizeof(SourceSampleType)) / static_cast<gsize>(channels);
  const gsize buf16_size_unsigned = total_samples * static_cast<gsize>(channels) * sizeof(int16_t);
  if (total_samples > static_cast<gsize>(std::numeric_limits<int>::max()) || buf16_size_unsigned > static_cast<gsize>(std::numeric_limits<int>::max())) {
    gst_buffer_unmap(buf, &map_info);
    return nullptr;
  }

  const int samples = static_cast<int>(total_samples);
  const int buf16_size = static_cast<int>(buf16_size_unsigned);
  int16_t *d = static_cast<int16_t*>(g_malloc(static_cast<gsize>(buf16_size)));

  for (int i = 0; i < (samples * channels); ++i) {
    // Read via memcpy rather than a typed reinterpret_cast: map_info.data is not guaranteed to be aligned to sizeof(SourceSampleType).
    SourceSampleType sample_value = 0;
    memcpy(&sample_value, map_info.data + (static_cast<size_t>(i) * sizeof(SourceSampleType)), sizeof(SourceSampleType));
    d[i] = convert_sample(sample_value);
  }

  gst_buffer_unmap(buf, &map_info);

  GstBuffer *buf16 = gst_buffer_new_wrapped(d, static_cast<gsize>(buf16_size));
  GST_BUFFER_DURATION(buf16) = GST_FRAMES_TO_CLOCK_TIME(static_cast<guint64>(samples), static_cast<guint64>(rate));

  return buf16;

}

// Returns a new buffer with the samples of the channels interleaved, or nullptr if the buffer could not be mapped or is empty.
// The channels are not always right after each other in the buffer, so their positions are read from the audio meta, which all non-interleaved buffers have.
GstBuffer *InterleaveSamples(GstBuffer *buf) {

  const GstAudioMeta *audio_meta = gst_buffer_get_audio_meta(buf);
  if (!audio_meta || audio_meta->info.layout != GST_AUDIO_LAYOUT_NON_INTERLEAVED || audio_meta->samples == 0) {
    return nullptr;
  }

  GstAudioBuffer audio_buffer;
  if (!gst_audio_buffer_map(&audio_buffer, &audio_meta->info, buf, GST_MAP_READ)) {
    return nullptr;
  }

  const gsize frames = GST_AUDIO_BUFFER_N_SAMPLES(&audio_buffer);
  const gsize channels = static_cast<gsize>(GST_AUDIO_BUFFER_CHANNELS(&audio_buffer));
  const gsize sample_size = static_cast<gsize>(GST_AUDIO_BUFFER_BPS(&audio_buffer));
  const gsize size = frames * channels * sample_size;
  guint8 *d = static_cast<guint8*>(g_malloc(size));
  for (gsize channel = 0; channel < channels; ++channel) {
    const guint8 *plane = static_cast<const guint8*>(audio_buffer.planes[channel]);
    for (gsize frame = 0; frame < frames; ++frame) {
      memcpy(d + (((frame * channels) + channel) * sample_size), plane + (frame * sample_size), sample_size);
    }
  }
  const int rate = GST_AUDIO_BUFFER_RATE(&audio_buffer);

  gst_audio_buffer_unmap(&audio_buffer);

  GstBuffer *interleaved_buffer = gst_buffer_new_wrapped(d, size);
  GST_BUFFER_DURATION(interleaved_buffer) = GST_FRAMES_TO_CLOCK_TIME(static_cast<guint64>(frames), static_cast<guint64>(rate));

  return interleaved_buffer;

}

// Mixes int16 samples with any number of channels down to interleaved stereo, which is what the analyzer reads, by using the average of all channels for both channels.
// The sample rate is divided by rate_divisor, by using the average of that many frames.
// Returns a new buffer with matching duration, or nullptr if the buffer could not be mapped, is empty, or is too large for the int-based sizes.
GstBuffer *MixInt16ToStereo(GstBuffer *buf, const int channels, const int rate, const int rate_divisor) {

  if (channels <= 0 || rate <= 0 || rate_divisor <= 0) {
    return nullptr;
  }

  GstMapInfo map_info;
  if (!gst_buffer_map(buf, &map_info, GST_MAP_READ)) {
    return nullptr;
  }

  const gsize samples_per_frame = static_cast<gsize>(channels) * static_cast<gsize>(rate_divisor);
  const gsize frames = (map_info.size / sizeof(int16_t)) / samples_per_frame;
  const gsize stereo_size = frames * 2 * sizeof(int16_t);
  if (frames == 0 || stereo_size > static_cast<gsize>(std::numeric_limits<int>::max())) {
    gst_buffer_unmap(buf, &map_info);
    return nullptr;
  }

  int16_t *d = static_cast<int16_t*>(g_malloc(stereo_size));
  for (gsize frame = 0; frame < frames; ++frame) {
    qint64 sum = 0;
    for (gsize sample = 0; sample < samples_per_frame; ++sample) {
      // Read via memcpy rather than a typed reinterpret_cast: map_info.data is not guaranteed to be aligned to sizeof(int16_t).
      int16_t sample_value = 0;
      memcpy(&sample_value, map_info.data + (((frame * samples_per_frame) + sample) * sizeof(int16_t)), sizeof(int16_t));
      sum += sample_value;
    }
    const int16_t mixed_sample = static_cast<int16_t>(sum / static_cast<qint64>(samples_per_frame));
    d[frame * 2] = mixed_sample;
    d[(frame * 2) + 1] = mixed_sample;
  }

  gst_buffer_unmap(buf, &map_info);

  GstBuffer *stereo_buffer = gst_buffer_new_wrapped(d, stereo_size);
  GST_BUFFER_DURATION(stereo_buffer) = GST_FRAMES_TO_CLOCK_TIME(static_cast<guint64>(frames) * static_cast<guint64>(rate_divisor), static_cast<guint64>(rate));

  return stereo_buffer;

}

}  // namespace

// playbin3 can start the stream for the next uri also when it can't be played.
// That would remove the EOS sent by SendEosWhenQueueIsEmpty(), and playback would wait forever for audio which never comes, so the start of the stream is replaced with an EOS.
GstPadProbeReturn GstEnginePipeline::StreamStartProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer self) {

  Q_UNUSED(pad)

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
  if (GST_EVENT_TYPE(event) == GST_EVENT_STREAM_START && instance->next_uri_set_.load() && instance->next_uri_eos_manufactured_.load()) {
    gst_event_unref(event);
    GST_PAD_PROBE_INFO_DATA(info) = gst_event_new_eos();
  }

  return GST_PAD_PROBE_OK;

}

// rgvolume keeps the ReplayGain tags of the current track until there are new ones, so a next track without tags would be played with the gain of the current track.
// It only forgets them on EOS, so an EOS is sent to it before the stream of the next track, and the EOS is dropped after it, so the other elements continue.
GstPadProbeReturn GstEnginePipeline::ReplayGainProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer self) {

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  if (GST_EVENT_TYPE(gst_pad_probe_info_get_event(info)) != GST_EVENT_STREAM_START || !instance->next_uri_set_.load()) return GST_PAD_PROBE_OK;

  GstPad *src_pad = gst_element_get_static_pad(instance->rgvolume_, "src");
  if (src_pad) {
    const gulong drop_eos_probe_cb_id = gst_pad_add_probe(src_pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, &DropEosProbeCallback, nullptr, nullptr);
    gst_pad_send_event(pad, gst_event_new_eos());
    gst_pad_remove_probe(src_pad, drop_eos_probe_cb_id);
    gst_object_unref(src_pad);
  }

  return GST_PAD_PROBE_OK;

}

GstPadProbeReturn GstEnginePipeline::DropEosProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer data) {

  Q_UNUSED(pad)
  Q_UNUSED(data)

  return GST_EVENT_TYPE(gst_pad_probe_info_get_event(info)) == GST_EVENT_EOS ? GST_PAD_PROBE_DROP : GST_PAD_PROBE_OK;

}

// Sets the gain for the next track when its stream reaches the volume element, after the last audio of the current track, otherwise the start of the next track is played with the gain for the current track.
GstPadProbeReturn GstEnginePipeline::LoudnessNormalizationProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer self) {

  Q_UNUSED(pad)

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  if (GST_EVENT_TYPE(gst_pad_probe_info_get_event(info)) == GST_EVENT_STREAM_START && instance->next_uri_set_.load()) {
    instance->UpdateEBUR128LoudnessNormalizingGaindB(instance->next_ebur128_loudness_normalizing_gain_db_.load());
  }

  return GST_PAD_PROBE_OK;

}

// Ends the track at the end of the current section, when playback doesn't continue in the same stream.
// The audio before the end is still in the elements and the audio device after this, so an EOS is sent after it, and the track is ended when the EOS message is received, otherwise the end of the track is cut off.
// This is a blocking probe, returning GST_PAD_PROBE_OK holds the stream here until a seek or until the pipeline is stopped, otherwise the rest of the file is read as fast as possible.
GstPadProbeReturn GstEnginePipeline::SectionEndProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer self) {

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  GstBuffer *buffer = gst_pad_probe_info_get_buffer(info);
  if (!buffer) return GST_PAD_PROBE_PASS;

  const qint64 end_offset_nanosec = instance->end_offset_nanosec_.load();
  const GstClockTime timestamp = GST_BUFFER_PTS(buffer);
  const GstClockTime duration = GST_BUFFER_DURATION_IS_VALID(buffer) ? GST_BUFFER_DURATION(buffer) : 0;
  if (end_offset_nanosec <= 0 ||
      !GST_CLOCK_TIME_IS_VALID(timestamp) ||
      timestamp + duration <= static_cast<GstClockTime>(end_offset_nanosec) ||
      instance->NextUrlContinuesCurrentUrl() ||
      instance->NextUrlFollowsEndOfStream()) {
    instance->section_ended_ = false;
    return GST_PAD_PROBE_PASS;
  }

  // Play the part of the buffer which is before the end.
  if (timestamp < static_cast<GstClockTime>(end_offset_nanosec)) {
    GstAudioInfo audio_info;
    gst_audio_info_init(&audio_info);
    GstCaps *caps = gst_pad_get_current_caps(pad);
    const bool audio_info_valid = caps && gst_audio_info_from_caps(&audio_info, caps);
    if (caps) gst_caps_unref(caps);
    if (audio_info_valid) {
      GstSegment segment;
      gst_segment_init(&segment, GST_FORMAT_TIME);
      segment.stop = static_cast<guint64>(end_offset_nanosec);
      GstBuffer *clipped_buffer = gst_audio_buffer_clip(gst_buffer_ref(buffer), &segment, GST_AUDIO_INFO_RATE(&audio_info), GST_AUDIO_INFO_BPF(&audio_info));
      if (clipped_buffer && gst_pad_push(pad, clipped_buffer) != GST_FLOW_OK) {
        // Stopped, seeking or failed, pushing the buffer gives the same result to the queue.
        return GST_PAD_PROBE_PASS;
      }
    }
  }

  qLog(Debug) << "Pipeline" << instance->id() << "reached the end of the section";

  instance->section_ended_ = true;
  gst_pad_push_event(pad, gst_event_new_eos());

  return GST_PAD_PROBE_OK;

}

// When playback continues with the next section inside the buffer, the part before it is pushed, and the buffer is replaced with the rest, so the gain for the loudness normalization is changed between them.
// Returns false when the buffer can't be pushed, like when seeking or stopping.
bool GstEnginePipeline::PushBufferUntilNextSection(GstPad *pad, GstPadProbeInfo *info) const {

  GstBuffer *buffer = gst_pad_probe_info_get_buffer(info);
  if (!buffer || !GST_BUFFER_PTS_IS_VALID(buffer) || !GST_BUFFER_DURATION_IS_VALID(buffer)) return true;

  const qint64 end_offset_nanosec = end_offset_nanosec_.load();
  if (end_offset_nanosec <= 0) return true;

  const GstClockTime section_end = static_cast<GstClockTime>(end_offset_nanosec);
  const GstClockTime buffer_start = GST_BUFFER_PTS(buffer);
  const GstClockTime buffer_end = buffer_start + GST_BUFFER_DURATION(buffer);
  if (buffer_start >= section_end || buffer_end <= section_end || !NextUrlContinuesCurrentUrl()) return true;

  GstAudioInfo audio_info;
  gst_audio_info_init(&audio_info);
  GstCaps *caps = gst_pad_get_current_caps(pad);
  const bool audio_info_valid = caps && gst_audio_info_from_caps(&audio_info, caps);
  if (caps) gst_caps_unref(caps);
  if (!audio_info_valid) return true;

  const GstAudioMeta *audio_meta = gst_buffer_get_audio_meta(buffer);
  const gsize frames = audio_meta ? audio_meta->samples : gst_buffer_get_size(buffer) / static_cast<gsize>(GST_AUDIO_INFO_BPF(&audio_info));
  if (frames < 2) return true;
  const gsize frames_before = std::min(static_cast<gsize>(gst_util_uint64_scale_round(section_end - buffer_start, static_cast<guint64>(GST_AUDIO_INFO_RATE(&audio_info)), GST_SECOND)), frames - 1);
  if (frames_before == 0) return true;

  GstBuffer *buffer_before = gst_audio_buffer_truncate(gst_buffer_ref(buffer), GST_AUDIO_INFO_BPF(&audio_info), 0, frames_before);
  GST_BUFFER_DURATION(buffer_before) = section_end - buffer_start;
  if (gst_pad_push(pad, buffer_before) != GST_FLOW_OK) return false;

  GstBuffer *buffer_after = gst_audio_buffer_truncate(buffer, GST_AUDIO_INFO_BPF(&audio_info), frames_before, frames - frames_before);
  GST_BUFFER_PTS(buffer_after) = section_end;
  GST_BUFFER_DURATION(buffer_after) = buffer_end - section_end;
  GST_BUFFER_FLAG_UNSET(buffer_after, GST_BUFFER_FLAG_DISCONT | GST_BUFFER_FLAG_RESYNC);
  GST_PAD_PROBE_INFO_DATA(info) = buffer_after;

  return true;

}

GstPadProbeReturn GstEnginePipeline::BufferProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer self) {

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  if (instance->volume_ebur128_ && !instance->PushBufferUntilNextSection(pad, info)) {
    return GST_PAD_PROBE_OK;
  }

  QString format;
  bool interleaved = true;
  int channels = 1;
  int rate = 0;

  GstCaps *caps = gst_pad_get_current_caps(pad);
  if (caps) {
    GstStructure *structure = gst_caps_get_structure(caps, 0);
    if (structure) {
      format = QString::fromUtf8(gst_structure_get_string(structure, "format"));
      interleaved = qstrcmp(gst_structure_get_string(structure, "layout"), "non-interleaved") != 0;
      gst_structure_get_int(structure, "channels", &channels);
      gst_structure_get_int(structure, "rate", &rate);
    }
    gst_caps_unref(caps);
  }

  GstBuffer *buf = gst_pad_probe_info_get_buffer(info);
  if (!buf) {
    return GST_PAD_PROBE_OK;
  }
  GstBuffer *buf16 = nullptr;

  // Format label actually forwarded to consumers below: it starts as the caps format, but is corrected to "S16LE" whenever a conversion branch below actually replaces buf with a genuine int16 buffer.
  // Consumers (e.g. GstEngine::UpdateScope) rely on this label matching buf's real layout - if a conversion below fails (e.g. gst_buffer_map()), buf stays unconverted, so this must NOT be overwritten in that case.
  QString analyzer_format = format;

  qint64 end_time = -1;
  const GstClockTime timestamp = GST_BUFFER_TIMESTAMP(buf);
  if (GST_CLOCK_TIME_IS_VALID(timestamp)) {
    const quint64 duration = GST_CLOCK_TIME_IS_VALID(GST_BUFFER_DURATION(buf)) ? GST_BUFFER_DURATION(buf) : 0;
    end_time = static_cast<qint64>(timestamp + duration);
  }

  // The converted buffers don't have a timestamp.
  const GstClockTime running_time = BufferRunningTime(pad, timestamp);

  // The conversions below and the analyzer read interleaved samples.
  GstBuffer *interleaved_buf = nullptr;
  if (!interleaved && channels > 0 && rate > 0) {
    interleaved_buf = InterleaveSamples(buf);
    if (interleaved_buf) {
      buf = interleaved_buf;
    }
  }

  if (channels <= 0 || rate <= 0) {
    // Missing/invalid caps (e.g. the pad hasn't negotiated yet, or malformed stream metadata): channels is used as a divisor below in every branch, and rate as a divisor inside GST_FRAMES_TO_CLOCK_TIME, so bail out here rather than risk a division by zero or a nonsense duration in every branch below.
    if (!instance->logged_unsupported_analyzer_format_) {
      instance->logged_unsupported_analyzer_format_ = true;
      qLog(Error) << "Invalid channels or rate for the analyzer:" << channels << rate;
    }
  }
  else if (format.startsWith("S16LE"_L1)) {
    instance->logged_unsupported_analyzer_format_ = false;
  }
  else if (format.startsWith("S24LE"_L1)) {
    GstMapInfo map_info;
    if (gst_buffer_map(buf, &map_info, GST_MAP_READ)) {
      int8_t *s24 = reinterpret_cast<int8_t*>(map_info.data);
      int8_t *s24e = s24 + map_info.size;
      int samples = static_cast<int>((map_info.size / 3) / channels);  // S24LE packs each sample into 3 bytes.
      int buf16_size = samples * static_cast<int>(sizeof(int16_t)) * channels;
      int16_t *s16 = static_cast<int16_t*>(g_malloc(static_cast<gsize>(buf16_size)));
      memset(s16, 0, static_cast<size_t>(buf16_size));
      for (int i = 0; i < (samples * channels); ++i) {
        // Read the upper 16 bits of the little-endian 24-bit sample byte-wise to avoid an unaligned int16_t load.
        s16[i] = static_cast<int16_t>(static_cast<uint16_t>(static_cast<uint8_t>(s24[1])) | (static_cast<uint16_t>(static_cast<uint8_t>(s24[2])) << 8));
        s24 += 3;
        if (s24 >= s24e) break;
      }
      gst_buffer_unmap(buf, &map_info);
      buf16 = gst_buffer_new_wrapped(s16, static_cast<gsize>(buf16_size));
      GST_BUFFER_DURATION(buf16) = GST_FRAMES_TO_CLOCK_TIME(static_cast<guint64>(samples), static_cast<guint64>(rate));
      buf = buf16;
      analyzer_format = u"S16LE"_s;
    }
    instance->logged_unsupported_analyzer_format_ = false;
  }
  else if (format.startsWith("S24_32LE"_L1)) {
    GstMapInfo map_info;
    if (gst_buffer_map(buf, &map_info, GST_MAP_READ)) {
      int32_t *s32 = reinterpret_cast<int32_t*>(map_info.data);
      int32_t *s32e = s32 + (map_info.size / sizeof(int32_t));
      int32_t *s32p = s32;
      int samples = static_cast<int>((map_info.size / sizeof(int32_t)) / channels);
      int buf16_size = samples * static_cast<int>(sizeof(int16_t)) * channels;
      int16_t *s16 = static_cast<int16_t*>(g_malloc(static_cast<gsize>(buf16_size)));
      memset(s16, 0, static_cast<size_t>(buf16_size));
      for (int i = 0; i < (samples * channels); ++i) {
        int8_t *s24 = reinterpret_cast<int8_t*>(s32p);
        // Read the upper 16 bits of the little-endian 24-bit sample byte-wise to avoid an unaligned int16_t load.
        s16[i] = static_cast<int16_t>(static_cast<uint16_t>(static_cast<uint8_t>(s24[1])) | (static_cast<uint16_t>(static_cast<uint8_t>(s24[2])) << 8));
        ++s32p;
        if (s32p >= s32e) break;
      }
      gst_buffer_unmap(buf, &map_info);
      buf16 = gst_buffer_new_wrapped(s16, static_cast<gsize>(buf16_size));
      GST_BUFFER_DURATION(buf16) = GST_FRAMES_TO_CLOCK_TIME(static_cast<guint64>(samples), static_cast<guint64>(rate));
      buf = buf16;
      analyzer_format = u"S16LE"_s;
    }
    instance->logged_unsupported_analyzer_format_ = false;
  }
  else if (format.startsWith("S32LE"_L1)) {
    if (GstBuffer *converted_buffer = ConvertSamplesToInt16<int32_t>(buf, channels, rate, [](const int32_t sample) {
      return static_cast<int16_t>(sample >> 16);
    })) {
      buf16 = converted_buffer;
      buf = buf16;
      analyzer_format = u"S16LE"_s;
    }
    instance->logged_unsupported_analyzer_format_ = false;
  }
  else if (format.startsWith("F32LE"_L1)) {
    if (GstBuffer *converted_buffer = ConvertSamplesToInt16<float>(buf, channels, rate, [](const float sample) {
      // Clamp before casting - samples can exceed [-1.0, 1.0) (ReplayGain/intersample peaks, and this probe is pre-volume/pre-EQ), which would otherwise wrap on the int16 cast.
      return static_cast<int16_t>(std::clamp(sample * 32768.0F, -32768.0F, 32767.0F));
    })) {
      buf16 = converted_buffer;
      buf = buf16;
      analyzer_format = u"S16LE"_s;
    }
    instance->logged_unsupported_analyzer_format_ = false;
  }
  else if (format.startsWith("F64LE"_L1)) {
    if (GstBuffer *converted_buffer = ConvertSamplesToInt16<double>(buf, channels, rate, [](const double sample) {
      // Clamp before casting - samples can exceed [-1.0, 1.0) (ReplayGain/intersample peaks, and this probe is pre-volume/pre-EQ), which would otherwise wrap on the int16 cast.
      return static_cast<int16_t>(std::clamp(sample * 32768.0, -32768.0, 32767.0));
    })) {
      buf16 = converted_buffer;
      buf = buf16;
      analyzer_format = u"S16LE"_s;
    }
    instance->logged_unsupported_analyzer_format_ = false;
  }
  else if (!instance->logged_unsupported_analyzer_format_) {
    instance->logged_unsupported_analyzer_format_ = true;
    qLog(Error) << "Unsupported audio format for the analyzer" << format;
  }

  QList<GstBufferConsumer*> consumers;
  if (interleaved || interleaved_buf) {
    QMutexLocker l(&instance->mutex_buffer_consumers_);
    consumers = instance->buffer_consumers_;
  }

  // The analyzer reads interleaved stereo, so mono and surround sound is mixed down to stereo, otherwise the samples of the other channels would be read as later samples.
  // The analyzer always uses the same number of samples, so a high sample rate is reduced to between 44.1 and 88.2 kHz, otherwise it would show frequencies far above what can be heard, and the others squeezed together.
  const int rate_divisor = std::max(1, rate / kAnalyzerSampleRate);
  if (!consumers.isEmpty() && channels > 0 && (channels != 2 || rate_divisor > 1) && rate > 0 && analyzer_format.startsWith("S16LE"_L1)) {
    if (GstBuffer *stereo_buffer = MixInt16ToStereo(buf, channels, rate, rate_divisor)) {
      if (buf16) {
        gst_buffer_unref(buf16);
      }
      buf16 = stereo_buffer;
      buf = buf16;
    }
  }

  for (GstBufferConsumer *consumer : std::as_const(consumers)) {
    gst_buffer_ref(buf);
    consumer->ConsumeBuffer(buf, instance->id(), analyzer_format, running_time);
  }

  if (buf16) {
    gst_buffer_unref(buf16);
  }
  if (interleaved_buf) {
    gst_buffer_unref(interleaved_buf);
  }

  // Continue with the next section when the end of this buffer is after the end of this song, SectionEndProbeCallback() ends the track when there is no next section.
  const qint64 end_offset = instance->end_offset_nanosec_.load();
  if (end_offset > 0 && end_time > end_offset && instance->NextUrlContinuesCurrentUrl()) {
    // A seek which is being submitted is for the current section, the next buffer is checked again after it.
    std::unique_lock<QMutex> seek_section_lock(instance->mutex_seek_section_, std::try_to_lock);
    if (!seek_section_lock.owns_lock()) {
      return GST_PAD_PROBE_OK;
    }

    // The "next" song is actually the next segment of this file - so cheat and keep on playing, but just tell the Engine we've moved on.
    // Promote next URL+offset to current under both locks so observers see a consistent (URL, offset) pair.
    {
      QMutexLocker lock_url(&instance->mutex_url_);
      QMutexLocker lock_next_url(&instance->mutex_next_url_);
      instance->beginning_offset_nanosec_.store(instance->next_beginning_offset_nanosec_.load());
      instance->end_offset_nanosec_.store(instance->next_end_offset_nanosec_.load());
      instance->ebur128_loudness_normalizing_gain_db_.store(instance->next_ebur128_loudness_normalizing_gain_db_.load());
      instance->next_media_url_.clear();
      instance->next_stream_url_.clear();
      instance->next_gst_url_.clear();
      instance->next_beginning_offset_nanosec_.store(0);
      instance->next_end_offset_nanosec_.store(0);
      ++instance->track_changes_;
    }

    instance->UpdateEBUR128LoudnessNormalizingGaindB(instance->ebur128_loudness_normalizing_gain_db_.load());

    // The stream continues, so there is no stream start which ends the transition.
    instance->gapless_transition_ = false;

    // GstEngine will try to seek to the start of the new section, but we're already there so ignore it.
    instance->ignore_next_seek_ = true;
    Q_EMIT instance->EndOfStreamReached(instance->id(), true);
  }

  return GST_PAD_PROBE_OK;

}

void GstEnginePipeline::AboutToFinishCallback(GstPlayBin *playbin, gpointer self) {

  Q_UNUSED(playbin)

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  // Ignore about-to-finish if we're in the process of tearing down the pipeline
  // This prevents race conditions in GStreamer's decodebin3 when rapidly switching tracks
  // See: https://gitlab.freedesktop.org/gstreamer/gstreamer/-/issues/4626
  if (instance->finish_requested_.load()) {
    return;
  }

  {
    QMutexLocker l(&instance->mutex_url_);
    qLog(Debug) << "Stream from URL" << Utilities::UrlForLog(instance->gst_url_) << "about to finish.";
  }

  // When playing GME files it seems playbin3 emits about-to-finish early
  // This stops us from skipping when the song has just started.
  if (instance->position() == 0) {
    return;
  }

  // With the next uri set, the length can be for the next stream.
  instance->about_to_finish_length_nanosec_ = instance->length();
  instance->about_to_finish_ = true;

  // SetNextUrl is self-guarding: it CASes next_uri_set_ false→true so only one of any concurrent about-to-finish / PrepareNextUrl callers wins.
  instance->SetNextUrl();

  Q_EMIT instance->AboutToFinish(instance->id());

}

// Watch callback and the single dispatch point for all message-driven state mutation in this class.
// IMPORTANT: this only runs on the main thread when Qt drives the GLib default main context (i.e. the QEventDispatcherGlib build on Linux/Unix).
// On Windows and macOS Qt uses a non-GLib event dispatcher, so Application starts a dedicated GLib thread (see Application::GLibMainLoopThreadFunc) that drives the default context instead, and this callback - and every handler it calls below - then runs on THAT thread, concurrently with the main thread.
// Consequently every member touched here must stay safe against concurrent main-thread access (the state is mostly atomics/mutex-guarded), and the pipeline teardown in DisconnectCallbacks() can race an in-flight dispatch on that thread.
gboolean GstEnginePipeline::BusWatchCallback(GstBus *bus, GstMessage *msg, gpointer self) {

  Q_UNUSED(bus)

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  if (instance->thread() == QThread::currentThread()) {
    // We are already on the pipeline's own thread (the GLib default context is driven by Qt's main loop, i.e. the QEventDispatcherGlib build on Linux/Unix); handle synchronously, exactly as before.
    instance->HandleBusMessage(msg);
  }
  else {
    // We are on the dedicated GLib thread (Windows/macOS); marshal the message to the pipeline's own thread so the handlers run with the pipeline's affinity and cannot race main-thread access or teardown.
    // postEvent is thread-safe; the event refs the message and unrefs it in its destructor, so the message is released even if the event is discarded when the pipeline is destroyed.
    // The event is stamped with the current generation so it is dropped if the watch is disconnected (or replaced) before it is delivered.
    QCoreApplication::postEvent(instance, new GstBusMessageEvent(msg, instance->bus_message_generation_.load()));
  }

  return TRUE;

}

// Receives the bus messages marshalled from BusWatchCallback when it runs off the pipeline's own thread (Windows/macOS).
bool GstEnginePipeline::event(QEvent *e) {

  if (e->type() == GstBusMessageEvent::EventType()) {
    GstBusMessageEvent *bus_message_event = static_cast<GstBusMessageEvent*>(e);
    // Drop messages left over from a bus-watch session that has since been disconnected or replaced; handling them now would emit stale EOS/error/tag events for a torn-down pipeline.
    if (bus_message_event->generation() == bus_message_generation_.load()) {
      HandleBusMessage(bus_message_event->message());
    }
    return true;
  }

  return QObject::event(e);

}

// Dispatches a single bus message to the handlers below; always runs on the pipeline's own thread (called directly from BusWatchCallback on Linux, via a posted event on Windows/macOS).
void GstEnginePipeline::HandleBusMessage(GstMessage *msg) {

  switch (GST_MESSAGE_TYPE(msg)) {
    case GST_MESSAGE_EOS:
      Q_EMIT EndOfStreamReached(id(), false);
      break;

    case GST_MESSAGE_TAG:
      TagMessageReceived(msg);
      break;

    case GST_MESSAGE_ERROR:
      ErrorMessageReceived(msg);
      break;

    case GST_MESSAGE_ELEMENT:
      ElementMessageReceived(msg);
      break;

    case GST_MESSAGE_STATE_CHANGED:
      StateChangedMessageReceived(msg);
      break;

    case GST_MESSAGE_BUFFERING:
      BufferingMessageReceived(msg);
      break;

    case GST_MESSAGE_STREAM_COLLECTION:
      StreamCollectionMessageReceived(msg);
      break;

    case GST_MESSAGE_STREAM_START:
      StreamStartMessageReceived();
      break;

    default:
      break;
  }

}

// Sync handler runs on the GStreamer streaming thread.
// Only do work here that genuinely needs streaming-thread context. Everything else is passed through with GST_BUS_PASS so it is delivered to BusWatchCallback (which runs on the main thread on Linux, but on the dedicated GLib thread on Windows/macOS - see the note there).
GstBusSyncReply GstEnginePipeline::BusSyncCallback(GstBus *bus, GstMessage *msg, gpointer self) {

  Q_UNUSED(bus)

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  // STREAM_STATUS install of the task enter callback must happen on the streaming thread, so handle it here and let it propagate too.
  if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_STREAM_STATUS) {
    instance->StreamStatusMessageReceived(msg);
  }

  return GST_BUS_PASS;

}

void GstEnginePipeline::StreamStatusMessageReceived(GstMessage *msg) {

  GstStreamStatusType type = GST_STREAM_STATUS_TYPE_CREATE;
  GstElement *owner = nullptr;
  gst_message_parse_stream_status(msg, &type, &owner);

  if (type == GST_STREAM_STATUS_TYPE_CREATE) {
    const GValue *val = gst_message_get_stream_status_object(msg);
    if (G_VALUE_TYPE(val) == GST_TYPE_TASK) {
      GstTask *task = static_cast<GstTask*>(g_value_get_object(val));
      gst_task_set_enter_callback(task, &TaskEnterCallback, this, nullptr);
    }
  }

}

void GstEnginePipeline::StreamStartMessageReceived() {

  raw_stream_metadata_ = EngineMetadata();

  // Atomically claim the "next URL has started" transition. If two streaming threads observe the same start they'd otherwise both promote next→current.
  bool expected = true;
  if (!next_uri_set_.compare_exchange_strong(expected, false)) {
    return;
  }

  next_uri_reset_ = false;
  missing_plugin_message_.clear();
  {
    QMutexLocker lock_url(&mutex_url_);
    QMutexLocker lock_next_url(&mutex_next_url_);
    qLog(Debug) << "Stream changed from URL" << Utilities::UrlForLog(gst_url_) << "to" << Utilities::UrlForLog(next_gst_url_);
    media_url_ = next_media_url_;
    stream_url_ = next_stream_url_;
    gst_url_ = next_gst_url_;
    next_stream_url_.clear();
    next_media_url_.clear();
    next_gst_url_.clear();
    beginning_offset_nanosec_.store(next_beginning_offset_nanosec_.load());
    end_offset_nanosec_.store(next_end_offset_nanosec_.load());
    ebur128_loudness_normalizing_gain_db_.store(next_ebur128_loudness_normalizing_gain_db_.load());
    next_beginning_offset_nanosec_.store(0);
    next_end_offset_nanosec_.store(0);
    ++track_changes_;
  }

  // The new track may have a different sample rate, which makes the sink renegotiate in place and can reset the device stream volume/mute (the audio goes silent, or unmutes, while playback continues).
  // ElementAddedCallback re-applies volume and mute only when the sink element is re-added (the new-pipeline / crossfade path), which does not happen during gapless playback, so re-assert them here on the new stream.
  ReapplyVolume();
  ReapplyMute();

  // Clear the transition flag only after re-asserting, so NotifyVolumeCallback/NotifyMuteCallback keep ignoring the renegotiation's reset for the whole transition.
  about_to_finish_ = false;
  gapless_transition_ = false;

  Q_EMIT EndOfStreamReached(id(), true);

}

void GstEnginePipeline::TaskEnterCallback(GstTask *task, GThread *thread, gpointer self) {

  Q_UNUSED(task)
  Q_UNUSED(thread)
  Q_UNUSED(self)

#ifdef Q_OS_UNIX
  sched_param param{};
  memset(&param, 0, sizeof(param));
  param.sched_priority = 40;
  pthread_setschedparam(pthread_self(), SCHED_RR, &param);
#endif

#ifdef Q_OS_WIN32
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#endif

}

// Ends the current track when it finished playing, instead of continuing with the next uri, which is not playable, is missing a plugin, or has video.
// Returns false when that was already done for the next uri.
// A track is still playing, so errors for the next uri are ignored so it can play until the end.
// But there is no message sent to the bus when the current track finishes, we have to add an EOS ourself.
// Also for a missing plugin, playbin3 only sends an error after the message for it when none of the streams can be played.
// Repeated messages can arrive for the same failed next-URI (e.g. from multiple internal elements), but only the first should manufacture an EOS; the guard is reset per next-URI cycle in SetNextUrl().
bool GstEnginePipeline::EndTrackBeforeNextUrl() {

  bool expected = false;
  if (!next_uri_eos_manufactured_.compare_exchange_strong(expected, true)) {
    return false;
  }

  // The next track can't be played, so there is no transition to it.
  gapless_transition_ = false;

  // When playback is paused and resumed, playbin tries to load the next uri again, so it never gets back to PLAYING, and doesn't send the EOS message when the current track finished.
  // The EOS of the audio sink is forwarded in any state, see ElementMessageReceived().
  if (!UsesPlaybin3()) {
    g_object_set(G_OBJECT(pipeline_), "message-forward", TRUE, nullptr);
  }

  // No more audio arrives which fills the queue, and it doesn't run empty while paused for buffering.
  FinishBuffering();

  SendEosWhenQueueIsEmpty();

  return true;

}

// The end of the current track can still be in the elements before the audio bin when the next uri fails, it's only let in when there is room in the queue, and everything which arrives after the EOS is dropped.
// The current track is completely read then, so the queue only runs empty when all of it arrived, and the EOS is sent after that, otherwise the end of the track is cut off.
// gst_pad_send_event() is a serialized event, so the EOS only reaches the sink (and surfaces as a real GST_MESSAGE_EOS) after the audio which is still downstream of the queue.
// The call itself can block the caller on that pad's stream lock.
// Doing this on the main thread could freeze the UI, or deadlock it outright if the sink is also stalled waiting on a state change that can only be observed on the main thread.
// So it is dispatched on shared_pad_send_threadpool(), a pool kept separate from state_threadpool_ (used by SetState()) so a long-blocked pad send can never starve state-change requests.
void GstEnginePipeline::SendEosWhenQueueIsEmpty() {

  // A seek reverts the next uri, so the current track is played again, and it's not ended.
  if (!audioqueue_ || finish_requested_.load() || !EndingTrackBeforeNextUrl()) return;

  // The EOS doesn't arrive when the audio bin is stopped, so the track is ended here, but not while paused.
  const bool audiobin_stopped = AudioBinIsStopped();
  if (audiobin_stopped && target_state_.load() == GST_STATE_PLAYING) {
    qLog(Debug) << "Pipeline" << id() << "stopped the audio output, ending the current track";
    Q_EMIT EndOfStreamReached(id(), false);
    return;
  }

  if (audiobin_stopped || !QueueIsEmpty()) {
    QTimer::singleShot(kQueueEmptyCheckIntervalMsec, this, &GstEnginePipeline::SendEosWhenQueueIsEmpty);
    return;
  }

  GstPad *pad = gst_element_get_static_pad(audiobin_, "sink");
  if (pad) {
    QFuture<gboolean> future = QtConcurrent::run(shared_pad_send_threadpool(), [pad]() {
      const gboolean result = gst_pad_send_event(pad, gst_event_new_eos());
      gst_object_unref(pad);
      return result;
    });
    QMutexLocker locker(&mutex_pending_pad_send_events_);
    pending_pad_send_events_.append(future);
  }

}

// Returns true when the next uri failed, and the current track is ended when it finished playing.
bool GstEnginePipeline::EndingTrackBeforeNextUrl() const {

  return next_uri_set_.load() && next_uri_eos_manufactured_.load() && !next_uri_need_reset_.load();

}

// The audio can still be played when only the decoder for another stream is missing, like the video in a video file.
// If nothing in the file can be played, an error follows, ErrorMessageReceived() then uses the message, since it says which plugin is missing.
void GstEnginePipeline::ElementMessageReceived(GstMessage *msg) {

  const GstStructure *structure = gst_message_get_structure(msg);

  // The normal EOS message can follow this, the engine ignores that because the pipeline is finished.
  if (gst_structure_has_name(structure, "GstBinForwarded")) {
    GstMessage *forwarded_msg = nullptr;
    gst_structure_get(structure, "message", GST_TYPE_MESSAGE, &forwarded_msg, nullptr);
    if (!forwarded_msg) return;
    const bool eos = GST_MESSAGE_TYPE(forwarded_msg) == GST_MESSAGE_EOS;
    gst_message_unref(forwarded_msg);
    if (eos && (EndingTrackBeforeNextUrl() || section_ended_.load())) {
      Q_EMIT EndOfStreamReached(id(), false);
    }
    return;
  }

  if (gst_structure_has_name(structure, "missing-plugin")) {
    gchar *description = gst_missing_plugin_message_get_description(msg);
    gchar *detail = gst_missing_plugin_message_get_installer_detail(msg);
    const QString message = QLatin1String("Missing GStreamer plugin for %1 (%2)").arg(QString::fromUtf8(description)).arg(QString::fromUtf8(detail));
    g_free(description);
    g_free(detail);
    if (pipeline_active_.load() && next_uri_set_.load()) {
      if (EndTrackBeforeNextUrl()) {
        qLog(Warning) << "Ignoring" << message << "when loading next track";
      }
      return;
    }
    if (IsMissingDecoderForOtherThanAudio(structure)) {
      qLog(Warning) << message;
      missing_plugin_message_ = message;
      return;
    }
    Q_EMIT Error(id(), static_cast<int>(GST_CORE_ERROR), GST_CORE_ERROR_MISSING_PLUGIN, message, QString());
  }

}

bool GstEnginePipeline::IsMissingDecoderForOtherThanAudio(const GstStructure *structure) {

  if (g_strcmp0(gst_structure_get_string(structure, "type"), "decoder") != 0) {
    return false;
  }

  const GValue *value = gst_structure_get_value(structure, "detail");
  if (!value || !GST_VALUE_HOLDS_CAPS(value)) {
    return false;
  }

  const GstCaps *caps = gst_value_get_caps(value);
  if (!caps || gst_caps_get_size(caps) == 0) {
    return false;
  }

  return !g_str_has_prefix(gst_structure_get_name(gst_caps_get_structure(caps, 0)), "audio/");

}

// The next track only reaches the audio bin after its stream started, so while the next uri is set, an error from an element in the audio bin, like when the audio device is disconnected, is for the current track.
bool GstEnginePipeline::IsFromAudioBin(GstMessage *msg) const {
  return audiobin_ && GST_MESSAGE_SRC(msg) && gst_object_has_as_ancestor(GST_MESSAGE_SRC(msg), GST_OBJECT(audiobin_));
}

void GstEnginePipeline::ErrorMessageReceived(GstMessage *msg) {

  GError *error = nullptr;
  gchar *debugs = nullptr;

  gst_message_parse_error(msg, &error, &debugs);
  GQuark domain = 0;
  int code = 0;
  QString message;
  if (error) {
    domain = error->domain;
    code = error->code;
    // Messages can contain the stream URL, with credentials in its query for streaming services.
    message = Utilities::RedactUrls(QString::fromUtf8(error->message));
    g_error_free(error);
  }
  QString debugstr = Utilities::RedactUrls(QString::fromUtf8(debugs));
  g_free(debugs);

  if (pipeline_active_.load() && next_uri_set_.load() && !IsFromAudioBin(msg) && (domain == GST_CORE_ERROR || domain == GST_RESOURCE_ERROR || domain == GST_STREAM_ERROR)) {
    if (EndTrackBeforeNextUrl()) {
      qLog(Info) << "Ignoring error" << domain << code << message << debugstr << "when loading next track";
    }
    return;
  }

  qLog(Error) << __FUNCTION__ << "ID:" << id() << "Domain:" << domain << "Code:" << code << "Error:" << message;
  qLog(Error) << __FUNCTION__ << "ID:" << id() << "Domain:" << domain << "Code:" << code << "Debug:" << debugstr;

  if (domain == GST_CORE_ERROR && code == GST_CORE_ERROR_MISSING_PLUGIN && !missing_plugin_message_.isEmpty()) {
    message = missing_plugin_message_;
  }

#ifdef HAVE_SPOTIFY
  // The Spotify plugin only reports "Resource not found." with "track is not available" in the debug message, which doesn't tell the user why.
  if (domain == GST_RESOURCE_ERROR && code == GST_RESOURCE_ERROR_NOT_FOUND && GST_IS_ELEMENT(GST_MESSAGE_SRC(msg))) {
    GstElementFactory *factory = gst_element_get_factory(GST_ELEMENT(GST_MESSAGE_SRC(msg)));
    if (factory && g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)), "spotifyaudiosrc") == 0) {
      const QVersionNumber minimum_version(SpotifySettings::kMinimumGstPluginVersionMajor, SpotifySettings::kMinimumGstPluginVersionMinor, SpotifySettings::kMinimumGstPluginVersionMicro);
      message = tr("The track is not available from Spotify. This happens for every track when the GStreamer Spotify plugin is older than version %1, or when the account doesn't have Spotify Premium. Some tracks are also not available in every country.").arg(minimum_version.toString());
    }
  }
#endif

#ifdef Q_OS_WIN32
  // Ignore non-error received for directsoundsink: "IDirectSoundBuffer_GetStatus The operation completed successfully"
  if (code == GST_RESOURCE_ERROR_OPEN_WRITE && message.contains(QLatin1String("IDirectSoundBuffer_GetStatus The operation completed successfully."))) {
    return;
  }
#endif

  Q_EMIT Error(id(), static_cast<int>(domain), code, message, debugstr);

}

void GstEnginePipeline::TagMessageReceived(GstMessage *msg) {

  if (ignore_tags_.load()) return;

  GstTagList *taglist = nullptr;
  gst_message_parse_tag(msg, &taglist);

  const bool has_title = gst_tag_list_get_tag_size(taglist, GST_TAG_TITLE) > 0;
  const bool has_artist = gst_tag_list_get_tag_size(taglist, GST_TAG_ARTIST) > 0;
  const bool has_album = gst_tag_list_get_tag_size(taglist, GST_TAG_ALBUM) > 0;

  bool title_changed = false;
  if (has_title) {
    const QString title = ParseStrTag(taglist, GST_TAG_TITLE);
    // A new title is a new song, so the artist and album of the previous song are not kept when the message doesn't have them, then the title can be split again.
    // An artist or album replaced by a message since the last title belongs to the new song, its title just came in a separate message.
    title_changed = title != raw_stream_metadata_.title;
    if (title_changed || has_artist || has_album) {
      // The title of a message without an artist and album can still be split when an artist or album is kept from the messages before it.
      // A title with an explicit artist or album is never split, also when it's the same title again.
      raw_stream_split_title_ = !raw_stream_metadata_.title.isEmpty() && !has_artist && !has_album && (raw_stream_artist_received_ || raw_stream_album_received_);
    }
    if (!raw_stream_metadata_.title.isEmpty() && title_changed) {
      if (!has_artist && !raw_stream_artist_received_) raw_stream_metadata_.artist.clear();
      if (!has_album && !raw_stream_album_received_) raw_stream_metadata_.album.clear();
    }
    raw_stream_metadata_.title = title;
    // The same title again, like with a bitrate update, is not the new song yet.
    if (title_changed || has_artist) raw_stream_artist_received_ = false;
    if (title_changed || has_album) raw_stream_album_received_ = false;
  }
  if (has_artist) {
    const QString artist = ParseStrTag(taglist, GST_TAG_ARTIST);
    // An artist which fills in an empty artist, or which is the artist already parsed from the title, completes the current song, also when it replaces a different artist received before it.
    if (!has_title) raw_stream_artist_received_ = !parsed_stream_artist_.isEmpty() && artist != parsed_stream_artist_;
    raw_stream_metadata_.artist = artist;
  }
  if (gst_tag_list_get_tag_size(taglist, GST_TAG_COMMENT) > 0) {
    raw_stream_metadata_.comment = ParseStrTag(taglist, GST_TAG_COMMENT);
  }
  if (has_album) {
    const QString album = ParseStrTag(taglist, GST_TAG_ALBUM);
    if (!has_title) raw_stream_album_received_ = !parsed_stream_album_.isEmpty() && album != parsed_stream_album_;
    raw_stream_metadata_.album = album;
  }
  if (gst_tag_list_get_tag_size(taglist, GST_TAG_BITRATE) > 0) {
    raw_stream_metadata_.variable_bitrate = static_cast<int>(ParseUIntTag(taglist, GST_TAG_BITRATE) / 1000);
  }
  if (gst_tag_list_get_tag_size(taglist, GST_TAG_LYRICS) > 0) {
    raw_stream_metadata_.lyrics = ParseStrTag(taglist, GST_TAG_LYRICS);
  }

  EngineMetadata engine_metadata = raw_stream_metadata_;
  if (engine_metadata.variable_bitrate < 0) engine_metadata.variable_bitrate = 0;
  engine_metadata.type = EngineMetadata::Type::Current;
  {
    QMutexLocker l(&mutex_url_);
    engine_metadata.media_url = media_url_;
    engine_metadata.stream_url = stream_url_;
  }

  if (raw_stream_split_title_) {
    EngineMetadata title_metadata;
    title_metadata.title = raw_stream_metadata_.title;
    StreamMetadataParser::Parse(title_metadata);
    engine_metadata.title = title_metadata.title;
    if (engine_metadata.artist.isEmpty()) engine_metadata.artist = title_metadata.artist;
    if (engine_metadata.album.isEmpty()) engine_metadata.album = title_metadata.album;
  }
  else {
    // The title is only parsed once, parsing the title from JSON again would split a title containing a separator.
    StreamMetadataParser::Parse(engine_metadata);
  }

  // A value received for the next song is not the value of the current song, and it also stops the title from being split, which would lose the other value.
  if (title_changed || (has_artist && !raw_stream_artist_received_)) parsed_stream_artist_ = engine_metadata.artist;
  if (title_changed || (has_album && !raw_stream_album_received_)) parsed_stream_album_ = engine_metadata.album;

  gst_tag_list_unref(taglist);

  Q_EMIT MetadataFound(id(), engine_metadata);

}

QString GstEnginePipeline::ParseStrTag(GstTagList *list, const char *tag) {

  gchar *data = nullptr;
  bool success = gst_tag_list_get_string(list, tag, &data);

  QString ret;
  if (success && data) {
    ret = QString::fromUtf8(data);
    g_free(data);
  }
  return ret.trimmed();

}

guint GstEnginePipeline::ParseUIntTag(GstTagList *list, const char *tag) {

  guint data = 0;
  bool success = gst_tag_list_get_uint(list, tag, &data);

  guint ret = 0;
  if (success && data) ret = data;
  return ret;

}

// The next URL was set before it was known that it has video, see RemoveNextUrlWithVideo(), so the current track is ended when the rest of it was played, and the video is played with a new pipeline.
void GstEnginePipeline::StreamCollectionMessageReceived(GstMessage *msg) {

  if (!UsesPlaybin3() || !next_uri_set_.load() || next_uri_need_reset_.load()) return;

  GstStreamCollection *collection = nullptr;
  gst_message_parse_stream_collection(msg, &collection);
  if (!collection) return;

  bool has_video = false;
  for (guint i = 0; i < gst_stream_collection_get_size(collection); ++i) {
    if (gst_stream_get_stream_type(gst_stream_collection_get_stream(collection, i)) & GST_STREAM_TYPE_VIDEO) {
      has_video = true;
      break;
    }
  }
  gst_object_unref(collection);

  if (has_video && EndTrackBeforeNextUrl()) {
    qLog(Debug) << "Next stream has video, playing it with a new pipeline";
  }

}

void GstEnginePipeline::StateChangedMessageReceived(GstMessage *msg) {

  if (!pipeline_ || msg->src != GST_OBJECT(pipeline_)) {
    // We only care about state changes of the whole pipeline.
    return;
  }

  GstState old_state = GST_STATE_NULL, new_state = GST_STATE_NULL, pending = GST_STATE_NULL;
  gst_message_parse_state_changed(msg, &old_state, &new_state, &pending);

  qLog(Debug) << "Pipeline state changed from" << GstStateText(old_state) << "to" << GstStateText(new_state);

  // Cache the pipeline's state so state() can answer without a blocking gst_element_get_state() call.
  current_state_ = new_state;

  // The pipeline prerolled again after a seek reset, or it was stopped.
  // Not a preroll which was queued before the reset went to READY, the READY handler clears the request to reset first.
  if ((old_state == GST_STATE_READY && new_state == GST_STATE_PAUSED && !next_uri_need_reset_.load()) || new_state == GST_STATE_NULL) {
    seek_reset_preroll_pending_ = false;
  }

  const bool pipeline_active = new_state == GST_STATE_PAUSED || new_state == GST_STATE_PLAYING;
  if (pipeline_active != pipeline_active_.load()) {
    pipeline_active_ = pipeline_active;
    qLog(Debug) << "Pipeline is" << (pipeline_active ? "active" : "inactive");
  }

  if (new_state == GST_STATE_NULL && finish_requested_.load()) {
    bool expected = false;
    if (finished_.compare_exchange_strong(expected, true)) {
      Q_EMIT Finished();
    }
    return;
  }

  // SetVolume is idempotent (it checks volume_set_ under mutex_volume_) so it is safe to call here even if a concurrent path also calls it.
  if (pipeline_connected_.load() && pipeline_active_.load()) {
    if (!volume_set_.load()) {
      SetVolume(volume_percent_.load());
    }
    if (!mute_set_.load()) {
      SetMute(muted_.load());
    }
  }

  // Warm-up delay for a fresh start without an offset: the pipeline has prerolled (the audio device is now open), so wait before starting playback to let the device (DAC) become ready, then go to PLAYING.
  // (The offset/seek start applies the same delay from Seek() once the seek completes.)
  // Not when going down to PAUSED on the way to READY for the reset of the next uri, the pipeline prerolls again after that, otherwise the warm-up elapses before it, and playback is not started.
  if (new_state == GST_STATE_PAUSED && !next_uri_need_reset_.load() && device_warmup_pending_.exchange(false)) {
    // A seek requested while prerolling is applied first, otherwise playback starts from the wrong position, Seek() then starts playback after the warm-up.
    // Also a seek which is taken, but not applied yet, like by the pad callback, which can run on a streaming thread.
    // When buffering, the seek is applied when buffering finished, otherwise the warm-up can elapse, and playback start, before the seek.
    if (pending_seek_nanosec_.load() != -1 || queued_seeks_.load() > 0) {
      // The request to play is from the warm-up now, not from buffering.
      pending_state_from_buffering_ = false;
      pending_state_ = GST_STATE_PLAYING;
      device_warmup_after_seek_ = true;
      if (!buffering_.load()) {
        ProcessPendingSeek(new_state);
      }
      return;
    }
    StartPlaybackAfterWarmup();
    return;
  }

  if (next_uri_set_.load() && next_uri_need_reset_.load() && new_state == GST_STATE_READY && pending_seek_nanosec_.load() != -1) {
    qLog(Debug) << "Reverting next uri and going to pause state.";
    next_uri_set_ = false;
    // There is no transition to the next stream now.
    gapless_transition_ = false;
    // The uri is set without holding the lock for it, setting it can set up the source right away, like when a state change is in progress, and callbacks which run then can take the lock too.
    QByteArray gst_url;
    {
      QMutexLocker l(&mutex_url_);
      gst_url = gst_url_;
    }
    g_object_set(G_OBJECT(pipeline_), "uri", gst_url.constData(), nullptr);
    // The next stream can already have reached the volume element.
    UpdateEBUR128LoudnessNormalizingGaindB(ebur128_loudness_normalizing_gain_db_.load());
    // The seek still waits for the reset, so the flag for it is set before the flag for requesting it is cleared, otherwise the pad callback can take the seek in between.
    next_uri_reset_ = true;
    next_uri_need_reset_ = false;
    // A newer request to play while going to READY is applied after the seek, the pipeline prerolls paused first, otherwise it is replaced by that, and the pipeline stays paused.
    if (target_state_.load() == GST_STATE_PLAYING) {
      pending_state_ = GST_STATE_PLAYING;
    }
    SetStateAsync(GST_STATE_PAUSED);
    return;
  }

  // The next stream started before the pipeline went to READY for reverting the next uri, so the stream start already moved on to the next track, and the seek was for the previous track.
  // The next track is played from the start, in the state the pipeline was in before the seek, otherwise the pipeline stayed in READY.
  if (!next_uri_set_.load() && next_uri_need_reset_.load() && new_state == GST_STATE_READY) {
    qLog(Debug) << "Next stream started before the next uri was reverted, playing the next track from the start.";
    {
      // Only the seek for the previous track is dropped, a start offset requested with Play() for the next track, like for a CUE section, has no expected track changes, and is applied when the pipeline is prerolled.
      QMutexLocker l(&mutex_pending_seek_);
      if (pending_seek_track_changes_ >= 0 && pending_seek_track_changes_ != track_changes_.load()) {
        pending_seek_track_changes_ = -1;
        pending_seek_nanosec_ = -1;
      }
    }
    // The uri is not set, the uri of the pipeline is already the uri of the next track, which is the current track since the stream started, and the pipeline can already be prerolling again for a newer state request, where setting the uri queues the track again.
    next_uri_need_reset_ = false;
    GstState previous_state = pending_seek_ready_previous_state_.exchange(GST_STATE_NULL);
    if (previous_state == GST_STATE_NULL) {
      previous_state = GST_STATE_PLAYING;
    }
    bool superseded = false;
    {
      QMutexLocker locker(&mutex_set_state_async_);
      superseded = set_state_request_generation_ != pending_seek_ready_state_request_generation_;
    }
    // A newer state was requested while going to READY, like a pause or Play() for the next track, that request is applied after READY, so the state from before the seek is not restored over it.
    if (superseded) {
      qLog(Debug) << "Not restoring" << GstStateText(previous_state) << "a newer state was requested.";
      // The buffering of the previous source is ended, otherwise the source for the next track ends it and starts playback over the newer request, a newer request to play is still applied when the pipeline is prerolled.
      // The request to resume playback when buffering finished is replaced by the newer request too, also when buffering already finished, the request then waited for the reset.
      if (pending_state_from_buffering_.exchange(false)) {
        pending_state_ = GST_STATE_NULL;
      }
      if (buffering_.exchange(false)) {
        Q_EMIT BufferingFinished();
      }
      // The newer request was not applied while going to READY, so it is applied now.
      const GstState target_state = target_state_.load();
      if (target_state == GST_STATE_PAUSED || target_state == GST_STATE_PLAYING) {
        SetStateAsync(target_state);
      }
      return;
    }
    // Going to READY closed the audio device, so it is warmed up again before playing, like for Play(), also when buffering, the source for the next track ends buffering.
    // A request to play when buffering finished, from buffering which started while playing, is replaced by the warm-up, otherwise it starts playback before the warm-up elapsed.
    // Also when paused while going to READY, playback is then held when the pipeline is prerolled, and when unpaused before that, the warm-up starts after prerolling.
    // Also with a seek for the next track, which was requested after the next stream started, so the pipeline is prerolled, and the seek applied before playback starts, also without the warm-up.
    // Also when that seek is taken, but not applied yet, like by the pad callback, which can run on a streaming thread, and take it right after the flag for the reset was cleared.
    if (previous_state == GST_STATE_PLAYING && (device_warmup_duration_ms_ > 0 || paused_before_playing_.load() || pending_seek_nanosec_.load() != -1 || queued_seeks_.load() > 0)) {
      pending_state_ = GST_STATE_NULL;
      device_warmup_pending_ = true;
      SetStateAsync(GST_STATE_PAUSED);
      return;
    }
    // Buffering started while going to READY, so the pipeline stays paused, and playback is resumed when buffering finished.
    if (previous_state == GST_STATE_PLAYING && buffering_.load()) {
      pending_state_ = GST_STATE_PLAYING;
      SetStateAsync(GST_STATE_PAUSED);
      return;
    }
    // The track was paused, the source for the next track ends buffering and starts playback when the pipeline is buffering, so the buffering of the previous source is ended here, and the track stays paused.
    if (previous_state != GST_STATE_PLAYING && buffering_.exchange(false)) {
      pending_state_ = GST_STATE_NULL;
      Q_EMIT BufferingFinished();
    }
    SetStateAsync(previous_state);
    return;
  }

  if (pipeline_active_.load() && !buffering_.load() && !next_uri_need_reset_.load()) {
    if (pending_seek_nanosec_.load() != -1) {
      ProcessPendingSeek(new_state);
      // The queued seek starts playback, also when it is skipped, like after a section change, otherwise the pipeline stays paused.
      // Checked after the state to restore after a reset was resolved, which can be a request to play.
      if (queued_seeks_.load() > 0 && pending_state_.load() == GST_STATE_PLAYING) {
        device_warmup_after_seek_ = true;
      }
    }
    // A seek which is taken, but not applied yet, like by the pad callback, which can run on a streaming thread, starts playback when it was applied, also when it is skipped, otherwise playback starts before the seek.
    else if (queued_seeks_.load() > 0) {
      if (pending_state_.load() == GST_STATE_PLAYING) {
        device_warmup_after_seek_ = true;
      }
    }
    // The queued seek starts playback after the warm-up, so the request to play is kept for it.
    else if (!device_warmup_after_seek_.load()) {
      const GstState requested_state = pending_state_.exchange(GST_STATE_NULL);
      if (requested_state == GST_STATE_PLAYING && paused_before_playing_.load()) {
        play_held_ = true;
      }
      else if (requested_state != GST_STATE_NULL) {
        SetStateAsync(requested_state);
      }
    }
  }

  SharedPtr<QTimeLine> fader;
  {
    QMutexLocker l(&mutex_fader_);
    fader = fader_;
  }
  if (pipeline_active_.load() && fader && fader_active_.load() && !fader_running_.load() && new_state == GST_STATE_PLAYING) {
    qLog(Debug) <<  "Pipeline" << id() << "Resuming fader";
    ResumeFaderAsync();
  }

}

void GstEnginePipeline::BufferingMessageReceived(GstMessage *msg) {

  // Only handle buffering messages from the queue2 element in audiobin - not the one that's created automatically by playbin.
  if (GST_ELEMENT(GST_MESSAGE_SRC(msg)) != audioqueue_) {
    return;
  }

  int percent = 0;
  gst_message_parse_buffering(msg, &percent);

  // The queue runs empty before the track is ended, or it's not read anymore after the end of the section, pausing would stop that.
  if (percent < 100 && (EndingTrackBeforeNextUrl() || section_ended_.load())) {
    return;
  }

  // The next stream arrived, or the wait for it starts again.
  ++next_stream_wait_generation_;

  // Buffering finished when the source for a newer state request was set up before this is replaced by this.
  // Not while waiting for the next stream, the queue is not filled before it arrives, so buffering which started before the source for it was set up is still finished.
  const bool waiting_for_next_stream = percent < 100 && gapless_transition_.load();
  if (!waiting_for_next_stream) {
    ++buffering_generation_;
  }

  if (percent < 100 && !buffering_.load()) {
    // If we're near the end of the track and about-to-finish has been signaled, ignore buffering messages to prevent getting stuck in buffering state.
    // This can happen with local files where spurious buffering messages appear near the end while the next track is being prepared for gapless playback.
    if (about_to_finish_.load()) {
      const qint64 current_position = position();
      const qint64 track_length = length();
      // Ignore buffering if we're within kIgnoreBufferingNearEndSeconds of the end
      if (track_length > 0 && current_position > 0 && (track_length - current_position) < kIgnoreBufferingNearEndSeconds * kNsecPerSec) {
        qLog(Debug) << "Ignoring buffering message near end of track (position:" << current_position << "length:" << track_length << ")";
        return;
      }
    }

    if (waiting_for_next_stream) {
      if (percent == 0) {
        WaitForNextStream();
      }
      return;
    }

    StartBuffering();
  }
  else if (percent == 100 && buffering_.load()) {
    FinishBuffering();
  }
  else if (buffering_.load()) {
    Q_EMIT BufferingProgress(percent);
  }

}

// The current track is completely read when the next URL is set, so the queue runs low because it waits for the next stream, pausing then only delays the end of the current track until the next stream arrives.
// When the queue is empty, only the audio which already left the queue remains, so playback is paused after that, otherwise the clock continues without audio, and the start of the next track is skipped when it arrives.
void GstEnginePipeline::WaitForNextStream() {

  const int remaining_msec = static_cast<int>(std::clamp((length() - position()) / kNsecPerMsec, static_cast<qint64>(0), static_cast<qint64>(kMaxNextStreamWaitDelayMsec)));
  const quint64 next_stream_wait_generation = next_stream_wait_generation_;
  QTimer::singleShot(remaining_msec, Qt::PreciseTimer, this, [this, next_stream_wait_generation]() {
    if (next_stream_wait_generation != next_stream_wait_generation_ || !gapless_transition_.load() || buffering_.load()) return;
    // The next stream can have arrived, or playback was paused, without a message from playbin.
    if (!UsesPlaybin3() && (!QueueIsEmpty() || !AudioSinkIsPlaying())) {
      WaitForNextStreamWhenQueueIsEmpty();
      return;
    }
    StartBuffering();
  });

}

// playbin holds back the messages from the queue until the next stream started, so the queue is checked here instead.
// Not while paused, the sink then keeps the last audio of the current track, so the next stream can't start, and playbin never sends the message that buffering finished.
// Without a low watermark, the queue doesn't send that message.
void GstEnginePipeline::WaitForNextStreamWhenQueueIsEmpty() {

  if (!audioqueue_ || finish_requested_.load() || !gapless_transition_.load() || buffering_.load() || buffer_low_watermark_ <= 0.0) return;

  if (QueueIsEmpty() && AudioSinkIsPlaying()) {
    WaitForNextStream();
    return;
  }

  QTimer::singleShot(kQueueEmptyCheckIntervalMsec, this, &GstEnginePipeline::WaitForNextStreamWhenQueueIsEmpty);

}

bool GstEnginePipeline::QueueIsEmpty() const {

  guint queued_bytes = 0;
  g_object_get(G_OBJECT(audioqueue_), "current-level-bytes", &queued_bytes, nullptr);

  return queued_bytes == 0;

}

// The state of the pipeline can't be used, when playback is resumed while playbin waits for the next stream, that stays paused until the next stream arrives.
bool GstEnginePipeline::AudioSinkIsPlaying() const {

  return audiosink_ && GST_STATE(audiosink_) == GST_STATE_PLAYING && target_state_.load() == GST_STATE_PLAYING;

}

// playbin stops the audio bin when the next uri has no audio, although the current track is still playing.
bool GstEnginePipeline::AudioBinIsStopped() const {

  return audiobin_ && GST_STATE(pipeline_) >= GST_STATE_PAUSED && GST_STATE(audiobin_) < GST_STATE_PAUSED;

}

void GstEnginePipeline::StartBuffering() {

  const GstState current_state = state();

  qLog(Debug) << "Buffering started";
  buffering_ = true;
  Q_EMIT BufferingStarted();
  // The state can still be PLAYING from an older transition when PAUSED was already requested, like by Play() waiting for a seek, the pipeline is then not paused again, otherwise that transition replaces the request to play after the seek or cancels the warm-up.
  // Also when PLAYING is requested, but not applied yet, like after a seek reset, otherwise playback starts while buffering.
  // Not when the pipeline was paused before a seek reset, the state can still be PLAYING when the pause was requested right before the seek, otherwise playback is resumed over the pause when buffering finished.
  const bool paused_before_seek_reset = pending_seek_ready_previous_state_.load() == GST_STATE_PAUSED;
  if ((current_state == GST_STATE_PLAYING && target_state_.load() != GST_STATE_PAUSED && !paused_before_seek_reset) || target_state_.load() == GST_STATE_PLAYING) {
    SetStateAsync(GST_STATE_PAUSED, true);
    if (pending_state_.load() == GST_STATE_NULL) {
      pending_state_ = GST_STATE_PLAYING;
      pending_state_from_buffering_ = true;
    }
  }

}

void GstEnginePipeline::FinishBuffering() {

  // Buffering can already be finished, like by the message for it, or after the source for a newer state request was set up.
  if (!buffering_.load()) return;

  qLog(Debug) << "Buffering finished";
  // The request to resume playback is still from buffering while it waits for the next uri to be reset, also after the next uri was reverted until the seek is taken, so a newer request superseding the reset replaces it.
  if (pending_seek_nanosec_.load() == -1 || (!next_uri_need_reset_.load() && !next_uri_reset_.load())) {
    pending_state_from_buffering_ = false;
  }
  // The warm-up elapsed while buffering, so playback is started now, like for other playback waiting for buffering.
  if (device_warmup_elapsed_while_buffering_.exchange(false)) {
    pending_state_ = GST_STATE_PLAYING;
  }
  buffering_ = false;
  Q_EMIT BufferingFinished();
  // The pending state is applied after the pending seek, also when the seek waits for the next uri to be reset, like for Play() from an offset during the reset, otherwise playback starts before the seek and the warm-up.
  // Also after a seek which is taken, but not applied yet, like the seek to the offset of Play() queued when the pipeline prerolled.
  if (pending_seek_nanosec_.load() != -1 || queued_seeks_.load() > 0) {
    if (!next_uri_need_reset_.load()) {
      // The seek starts playback, also when it is not applied, like after a track change, otherwise the pipeline stays paused.
      // A pending seek after the next uri was reset is only taken when the pipeline is paused again, until then, going to PAUSED for the reset would replace the request to play.
      const GstState current_state = state();
      const bool seek_taken = pending_seek_nanosec_.load() == -1 || !next_uri_reset_.load() || current_state == GST_STATE_PAUSED;
      if (seek_taken && pending_state_.load() == GST_STATE_PLAYING) {
        device_warmup_after_seek_ = true;
      }
      ProcessPendingSeek(current_state);
    }
  }
  else {
    const GstState pending = pending_state_.exchange(GST_STATE_NULL);
    // Paused while playback was waiting to start, so hold playback until unpaused.
    if (pending == GST_STATE_PLAYING && paused_before_playing_.load()) {
      play_held_ = true;
    }
    // The audio device warm-up starts playback when it elapsed, playing now cancels it.
    else if (pending == GST_STATE_PLAYING && (device_warmup_pending_.load() || device_warmup_waiting_.load())) {
      qLog(Debug) << "Buffering finished, playback is started after the audio device warm-up";
    }
    // The queued seek starts playback after the warm-up, so the request is kept for it.
    else if (pending == GST_STATE_PLAYING && device_warmup_after_seek_.load()) {
      qLog(Debug) << "Buffering finished, playback is started after the seek and the audio device warm-up";
      pending_state_ = GST_STATE_PLAYING;
    }
    else if (pending != GST_STATE_NULL) {
      SetStateAsync(pending);
    }
  }

}

// Returns this pipeline's state. May return GST_STATE_NULL if the state check timed out. The timeout value is a reasonable default.
GstState GstEnginePipeline::state() const {

  // Return the cached state observed from GST_MESSAGE_STATE_CHANGED instead of calling the blocking gst_element_get_state(),
  // which would stall the calling thread (e.g. the GUI thread via AnalyzerBase::paintEvent) for up to kGstStateTimeoutNanosecs while the pipeline is mid state-change.
  // Callers already tolerate a momentarily stale value (see EngineBase).
  if (!pipeline_) return GST_STATE_NULL;

  return current_state_.load();

}

// The running time of the audio which is heard now, the clock is the clock of the audio device, so audio which is still in the buffer of the device has a later running time.
// The clock can continue while paused, then it's the running time playback was paused at.
GstClockTime GstEnginePipeline::RunningTime() const {

  if (!pipeline_) return GST_CLOCK_TIME_NONE;

  if (GST_STATE(pipeline_) != GST_STATE_PLAYING) {
    return gst_element_get_start_time(pipeline_);
  }

  GstClock *clock = gst_element_get_clock(pipeline_);
  if (!clock) return GST_CLOCK_TIME_NONE;
  const GstClockTime clock_time = gst_clock_get_time(clock);
  gst_object_unref(clock);
  const GstClockTime base_time = gst_element_get_base_time(pipeline_);
  if (!GST_CLOCK_TIME_IS_VALID(clock_time) || !GST_CLOCK_TIME_IS_VALID(base_time)) return GST_CLOCK_TIME_NONE;

  return clock_time > base_time ? clock_time - base_time : 0;

}

// Please note that this method (unlike GstEngine's.length()) is multiple-section media unaware.
qint64 GstEnginePipeline::length() const {

  gint64 value = 0;
  if (pipeline_) gst_element_query_duration(pipeline_, GST_FORMAT_TIME, &value);

  return value;

}

// Please note that this method (unlike GstEngine's.position()) is multiple-section media unaware.
qint64 GstEnginePipeline::position() const {

  if (pipeline_active_.load()) {
    gint64 current_position = 0;
    if (gst_element_query_position(pipeline_, GST_FORMAT_TIME, &current_position)) {
      last_known_position_ns_.store(current_position);
    }
  }

  return last_known_position_ns_.load();

}

// The time until the end of the track or section, or 0 when it's not known.
// With the next uri set, the length can be for the next stream.
qint64 GstEnginePipeline::remaining_nanosec() const {

  const qint64 end_offset_nanosec = end_offset_nanosec_.load();
  const qint64 end_nanosec = end_offset_nanosec > 0 ? end_offset_nanosec : next_uri_set_.load() ? about_to_finish_length_nanosec_.load() : length();

  return std::max(static_cast<qint64>(0), end_nanosec - position());

}

bool GstEnginePipeline::IsStateNull() const {

  if (!pipeline_) return true;

  GstState s = GST_STATE_NULL, sp = GST_STATE_NULL;
  return gst_element_get_state(pipeline_, &s, &sp, kGstStateTimeoutNanosecs) == GST_STATE_CHANGE_SUCCESS && s == GST_STATE_NULL;

}

bool GstEnginePipeline::StateChangeInProgress() {

  // A request queued via SetStateAsync() but not yet running still counts as in progress.
  if (set_state_async_in_progress_.load() > 0) return true;

  QMutexLocker locker(&mutex_pending_state_changes_);
  for (const QFuture<GstStateChangeReturn> &future : std::as_const(pending_state_changes_)) {
    if (!future.isFinished()) return true;
  }
  return false;

}

// A pause for buffering doesn't replace the request to play after a seek, buffering can finish and leave the request to the seek before the pause is applied.
void GstEnginePipeline::SetStateAsync(const GstState state, const bool buffering_pause) {

  // Count the request as in progress before it is queued (this may run on a GStreamer streaming thread) so it stays visible until SetStateAsyncSlot() hands it off to a pending future.
  // Counting and queueing are done under the mutex so the counter and the queue always agree on the order of the requests, even when they come from different threads.
  // SetStateAsyncSlot() relies on that to tell whether newer requests are queued behind the one it is handling.
  QMutexLocker locker(&mutex_set_state_async_);

  ++set_state_async_in_progress_;
  const quint64 state_request_generation = set_state_request_generation_;
  target_state_ = state;

  // Safe against destruction: ~QObject calls removePostedEvents(this), so this queued call is discarded if the pipeline is destroyed on its own thread before the slot runs.
  QMetaObject::invokeMethod(this, [this, state, state_request_generation, buffering_pause]() { SetStateAsyncSlot(state, state_request_generation, buffering_pause); }, Qt::QueuedConnection);

}

// Handles a request queued by SetStateAsync(). Not a slot: SetStateAsync() posts it as a functor, so the call is checked at compile time instead of resolved by name at runtime.
void GstEnginePipeline::SetStateAsyncSlot(const GstState state, const quint64 state_request_generation, const bool buffering_pause) {

  int queued_after = 0;
  bool superseded_by_newer_direct_set_state = false;
  {
    QMutexLocker locker(&mutex_set_state_async_);
    queued_after = --set_state_async_in_progress_;
    superseded_by_newer_direct_set_state = state_request_generation != set_state_request_generation_;
  }

  // Once finishing has been requested, drop any queued request that would move the pipeline away from NULL (e.g. a PLAYING queued from about-to-finish just before shutdown), otherwise it could be resurrected after Finish() asked it to stop.
  if (finish_requested_.load() && state != GST_STATE_NULL) {
    // Dropping this request may have removed the last thing keeping the pipeline non-quiescent (the NULL transition may already have completed earlier), so release any Finish() waiters here as well.
    EmitFinishedIfQuiescent();
    return;
  }

  // Newer requests are already queued behind this one, so it was superseded before it was ever applied and only the last one describes the state we want to end up in.
  // Applying it anyway would be pointless churn: the common case is a buffering message pair arriving back to back (buffering started asks for PAUSED, buffering finished asks for PLAYING again), where the pipeline would briefly pause even though there was never anything to wait for.
  // A NULL request is never skipped: it only comes from Finish(), which needs it to be applied for the pipeline to be reclaimed, and the check above already drops anything queued after it that would move the pipeline away from NULL.
  if (queued_after > 0 && state != GST_STATE_NULL) {
    qLog(Debug) << "Pipeline" << id() << "skipping superseded state change to" << GstStateText(state);
    // No need to check for quiescence here (unlike the branch above): the newer requests that superseded this one are still counted as in progress, so there is always something left in flight, and their slots will run this check when their turn comes.
    return;
  }

  // A newer direct SetState() request was submitted after this async request was queued, so applying this older request now would resurrect stale state.
  if (superseded_by_newer_direct_set_state && state != GST_STATE_NULL) {
    qLog(Debug) << "Pipeline" << id() << "skipping stale state change to" << GstStateText(state) << "after newer direct request";
    // Defensive, unlike the same call in the finish branch above: finishing cannot have been requested here (the branch above would have returned) and finish_requested_ is only ever set from Finish() on this thread, so this drop cannot be the one that leaves the pipeline quiescent as things stand.
    EmitFinishedIfQuiescent();
    return;
  }

  // Paused while playback was waiting to start, so hold playback until unpaused, this is decided here on the pipeline's own thread, so it is serialized with pausing and unpausing.
  if (state == GST_STATE_PLAYING && paused_before_playing_.load()) {
    qLog(Debug) << "Pipeline" << id() << "holding playback, paused before playing";
    play_held_ = true;
    {
      // Playback is held, so it is not going to PLAYING, unless a newer request was made in the meantime.
      QMutexLocker locker(&mutex_set_state_async_);
      if (set_state_async_in_progress_ == 0 && state_request_generation == set_state_request_generation_) {
        target_state_ = GST_STATE_PAUSED;
      }
    }
    EmitFinishedIfQuiescent();
    return;
  }

  // ApplyState() rather than SetState(), so this request does not bump the generation itself.
  // Bumping here would invalidate requests queued between the check above and the bump (SetStateAsync() can run on a GStreamer streaming thread), even though those are newer than this one and must still be applied.
  // Requests queued before this one need no generation to be dropped: the queued_after check above already takes care of them.
  ApplyState(state, buffering_pause);

}

QFuture<GstStateChangeReturn> GstEnginePipeline::SetState(const GstState state) {

  // Going to READY for the reset of the next uri closes the audio device, so a request to play while it is reset, like unpausing, prerolls paused, and starts playback after the warm-up, otherwise the start of the track is cut off.
  // Also without the warm-up, otherwise the pipeline goes to PLAYING before the uri is reverted and the seek is applied.
  // Also after READY, until the pipeline prerolled again, like when the next stream started before the reset, the audio device is closed then too.
  // A pause after this holds playback, like a pause while waiting for the warm-up.
  if (state == GST_STATE_PLAYING && (next_uri_need_reset_.load() || next_uri_reset_.load() || seek_reset_preroll_pending_.load())) {
    qLog(Debug) << "Next uri is reset, playing after the audio device warm-up";
    QFuture<GstStateChangeReturn> future = SetState(GST_STATE_PAUSED);
    // Set after the pause, which replaces an older request to play after the warm-up.
    device_warmup_pending_ = true;
    return future;
  }

  // A seek which is queued, but not applied yet, like the seek to the offset of Play() on a prerolled pipeline, or the seek after the next uri was reset, which waits for the seek delay, is applied first, so a request to play while it waits starts playback after the seek and the warm-up, otherwise playback starts before the seek.
  if (state == GST_STATE_PLAYING && queued_seeks_.load() > 0) {
    qLog(Debug) << "Seek is waiting, playing after the seek";
    QFuture<GstStateChangeReturn> future = SetState(GST_STATE_PAUSED);
    // Set after the transition, which replaces an older request to play after the seek.
    pending_state_ = GST_STATE_PLAYING;
    device_warmup_after_seek_ = true;
    return future;
  }

  // Playing while buffering can run out of data, so a request to play while buffering, like unpausing, starts playback when buffering finished.
  if (state == GST_STATE_PLAYING && buffering_.load()) {
    qLog(Debug) << "Buffering, playing when buffering finished";
    QFuture<GstStateChangeReturn> future = SetState(GST_STATE_PAUSED);
    // Set after the pause, which replaces an older request to play when buffering finished.
    pending_state_ = GST_STATE_PLAYING;
    pending_state_from_buffering_ = true;
    return future;
  }

  // A pause replaces a request to play after the warm-up, like unpausing while the next uri is reset, otherwise the warm-up starts playback after the pause.
  // Play() requests the warm-up after this.
  // It also replaces playing from before the seek reset, otherwise the reset still counts as pending playback, and the pipeline is reported as playing.
  // It also replaces a request to play after a seek, like for Play() from an offset while the next uri is reset, otherwise the seek starts playback after the pause, the seek is still applied.
  // Play() and the other requests to play which pause first set the request to play after this.
  if (state == GST_STATE_PAUSED) {
    device_warmup_pending_ = false;
    GstState previous_state = GST_STATE_PLAYING;
    pending_seek_ready_previous_state_.compare_exchange_strong(previous_state, GST_STATE_PAUSED);
    GstState pending_state = GST_STATE_PLAYING;
    if (pending_state_.compare_exchange_strong(pending_state, GST_STATE_NULL)) {
      pending_state_from_buffering_ = false;
    }
  }

  // The request to play after the queued seek is replaced by this request.
  // Not by an asynchronous request, which applies an older request, like the state restored after the seek reset, or is a pause for buffering, which doesn't request to pause, buffering can finish and leave the request to the seek before it is applied, otherwise the seek doesn't start playback.
  if (device_warmup_after_seek_.exchange(false)) {
    pending_state_ = GST_STATE_NULL;
  }

  // Count this as the newest state request, so any async request still sitting in the queue is dropped by SetStateAsyncSlot() instead of being applied on top of this one.
  {
    QMutexLocker locker(&mutex_set_state_async_);
    ++set_state_request_generation_;
    target_state_ = state;
  }

  return ApplyState(state);

}

// Applies a state without counting as a newer request, so it does not invalidate async requests queued in the meantime (see SetState() and SetStateAsyncSlot()).
QFuture<GstStateChangeReturn> GstEnginePipeline::ApplyState(const GstState requested_state, const bool buffering_pause) {

  // PLAYING is only applied after the pipeline prerolled, playback is then started like after the warm-up, which waits for buffering, and doesn't wait without the warm-up.
  // GstBin loses the request to play when the pipeline is paused, like for buffering, right after it prerolled with PLAYING as target, the continue to PLAYING is aborted by the pause, and the next request to play only replaces the pending state, so the pipeline stays in PAUSED.
  // Not while the next uri is reset, the READY handler applies the requested state then.
  GstState state = requested_state;
  if (state == GST_STATE_PLAYING && !pipeline_active_.load() && !next_uri_need_reset_.load()) {
    qLog(Debug) << "Pipeline" << id() << "is not prerolled, playing after the preroll";
    state = GST_STATE_PAUSED;
    device_warmup_pending_ = true;
  }

  qLog(Debug) << "Setting pipeline" << id() << "state to" << GstStateText(state);

  // Every explicit transition invalidates any warm-up timer waiting to resume playback, so a stale timer cannot override a newer pause/stop/start.
  // Not a pause for buffering, which doesn't request to pause, when the warm-up elapses while buffering, playback is started when buffering finished, otherwise playback is not started.
  if (!buffering_pause) {
    ++device_warmup_generation_;
    device_warmup_waiting_ = false;
    device_warmup_elapsed_while_buffering_ = false;
  }
  // The pipeline is going to READY for the reset of the next uri, and the uri is reverted when READY was handled, so the pipeline doesn't preroll before that, otherwise it prerolls the next uri, and the uri is changed while the state change is in progress.
  // The READY handler applies the requested state.
  if (next_uri_need_reset_.load() && (state == GST_STATE_PAUSED || state == GST_STATE_PLAYING)) {
    qLog(Debug) << "Pipeline" << id() << "is reset, applying state" << GstStateText(state) << "after READY";
    QPromise<GstStateChangeReturn> promise;
    QFuture<GstStateChangeReturn> future = promise.future();
    promise.start();
    promise.addResult(GST_STATE_CHANGE_ASYNC);
    promise.finish();
    return future;
  }

  QFutureWatcher<GstStateChangeReturn> *watcher = new QFutureWatcher<GstStateChangeReturn>(this);
  QObject::connect(watcher, &QFutureWatcher<GstStateChangeReturn>::finished, this, [this, watcher, state]() {
    const GstStateChangeReturn state_change_return = watcher->result();
    watcher->deleteLater();
    SetStateFinishedSlot(state, state_change_return);
  });
  QFuture<GstStateChangeReturn> future = QtConcurrent::run(&state_threadpool_, [this, state]() { return SetPipelineState(state); });
  watcher->setFuture(future);

  // Track this future so the destructor can wait for it and so it counts as a state change in progress.
  {
    QMutexLocker locker(&mutex_pending_state_changes_);
    pending_state_changes_.append(future);
  }

  return future;

}

// Runs in the state threadpool.
// After a seek the running time starts from 0, and the pipeline goes back to PLAYING from a GStreamer thread when it prerolled.
// When it's paused right before that, like for buffering, GStreamer handles it as if it was playing, and calculates the start time with the base time from before the seek.
// The audio sink then drops audio for as long as the pipeline was playing before the seek, so keep the start time when the pipeline wasn't playing since the seek.
GstStateChangeReturn GstEnginePipeline::SetPipelineState(const GstState state) {

  if (state != GST_STATE_PAUSED) {
    return gst_element_set_state(pipeline_, state);
  }

  // The pipeline can't go to PLAYING from the GStreamer thread while this is locked.
  GST_STATE_LOCK(pipeline_);
  const GstClockTime start_time = gst_element_get_start_time(pipeline_);
  const GstStateChangeReturn state_change_return = gst_element_set_state(pipeline_, state);
  if (gst_element_get_base_time(pipeline_) == seek_base_time_.load() && gst_element_get_start_time(pipeline_) != start_time) {
    qLog(Debug) << "Pipeline" << id() << "was paused before it was playing after the seek, keeping start time";
    gst_element_set_start_time(pipeline_, start_time);
  }
  GST_STATE_UNLOCK(pipeline_);

  return state_change_return;

}

void GstEnginePipeline::SetStateFinishedSlot(const GstState state, const GstStateChangeReturn state_change_return) {

  {
    // Drop finished futures (including this one) to keep the list bounded.
    QMutexLocker locker(&mutex_pending_state_changes_);
    pending_state_changes_.erase(std::remove_if(pending_state_changes_.begin(), pending_state_changes_.end(), [](const QFuture<GstStateChangeReturn> &f) { return f.isFinished(); }), pending_state_changes_.end());
  }

  switch (state_change_return) {
    case GST_STATE_CHANGE_SUCCESS:
    case GST_STATE_CHANGE_ASYNC:
    case GST_STATE_CHANGE_NO_PREROLL:
      qLog(Debug) << "Pipeline" << id() << "state successfully set to" << GstStateText(state);
      Q_EMIT SetStateFinished(state_change_return);
      break;
    case GST_STATE_CHANGE_FAILURE:
      qLog(Error) << "Failed to set pipeline to state" << GstStateText(state);
      break;
  }

  // Release Finish() waiters once nothing is left in flight, whether the transition succeeded or failed, otherwise the pipeline would never be reclaimed during shutdown.
  EmitFinishedIfQuiescent();

}

void GstEnginePipeline::EmitFinishedIfQuiescent() {

  // Emit Finished() exactly once, when finishing has been requested and there is nothing left in flight (no queued async requests and no running state changes), so Finish() waiters are always released regardless of whether the final step was a completed NULL transition or a dropped resurrecting request.
  if (!finish_requested_.load()) return;

  bool quiescent = false;
  {
    QMutexLocker locker(&mutex_pending_state_changes_);
    quiescent = pending_state_changes_.isEmpty() && set_state_async_in_progress_.load() == 0;
  }
  if (!quiescent) return;

  bool expected = false;
  if (finished_.compare_exchange_strong(expected, true)) {
    Q_EMIT Finished();
  }

}

QFuture<GstStateChangeReturn> GstEnginePipeline::Play(const bool pause, const quint64 offset_nanosec) {

  paused_before_playing_ = false;
  play_held_ = false;
  // Any older request to play is replaced here, like from an older Play() with an offset or with the warm-up, after an older queued seek, or to resume playback when buffering finished.
  // The transition below doesn't clear the request to play which is set here.
  device_warmup_pending_ = false;
  device_warmup_after_seek_ = false;
  pending_state_from_buffering_ = false;
  pending_state_ = GST_STATE_NULL;
  // The seek to ignore after a section change of the same file is the seek to the start of the section, not the seek to the offset requested here.
  ignore_next_seek_ = false;

  if (offset_nanosec != 0) {
    // Preroll paused so we can seek to the offset while the pipeline is prerolling, then transition to the requested state once the seek completes (pending_state_ carries it).
    SetPendingSeek(static_cast<qint64>(offset_nanosec), -1);
    // The pipeline is already prerolled, so going to PAUSED doesn't change the state, and the seek is applied now instead of when the state changed.
    const bool prerolled = state() == GST_STATE_PAUSED && pipeline_active_.load() && !buffering_.load() && !next_uri_need_reset_.load() && !next_uri_reset_.load();
    QFuture<GstStateChangeReturn> future = SetState(GST_STATE_PAUSED);
    // Set after the pause, which replaces an older request to play, the state changed messages are handled on this thread, so the pipeline is not prerolled before this.
    if (!pause) {
      pending_state_ = GST_STATE_PLAYING;
    }
    if (prerolled) {
      // The queued seek starts playback, also when buffering started and finished before it, so it is not started before the warm-up.
      if (!pause) {
        device_warmup_after_seek_ = true;
      }
      ProcessPendingSeek(GST_STATE_PAUSED);
    }
    return future;
  }

  if (!pause && device_warmup_duration_ms_ > 0) {
    // Preroll to PAUSED first, then wait device_warmup_duration_ms_ before going to PLAYING (handled in StateChangedMessageReceived once PAUSED is reached).
    // This gives the audio device (DAC) time to become ready after it is opened during preroll, so the start of the track is not cut off while the hardware is still warming up.
    // Also when buffering paused the pipeline, playback is then started when the warm-up elapsed and buffering finished.
    const bool prerolled = state() == GST_STATE_PAUSED && pipeline_active_.load() && !next_uri_need_reset_.load() && !next_uri_reset_.load();
    QFuture<GstStateChangeReturn> future = SetState(GST_STATE_PAUSED);
    // The pipeline is already prerolled, so going to PAUSED doesn't change the state, and the warm-up is started now instead of when the state changed.
    // A seek which is not applied yet, like a delayed seek, starts playback after the warm-up when it was applied instead, otherwise the old position is heard first.
    if (prerolled) {
      if (pending_seek_nanosec_.load() != -1 || queued_seeks_.load() > 0) {
        pending_state_ = GST_STATE_PLAYING;
        device_warmup_after_seek_ = true;
      }
      else {
        StartPlaybackAfterWarmup();
      }
    }
    else {
      device_warmup_pending_ = true;
    }
    return future;
  }

  // No offset and no warm-up: go straight to the requested state.
  // playbin prerolls (opens the audio device and fills buffers) during READY->PAUSED regardless of whether PAUSED or PLAYING is requested, so an explicit PAUSED->PLAYING hop on its own changes nothing.
  return SetState(pause ? GST_STATE_PAUSED : GST_STATE_PLAYING);

}

// Playback is started, but waits for the pipeline to preroll, the seek to the offset, the audio device warm-up or buffering before going to PLAYING.
bool GstEnginePipeline::play_pending() const {

  // The audio device warm-up starts playback when it elapses, or when buffering finished after it elapsed, so playback is pending while waiting for it, also when buffering.
  if (device_warmup_pending_.load() || device_warmup_waiting_.load() || device_warmup_elapsed_while_buffering_.load() || device_warmup_after_seek_.load()) return true;

  // A seek reset of the next uri resumes playback when it finished.
  if ((next_uri_need_reset_.load() || next_uri_reset_.load()) && pending_seek_ready_previous_state_.load() == GST_STATE_PLAYING) return true;

  return pending_state_.load() == GST_STATE_PLAYING || (target_state_.load() == GST_STATE_PLAYING && state() != GST_STATE_PLAYING);

}

// Paused while the pipeline is reset for a seek, the state is READY until it prerolled again, unpausing starts playback after the reset.
bool GstEnginePipeline::paused_during_seek_reset() const {

  // A pause before or during the reset is the newest request, and playback is not pending, otherwise the pipeline is reported as playing.
  return seek_reset_preroll_pending_.load() && target_state_.load() == GST_STATE_PAUSED && !play_pending();

}

// Paused, but the state is still PLAYING until GStreamer reports that the pipeline is paused.
bool GstEnginePipeline::pause_pending() const {

  // Not a pause for buffering, a seek or the audio device warm-up, playback is pending then.
  return state() == GST_STATE_PLAYING && target_state_.load() == GST_STATE_PAUSED && !play_pending();

}

void GstEnginePipeline::PauseBeforePlaying() {

  paused_before_playing_ = true;

  // Going to PLAYING is already in progress, so go to PAUSED instead, the state changes are applied in order, and start playback when unpaused.
  if (target_state_.load() == GST_STATE_PLAYING) {
    play_held_ = true;
    SetState(GST_STATE_PAUSED);
  }

}

void GstEnginePipeline::UnpauseBeforePlaying() {

  paused_before_playing_ = false;

  if (play_held_.exchange(false)) {
    // The pipeline reached PLAYING before the pause requested in PauseBeforePlaying() is applied, so the state is not updated yet, request PLAYING after the pause, the state changes are applied in order.
    // The audio device was playing, so it does not need to warm up.
    // Also while the pipeline is reset for a seek, SetState() starts playback after the reset then, a warm-up started now is replaced by the reset, and playback never starts.
    if (state() == GST_STATE_PLAYING || next_uri_need_reset_.load() || next_uri_reset_.load() || seek_reset_preroll_pending_.load()) {
      SetState(GST_STATE_PLAYING);
    }
    // Playback was held while paused, so start it now, the audio device has been idle while paused, so wait for the warm-up again.
    else {
      StartPlaybackAfterWarmup();
    }
  }

}

void GstEnginePipeline::StartPlaybackAfterWarmup() {

  // Nothing to do if the pipeline is already playing.
  // A message of an older transition to PLAYING can be handled after PAUSED was requested, like by Play() from an offset, playback is then still started after the pause, otherwise it stays paused.
  if (state() == GST_STATE_PLAYING && target_state_.load() == GST_STATE_PLAYING) return;

  // Paused while waiting to start, so hold playback until unpaused.
  if (paused_before_playing_.load()) {
    play_held_ = true;
    return;
  }

  // The pipeline has prerolled and the audio device is open; wait for the configured warm-up delay (if any) so the device (DAC) has time to become ready before playback starts, then transition to PLAYING.
  if (device_warmup_duration_ms_ > 0) {
    qLog(Debug) << "Waiting" << device_warmup_duration_ms_ << "ms for the audio device to warm up before playing";
    const quint64 device_warmup_generation = device_warmup_generation_.load();
    device_warmup_waiting_ = true;
    QTimer::singleShot(device_warmup_duration_ms_, this, [this, device_warmup_generation]() { DeviceWarmupElapsed(device_warmup_generation); });
  }
  else {
    // Playing while buffering can run out of data, so playback is started when buffering finished, like when the warm-up elapsed while buffering.
    if (buffering_.load()) {
      qLog(Debug) << "Buffering, starting playback when buffering finished";
      device_warmup_elapsed_while_buffering_ = true;
      return;
    }
    SetStateAsync(GST_STATE_PLAYING);
  }

}

void GstEnginePipeline::DeviceWarmupElapsed(const quint64 device_warmup_generation) {

  // Only resume if no newer transition happened while we were waiting (e.g. the user paused/stopped or a newer start superseded this one)...
  // The newer transition already cleared device_warmup_waiting_, and it can be set again for a newer warm-up, so it is not cleared here.
  if (device_warmup_generation != device_warmup_generation_.load()) {
    qLog(Debug) << "Warm-up delay elapsed but a newer state change superseded it, not starting playback";
    return;
  }
  device_warmup_waiting_ = false;

  // ...and the pipeline is still prerolled (it was not stopped and did not otherwise leave the prerolled state).
  // It can still be PLAYING from before a pause which is not applied yet, when unpausing quickly, the request to go to PLAYING is applied after the pause.
  const GstState current_state = state();
  if (current_state != GST_STATE_PAUSED && current_state != GST_STATE_PLAYING) {
    qLog(Debug) << "Warm-up delay elapsed but pipeline is" << GstStateText(current_state) << "not prerolled, not starting playback";
    return;
  }

  if (paused_before_playing_.load()) {
    qLog(Debug) << "Warm-up delay elapsed but playback was paused, not starting playback";
    play_held_ = true;
    return;
  }

  // Playing while buffering can run out of data, so playback is started when buffering finished.
  if (buffering_.load()) {
    qLog(Debug) << "Warm-up delay elapsed while buffering, starting playback when buffering finished";
    device_warmup_elapsed_while_buffering_ = true;
    return;
  }

  SetStateAsync(GST_STATE_PLAYING);

}

// When the expected track changes are given, the seek is only applied when the pipeline is still at that track.
bool GstEnginePipeline::Seek(const qint64 nanosec, const int expected_track_changes) {

  // This is the seek which starts playback after the warm-up, or a newer one.
  const bool device_warmup_after_seek = device_warmup_after_seek_.exchange(false);

  // The buffer probe doesn't move on to the next section until the seek is submitted, so the seek can't be applied to the next section.
  QMutexLocker seek_section_locker(&mutex_seek_section_);
  if (expected_track_changes >= 0 && track_changes_.load() != expected_track_changes) {
    qLog(Debug) << "Not seeking to" << nanosec << "the track changed since the seek was requested";
    seek_section_locker.unlock();
    // The seek was going to start playback after the warm-up, so playback is still started, otherwise it never starts.
    if (device_warmup_after_seek) {
      device_warmup_after_seek_ = true;
      ApplyPendingStateAfterSkippedSeek();
    }
    return true;
  }

  if (ignore_next_seek_.load()) {
    ignore_next_seek_ = false;
    seek_section_locker.unlock();
    if (device_warmup_after_seek) {
      device_warmup_after_seek_ = true;
      ApplyPendingStateAfterSkippedSeek();
    }
    return true;
  }

  // Also when the next stream already started, but the pipeline did not go to READY for the reset yet, otherwise the seek is lost when it goes to READY.
  if (next_uri_set_.load() || next_uri_reset_.load() || next_uri_need_reset_.load()) {
    qLog(Debug) << "Seek to" << nanosec << "requested, but next uri is set, adding to pending seek to revert next uri.";
    if (SetPendingSeekForNextUriReset(nanosec, expected_track_changes)) {
      // Going to READY for the reset closes the audio device, so it is warmed up again before playing, also when the warm-up was skipped for starting playback, and also for a request to play while it is reset.
      device_warmup_duration_ms_ = device_warmup_reopen_duration_ms_;
      // Playback is requested, but not started yet, like by a pause for buffering, by Play() waiting for a seek or the audio device warm-up, or by a request to play which is queued.
      const bool play_requested = target_state_.load() == GST_STATE_PLAYING || pending_state_.load() == GST_STATE_PLAYING || device_warmup_pending_.load() || device_warmup_waiting_.load() || device_warmup_elapsed_while_buffering_.load();
      // Paused while playback is requested is not a pause, playback is resumed after the reset, a pause while waiting to start is still held then.
      // Also READY, the state is updated from the state messages, so it can still be READY when the pipeline already prerolled.
      GstState previous_state = state();
      if ((previous_state == GST_STATE_PAUSED || previous_state == GST_STATE_READY) && play_requested) {
        previous_state = GST_STATE_PLAYING;
      }
      // A pause which is requested, but not applied yet, is kept, the state is still PLAYING until the pipeline is paused, otherwise playback is resumed after the reset.
      // Also when the state is still READY, like when the pipeline is prerolling paused, otherwise the pipeline stays in READY after the reset.
      else if ((previous_state == GST_STATE_PLAYING || previous_state == GST_STATE_READY) && target_state_.load() == GST_STATE_PAUSED && !play_requested) {
        previous_state = GST_STATE_PAUSED;
      }
      pending_seek_ready_previous_state_ = previous_state;
      seek_reset_preroll_pending_ = true;
      SetState(GST_STATE_READY);
      QMutexLocker locker(&mutex_set_state_async_);
      pending_seek_ready_state_request_generation_ = set_state_request_generation_;
    }
    return true;
  }

  if (!pipeline_connected_.load() || !pipeline_active_.load()) {
    qLog(Debug) << "Seek to" << nanosec << "requested, but pipeline is not active, adding to pending seek.";
    SetPendingSeek(nanosec, expected_track_changes);
    return true;
  }

  SetPendingSeek(-1, -1);
  last_known_position_ns_.store(nanosec);

  qLog(Debug) << "Seeking to" << nanosec;

  // The base time changes when the pipeline is playing after the seek, see SetPipelineState().
  const GstClockTime base_time = gst_element_get_base_time(pipeline_);
  const bool success = gst_element_seek_simple(pipeline_, GST_FORMAT_TIME, GstSeekFlagsForPipeline(pipeline_), nanosec);
  if (success) {
    seek_base_time_ = base_time;
    // The audio in the buffer of the audio device is dropped, and the running time starts from 0 again.
    if (GST_CLOCK_TIME_IS_VALID(fadeout_end_running_time_.load())) {
      fadeout_end_running_time_ = 0;
    }
  }
  seek_section_locker.unlock();

  if (success) {
    qLog(Debug) << "Seek succeeded";
  }
  else {
    qLog(Warning) << "Seek to" << nanosec << "failed";
  }

  // The pending state is also applied when the seek failed, like for a stream which is not seekable, so playback started from an offset starts from where the pipeline is instead, otherwise it never starts.
  ApplyPendingStateAfterSeek();

  return success;

}

void GstEnginePipeline::ApplyPendingStateAfterSeek() {

  const GstState state = pending_state_.exchange(GST_STATE_NULL);
  if (state == GST_STATE_PLAYING) {
    // Starting playback from an offset (saved position or CUE-sheet start): the device was opened during preroll, so honour the warm-up delay here too before going to PLAYING.
    StartPlaybackAfterWarmup();
  }
  else if (state != GST_STATE_NULL) {
    qLog(Debug) << "Setting state from pending state" << GstStateText(state);
    SetState(state);
  }

}

void GstEnginePipeline::ApplyPendingStateAfterSkippedSeek() {

  // A seek which was not applied was going to start playback after the warm-up.
  // Another seek which is pending or taken, like the seek Play() waits for, starts it instead, otherwise playback starts before that seek.
  // When there is no other seek, playback is started now, otherwise it never starts.
  if (pending_seek_nanosec_.load() != -1 || queued_seeks_.load() > 0) return;
  if (device_warmup_after_seek_.exchange(false)) {
    ApplyPendingStateAfterSeek();
  }

}

void GstEnginePipeline::SeekAsync(const qint64 nanosec, const int expected_track_changes, const int seek_generation) {

  QMetaObject::invokeMethod(this, [this, nanosec, expected_track_changes, seek_generation]() { SeekIfNotReplaced(nanosec, expected_track_changes, seek_generation); }, Qt::QueuedConnection);

}

void GstEnginePipeline::SeekDelayed(const qint64 nanosec, const int expected_track_changes, const int seek_generation) {

  QMetaObject::invokeMethod(this, [this, nanosec, expected_track_changes, seek_generation]() {
    QTimer::singleShot(100, this, [this, nanosec, expected_track_changes, seek_generation]() {
      SeekIfNotReplaced(nanosec, expected_track_changes, seek_generation);
    });
  }, Qt::QueuedConnection);

}

void GstEnginePipeline::SeekIfNotReplaced(const qint64 nanosec, const int expected_track_changes, const int seek_generation) {

  --queued_seeks_;

  if (seek_generation_.load() != seek_generation) {
    qLog(Debug) << "Not seeking to" << nanosec << "a newer seek was requested";
    ApplyPendingStateAfterSkippedSeek();
    return;
  }

  Seek(nanosec, expected_track_changes);

}

// The pending seek is stored and taken with the track changes it's for, so it's not applied to another track when it's retried.
void GstEnginePipeline::SetPendingSeek(const qint64 nanosec, const int expected_track_changes) {

  QMutexLocker l(&mutex_pending_seek_);
  pending_seek_track_changes_ = expected_track_changes;
  pending_seek_nanosec_ = nanosec;
  // A queued seek is replaced by this request.
  ++seek_generation_;

}

// Sets the pending seek, and requests the next uri to be reset when that is not requested yet, returns true when it is requested now.
bool GstEnginePipeline::SetPendingSeekForNextUriReset(const qint64 nanosec, const int expected_track_changes) {

  // The seek and the request to reset the next uri are set together, so the pad callback, which can run on a streaming thread, doesn't take the seek in between, otherwise the reset finds no seek.
  QMutexLocker l(&mutex_pending_seek_);
  pending_seek_track_changes_ = expected_track_changes;
  pending_seek_nanosec_ = nanosec;
  // A queued seek is replaced by this request.
  ++seek_generation_;
  if (next_uri_need_reset_.load() || next_uri_reset_.load()) return false;
  next_uri_need_reset_ = true;
  return true;

}

// The seek is not taken while it waits for the next uri to be reset when keep_for_next_uri_reset is set.
qint64 GstEnginePipeline::TakePendingSeek(int &expected_track_changes, int &seek_generation, const bool keep_for_next_uri_reset) {

  // The generation is taken with the seek, so a newer request to seek, which can be made on another thread right after this, replaces this seek.
  QMutexLocker l(&mutex_pending_seek_);
  seek_generation = seek_generation_.load();
  expected_track_changes = pending_seek_track_changes_;
  if (pending_seek_nanosec_.load() == -1) return -1;
  // The reset is checked with the seek, it is requested with the seek, and one of the flags is set until the seek is taken after the reset.
  if (keep_for_next_uri_reset && (next_uri_need_reset_.load() || next_uri_reset_.load())) return -1;
  // The taken seek is counted as queued before it is not pending any more, it is queued after this, which can be on another thread, so a replaced seek which is applied in between doesn't start playback before it.
  ++queued_seeks_;
  pending_seek_track_changes_ = -1;
  return pending_seek_nanosec_.exchange(-1);

}

void GstEnginePipeline::ProcessPendingSeek(const GstState state) {

  if (pending_seek_nanosec_.load() == -1) return;

  if (next_uri_reset_.load()) {
    if (state != GST_STATE_PAUSED) {
      return;
    }
    if (pending_seek_ready_previous_state_.load() == GST_STATE_NULL) {
      pending_seek_ready_previous_state_ = GST_STATE_PLAYING;
    }
    qLog(Debug) << "Next uri is reset, seeking and going back to" << GstStateText(pending_seek_ready_previous_state_.load());
    // A newer state requested while the next uri was reset, like a pause, replaces the state from before the seek, the seek is still applied.
    bool superseded = false;
    {
      QMutexLocker locker(&mutex_set_state_async_);
      superseded = set_state_request_generation_ != pending_seek_ready_state_request_generation_;
    }
    if (pending_seek_ready_previous_state_.load() != GST_STATE_PAUSED && !superseded) {
      pending_state_ = pending_seek_ready_previous_state_.load();
      // The seek starts playback, also when it is skipped, like after the section changed, otherwise the pipeline stays paused.
      if (pending_state_.load() == GST_STATE_PLAYING) {
        device_warmup_after_seek_ = true;
      }
    }
    // The request to resume playback when buffering finished is replaced by the newer request too, like a pause, a newer request to play is kept.
    // The reset is finished, so the request is not from buffering any more.
    const bool pending_state_from_buffering = pending_state_from_buffering_.exchange(false);
    if (superseded && pending_state_from_buffering) {
      pending_state_ = GST_STATE_NULL;
    }
    pending_seek_ready_previous_state_ = GST_STATE_NULL;
    int expected_track_changes = -1;
    int seek_generation = 0;
    const qint64 pending_seek = TakePendingSeek(expected_track_changes, seek_generation);
    // The flag is cleared after the seek is taken, so the pad callback doesn't take it in between.
    next_uri_reset_ = false;
    if (pending_seek != -1) {
      SeekDelayed(pending_seek, expected_track_changes, seek_generation);
    }
  }
  else {
    QueuePendingSeek();
  }

}

void GstEnginePipeline::QueuePendingSeek() {

  // The seek which waits for the next uri to be reset is applied after the reset, like when a pad is added before READY was handled, otherwise the reset finds no seek, and the pipeline stays in READY.
  int expected_track_changes = -1;
  int seek_generation = 0;
  const qint64 pending_seek = TakePendingSeek(expected_track_changes, seek_generation, true);
  if (pending_seek != -1) {
    SeekAsync(pending_seek, expected_track_changes, seek_generation);
  }

}

double GstEnginePipeline::PercentToInternalVolume(const uint volume_percent) const {

  if (!volume_exponential_) {
    return static_cast<double>(volume_percent) * 0.01;
  }

  // Map the percentage onto a decibel scale where each 1% step equals 0.5 dB, so 100% is 0 dB (unity gain) and 0% is silence.
  if (volume_percent == 0) return 0.0;
  if (volume_percent >= 100) return 1.0;
  return std::pow(10.0, (static_cast<double>(volume_percent) - 100.0) / 40.0);

}

uint GstEnginePipeline::InternalVolumeToPercent(const double volume_internal) const {

  if (!volume_exponential_) {
    return static_cast<uint>(std::clamp(lround(volume_internal / 0.01), 0L, 100L));
  }

  // Inverse of PercentToInternalVolume: dB = 20*log10(gain), percent = 100 + dB/0.5.
  if (volume_internal <= 0.0) return 0;
  return static_cast<uint>(std::clamp(lround(100.0 + 40.0 * std::log10(volume_internal)), 0L, 100L));

}

void GstEnginePipeline::SetVolume(const uint volume_percent) {

  const double volume_internal = PercentToInternalVolume(volume_percent);
  bool apply_to_element = false;
  GstElement *volume = nullptr;
  {
    QMutexLocker locker(&mutex_volume_);
    if (volume_) {
      if (!volume_set_.load() || volume_internal != volume_internal_.load()) {
        volume_internal_.store(volume_internal);
        apply_to_element = true;
        volume = volume_;
        if (pipeline_active_.load()) {
          volume_set_ = true;
        }
      }
    }
    volume_percent_.store(volume_percent);
  }

  // Push to GStreamer outside the lock - g_object_set fires the notify::volume signal synchronously, which runs NotifyVolumeCallback, which itself takes mutex_volume_.
  // Holding the lock here would deadlock when the notify is delivered on this thread.
  if (apply_to_element && volume) {
    g_object_set(G_OBJECT(volume), "volume", volume_internal, nullptr);
  }

}

void GstEnginePipeline::ReapplyVolume() {

  GstElement *volume = nullptr;
  double volume_internal = 0.0;
  {
    QMutexLocker locker(&mutex_volume_);
    // Nothing to re-assert if we never set a volume on this pipeline yet.
    if (!volume_ || !volume_set_.load()) return;
    volume = volume_;
    volume_internal = volume_internal_.load();
  }

  // Unconditionally push the stored volume to the element (SetVolume would skip this when it considers the value unchanged, but the element itself may have been reset by an in-place sink renegotiation).
  // g_object_set is called outside the lock - it fires notify::volume synchronously, which runs NotifyVolumeCallback (which takes mutex_volume_).
  g_object_set(G_OBJECT(volume), "volume", volume_internal, nullptr);

}

void GstEnginePipeline::SetMute(const bool mute) {

  bool apply_to_element = false;
  GstElement *volume = nullptr;
  {
    QMutexLocker locker(&mutex_volume_);
    if (volume_) {
      if (!mute_set_.load() || mute != muted_.load()) {
        apply_to_element = true;
        volume = volume_;
        if (pipeline_active_.load()) {
          mute_set_ = true;
        }
      }
    }
    muted_.store(mute);
  }

  // Push to GStreamer outside the lock - g_object_set fires the notify::mute signal synchronously, which runs NotifyMuteCallback, which itself takes mutex_volume_.
  // Holding the lock here would deadlock when the notify is delivered on this thread.
  // The element backing volume_ is normally a GstStreamVolume implementer (the "volume" element or a sink such as pulsesink/pipewinsink), which always has both "volume" and "mute" - the property check here only guards the unlikely case of a sink that exposes "volume" without "mute".
  if (apply_to_element && volume && g_object_class_find_property(G_OBJECT_GET_CLASS(volume), "mute")) {
    g_object_set(G_OBJECT(volume), "mute", static_cast<gboolean>(mute), nullptr);
  }

}

void GstEnginePipeline::ReapplyMute() {

  GstElement *volume = nullptr;
  bool mute = false;
  {
    QMutexLocker locker(&mutex_volume_);
    // Nothing to re-assert if we never set a mute state on this pipeline yet.
    if (!volume_ || !mute_set_.load()) return;
    volume = volume_;
    mute = muted_.load();
  }

  // Unconditionally push the stored mute state to the element (SetMute would skip this when it considers the value unchanged, but the element itself may have been reset by an in-place sink renegotiation).
  // g_object_set is called outside the lock - it fires notify::mute synchronously, which runs NotifyMuteCallback (which takes mutex_volume_).
  if (g_object_class_find_property(G_OBJECT_GET_CLASS(volume), "mute")) {
    g_object_set(G_OBJECT(volume), "mute", static_cast<gboolean>(mute), nullptr);
  }

}

void GstEnginePipeline::SetStereoBalance(const float value) {

  stereo_balance_ = value;
  UpdateStereoBalance();

}

void GstEnginePipeline::UpdateStereoBalance() {

  if (audiopanorama_) {
    g_object_set(G_OBJECT(audiopanorama_), "panorama", stereo_balance_, nullptr);
  }

}

void GstEnginePipeline::SetEqualizerParams(const int preamp, const QList<int> &band_gains) {

  eq_preamp_ = preamp;
  eq_band_gains_ = band_gains;
  UpdateEqualizer();

}

void GstEnginePipeline::UpdateEqualizer() {

  if (!equalizer_ || !equalizer_preamp_) return;

  // Update band gains
  for (int i = 0; i < kEqBandCount; ++i) {
    const double gain = eq_enabled_ ? EqualizerConstants::GainToDecibels(eq_band_gains_.value(i)) : 0.0;

    GstObject *band = GST_OBJECT(gst_child_proxy_get_child_by_index(GST_CHILD_PROXY(equalizer_), static_cast<guint>(i)));
    if (!band) continue;
    g_object_set(G_OBJECT(band), "gain", gain, nullptr);
    g_object_unref(G_OBJECT(band));
  }

  // Update preamp
  // The preamp is in dB like the bands, from -24 dB to +12 dB, like the equalizer shows it, and converted to the volume.
  double preamp = 1.0;
  if (eq_enabled_) {
    const double preamp_db = EqualizerConstants::GainToDecibels(eq_preamp_);
    preamp = std::pow(10.0, preamp_db / 20.0);
  }

  g_object_set(G_OBJECT(equalizer_preamp_), "volume", preamp, nullptr);

}

void GstEnginePipeline::SetEBUR128LoudnessNormalizingGain_dB(const double ebur128_loudness_normalizing_gain_db) {

  ebur128_loudness_normalizing_gain_db_ = ebur128_loudness_normalizing_gain_db;
  UpdateEBUR128LoudnessNormalizingGaindB(ebur128_loudness_normalizing_gain_db);

}

// A volume which is out of range is refused by the element, which then keeps the volume of the previous track, so it's limited to the maximum of the "volume" property.
// The limiter also changes peaks which don't clip, so it's only used for tracks which are made louder.
void GstEnginePipeline::UpdateEBUR128LoudnessNormalizingGaindB(const double ebur128_loudness_normalizing_gain_db) {

  if (volume_ebur128_) {
    auto dB_to_mult = [](const double gain_dB) { return std::pow(10., gain_dB / 20.); };

    const double volume = dB_to_mult(ebur128_loudness_normalizing_gain_db);
    if (volume_full_range_support_) {
      g_object_set(G_OBJECT(volume_ebur128_), "volume-full-range", volume, nullptr);
    }
    else {
      g_object_set(G_OBJECT(volume_ebur128_), "volume", std::min(volume, kMaxVolume), nullptr);
    }
  }

  if (limiter_ebur128_) {
    g_object_set(G_OBJECT(limiter_ebur128_), "enabled", static_cast<gboolean>(ebur128_loudness_normalizing_gain_db > 0.0), nullptr);
  }

}

void GstEnginePipeline::StartFader(const qint64 duration_nanosec, const QTimeLine::Direction direction, const QEasingCurve::Type shape, const bool use_fudge_timer) {

  const qint64 duration_msec = duration_nanosec / kNsecPerMsec;

  // QTimeLine doesn't support a duration of 0, it keeps its default duration of a second then.
  if (duration_msec <= 0) {
    FinishFaderImmediately(direction, use_fudge_timer);
    return;
  }

  // If there's already another fader then start from the same time that one was already at.
  // That fader can also be one which is not running yet, like the fade-in of a track which is not playing yet when Next is pressed again, its volume is already applied, so starting from the beginning of this fade would make the track audible.
  qint64 start_time = direction == QTimeLine::Direction::Forward ? 0 : duration_msec;
  SharedPtr<QTimeLine> old_fader;
  {
    QMutexLocker l(&mutex_fader_);
    old_fader = fader_;
  }
  if (old_fader) {
    if (duration_msec == old_fader->duration()) {
      start_time = old_fader->currentTime();
    }
    else if (old_fader->duration() > 0) {
      // Calculate the position in the new fader with the same value from the old fader, so no volume jumps appear
      qreal time = static_cast<qreal>(duration_msec) * (static_cast<qreal>(old_fader->currentTime()) / static_cast<qreal>(old_fader->duration()));
      start_time = qRound(time);
    }
  }

  // Build and configure the new timeline as a local first, then publish it to fader_ under the lock.
  // The QTimeLine is only operated via the local copy, so we never call its methods while holding mutex_fader_.
  SharedPtr<QTimeLine> fader(new QTimeLine(static_cast<int>(duration_msec)), [](QTimeLine *timeline) {
    if (!timeline) return;
    QMetaObject::invokeMethod(timeline, [timeline]() {
      if (timeline->state() != QTimeLine::State::NotRunning) {
        timeline->stop();
      }
      timeline->deleteLater();
    }, Qt::AutoConnection);
  });
  QObject::connect(&*fader, &QTimeLine::valueChanged, this, [this, fader_ptr = &*fader](const qreal volume) {
    {
      QMutexLocker l(&mutex_fader_);
      if (!fader_ || &*fader_ != fader_ptr) {
        return;
      }
    }
    SetFaderVolume(volume);
  });
  QObject::connect(&*fader, &QTimeLine::stateChanged, this, &GstEnginePipeline::FaderTimelineStateChanged);
  QObject::connect(&*fader, &QTimeLine::finished, this, &GstEnginePipeline::FaderTimelineFinished);
  fader->setDirection(direction);
  fader->setEasingCurve(shape);
  fader->setUpdateInterval(kFaderUpdateIntervalMsec);
  fader->setCurrentTime(static_cast<int>(start_time));

  const qint64 interval_msec = (std::chrono::milliseconds(duration_msec) + kFaderTimeoutMsec).count();

  quint64 fader_generation = 0;
  SharedPtr<QTimeLine> previous_fader;
  {
    // Publish the new timeline, the fading flags and the generation together, so a callback that validated against the timeline being replaced cannot apply its own update in between and leave this fade describing the outgoing one.
    // fader_running_ starts out false: the new timeline is only resumed below, and its own stateChanged() sets the flag once it actually starts.
    QMutexLocker l(&mutex_fader_);
    // Keep a reference to the outgoing timeline so publishing cannot drop the last one while this mutex is held: the deleter runs inline when it is dropped on this thread, and stopping a still-running timeline emits stateChanged(), which re-enters this mutex in FaderTimelineStateChanged() and would deadlock.
    // previous_fader goes out of scope at the end of this function, by which time the lock is long released.
    previous_fader = fader_;
    fader_ = fader;
    fader_active_ = true;
    fader_running_ = false;
    fader_use_fudge_timer_ = use_fudge_timer;
    fader_timeout_interval_msec_ = interval_msec;
    fader_generation = ++fader_generation_;
  }

  StartFaderTimeout(fader_generation, interval_msec);

  fadeout_end_running_time_ = GST_CLOCK_TIME_NONE;
  fader_duration_nanosec_ = duration_nanosec;
  if (old_fader) {
    SetFaderVolume(fader->currentValue());
  }
  else {
    ResetFaderVolume(fader->currentValue());
  }

  qLog(Debug) << "Pipeline" << id() << "with state" << GstStateText(state()) << "set to fade from" << fader->currentValue() << "time" << start_time << "direction" << (direction == QTimeLine::Direction::Forward ? "forward" : "backward");

  if (pipeline_active_.load()) {
    fader->resume();
  }

}

// Applies the final volume without fading, it's still reported as finished, since the pipeline is paused or removed then.
void GstEnginePipeline::FinishFaderImmediately(const QTimeLine::Direction direction, const bool use_fudge_timer) {

  quint64 fader_generation = 0;
  SharedPtr<QTimeLine> previous_fader;
  {
    // The reference to the outgoing timeline is dropped after the lock is released, for the same reason as in StartFader().
    QMutexLocker l(&mutex_fader_);
    previous_fader = fader_;
    fader_.reset();
    fader_use_fudge_timer_ = use_fudge_timer;
    fader_generation = ++fader_generation_;
  }

  qLog(Debug) << "Pipeline" << id() << "fading" << (direction == QTimeLine::Direction::Forward ? "in" : "out") << "immediately";

  fadeout_end_running_time_ = GST_CLOCK_TIME_NONE;
  ResetFaderVolume(direction == QTimeLine::Direction::Forward ? 1.0 : 0.0);

  ClearFaderState(fader_generation);

}

void GstEnginePipeline::SetFaderVolume(const qreal volume) {

  fader_volume_ = volume;

}

// Starts from the volume right away, for a fade which doesn't continue from another one.
void GstEnginePipeline::ResetFaderVolume(const qreal volume) {

  fader_volume_ = volume;
  fader_start_volume_ = volume;

}

// The volume element uses the same volume for a whole buffer, which can be longer than 100 ms, so a short fade would only have a few steps.
// Buffers are split into short parts while fading, each part comes back here, where the volume for it is set.
GstPadProbeReturn GstEnginePipeline::FaderProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer self) {

  GstEnginePipeline *instance = reinterpret_cast<GstEnginePipeline*>(self);

  GstBuffer *buffer = gst_pad_probe_info_get_buffer(info);
  if (!buffer || !instance->IsFaderVolumeChanging()) return GST_PAD_PROBE_OK;

  GstAudioInfo audio_info;
  gst_audio_info_init(&audio_info);
  GstCaps *caps = gst_pad_get_current_caps(pad);
  const bool audio_info_valid = caps && gst_audio_info_from_caps(&audio_info, caps);
  if (caps) gst_caps_unref(caps);
  if (!audio_info_valid) return GST_PAD_PROBE_OK;

  const guint64 rate = static_cast<guint64>(GST_AUDIO_INFO_RATE(&audio_info));
  const gsize frames = gst_buffer_get_size(buffer) / static_cast<gsize>(GST_AUDIO_INFO_BPF(&audio_info));
  const gsize max_frames = std::max(static_cast<gsize>(rate * kFaderBufferDurationMsec / 1000), static_cast<gsize>(1));
  if (frames <= max_frames) {
    instance->ApplyFaderVolume(static_cast<qint64>(gst_util_uint64_scale(frames, GST_SECOND, rate)));
    instance->UpdateFadeoutEnd(pad, GST_BUFFER_PTS(buffer));
    return GST_PAD_PROBE_OK;
  }

  const GstClockTime timestamp = GST_BUFFER_PTS(buffer);
  GstFlowReturn flow_return = GST_FLOW_OK;
  gsize pos = 0;
  while (pos < frames && flow_return == GST_FLOW_OK) {
    // The rest of the buffer is not split when the fade finished.
    const gsize part_frames = instance->IsFaderVolumeChanging() ? std::min(max_frames, frames - pos) : frames - pos;
    GstBuffer *part = gst_buffer_make_writable(gst_audio_buffer_truncate(gst_buffer_ref(buffer), GST_AUDIO_INFO_BPF(&audio_info), pos, part_frames));
    const GstClockTime part_start = gst_util_uint64_scale(pos, GST_SECOND, rate);
    if (GST_CLOCK_TIME_IS_VALID(timestamp)) {
      GST_BUFFER_PTS(part) = timestamp + part_start;
    }
    GST_BUFFER_DURATION(part) = gst_util_uint64_scale(pos + part_frames, GST_SECOND, rate) - part_start;
    if (pos > 0) {
      GST_BUFFER_FLAG_UNSET(part, GST_BUFFER_FLAG_DISCONT);
      GST_BUFFER_FLAG_UNSET(part, GST_BUFFER_FLAG_RESYNC);
    }
    flow_return = gst_pad_chain(pad, part);
    pos += part_frames;
  }

  gst_buffer_unref(buffer);
  GST_PAD_PROBE_INFO_FLOW_RETURN(info) = flow_return;

  return GST_PAD_PROBE_HANDLED;

}

bool GstEnginePipeline::IsFaderVolumeChanging() const {

  return fader_active_.load() || fader_start_volume_.load() >= 0.0 || applied_fader_volume_ != fader_volume_.load();

}

// A lot of audio can be processed at once, like when the buffer of the audio device is filled after a pause, so the volume changes at most twice as fast as the fade, otherwise it would jump after that.
void GstEnginePipeline::ApplyFaderVolume(const qint64 duration_nanosec) {

  const double start_volume = fader_start_volume_.exchange(-1.0);
  if (start_volume >= 0.0) {
    applied_fader_volume_ = start_volume;
  }

  double volume = fader_volume_.load();
  const qint64 fader_duration_nanosec = fader_duration_nanosec_.load();
  if (fader_duration_nanosec > 0) {
    const double max_change = 2.0 * static_cast<double>(duration_nanosec) / static_cast<double>(fader_duration_nanosec);
    volume = std::clamp(volume, applied_fader_volume_ - max_change, applied_fader_volume_ + max_change);
  }

  applied_fader_volume_ = volume;
  g_object_set(G_OBJECT(volume_fading_), "volume", volume, nullptr);

}

// Stores when the first silent audio after a fade out is played.
void GstEnginePipeline::UpdateFadeoutEnd(GstPad *pad, const GstClockTime timestamp) {

  if (applied_fader_volume_ > 0.0) {
    fadeout_end_running_time_ = GST_CLOCK_TIME_NONE;
    return;
  }

  if (GST_CLOCK_TIME_IS_VALID(fadeout_end_running_time_.load())) return;

  fadeout_end_running_time_ = BufferRunningTime(pad, timestamp);

}

GstClockTime GstEnginePipeline::BufferRunningTime(GstPad *pad, const GstClockTime timestamp) {

  if (!GST_CLOCK_TIME_IS_VALID(timestamp)) return GST_CLOCK_TIME_NONE;

  GstEvent *event = gst_pad_get_sticky_event(pad, GST_EVENT_SEGMENT, 0);
  if (!event) return GST_CLOCK_TIME_NONE;
  const GstSegment *segment = nullptr;
  gst_event_parse_segment(event, &segment);
  const GstClockTime running_time = gst_segment_to_running_time(segment, GST_FORMAT_TIME, timestamp);
  gst_event_unref(event);

  return running_time;

}

// Whether the fade out was played by the audio device, and is not only processed, the end of it can still be in the buffer of the audio device.
// Also when it can't be played to the end, like when the track ends before it.
bool GstEnginePipeline::IsFadeoutPlayed() const {

  if (!volume_fading_ || fader_volume_.load() > 0.0 || state() != GST_STATE_PLAYING || buffering_.load()) return true;

  const GstClockTime fadeout_end_running_time = fadeout_end_running_time_.load();
  if (!GST_CLOCK_TIME_IS_VALID(fadeout_end_running_time)) {
    GstPad *pad = gst_element_get_static_pad(volume_fading_, "sink");
    if (!pad) return true;
    GstEvent *event = gst_pad_get_sticky_event(pad, GST_EVENT_EOS, 0);
    gst_object_unref(pad);
    if (!event) return false;
    gst_event_unref(event);
    return true;
  }

  const GstClockTime running_time = RunningTime();

  return !GST_CLOCK_TIME_IS_VALID(running_time) || running_time >= fadeout_end_running_time;

}

void GstEnginePipeline::ResumeFaderAsync() {

  SharedPtr<QTimeLine> fader;
  quint64 fader_generation = 0;
  qint64 interval_msec = 0;
  {
    // Take the fade to resume, its timeout interval and the generation for its new schedule in one critical section: checking here and bumping under a second lock would let the fade be replaced or cleared in between, leaving this call to arm a timeout and resume a timeline on behalf of a fade that is already gone.
    QMutexLocker l(&mutex_fader_);
    if (!fader_ || !fader_active_.load() || fader_running_.load()) {
      return;
    }
    fader = fader_;
    interval_msec = fader_timeout_interval_msec_;
    // Re-arming counts as a new schedule: bump the generation so the timeout armed when the fade was started is ignored if it is already pending, and arm a fresh one for the fade as it resumes now.
    fader_generation = ++fader_generation_;
  }

  StartFaderTimeout(fader_generation, interval_msec);

  // Capture the SharedPtr in the functor rather than passing the bare QTimeLine, so a reference is held until the queued resume has run on the timeline's own thread.
  // The local copy alone does not do that: it goes out of scope when this function returns, which can be well before the queued call is delivered, leaving StartFader() or DisconnectCallbacks() free to drop the last reference and have the deleter run stop()/deleteLater() on a timeline this call is about to touch.
  QMetaObject::invokeMethod(&*fader, [fader]() { fader->resume(); }, Qt::QueuedConnection);

}

void GstEnginePipeline::FaderTimelineStateChanged(const QTimeLine::State state) {

  {
    QMutexLocker l(&mutex_fader_);
    // ResumeFaderAsync() keeps a superseded QTimeLine alive with a SharedPtr until its queued resume() runs, so it can still emit stateChanged after StartFader() replaced fader_ with a new one; ignore it in that case.
    if (!fader_ || sender() != &*fader_) {
      return;
    }
    // Update inside the same critical section as the check above: releasing the lock first would let StartFader() publish a replacement in between, and this timeline's state would then be recorded as the replacement's.
    fader_running_ = state == QTimeLine::State::Running;
  }

  qLog(Debug) << "Pipeline" << id() << "fader state changed to" << (state == QTimeLine::State::Running ? "running" : state == QTimeLine::State::Paused ? "paused" : "not running");

}

void GstEnginePipeline::FaderTimelineFinished() {

  quint64 fader_generation = 0;
  {
    QMutexLocker l(&mutex_fader_);
    // Same rationale as FaderTimelineStateChanged(): a stale, already-superseded timeline can still emit finished; only the currently active one may clear fader_/reset the fading state.
    if (!fader_ || sender() != &*fader_) {
      return;
    }
    fader_.reset();
    fader_generation = fader_generation_;
  }

  qLog(Debug) << "Pipeline" << id() << "finished fading";

  ClearFaderState(fader_generation);

}

// Arms the timeout for the fade identified by fader_generation. Both are taken from the same critical section by the caller, so the interval always belongs to the fade the generation names.
void GstEnginePipeline::StartFaderTimeout(const quint64 fader_generation, const qint64 interval_msec) {

  // A single-shot timer per schedule rather than one shared timer that is restarted, so the generation this timeout was armed for travels with the timeout itself.
  // A shared timer could not do that: a timeout that had already fired for an earlier fade would be handled by whatever generation the timer was last restarted with, which is exactly the stale case this guards against.
  // The timer is owned by this pipeline, so it is cancelled outright if the pipeline is destroyed before it fires.
  // Call this on the pipeline's own thread (both callers do): arming a timer needs a Qt event dispatcher, which a GStreamer streaming thread does not have.
  QTimer::singleShot(std::chrono::milliseconds(interval_msec), this, [this, fader_generation]() { FaderTimelineTimeout(fader_generation); });

}

// Runs when a fade takes longer than expected. Not a slot: it is scheduled as a functor so each timeout carries the generation of the fade it was armed for (see StartFaderTimeout()).
void GstEnginePipeline::FaderTimelineTimeout(const quint64 fader_generation) {

  SharedPtr<QTimeLine> fader;
  {
    QMutexLocker l(&mutex_fader_);
    // Return early if the generation has advanced since this timeout was armed, meaning the fade it belongs to is gone: StartFader() replaced it, ResumeFaderAsync() re-armed it, or it was already cleared.
    // Applying the final volume or clearing state on behalf of that fade would corrupt whichever fade took its place.
    if (fader_generation != fader_generation_) {
      qLog(Debug) << "Pipeline" << id() << "ignoring timeout for superseded fade";
      return;
    }
    // Defensive: every path that clears fader_ also bumps the generation in the same critical section, so a matching generation should mean there is still a fade here.
    // Keep the check rather than relying on that, since it is the difference between doing nothing and clearing the state of whatever fade comes next.
    if (!fader_) {
      qLog(Debug) << "Pipeline" << id() << "ignoring timeout: fader already cleared";
      return;
    }
    fader = fader_;
    fader_.reset();
  }

  qLog(Debug) << "Pipeline" << id() << "fading timed out";

  if (volume_fading_ && fader) {
    qLog(Debug) << "Pipeline" << id() << "setting volume" << (fader->direction() == QTimeLine::Direction::Forward ? 1.0 : 0.0);
    SetFaderVolume(fader->direction() == QTimeLine::Direction::Forward ? 1.0 : 0.0);
  }

  qLog(Debug) << "Pipeline" << id() << "finished fading";

  ClearFaderState(fader_generation);

}

// Clears the fading state on behalf of the fade identified by fader_generation, and does nothing if that fade has since been replaced.
void GstEnginePipeline::ClearFaderState(const quint64 fader_generation) {

  bool use_fudge_timer = false;
  quint64 fudge_generation = 0;
  {
    QMutexLocker l(&mutex_fader_);
    // Only the fade this was called for may clear the fading state.
    // A mismatch means StartFader() has published a replacement in the meantime (it bumps the generation in the same critical section as it publishes fader_, so an unchanged generation is proof that it has not), or that the state was cleared already.
    if (fader_generation != fader_generation_) {
      qLog(Debug) << "Pipeline" << id() << "not clearing fader state for superseded fade";
      return;
    }
    use_fudge_timer = fader_use_fudge_timer_;
    // Clear the flags and invalidate the timeout armed for this fade here, while the generation is still known to be the current one: doing it after releasing the lock would let a fade started in between be marked as inactive.
    fader_active_ = false;
    fader_running_ = false;
    // The fudge delay below belongs to the state this leaves behind, so arm it for the generation the bump moves to: anything that supersedes it (StartFader() publishing a new fade, DisconnectCallbacks() tearing the pipeline down, or a later fade being cleared) bumps again and the pending fudge is discarded.
    fudge_generation = ++fader_generation_;
  }

  // Wait a little while longer before emitting the finished signal (and probably destroying the pipeline) to account for delays in the audio server/driver.
  // A single-shot timer per fudge delay, for the same reason as StartFaderTimeout(): a shared timer that is restarted cannot be cancelled reliably, because stopping it does not un-post a timeout that has already fired, and the pending timeout would then be handled as though it belonged to the schedule that replaced it.
  QTimer::singleShot(use_fudge_timer ? kFaderFudgeMsec : 250ms, this, [this, fudge_generation, use_fudge_timer]() { FaderFudgeFinished(fudge_generation, use_fudge_timer ? 0 : kFadeoutPlayedMaxWaitMsec); });

}

// Runs once the fudge delay after a fade has elapsed, and emits FaderFinished() unless the fade it was armed for has since been replaced or torn down. Scheduled as a functor for the same reason as FaderTimelineTimeout().
// The pipeline can be paused when this is emitted, so it waits until the fade out was played, otherwise the end of it is cut off.
void GstEnginePipeline::FaderFudgeFinished(const quint64 fader_generation, const qint64 max_wait_msec) {

  {
    QMutexLocker l(&mutex_fader_);
    // The fade this delay was armed for has been superseded, so emitting FaderFinished() now would announce the end of a fade that something else has already taken over, and callers act on it by tearing the pipeline down.
    if (fader_generation != fader_generation_) {
      qLog(Debug) << "Pipeline" << id() << "ignoring fudge for superseded fade";
      return;
    }
  }

  if (max_wait_msec > 0 && !IsFadeoutPlayed()) {
    QTimer::singleShot(std::chrono::milliseconds(kFadeoutPlayedIntervalMsec), Qt::PreciseTimer, this, [this, fader_generation, max_wait_msec]() { FaderFudgeFinished(fader_generation, max_wait_msec - kFadeoutPlayedIntervalMsec); });
    return;
  }

  qLog(Debug) << "Pipeline" << id() << "fading fudge finished";

  Q_EMIT FaderFinished(id());

}

// If this is set then it will be loaded automatically when playback finishes for gapless playback
bool GstEnginePipeline::HasNextUrl() const {

  QMutexLocker l(&mutex_next_url_);
  return next_stream_url_.isValid();

}

// The next URL is removed when it's not set yet, then the current track ends normally, and the next track is played with a new pipeline.
void GstEnginePipeline::RemoveNextUrl(const QByteArray &gst_url) {

  QMutexLocker l(&mutex_next_url_);
  if (next_uri_set_.load() || next_gst_url_.isEmpty() || next_gst_url_ != gst_url) return;

  qLog(Debug) << "Removing next URL" << Utilities::UrlForLog(next_gst_url_) << "playing it with a new pipeline";
  next_media_url_.clear();
  next_stream_url_.clear();
  next_gst_url_.clear();

}

// playbin3 also requests an output for the video when video is turned off.
// When the video comes after a song, that blocks the end of the song until the video arrives, but the video waits for the end of the song, so playback stops.
void GstEnginePipeline::RemoveNextUrlWithVideo(const QByteArray &gst_url) {

  if (UsesPlaybin3()) {
    RemoveNextUrl(gst_url);
  }

}

// The next track can be another section of the same file than the one the pipeline moved on to, when the playlist or queue changed after it was prepared.
bool GstEnginePipeline::IsAtSection(const QUrl &stream_url, const qint64 beginning_offset_nanosec, const qint64 end_offset_nanosec) const {

  QMutexLocker l(&mutex_url_);
  return stream_url_ == stream_url && beginning_offset_nanosec_.load() == beginning_offset_nanosec && end_offset_nanosec_.load() == end_offset_nanosec;

}

// Returns true when the next track is the next section of the same file, like in a CUE sheet, so playback continues without changing the stream.
bool GstEnginePipeline::NextUrlContinuesCurrentUrl() const {

  QMutexLocker mutex_locker_url(&mutex_url_);
  QMutexLocker mutex_locker_next_url(&mutex_next_url_);
  const qint64 end_offset_nanosec = end_offset_nanosec_.load();
  return next_stream_url_.isValid() && next_stream_url_ == stream_url_ && end_offset_nanosec > 0 && next_beginning_offset_nanosec_.load() == end_offset_nanosec;

}

// Returns true when the current section ends at the end of the stream, and the next uri is set, so the stream is played to the end, and the next stream starts without a gap.
// The end of the last section is the length of the file, which is rounded to milliseconds, so the stream can be a little longer.
// Not when the next track starts later in its file, otherwise the start of the file is played before seeking.
bool GstEnginePipeline::NextUrlFollowsEndOfStream() const {

  if (!next_uri_set_.load() || EndingTrackBeforeNextUrl() || next_beginning_offset_nanosec_.load() > 0) return false;

  const qint64 stream_length_nanosec = about_to_finish_length_nanosec_.load();
  return stream_length_nanosec > 0 && stream_length_nanosec - end_offset_nanosec_.load() <= kSectionEndToleranceMsec * kNsecPerMsec;

}

// When the current stream is already about to finish, playbin3 still starts the next stream when the uri is set.
// playbin only checks for a next uri when the about-to-finish callback returns, so there the uri is only set in the callback, otherwise playback is paused at the end of the current track to wait for a stream which never starts.
// The next URL is then played with a new pipeline when the current track ended.
void GstEnginePipeline::PrepareNextUrl(const QUrl &media_url, const QUrl &stream_url, const QByteArray &gst_url, const qint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const double ebur128_loudness_normalizing_gain_db) {

  {
    QMutexLocker l(&mutex_next_url_);
    next_media_url_ = media_url;
    next_stream_url_ = stream_url;
    next_gst_url_ = gst_url;
    next_beginning_offset_nanosec_ = beginning_offset_nanosec;
    next_end_offset_nanosec_ = end_offset_nanosec;
    next_ebur128_loudness_normalizing_gain_db_ = ebur128_loudness_normalizing_gain_db;
  }

  if (UsesPlaybin3()) {
    SetNextUrl();
  }

}

// Self-guarding: returns immediately unless we're inside an about-to-finish window with a valid next URL queued, and atomically claims the next-URI slot via compare_exchange so concurrent callers can't double-set.
// The stream can be about to finish before the last section of the file starts, when that is short, the uri is then not set, otherwise the file is played again from the start after the last section.
// The stream is completely read then, so a next URL which is prepared during the last section is not set either, GStreamer could ignore it, it's played with a new pipeline when the last section ended.
// A next URL which starts later in its file is not set either, it can't be gapless, since the engine seeks when it started, and the seek drops the end of the current track, which is still in the buffer of the audio device, it's also played with a new pipeline.
void GstEnginePipeline::SetNextUrl() {

  if (!about_to_finish_.load() || !HasNextUrl()) return;

  if (NextUrlContinuesCurrentUrl()) {
    about_to_finish_ = false;
    return;
  }

  if (next_beginning_offset_nanosec_.load() > 0) return;

  bool expected = false;
  if (!next_uri_set_.compare_exchange_strong(expected, true)) return;

  // Starting a new next-URI cycle: allow EndTrackBeforeNextUrl() to manufacture (at most) one more EOS if this next URI also fails.
  next_uri_eos_manufactured_ = false;

  // Set the next uri. When the current song ends it will be played automatically and a STREAM_START message is send to the bus.
  // When the next uri is not playable an error message is send when the pipeline goes to PLAY (or PAUSE) state or immediately if it is currently in PLAY state.
  // The uri is set without holding the lock for it, playbin3 sets up the source of the next uri right away when the current stream is about to finish, and callbacks which run then can take the lock for the current URL, which is taken before the lock for the next URL elsewhere.
  QByteArray next_gst_url;
  {
    QMutexLocker l(&mutex_next_url_);
    next_gst_url = next_gst_url_;
  }
  // The next URL was removed after it was checked above.
  if (next_gst_url.isEmpty()) {
    next_uri_set_ = false;
    return;
  }
  // The transition happens when the current stream ends, so keep ignoring volume and mute changes until the next stream started.
  // This is set before the next URL, since the stream start or an error for it can clear it as soon as it is set, which setting this after would undo.
  gapless_transition_ = true;
  qLog(Debug) << "Setting next URL to" << Utilities::UrlForLog(next_gst_url);
  g_object_set(G_OBJECT(pipeline_), "uri", next_gst_url.constData(), nullptr);
  about_to_finish_ = false;

  // This can be called from a streaming thread.
  if (!UsesPlaybin3()) {
    QMetaObject::invokeMethod(this, &GstEnginePipeline::WaitForNextStreamWhenQueueIsEmpty, Qt::QueuedConnection);
  }

}

void GstEnginePipeline::SetSourceDevice(const QString &device) {

  QMutexLocker l(&mutex_source_device_);
  source_device_ = device;

}

// GstBufferConsumers get fed audio data.  Thread-safe.
void GstEnginePipeline::AddBufferConsumer(GstBufferConsumer *consumer) {
  QMutexLocker l(&mutex_buffer_consumers_);
  buffer_consumers_ << consumer;
}

void GstEnginePipeline::RemoveBufferConsumer(GstBufferConsumer *consumer) {
  QMutexLocker l(&mutex_buffer_consumers_);
  buffer_consumers_.removeAll(consumer);
}

void GstEnginePipeline::RemoveAllBufferConsumers() {
  QMutexLocker l(&mutex_buffer_consumers_);
  buffer_consumers_.clear();
}
