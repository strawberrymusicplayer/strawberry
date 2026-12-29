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

#ifndef WINSYSTEMMEDIATRANSPORTCONTROLS_H
#define WINSYSTEMMEDIATRANSPORTCONTROLS_H

#include "config.h"

#include <windows.h>

#include <QObject>
#include <QMutex>
#include <QString>
#include <QUrl>
#include <QImage>

#include "includes/shared_ptr.h"
#include "engine/enginebase.h"

class QTimer;

class Player;
class Song;
class AlbumCoverLoaderResult;

class WinSystemMediaTransportControls : public QObject {
  Q_OBJECT

  friend class WinSystemMediaTransportControlsTest;

 public:
  explicit WinSystemMediaTransportControls(SharedPtr<Player> player, QObject *parent = nullptr);
  ~WinSystemMediaTransportControls() override;

  bool Initialize(const HWND hwnd);

 public Q_SLOTS:
  void EngineStateChanged(EngineBase::State state);
  void CurrentSongChanged(const Song &song);
  void AlbumCoverLoaded(const Song &song, const AlbumCoverLoaderResult &result);
  void Seeked(const qint64 microseconds);

 private Q_SLOTS:
  void HandleButtonPressed(const int button);

 private:
  void UpdatePlaybackStatus(EngineBase::State state);
  void UpdateMetadata(const Song &song);
  bool EngineHasCurrentSong() const;
  void UpdateTimeline();
  void SetTimelinePosition(const qint64 position_nanosec);
  void SetThumbnail(const QImage &image);
  void SetThumbnailFromStream(const quint64 thumbnail_id, void *stream);
  void ClearThumbnail();

  SharedPtr<Player> player_;

  bool ro_initialized_;
  void *smtc_;
  void *smtc2_;
  void *updater_;
  void *button_handler_;
  qint64 button_pressed_token_;

  EngineBase::State state_;
  QUrl current_song_url_;
  qint64 current_duration_nanosec_;
  QTimer *timeline_timer_;
  quint64 thumbnail_id_;

  struct HandlerGate {
    QMutex mutex;
    bool open = true;
  };
  SharedPtr<HandlerGate> handler_gate_;
  void *thumbnail_store_operation_;
};

#endif  // WINSYSTEMMEDIATRANSPORTCONTROLS_H
