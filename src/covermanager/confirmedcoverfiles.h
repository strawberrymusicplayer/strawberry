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

#ifndef CONFIRMEDCOVERFILES_H
#define CONFIRMEDCOVERFILES_H

#include <QMap>
#include <QByteArray>
#include <QString>
#include <QStringList>

class ConfirmedCoverFiles {
 public:
  ConfirmedCoverFiles() = default;
  explicit ConfirmedCoverFiles(const QStringList &filenames);

  bool contains(const QString &filename) const;

  bool contains(const QString &filename, const QByteArray &content_hash) const;

  static QByteArray ContentHash(const QString &filename);

 private:

  QMap<QString, QByteArray> files_;
};

#endif  // CONFIRMEDCOVERFILES_H
