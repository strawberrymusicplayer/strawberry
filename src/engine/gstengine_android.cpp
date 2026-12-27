// SPDX-License-Identifier: GPL-3.0-or-later

#include "gstengine.h"

#include <utility>

#include <QTimer>

#include "upnpdiscovery_android.h"
#include "upnpplayback_android.h"

void GstEngine::RefreshMarkers(const quint64 beginning_offset_nanosec, const qint64 end_offset_nanosec) {
  EngineBase::RefreshMarkers(beginning_offset_nanosec, end_offset_nanosec);
  if (android_output_) android_output_->RefreshMarkers(beginning_offset_nanosec, end_offset_nanosec);
}

void GstEngine::ConnectAndroidOutput(const UpnpRenderer &renderer) {
  if (android_output_) return;
  android_output_switch_cancelled_ = false;
  Stop(true);
  android_phone_volume_ = volume_;
  android_phone_muted_ = muted_;
  auto *output = new UpnpPlayback(renderer, this);
  android_output_ = output;
  QObject::connect(output, &UpnpPlayback::StateChanged, this, [this, output](const State state) {
    if (android_output_ == output) Q_EMIT StateChanged(state);
  });
  QObject::connect(output, &UpnpPlayback::Error, this, [this, output](const QString &message) {
    if (android_output_ == output) Q_EMIT Error(message);
  });
  QObject::connect(output, &UpnpPlayback::TrackEnded, this, [this, output]() {
    if (android_output_ == output) Q_EMIT TrackEnded();
  });
  QObject::connect(output, &UpnpPlayback::ValidSongRequested, this, [this, output](const QUrl &url) {
    if (android_output_ == output) Q_EMIT ValidSongRequested(url);
  });
  QObject::connect(output, &UpnpPlayback::VolumeChanged, this, [this, output](const uint volume) {
    if (android_output_ == output) UpdateVolume(volume);
  });
  QObject::connect(output, &UpnpPlayback::MuteChanged, this, [this, output](const bool mute) {
    if (android_output_ == output) UpdateMute(mute);
  });
}

void GstEngine::DisconnectAndroidOutput(const bool force, std::function<void(bool)> callback) {
  UpnpPlayback *output = android_output_;
  if (!output) {
    if (callback) callback(true);
    return;
  }
  const auto finish = [this, output, callback = std::move(callback)](const UpnpControl::Result &result) {
    if (android_output_ != output) return;
    android_output_switching_ = false;
    if (!result.success) {
      if (callback) callback(false);
      return;
    }
    android_output_ = nullptr;
    output->deleteLater();
    media_url_.clear();
    stream_url_.clear();
    UpdateVolume(android_phone_volume_);
    UpdateMute(android_phone_muted_);
    if (callback) callback(true);
  };
  if (force) {
    android_output_switching_ = false;
    android_output_switch_cancelled_ = true;
    output->Stop([this, output](const UpnpControl::Result &result) {
      if (!result.success) Q_EMIT Error(tr("Could not stop the network player: %1").arg(result.error));
      output->deleteLater();
    });
    android_output_ = nullptr;
    media_url_.clear();
    stream_url_.clear();
    UpdateVolume(android_phone_volume_);
    UpdateMute(android_phone_muted_);
    // Keep the old control alive long enough to attempt its queued stop.
    QTimer::singleShot(12000, output, &QObject::deleteLater);
    if (callback) callback(true);
  }
  else {
    android_output_switching_ = true;
    android_output_switch_cancelled_ = false;
    output->Stop(finish);
  }
}

QString GstEngine::AndroidOutputName() const {
  return android_output_ ? android_output_->renderer_name() : tr("This phone");
}

QString GstEngine::AndroidOutputId() const {
  return android_output_ ? android_output_->renderer_id() : QString();
}

void GstEngine::ReadAndroidOutputVolume() {
  if (android_output_) android_output_->ReadVolume();
}
