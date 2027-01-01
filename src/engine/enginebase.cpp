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

#include "config.h"

#include <cmath>

#include <QtGlobal>
#include <QVariant>
#include <QUrl>
#include <QSettings>
#include <QNetworkProxy>

#include "constants/timeconstants.h"
#include "core/logging.h"
#include "core/settings.h"
#include "network/networkproxyfactory.h"
#include "enginebase.h"
#include "constants/backendsettings.h"
#include "constants/networkproxysettings.h"
#ifdef HAVE_SPOTIFY
#  include "constants/spotifysettings.h"
#endif

EngineBase::EngineBase(QObject *parent)
    : QObject(parent),
      playbin3_enabled_(true),
      exclusive_mode_(false),
      volume_control_(true),
      volume_exponential_(false),
      volume_(100),
      muted_(false),
      beginning_offset_nanosec_(0),
      end_offset_nanosec_(0),
      ebur128_loudness_normalizing_gain_db_(0.0),
      scope_(kScopeSize),
      rg_enabled_(false),
      rg_mode_(0),
      rg_preamp_(0.0),
      rg_fallbackgain_(0.0),
      rg_compression_(true),
      ebur128_loudness_normalization_(false),
      ebur128_target_level_lufs_(-23.0),
      ebur128_compression_(true),
      buffer_duration_nanosec_(BackendSettings::kDefaultBufferDuration * kNsecPerMsec),
      buffer_low_watermark_(BackendSettings::kDefaultBufferLowWatermark),
      buffer_high_watermark_(BackendSettings::kDefaultBufferHighWatermark),
      device_warmup_duration_ms_(BackendSettings::kDefaultDeviceWarmupDuration),
      fadeout_enabled_(true),
      crossfade_enabled_(true),
      autocrossfade_enabled_(false),
      crossfade_same_album_(false),
      fadeout_pause_enabled_(false),
      fadeout_duration_(2),
      fadeout_duration_nanosec_(2 * kNsecPerSec),
      fadeout_pause_duration_(0),
      fadeout_pause_duration_nanosec_(0),
      proxy_authentication_(false),
      channels_enabled_(false),
      channels_(0),
      bs2b_enabled_(false),
      strict_ssl_enabled_(false),
#ifdef HAVE_SPOTIFY
      spotify_bitrate_(SpotifySettings::kDefaultBitrate),
#endif
      about_to_end_emitted_(false),
      auto_crossfade_due_emitted_(false) {}

EngineBase::~EngineBase() = default;

void EngineBase::StartPreloading(const QUrl &media_url, const QUrl &stream_url, const bool force_stop_at_end, const qint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const std::optional<double> ebur128_integrated_loudness_lufs) {

  Q_UNUSED(media_url)
  Q_UNUSED(stream_url)
  Q_UNUSED(force_stop_at_end)
  Q_UNUSED(beginning_offset_nanosec)
  Q_UNUSED(end_offset_nanosec)
  Q_UNUSED(ebur128_integrated_loudness_lufs)

}

bool EngineBase::Load(const QUrl &media_url, const QUrl &stream_url, const TrackChangeFlags track_change_flags, const bool force_stop_at_end, const quint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const std::optional<double> ebur128_integrated_loudness_lufs) {

  Q_UNUSED(track_change_flags)
  Q_UNUSED(force_stop_at_end);

  media_url_ = media_url;
  stream_url_ = stream_url;
  beginning_offset_nanosec_ = beginning_offset_nanosec;
  end_offset_nanosec_ = end_offset_nanosec;

  ebur128_loudness_normalizing_gain_db_ = EBUR128LoudnessNormalizingGain_dB(ebur128_integrated_loudness_lufs);

  about_to_end_emitted_ = false;
  auto_crossfade_due_emitted_ = false;

  return true;

}

// Let's suppose the loudness is -12 dB, while the target level is -23 dB.
// In that case, we'd need to apply -11 dB of gain, which is computed as:
//   -12 dB + x dB = -23 dB --> x dB = -23 dB - (-12 dB)
double EngineBase::EBUR128LoudnessNormalizingGain_dB(const std::optional<double> ebur128_integrated_loudness_lufs) const {

  if (!ebur128_loudness_normalization_ || !ebur128_integrated_loudness_lufs || !std::isfinite(*ebur128_integrated_loudness_lufs)) return 0.0;

  return ebur128_target_level_lufs_ - *ebur128_integrated_loudness_lufs;

}

// Plays a media stream represented with the URL 'u' from the given 'beginning' to the given 'end' (usually from 0 to a song's length).
// Both markers should be passed in nanoseconds. 'end' can be negative, indicating that the real length of 'u' stream is unknown.
bool EngineBase::Play(const QUrl &media_url, const QUrl &stream_url, const bool pause, const TrackChangeFlags flags, const bool force_stop_at_end, const quint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const quint64 offset_nanosec, const std::optional<double> ebur128_integrated_loudness_lufs) {

  if (!Load(media_url, stream_url, flags, force_stop_at_end, beginning_offset_nanosec, end_offset_nanosec, ebur128_integrated_loudness_lufs)) {
    return false;
  }

  return Play(pause, offset_nanosec);

}

void EngineBase::UpdateVolume(const uint volume) {

  volume_ = volume;
  Q_EMIT VolumeChanged(volume);

}

void EngineBase::UpdateMute(const bool mute) {

  muted_ = mute;
  Q_EMIT MuteChanged(mute);

}

void EngineBase::SetVolume(const uint volume) {

  volume_ = volume;
  SetVolumeSW(volume);

}

void EngineBase::SetMute(const bool mute) {

  muted_ = mute;
  SetMuteSW(mute);

}

void EngineBase::ReloadSettings() {

  Settings s;

  s.beginGroup(BackendSettings::kSettingsGroup);

  if (s.contains(BackendSettings::kOutput)) {
    output_ = s.value(BackendSettings::kOutput).toString();
  }

  if (s.contains(BackendSettings::kDevice)) {
    device_ = s.value(BackendSettings::kDevice);
  }

  playbin3_enabled_ = s.value(BackendSettings::kPlaybin3, BackendSettings::kDefaultPlaybin3).toBool();

  exclusive_mode_ = s.value(BackendSettings::kExclusiveMode, BackendSettings::kDefaultExclusiveMode).toBool();

  volume_control_ = s.value(BackendSettings::kVolumeControl, BackendSettings::kDefaultVolumeControl).toBool();
  volume_exponential_ = s.value(BackendSettings::kVolumeExponential, BackendSettings::kDefaultVolumeExponential).toBool();

  channels_enabled_ = s.value(BackendSettings::kChannelsEnabled, BackendSettings::kDefaultChannelsEnabled).toBool();
  channels_ = s.value(BackendSettings::kChannels, BackendSettings::kDefaultChannels).toInt();

  buffer_duration_nanosec_ = s.value(BackendSettings::kBufferDuration, BackendSettings::kDefaultBufferDuration).toULongLong() * kNsecPerMsec;
  buffer_low_watermark_ = s.value(BackendSettings::kBufferLowWatermark, BackendSettings::kDefaultBufferLowWatermark).toDouble();
  buffer_high_watermark_ = s.value(BackendSettings::kBufferHighWatermark, BackendSettings::kDefaultBufferHighWatermark).toDouble();

  device_warmup_duration_ms_ = s.value(BackendSettings::kDeviceWarmupDuration, BackendSettings::kDefaultDeviceWarmupDuration).toInt();

  rg_enabled_ = s.value(BackendSettings::kRgEnabled, BackendSettings::kDefaultRgEnabled).toBool();
  rg_mode_ = s.value(BackendSettings::kRgMode, BackendSettings::kDefaultRgMode).toInt();
  rg_preamp_ = s.value(BackendSettings::kRgPreamp, BackendSettings::kDefaultRgPreamp).toDouble();
  rg_fallbackgain_ = s.value(BackendSettings::kRgFallbackGain, BackendSettings::kDefaultRgFallbackGain).toDouble();
  rg_compression_ = s.value(BackendSettings::kRgCompression, BackendSettings::kDefaultRgCompression).toBool();

  ebur128_loudness_normalization_ = s.value(BackendSettings::kEBUR128LoudnessNormalization, BackendSettings::kDefaultEBUR128LoudnessNormalization).toBool();
  ebur128_target_level_lufs_ = s.value(BackendSettings::kEBUR128TargetLevelLUFS, BackendSettings::kDefaultEBUR128TargetLevelLUFS).toDouble();
  ebur128_compression_ = s.value(BackendSettings::kEBUR128Compression, BackendSettings::kDefaultEBUR128Compression).toBool();

  fadeout_enabled_ = s.value(BackendSettings::kFadeoutEnabled, BackendSettings::kDefaultFadeoutEnabled).toBool();
  crossfade_enabled_ = s.value(BackendSettings::kCrossfadeEnabled, BackendSettings::kDefaultCrossfadeEnabled).toBool();
  autocrossfade_enabled_ = s.value(BackendSettings::kAutoCrossfadeEnabled, BackendSettings::kDefaultAutoCrossfadeEnabled).toBool();
  crossfade_same_album_ = !s.value(BackendSettings::kNoCrossfadeSameAlbum, BackendSettings::kDefaultNoCrossfadeSameAlbum).toBool();
  fadeout_pause_enabled_ = s.value(BackendSettings::kFadeoutPauseEnabled, BackendSettings::kDefaultFadeoutPauseEnabled).toBool();
  fadeout_duration_ = s.value(BackendSettings::kFadeoutDuration, BackendSettings::kDefaultFadeoutDuration).toLongLong();
  fadeout_duration_nanosec_ = (fadeout_duration_ * kNsecPerMsec);
  fadeout_pause_duration_ = s.value(BackendSettings::kFadeoutPauseDuration, BackendSettings::kDefaultFadeoutPauseDuration).toLongLong();
  fadeout_pause_duration_nanosec_ = (fadeout_pause_duration_ * kNsecPerMsec);

  bs2b_enabled_ = s.value(BackendSettings::kBS2B, BackendSettings::kDefaultBS2B).toBool();

  strict_ssl_enabled_ = s.value(BackendSettings::kStrictSSL, BackendSettings::kDefaultStrictSSL).toBool();

  s.endGroup();

  s.beginGroup(NetworkProxySettings::kSettingsGroup);
  const NetworkProxySettings::Mode proxy_mode = static_cast<NetworkProxySettings::Mode>(s.value(NetworkProxySettings::kMode, static_cast<int>(NetworkProxySettings::kDefaultMode)).toInt());
  const QNetworkProxy::ProxyType proxy_type = static_cast<QNetworkProxy::ProxyType>(s.value(NetworkProxySettings::kType, NetworkProxySettings::kDefaultType).toInt());
  // GStreamer (souphttpsrc) only supports HTTP proxies, so a SOCKS proxy must not be applied to the engine.
  if (proxy_mode == NetworkProxySettings::Mode::Manual && proxy_type == QNetworkProxy::HttpProxy && s.contains(NetworkProxySettings::kEngine) && s.value(NetworkProxySettings::kEngine).toBool()) {
    const QString proxy_host = s.value(NetworkProxySettings::kHostname).toString();
    const int proxy_port = s.value(NetworkProxySettings::kPort).toInt();
    if (proxy_host.isEmpty() || proxy_port <= 0) {
      proxy_address_.clear();
      proxy_authentication_ = false;
      proxy_user_.clear();
      proxy_pass_.clear();
    }
    else {
      proxy_address_ = QStringLiteral("%1:%2").arg(proxy_host).arg(proxy_port);
      proxy_authentication_ = s.value(NetworkProxySettings::kUseAuthentication).toBool();
      proxy_user_ = s.value(NetworkProxySettings::kUsername).toString();
      proxy_pass_ = s.value(NetworkProxySettings::kPassword).toString();
    }
  }
  else {
    proxy_address_.clear();
    proxy_authentication_ = false;
    proxy_user_.clear();
    proxy_pass_.clear();
  }

  s.endGroup();

#ifdef HAVE_SPOTIFY
  s.beginGroup(SpotifySettings::kSettingsGroup);
  spotify_access_token_ = s.value(SpotifySettings::kAccessToken).toString();
  const SpotifySettings::Bitrate spotify_bitrate = static_cast<SpotifySettings::Bitrate>(s.value(SpotifySettings::kBitrate, static_cast<int>(SpotifySettings::kDefaultBitrate)).toInt());
  switch (spotify_bitrate) {
    case SpotifySettings::Bitrate::Bitrate96:
    case SpotifySettings::Bitrate::Bitrate160:
    case SpotifySettings::Bitrate::Bitrate320:
      spotify_bitrate_ = spotify_bitrate;
      break;
    default:
      spotify_bitrate_ = SpotifySettings::kDefaultBitrate;
      break;
  }
  s.endGroup();
#endif

}

void EngineBase::EmitAboutToFinish() {

  if (about_to_end_emitted_) {
    return;
  }

  about_to_end_emitted_ = true;

  Q_EMIT TrackAboutToEnd();

}

void EngineBase::EmitAutoCrossfadeDue() {

  if (auto_crossfade_due_emitted_) {
    return;
  }

  auto_crossfade_due_emitted_ = true;

  Q_EMIT AutoCrossfadeDue();

}

bool EngineBase::ValidOutput(const QString &output) {

  Q_UNUSED(output);

  return true;

}

void EngineBase::UpdateSpotifyAccessToken(const QString &spotify_access_token) {

#ifdef HAVE_SPOTIFY

  spotify_access_token_ = spotify_access_token;

  SetSpotifyAccessToken();

#else

  Q_UNUSED(spotify_access_token)

#endif  // HAVE_SPOTIFY

}
