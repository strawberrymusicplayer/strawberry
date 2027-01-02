/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef TREESORTFILTERPROXYMODEL_H
#define TREESORTFILTERPROXYMODEL_H

#include <QSortFilterProxyModel>
#include <QModelIndexList>

class QObject;
class QMimeData;

class TreeSortFilterProxyModel : public QSortFilterProxyModel {
  Q_OBJECT

 public:
  explicit TreeSortFilterProxyModel(QObject *parent = nullptr);

  QMimeData *mimeData(const QModelIndexList &indexes) const override;
};

#endif  // TREESORTFILTERPROXYMODEL_H
