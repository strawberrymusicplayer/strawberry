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

#ifndef FILEWRITEGUARD_H
#define FILEWRITEGUARD_H

#include "config.h"

#include <QtGlobal>
#include <QString>
#include <QTemporaryFile>

class FileWriteGuard {

  friend class FileWriteGuardTest;

 public:
  explicit FileWriteGuard(const QString &filename);

  bool active() const { return active_; }

  bool Init();

  const QString &working_filename() const { return working_filename_; }

  bool Commit();

 private:
  static QString ResolveLink(const QString &filename);

#ifdef HAVE_GIO
  static QString ResolveLinkWithGIO(const QString &filename);
#endif

  QString filename_;
  QString working_filename_;
  bool active_;
  QTemporaryFile temp_file_;

  Q_DISABLE_COPY(FileWriteGuard)
};

#endif  // FILEWRITEGUARD_H
