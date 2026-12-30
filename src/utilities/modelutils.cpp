/*
 * Strawberry Music Player
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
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
#include <utility>

#include <QList>
#include <QModelIndex>
#include <QModelIndexList>

#include "modelutils.h"

namespace Utilities {

// The selected indexes are in the order they were selected, and when an expanded item is in the selection, the items below it are before the items above it.
QModelIndexList IndexesInTreeOrder(const QModelIndexList &indexes) {

  // The rows from the top level down to each index, an item is sorted before the items below it.
  QList<std::pair<QList<int>, QModelIndex>> indexes_with_rows;
  indexes_with_rows.reserve(indexes.count());
  for (const QModelIndex &idx : indexes) {
    QList<int> rows;
    for (QModelIndex item_index = idx; item_index.isValid(); item_index = item_index.parent()) {
      rows.prepend(item_index.row());
    }
    indexes_with_rows << std::make_pair(rows, idx);
  }

  std::stable_sort(indexes_with_rows.begin(), indexes_with_rows.end(), [](const std::pair<QList<int>, QModelIndex> &a, const std::pair<QList<int>, QModelIndex> &b) { return a.first < b.first; });

  QModelIndexList sorted_indexes;
  sorted_indexes.reserve(indexes.count());
  for (const std::pair<QList<int>, QModelIndex> &index_with_rows : std::as_const(indexes_with_rows)) {
    sorted_indexes << index_with_rows.second;
  }

  return sorted_indexes;

}

}  // namespace Utilities
