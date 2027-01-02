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

#include <algorithm>
#include <utility>
#include <cmath>

#include <QApplication>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QObject>
#include <QMetaObject>
#include <QFile>
#include <QList>
#include <QVariant>
#include <QVariantMap>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusArgument>
#include <QDBusObjectPath>

#include "core/logging.h"

#include "mpris2_helpers.h"
#include "mpris2.h"

#include "constants/timeconstants.h"
#include "core/song.h"
#include "core/player.h"
#include "engine/enginebase.h"
#include "playlist/playlist.h"
#include "playlist/playlistitem.h"
#include "playlist/playlistmanager.h"
#include "playlist/playlistsequence.h"
#include "covermanager/currentalbumcoverloader.h"
#include "covermanager/albumcoverloaderresult.h"

#ifdef __GNUC__
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Warray-bounds"
#endif

#include "mpris2_player.h"
#include "mpris2_playlists.h"
#include "mpris2_root.h"
#include "mpris2_tracklist.h"

#ifdef __GNUC__
#  pragma GCC diagnostic pop
#endif

using namespace Qt::Literals::StringLiterals;

QDBusArgument &operator<<(QDBusArgument &arg, const MprisPlaylist &playlist) {
  arg.beginStructure();
  arg << playlist.id << playlist.name << playlist.icon;
  arg.endStructure();
  return arg;
}

const QDBusArgument &operator>>(const QDBusArgument &arg, MprisPlaylist &playlist) {
  arg.beginStructure();
  arg >> playlist.id >> playlist.name >> playlist.icon;
  arg.endStructure();
  return arg;
}

QDBusArgument &operator<<(QDBusArgument &arg, const MaybePlaylist &playlist) {
  arg.beginStructure();
  arg << playlist.valid;
  arg << playlist.playlist;
  arg.endStructure();
  return arg;
}

const QDBusArgument &operator>>(const QDBusArgument &arg, MaybePlaylist &playlist) {
  arg.beginStructure();
  arg >> playlist.valid >> playlist.playlist;
  arg.endStructure();
  return arg;
}

namespace {
constexpr char kMprisObjectPath[] = "/org/mpris/MediaPlayer2";
constexpr char kServiceName[] = "org.mpris.MediaPlayer2.strawberry";
constexpr char kFreedesktopPath[] = "org.freedesktop.DBus.Properties";
constexpr char kTrackPrefix[] = "/org/strawberrymusicplayer/strawberry/Track/";
constexpr char kNoTrack[] = "/org/mpris/MediaPlayer2/TrackList/NoTrack";
constexpr int kTracksSubsetCount = 20;
}  // namespace

Mpris2::Mpris2(const SharedPtr<Player> player,
               const SharedPtr<PlaylistManager> playlist_manager,
               const SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader,
               QObject *parent)
    : QObject(parent),
      player_(player),
      playlist_manager_(playlist_manager),
      current_albumcover_loader_(current_albumcover_loader),
      active_playlist_id_(-1),
      active_playlist_notification_pending_(false),
      capabilities_notification_pending_(false),
      track_list_notification_pending_(false) {

  new Mpris2Root(this);
  new Mpris2TrackList(this);
  new Mpris2Player(this);
  new Mpris2Playlists(this);

  if (!QDBusConnection::sessionBus().registerService(QLatin1String(kServiceName))) {
    qLog(Warning) << "Failed to register" << kServiceName << "on the session bus";
    return;
  }

  if (!QDBusConnection::sessionBus().registerObject(QLatin1String(kMprisObjectPath), this)) {
    qLog(Warning) << "Failed to register" << kMprisObjectPath << "on the session bus";
    return;
  }

  QObject::connect(&*current_albumcover_loader_, &CurrentAlbumCoverLoader::AlbumCoverLoaded, this, &Mpris2::AlbumCoverLoaded);

  QObject::connect(&*player_->engine(), &EngineBase::StateChanged, this, &Mpris2::EngineStateChanged);
  QObject::connect(&*player_, &Player::VolumeChanged, this, &Mpris2::VolumeChanged);
  QObject::connect(&*player_, &Player::Seeked, this, &Mpris2::Seeked);

  QObject::connect(&*playlist_manager_, &PlaylistManager::PlaylistManagerInitialized, this, &Mpris2::PlaylistManagerInitialized);
  QObject::connect(&*playlist_manager_, &PlaylistManager::AllPlaylistsLoaded, this, &Mpris2::AllPlaylistsLoaded);
  QObject::connect(&*playlist_manager_, &PlaylistManager::CurrentSongChanged, this, &Mpris2::CurrentSongChanged);
  QObject::connect(&*playlist_manager_, &PlaylistManager::CurrentSongMetadataChanged, this, &Mpris2::CurrentSongMetadataChanged);
  QObject::connect(&*playlist_manager_, &PlaylistManager::PlaylistChanged, this, &Mpris2::PlaylistChangedSlot);
  QObject::connect(&*playlist_manager_, &PlaylistManager::PlaylistRenamed, this, &Mpris2::PlaylistRenamed);
  QObject::connect(&*playlist_manager_, &PlaylistManager::QueueChanged, this, &Mpris2::PlaylistQueueChanged);
  QObject::connect(&*playlist_manager_, &PlaylistManager::PlayableItemsChanged, this, &Mpris2::PlaylistPlayableItemsChanged);
  QObject::connect(&*playlist_manager_, &PlaylistManager::DynamicModeChanged, this, &Mpris2::PlaylistDynamicModeChanged);
  QObject::connect(&*playlist_manager_, &PlaylistManager::PlaylistAdded, this, &Mpris2::PlaylistCollectionChanged);
  QObject::connect(&*playlist_manager_, &PlaylistManager::PlaylistClosed, this, &Mpris2::PlaylistCollectionChanged);
  QObject::connect(&*playlist_manager_, &PlaylistManager::PlaylistDeleted, this, &Mpris2::PlaylistCollectionChanged);
  QObject::connect(&*playlist_manager_, &PlaylistManager::ActiveChanged, this, &Mpris2::ActivePlaylistChanged);
  QObject::connect(&*playlist_manager_, &PlaylistManager::PlaylistItemsAdded, this, &Mpris2::PlaylistItemsAdded);
  QObject::connect(&*playlist_manager_, &PlaylistManager::PlaylistItemsRemoved, this, &Mpris2::PlaylistItemsRemoved);
  QObject::connect(&*playlist_manager_, &PlaylistManager::PlaylistItemMetadataChanged, this, &Mpris2::PlaylistItemMetadataChanged);

  QStringList data_dirs = QString::fromUtf8(qgetenv("XDG_DATA_DIRS")).split(u':');

  if (!data_dirs.contains("/usr/local/share"_L1)) {
    data_dirs.append(u"/usr/local/share"_s);
  }

  if (!data_dirs.contains("/usr/share"_L1)) {
    data_dirs.append(u"/usr/share"_s);
  }

  for (const QString &data_dir : std::as_const(data_dirs)) {
    const QString desktopfilepath = QStringLiteral("%1/applications/%2.desktop").arg(data_dir, QGuiApplication::desktopFileName());
    if (QFile::exists(desktopfilepath)) {
      desktopfilepath_ = desktopfilepath;
      break;
    }
  }

  if (desktopfilepath_.isEmpty()) {
    desktopfilepath_ = QGuiApplication::desktopFileName() + u".desktop"_s;
  }

}

// when PlaylistManager gets it ready, we connect PlaylistSequence with this
void Mpris2::PlaylistManagerInitialized() {

  QObject::connect(playlist_manager_->sequence(), &PlaylistSequence::ShuffleModeChanged, this, &Mpris2::ShuffleModeChanged);
  QObject::connect(playlist_manager_->sequence(), &PlaylistSequence::RepeatModeChanged, this, &Mpris2::RepeatModeChanged);

}

void Mpris2::AllPlaylistsLoaded() {

  qLog(Debug) << "MPRIS2: All playlists loaded, emitting MPRIS2 notifications";

  EmitCapabilities();

  // The active playlist can be set before its songs are restored, and restoring them doesn't notify the added songs, so replace the track list now that they are loaded.
  // Playback is resumed after this, so notify when control returns to the event loop, when the resumed song is selected.
  QueueActivePlaylistNotification();

}

// The capabilities are queued, because the player resets the current song and the played songs after the engine is stopped, which decide if there is a next or previous song.
void Mpris2::EngineStateChanged(EngineBase::State newState) {

  if (newState != EngineBase::State::Playing && newState != EngineBase::State::Paused) {
    last_metadata_ = QVariantMap();
    EmitNotification(u"Metadata"_s);
    EmitNotification(u"Rating"_s);
    QueueTrackListNotification();
  }

  EmitNotification(u"CanPlay"_s, CanPlay(newState));
  EmitNotification(u"CanPause"_s);
  EmitNotification(u"PlaybackStatus"_s, PlaybackStatus(newState));
  EmitNotification(u"CanSeek"_s, CanSeek(newState));

  QueueCapabilitiesNotification();

}

void Mpris2::VolumeChanged() {
  EmitNotification(u"Volume"_s);
}

void Mpris2::ShuffleModeChanged() {

  EmitNotification(u"Shuffle"_s);

  // The next and previous songs depend on the shuffle mode, the playlists are reshuffled by their own connections to the sequence, which can run after this.
  QueueCapabilitiesNotification();

}

void Mpris2::RepeatModeChanged() {

  EmitNotification(u"LoopStatus"_s);
  EmitNotification(u"CanGoNext"_s, CanGoNext());
  EmitNotification(u"CanGoPrevious"_s, CanGoPrevious());

}

void Mpris2::EmitNotification(const QString &name, const QVariant &value) {
  EmitNotification(name, value, u"org.mpris.MediaPlayer2.Player"_s);
}

void Mpris2::EmitNotification(const QString &name, const QVariant &value, const QString &mprisEntity) {

  QVariantMap map;
  map.insert(name, value);
  EmitPropertiesChanged(mprisEntity, map, QStringList());

}

void Mpris2::EmitPropertiesChanged(const QString &mprisEntity, const QVariantMap &changed_properties, const QStringList &invalidated_properties) {

  QDBusMessage msg = QDBusMessage::createSignal(QLatin1String(kMprisObjectPath), QLatin1String(kFreedesktopPath), u"PropertiesChanged"_s);
  msg.setArguments(QVariantList() << mprisEntity << changed_properties << invalidated_properties);
  QDBusConnection::sessionBus().send(msg);

}

void Mpris2::EmitNotification(const QString &name) {

  QVariant value;
  if (name == "PlaybackStatus"_L1) value = PlaybackStatus();
  else if (name == "LoopStatus"_L1) value = LoopStatus();
  else if (name == "Shuffle"_L1) value = Shuffle();
  else if (name == "Metadata"_L1) value = Metadata();
  else if (name == "Rating"_L1) value = Rating();
  else if (name == "Volume"_L1) value = Volume();
  else if (name == "Position"_L1) value = Position();
  else if (name == "CanPlay"_L1) value = CanPlay();
  else if (name == "CanPause"_L1) value = CanPause();
  else if (name == "CanSeek"_L1) value = CanSeek();
  else if (name == "CanGoNext"_L1) value = CanGoNext();
  else if (name == "CanGoPrevious"_L1) value = CanGoPrevious();

  if (value.isValid()) EmitNotification(name, value);

}

// ------------------Root Interface--------------------------//

bool Mpris2::CanQuit() const { return true; }

bool Mpris2::CanRaise() const { return true; }

bool Mpris2::HasTrackList() const { return true; }

QString Mpris2::Identity() const { return QCoreApplication::applicationName(); }

QString Mpris2::DesktopEntryAbsolutePath() const {

  return desktopfilepath_;

}

QString Mpris2::DesktopEntry() const { return QGuiApplication::desktopFileName(); }

QStringList Mpris2::SupportedUriSchemes() const {

  static QStringList res = QStringList() << u"file"_s
                                         << u"http"_s
                                         << u"https"_s
                                         << u"cdda"_s
                                         << u"smb"_s
                                         << u"sftp"_s;
  return res;

}

QStringList Mpris2::SupportedMimeTypes() const {

  static QStringList res = QStringList() << u"x-content/audio-player"_s
                                         << u"application/ogg"_s
                                         << u"application/x-ogg"_s
                                         << u"application/x-ogm-audio"_s
                                         << u"audio/flac"_s
                                         << u"audio/ogg"_s
                                         << u"audio/opus"_s
                                         << u"audio/vorbis"_s
                                         << u"audio/aac"_s
                                         << u"audio/mp4"_s
                                         << u"audio/mpeg"_s
                                         << u"audio/mpegurl"_s
                                         << u"audio/wav"_s
                                         << u"audio/vnd.wave"_s
                                         << u"audio/aiff"_s
                                         << u"audio/vnd.rn-realaudio"_s
                                         << u"audio/x-flac"_s
                                         << u"audio/x-oggflac"_s
                                         << u"audio/x-vorbis"_s
                                         << u"audio/x-vorbis+ogg"_s
                                         << u"audio/x-opus+ogg"_s
                                         << u"audio/x-speex"_s
                                         << u"audio/x-wav"_s
                                         << u"audio/x-wavpack"_s
                                         << u"audio/x-aiff"_s
                                         << u"audio/x-aifc"_s
                                         << u"audio/x-ape"_s
                                         << u"audio/x-mp3"_s
                                         << u"audio/x-mpeg"_s
                                         << u"audio/x-mpegurl"_s
                                         << u"audio/x-ms-wma"_s
                                         << u"audio/x-musepack"_s
                                         << u"audio/x-pn-realaudio"_s
                                         << u"audio/x-scpls"_s
                                         << u"video/x-ms-asf"_s;

  return res;

}

void Mpris2::Raise() { Q_EMIT RaiseMainWindow(); }

void Mpris2::Quit() { Q_EMIT ExitApplication(); }

QString Mpris2::PlaybackStatus() const {
  return PlaybackStatus(player_->GetState());
}

QString Mpris2::PlaybackStatus(EngineBase::State state) const {

  switch (state) {
    case EngineBase::State::Playing: return u"Playing"_s;
    case EngineBase::State::Paused: return u"Paused"_s;
    default: return u"Stopped"_s;
  }

}

QString Mpris2::LoopStatus() const {

  if (!playlist_manager_->sequence()) {
    return u"None"_s;
  }

  switch (playlist_manager_->active() ? playlist_manager_->active()->RepeatMode() : playlist_manager_->sequence()->repeat_mode()) {
    case PlaylistSequence::RepeatMode::Off: return u"None"_s;
    case PlaylistSequence::RepeatMode::Album:
    case PlaylistSequence::RepeatMode::Playlist: return u"Playlist"_s;
    case PlaylistSequence::RepeatMode::Track: return u"Track"_s;
    default: return u"None"_s;
  }

}

void Mpris2::SetLoopStatus(const QString &value) {

  if (!playlist_manager_->sequence()) {
    return;
  }

  PlaylistSequence::RepeatMode mode = PlaylistSequence::RepeatMode::Off;
  if (value == "None"_L1) {
    mode = PlaylistSequence::RepeatMode::Off;
  }
  else if (value == "Track"_L1) {
    mode = PlaylistSequence::RepeatMode::Track;
  }
  else if (value == "Playlist"_L1) {
    mode = PlaylistSequence::RepeatMode::Playlist;
  }
  else {
    // Ignore unrecognized values rather than silently resetting the loop status.
    return;
  }

  if (playlist_manager_->active()) {
    playlist_manager_->active()->sequence()->SetRepeatMode(mode);
  }
  else {
    playlist_manager_->sequence()->SetRepeatMode(mode);
  }

}

double Mpris2::Rate() const { return 1.0; }

void Mpris2::SetRate(double rate) {

  if (rate == 0) {
    player_->Pause();
  }

}

bool Mpris2::Shuffle() const {

  if (!playlist_manager_->active() && !playlist_manager_->sequence()) {
    return false;
  }

  const PlaylistSequence::ShuffleMode shuffle_mode = playlist_manager_->active() ? playlist_manager_->active()->ShuffleMode() : playlist_manager_->sequence()->shuffle_mode();
  return shuffle_mode != PlaylistSequence::ShuffleMode::Off;

}

void Mpris2::SetShuffle(bool enable) {

  if (!playlist_manager_->sequence()) {
    return;
  }

  const PlaylistSequence::ShuffleMode mode = enable ? PlaylistSequence::ShuffleMode::All : PlaylistSequence::ShuffleMode::Off;
  if (playlist_manager_->active()) {
    playlist_manager_->active()->sequence()->SetShuffleMode(mode);
  }
  else {
    playlist_manager_->sequence()->SetShuffleMode(mode);
  }

}

QVariantMap Mpris2::Metadata() const { return last_metadata_; }

// The rating is from the metadata, since the playing song can have been removed from the playlist.
double Mpris2::Rating() const {
  return std::max(0.0, last_metadata_.value(u"xesam:userRating"_s).toDouble());
}

void Mpris2::SetRating(double rating) {

  if (rating > 1.0) {
    rating = 1.0;
  }
  else if (rating <= 0.0) {
    rating = -1.0;
  }

  playlist_manager_->RateCurrentSong(static_cast<float>(rating));

}

PlaylistItemPtr Mpris2::current_playlist_item() const {
  return playlist_manager_->active() ? playlist_manager_->active()->current_item() : PlaylistItemPtr();
}

QUuid Mpris2::current_playlist_item_uuid() const {
  return playlist_manager_->active() ? playlist_manager_->active()->current_uuid() : QUuid();
}

QDBusObjectPath Mpris2::current_track_id(const QUuid &current_row) const {
  return QDBusObjectPath(QLatin1String(kTrackPrefix) + current_row.toString(QUuid::WithoutBraces).replace(u'-', u'_'));
}

// We send Metadata change notification as soon as the process of changing song starts...
void Mpris2::CurrentSongChanged(const Song &song) {

  AlbumCoverLoaded(song);
  EmitNotification(u"Rating"_s);
  EmitCapabilities();
  QueueTrackListNotification();

}

// Other metadata than the title, artist or album changed, like the rating, the cover is still the same and not loaded again.
// The length of a song can also be found while it's playing, it can only be seeked when the length is known.
void Mpris2::CurrentSongMetadataChanged() {

  // There is no metadata when playback is stopped.
  if (!last_metadata_.isEmpty()) {
    UpdateMetadata(last_metadata_.value(u"mpris:artUrl"_s).toString());
  }

  EmitNotification(u"Rating"_s);
  EmitNotification(u"CanSeek"_s);

}

// The track list only has the tracks around the current song, clients would keep an added track which is not in it, since the track list is not replaced when it's unchanged.
void Mpris2::PlaylistItemsAdded(const int playlist_id, const QList<QUuid> &track_ids, const QUuid &after_track_id) {

  if (track_ids.isEmpty() || !playlist_manager_->active() || playlist_manager_->active_id() != playlist_id) {
    return;
  }

  // The items were inserted contiguously after after_track_id, so chain the AfterTrack:
  // the first track follows after_track_id, and each subsequent track follows the previous one.
  const Track_Ids tracks = Tracks();
  QDBusObjectPath after_track_path = after_track_id.isNull() ? QDBusObjectPath(kNoTrack) : current_track_id(after_track_id);
  for (const QUuid &track_id : track_ids) {
    const QDBusObjectPath track_path = current_track_id(track_id);
    if (tracks.contains(track_path)) {
      const TrackMetadata metadata = GetTracksMetadata(Track_Ids() << track_path);
      if (!metadata.isEmpty() && !metadata.first().isEmpty()) {
        Q_EMIT TrackAdded(metadata.first(), after_track_path);
      }
    }
    after_track_path = track_path;
  }

}

void Mpris2::PlaylistItemsRemoved(const int playlist_id, const QList<QUuid> &track_ids) {

  if (track_ids.isEmpty() || !playlist_manager_->active() || playlist_manager_->active_id() != playlist_id) {
    return;
  }

  for (const QUuid &track_id : track_ids) {
    Q_EMIT TrackRemoved(current_track_id(track_id));
  }

}

// The next and previous songs can depend on the metadata, like when only songs in the same album or songs matching a search are played.
// Clients only have the tracks in the track list, and the whole playlist can change at once, so the other tracks are not sent.
void Mpris2::PlaylistItemMetadataChanged(const int playlist_id, const QUuid &track_id) {

  if (track_id.isNull() || !playlist_manager_->active() || playlist_manager_->active_id() != playlist_id) {
    return;
  }

  QueueCapabilitiesNotification();

  if (!TrackListUuids().contains(track_id)) return;

  const QDBusObjectPath track_path = current_track_id(track_id);
  const TrackMetadata metadata = GetTracksMetadata(Track_Ids() << track_path);
  if (metadata.isEmpty() || metadata.first().isEmpty()) {
    return;
  }

  Q_EMIT TrackMetadataChanged(track_path, metadata.first());

}

// The tracks property is only reported as changed without the new value, as described in the MPRIS specification.
void Mpris2::EmitTrackListReplaced() {

  const Track_Ids track_ids = Tracks();
  const QUuid playlist_item_uuid = current_playlist_item_uuid();
  QDBusObjectPath current_track_path(kNoTrack);
  if (!playlist_item_uuid.isNull()) {
    current_track_path = current_track_id(playlist_item_uuid);
  }

  last_track_ids_ = track_ids;

  EmitPropertiesChanged(u"org.mpris.MediaPlayer2.TrackList"_s, QVariantMap(), QStringList() << u"Tracks"_s);
  Q_EMIT TrackListReplaced(track_ids, current_track_path);

}

// ... and we add the cover information later, when it's available.
void Mpris2::AlbumCoverLoaded(const Song &song, const AlbumCoverLoaderResult &result) {

  QUrl cover_url;
  if (result.album_cover.cover_url.isValid() && result.album_cover.cover_url.isLocalFile() && QFile(result.album_cover.cover_url.toLocalFile()).exists()) {
    cover_url = result.album_cover.cover_url;
  }
  else if (result.temp_cover_url.isValid() && result.temp_cover_url.isLocalFile()) {
    cover_url = result.temp_cover_url;
  }
  else if (song.art_manual().isValid() && song.art_manual().isLocalFile()) {
    cover_url = song.art_manual();
  }
  else if (song.art_automatic().isValid() && song.art_automatic().isLocalFile()) {
    cover_url = song.art_automatic();
  }

  UpdateMetadata(cover_url.toString(QUrl::FullyEncoded));

}

// The metadata is from the current song, since the song the cover was loaded for can have changed while the cover was loading.
// The playing song is not in the active playlist when it was removed or its playlist was closed.
void Mpris2::UpdateMetadata(const QString &art_url) {

  PlaylistItemPtr current_item = current_playlist_item();
  if (!current_item) current_item = player_->GetCurrentItem();
  if (!current_item) return;

  const Song song = current_item->EffectiveMetadata();
  last_metadata_ = QVariantMap();
  song.ToXesam(last_metadata_);

  using MPRIS2_Helpers::AddMetadata;
  AddMetadata(u"mpris:trackid"_s, current_track_id(current_item->uuid()), last_metadata_);
  AddMetadata(u"mpris:artUrl"_s, art_url, last_metadata_);
  AddMetadata(u"year"_s, song.year(), last_metadata_);
  AddMetadata(u"bitrate"_s, song.bitrate(), last_metadata_);

  EmitNotification(u"Metadata"_s, last_metadata_);

}

double Mpris2::Volume() const {
  return player_->GetVolume() / 100.0;
}

void Mpris2::SetVolume(const double volume) {
  player_->SetVolume(static_cast<uint>(std::clamp(lround(volume * 100.0), 0L, 100L)));
}

qint64 Mpris2::Position() const {
  return player_->PositionNanosec() / kNsecPerUsec;
}

double Mpris2::MaximumRate() const { return 1.0; }

double Mpris2::MinimumRate() const { return 1.0; }

bool Mpris2::CanGoNext() const {

  const bool can_go_next = playlist_manager_->active() && playlist_manager_->active()->next_row() != -1;
  qLog(Debug) << "MPRIS2: Can go next" << can_go_next;
  return can_go_next;

}

// The current song can't be restarted right after previous was pressed, but clients are not notified when it can be again, so it's reported as possible then too.
bool Mpris2::CanGoPrevious() const {

  const bool can_go_previous = playlist_manager_->active() && (playlist_manager_->active()->previous_row() != -1 || player_->PreviousCanRestartTrack());
  qLog(Debug) << "MPRIS2: Can go previous" << can_go_previous;
  return can_go_previous;

}

bool Mpris2::CanPlay() const {

  const bool can_play = CanPlay(player_->GetState());
  qLog(Debug) << "MPRIS2: Can play" << can_play;
  return can_play;

}

// The song which is playing or paused can be resumed even if it's not in the active playlist anymore, like when the playlist was cleared.
bool Mpris2::CanPlay(const EngineBase::State state) const {

  if (state == EngineBase::State::Playing || state == EngineBase::State::Paused) return true;

  return playlist_manager_->active() && playlist_manager_->active()->rowCount() != 0;

}

// This one's a bit different than MPRIS 1 - we want this to be true even when the song is already paused or stopped.
bool Mpris2::CanPause() const {

  const bool can_pause = (player_->GetCurrentItem() && player_->GetState() == EngineBase::State::Playing && !(player_->GetCurrentItem()->options() & PlaylistItem::Option::PauseDisabled)) || PlaybackStatus() == "Paused"_L1 || PlaybackStatus() == "Stopped"_L1;
  qLog(Debug) << "MPRIS2: Can pause" << can_pause;
  return can_pause;

}

bool Mpris2::CanSeek() const {

  const bool can_seek = CanSeek(player_->GetState());
  qLog(Debug) << "MPRIS2: Can can seek" << can_seek;
  return can_seek;

}

bool Mpris2::CanSeek(EngineBase::State state) const {

  const PlaylistItemPtr current_item = player_->GetCurrentItem();
  if (!current_item) return false;

  return CanSeek(state, !(current_item->options() & PlaylistItem::Option::SeekDisabled), current_item->EffectiveMetadata().length_nanosec());

}

bool Mpris2::CanSeek(const EngineBase::State state, const bool seek_enabled, const qint64 length_nanosec) {
  return seek_enabled && (state == EngineBase::State::Playing || state == EngineBase::State::Paused) && length_nanosec > 0;
}

bool Mpris2::CanControl() const { return true; }

void Mpris2::Next() {

  if (CanGoNext()) {
    player_->Next();
  }

}

// Without a previous song, pressing previous again before the current song can be restarted would stop playback.
void Mpris2::Previous() {

  if (playlist_manager_->active() && (playlist_manager_->active()->previous_row() != -1 || player_->PreviousWouldRestartTrack())) {
    player_->Previous();
  }

}

void Mpris2::Pause() {

  if (CanPause() && player_->GetState() != EngineBase::State::Paused) {
    player_->Pause();
  }

}

void Mpris2::PlayPause() {

  if (CanPause()) {
    player_->PlayPause();
  }

}

void Mpris2::Stop() { player_->Stop(); }

void Mpris2::Play() {

  if (CanPlay() && player_->GetState() != EngineBase::State::Playing) {
    player_->Play();
  }

}

// Returns the position in nanoseconds to seek to for a seek by the offset in microseconds from a D-Bus client, limited to the start and the end of the song.
quint64 Mpris2::SeekPositionNanosec(const qint64 position_nanosec, const qint64 length_nanosec, const qint64 offset_usec) {

  // The offset is added in microseconds and limited to the length before it's converted to nanoseconds, since a large offset from a D-Bus client would overflow.
  // Seeking back before the start of the song seeks to the start.
  const qint64 position_usec = std::max<qint64>(0, position_nanosec / kNsecPerUsec);
  const qint64 length_usec = std::max<qint64>(0, length_nanosec / kNsecPerUsec);
  const qint64 new_position_usec = offset_usec > length_usec - position_usec ? length_usec : std::max<qint64>(0, position_usec + offset_usec);

  return static_cast<quint64>(new_position_usec) * kNsecPerUsec;

}

void Mpris2::Seek(qint64 offset) {

  if (CanSeek()) {
    // The position is not rounded to seconds, the offset can be a fraction of a second.
    player_->SeekToNanosec(SeekPositionNanosec(player_->engine()->position_nanosec(), player_->engine()->length_nanosec(), offset));
  }

}

// The track ID is compared with the one in the metadata, since the playing song is not in the active playlist when it was removed or its playlist was closed.
void Mpris2::SetPosition(const QDBusObjectPath &trackId, qint64 offset) {

  if (CanSeek() && trackId == last_metadata_.value(u"mpris:trackid"_s).value<QDBusObjectPath>() && offset >= 0) {
    // Compare in microseconds, converting a large offset from a D-Bus client to nanoseconds would overflow.
    if (offset < player_->GetCurrentItem()->EffectiveMetadata().length_nanosec() / kNsecPerUsec) {
      player_->SeekToNanosec(static_cast<quint64>(offset) * kNsecPerUsec);
    }
  }

}

void Mpris2::OpenUri(const QString &uri) {

  if (playlist_manager_->active()) {
    playlist_manager_->active()->InsertUrls(QList<QUrl>() << QUrl(uri), -1, true);
  }

}

// The track list only has the tracks around the current song.
QList<QUuid> Mpris2::TrackListUuids() const {

  const Playlist *playlist = playlist_manager_->active();
  if (!playlist) return QList<QUuid>();

  const int first_row = std::max(0, playlist->current_row() - kTracksSubsetCount);
  const int end_row = std::min(playlist->rowCount(), playlist->current_row() + kTracksSubsetCount);

  QList<QUuid> uuids;
  uuids.reserve(std::max(0, end_row - first_row));
  for (int row = first_row; row < end_row; ++row) {
    uuids << playlist->item_at(row)->uuid();
  }

  return uuids;

}

Track_Ids Mpris2::Tracks() const {

  const QList<QUuid> uuids = TrackListUuids();
  Track_Ids track_ids;
  track_ids.reserve(uuids.count());
  for (const QUuid &uuid : uuids) {
    track_ids << current_track_id(uuid);
  }

  return track_ids;

}

bool Mpris2::CanEditTracks() const { return playlist_manager_->active() != nullptr; }

QUuid Mpris2::GetTrackObjectPathUuid(const QDBusObjectPath &track_object_path) {

  const QString path = track_object_path.path();
  static const QString track_prefix = QLatin1String(kTrackPrefix);
  if (!path.startsWith(track_prefix)) {
    return QUuid();
  }
  QString id_part = path.mid(track_prefix.length());
  if (id_part.isEmpty()) {
    return QUuid();
  }
  return QUuid::fromString(id_part.replace(u'_', u'-'));

}

TrackMetadata Mpris2::GetTracksMetadata(const Track_Ids &tracks) const {

  if (!playlist_manager_->active()) {
    return TrackMetadata();
  }

  TrackMetadata track_metadata;
  track_metadata.reserve(tracks.count());
  for (const QDBusObjectPath &track_object_path : tracks) {
    const QUuid playlist_item_uuid = GetTrackObjectPathUuid(track_object_path);
    if (playlist_item_uuid.isNull()) {
      track_metadata << QVariantMap();
      continue;
    }
    PlaylistItemPtr playlist_item = playlist_manager_->active()->ItemByUuId(playlist_item_uuid);
    if (!playlist_item) {
      track_metadata << QVariantMap();
      continue;
    }
    QVariantMap track_map;
    playlist_item->EffectiveMetadata().ToXesam(track_map);
    track_map.insert(u"mpris:trackid"_s, QVariant::fromValue(track_object_path));
    track_metadata << track_map;
  }

  return track_metadata;

}

void Mpris2::AddTrack(const QString &uri, const QDBusObjectPath &afterTrack, bool setAsCurrent) {

  if (!playlist_manager_->active() || playlist_manager_->active_id() < 0) {
    return;
  }
  int after_track_pos = playlist_manager_->active()->rowCount() - 1;
  const QString path = afterTrack.path();
  if (path == u"/"_s || path == QLatin1String(kNoTrack)) {
    after_track_pos = -1;
  }
  else {
    const QUuid playlist_item_uuid = GetTrackObjectPathUuid(afterTrack);
    if (!playlist_item_uuid.isNull()) {
      after_track_pos = playlist_manager_->active()->IndexByUuId(playlist_item_uuid);
    }
  }
  const int insert_row = after_track_pos + 1;
  playlist_manager_->InsertUrls(playlist_manager_->active_id(), QList<QUrl>() << QUrl(uri), insert_row, setAsCurrent, false, true);

}

void Mpris2::RemoveTrack(const QDBusObjectPath &trackId) {

  if (!playlist_manager_->active()) {
    return;
  }
  const QUuid playlist_item_uuid = GetTrackObjectPathUuid(trackId);
  const PlaylistItemPtr playlist_item = playlist_manager_->active()->ItemByUuId(playlist_item_uuid);
  if (playlist_item) {
    playlist_manager_->active()->RemoveItemWithSignal(playlist_item);
  }

}

void Mpris2::GoTo(const QDBusObjectPath &trackId) {

  if (!playlist_manager_->active()) {
    return;
  }
  const QUuid playlist_item_uuid = GetTrackObjectPathUuid(trackId);
  const int playlist_item_index = playlist_manager_->active()->IndexByUuId(playlist_item_uuid);
  if (playlist_item_index >= 0) {
    // GoTo on the root object only changes the current track; it does not replace the track list.
    // Clients learn of the new current track via the Player Metadata mpris:trackid change.
    player_->PlayAt(playlist_item_index, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Always, false);
  }

}

quint32 Mpris2::PlaylistCount() const {
  return playlist_manager_->GetAllPlaylists().size();
}

QStringList Mpris2::Orderings() const { return QStringList() << u"UserDefined"_s << u"Alphabetical"_s; }

QDBusObjectPath Mpris2::MakePlaylistPath(const int id) const {
  return QDBusObjectPath(QStringLiteral("/org/strawberrymusicplayer/strawberry/PlaylistId/%1").arg(id));
}

MaybePlaylist Mpris2::ActivePlaylist() const {

  // The active playlist is the one being played, not the current one, which is the one shown.
  MaybePlaylist maybe_playlist;
  Playlist *active_playlist = playlist_manager_->active();
  maybe_playlist.valid = active_playlist != nullptr;
  if (!active_playlist) {
    return maybe_playlist;
  }

  maybe_playlist.playlist.id = MakePlaylistPath(active_playlist->id());
  maybe_playlist.playlist.name = playlist_manager_->GetPlaylistName(active_playlist->id());

  return maybe_playlist;

}

void Mpris2::ActivatePlaylist(const QDBusObjectPath &mpris2_playlist_id) {

  const QStringList split_path = mpris2_playlist_id.path().split(u'/');
  if (split_path.isEmpty()) {
    return;
  }
  bool ok = false;
  const int playlist_id = split_path.last().toInt(&ok);
  if (!ok) {
    return;
  }
  if (!playlist_manager_->IsPlaylistOpen(playlist_id)) {
    qLog(Error) << "Playlist isn't opened!";
    return;
  }
  player_->ActivatePlaylist(playlist_id);

  // A changed active playlist replaces the track list when the notification is sent, see ActivePlaylistChanged().
  // When the playlist was already active, starting it can still play a song which is not in the track list, so replace it now.
  if (!active_playlist_notification_pending_) {
    EmitTrackListReplaced();
  }

}

// The playlists are already sorted by ID, which is used for the user defined order.
// The creation, modification and last play date orders are not supported, since these dates are not saved.
MprisPlaylistList Mpris2::GetPlaylists(quint32 index, quint32 max_count, const QString &order, bool reverse_order) {

  const QList<Playlist*> playlists = playlist_manager_->GetAllPlaylists();
  MprisPlaylistList ret;
  ret.reserve(playlists.count());
  for (Playlist *playlist : playlists) {
    MprisPlaylist mpris_playlist;
    mpris_playlist.id = MakePlaylistPath(playlist->id());
    mpris_playlist.name = playlist_manager_->GetPlaylistName(playlist->id());
    ret << mpris_playlist;
  }

  if (order == "Alphabetical"_L1) {
    std::stable_sort(ret.begin(), ret.end(), [](const MprisPlaylist &a, const MprisPlaylist &b) { return QString::localeAwareCompare(a.name.toLower(), b.name.toLower()) < 0; });
  }

  if (reverse_order) {
    std::reverse(ret.begin(), ret.end());
  }

  return ret.mid(index, max_count);

}

void Mpris2::PlaylistChangedSlot(Playlist *playlist) {

  MprisPlaylist mpris_playlist;
  mpris_playlist.id = MakePlaylistPath(playlist->id());
  mpris_playlist.name = playlist_manager_->GetPlaylistName(playlist->id());

  Q_EMIT PlaylistChanged(mpris_playlist);

  // Songs are added, removed or reordered, so songs can be played, or there can be a next or previous song now.
  // This is for all changes, the items added and removed signals are only sent for some, and the queue and album shuffle are updated after the songs are added, so notify when control returns to the event loop.
  if (playlist == playlist_manager_->active()) {
    QueueCapabilitiesNotification();
    QueueTrackListNotification();
  }

}

void Mpris2::PlaylistRenamed(const int id, const QString &new_name) {

  MprisPlaylist mpris_playlist;
  mpris_playlist.id = MakePlaylistPath(id);
  mpris_playlist.name = new_name;

  Q_EMIT PlaylistChanged(mpris_playlist);

  // The name is also part of the active playlist property.
  if (id == playlist_manager_->active_id()) {
    EmitNotification(u"ActivePlaylist"_s, QVariant::fromValue(ActivePlaylist()), u"org.mpris.MediaPlayer2.Playlists"_s);
  }

}

void Mpris2::PlaylistQueueChanged(Playlist *playlist) {

  // A queued song is played next, so the queue decides if there is a next or previous song.
  if (playlist == playlist_manager_->active()) {
    QueueCapabilitiesNotification();
  }

}

// Songs which don't match the search or are skipped are not played, so they decide if there is a next or previous song.
void Mpris2::PlaylistPlayableItemsChanged(Playlist *playlist) {

  if (playlist == playlist_manager_->active()) {
    QueueCapabilitiesNotification();
  }

}

// Dynamic playlists don't use the shuffle and repeat modes.
void Mpris2::PlaylistDynamicModeChanged(Playlist *playlist) {

  if (playlist == playlist_manager_->active()) {
    ShuffleModeChanged();
    RepeatModeChanged();
  }

}

void Mpris2::PlaylistCollectionChanged() {
  EmitNotification(u"PlaylistCount"_s, PlaylistCount(), u"org.mpris.MediaPlayer2.Playlists"_s);
}

void Mpris2::ActivePlaylistChanged(Playlist *playlist) {

  const int playlist_id = playlist ? playlist->id() : -1;
  if (playlist_id == active_playlist_id_) return;
  active_playlist_id_ = playlist_id;

  // The active playlist is changed before the caller selects the song to play in it, and the track list contains the tracks around the current song.
  // So notify when control returns to the event loop, after the song is selected.
  QueueActivePlaylistNotification();

}

void Mpris2::QueueActivePlaylistNotification() {

  // Only once when it's queued again before that.
  if (active_playlist_notification_pending_) return;
  active_playlist_notification_pending_ = true;
  QMetaObject::invokeMethod(this, &Mpris2::EmitActivePlaylistChanged, Qt::QueuedConnection);

}

void Mpris2::EmitActivePlaylistChanged() {

  active_playlist_notification_pending_ = false;

  EmitNotification(u"ActivePlaylist"_s, QVariant::fromValue(ActivePlaylist()), u"org.mpris.MediaPlayer2.Playlists"_s);

  // A dynamic playlist doesn't use the shuffle and repeat modes.
  EmitNotification(u"Shuffle"_s);
  EmitNotification(u"LoopStatus"_s);

  // The track list is the one of the active playlist.
  EmitTrackListReplaced();

  // The songs which can be played, and the next and previous songs are those of the active playlist.
  EmitCapabilities();

}

void Mpris2::QueueCapabilitiesNotification() {

  // Only once when it's queued again before that, like when songs are added in several steps.
  if (capabilities_notification_pending_) return;
  capabilities_notification_pending_ = true;
  QMetaObject::invokeMethod(this, &Mpris2::EmitQueuedCapabilities, Qt::QueuedConnection);

}

void Mpris2::EmitQueuedCapabilities() {

  capabilities_notification_pending_ = false;
  EmitCapabilities();

}

// The track list only has the tracks around the current song, so it also changes with the current song, which is changed after the state of the engine.
void Mpris2::QueueTrackListNotification() {

  // Only once when it's queued again before that, like when songs are added in several steps.
  if (track_list_notification_pending_) return;
  track_list_notification_pending_ = true;
  QMetaObject::invokeMethod(this, &Mpris2::EmitQueuedTrackList, Qt::QueuedConnection);

}

void Mpris2::EmitQueuedTrackList() {

  track_list_notification_pending_ = false;
  if (Tracks() != last_track_ids_) {
    EmitTrackListReplaced();
  }

}

void Mpris2::EmitCapabilities() {

  EmitNotification(u"CanPlay"_s);
  EmitNotification(u"CanPause"_s);
  EmitNotification(u"CanGoNext"_s, CanGoNext());
  EmitNotification(u"CanGoPrevious"_s, CanGoPrevious());
  EmitNotification(u"CanSeek"_s, CanSeek());

}
