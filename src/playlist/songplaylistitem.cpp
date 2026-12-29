/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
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

#include <QUuid>
#include <QUrl>

#include "core/song.h"
#include "core/sqlrow.h"
#include "playlistitem.h"
#include "songplaylistitem.h"

SongPlaylistItem::SongPlaylistItem(const Song::Source source, const QUuid &uuid) : PlaylistItem(source, uuid) {}
SongPlaylistItem::SongPlaylistItem(const Song &song, const bool signal) : PlaylistItem(song.source(), QUuid(), signal), song_(song) {}

// Restores a stream- or file-related playlist item using query row.
// If it's a file related playlist item, this will restore its CUE attributes (if any) but won't parse the CUE!
bool SongPlaylistItem::InitFromQuery(const SqlRow &query) {

  song_.InitFromQuery(query, false, static_cast<int>(Song::kRowIdColumns.count()));

  // The tracks of CUE sheets could be saved with the song from the collection in earlier versions.
  // The ID is the row in the saved playlist, not in the collection, so it would be used for another song in the collection.
  if (song_.is_linked_collection_song() && !Song::IsLinkedCollectionSource(source_)) {
    song_.set_source(source_);
    song_.set_id(-1);
    song_.set_directory_id(-1);
  }

  return true;

}

void SongPlaylistItem::SetArtManual(const QUrl &cover_url) {

  song_.set_art_manual(cover_url);
  if (HasStreamMetadata()) stream_song_.set_art_manual(cover_url);

}
