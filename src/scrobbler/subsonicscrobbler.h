/*
 * Strawberry Music Player
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
 * Copyright 2020, Pascal Below <spezifisch@below.fr>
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

#ifndef SUBSONICSCROBBLER_H
#define SUBSONICSCROBBLER_H

#include "config.h"

#include <QDateTime>
#include <QList>
#include <QVariant>
#include <QString>
#include <QTimer>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "scrobblerservice.h"

class ScrobblerSettingsService;
class SubsonicService;
class StreamingServices;

class SubsonicScrobbler : public ScrobblerService {
  Q_OBJECT

 public:
  explicit SubsonicScrobbler(const SharedPtr<ScrobblerSettingsService> settings, const SharedPtr<NetworkAccessManager> network, const SharedPtr<StreamingServices> streaming_services, QObject *parent = nullptr);

  void ReloadSettings() override;

  bool enabled() const override { return enabled_; }
  bool authentication_required() const override { return true; }
  bool authenticated() const override { return true; }
  bool use_authorization_header() const override { return false; }
  QByteArray authorization_header() const override { return QByteArray(); }

  void UpdateNowPlaying(const Song &song) override;
  void ClearPlaying() override;
  void Scrobble(const Song &song) override;

  void Start(const bool initial = false) override;
  void Stop() override;
  void ScheduleSendScrobbles();

  bool submitted() const override { return submitted_; }

  SharedPtr<SubsonicService> service() const;

 public Q_SLOTS:
  void WriteCache() override {}

 protected:
  // Sends the scrobble to the Subsonic server, virtual for the tests.
  virtual void SendScrobble(const QString &song_id, const QDateTime &time);

 private:
  void SendScrobbles();

  // The song and time of a scrobble that is pending, since another song can be playing when the scrobble is sent.
  struct PendingScrobble {
    QString song_id;
    QDateTime time;
  };

  const SharedPtr<StreamingServices> streaming_services_;
  bool enabled_;
  bool submitted_;
  Song song_playing_;
  QDateTime time_;
  // Whether the song playing was added to the pending scrobbles, it's only scrobbled once, also after the pending scrobbles were sent.
  bool scrobbled_;
  // The scrobbles waiting for the submit delay, or for scrobbling to be switched on or offline mode to be switched off.
  QList<PendingScrobble> pending_scrobbles_;
  QTimer timer_send_scrobbles_;
};

#endif  // SUBSONICSCROBBLER_H
