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

#ifndef TAGGERFILELOCKS_H
#define TAGGERFILELOCKS_H

#include <QtGlobal>
#include <QList>
#include <QHash>
#include <QMutex>
#include <QReadWriteLock>
#include <QString>
#include <QStringList>

#include "includes/shared_ptr.h"

class TaggerFileLocks {
 public:
  TaggerFileLocks() = default;

  enum class Mode {
    Read,
    Write,
  };

  class Locker {
   public:
    explicit Locker(TaggerFileLocks *file_locks, const QString &filename, const Mode mode);
    ~Locker();

   private:
    Q_DISABLE_COPY_MOVE(Locker)

    void Lock(const Mode mode);
    void Unlock();

    TaggerFileLocks *file_locks_;
    QStringList keys_;
    QList<SharedPtr<QReadWriteLock>> locks_;
  };

  qsizetype count() const;

 private:
  Q_DISABLE_COPY_MOVE(TaggerFileLocks)

  static QStringList Keys(const QString &filename);

  struct FileLock {
    SharedPtr<QReadWriteLock> lock;
    int users = 0;
  };

  mutable QMutex mutex_;
  QHash<QString, FileLock> locks_;
};

#endif  // TAGGERFILELOCKS_H
