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

#include <QObject>
#include <QSortFilterProxyModel>
#include <QMimeData>
#include <QModelIndexList>

#include "utilities/modelutils.h"
#include "treesortfilterproxymodel.h"

TreeSortFilterProxyModel::TreeSortFilterProxyModel(QObject *parent) : QSortFilterProxyModel(parent) {}

// The source model doesn't know the order the items are shown in, so the indexes are sorted before they're mapped to it.
QMimeData *TreeSortFilterProxyModel::mimeData(const QModelIndexList &indexes) const {

  return QSortFilterProxyModel::mimeData(Utilities::IndexesInTreeOrder(indexes));

}
