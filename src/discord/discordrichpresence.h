/*
 * Strawberry Music Player
 * Copyright 2025-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef DISCORDRICHPRESENCE_H
#define DISCORDRICHPRESENCE_H

#include "config.h"

#include <QObject>
#include <QString>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "core/player.h"
#include "engine/enginebase.h"

class Song;
class Player;
class PlaylistManager;

class QTimer;

class DiscordRPC;

class DiscordRichPresence : public QObject {
  Q_OBJECT

  friend class DiscordRichPresenceTest;

 public:
  explicit DiscordRichPresence(const SharedPtr<Player> player,
                        const SharedPtr<PlaylistManager> playlist_manager,
                        QObject *parent = nullptr);
  ~DiscordRichPresence() override;

  void ReloadSettings();
  void Stop();

 private Q_SLOTS:
  void DiscordReady();
  void EngineStateChanged(const EngineBase::State state);
  void CurrentSongChanged(const Song &song);
  void CurrentSongMetadataChanged(const Song &song);
  void Seeked(const qint64 seek_microseconds);
  void ResyncPosition();
  void CheckPosition();

 private:
  void SendPresenceUpdate();
  qint64 EngineLengthSecs() const;
  void SetTimestamp(const qint64 seconds = 0);

  const SharedPtr<Player> player_;
  const SharedPtr<PlaylistManager> playlist_manager_;

  class Activity {
   public:
    explicit Activity() : is_radio(false), beginning_nanosec(0), start_timestamp(0), length_secs(0), seek_secs(0) {}
    QUrl url;
    bool is_radio;
    qint64 beginning_nanosec;
    QString title;
    QString artist;
    QString album;
    qint64 start_timestamp;
    qint64 length_secs;
    qint64 seek_secs;
  };
  Activity activity_;
  QTimer *timer_resync_position_;
  QTimer *timer_check_position_;
  bool seeked_to_beginning_;
  bool stopped_;
  DiscordRPC *discord_rpc_;
  int status_display_type_;
};

#endif  // DISCORDRICHPRESENCE_H
