/*
 * Strawberry Music Player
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

#ifndef TAGCOMPLETER_H
#define TAGCOMPLETER_H

#include "config.h"

#include <QCompleter>
#include <QString>
#include <QStringList>

#include "includes/shared_ptr.h"
#include "playlist.h"

class QLineEdit;
class CollectionBackend;

class TagCompleter : public QCompleter {
  Q_OBJECT

 public:
  explicit TagCompleter(SharedPtr<CollectionBackend> backend, const Playlist::Column column, QLineEdit *editor);

  static QStringList Values(SharedPtr<CollectionBackend> backend, const Playlist::Column column);

 private:
  static QString DatabaseColumn(const Playlist::Column column);
  void ValuesReady(const QStringList &values);

 private:
  QLineEdit *editor_;
};

#endif  // TAGCOMPLETER_H
