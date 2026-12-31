/*
 * Strawberry Music Player
 * This file was part of Amarok / Clementine
 * Copyright 2003 Mark Kretschmann
 * Copyright 2004 - 2005 Max Howell, <max.howell@methylblue.com>
 * Copyright 2010 David Sansome <me@davidsansome.com>
 * Copyright 2017-2026 Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef ENGINEBASE_H
#define ENGINEBASE_H

#include "config.h"

#include <sys/types.h>
#include <cstdint>
#include <vector>

#include <QtGlobal>
#include <QObject>
#include <QList>
#include <QMetaType>
#include <QVariant>
#include <QString>
#include <QUrl>

#include "core/enginemetadata.h"
#ifdef HAVE_SPOTIFY
#  include "constants/spotifysettings.h"
#endif
#include "core/song.h"

class EngineBase : public QObject {
  Q_OBJECT

 protected:
  explicit EngineBase(QObject *parent = nullptr);

 public:
  ~EngineBase() override;

  enum class State {
    Empty,
    Idle,
    Playing,
    Paused,
    Error
  };

  enum class TrackChangeType {
    First = 0x01,
    Manual = 0x02,
    Auto = 0x04,
    Scan = 0x08,

    SameAlbum = 0x10,
    Restart = 0x20
  };
  Q_DECLARE_FLAGS(TrackChangeFlags, TrackChangeType)

  struct OutputDetails {
    QString name;
    QString description;
    QString iconname;
  };
  using OutputDetailsList = QList<OutputDetails>;

  using Scope = std::vector<int16_t>;

  virtual bool Init() = 0;
  virtual State state() const = 0;
  virtual State actual_state() const { return state(); }
  virtual void StartPreloading(const QUrl &media_url, const QUrl &stream_url, const bool force_stop_at_end, const qint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const std::optional<double> ebur128_integrated_loudness_lufs);
  virtual bool Load(const QUrl &media_url, const QUrl &stream_url, const TrackChangeFlags track_change_flags, const bool force_stop_at_end, const quint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const std::optional<double> ebur128_integrated_loudness_lufs);
  virtual bool Play(const bool pause, const quint64 offset_nanosec) = 0;
  virtual void Stop(const bool stop_after = false) = 0;
  virtual void Pause() = 0;
  virtual void Unpause() = 0;
  virtual void Seek(const quint64 offset_nanosec) = 0;
  virtual void SetVolumeSW(const uint percent) = 0;
  virtual void SetMuteSW(const bool mute) = 0;

  QUrl media_url() const { return media_url_; }

  // Whether the file is still open for playback, a file can be used after the next one started, for example while it's fading out.
  virtual bool IsFileInUse(const QString &filename) const { Q_UNUSED(filename) return false; }

  virtual qint64 position_nanosec() const = 0;
  virtual qint64 length_nanosec() const = 0;

  virtual const Scope &scope(const int chunk_length) { Q_UNUSED(chunk_length); return scope_; }

  virtual void RefreshMarkers(const quint64 beginning_offset_nanosec, const qint64 end_offset_nanosec) {
    beginning_offset_nanosec_ = beginning_offset_nanosec;
    end_offset_nanosec_ = end_offset_nanosec;
  }

  virtual OutputDetailsList GetOutputsList() const = 0;
  virtual bool ValidOutput(const QString &output) = 0;
  virtual QString DefaultOutput() const = 0;
  virtual bool CustomDeviceSupport(const QString &output) const = 0;
  virtual bool ALSADeviceSupport(const QString &output) const = 0;
  virtual bool ExclusiveModeSupport(const QString &output) const = 0;
  virtual bool FadingSupport(const QString &output) const = 0;

  bool Play(const QUrl &media_url, const QUrl &stream_url, const bool pause, const TrackChangeFlags flags, const bool force_stop_at_end, const quint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const quint64 offset_nanosec, const std::optional<double> ebur128_integrated_loudness_lufs);
  void SetVolume(const uint volume);
  void SetMute(const bool mute);

 public Q_SLOTS:
  virtual void ReloadSettings();
  void UpdateVolume(const uint volume);
  void UpdateMute(const bool mute);
  void EmitAboutToFinish();
  void EmitAutoCrossfadeDue();
  void UpdateSpotifyAccessToken(const QString &spotify_access_token);

 public:
  bool volume_control() const { return volume_control_; }
  inline uint volume() const { return volume_; }
  inline bool is_muted() const { return muted_; }

  bool is_fadeout_enabled() const { return fadeout_enabled_; }
  bool is_autocrossfade_enabled() const { return autocrossfade_enabled_; }
  bool crossfade_same_album() const { return crossfade_same_album_; }

  static const int kScopeSize = 1024;

  QVariant device() { return device_; }

 public Q_SLOTS:
  virtual void SetStereoBalancerEnabled(const bool enabled) { Q_UNUSED(enabled) }
  virtual void SetStereoBalance(const float value) { Q_UNUSED(value) }
  virtual void SetEqualizerEnabled(const bool enabled) { Q_UNUSED(enabled) }
  virtual void SetEqualizerParameters(const int preamp, const QList<int> &band_gains) { Q_UNUSED(preamp) Q_UNUSED(band_gains) }

 Q_SIGNALS:
  void TrackAboutToEnd();
  void AutoCrossfadeDue();

  void TrackEnded();

  void Error(const QString &text);

  void FatalError();
  void InvalidSongRequested(const QUrl &url);
  void ValidSongRequested(const QUrl &url);

  void MetaData(const EngineMetadata &metadata);

  void StateChanged(const EngineBase::State state);

  void VolumeChanged(const uint volume);
  void MuteChanged(const bool mute);

  void Finished();

 private:
#ifdef HAVE_SPOTIFY
  virtual void SetSpotifyAccessToken() {}
#endif

 protected:
  double EBUR128LoudnessNormalizingGain_dB(const std::optional<double> ebur128_integrated_loudness_lufs) const;

  bool playbin3_enabled_;
  bool exclusive_mode_;
  bool volume_control_;
  bool volume_exponential_;
  uint volume_;
  bool muted_;
  quint64 beginning_offset_nanosec_;
  qint64 end_offset_nanosec_;
  QUrl media_url_;
  QUrl stream_url_;
  double ebur128_loudness_normalizing_gain_db_;
  Scope scope_;

  QString output_;
  QVariant device_;

  bool rg_enabled_;
  int rg_mode_;
  double rg_preamp_;
  double rg_fallbackgain_;
  bool rg_compression_;

  bool ebur128_loudness_normalization_;
  double ebur128_target_level_lufs_;
  bool ebur128_compression_;

  quint64 buffer_duration_nanosec_;
  double buffer_low_watermark_;
  double buffer_high_watermark_;

  int device_warmup_duration_ms_;

  bool fadeout_enabled_;
  bool crossfade_enabled_;
  bool autocrossfade_enabled_;
  bool crossfade_same_album_;
  bool fadeout_pause_enabled_;
  qint64 fadeout_duration_;
  qint64 fadeout_duration_nanosec_;
  qint64 fadeout_pause_duration_;
  qint64 fadeout_pause_duration_nanosec_;

  QString proxy_address_;
  bool proxy_authentication_;
  QString proxy_user_;
  QString proxy_pass_;

  bool channels_enabled_;
  int channels_;

  bool bs2b_enabled_;
  bool strict_ssl_enabled_;

#ifdef HAVE_SPOTIFY
  QString spotify_access_token_;
  SpotifySettings::Bitrate spotify_bitrate_;
#endif

  bool about_to_end_emitted_;
  bool auto_crossfade_due_emitted_;

  Q_DISABLE_COPY(EngineBase)
};

Q_DECLARE_METATYPE(EngineBase::State)
Q_DECLARE_METATYPE(EngineBase::TrackChangeType)
Q_DECLARE_METATYPE(EngineBase::OutputDetails)
Q_DECLARE_OPERATORS_FOR_FLAGS(EngineBase::TrackChangeFlags)

#endif  // ENGINEBASE_H
