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

#ifndef GSTENGINE_H
#define GSTENGINE_H

#include "config.h"

#include <optional>

#include <gst/gst.h>
#include <gst/pbutils/pbutils.h>

#include <QtGlobal>
#include <QObject>
#include <QFuture>
#include <QByteArray>
#include <QList>
#include <QMap>
#include <QMutex>
#include <QString>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "enginebase.h"
#include "gsturl.h"
#include "gstenginepipeline.h"
#include "gstbufferconsumer.h"

class QTimer;
class QTimerEvent;
class TaskManager;

class GstEngine : public EngineBase, public GstBufferConsumer {
  Q_OBJECT

  friend class GstEngineTest;

 public:
  explicit GstEngine(SharedPtr<TaskManager> task_manager, QObject *parent = nullptr);
  ~GstEngine() override;

  static const char *kAutoSink;
  static const char *kALSASink;
  static const char *kASIOSink;
  static const char *kOSXAudioSink;

  bool Init() override;
  State state() const override;
  State actual_state() const override;
  void StartPreloading(const QUrl &media_url, const QUrl &stream_url, const bool force_stop_at_end, const qint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const std::optional<double> ebur128_integrated_loudness_lufs) override;
  bool Load(const QUrl &media_url, const QUrl &stream_url, const EngineBase::TrackChangeFlags change, const bool force_stop_at_end, const quint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const std::optional<double> ebur128_integrated_loudness_lufs) override;
  bool Play(const bool pause, const quint64 offset_nanosec) override;
  void Stop(const bool stop_after = false) override;
  void Pause() override;
  void Unpause() override;
  void Seek(const quint64 offset_nanosec) override;

 protected:
  void SetVolumeSW(const uint volume) override;
  void SetMuteSW(const bool mute) override;

 public:
  bool IsFileInUse(const QString &filename) const override;
  qint64 position_nanosec() const override;
  qint64 length_nanosec() const override;
  const EngineBase::Scope &scope(const int chunk_length) override;

  OutputDetailsList GetOutputsList() const override;
  bool ValidOutput(const QString &output) override;
  QString DefaultOutput() const override { return QLatin1String(kAutoSink); }
  bool CustomDeviceSupport(const QString &output) const override;
  bool ALSADeviceSupport(const QString &output) const override;
  bool ExclusiveModeSupport(const QString &output) const override;
  bool FadingSupport(const QString &output) const override;

  void ConsumeBuffer(GstBuffer *buffer, const int pipeline_id, const QString &format, const quint64 running_time) override;

 public Q_SLOTS:
  void ReloadSettings() override;

  void SetStereoBalancerEnabled(const bool enabled) override;

  void SetStereoBalance(const float value) override;

  void SetEqualizerEnabled(const bool enabled) override;

  void SetEqualizerParameters(const int preamp, const QList<int> &band_gains) override;

  void AddBufferConsumer(GstBufferConsumer *consumer);
  void RemoveBufferConsumer(GstBufferConsumer *consumer);

 protected:
  void timerEvent(QTimerEvent *e) override;

 private Q_SLOTS:
  void EndOfStreamReached(const int pipeline_id, const bool has_next_track);
  void PipelineAboutToFinish(const int pipeline_id);
  void HandlePipelineError(const int pipeline_id, const int domain, const int error_code, const QString &message, const QString &debugstr);
  void NewMetaData(const int pipeline_id, const EngineMetadata &engine_metadata);
  void AddBufferToScope(GstBuffer *buf, const int pipeline_id, const QString &format, const quint64 running_time);
  void FadeoutFinished(const int pipeline_id);
  void FadeoutPauseFinished();
  void SeekNow();
  void PlayDone(const GstStateChangeReturn ret, const bool pause, const int pipeline_id, const bool report_state);

  void BufferingStarted();
  void BufferingProgress(int percent);
  void BufferingFinished();

  void PipelineFinished(const int pipeline_id);

 private:
  struct ScopeBuffer {
    GstBuffer *buffer;
    int pipeline_id;
    QString format;
    GstClockTime running_time;
  };

  static constexpr qint64 kTimerIntervalNanosec = 1'000'000'000LL;

  GstUrl FixupUrl(const QUrl &url);

  void StartFadeout(GstEnginePipelinePtr pipeline);
  void FinishFadeouts();
  bool IsPausedWithoutFading() const;
  bool IsFadingOut() const;
  void StartFadeoutPause();
  void StopFadeoutPause();

  void StartTimers(const qint64 interval_nanosec = kTimerIntervalNanosec);
  void StopTimers();
  qint64 CrossfadeDurationNanosec() const;
  void CheckAutoCrossfade(const qint64 remaining_nanosec);

  GstEnginePipelinePtr CreatePipeline();
  GstEnginePipelinePtr CreatePipeline(const QUrl &media_url, const QUrl &stream_url, const QByteArray &gst_url, const qint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const double ebur128_loudness_normalizing_gain_db);

  void FinishPipeline(GstEnginePipelinePtr pipeline);

  static bool IsScopeBufferDue(const ScopeBuffer &scope_buffer, const GstClockTime running_time);
  void RemovePlayedScopeBuffers(const GstClockTime running_time);
  void ClearScopeBuffers();
  void UpdateScope(int chunk_length);

  void DiscoverStream(const QUrl &media_url, const GstUrl &gst_url);
  static void DiscovererSourceSetup(GstDiscoverer *discoverer, GstElement *source, gpointer self);
  static void StreamDiscovered(GstDiscoverer *discoverer, GstDiscovererInfo *info, GError *error, gpointer self);
  void StopDiscoverer();
  void StreamDiscoveredMetadata(const QByteArray &discovered_url, EngineMetadata engine_metadata);
  static void StreamDiscoveryFinished(GstDiscoverer *discoverer, gpointer self);
  static QString GSTdiscovererErrorMessage(GstDiscovererResult result);

  bool OldExclusivePipelineActive() const;
  bool AnyExclusivePipelineActive() const;

#ifdef HAVE_SPOTIFY
  void SetSpotifyAccessToken() override;
#endif

 private:
  SharedPtr<TaskManager> task_manager_;
  GstDiscoverer *discoverer_;

  int buffering_task_id_;

  GstEnginePipelinePtr current_pipeline_;
  QMap<int, GstEnginePipelinePtr> fadeout_pipelines_;
  GstEnginePipelinePtr fadeout_pause_pipeline_;
  QMap<int, GstEnginePipelinePtr> old_pipelines_;

  QList<GstBufferConsumer*> buffer_consumers_;

  QList<ScopeBuffer> scope_buffers_;
  GstBuffer *latest_buffer_;

  bool stereo_balancer_enabled_;
  float stereo_balance_;

  bool equalizer_enabled_;
  int equalizer_preamp_;
  QList<int> equalizer_gains_;

  QTimer *seek_timer_;
  bool waiting_to_seek_;
  quint64 seek_pos_;
  int seek_pipeline_id_;
  int seek_track_changes_;

  int timer_id_;

  bool has_faded_out_to_pause_;

  int scope_chunk_;
  bool have_new_buffer_;
  int scope_chunks_;
  int scope_pipeline_id_;
  QString buffer_format_;

  int discovery_finished_cb_id_;
  int discovery_discovered_cb_id_;
  int discovery_source_setup_cb_id_;

  QMutex mutex_discovery_source_;
  GstElement *discovery_decodebin_;
  QString discovery_source_device_;
  bool discovery_strict_ssl_enabled_;
  QString discovery_proxy_address_;
  bool discovery_proxy_authentication_;
  QString discovery_proxy_user_;
  QString discovery_proxy_pass_;

  State delayed_state_;
  bool delayed_state_pause_;
  quint64 delayed_state_offset_nanosec_;

  int play_request_id_;
  int pause_request_id_;
};

#endif  // GSTENGINE_H
