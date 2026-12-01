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

#ifndef SMARTPLAYLISTSSORTFILTERMODEL_H
#define SMARTPLAYLISTSSORTFILTERMODEL_H

#include "config.h"

#include <QSortFilterProxyModel>
#include <QCollator>

class QModelIndex;

// Sorts the smart playlists alphabetically for the language, ignoring case.
// QSortFilterProxyModel ignores the sort case sensitivity when sorting locale aware in older Qt versions, so the collator is used instead.
class SmartPlaylistsSortFilterModel : public QSortFilterProxyModel {
  Q_OBJECT

 public:
  explicit SmartPlaylistsSortFilterModel(QObject *parent = nullptr);

 protected:
  bool lessThan(const QModelIndex &source_left, const QModelIndex &source_right) const override;

 private:
  QCollator collator_;
};

#endif  // SMARTPLAYLISTSSORTFILTERMODEL_H
