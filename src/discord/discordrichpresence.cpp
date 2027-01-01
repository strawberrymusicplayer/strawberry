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

#include <algorithm>
#include <cstdlib>

#include <QByteArray>
#include <QString>
#include <QDateTime>
#include <QTimer>

#include "constants/timeconstants.h"
#include "constants/notificationssettings.h"
#include "core/song.h"
#include "core/player.h"
#include "settings/settings.h"
#include "engine/enginebase.h"
#include "playlist/playlistmanager.h"
#include "discordrichpresence.h"
#include "discordrpc.h"
#include "discordpresence.h"

using namespace Qt::StringLiterals;

namespace {
constexpr char kDiscordApplicationId[] = "1352351827206733974";
constexpr char kStrawberryIconResourceName[] = "embedded_cover";
constexpr char kStrawberryIconDescription[] = "Strawberry Music Player";
constexpr int kResyncPositionDelayMs = 1000;
constexpr int kCheckPositionIntervalMs = 10000;
constexpr qint64 kMaxPositionDifferenceSecs = 3;
}  // namespace

DiscordRichPresence::DiscordRichPresence(const SharedPtr<Player> player, const SharedPtr<PlaylistManager> playlist_manager, QObject *parent)
    : QObject(parent),
      player_(player),
      playlist_manager_(playlist_manager),
      timer_resync_position_(new QTimer(this)),
      timer_check_position_(new QTimer(this)),
      seeked_to_beginning_(false),
      stopped_(true),
      discord_rpc_(nullptr),
      status_display_type_(0) {

  QObject::connect(&*player_->engine(), &EngineBase::StateChanged, this, &DiscordRichPresence::EngineStateChanged);
  QObject::connect(&*playlist_manager_, &PlaylistManager::CurrentSongChanged, this, &DiscordRichPresence::CurrentSongChanged);
  QObject::connect(&*playlist_manager_, &PlaylistManager::CurrentSongMetadataChanged, this, &DiscordRichPresence::CurrentSongMetadataChanged);
  QObject::connect(&*player_, &Player::Seeked, this, &DiscordRichPresence::Seeked);

  timer_resync_position_->setSingleShot(true);
  timer_resync_position_->setInterval(kResyncPositionDelayMs);
  QObject::connect(timer_resync_position_, &QTimer::timeout, this, &DiscordRichPresence::ResyncPosition);

  timer_check_position_->setInterval(kCheckPositionIntervalMs);
  QObject::connect(timer_check_position_, &QTimer::timeout, this, &DiscordRichPresence::CheckPosition);

  ReloadSettings();

}

DiscordRichPresence::~DiscordRichPresence() {

  if (discord_rpc_) {
    discord_rpc_->Shutdown();
    delete discord_rpc_;
    discord_rpc_ = nullptr;
  }

}

void DiscordRichPresence::ReloadSettings() {

  Settings s;
  s.beginGroup(DiscordRPCSettings::kSettingsGroup);
  const bool enabled = s.value(DiscordRPCSettings::kEnabled, DiscordRPCSettings::kDefaultEnabled).toBool();
  const int status_display_type = s.value(DiscordRPCSettings::kStatusDisplayType, static_cast<int>(DiscordRPCSettings::kDefaultStatusDisplayType)).toInt();
  s.endGroup();

  const bool status_display_type_changed = status_display_type != status_display_type_;
  status_display_type_ = status_display_type;

  if (enabled && !discord_rpc_) {
    discord_rpc_ = new DiscordRPC(QString::fromLatin1(kDiscordApplicationId), this);
    QObject::connect(discord_rpc_, &DiscordRPC::Ready, this, &DiscordRichPresence::DiscordReady);
    discord_rpc_->Initialize();
  }
  else if (!enabled && discord_rpc_) {
    timer_check_position_->stop();
    discord_rpc_->ClearPresence();
    discord_rpc_->Shutdown();
    delete discord_rpc_;
    discord_rpc_ = nullptr;
  }
  else if (discord_rpc_ && status_display_type_changed && player_->engine()->state() == EngineBase::State::Playing) {
    // The presence is sent again with the status display type, otherwise it's shown until the next song, pause or seek, the time elapsed is kept.
    // When it's not playing, there is no presence, and a new connection sends the presence when it's ready.
    SendPresenceUpdate();
  }

}

void DiscordRichPresence::DiscordReady() {

  // Presence updates are dropped while not connected, so send the presence when connected, this is also after Discord is started or restarted, or when enabled in the settings.
  EngineStateChanged(player_->engine()->state());

}

// Returns the length of the song from the engine, or 0 when it's not known, like for a radio stream.
// An audio file on a web server has the same source as a radio stream, but it has a length, so its position is the position in the song.
// The engine still has the previous song when the song is changed, until the new song is loaded, and for a section of a file it can have the length of the whole file.
qint64 DiscordRichPresence::EngineLengthSecs() const {

  if (player_->engine()->media_url() != activity_.url || activity_.beginning_nanosec > 0) return 0;

  return std::max<qint64>(0, player_->engine()->length_nanosec() / kNsecPerSec);

}

// The engine's position of a radio stream is the position in the whole stream, not in the song, so the time the song started is kept, unless the stream was stopped.
// So the state is also handled while disabled, the presence is sent with that time when it's enabled, or Discord is started later.
void DiscordRichPresence::EngineStateChanged(const EngineBase::State state) {

  if (state == EngineBase::State::Playing) {
    if (!activity_.is_radio || stopped_ || EngineLengthSecs() > 0) {
      SetTimestamp(player_->engine()->position_nanosec() / kNsecPerSec);
    }
    // The engine can know the length a while later.
    if (activity_.length_secs <= 0 && EngineLengthSecs() <= 0) {
      timer_resync_position_->start();
    }
    stopped_ = false;
  }
  else if (state != EngineBase::State::Paused) {
    stopped_ = true;
  }

  if (!discord_rpc_) return;

  if (state == EngineBase::State::Playing) {
    timer_check_position_->start();
    SendPresenceUpdate();
  }
  else {
    timer_check_position_->stop();
    discord_rpc_->ClearPresence();
  }

}

void DiscordRichPresence::CurrentSongChanged(const Song &song) {

  // The song is also kept while disabled or not connected, so the presence can be sent when connected.
  // The same song is also changed when its metadata changed, like when its tags were edited, then the time elapsed is kept.
  // A radio stream is a new song when its title changed, the engine's position is the position in the whole stream, not in the song.
  const bool is_radio = song.is_radio() && EngineLengthSecs() <= 0;
  const bool same_song = song.url() == activity_.url && song.beginning_nanosec() == activity_.beginning_nanosec && (!is_radio || song.PrettyTitle() == activity_.title);
  if (!same_song) {
    timer_resync_position_->stop();
    SetTimestamp(0LL);
    // The length is taken from the engine when the song is loaded, the engine doesn't change its state when the next song is played without a gap.
    if (song.length_nanosec() <= 0) {
      timer_resync_position_->start();
    }
  }
  else if (!is_radio && !seeked_to_beginning_) {
    // It's also the same song when it was restarted or repeated, the engine doesn't play it from the beginning yet, so the position is taken from the engine when it does.
    // Not when it was seeked to the beginning, the position is the position seeked to, the engine can seek a while later.
    timer_resync_position_->start();
  }
  seeked_to_beginning_ = false;
  activity_.url = song.url();
  activity_.is_radio = song.is_radio();
  activity_.beginning_nanosec = song.beginning_nanosec();
  activity_.length_secs = song.length_nanosec() / kNsecPerSec;
  activity_.title = song.PrettyTitle();
  activity_.artist = song.artist();
  activity_.album = song.album();

  // The presence is only shown while playing, the song can also change while paused or stopped, like the title of a stream.
  if (!discord_rpc_ || player_->engine()->state() != EngineBase::State::Playing) return;

  SendPresenceUpdate();

}

// The title, artist and album are the same, but the length can be known later than the song, like when the stream URL of a song from a streaming service was loaded.
void DiscordRichPresence::CurrentSongMetadataChanged(const Song &song) {

  const qint64 length_secs = song.length_nanosec() / kNsecPerSec;
  if (song.url() != activity_.url || song.beginning_nanosec() != activity_.beginning_nanosec || length_secs == activity_.length_secs) return;

  activity_.length_secs = length_secs;

  if (!discord_rpc_ || player_->engine()->state() != EngineBase::State::Playing) return;

  SendPresenceUpdate();

}

void DiscordRichPresence::SendPresenceUpdate() {

  if (!discord_rpc_) return;

  DiscordPresence presence;

  // Listening to
  presence.type = 2;
  presence.status_display_type = status_display_type_;

  presence.large_image_key = QString::fromLatin1(kStrawberryIconResourceName);
  presence.small_image_key = QString::fromLatin1(kStrawberryIconResourceName);
  presence.small_image_text = QString::fromLatin1(kStrawberryIconDescription);
  presence.instance = false;

  if (!activity_.artist.isEmpty()) {
    presence.state = activity_.artist;
  }

  if (!activity_.album.isEmpty()) {
    presence.large_image_text = tr("on %1").arg(activity_.album);
  }

  presence.details = activity_.title;

  const qint64 start_timestamp = activity_.start_timestamp - activity_.seek_secs;
  presence.start_timestamp = start_timestamp;
  // Streams have no length, the end time would be the start time, then Discord shows the stream as ended, without an end time the time elapsed is shown instead.
  const qint64 length_secs = activity_.length_secs > 0 ? activity_.length_secs : EngineLengthSecs();
  if (length_secs > 0) {
    presence.end_timestamp = start_timestamp + length_secs;
  }

  discord_rpc_->UpdatePresence(presence);

}

void DiscordRichPresence::SetTimestamp(const qint64 seconds) {

  activity_.start_timestamp = QDateTime::currentSecsSinceEpoch();
  activity_.seek_secs = seconds;

  // The engine can seek or load the song a while later, so the position is not checked right after it was set.
  if (timer_check_position_->isActive()) {
    timer_check_position_->start();
  }

}

void DiscordRichPresence::Seeked(const qint64 seek_microseconds) {

  // The engine can seek a while later, so the position is not taken from the engine, it can still have the position before seeking.
  timer_resync_position_->stop();

  // The song is changed right after seeking to the beginning, when the song is not changed, like when it's not in the playlist any more, a song changed later is not taken as changed by seeking.
  seeked_to_beginning_ = seek_microseconds == 0;
  if (seeked_to_beginning_) {
    QMetaObject::invokeMethod(this, [this]() { seeked_to_beginning_ = false; }, Qt::QueuedConnection);
  }

  // The time is also set while disabled, it's kept for a radio stream when it's enabled.
  SetTimestamp(seek_microseconds / 1000000LL);

  if (!discord_rpc_) return;

  // When seeking while paused, the presence is sent with the position when playback is resumed, sending it now would show the song as playing.
  if (player_->engine()->state() != EngineBase::State::Playing) return;

  SendPresenceUpdate();

}

void DiscordRichPresence::ResyncPosition() {

  // The position is also taken from the engine when playback continues, see EngineStateChanged().
  if (!discord_rpc_ || player_->engine()->state() != EngineBase::State::Playing) return;

  // It's a radio stream, or the song is not loaded yet.
  if (activity_.length_secs <= 0 && EngineLengthSecs() <= 0) return;

  SetTimestamp(player_->engine()->position_nanosec() / kNsecPerSec);
  SendPresenceUpdate();

}

// Discord counts the time from the start time, so it's wrong when playback stopped without a new state, like when the computer was suspended, or while buffering.
// The position of a radio stream is the position in the whole stream, and while a song is loading the engine still has the previous song.
void DiscordRichPresence::CheckPosition() {

  if (!discord_rpc_ || player_->engine()->state() != EngineBase::State::Playing) return;
  if (player_->is_current_track_loading() || player_->engine()->media_url() != activity_.url) return;
  if (activity_.is_radio && EngineLengthSecs() <= 0) return;

  const qint64 position_secs = player_->engine()->position_nanosec() / kNsecPerSec;
  const qint64 elapsed_secs = QDateTime::currentSecsSinceEpoch() - activity_.start_timestamp + activity_.seek_secs;
  if (std::abs(elapsed_secs - position_secs) < kMaxPositionDifferenceSecs) return;

  SetTimestamp(position_secs);
  SendPresenceUpdate();

}
