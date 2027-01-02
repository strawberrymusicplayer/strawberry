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

#include <algorithm>
#include <numeric>

#include <QObject>
#include <QHash>
#include <QList>

#include "playlist.h"
#include "playlistundocommandremoveitems.h"

namespace {

QList<int> ConsecutiveRows(const int pos, const int count) {

  QList<int> rows(std::max(count, 0));
  std::iota(rows.begin(), rows.end(), pos);
  return rows;

}

}  // namespace

PlaylistUndoCommandRemoveItems::PlaylistUndoCommandRemoveItems(Playlist *playlist, PlaylistItemPtrList input_items, const int pos, const int count) : PlaylistUndoCommandRemoveItems(playlist, input_items, ConsecutiveRows(pos, count)) {}

// The rows are in ascending order, they don't need to be consecutive.
PlaylistUndoCommandRemoveItems::PlaylistUndoCommandRemoveItems(Playlist *playlist, PlaylistItemPtrList input_items, const QList<int> &rows) : PlaylistUndoCommandBase(playlist), input_items_(input_items), rows_(rows) {

  setText(QObject::tr("remove %n songs", "", static_cast<int>(rows.count())));

}

void PlaylistUndoCommandRemoveItems::redo() {

  items_ = playlist_->RemoveRowsWithoutUndo(rows_, input_items_);

}

void PlaylistUndoCommandRemoveItems::undo() {

  playlist_->InsertRowsWithoutUndo(rows_, items_);

}

// Items can be removed while they are loading, replaces the old items with the new (completely loaded) items.
void PlaylistUndoCommandRemoveItems::ReplaceItems(const QHash<const PlaylistItem*, PlaylistItemPtr> &replacements) {

  for (PlaylistItemPtr &item : items_) {
    const QHash<const PlaylistItem*, PlaylistItemPtr>::const_iterator it = replacements.constFind(&*item);
    if (it != replacements.constEnd()) {
      item = it.value();
    }
  }

}
