/*
 * Strawberry Music Player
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

#include "config.h"

#include <utility>
#include <memory>

#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/song.h"

#include "audioscrobbler.h"
#include "scrobblersettingsservice.h"
#include "scrobblerservice.h"

using std::make_shared;

AudioScrobbler::AudioScrobbler(QObject *parent)
    : QObject(parent),
      settings_(make_shared<ScrobblerSettingsService>()) {

  ReloadSettings();

}

AudioScrobbler::~AudioScrobbler() {

  while (!services_.isEmpty()) {
    ScrobblerServicePtr service = services_.value(services_.firstKey());
    RemoveService(service);
  }

}

void AudioScrobbler::AddService(ScrobblerServicePtr service) {

  services_.insert(service->name(), service);

  QObject::connect(&*service, &ScrobblerService::ErrorMessage, this, &AudioScrobbler::ErrorReceived);
  const QString service_name = service->name();
  QObject::connect(&*service, &ScrobblerService::LoveFailed, this, [this, service_name](const Song &song) { ServiceLoveFailed(service_name, song); });

  qLog(Debug) << "Registered scrobbler service" << service->name();

}

void AudioScrobbler::RemoveService(ScrobblerServicePtr service) {

  if (!service || !services_.contains(service->name())) return;

  services_.remove(service->name());
  QObject::disconnect(&*service, nullptr, this, nullptr);

  QObject::disconnect(&*service, &ScrobblerService::ErrorMessage, this, &AudioScrobbler::ErrorReceived);

  qLog(Debug) << "Unregistered scrobbler service" << service->name();

}

QList<ScrobblerServicePtr> AudioScrobbler::GetAll() {

  return services_.values();

}

ScrobblerServicePtr AudioScrobbler::ServiceByName(const QString &name) {

  if (services_.contains(name)) return services_.value(name);
  return nullptr;

}

void AudioScrobbler::ReloadSettings() {

  settings_->ReloadSettings();

  const QList<ScrobblerServicePtr> services = services_.values();
  for (ScrobblerServicePtr service : std::as_const(services)) {
    service->ReloadSettings();
  }

  UpdateNowPlayingWhenSwitchedOn();
  ReportLoveFailedWhenSwitchedOn();

}

void AudioScrobbler::ToggleScrobbling() {

  settings_->ToggleScrobbling();

  if (settings_->enabled() && !settings_->offline()) {
    Start();
  }
  else {
    Stop();
  }

  UpdateNowPlayingWhenSwitchedOn();
  ReportLoveFailedWhenSwitchedOn();

}

// The services aren't told about a song which started while scrobbling was switched off, so tell them when it's switched on while the song is playing.
// A song which started before scrobbling was switched off is still known by the services.
void AudioScrobbler::UpdateNowPlayingWhenSwitchedOn() {

  if (!settings_->enabled() || !song_playing_while_off_.is_valid()) return;

  const Song song = song_playing_while_off_;
  song_playing_while_off_ = Song();
  UpdateNowPlaying(song);

  Q_EMIT SwitchedOnWhilePlaying(song);

}

// Love stays disabled when it fails while the song can't be scrobbled, so report it again when the song can be scrobbled, otherwise love can't be tried again for the song.
void AudioScrobbler::ReportLoveFailedWhenSwitchedOn() {

  if (!love_failed_while_off_ || !CanScrobble(song_playing_)) return;

  ReportLoveFailed();

}

void AudioScrobbler::ReportLoveFailed() {

  love_failed_while_off_ = !CanScrobble(song_playing_);

  Q_EMIT LoveFailed(song_playing_);

}

void AudioScrobbler::ToggleOffline() {

  settings_->ToggleOffline();

  if (settings_->enabled() && !settings_->offline()) {
    Start();
  }
  else {
    Stop();
  }

}

// The services only know the song now playing when it can be scrobbled, so love can only be sent for these songs.
bool AudioScrobbler::CanScrobble(const Song &song) const {
  return settings_->enabled() && settings_->sources().contains(song.source()) && song.is_metadata_good();
}

void AudioScrobbler::UpdateNowPlaying(const Song &song) {

  // The services still need to know that the previous song is no longer playing, also while scrobbling is switched off, otherwise love is sent for that song.
  if (!CanScrobble(song)) {
    ClearPlaying();
    if (!settings_->enabled()) song_playing_while_off_ = song;
    return;
  }

  song_playing_ = song;
  loved_services_.clear();
  love_failed_while_off_ = false;

  qLog(Debug) << "Sending now playing for song" << song.artist() << song.album() << song.title();

  const QList<ScrobblerServicePtr> services = GetAll();
  for (ScrobblerServicePtr service : services) {
    if (!service->enabled()) continue;
    service->UpdateNowPlaying(song);
  }

}

void AudioScrobbler::UpdateNowPlayingMetadata(const Song &song) {

  if (IsSameTrack(song, song_playing_)) {
    song_playing_ = song;
  }
  if (IsSameTrack(song, song_playing_while_off_)) {
    song_playing_while_off_ = song;
  }

  const QList<ScrobblerServicePtr> services = GetAll();
  for (ScrobblerServicePtr service : services) {
    if (!service->enabled()) continue;
    service->UpdateNowPlayingMetadata(song);
  }

}

void AudioScrobbler::ClearPlaying() {

  song_playing_ = Song();
  loved_services_.clear();
  love_failed_while_off_ = false;
  song_playing_while_off_ = Song();

  const QList<ScrobblerServicePtr> services = GetAll();
  for (ScrobblerServicePtr service : services) {
    if (!service->enabled()) continue;
    service->ClearPlaying();
  }

}

void AudioScrobbler::Scrobble(const Song &song, const qint64 scrobble_point) {

  if (!settings_->sources().contains(song.source())) return;

  qLog(Debug) << "Scrobbling song" << song.artist() << song.album() << song.title() << "at" << scrobble_point;

  const QList<ScrobblerServicePtr> services = GetAll();
  for (ScrobblerServicePtr service : services) {
    if (!service->enabled()) continue;
    service->Scrobble(song);
  }

}

// The titles of a radio stream have the same URL, so the title and artist are compared too.
bool AudioScrobbler::IsSameTrack(const Song &song1, const Song &song2) {
  return song1.is_valid() && song2.is_valid() && song1 == song2 && song1.title() == song2.title() && song1.artist() == song2.artist();
}

// When love failed for some of the services, it's only sent again to these, not to the services which already took it.
void AudioScrobbler::Love() {

  love_failed_while_off_ = false;

  bool sent = false;
  QStringList services_not_authenticated;
  const QList<ScrobblerServicePtr> services = GetAll();
  for (ScrobblerServicePtr service : services) {
    if (!service->enabled() || !service->love_supported() || loved_services_.contains(service->name())) continue;
    if (!service->authenticated()) {
      services_not_authenticated << service->name();
      continue;
    }
    // Added before it's sent, since it can fail right away.
    loved_services_.insert(service->name());
    service->Love();
    sent = true;
  }

  // No service took the love, for example because none is authenticated, so it can be tried again.
  if (!sent) {
    if (settings_->show_error_dialog()) {
      for (const QString &service_name : std::as_const(services_not_authenticated)) {
        Q_EMIT ErrorMessage(tr("Scrobbler %1 is not authenticated!").arg(service_name));
      }
    }
    ReportLoveFailed();
  }

}

// A late failure for a song which is no longer playing changes nothing.
void AudioScrobbler::ServiceLoveFailed(const QString &service_name, const Song &song) {

  if (song.is_valid() && !IsSameTrack(song, song_playing_)) return;

  loved_services_.remove(service_name);

  ReportLoveFailed();

}

void AudioScrobbler::Start() {

  const QList<ScrobblerServicePtr> services = GetAll();
  for (ScrobblerServicePtr service : services) {
    if (!service->enabled() || !service->authenticated() || service->submitted()) continue;
    service->Start();
  }

}

void AudioScrobbler::Stop() {

  // Stop every service, not only the enabled ones, since this is called after scrobbling has been switched off or offline mode has been switched on.
  const QList<ScrobblerServicePtr> services = GetAll();
  for (ScrobblerServicePtr service : services) {
    service->Stop();
  }

}

void AudioScrobbler::WriteCache() {

  const QList<ScrobblerServicePtr> services = GetAll();
  for (ScrobblerServicePtr service : services) {
    if (!service->enabled()) continue;
    service->WriteCache();
  }

}

void AudioScrobbler::ErrorReceived(const QString &error) {
  Q_EMIT ErrorMessage(error);
}
