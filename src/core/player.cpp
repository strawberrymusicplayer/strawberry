/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include "player.h"

#include <algorithm>
#include <memory>
#include <chrono>

#include <QtGlobal>
#include <QObject>
#include <QMap>
#include <QVariant>
#include <QString>
#include <QUrl>
#include <QDateTime>
#include <QTimer>

#include "constants/behavioursettings.h"
#include "constants/playlistsettings.h"
#include "constants/timeconstants.h"

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/song.h"
#include "core/urlhandlers.h"
#include "core/urlhandler.h"
#include "engine/enginemetadata.h"
#include "settings/settings.h"
#if defined(HAVE_DBUS) && !defined(Q_OS_MACOS)
#  include "core/sleepinhibitor.h"
#endif
#include "utilities/urlutils.h"

#include "engine/enginebase.h"
#include "engine/gstengine.h"

#include "collection/collectionbackend.h"
#include "playlist/playlist.h"
#include "playlist/playlistfilter.h"
#include "playlist/playlistitem.h"
#include "playlist/playlistmanager.h"
#include "playlist/playlistsequence.h"
#include "queue/queue.h"
#include "equalizer/equalizer.h"
#include "analyzer/analyzercontainer.h"

using namespace std::chrono_literals;
using std::make_shared;

namespace {
constexpr char kSettingsGroup[] = "Player";
constexpr char kVolume[] = "volume";
constexpr char kPlaybackState[] = "playback_state";
constexpr char kPlaybackPlaylist[] = "playback_playlist";
constexpr char kPlaybackPosition[] = "playback_position";
// Playing a track this long resets the count of errors that stops playback when repeating tracks that fail.
constexpr int kErrorResetPlayingSec = 5;
}  // namespace

Player::Player(const SharedPtr<TaskManager> task_manager, const SharedPtr<UrlHandlers> url_handlers, const SharedPtr<PlaylistManager> playlist_manager, QObject *parent)
    : PlayerInterface(parent),
      task_manager_(task_manager),
      url_handlers_(url_handlers),
      playlist_manager_(playlist_manager),
      engine_(make_shared<GstEngine>(task_manager_)),
      analyzer_(nullptr),
      equalizer_(nullptr),
      timer_save_volume_(new QTimer(this)),
#if defined(HAVE_DBUS) && !defined(Q_OS_MACOS)
      sleep_inhibitor_(new SleepInhibitor(this)),
#endif
      playlists_loaded_(false),
      skip_resume_playback_(false),
      play_requested_(false),
      pause_(false),
      stream_change_type_(EngineBase::TrackChangeType::First),
      autoscroll_(Playlist::AutoScroll::Maybe),
      last_state_(EngineBase::State::Empty),
      nb_errors_received_(0),
      volume_(100),
      last_pressed_previous_(QDateTime::currentDateTime()),
      continue_on_error_(false),
      greyout_(true),
      menu_previousmode_(BehaviourSettings::PreviousBehaviour::DontRestart),
      seek_step_sec_(10),
      volume_increment_(5),
      play_offset_nanosec_(0),
      play_end_sec_(0),
      playing_start_position_(-1),
      next_item_change_(EngineBase::TrackChangeType::First),
      next_item_autoscroll_(Playlist::AutoScroll::Maybe),
      next_item_pause_(false) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));

  timer_save_volume_->setSingleShot(true);
  timer_save_volume_->setInterval(5s);
  QObject::connect(timer_save_volume_, &QTimer::timeout, this, &Player::SaveVolume);

  QObject::connect(&*url_handlers, &UrlHandlers::Registered, this, &Player::UrlHandlerRegistered);
  QObject::connect(&*url_handlers, &UrlHandlers::UnRegistered, this, &Player::UrlHandlerUnregistered);
  QObject::connect(&*playlist_manager, &PlaylistManager::CurrentItemReplaced, this, &Player::CurrentItemReplaced);

}

void Player::CurrentItemReplaced(PlaylistItemPtr old_item, PlaylistItemPtr new_item) {

  if (current_item_ && current_item_ == old_item) {
    current_item_ = new_item;
  }

}

void Player::Init() {

  if (!engine_->Init()) {
    qFatal("Error initializing audio engine");
  }

  analyzer_->SetEngine(engine_);

  QObject::connect(&*engine_, &EngineBase::Error, this, &Player::Error);
  QObject::connect(&*engine_, &EngineBase::FatalError, this, &Player::FatalError);
  QObject::connect(&*engine_, &EngineBase::ValidSongRequested, this, &Player::ValidSongRequested);
  QObject::connect(&*engine_, &EngineBase::InvalidSongRequested, this, &Player::InvalidSongRequested);
  QObject::connect(&*engine_, &EngineBase::StateChanged, this, &Player::EngineStateChanged);
  QObject::connect(&*engine_, &EngineBase::TrackAboutToEnd, this, &Player::TrackAboutToEnd);
  QObject::connect(&*engine_, &EngineBase::AutoCrossfadeDue, this, &Player::AutoCrossfadeDue);
  QObject::connect(&*engine_, &EngineBase::TrackEnded, this, &Player::TrackEnded);
  QObject::connect(&*engine_, &EngineBase::MetaData, this, &Player::EngineMetadataReceived);
  QObject::connect(&*engine_, &EngineBase::VolumeChanged, this, &Player::SetVolumeFromEngine);
  QObject::connect(&*engine_, &EngineBase::MuteChanged, this, &Player::SetMuteFromEngine);

  // Equalizer
  QObject::connect(&*equalizer_, &Equalizer::StereoBalancerEnabledChanged, &*engine_, &EngineBase::SetStereoBalancerEnabled);
  QObject::connect(&*equalizer_, &Equalizer::StereoBalanceChanged, &*engine_, &EngineBase::SetStereoBalance);
  QObject::connect(&*equalizer_, &Equalizer::EqualizerEnabledChanged, &*engine_, &EngineBase::SetEqualizerEnabled);
  QObject::connect(&*equalizer_, &Equalizer::EqualizerParametersChanged, &*engine_, &EngineBase::SetEqualizerParameters);

  engine_->SetStereoBalancerEnabled(equalizer_->is_stereo_balancer_enabled());
  engine_->SetStereoBalance(equalizer_->stereo_balance());
  engine_->SetEqualizerEnabled(equalizer_->is_equalizer_enabled());
  engine_->SetEqualizerParameters(equalizer_->preamp_value(), equalizer_->gain_values());

  ReloadSettings();

  LoadVolume();

}

void Player::ReloadSettings() {

  Settings s;

  s.beginGroup(PlaylistSettings::kSettingsGroup);
  continue_on_error_ = s.value(PlaylistSettings::kContinueOnError, PlaylistSettings::kDefaultContinueOnError).toBool();
  greyout_ = s.value(PlaylistSettings::kGreyoutSongsPlay, PlaylistSettings::kDefaultGreyoutSongsPlay).toBool();
  playlist_manager_->update_grouped_before_queue(s.value(PlaylistSettings::kGroupingBeforeQueue, GROUPED_BEFORE_QUEUE_DEFAULT).toInt());
  s.endGroup();

  s.beginGroup(BehaviourSettings::kSettingsGroup);
  menu_previousmode_ = static_cast<BehaviourSettings::PreviousBehaviour>(s.value(BehaviourSettings::kMenuPreviousMode, static_cast<int>(BehaviourSettings::kDefaultMenuPreviousMode)).toInt());
  seek_step_sec_ = s.value(BehaviourSettings::kSeekStepSec, BehaviourSettings::kDefaultSeekStepSec).toInt();
  volume_increment_ = s.value(BehaviourSettings::kVolumeIncrement, BehaviourSettings::kDefaultVolumeIncrement).toUInt();
#if defined(HAVE_DBUS) && !defined(Q_OS_MACOS)
  sleep_inhibitor_->SetEnabled(s.value(BehaviourSettings::kInhibitSleep, BehaviourSettings::kDefaultInhibitSleep).toBool());
#endif
  s.endGroup();

  engine_->ReloadSettings();

}

void Player::UrlHandlerRegistered(UrlHandler *url_handler) const {

  QObject::connect(url_handler, &UrlHandler::AsyncLoadComplete, this, &Player::HandleLoadResult);

}

void Player::UrlHandlerUnregistered(UrlHandler *url_handler) {

  // The URLs which are loading are not completed by the URL handler anymore, like when the streaming service was disabled, so they can be loaded again when a URL handler for them is registered again.
  const QString scheme = url_handler->scheme();
  loading_async_.removeIf([&scheme](const QUrl &url) { return url.scheme() == scheme; });
  if (current_track_loading_url_.scheme() == scheme) {
    current_track_loading_url_.clear();
  }

}

void Player::LoadVolume() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  const uint volume = s.value(kVolume, 100).toUInt();
  s.endGroup();

  SetVolume(volume);
  timer_save_volume_->stop();

}

void Player::SaveVolume() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kVolume, volume_);
  s.endGroup();

}

void Player::SavePlaybackStatus() {

  // Playback is resumed with the last played song of the playlist, which is another song when the playlist of the playing song was closed, or the playing song was removed from it.
  const Playlist *active_playlist = playlist_manager_->active();
  const int last_played_row = active_playlist->last_played_row();
  const bool playing_last_played = current_item_ && last_played_row != -1 && active_playlist->item_at(last_played_row)->uuid() == current_item_->uuid();

  // While the URL of the current track is loading, the engine still has the state of the previous track, or nothing when playback is resumed at startup.
  const EngineBase::State playback_state = is_current_track_loading() ? PlaybackState() : GetState();

  Settings s;

  s.beginGroup(kSettingsGroup);
  if (playing_last_played && (playback_state == EngineBase::State::Playing || playback_state == EngineBase::State::Paused)) {
    s.setValue(kPlaybackState, static_cast<int>(playback_state));
    s.setValue(kPlaybackPlaylist, active_playlist->id());
    s.setValue(kPlaybackPosition, PositionNanosec() / kNsecPerSec);
  }
  else {
    s.setValue(kPlaybackState, static_cast<int>(EngineBase::State::Empty));
    s.setValue(kPlaybackPlaylist, -1);
    s.setValue(kPlaybackPosition, 0);
  }
  s.endGroup();

}

void Player::PlaylistsLoaded() {

  playlists_loaded_ = true;

  Settings s;

  s.beginGroup(BehaviourSettings::kSettingsGroup);
  const bool resume_playback = s.value(BehaviourSettings::kResumePlayback, BehaviourSettings::kDefaultResumePlayback).toBool();
  s.endGroup();

  s.beginGroup(kSettingsGroup);
  const EngineBase::State playback_state = static_cast<EngineBase::State>(s.value(kPlaybackState, static_cast<int>(EngineBase::State::Empty)).toInt());
  s.endGroup();

  // A play request plays the current playlist when the saved playback can't be resumed because its playlist was closed.
  const bool resumed = resume_playback && (playback_state == EngineBase::State::Playing || playback_state == EngineBase::State::Paused) && ResumePlayback();
  if (!resumed && play_requested_) {
    Play();
  }

  play_requested_ = false;

}

// Returns false when the playlist of the saved playback isn't open anymore.
bool Player::ResumePlayback() {

  qLog(Debug) << "Resuming playback";

  Settings s;
  s.beginGroup(kSettingsGroup);
  const EngineBase::State playback_state = static_cast<EngineBase::State>(s.value(kPlaybackState, static_cast<int>(EngineBase::State::Empty)).toInt());
  const int playback_playlist = s.value(kPlaybackPlaylist, -1).toInt();
  const quint64 playback_position = s.value(kPlaybackPosition, 0).toULongLong();
  s.endGroup();

  // A track or files requested at startup, like with --play-playlist, are handled before this and take priority over the saved playback.
  // The playlist may have been closed since, or not be the one that was shown when exiting.
  const bool playlist_open = playlist_manager_->IsPlaylistOpen(playback_playlist);
  if (!current_item_ && !skip_resume_playback_ && playlist_open) {
    // Playing uses the current playlist, so make it current and active to resume playback on the correct playlist.
    playlist_manager_->SetCurrentPlaylist(playback_playlist);
    playlist_manager_->SetActiveToCurrent();
    // A play request at startup resumes the saved track, but shouldn't leave it paused.
    if (playback_state == EngineBase::State::Playing || play_requested_) {
      Play(playback_position * kNsecPerSec);
    }
    else if (playback_state == EngineBase::State::Paused) {
      PlayWithPause(playback_position * kNsecPerSec);
    }
  }

  // Reset saved playback status so we don't resume again from the same position.
  s.beginGroup(kSettingsGroup);
  s.setValue(kPlaybackState, static_cast<int>(EngineBase::State::Empty));
  s.setValue(kPlaybackPlaylist, -1);
  s.setValue(kPlaybackPosition, 0);
  s.endGroup();

  return playlist_open;

}

// The current track is not in the active playlist anymore when it was removed, or its playlist was closed, while it was loading, it's still played then.
void Player::HandleLoadResult(const UrlHandler::LoadResult &result) {

  if (loading_async_.contains(result.media_url_)) {
    loading_async_.removeAll(result.media_url_);
  }

  // The next track can have the same URL as the current track, so it's only for the current track when that is waiting for the URL.
  const bool current_track_loading = result.media_url_ == current_track_loading_url_;
  if (current_track_loading) {
    current_track_loading_url_.clear();
  }

  // Might've been an async load, so check we're still on the same item
  const PlaylistItemPtr current_item = current_item_;
  if (!current_item) {
    return;
  }
  int next_row = playlist_manager_->active()->next_row();
  const bool has_next_row = next_row != -1;
  PlaylistItemPtr next_item;
  if (has_next_row) {
    next_item = playlist_manager_->active()->item_at(next_row);
  }

  bool is_current = false;
  bool is_next = false;

  if (current_track_loading && result.media_url_ == current_item->OriginalUrl()) {
    is_current = true;
  }
  else if (has_next_row && next_item->OriginalUrl() == result.media_url_) {
    is_next = true;
  }
  else {
    return;
  }

  switch (result.type_) {
    case UrlHandler::LoadResult::Type::Error:
      // Continue with the next track from the event loop, a synchronous error for every track would otherwise recurse through PlayAt() and HandleLoadResult().
      // Only once for the failed track, it can be started again before the next track is.
      if (is_current && result.media_url_ != invalid_song_pending_url_) {
        // Count the error like an engine error, so repeat modes stop after too many errors.
        ++nb_errors_received_;
        invalid_song_pending_url_ = result.media_url_;
        const QUrl media_url = result.media_url_;
        QTimer::singleShot(0, this, [this, media_url]() {
          if (invalid_song_pending_url_ == media_url) invalid_song_pending_url_.clear();
          // Don't skip a track the user started playing in the meantime.
          if (current_item_ && current_item_->OriginalUrl() == media_url) InvalidSongRequested(media_url);
        });
      }
      Q_EMIT Error(result.error_);
      break;

    case UrlHandler::LoadResult::Type::NoMoreTracks:
      qLog(Debug) << "URL handler for" << result.media_url_ << "said no more tracks" << is_current;
      if (is_current) NextItem(stream_change_type_, autoscroll_, pause_);
      break;

    case UrlHandler::LoadResult::Type::TrackAvailable:{

      qLog(Debug) << "URL handler for" << result.media_url_ << "returned" << Utilities::UrlForLog(result.stream_url_);

      Song song;
      if (is_current) song = current_item->EffectiveMetadata();
      else if (is_next) {
        song = next_item->EffectiveMetadata();
        preloaded_item_ = next_item;
      }

      bool update = false;

      // Set the stream url in the temporary metadata.
      if (
        (result.stream_url_.isValid())
        &&
        (result.stream_url_ != song.effective_url())
         )
      {
        song.set_stream_url(result.stream_url_);
        update = true;
      }

      // If there was no filetype in the song's metadata, use the one provided by URL handler, if there is one.
      if (
        (song.filetype() == Song::FileType::Unknown && result.filetype_ != Song::FileType::Unknown)
        ||
        (song.filetype() == Song::FileType::Stream && result.filetype_ != Song::FileType::Stream)
         )
      {
        song.set_filetype(result.filetype_);
        update = true;
      }

      // If there was no samplerate info in song's metadata, use the one provided by URL handler, if there is one.
      if (song.samplerate() <= 0 && result.samplerate_ > 0) {
        song.set_samplerate(result.samplerate_);
        update = true;
      }

      // If there was no bit depth info in song's metadata, use the one provided by URL handler, if there is one.
      if (song.bitdepth() <= 0 && result.bit_depth_ > 0) {
        song.set_bitdepth(result.bit_depth_);
        update = true;
      }

      // If there was no length info in song's metadata, use the one provided by URL handler, if there is one.
      if (song.length_nanosec() <= 0 && result.length_nanosec_ != -1) {
        song.set_length_nanosec(result.length_nanosec_);
        update = true;
      }

      if (update) {
        if (is_current) {
          playlist_manager_->UpdateCurrentItemMetadata(current_item, song);
        }
        else if (is_next) {
          playlist_manager_->active()->UpdateItemMetadata(next_row, next_item, song, true);
        }
      }

      if (is_current) {
        qLog(Debug) << "Playing song" << current_item->EffectiveMetadata().title() << Utilities::UrlForLog(result.stream_url_) << "position" << play_offset_nanosec_;
        engine_->Play(result.media_url_, result.stream_url_, pause_, stream_change_type_, song.has_cue(), static_cast<quint64>(song.beginning_nanosec()), song.end_nanosec(), play_offset_nanosec_, song.ebur128_integrated_loudness_lufs());
        play_offset_nanosec_ = 0;
      }
      else if (is_next && !current_item->EffectiveMetadata().is_module_music() && !AutoCrossfadesTo(next_item)) {
        qLog(Debug) << "Preloading next song" << next_item->EffectiveMetadata().title() << Utilities::UrlForLog(result.stream_url_);
        engine_->StartPreloading(next_item->OriginalUrl(), result.stream_url_, song.has_cue(), song.beginning_nanosec(), song.end_nanosec(), song.ebur128_integrated_loudness_lufs());
      }

      break;
    }

    case UrlHandler::LoadResult::Type::WillLoadAsynchronously:
      qLog(Debug) << "URL handler for" << result.media_url_ << "is loading asynchronously";

      // We'll get called again later with either NoMoreTracks or TrackAvailable
      loading_async_ << result.media_url_;
      if (is_current) current_track_loading_url_ = result.media_url_;
      break;
  }

}

void Player::Next() { NextInternal(EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Always); }

// Called regularly with the position while playing.
void Player::TrackPositionChanged(const int position) {

  // The engine plays the previous track while the current track is still loading, only count the current track.
  if (!current_item_ || engine_->media_url() != current_item_->OriginalUrl()) return;

  // The track played for a while, so it's not a series of errors.
  if (playing_start_position_ < 0 || position < playing_start_position_) {
    playing_start_position_ = position;
  }
  else if (position - playing_start_position_ >= kErrorResetPlayingSec) {
    nb_errors_received_ = 0;
  }

  if (play_end_sec_ <= 0 || play_end_sec_ > position) return;

  // The track played its scan window, which can be shorter than the time that resets the error count.
  nb_errors_received_ = 0;

  // Re-check the live repeat mode rather than trusting the value latched when the scan window was computed in PlayAt(): the user may have switched away from Scan mode while this track was playing.
  if (playlist_manager_->active()->RepeatMode() != PlaylistSequence::RepeatMode::Scan) {
    play_end_sec_ = 0;
    return;
  }

  NextInternal(EngineBase::TrackChangeType::Scan, Playlist::AutoScroll::Always);

}

void Player::NextInternal(const EngineBase::TrackChangeFlags change, const Playlist::AutoScroll autoscroll, const bool pause) {

  pause_time_ = QDateTime();
  play_offset_nanosec_ = 0;

  if (HandleStopAfter(autoscroll)) return;

  NextItem(change, autoscroll, pause);

}

// Play the next item on the playlist - disregarding radio stations like last.fm that might have more tracks.
void Player::NextItem(const EngineBase::TrackChangeFlags change, const Playlist::AutoScroll autoscroll, const bool pause) {

  pause_time_ = QDateTime();
  play_offset_nanosec_ = 0;

  Playlist *active_playlist = playlist_manager_->active();

  // If we received too many errors in auto change, with repeat enabled, we stop
  // The filter can have no matches, so without errors this doesn't apply, and queued tracks are only played once, so these can't loop.
  if (change & EngineBase::TrackChangeType::Auto && nb_errors_received_ > 0 && active_playlist->queue()->is_empty()) {
    const PlaylistSequence::RepeatMode repeat_mode = active_playlist->RepeatMode();
    if (repeat_mode != PlaylistSequence::RepeatMode::Off) {
      if ((repeat_mode == PlaylistSequence::RepeatMode::Track && nb_errors_received_ >= 3) || (nb_errors_received_ >= playlist_manager_->active()->filter()->rowCount())) {
        // We received too many "Error" state changes: probably looping over a playlist which contains only unavailable elements: stop now.
        nb_errors_received_ = 0;
        Stop();
        return;
      }
    }
  }

  if (nb_errors_received_ >= 100) {
    Stop();
    return;
  }

  // Manual track changes override "Repeat track"
  const bool ignore_repeat_track = change & EngineBase::TrackChangeType::Manual;

  int i = active_playlist->next_row(ignore_repeat_track, false);
  if (i == -1 && active_playlist->is_generating_dynamic_items()) {
    // All the upcoming items were removed or played before more items were generated, so it's not the end of the playlist.
    next_item_playlist_ = active_playlist;
    next_item_change_ = change;
    next_item_autoscroll_ = autoscroll;
    next_item_pause_ = pause;
    // The items are inserted right after the signal.
    QObject::connect(active_playlist, &Playlist::DynamicItemsGenerated, this, &Player::DynamicItemsGenerated, static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::UniqueConnection));
    return;
  }
  if (i == -1) {
    playlist_manager_->active()->set_current_row(i);
    playlist_manager_->active()->reset_last_played();
    Q_EMIT PlaylistFinished();
    Stop();
    return;
  }

  PlayAt(i, pause, 0, change, autoscroll, false, true);

}

// Plays the next track if NextItem() is waiting for items of a dynamic playlist.
void Player::DynamicItemsGenerated() {

  if (!next_item_playlist_) return;

  const bool is_active = next_item_playlist_ == playlist_manager_->active();
  next_item_playlist_.clear();
  if (!is_active) return;

  // Stops if there is still no next track, or waits again if more items are generated.
  NextItem(next_item_change_, next_item_autoscroll_, next_item_pause_);

}

void Player::PlayPlaylist(const QString &playlist_name) {
  PlayPlaylistInternal(EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Always, playlist_name);
}

void Player::ActivatePlaylist(const int playlist_id) {

  pause_time_ = QDateTime();
  play_offset_nanosec_ = 0;

  // An empty playlist doesn't set the current item, but it's still the requested playlist.
  SkipResumePlayback();

  playlist_manager_->SetActivePlaylist(playlist_id);
  if (playlist_manager_->active()->rowCount() == 0) {
    Stop();
    return;
  }

  PlayActivePlaylist(EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Always);

}

void Player::PlayActivePlaylist(const EngineBase::TrackChangeFlags change, const Playlist::AutoScroll autoscroll) {

  int i = playlist_manager_->active()->current_row();
  if (i == -1) i = playlist_manager_->active()->last_played_row();
  if (i == -1) i = 0;

  PlayAt(i, false, 0, change, autoscroll, true);

}

void Player::PlayPlaylistInternal(const EngineBase::TrackChangeFlags change, const Playlist::AutoScroll autoscroll, const QString &playlist_name) {

  pause_time_ = QDateTime();
  play_offset_nanosec_ = 0;

  Playlist *playlist = nullptr;
  const QList<Playlist*> playlists = playlist_manager_->GetAllPlaylists();
  for (Playlist *p : playlists) {
    if (playlist_name == playlist_manager_->GetPlaylistName(p->id())) {
      playlist = p;
      break;
    }
  }

  if (playlist == nullptr) {
    qLog(Warning) << "Playlist '" << playlist_name << "' not found.";
    return;
  }

  // An empty playlist doesn't set the current item, but it's still the requested playlist.
  SkipResumePlayback();

  playlist_manager_->SetActivePlaylist(playlist->id());
  playlist_manager_->SetCurrentPlaylist(playlist->id());
  if (playlist->rowCount() == 0) {
    Stop();
    return;
  }

  PlayActivePlaylist(change, autoscroll);

}

// Returns true if we were supposed to stop after this track.
bool Player::HandleStopAfter(const Playlist::AutoScroll autoscroll) {

  // When stopped there is nothing to stop after, so Next plays the next track.
  // After an error only the player has no item, and after removing the playing track only the playlist has no current row.
  if (!current_item_ && playlist_manager_->active()->current_row() == -1) return false;

  if (playlist_manager_->active()->stop_after_current()) {
    // Only the song which ended is unmarked, a row marked to stop after is kept for when it's played, also when the repeat mode stopped playback, or the playing song has no row.
    const bool current_row_marked = playlist_manager_->active()->current_row() != -1 && playlist_manager_->active()->stop_after_playing_song();

    // Find what the next track would've been, and mark that one as current, so it plays next time the user presses Play.
    const int next_row = playlist_manager_->active()->next_row();
    if (next_row != -1) {
      playlist_manager_->active()->set_current_row(next_row, autoscroll, true);
    }

    if (current_row_marked) {
      playlist_manager_->active()->StopAfter(-1);
    }
    else {
      playlist_manager_->active()->SetStopAfterPlayingSong(false);
    }

    Stop(true);
    return true;
  }

  return false;

}

// The track can end while it fades out to pause, playback was already paused then, so the next track starts paused.
void Player::TrackEnded() {

  // It's the previous track which ended, the current track starts when it's loaded.
  if (!current_track_loading_url_.isEmpty()) return;

  // The track played, so it's not a series of errors.
  nb_errors_received_ = 0;

  if (current_item_ && current_item_->IsLocalCollectionItem() && current_item_->EffectiveMetadata().id() != -1) {
    playlist_manager_->collection_backend()->IncrementPlayCountAsync(current_item_->EffectiveMetadata().id());
  }

  if (HandleStopAfter(Playlist::AutoScroll::Maybe)) return;

  NextInternal(EngineBase::TrackChangeType::Auto, Playlist::AutoScroll::Maybe, last_state_ == EngineBase::State::Paused);

}

void Player::PlayPause(const quint64 offset_nanosec, const Playlist::AutoScroll autoscroll) {

  switch (PlaybackState()) {
    case EngineBase::State::Paused:
      UnPause();
      Q_EMIT Resumed();
      break;

    case EngineBase::State::Playing:{
      if (current_item_ && current_item_->options() & PlaylistItem::Option::PauseDisabled) {
        Stop();
      }
      else if (!current_track_loading_url_.isEmpty()) {
        PauseLoadingTrack();
      }
      else {
        pause_time_ = QDateTime::currentDateTime();
        play_offset_nanosec_ = static_cast<quint64>(engine_->position_nanosec());
        engine_->Pause();
      }
      break;
    }

    case EngineBase::State::Empty:
    case EngineBase::State::Error:
    case EngineBase::State::Idle:{
      pause_time_ = QDateTime();
      play_offset_nanosec_ = offset_nanosec;
      playlist_manager_->SetActivePlaylist(playlist_manager_->current_id());
      if (playlist_manager_->active()->rowCount() == 0) break;
      int i = playlist_manager_->active()->current_row();
      if (i == -1) i = playlist_manager_->active()->last_played_row();
      if (i == -1) i = 0;
      PlayAt(i, false, offset_nanosec, EngineBase::TrackChangeType::First, autoscroll, true);
      break;
    }
  }

}

// Returns the state of the current track, also while its URL is loading, when the engine still has the state of the previous track.
EngineBase::State Player::PlaybackState() const {

  if (current_track_loading_url_.isEmpty()) return engine_->state();

  // Nothing was played before the track, like when playback is resumed at startup, then it's the state the track is going to start in, so pausing or resuming applies to the track, and keeps its position.
  if (last_state_ != EngineBase::State::Playing && last_state_ != EngineBase::State::Paused) {
    return pause_ ? EngineBase::State::Paused : EngineBase::State::Playing;
  }

  // The previous track can have ended already, then the engine doesn't play anything, so it's the state which was reported last.
  return last_state_ == EngineBase::State::Playing && pause_ ? EngineBase::State::Paused : last_state_;

}

// Returns the position of the current track, also while its URL is loading, when the engine still has the position of the previous track, then it's the offset the track is going to start from.
qint64 Player::PositionNanosec() const {
  return is_current_track_loading() ? static_cast<qint64>(play_offset_nanosec_) : engine_->position_nanosec();
}

// Pauses or continues while the URL of the current track is loading, so the track starts paused or playing when it's loaded.
void Player::PauseLoadingTrack() {

  // HandleLoadResult() uses this when the URL finished loading.
  pause_ = true;

  // The engine still plays the previous track, unless it ended already.
  if (engine_->state() == EngineBase::State::Playing) {
    engine_->Pause();
  }
  else if (last_state_ == EngineBase::State::Playing) {
    EngineStateChanged(EngineBase::State::Paused);
  }

}

void Player::UnPauseLoadingTrack() {

  // It's already going to play when it's loaded, for example when resume was pressed twice.
  if (!pause_) return;

  pause_ = false;

  if (engine_->state() == EngineBase::State::Paused) {
    // The engine continues the previous track until the track is loaded, but not a track which is loaded again because its stream URL can be expired.
    if (current_item_ && engine_->media_url() != current_item_->OriginalUrl()) {
      engine_->Unpause();
    }
  }
  else if (last_state_ == EngineBase::State::Paused) {
    EngineStateChanged(EngineBase::State::Playing);
  }

}

void Player::UnPause() {

  if (!current_track_loading_url_.isEmpty()) {
    UnPauseLoadingTrack();
    return;
  }

  if (current_item_ && pause_time_.isValid()) {
    const Song &song = current_item_->EffectiveMetadata();
    if (url_handlers_->CanHandle(song.url()) && song.stream_url_can_expire()) {
      const qint64 time = QDateTime::currentSecsSinceEpoch() - pause_time_.toSecsSinceEpoch();
      if (time >= 30) {  // Stream URL might be expired.
        qLog(Debug) << "Re-requesting stream URL for" << song.url();
        play_offset_nanosec_ = static_cast<quint64>(engine_->position_nanosec());
        // The stream is loaded again to continue playing, not paused like the last PlayAt() might have been, and without crossfading into it.
        pause_ = false;
        stream_change_type_ = EngineBase::TrackChangeType::First;
        current_track_loading_url_ = song.url();
        // It's already loading for the next track, which has the same URL.
        if (loading_async_.contains(song.url())) return;
        UrlHandler *url_handler = url_handlers_->GetUrlHandler(song.url());
        HandleLoadResult(url_handler->StartLoading(song.url()));
        return;
      }
    }
  }

  pause_time_ = QDateTime();
  play_offset_nanosec_ = 0;

  engine_->Unpause();

}

// A track without a length, like radio, can't be seeked to the start, so the previous track is played instead of doing nothing.
// A paused track stays paused when it's restarted, so the time it was paused is kept, UnPause() uses it to find out if the stream URL can be expired.
void Player::RestartOrPrevious() {

  play_offset_nanosec_ = 0;

  // While the URL of another track is loading, it's the position of the track before it, and the track which is loading hasn't started yet.
  // The playing track can also be loading again because its stream URL can be expired, then it starts from the beginning when it's loaded.
  const bool other_track_loading = is_current_track_loading() && current_item_ && engine_->media_url() != current_item_->OriginalUrl();
  const bool can_restart = is_current_track_loading() || engine_->length_nanosec() > 0;
  if (other_track_loading || !can_restart || engine_->position_nanosec() < 8 * kNsecPerSec) {
    Previous();
    return;
  }

  SeekTo(0);

}

void Player::Stop(const bool stop_after) {

  // A play request waiting for the playlists to be loaded is older than this request.
  play_requested_ = false;

  current_track_loading_url_.clear();
  next_item_playlist_.clear();

  engine_->Stop(stop_after);
  playlist_manager_->active()->set_current_row(-1);
  playlist_manager_->active()->reset_played_indexes();
  SetCurrentItem(PlaylistItemPtr());
  pause_time_ = QDateTime();
  play_offset_nanosec_ = 0;

}

// The playlist only clears the stream metadata of its own current item, the previous item is not that anymore when it was removed or its playlist was closed while it was playing.
void Player::SetCurrentItem(const PlaylistItemPtr &item) {

  const PlaylistItemPtr previous_item = current_item_;
  current_item_ = item;
  if (previous_item && previous_item != current_item_) {
    playlist_manager_->ClearStreamMetadata(previous_item);
  }

}

void Player::StopAfterCurrent() {

  Playlist *playlist = playlist_manager_->active();

  // The playing song has no row when it was removed from the playlist, or its playlist was closed.
  if (playlist->current_row() == -1 && current_item_) {
    playlist->SetStopAfterPlayingSong(!playlist->stop_after_playing_song());
    return;
  }

  playlist->StopAfter(playlist->current_row());

}

// Without a current track there is nothing to restart.
bool Player::PreviousCanRestartTrack() const {
  return menu_previousmode_ == BehaviourSettings::PreviousBehaviour::Restart && playlist_manager_->active()->current_row() != -1;
}

bool Player::PreviousWouldRestartTrack() const {

  // Check if it has been over two seconds since previous button was pressed.
  return PreviousCanRestartTrack() && last_pressed_previous_.isValid() && last_pressed_previous_.secsTo(QDateTime::currentDateTime()) >= 2;

}

void Player::Previous() { PreviousItem(EngineBase::TrackChangeType::Manual); }

void Player::PreviousItem(const EngineBase::TrackChangeFlags change) {

  pause_time_ = QDateTime();
  play_offset_nanosec_ = 0;

  const bool ignore_repeat_track = change & EngineBase::TrackChangeType::Manual;

  if (menu_previousmode_ == BehaviourSettings::PreviousBehaviour::Restart) {
    const bool restart_track = PreviousWouldRestartTrack();
    last_pressed_previous_ = QDateTime::currentDateTime();
    if (restart_track) {
      PlayAt(playlist_manager_->active()->current_row(), false, 0, change | EngineBase::TrackChangeType::Restart, Playlist::AutoScroll::Always, false, true);
      return;
    }
  }

  const int i = playlist_manager_->active()->take_previous_row(ignore_repeat_track);
  if (i == -1) {
    playlist_manager_->active()->set_current_row(i);
    Stop();
    playlist_manager_->active()->CleanNextSongQueued();
    return;
  }

  // PlayAt() sets the current row, in a dynamic playlist this can move the track to another row, so the row can't be used after it's set.
  PlayAt(i, false, 0, change, Playlist::AutoScroll::Always, false);
  playlist_manager_->active()->CleanNextSongQueued();

}

void Player::EngineStateChanged(const EngineBase::State state) {

  // Reset the error count when playback stopped, not when playing starts, the engine reports playing before a stream fails to load.
  // A track that played for a while or to its end, or a track the user chose to play, also resets it, see TrackPositionChanged(), TrackEnded() and PlayAt().
  if (state == EngineBase::State::Error) {
    nb_errors_received_++;
  }
  else if (state == EngineBase::State::Empty || state == EngineBase::State::Idle) {
    nb_errors_received_ = 0;
  }

#if defined(HAVE_DBUS) && !defined(Q_OS_MACOS)
  sleep_inhibitor_->SetPlaying(state == EngineBase::State::Playing);
#endif

  // While the current track is loading, it's the state of the previous track, so the position the current track will start from is kept.
  const bool current_track_loading = !current_track_loading_url_.isEmpty();

  switch (state) {
    case EngineBase::State::Paused:
      pause_time_ = QDateTime::currentDateTime();
      if (!current_track_loading) play_offset_nanosec_ = static_cast<quint64>(engine_->position_nanosec());
      Q_EMIT Paused();
      break;
    case EngineBase::State::Playing:
      pause_time_ = QDateTime();
      if (!current_track_loading) play_offset_nanosec_ = 0;
      Q_EMIT Playing();
      break;
    case EngineBase::State::Error:
      Q_EMIT Error();
      [[fallthrough]];
    case EngineBase::State::Empty:
    case EngineBase::State::Idle:
      pause_time_ = QDateTime();
      if (!current_track_loading) play_offset_nanosec_ = 0;
      Q_EMIT Stopped();
      break;
  }

  last_state_ = state;

}

uint Player::GetVolume() const {

  return engine_->volume();

}

void Player::SetVolumeFromSlider(const int value) {

  const uint volume = static_cast<uint>(std::clamp(value, 0, 100));
  if (volume != volume_) {
    volume_ = volume;
    engine_->SetVolume(volume);
    Q_EMIT VolumeChanged(volume);
    timer_save_volume_->start();
  }

  // The user is adjusting the volume, so it shouldn't stay muted regardless of the resulting level (including zero).
  SetMuted(false);

}

void Player::SetVolumeFromEngine(const uint volume) {

  const uint new_volume = std::clamp(volume, 0U, 100U);
  if (new_volume != volume_) {
    volume_ = new_volume;
    Q_EMIT VolumeChanged(new_volume);
    timer_save_volume_->start();
  }

}

void Player::SetMuteFromEngine(const bool mute) {
  Q_EMIT MuteChanged(mute);
}

void Player::SetVolume(const uint volume) {

  const uint new_volume = std::clamp(volume, 0U, 100U);
  if (new_volume != volume_) {
    volume_ = new_volume;
    engine_->SetVolume(new_volume);
    Q_EMIT VolumeChanged(new_volume);
    timer_save_volume_->start();
  }

  // The volume is being explicitly (re)set, so it shouldn't stay muted regardless of the resulting level (including zero).
  SetMuted(false);

}

void Player::VolumeUp() {

  uint old_volume = GetVolume();
  uint new_volume = std::min(old_volume + volume_increment_, static_cast<uint>(100));
  if (new_volume == old_volume) return;
  SetVolume(new_volume);

}

void Player::VolumeDown() {

  uint old_volume = GetVolume();
  uint new_volume = static_cast<uint>(std::max(static_cast<int>(old_volume) - static_cast<int>(volume_increment_), 0));
  if (new_volume == old_volume) return;
  SetVolume(new_volume);

}

void Player::PlayAt(const int index, const bool pause, const quint64 offset_nanosec, EngineBase::TrackChangeFlags change, const Playlist::AutoScroll autoscroll, const bool reshuffle, const bool force_inform) {

  // An index which is not in the playlist, like the next track in the queue when the queue is empty, doesn't change the track, otherwise the track would be taken as skipped, and the current track would be cleared while the engine still has it.
  if (!playlist_manager_->active()->has_item_at(index)) {
    qLog(Debug) << "Not playing index" << index << "which is not in the playlist";
    return;
  }

  pause_time_ = pause ? QDateTime::currentDateTime() : QDateTime();
  play_offset_nanosec_ = offset_nanosec;
  playing_start_position_ = -1;
  current_track_loading_url_.clear();
  next_item_playlist_.clear();

  // The user chose to play a track, errors of earlier tracks don't count anymore.
  if (change & EngineBase::TrackChangeType::Manual || change & EngineBase::TrackChangeType::First) {
    nb_errors_received_ = 0;
  }

  if (current_item_ && change & EngineBase::TrackChangeType::Manual && !(change & EngineBase::TrackChangeType::Restart) && engine_->position_nanosec() != engine_->length_nanosec()) {
    Q_EMIT TrackSkipped(current_item_);
  }

  if (current_item_ && playlist_manager_->active()->has_item_at(index) && current_item_->EffectiveMetadata().IsOnSameAlbum(playlist_manager_->active()->item_at(index)->EffectiveMetadata())) {
    change |= EngineBase::TrackChangeType::SameAlbum;
  }

  // The current track can be played again, like when it's restarted with Previous or repeated.
  const bool same_item = current_item_ && playlist_manager_->active()->item_at(index) == current_item_;

  if (reshuffle) playlist_manager_->active()->ReshuffleIndices();

  playlist_manager_->active()->set_current_row(index, autoscroll, false, force_inform);
  if (playlist_manager_->active()->current_row() == -1) {
    // Maybe index didn't exist in the playlist.
    return;
  }

  Playlist *active_playlist = playlist_manager_->active();
  SetCurrentItem(active_playlist->current_item());

  // play_offset_nanosec_ was already set to offset_nanosec above, and is only raised here if it's too low for the scan requirements.
  play_end_sec_ = 0;

  if (active_playlist->RepeatMode() == PlaylistSequence::RepeatMode::Scan && active_playlist->HalfPlayingTimeS() > 0) {
    const Song &current_song = current_item_->EffectiveMetadata();
    const qint64 middle_time_ns = (current_song.length_nanosec() * active_playlist->PercentInterestSong()) / 100;
    const qint64 start_time_ns = middle_time_ns - (static_cast<qint64>(active_playlist->HalfPlayingTimeS()) * 1'000'000'000L);
    const qint64 end_time_s = (middle_time_ns + (static_cast<qint64>(active_playlist->HalfPlayingTimeS()) * 1'000'000'000L)) / 1'000'000'000L;
    if (start_time_ns > static_cast<qint64>(play_offset_nanosec_)) {
      play_offset_nanosec_ = static_cast<quint64>(start_time_ns);
    }
    if (end_time_s < (current_song.length_nanosec() / 1'000'000'000L)) {
      play_end_sec_ = end_time_s;
    }
  }

  // The track ID for MPRIS is the same when the current track is played again, so the position is only taken as changed when it's seeked, otherwise the clients keep counting from the previous position.
  // For another track, the clients start counting from 0, so they also need the position when it starts at an offset. Without a length it's a stream, which can't start at an offset.
  if (same_item || (play_offset_nanosec_ > 0 && current_item_->EffectiveMetadata().length_nanosec() > 0)) {
    Q_EMIT Seeked(static_cast<qint64>(play_offset_nanosec_ / 1000));
  }

  // A stream URL from an earlier playback of the item can have expired, or contain credentials that are not valid anymore, load it with the URL handler again.
  // An automatic track change plays the stream URL that was just preloaded for this item.
  const bool url_preloaded = change & EngineBase::TrackChangeType::Auto && current_item_ == preloaded_item_;
  preloaded_item_.reset();
  QUrl url = current_item_->EffectiveUrl();
  if (!url_preloaded && current_item_->EffectiveMetadata().stream_url_can_expire() && url_handlers_->CanHandle(current_item_->OriginalUrl())) {
    url = current_item_->OriginalUrl();
  }

  if (url_handlers_->CanHandle(url)) {
    // HandleLoadResult() uses these when the URL finished loading, also when it's already loading, so it plays as requested now, for example not paused anymore.
    pause_ = pause;
    stream_change_type_ = change;
    autoscroll_ = autoscroll;

    current_track_loading_url_ = url;

    // It's already loading.
    if (loading_async_.contains(url)) return;

    UrlHandler *url_handler = url_handlers_->GetUrlHandler(url);
    HandleLoadResult(url_handler->StartLoading(url));
  }
  else {
    qLog(Debug) << "Playing song" << current_item_->EffectiveMetadata().title() << Utilities::UrlForLog(url) << "position" << play_offset_nanosec_;
    engine_->Play(current_item_->OriginalUrl(), url, pause, change, current_item_->EffectiveMetadata().has_cue(), static_cast<quint64>(current_item_->effective_beginning_nanosec()), current_item_->effective_end_nanosec(), play_offset_nanosec_, current_item_->EffectiveMetadata().ebur128_integrated_loudness_lufs());
  }

}

void Player::CurrentMetadataChanged(const Song &metadata) {

  // Those things might have changed (especially when a previously invalid song was reloaded) so we push the latest version into Engine
  engine_->RefreshMarkers(static_cast<quint64>(metadata.beginning_nanosec()), metadata.end_nanosec());

}

// The position is passed when playing the track, since the engine still has the previous track when the new track is loaded asynchronously, so it can't be seeked yet.
void Player::PlayTrackFromPosition(const int index, const quint64 seconds) {

  Playlist *playlist = playlist_manager_->active();
  if (!playlist->has_item_at(index)) {
    qLog(Debug) << "Not playing index" << index << "which is not in the playlist";
    return;
  }

  // Like when seeking, a track without a length can't be seeked, and the position is limited to the length before converting it to nanoseconds.
  const PlaylistItemPtr item = playlist->item_at(index);
  const qint64 length_nanosec = std::max<qint64>(0, item->EffectiveMetadata().length_nanosec());
  const quint64 offset_nanosec = seconds > static_cast<quint64>(length_nanosec / kNsecPerSec) ? static_cast<quint64>(length_nanosec) : seconds * kNsecPerSec;

  PlayAt(index, false, offset_nanosec, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Maybe, true);

  // The skipped part doesn't count as played, unless another track is played because this one failed.
  if (offset_nanosec > 0 && current_item_ == item) {
    playlist->UpdateScrobblePoint(static_cast<qint64>(offset_nanosec), length_nanosec);
  }

}

void Player::SeekTo(const quint64 seconds) {

  const qint64 length_nanosec = engine_->length_nanosec();

  // If the length is 0 then either there is no song playing, or the song isn't seekable.
  if (length_nanosec <= 0) {
    return;
  }

  // Clamp before converting to nanoseconds, a large number of seconds would overflow.
  SeekToNanosec(seconds > static_cast<quint64>(length_nanosec / kNsecPerSec) ? static_cast<quint64>(length_nanosec) : seconds * kNsecPerSec);

}

void Player::SeekToNanosec(const quint64 nanosec) {

  // While the URL of the current track is loading, the engine still has the previous track, seeking it would change the scrobble point of the current track.
  if (is_current_track_loading()) return;

  const qint64 length_nanosec = engine_->length_nanosec();

  // If the length is 0 then either there is no song playing, or the song isn't seekable.
  if (length_nanosec <= 0) {
    return;
  }

  const qint64 position_nanosec = nanosec > static_cast<quint64>(length_nanosec) ? length_nanosec : static_cast<qint64>(nanosec);
  engine_->Seek(static_cast<quint64>(position_nanosec));

  qLog(Debug) << "Track seeked to" << position_nanosec << "ns - updating scrobble point";
  // The playing song is not in the active playlist when its playlist was closed.
  playlist_manager_->active()->UpdateScrobblePoint(position_nanosec, current_item_ ? current_item_->EffectiveMetadata().length_nanosec() : length_nanosec);

  Q_EMIT Seeked(position_nanosec / 1000);

  if (position_nanosec == 0) {
    playlist_manager_->active()->InformOfCurrentSongChange(false);
  }

}

void Player::SeekForward() {
  SeekTo(static_cast<quint64>(engine()->position_nanosec() / kNsecPerSec + seek_step_sec_));
}

void Player::SeekBackward() {
  // Seek to the start instead of wrapping around when seeking back further than the start.
  SeekTo(static_cast<quint64>(std::max<qint64>(0, engine()->position_nanosec() / kNsecPerSec - seek_step_sec_)));
}

void Player::EngineMetadataReceived(const EngineMetadata &engine_metadata) {

  if (engine_metadata.type == EngineMetadata::Type::Any || engine_metadata.type == EngineMetadata::Type::Current) {
    const PlaylistItemPtr current_item = current_item_;
    if (current_item && engine_metadata.media_url == current_item->OriginalUrl()) {
      Song song = current_item->EffectiveMetadata();
      song.MergeFromEngineMetadata(engine_metadata);
      playlist_manager_->UpdateCurrentItemMetadata(current_item, song);
      return;
    }
  }

  if (engine_metadata.type == EngineMetadata::Type::Any || engine_metadata.type == EngineMetadata::Type::Next) {
    const int next_row = playlist_manager_->active()->next_row();
    if (next_row != -1) {
      PlaylistItemPtr next_item = playlist_manager_->active()->item_at(next_row);
      if (engine_metadata.media_url == next_item->OriginalUrl()) {
        Song song = next_item->EffectiveMetadata();
        song.MergeFromEngineMetadata(engine_metadata);
        playlist_manager_->active()->UpdateItemMetadata(next_row, next_item, song, true);
      }
    }
  }

}

PlaylistItemPtr Player::GetItemAt(const int pos) const {

  if (pos < 0 || pos >= playlist_manager_->active()->rowCount())
    return PlaylistItemPtr();
  return playlist_manager_->active()->item_at(pos);

}

void Player::Mute() {

  SetMuted(!engine_->is_muted());

}

void Player::SetMuted(const bool mute) {

  if (mute == engine_->is_muted()) return;

  engine_->SetMute(mute);
  Q_EMIT MuteChanged(mute);

}

void Player::Pause() {

  // A play request waiting for the playlists to be loaded is older than this request.
  play_requested_ = false;

  if (!current_track_loading_url_.isEmpty()) {
    PauseLoadingTrack();
    return;
  }

  engine_->Pause();

}

// Does nothing when a track is already playing, since a media key, headset or desktop control can send play then too.
void Player::Play(const quint64 offset_nanosec) {

  if (!playlists_loaded_) {
    play_requested_ = true;
    return;
  }

  switch (PlaybackState()) {
    case EngineBase::State::Playing:
      break;
    case EngineBase::State::Paused:
      UnPause();
      break;
    default:
      PlayPause(offset_nanosec);
      break;
  }

}

void Player::PlayWithPause(const quint64 offset_nanosec) {

  pause_time_ = QDateTime();
  play_offset_nanosec_ = offset_nanosec;
  playlist_manager_->SetActivePlaylist(playlist_manager_->current_id());
  if (playlist_manager_->active()->rowCount() == 0) return;
  int i = playlist_manager_->active()->current_row();
  if (i == -1) i = playlist_manager_->active()->last_played_row();
  if (i == -1) i = 0;
  PlayAt(i, true, offset_nanosec, EngineBase::TrackChangeType::First, Playlist::AutoScroll::Always, true);

}

void Player::ShowOSD() {
  if (current_item_) Q_EMIT ForceShowOSD(current_item_->EffectiveMetadata(), false);
}

void Player::TogglePrettyOSD() {
  if (current_item_) Q_EMIT ForceShowOSD(current_item_->EffectiveMetadata(), true);
}

void Player::TrackAboutToEnd() {

  // It's the previous track which is about to end, the current track starts when it's loaded.
  if (!current_track_loading_url_.isEmpty()) return;

  // Playback stops when this track ended, so let it play to the end, without preloading the next track.
  if (playlist_manager_->active()->stop_after_current()) return;

  const bool has_next_row = playlist_manager_->active()->next_row() != -1;
  PlaylistItemPtr next_item;

  if (has_next_row) {
    next_item = playlist_manager_->active()->item_at(playlist_manager_->active()->next_row());
  }

  // Start preloading the next track, so we don't get a gap between songs.
  if (!has_next_row || !next_item) return;

  QUrl url = next_item->EffectiveUrl();
  // The stream URL can be from an earlier playback, or it was preloaded before other songs were queued in front of it, so it can have expired.
  if (next_item != preloaded_item_ && next_item->EffectiveMetadata().stream_url_can_expire() && url_handlers_->CanHandle(next_item->OriginalUrl())) {
    url = next_item->OriginalUrl();
  }

  // Get the actual track URL rather than the stream URL.
  if (url_handlers_->CanHandle(url)) {
    if (loading_async_.contains(url)) return;
    autoscroll_ = Playlist::AutoScroll::Maybe;
    UrlHandler *url_handler = url_handlers_->GetUrlHandler(url);
    const UrlHandler::LoadResult result = url_handler->StartLoading(url);
    switch (result.type_) {
      case UrlHandler::LoadResult::Type::Error:
        Q_EMIT Error(result.error_);
        return;
      case UrlHandler::LoadResult::Type::NoMoreTracks:
        return;
      case UrlHandler::LoadResult::Type::WillLoadAsynchronously:
        loading_async_ << url;
        return;
      case UrlHandler::LoadResult::Type::TrackAvailable:
        qLog(Debug) << "URL handler for" << result.media_url_ << "returned" << Utilities::UrlForLog(result.stream_url_);
        url = result.stream_url_;
        Song song = next_item->EffectiveMetadata();
        song.set_stream_url(url);
        next_item->SetStreamMetadata(song);
        preloaded_item_ = next_item;
        break;
    }
  }

  // Preloading any format while currently playing module music is broken in GStreamer.
  // See: https://gitlab.freedesktop.org/gstreamer/gstreamer/-/issues/769
  if (current_item_ && current_item_->EffectiveMetadata().is_module_music()) {
    return;
  }

  // The next track is started with a new pipeline when crossfading, so only the URL is loaded in advance.
  if (AutoCrossfadesTo(next_item)) return;

  engine_->StartPreloading(next_item->OriginalUrl(), url, next_item->EffectiveMetadata().has_cue(), next_item->effective_beginning_nanosec(), next_item->effective_end_nanosec(), next_item->EffectiveMetadata().ebur128_integrated_loudness_lufs());

}

// The current track fades out, and the next one fades in.
void Player::AutoCrossfadeDue() {

  // It's the previous track which is about to end, the current track starts when it's loaded.
  if (!current_track_loading_url_.isEmpty()) return;

  // Playback stops when this track ended, so let it play to the end, without crossfading into the next track.
  if (playlist_manager_->active()->stop_after_current()) return;

  // If the decoding failed, current_item_ will be null
  if (!current_item_) return;

  const int next_row = playlist_manager_->active()->next_row();
  if (next_row == -1) {
    // If there's no next track, and we don't want to fade out, then do nothing and just let the track finish to completion.
    if (engine_->is_fadeout_enabled()) TrackEnded();
    return;
  }

  if (AutoCrossfadesTo(playlist_manager_->active()->item_at(next_row))) {
    TrackEnded();
  }

}

// If the next track is on the same album (or same cue file), and the user doesn't want to crossfade between tracks on the same album, then it's not crossfaded automatically.
bool Player::AutoCrossfadesTo(const PlaylistItemPtr &next_item) const {

  if (!engine_->is_autocrossfade_enabled() || !current_item_ || !next_item) return false;

  return engine_->crossfade_same_album() || !current_item_->EffectiveMetadata().IsOnSameAlbum(next_item->EffectiveMetadata());

}

void Player::FatalError() {
  nb_errors_received_ = 0;
  Stop();
}

void Player::ValidSongRequested(const QUrl &url) {
  Q_EMIT SongChangeRequestProcessed(url, true);
}

void Player::InvalidSongRequested(const QUrl &url) {

  if (greyout_) Q_EMIT SongChangeRequestProcessed(url, false);

  // The song that failed is the current song, the URL is its stream URL for an engine error, or its URL for an URL handler error.
  if (current_item_ && (url == current_item_->OriginalUrl() || url == current_item_->EffectiveUrl()) && url_handlers_->CanHandle(current_item_->OriginalUrl())) {
    // Let the URL handler that loaded the song check what went wrong before the next song is loaded.
    url_handlers_->GetUrlHandler(current_item_->OriginalUrl())->PlaybackFailed(current_item_->OriginalUrl());
    // The stream URL can have expired or contain credentials that are not valid anymore, load it with the URL handler again when the song is played again, for example with repeat track.
    // Clear it through the playlist, which updates the row.
    if (current_item_ == playlist_manager_->active()->current_item()) {
      playlist_manager_->active()->ClearStreamMetadata();
    }
    else {
      current_item_->ClearStreamMetadata();
    }
  }

  if (!continue_on_error_) {
    FatalError();
    return;
  }

  NextItem(EngineBase::TrackChangeType::Auto, Playlist::AutoScroll::Maybe);

}

