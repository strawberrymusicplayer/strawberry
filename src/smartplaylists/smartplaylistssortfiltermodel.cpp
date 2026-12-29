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

#include "config.h"

#include <QSortFilterProxyModel>
#include <QCollator>
#include <QModelIndex>

#include "smartplaylistssortfiltermodel.h"

SmartPlaylistsSortFilterModel::SmartPlaylistsSortFilterModel(QObject *parent) : QSortFilterProxyModel(parent) {

  collator_.setCaseSensitivity(Qt::CaseInsensitive);

}

bool SmartPlaylistsSortFilterModel::lessThan(const QModelIndex &source_left, const QModelIndex &source_right) const {

  // Smart playlists with the same name stay in the order of the model, since the sorting is stable.
  return collator_.compare(source_left.data().toString(), source_right.data().toString()) < 0;

}
