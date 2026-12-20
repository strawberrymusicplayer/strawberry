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
#include "playlistundocommandmoveitems.h"

namespace {

// Returns true if the rows are dropped where they already are.
bool RowsStayInPlace(const QList<int> &source_rows, const int pos, const int count) {

  const int first = source_rows.first();
  const int last = source_rows.last();
  if (last - first + 1 != static_cast<int>(source_rows.count())) return false;

  return pos < 0 ? last == count - 1 : pos >= first && pos <= last + 1;

}

}  // namespace

PlaylistUndoCommandMoveItems::PlaylistUndoCommandMoveItems(Playlist *playlist, const QList<int> &source_rows, const int pos)
    : PlaylistUndoCommandBase(playlist),
      source_rows_(source_rows),
      pos_(pos),
      clear_sort_state_(playlist->is_sorted() && !RowsStayInPlace(source_rows, pos, playlist->rowCount())),
      old_column_(playlist->sort_column()),
      old_sort_order_(playlist->sort_order()) {

  setText(QObject::tr("move %n songs", "", static_cast<int>(source_rows.count())));

}

void PlaylistUndoCommandMoveItems::redo() {

  playlist_->MoveItemsWithoutUndo(source_rows_, pos_);

  // The playlist is not sorted anymore, otherwise auto-sort would move the songs back when songs are added.
  if (clear_sort_state_) playlist_->SetSortState(false, old_column_, old_sort_order_);

}

void PlaylistUndoCommandMoveItems::undo() {

  playlist_->MoveItemsWithoutUndo(pos_, source_rows_);

  if (clear_sort_state_) playlist_->SetSortState(true, old_column_, old_sort_order_);

}
