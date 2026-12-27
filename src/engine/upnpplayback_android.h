// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef UPNPPLAYBACK_ANDROID_H
#define UPNPPLAYBACK_ANDROID_H

#include <QByteArray>
#include <QObject>
#include <QThread>
#include <QUrl>

#include "enginebase.h"
#include "upnpcontrol_android.h"
#include "upnpdiscovery_android.h"

class QTimer;
class UpnpMediaRelay;

class UpnpPlayback : public QObject {
  Q_OBJECT

 public:
  explicit UpnpPlayback(const UpnpRenderer &renderer, QObject *parent = nullptr);
  ~UpnpPlayback() override;

  bool Load(const QUrl &media_url, const QUrl &stream_url, quint64 beginning_nanosec, qint64 end_nanosec);
  bool Play(bool pause, quint64 offset_nanosec);
  void Stop(UpnpControl::Callback callback = {});
  void Pause();
  void Unpause();
  void Seek(quint64 offset_nanosec);
  void SetVolume(uint volume);
  void SetMute(bool mute);
  void ReadVolume();
  void RefreshMarkers(quint64 beginning_nanosec, qint64 end_nanosec);

  EngineBase::State state() const { return state_; }
  qint64 position_nanosec() const { return position_nanosec_; }
  qint64 length_nanosec() const { return length_nanosec_; }
  QString renderer_name() const { return renderer_.name; }
  QString renderer_id() const { return renderer_.udn; }

 Q_SIGNALS:
  void StateChanged(EngineBase::State state);
  void Error(const QString &message);
  void TrackEnded();
  void ValidSongRequested(const QUrl &url);
  void VolumeChanged(uint volume);
  void MuteChanged(bool mute);

 private:
  void SetState(EngineBase::State state);
  void Fail(const QString &message);
  void StartRelay(quint64 offset_nanosec);
  void StartTransport(const QUrl &uri, quint64 generation, quint64 offset_nanosec);
  void StartPlaying(quint64 generation, quint64 offset_nanosec);
  void Poll();
  void PollPosition(quint64 generation);

  UpnpRenderer renderer_;
  UpnpControl control_;
  UpnpControl rendering_control_;
  QThread relay_thread_;
  UpnpMediaRelay *relay_;
  QTimer *timer_;
  QUrl media_url_;
  QString filename_;
  QByteArray content_type_;
  EngineBase::State state_ = EngineBase::State::Empty;
  quint64 generation_ = 0;
  qint64 beginning_nanosec_ = 0;
  qint64 end_nanosec_ = 0;
  qint64 position_nanosec_ = 0;
  qint64 length_nanosec_ = 0;
  bool desired_pause_ = false;
  bool starting_ = false;
  bool paused_before_play_ = false;
  quint64 initial_offset_nanosec_ = 0;
  bool poll_pending_ = false;
  bool seen_playing_ = false;
  bool remote_active_ = false;
  bool volume_ready_ = false;
  bool mute_ready_ = false;
  int startup_polls_ = 0;
};

#endif  // UPNPPLAYBACK_ANDROID_H
