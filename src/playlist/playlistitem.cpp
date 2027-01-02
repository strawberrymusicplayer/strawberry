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

#include <memory>

#include <QUuid>
#include <QColor>

#include "core/sqlquery.h"
#include "core/song.h"

#include "playlistitem.h"
#include "playlistitemsavedata.h"
#include "songplaylistitem.h"
#include "collection/collectionplaylistitem.h"
#include "streaming/streamserviceplaylistitem.h"
#include "radios/radiostreamplaylistitem.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

PlaylistItem::PlaylistItem(const Song::Source source, const QUuid &uuid, const bool signal) : source_(source), uuid_(uuid.isNull() ? QUuid::createUuid() : uuid), uuid_generated_(uuid.isNull()), signal_(signal), should_skip_(false), save_generation_(0) {}

PlaylistItem::~PlaylistItem() = default;

PlaylistItemPtr PlaylistItem::NewFromSource(const Song::Source source, const QUuid &uuid) {

  switch (source) {
    case Song::Source::Collection:
      return make_shared<CollectionPlaylistItem>(source, uuid);
    case Song::Source::Subsonic:
    case Song::Source::Plex:
    case Song::Source::Tidal:
    case Song::Source::Spotify:
    case Song::Source::Qobuz:
    case Song::Source::Jellyfin:
      return make_shared<StreamServicePlaylistItem>(source, uuid);
    case Song::Source::Stream:
    case Song::Source::RadioParadise:
    case Song::Source::SomaFM:
    case Song::Source::RadioBrowser:
      return make_shared<RadioStreamPlaylistItem>(source, uuid);
    case Song::Source::LocalFile:
    case Song::Source::CDDA:
    case Song::Source::Device:
    case Song::Source::Unknown:
      break;
  }

  return make_shared<SongPlaylistItem>(source, uuid);

}

PlaylistItemPtr PlaylistItem::NewFromSong(const Song &song, const bool signal) {

  switch (song.source()) {
    case Song::Source::Collection:
      return make_shared<CollectionPlaylistItem>(song, signal);
    case Song::Source::Subsonic:
    case Song::Source::Plex:
    case Song::Source::Tidal:
    case Song::Source::Spotify:
    case Song::Source::Qobuz:
    case Song::Source::Jellyfin:
      return make_shared<StreamServicePlaylistItem>(song, signal);
    case Song::Source::Stream:
    case Song::Source::RadioParadise:
    case Song::Source::SomaFM:
    case Song::Source::RadioBrowser:
      return make_shared<RadioStreamPlaylistItem>(song, signal);
    case Song::Source::LocalFile:
    case Song::Source::CDDA:
    case Song::Source::Device:
    case Song::Source::Unknown:
      break;
  }

  return make_shared<SongPlaylistItem>(song, signal);

}

// Creates a new item with the same metadata and a new UUID, for inserting into another playlist, or again into the same playlist.
// Items must not be shared between playlists or rows, since the playlist keys them by UUID and pointer.
// Like restoring the item from the database, playlist specific state such as stream metadata, colors and skipping is not copied.
PlaylistItemPtr PlaylistItem::Copy() const {
  return NewFromSong(OriginalMetadata());
}

void PlaylistItem::SetStreamMetadata(const Song &song) {
  stream_song_ = song;
}

// Replaces the metadata of what is playing, for when the original metadata was updated.
// The song of a streaming service only has the stream URL and the file type when they were loaded for playing, so they are kept like the audio properties when they are not in the new metadata.
void PlaylistItem::UpdateStreamMetadata(const Song &song) {

  if (!stream_song_.is_valid()) return;

  const Song old_stream_song = stream_song_;
  stream_song_ = song;

  if (stream_song_.samplerate() <= 0 && old_stream_song.samplerate() > 0) stream_song_.set_samplerate(old_stream_song.samplerate());
  if (stream_song_.bitdepth() <= 0 && old_stream_song.bitdepth() > 0) stream_song_.set_bitdepth(old_stream_song.bitdepth());
  if (stream_song_.bitrate() <= 0 && old_stream_song.bitrate() > 0) stream_song_.set_bitrate(old_stream_song.bitrate());
  if (stream_song_.variable_bitrate() <= 0 && old_stream_song.variable_bitrate() > 0) stream_song_.set_variable_bitrate(old_stream_song.variable_bitrate());

  if ((stream_song_.filetype() == Song::FileType::Unknown || stream_song_.filetype() == Song::FileType::Stream) && old_stream_song.filetype() != Song::FileType::Unknown) {
    stream_song_.set_filetype(old_stream_song.filetype());
  }

  // The stream URL is for the URL it was loaded for.
  if (stream_song_.stream_url().isEmpty() && stream_song_.url() == old_stream_song.url()) {
    stream_song_.set_stream_url(old_stream_song.stream_url());
  }

}

void PlaylistItem::ClearStreamMetadata() {
  stream_song_ = Song();
}

// Must be called on the thread that owns this item; see PlaylistItemSaveData.
PlaylistItemSaveData PlaylistItem::CreateSaveData() const {

  PlaylistItemSaveData save_data;
  save_data.source = source_;
  save_data.uuid = uuid_;
  save_data.collection_id = DatabaseValue(DatabaseColumn::CollectionId);
  save_data.song = DatabaseSongMetadata();

  return save_data;

}

void PlaylistItem::SetBackgroundColor(short priority, const QColor &color) {
  background_colors_[priority] = color;
}

bool PlaylistItem::HasBackgroundColor(short priority) const {
  return background_colors_.contains(priority);
}

void PlaylistItem::RemoveBackgroundColor(short priority) {
  background_colors_.remove(priority);
}

QColor PlaylistItem::GetCurrentBackgroundColor() const {

  if (background_colors_.isEmpty()) {
    return QColor();
  }

  QList<short> background_colors_keys = background_colors_.keys();
  return background_colors_[background_colors_keys.last()];

}

bool PlaylistItem::HasCurrentBackgroundColor() const {
  return !background_colors_.isEmpty();
}

void PlaylistItem::SetForegroundColor(const short priority, const QColor &color) {
  foreground_colors_[priority] = color;
}

bool PlaylistItem::HasForegroundColor(const short priority) const {
  return foreground_colors_.contains(priority);
}

void PlaylistItem::RemoveForegroundColor(const short priority) {
  foreground_colors_.remove(priority);
}

QColor PlaylistItem::GetCurrentForegroundColor() const {

  if (foreground_colors_.isEmpty()) return QColor();

  QList<short> foreground_colors_keys = foreground_colors_.keys();
  return foreground_colors_[foreground_colors_keys.last()];

}

bool PlaylistItem::HasCurrentForegroundColor() const {
  return !foreground_colors_.isEmpty();
}

void PlaylistItem::SetShouldSkip(const bool should_skip) { should_skip_ = should_skip; }

bool PlaylistItem::GetShouldSkip() const { return should_skip_; }
