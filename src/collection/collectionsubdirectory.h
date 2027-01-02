/*
 * Strawberry Music Player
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

#ifndef COLLECTIONSUBDIRECTORY_H
#define COLLECTIONSUBDIRECTORY_H

#include <QMetaType>
#include <QList>
#include <QString>

class CollectionSubdirectory {
 public:
  explicit CollectionSubdirectory();

  int directory_id;
  QString path;
  qint64 mtime;
};
Q_DECLARE_METATYPE(CollectionSubdirectory)

using CollectionSubdirectoryList = QList<CollectionSubdirectory>;
Q_DECLARE_METATYPE(CollectionSubdirectoryList)

#endif  // COLLECTIONSUBDIRECTORY_H
