/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef GSTENGINEPIPELINE_H
#define GSTENGINEPIPELINE_H

#include "config.h"

#include <atomic>
#include <optional>

#include <glib.h>
#include <glib-object.h>
#include <glib/gtypes.h>
#include <gst/gst.h>

#include <QtGlobal>
#include <QObject>
#include <QMutex>
#include <QThreadPool>
#include <QFuture>
#include <QTimeLine>
#include <QEasingCurve>
#include <QList>
#include <QByteArray>
#include <QVariant>
#include <QString>
#include <QUrl>
#include <QSharedPointer>

#include "includes/shared_ptr.h"
#include "core/enginemetadata.h"
#ifdef HAVE_SPOTIFY
#  include "constants/spotifysettings.h"
#endif

class GstBufferConsumer;
struct GstPlayBin;

class GstEnginePipeline : public QObject {
  Q_OBJECT

  friend class GstEnginePipelineTest;
  friend class GstEngineTest;

 public:
  explicit GstEnginePipeline(QObject *parent = nullptr);
  ~GstEnginePipeline() override;

  static void SetSourceProperties(GstElement *source, const QString &source_device, const bool strict_ssl_enabled, const QString &proxy_address, const bool proxy_authentication, const QString &proxy_user, const QString &proxy_pass);

  bool event(QEvent *e) override;

  int id() const { return id_.load(); }

  int track_changes() const { return track_changes_.load(); }

  void set_output_device(const QString &output, const QVariant &device);
  void set_playbin3_enabled(const bool playbin3_enabled);
  void set_exclusive_mode(const bool exclusive_mode);
  void set_volume_enabled(const bool enabled);
  void set_volume_exponential(const bool enabled);
  void set_stereo_balancer_enabled(const bool enabled);
  void set_equalizer_enabled(const bool enabled);
  void set_replaygain(const bool enabled, const int mode, const double preamp, const double fallbackgain, const bool compression);
  void set_ebur128_loudness_normalization(const bool enabled, const bool compression);
  void set_buffer_duration_nanosec(const quint64 duration_nanosec);
  void set_buffer_low_watermark(const double value);
  void set_buffer_high_watermark(const double value);
  void set_device_warmup_duration_ms(const int duration_ms, const int reopen_duration_ms);
  void set_proxy_settings(const QString &address, const bool authentication, const QString &user, const QString &pass);
  void set_channels(const bool enabled, const int channels);
  void set_bs2b_enabled(const bool enabled);
  void set_strict_ssl_enabled(const bool enabled);
  void set_fading_enabled(const bool enabled);
  bool fading_enabled() const { return fading_enabled_; }
  bool fader_active() const { return fader_active_.load(); }
#ifdef HAVE_SPOTIFY
  void set_spotify_access_token(const QString &spotify_access_token);
  void set_spotify_bitrate(const SpotifySettings::Bitrate spotify_bitrate);
#endif

  bool Finish();

  bool InitFromUrl(const QUrl &media_url, const QUrl &stream_url, const QByteArray &gst_url, const qint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const double ebur128_loudness_normalizing_gain_db, QString &error);

  void AddBufferConsumer(GstBufferConsumer *consumer);
  void RemoveBufferConsumer(GstBufferConsumer *consumer);
  void RemoveAllBufferConsumers();

  Q_INVOKABLE QFuture<GstStateChangeReturn> SetState(const GstState state);
  Q_INVOKABLE QFuture<GstStateChangeReturn> Play(const bool pause, const quint64 offset_nanosec);
  Q_INVOKABLE bool Seek(const qint64 nanosec, const int expected_track_changes = -1);

  bool play_pending() const;
  bool paused_before_playing() const { return paused_before_playing_.load(); }
  void PauseBeforePlaying();
  void UnpauseBeforePlaying();
  bool paused_during_seek_reset() const;
  bool pause_pending() const;
  bool seek_reset_pending() const { return seek_reset_preroll_pending_.load(); }

  void SetVolume(const uint volume_percent);
  void SetMute(const bool mute);
  void SetStereoBalance(const float value);
  void SetEqualizerParams(const int preamp, const QList<int> &band_gains);
  void SetEBUR128LoudnessNormalizingGain_dB(const double ebur128_loudness_normalizing_gain_db);

  qint64 remaining_nanosec() const;
  bool HasNextUrl() const;
  void RemoveNextUrl(const QByteArray &gst_url);
  void RemoveNextUrlWithVideo(const QByteArray &gst_url);
  bool IsAtSection(const QUrl &stream_url, const qint64 beginning_offset_nanosec, const qint64 end_offset_nanosec) const;
  bool NextUrlContinuesCurrentUrl() const;
  bool NextUrlFollowsEndOfStream() const;
  void PrepareNextUrl(const QUrl &media_url, const QUrl &stream_url, const QByteArray &gst_url, const qint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const double ebur128_loudness_normalizing_gain_db);

  void SetSourceDevice(const QString &device);

  void StartFader(const qint64 duration_nanosec, const QTimeLine::Direction direction, const QEasingCurve::Type shape, const bool use_fudge_timer);

  QUrl media_url() const { return media_url_; }
  QUrl stream_url() const { return stream_url_; }
  QByteArray gst_url() const { return gst_url_; }
  QMutex *mutex_url() const { return &mutex_url_; }
  QUrl next_media_url() const { return next_media_url_; }
  QUrl next_stream_url() const { return next_stream_url_; }
  QByteArray next_gst_url() const { return next_gst_url_; }
  QMutex *mutex_next_url() const { return &mutex_next_url_; }
  double ebur128_loudness_normalizing_gain_db() const { return ebur128_loudness_normalizing_gain_db_.load(); }

  GstState state() const;
  GstClockTime RunningTime() const;
  qint64 length() const;
  qint64 position() const;

  bool is_buffering() const { return buffering_.load(); }

  bool exclusive_mode() const { return exclusive_mode_; }

  QString source_device() const { return source_device_; }

 Q_SIGNALS:
  void SetStateFinished(const GstStateChangeReturn state_change_return);
  void Error(const int pipeline_id, const int domain, const int error_code, const QString &message, const QString &debug);
  void EndOfStreamReached(const int pipeline_id, const bool has_next_track);
  void MetadataFound(const int pipeline_id, const EngineMetadata &bundle);
  void AboutToFinish(const int pipeline_id);
  void Finished();
  void VolumeChanged(const uint volume);
  void MuteChanged(const bool mute);
  void FaderFinished(const int pipeline_id);
  void BufferingStarted();
  void BufferingProgress(const int percent);
  void BufferingFinished();

 private:
  static QString GstStateText(const GstState state);
  GstElement *CreateElement(const QString &factory_name, const QString &name, GstElement *bin, QString &error) const;
  bool IsStateNull() const;
  bool StateChangeInProgress();
  bool InitAudioBin(QString &error);
  void SetupVolume(GstElement *element);
  void ReapplyVolume();
  void ReapplyMute();
  double PercentToInternalVolume(const uint volume_percent) const;
  uint InternalVolumeToPercent(const double volume_internal) const;
  void SetStateAsync(const GstState state, const bool buffering_pause = false);
  QFuture<GstStateChangeReturn> ApplyState(const GstState requested_state, const bool buffering_pause = false);
  void StartPlaybackAfterWarmup();
  void DeviceWarmupElapsed(const quint64 device_warmup_generation);
  void EmitFinishedIfQuiescent();
  void SetNextUrl();

  static GstPadProbeReturn UpstreamEventsProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer self);
  static GstPadProbeReturn StreamStartProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer self);
  static GstPadProbeReturn ReplayGainProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer self);
  static GstPadProbeReturn DropEosProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer data);
  static GstPadProbeReturn LoudnessNormalizationProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer self);
  static GstPadProbeReturn FaderProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer self);
  static GstPadProbeReturn SectionEndProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer self);
  static GstPadProbeReturn BufferProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer self);
  static void ElementAddedCallback(GstBin *bin, GstBin *sub_bin, GstElement *element, gpointer self);
  static void ElementRemovedCallback(GstBin *bin, GstBin *sub_bin, GstElement *element, gpointer self);
  static void DecoderAddedCallback(GstBin *bin, GstBin *sub_bin, GstElement *element, gpointer self);
  static GstPadProbeReturn DecoderTagsProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer data);
  static GstPadProbeReturn FlacHeaderProbeCallback(GstPad *pad, GstPadProbeInfo *info, gpointer data);
  static void SourceRemovedCallback(GstBin *bin, GstElement *element, gpointer self);
  static void SourceSetupCallback(GstElement *playbin, GstElement *source, gpointer self);
  static void PauseDecodebin3(GstElement *playbin);
  static void NotifyVolumeCallback(GstElement *element, GParamSpec *param_spec, gpointer self);
  static void NotifyMuteCallback(GstElement *element, GParamSpec *param_spec, gpointer self);
  static void AboutToFinishCallback(GstPlayBin *playbin, gpointer self);
  static GstBusSyncReply BusSyncCallback(GstBus *bus, GstMessage *msg, gpointer self);
  static gboolean BusWatchCallback(GstBus *bus, GstMessage *msg, gpointer self);
  static void TaskEnterCallback(GstTask *task, GThread *thread, gpointer self);

  bool UsesPlaybin3() const { return playbin3_support_ && playbin3_enabled_; }
  void HandleBusMessage(GstMessage *msg);
  void TagMessageReceived(GstMessage *msg);
  bool EndTrackBeforeNextUrl();
  void SendEosWhenQueueIsEmpty();
  bool EndingTrackBeforeNextUrl() const;
  static bool IsMissingDecoderForOtherThanAudio(const GstStructure *structure);
  bool IsFromAudioBin(GstMessage *msg) const;
  void ErrorMessageReceived(GstMessage *msg);
  void ElementMessageReceived(GstMessage *msg);
  void StateChangedMessageReceived(GstMessage *msg);
  void StreamCollectionMessageReceived(GstMessage *msg);
  void BufferingMessageReceived(GstMessage *msg);
  void WaitForNextStream();
  void WaitForNextStreamWhenQueueIsEmpty();
  bool QueueIsEmpty() const;
  bool AudioSinkIsPlaying() const;
  bool AudioBinIsStopped() const;
  void StartBuffering();
  void FinishBuffering();
  void StreamStatusMessageReceived(GstMessage *msg);
  void StreamStartMessageReceived();

  static QString ParseStrTag(GstTagList *list, const char *tag);
  static guint ParseUIntTag(GstTagList *list, const char *tag);

  void UpdateEBUR128LoudnessNormalizingGaindB(const double ebur128_loudness_normalizing_gain_db);
  bool PushBufferUntilNextSection(GstPad *pad, GstPadProbeInfo *info) const;
  void UpdateStereoBalance();
  void UpdateEqualizer();

  void DisconnectCallbacks();
  void ResumeFaderAsync();
  void ClearFaderState(const quint64 fader_generation);
  void StartFaderTimeout(const quint64 fader_generation, const qint64 interval_msec);
  void FaderTimelineTimeout(const quint64 fader_generation);
  void FaderFudgeFinished(const quint64 fader_generation, const qint64 max_wait_msec);

  void ProcessPendingSeek(const GstState state);
  void SetPendingSeek(const qint64 nanosec, const int expected_track_changes);
  bool SetPendingSeekForNextUriReset(const qint64 nanosec, const int expected_track_changes);
  qint64 TakePendingSeek(int &expected_track_changes, int &seek_generation, const bool keep_for_next_uri_reset = false);
  void SeekAsync(const qint64 nanosec, const int expected_track_changes, const int seek_generation);
  void SeekDelayed(const qint64 nanosec, const int expected_track_changes, const int seek_generation);
  void QueuePendingSeek();
  void SeekIfNotReplaced(const qint64 nanosec, const int expected_track_changes, const int seek_generation);
  void ApplyPendingStateAfterSeek();
  void ApplyPendingStateAfterSkippedSeek();
  void SetStateAsyncSlot(const GstState state, const quint64 state_request_generation, const bool buffering_pause);
  GstStateChangeReturn SetPipelineState(const GstState state);

 private Q_SLOTS:
  void SetStateFinishedSlot(const GstState state, const GstStateChangeReturn state_change_return);
  void FinishFaderImmediately(const QTimeLine::Direction direction, const bool use_fudge_timer);
  void SetFaderVolume(const qreal volume);
  void ResetFaderVolume(const qreal volume);
  bool IsFaderVolumeChanging() const;
  void UpdateFadeoutEnd(GstPad *pad, const GstClockTime timestamp);
  bool IsFadeoutPlayed() const;
  static GstClockTime BufferRunningTime(GstPad *pad, const GstClockTime timestamp);
  void ApplyFaderVolume(const qint64 duration_nanosec);
  void FaderTimelineStateChanged(const QTimeLine::State state);
  void FaderTimelineFinished();

 private:
  static std::atomic<int> sId;
  std::atomic<int> id_;

  static QThreadPool *shared_pad_send_threadpool();

  bool playbin3_support_;
  bool volume_full_range_support_;

  bool playbin3_enabled_;

  QString output_;
  QVariant device_;
  bool exclusive_mode_;
  bool volume_enabled_;
  bool volume_exponential_;
  bool fading_enabled_;
  std::atomic<bool> strict_ssl_enabled_;

  quint64 buffer_duration_nanosec_;
  double buffer_low_watermark_;
  double buffer_high_watermark_;

  int device_warmup_duration_ms_;
  int device_warmup_reopen_duration_ms_;
  std::atomic<bool> device_warmup_pending_;
  std::atomic<quint64> device_warmup_generation_;
  std::atomic<bool> device_warmup_waiting_;
  std::atomic<bool> device_warmup_elapsed_while_buffering_;
  std::atomic<bool> device_warmup_after_seek_;
  std::atomic<bool> pending_state_from_buffering_;
  std::atomic<int> seek_generation_;
  std::atomic<int> queued_seeks_;
  std::atomic<quint64> buffering_generation_;
  quint64 next_stream_wait_generation_;
  std::atomic<bool> paused_before_playing_;
  std::atomic<bool> play_held_;
  std::atomic<GstState> target_state_;

  QString proxy_address_;
  bool proxy_authentication_;
  QString proxy_user_;
  QString proxy_pass_;
  QMutex mutex_proxy_;

  bool channels_enabled_;
  int channels_;

  bool bs2b_enabled_;

  bool stereo_balancer_enabled_;
  float stereo_balance_;

  bool eq_enabled_;
  int eq_preamp_;
  QList<int> eq_band_gains_;

  bool rg_enabled_;
  int rg_mode_;
  double rg_preamp_;
  double rg_fallbackgain_;
  bool rg_compression_;

  bool ebur128_loudness_normalization_;
  bool ebur128_compression_;

#ifdef HAVE_SPOTIFY
  QString spotify_access_token_;
  mutable QMutex mutex_spotify_access_token_;
  std::atomic<SpotifySettings::Bitrate> spotify_bitrate_;
#endif

  QUrl media_url_;
  QUrl stream_url_;
  QByteArray gst_url_;
  mutable QMutex mutex_url_;

  QString missing_plugin_message_;

  EngineMetadata raw_stream_metadata_;
  bool raw_stream_artist_received_;
  bool raw_stream_album_received_;
  bool raw_stream_split_title_;
  QString parsed_stream_artist_;
  QString parsed_stream_album_;

  QUrl next_media_url_;
  QUrl next_stream_url_;
  QByteArray next_gst_url_;
  mutable QMutex mutex_next_url_;

  std::atomic<double> ebur128_loudness_normalizing_gain_db_;
  std::atomic<double> next_ebur128_loudness_normalizing_gain_db_;

  QList<GstBufferConsumer*> buffer_consumers_;
  QMutex mutex_buffer_consumers_;

  std::atomic<qint64> beginning_offset_nanosec_;
  std::atomic<qint64> end_offset_nanosec_;

  std::atomic<qint64> next_beginning_offset_nanosec_;
  std::atomic<qint64> next_end_offset_nanosec_;

  std::atomic<bool> ignore_next_seek_;

  std::atomic<int> track_changes_;
  QMutex mutex_seek_section_;

  std::atomic<bool> ignore_tags_;

  QString source_device_;
  QMutex mutex_source_device_;

  std::atomic<bool> pipeline_connected_;
  std::atomic<bool> pipeline_active_;
  std::atomic<bool> buffering_;

  std::atomic<GstState> current_state_;

  std::atomic<GstState> pending_state_;
  std::atomic<qint64> pending_seek_nanosec_;
  QMutex mutex_pending_seek_;
  int pending_seek_track_changes_;
  std::atomic<GstState> pending_seek_ready_previous_state_;
  std::atomic<bool> seek_reset_preroll_pending_;

  mutable std::atomic<gint64> last_known_position_ns_;
  std::atomic<GstClockTime> seek_base_time_;

  std::atomic<bool> next_uri_set_;
  std::atomic<bool> next_uri_need_reset_;
  std::atomic<bool> next_uri_reset_;

  std::atomic<bool> next_uri_eos_manufactured_;
  std::atomic<bool> section_ended_;

  mutable QMutex mutex_volume_;
  std::atomic<bool> volume_set_;
  std::atomic<gdouble> volume_internal_;
  std::atomic<uint> volume_percent_;
  std::atomic<bool> mute_set_;
  std::atomic<bool> muted_;

  std::atomic<bool> fader_active_;
  std::atomic<bool> fader_running_;
  bool fader_use_fudge_timer_;
  SharedPtr<QTimeLine> fader_;
  quint64 fader_generation_;
  qint64 fader_timeout_interval_msec_;
  std::atomic<double> fader_volume_;
  std::atomic<qint64> fader_duration_nanosec_;
  std::atomic<double> fader_start_volume_;
  double applied_fader_volume_;
  std::atomic<GstClockTime> fadeout_end_running_time_;
  mutable QMutex mutex_fader_;

  GstElement *pipeline_;
  GstElement *audiobin_;
  GstElement *audiosink_;
  GstElement *audioqueue_;
  GstElement *volume_;
  GstElement *volume_sw_;
  GstElement *volume_fading_;
  GstElement *rgvolume_;
  GstElement *volume_ebur128_;
  GstElement *limiter_ebur128_;
  GstElement *audiopanorama_;
  GstElement *equalizer_;
  GstElement *equalizer_preamp_;
  GstElement *eventprobe_;
  GstElement *bufferprobe_;

  std::optional<gulong> upstream_events_probe_cb_id_;
  std::optional<gulong> stream_start_probe_cb_id_;
  std::optional<gulong> replaygain_probe_cb_id_;
  std::optional<gulong> loudness_normalization_probe_cb_id_;
  std::optional<gulong> fader_probe_cb_id_;
  std::optional<gulong> buffer_probe_cb_id_;
  std::optional<gulong> section_end_probe_cb_id_;
  std::optional<gulong> element_added_cb_id_;
  std::optional<gulong> element_removed_cb_id_;
  std::optional<gulong> notify_source_cb_id_;
  std::optional<gulong> about_to_finish_cb_id_;
  std::optional<gulong> source_removed_cb_id_;
  std::optional<gulong> decoder_added_cb_id_;
  std::optional<gulong> notify_volume_cb_id_;
  std::optional<gulong> notify_mute_cb_id_;

  bool logged_unsupported_analyzer_format_;
  std::atomic<bool> about_to_finish_;
  std::atomic<qint64> about_to_finish_length_nanosec_;
  std::atomic<bool> gapless_transition_;
  std::atomic<bool> finish_requested_;
  std::atomic<bool> finished_;

  std::atomic<quint64> bus_message_generation_;

  QThreadPool state_threadpool_;

  std::atomic<int> set_state_async_in_progress_;

  quint64 set_state_request_generation_;
  quint64 pending_seek_ready_state_request_generation_;
  QMutex mutex_set_state_async_;

  QList<QFuture<GstStateChangeReturn>> pending_state_changes_;
  mutable QMutex mutex_pending_state_changes_;

  QList<QFuture<gboolean>> pending_pad_send_events_;
  mutable QMutex mutex_pending_pad_send_events_;
};

using GstEnginePipelinePtr = QSharedPointer<GstEnginePipeline>;

#endif  // GSTENGINEPIPELINE_H
