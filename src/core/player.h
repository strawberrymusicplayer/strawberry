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

#ifndef PLAYER_H
#define PLAYER_H

#include "config.h"

#include <QtGlobal>
#include <QObject>
#include <QPointer>
#include <QMap>
#include <QDateTime>
#include <QString>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "core/urlhandler.h"
#include "engine/enginemetadata.h"
#include "engine/enginebase.h"
#include "playlist/playlist.h"
#include "playlist/playlistitem.h"
#include "constants/behavioursettings.h"
#include "playerinterface.h"

class QTimer;
class Song;
class TaskManager;
class UrlHandlers;
class PlaylistManager;
class AnalyzerContainer;
class Equalizer;
#if defined(HAVE_DBUS) && !defined(Q_OS_MACOS)
class SleepInhibitor;
#endif

class Player : public PlayerInterface {
  Q_OBJECT

  friend class PlayerTest;
  friend class DiscordRichPresenceTest;
  friend class Mpris2PlayerTest;

 public:
  explicit Player(const SharedPtr<TaskManager> task_manager, const SharedPtr<UrlHandlers> url_handlers, const SharedPtr<PlaylistManager> playlist_manager, QObject *parent = nullptr);

  void Init();

  SharedPtr<EngineBase> engine() const override { return engine_; }
  EngineBase::State GetState() const override { return last_state_; }
  uint GetVolume() const override;
  bool is_muted() const override { return engine_->is_muted(); }

  PlaylistItemPtr GetCurrentItem() const override { return current_item_; }
  PlaylistItemPtr GetItemAt(const int pos) const override;

  bool PreviousCanRestartTrack() const;
  bool PreviousWouldRestartTrack() const;
  bool is_current_track_loading() const { return !current_track_loading_url_.isEmpty(); }
  qint64 PositionNanosec() const;

  void SetAnalyzer(AnalyzerContainer *analyzer) { analyzer_ = analyzer; }
  void SetEqualizer(SharedPtr<Equalizer> equalizer) { equalizer_ = equalizer; }

  void TrackPositionChanged(const int position);

 public Q_SLOTS:
  void ReloadSettings() override;

  void LoadVolume() override;
  void SaveVolume() override;
  void SavePlaybackStatus() override;
  void PlaylistsLoaded() override;
  void SkipResumePlayback() { skip_resume_playback_ = true; }

  void PlayAt(const int index, const bool pause, const quint64 offset_nanosec, EngineBase::TrackChangeFlags change, const Playlist::AutoScroll autoscroll, const bool reshuffle, const bool force_inform = false) override;
  void PlayTrackFromPosition(const int index, const quint64 seconds);
  void PlayPause(const quint64 offset_nanosec = 0, const Playlist::AutoScroll autoscroll = Playlist::AutoScroll::Always) override;
  void PlayPauseHelper() override { PlayPause(play_offset_nanosec_); }
  void RestartOrPrevious() override;
  void Next() override;
  void Previous() override;
  void PlayPlaylist(const QString &playlist_name) override;
  void ActivatePlaylist(const int playlist_id);
  void SetVolumeFromSlider(const int value) override;
  void SetVolumeFromEngine(const uint volume) override;
  void SetMuteFromEngine(const bool mute);
  void SetVolume(const uint volume) override;
  void VolumeUp() override;
  void VolumeDown() override;
  void SeekTo(const quint64 seconds) override;
  void SeekToNanosec(const quint64 nanosec);
  void SeekForward() override;
  void SeekBackward() override;

  void CurrentMetadataChanged(const Song &metadata) override;

  void Mute() override;
  void Pause() override;
  void Stop(const bool stop_after = false) override;
  void StopAfterCurrent();
  void Play(const quint64 offset_nanosec = 0) override;
  void PlayWithPause(const quint64 offset_nanosec) override;
  void PlayHelper() override { Play(); }
  void ShowOSD() override;
  void TogglePrettyOSD();

 private Q_SLOTS:
  void UrlHandlerRegistered(UrlHandler *url_handler) const;
  void UrlHandlerUnregistered(UrlHandler *url_handler);

  void CurrentItemReplaced(PlaylistItemPtr old_item, PlaylistItemPtr new_item);

  void EngineStateChanged(const EngineBase::State);
  void EngineMetadataReceived(const EngineMetadata &engine_metadata);
  void TrackAboutToEnd();
  void AutoCrossfadeDue();
  void TrackEnded();
  void NextItem(const EngineBase::TrackChangeFlags change, const Playlist::AutoScroll autoscroll, const bool pause = false);
  void PreviousItem(const EngineBase::TrackChangeFlags change);

  void NextInternal(const EngineBase::TrackChangeFlags change, const Playlist::AutoScroll autoscroll, const bool pause = false);
  bool AutoCrossfadesTo(const PlaylistItemPtr &next_item) const;
  void PlayActivePlaylist(const EngineBase::TrackChangeFlags change, const Playlist::AutoScroll autoscroll);
  void PlayPlaylistInternal(const EngineBase::TrackChangeFlags, const Playlist::AutoScroll autoscroll, const QString &playlist_name);

  void FatalError();
  void ValidSongRequested(const QUrl &url);
  void InvalidSongRequested(const QUrl &url);

  void HandleLoadResult(const UrlHandler::LoadResult &result);

 private:
  bool ResumePlayback();

  bool HandleStopAfter(const Playlist::AutoScroll autoscroll);

  void SetCurrentItem(const PlaylistItemPtr &item);

  void DynamicItemsGenerated();

  void UnPause();

  EngineBase::State PlaybackState() const;

  void PauseLoadingTrack();
  void UnPauseLoadingTrack();

  void SetMuted(const bool mute);

 private:
  const SharedPtr<TaskManager> task_manager_;
  const SharedPtr<UrlHandlers> url_handlers_;
  const SharedPtr<PlaylistManager> playlist_manager_;
  SharedPtr<EngineBase> engine_;
  AnalyzerContainer *analyzer_;
  SharedPtr<Equalizer> equalizer_;
  QTimer *timer_save_volume_;
#if defined(HAVE_DBUS) && !defined(Q_OS_MACOS)
  SleepInhibitor *sleep_inhibitor_;
#endif

  bool playlists_loaded_;
  bool skip_resume_playback_;
  bool play_requested_;

  PlaylistItemPtr current_item_;
  PlaylistItemPtr preloaded_item_;

  bool pause_;
  EngineBase::TrackChangeFlags stream_change_type_;
  Playlist::AutoScroll autoscroll_;
  EngineBase::State last_state_;
  int nb_errors_received_;

  QList<QUrl> loading_async_;
  QUrl current_track_loading_url_;
  uint volume_;
  QDateTime last_pressed_previous_;

  bool continue_on_error_;
  bool greyout_;
  BehaviourSettings::PreviousBehaviour menu_previousmode_;
  int seek_step_sec_;
  uint volume_increment_;

  QDateTime pause_time_;
  quint64 play_offset_nanosec_;
  qint64 play_end_sec_;
  int playing_start_position_;
  QUrl invalid_song_pending_url_;

  QPointer<Playlist> next_item_playlist_;
  EngineBase::TrackChangeFlags next_item_change_;
  Playlist::AutoScroll next_item_autoscroll_;
  bool next_item_pause_;
};

#endif  // PLAYER_H
