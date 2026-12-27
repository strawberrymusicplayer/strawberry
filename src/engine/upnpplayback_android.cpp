// SPDX-License-Identifier: GPL-3.0-or-later

#include "upnpplayback_android.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include <QMetaObject>
#include <QMimeDatabase>
#include <QPointer>
#include <QTimer>

#include "upnpmediarelay_android.h"

namespace {

constexpr qint64 kNanosecondsPerSecond = 1000000000;
constexpr int kPollIntervalMs = 1000;
constexpr int kMaximumStartupPolls = 12;

qint64 ParseTime(const QString &time) {
  const QStringList parts = time.split(u':');
  if (parts.size() != 3) return -1;
  bool hours_ok = false;
  bool minutes_ok = false;
  bool seconds_ok = false;
  const qint64 hours = parts[0].toLongLong(&hours_ok);
  const int minutes = parts[1].toInt(&minutes_ok);
  const double seconds = parts[2].toDouble(&seconds_ok);
  if (!hours_ok || !minutes_ok || !seconds_ok || hours < 0 || hours > 100000 || minutes < 0 || minutes >= 60 || !std::isfinite(seconds) || seconds < 0 || seconds >= 60) return -1;
  return ((hours * 3600 + minutes * 60) * kNanosecondsPerSecond) + static_cast<qint64>(seconds * kNanosecondsPerSecond);
}

QByteArray ContentType(const QString &filename) {
  const QString type = QMimeDatabase().mimeTypeForFile(filename, QMimeDatabase::MatchExtension).name();
  return type.startsWith(QLatin1String("audio/")) ? type.toLatin1() : QByteArray();
}

}  // namespace

UpnpPlayback::UpnpPlayback(const UpnpRenderer &renderer, QObject *parent)
    : QObject(parent), renderer_(renderer), control_(renderer, this), rendering_control_(renderer, this), relay_(new UpnpMediaRelay), timer_(new QTimer(this)) {
  relay_->moveToThread(&relay_thread_);
  QObject::connect(&relay_thread_, &QThread::finished, relay_, &QObject::deleteLater);
  QObject::connect(relay_, &UpnpMediaRelay::Error, this, [this](const QString &message) {
    if (state_ == EngineBase::State::Playing || state_ == EngineBase::State::Paused) Fail(message);
  });
  relay_thread_.start();
  timer_->setInterval(kPollIntervalMs);
  QObject::connect(timer_, &QTimer::timeout, this, &UpnpPlayback::Poll);
}

UpnpPlayback::~UpnpPlayback() {
  control_.Cancel();
  rendering_control_.Cancel();
  relay_thread_.quit();
  relay_thread_.wait();
}

bool UpnpPlayback::Load(const QUrl &media_url, const QUrl &stream_url, const quint64 beginning_nanosec, const qint64 end_nanosec) {
  ++generation_;
  timer_->stop();
  control_.ClearPending();
  if (remote_active_) {
    const quint64 generation = generation_;
    control_.Stop([this, generation](const UpnpControl::Result &result) {
      if (generation == generation_ && !result.success) Fail(tr("Could not stop the previous track: %1").arg(result.error));
    });
  }
  QMetaObject::invokeMethod(relay_, &UpnpMediaRelay::Stop, Qt::QueuedConnection);
  media_url_ = media_url;
  filename_ = stream_url.isLocalFile() && stream_url.host().isEmpty() ? stream_url.toLocalFile() : QString();
  content_type_ = ContentType(filename_);
  position_nanosec_ = 0;
  beginning_nanosec_ = beginning_nanosec <= static_cast<quint64>(std::numeric_limits<qint64>::max()) ? static_cast<qint64>(beginning_nanosec) : -1;
  end_nanosec_ = end_nanosec;
  length_nanosec_ = end_nanosec_ > beginning_nanosec_ ? end_nanosec_ - beginning_nanosec_ : 0;
  starting_ = false;
  paused_before_play_ = false;
  poll_pending_ = false;
  seen_playing_ = false;
  startup_polls_ = 0;
  if (filename_.isEmpty() || content_type_.isEmpty() || beginning_nanosec_ < 0) {
    QTimer::singleShot(0, this, [this, generation = generation_]() {
      if (generation == generation_) Fail(tr("This source cannot be played on the network player. Only supported local and NAS audio files can be used."));
    });
    return false;
  }
  SetState(EngineBase::State::Idle);
  return true;
}

bool UpnpPlayback::Play(const bool pause, const quint64 offset_nanosec) {
  if (filename_.isEmpty() || offset_nanosec > static_cast<quint64>(std::numeric_limits<qint64>::max() - beginning_nanosec_)) return false;
  desired_pause_ = pause;
  starting_ = true;
  position_nanosec_ = static_cast<qint64>(offset_nanosec);
  const quint64 generation = generation_;
  SetState(pause ? EngineBase::State::Paused : EngineBase::State::Playing);
  if (generation != generation_) return false;
  StartRelay(offset_nanosec);
  return true;
}

void UpnpPlayback::StartRelay(const quint64 offset_nanosec) {
  const quint64 generation = generation_;
  const QString filename = filename_;
  const QByteArray content_type = content_type_;
  const QHostAddress local = renderer_.local_address;
  const QHostAddress receiver = renderer_.address;
  const QPointer<UpnpPlayback> guard(this);
  UpnpMediaRelay *relay = relay_;
  QMetaObject::invokeMethod(relay, [relay, guard, filename, content_type, local, receiver, generation, offset_nanosec]() {
    QString error;
    const bool success = relay->Start(filename, content_type, local, receiver, &error);
    const QUrl uri = success ? relay->url() : QUrl();
    if (!guard) return;
    QMetaObject::invokeMethod(guard, [guard, success, error, uri, generation, offset_nanosec]() {
      if (!guard || generation != guard->generation_) return;
      if (!success) guard->Fail(error);
      else guard->StartTransport(uri, generation, offset_nanosec);
    }, Qt::QueuedConnection);
  }, Qt::QueuedConnection);
}

void UpnpPlayback::StartTransport(const QUrl &uri, const quint64 generation, const quint64 offset_nanosec) {
  remote_active_ = true;
  control_.SetUri(uri, [this, generation, offset_nanosec](const UpnpControl::Result &result) {
    if (generation != generation_) return;
    if (!result.success) {
      Fail(result.error);
      return;
    }
    if (desired_pause_) {
      starting_ = false;
      paused_before_play_ = true;
      initial_offset_nanosec_ = offset_nanosec;
      position_nanosec_ = static_cast<qint64>(offset_nanosec);
      SetState(EngineBase::State::Paused);
      return;
    }
    StartPlaying(generation, offset_nanosec);
  });
}

void UpnpPlayback::StartPlaying(const quint64 generation, const quint64 offset_nanosec) {
  control_.Play([this, generation, offset_nanosec](const UpnpControl::Result &play) {
    if (generation != generation_) return;
    if (!play.success) {
      Fail(play.error);
      return;
    }
    const auto finish = [this, generation](const UpnpControl::Result &seek) {
      if (generation != generation_) return;
      if (!seek.success) {
        Fail(tr("The network player could not continue at the requested position: %1").arg(seek.error));
        return;
      }
      starting_ = false;
      if (desired_pause_) Pause();
      else SetState(EngineBase::State::Playing);
      timer_->start();
      Poll();
    };
    const qint64 target = beginning_nanosec_ + static_cast<qint64>(offset_nanosec);
    if (target > 0) control_.Seek(target, finish);
    else finish({true, {}, {}});
  });
}

void UpnpPlayback::Stop(UpnpControl::Callback callback) {
  const bool active = remote_active_;
  ++generation_;
  timer_->stop();
  control_.ClearPending();
  starting_ = false;
  paused_before_play_ = false;
  poll_pending_ = false;
  if (active) {
    const quint64 generation = generation_;
    control_.Stop([this, generation, callback](const UpnpControl::Result &result) {
      if (generation != generation_) return;
      if (result.success) remote_active_ = false;
      if (!result.success) Q_EMIT Error(tr("Could not stop the network player: %1").arg(result.error));
      if (callback) callback(result);
    });
  }
  QMetaObject::invokeMethod(relay_, &UpnpMediaRelay::Stop, Qt::QueuedConnection);
  media_url_.clear();
  filename_.clear();
  position_nanosec_ = 0;
  length_nanosec_ = 0;
  SetState(EngineBase::State::Empty);
  if (!active && callback) callback({true, {}, {}});
}

void UpnpPlayback::Pause() {
  desired_pause_ = true;
  if (starting_ || paused_before_play_) {
    SetState(EngineBase::State::Paused);
    return;
  }
  const quint64 generation = generation_;
  control_.Pause([this, generation](const UpnpControl::Result &result) {
    if (generation != generation_) return;
    if (!result.success) Fail(result.error);
  });
  if (generation == generation_ && desired_pause_) SetState(EngineBase::State::Paused);
}

void UpnpPlayback::Unpause() {
  desired_pause_ = false;
  if (paused_before_play_) {
    paused_before_play_ = false;
    starting_ = true;
    const quint64 generation = generation_;
    SetState(EngineBase::State::Playing);
    if (generation == generation_) StartPlaying(generation, initial_offset_nanosec_);
    return;
  }
  if (starting_) {
    SetState(EngineBase::State::Playing);
    return;
  }
  const quint64 generation = generation_;
  control_.Play([this, generation](const UpnpControl::Result &result) {
    if (generation != generation_) return;
    if (!result.success) Fail(result.error);
  });
  if (generation == generation_ && !desired_pause_) SetState(EngineBase::State::Playing);
}

void UpnpPlayback::Seek(const quint64 offset_nanosec) {
  if (offset_nanosec > static_cast<quint64>(std::numeric_limits<qint64>::max() - beginning_nanosec_)) {
    Q_EMIT Error(tr("Invalid network playback position."));
    return;
  }
  if (paused_before_play_) {
    initial_offset_nanosec_ = offset_nanosec;
    position_nanosec_ = static_cast<qint64>(offset_nanosec);
    return;
  }
  if (starting_) {
    Q_EMIT Error(tr("Wait until the network player has started before seeking."));
    return;
  }
  const quint64 generation = generation_;
  control_.Seek(beginning_nanosec_ + static_cast<qint64>(offset_nanosec), [this, generation, offset_nanosec](const UpnpControl::Result &result) {
    if (generation != generation_) return;
    if (!result.success) Q_EMIT Error(tr("The network player could not seek: %1").arg(result.error));
    else position_nanosec_ = static_cast<qint64>(offset_nanosec);
  });
}

void UpnpPlayback::SetVolume(const uint volume) {
  if (!volume_ready_) {
    Q_EMIT Error(tr("The network player volume is not available yet."));
    return;
  }
  rendering_control_.SetVolume(volume, [this](const UpnpControl::Result &result) {
    if (!result.success) {
      Q_EMIT Error(tr("Could not change the network player volume: %1").arg(result.error));
      ReadVolume();
    }
  });
}

void UpnpPlayback::SetMute(const bool mute) {
  if (!mute_ready_) {
    Q_EMIT Error(tr("The network player mute state is not available yet."));
    return;
  }
  rendering_control_.SetMute(mute, [this](const UpnpControl::Result &result) {
    if (!result.success) {
      Q_EMIT Error(tr("Could not change network player mute: %1").arg(result.error));
      ReadVolume();
    }
  });
}

void UpnpPlayback::ReadVolume() {
  rendering_control_.GetVolume([this](const UpnpControl::Result &result) {
    bool ok = false;
    const uint volume = result.values.value(QStringLiteral("CurrentVolume")).toUInt(&ok);
    if (result.success && ok && volume <= 100) {
      volume_ready_ = true;
      Q_EMIT VolumeChanged(volume);
    }
    else Q_EMIT Error(tr("Could not read the network player volume."));
  });
  rendering_control_.GetMute([this](const UpnpControl::Result &result) {
    const QString mute = result.values.value(QStringLiteral("CurrentMute"));
    if (result.success && (mute == QLatin1String("0") || mute == QLatin1String("1"))) {
      mute_ready_ = true;
      Q_EMIT MuteChanged(mute == QLatin1String("1"));
    }
    else Q_EMIT Error(tr("Could not read the network player mute state."));
  });
}

void UpnpPlayback::RefreshMarkers(const quint64 beginning_nanosec, const qint64 end_nanosec) {
  if (beginning_nanosec > static_cast<quint64>(std::numeric_limits<qint64>::max())) {
    Fail(tr("Invalid network playback markers."));
    return;
  }
  if (position_nanosec_ > std::numeric_limits<qint64>::max() - beginning_nanosec_) {
    Fail(tr("Invalid network playback position."));
    return;
  }
  const qint64 absolute_position = position_nanosec_ + beginning_nanosec_;
  beginning_nanosec_ = static_cast<qint64>(beginning_nanosec);
  end_nanosec_ = end_nanosec;
  position_nanosec_ = std::max<qint64>(0, absolute_position - beginning_nanosec_);
  length_nanosec_ = end_nanosec_ > beginning_nanosec_ ? end_nanosec_ - beginning_nanosec_ : 0;
}

void UpnpPlayback::SetState(const EngineBase::State state) {
  if (state_ == state) return;
  state_ = state;
  Q_EMIT StateChanged(state);
}

void UpnpPlayback::Fail(const QString &message) {
  ++generation_;
  timer_->stop();
  control_.ClearPending();
  if (remote_active_) {
    control_.Stop([this](const UpnpControl::Result &result) {
      if (result.success) remote_active_ = false;
      else Q_EMIT Error(tr("Could not stop the network player: %1").arg(result.error));
    });
  }
  starting_ = false;
  paused_before_play_ = false;
  poll_pending_ = false;
  QMetaObject::invokeMethod(relay_, &UpnpMediaRelay::Stop, Qt::QueuedConnection);
  SetState(EngineBase::State::Error);
  Q_EMIT Error(message);
}

void UpnpPlayback::Poll() {
  if (poll_pending_ || starting_) return;
  poll_pending_ = true;
  const quint64 generation = generation_;
  control_.GetTransportInfo([this, generation](const UpnpControl::Result &result) {
    if (generation != generation_) return;
    if (!result.success) {
      Fail(result.error);
      return;
    }
    const QString transport = result.values.value(QStringLiteral("CurrentTransportState"));
    if (transport == QLatin1String("PLAYING")) {
      startup_polls_ = 0;
      if (!seen_playing_) {
        seen_playing_ = true;
        Q_EMIT ValidSongRequested(media_url_);
        if (generation != generation_) return;
      }
      PollPosition(generation);
    }
    else if (transport == QLatin1String("PAUSED_PLAYBACK")) {
      startup_polls_ = 0;
      seen_playing_ = true;
      PollPosition(generation);
    }
    else if (transport == QLatin1String("TRANSITIONING") || (!seen_playing_ && transport == QLatin1String("STOPPED"))) {
      poll_pending_ = false;
      if (++startup_polls_ >= kMaximumStartupPolls) Fail(tr("The network player did not start playing the track."));
    }
    else if (transport == QLatin1String("STOPPED") && seen_playing_ && length_nanosec_ > 0 &&
             position_nanosec_ >= std::max<qint64>(0, length_nanosec_ - 3 * kNanosecondsPerSecond)) {
      poll_pending_ = false;
      timer_->stop();
      remote_active_ = false;
      SetState(EngineBase::State::Idle);
      if (generation == generation_) Q_EMIT TrackEnded();
    }
    else {
      Fail(tr("The network player stopped unexpectedly."));
    }
  });
}

void UpnpPlayback::PollPosition(const quint64 generation) {
  control_.GetPositionInfo([this, generation](const UpnpControl::Result &result) {
    if (generation != generation_) return;
    poll_pending_ = false;
    if (!result.success) {
      Fail(result.error);
      return;
    }
    const qint64 position = ParseTime(result.values.value(QStringLiteral("RelTime")));
    const qint64 duration = ParseTime(result.values.value(QStringLiteral("TrackDuration")));
    if (position >= 0) position_nanosec_ = std::max<qint64>(0, position - beginning_nanosec_);
    if (end_nanosec_ <= beginning_nanosec_ && duration > beginning_nanosec_) length_nanosec_ = duration - beginning_nanosec_;
    if (end_nanosec_ > beginning_nanosec_ && position >= end_nanosec_) {
      timer_->stop();
      SetState(EngineBase::State::Idle);
      if (generation == generation_) Q_EMIT TrackEnded();
    }
  });
}
