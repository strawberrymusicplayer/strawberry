/*
 * Strawberry Music Player
 * Copyright 2020-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QObject>

#include "playlist.h"
#include "playlistundocommandshuffleitems.h"

PlaylistUndoCommandShuffleItems::PlaylistUndoCommandShuffleItems(Playlist *playlist, const PlaylistItemPtrList &new_items)
    : PlaylistUndoCommandReOrderItems(playlist, new_items),
      old_is_sorted_(playlist->is_sorted()),
      old_column_(playlist->sort_column()),
      old_sort_order_(playlist->sort_order()) {

  setText(QObject::tr("shuffle songs"));

}

void PlaylistUndoCommandShuffleItems::undo() {

  PlaylistUndoCommandReOrderItems::undo();

  if (old_is_sorted_) playlist_->SetSortState(true, old_column_, old_sort_order_);

}

void PlaylistUndoCommandShuffleItems::redo() {

  PlaylistUndoCommandReOrderItems::redo();

  // The playlist is not sorted anymore, otherwise auto-sort would undo the shuffle when songs are added.
  if (old_is_sorted_) playlist_->SetSortState(false, old_column_, old_sort_order_);

}
