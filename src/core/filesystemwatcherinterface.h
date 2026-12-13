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

#ifndef FILESYSTEMWATCHERINTERFACE_H
#define FILESYSTEMWATCHERINTERFACE_H

#include <QObject>
#include <QString>
#include <QStringList>

class FileSystemWatcherInterface : public QObject {
  Q_OBJECT

 public:
  explicit FileSystemWatcherInterface(QObject *parent = nullptr);

  virtual void AddPaths(const QStringList &paths) = 0;
  virtual void RemovePaths(const QStringList &paths) = 0;
  virtual void AddPath(const QString &path) = 0;
  virtual void RemovePath(const QString &path) = 0;
  virtual void Clear() = 0;

  // Watches the paths again, also when they're watched already, since the directory at a path can have been moved away and replaced, then the watch is still for the directory which was moved.
  // Removes the watches and adds them again, unless the file system watcher does this itself when a path is added again.
  virtual void RenewPaths(const QStringList &paths);

 Q_SIGNALS:
  void PathChanged(const QString &path);
  // Emitted when changes were lost, because there were too many at once, the watched paths need to be scanned to find them.
  void Overflow();
};

#endif  // FILESYSTEMWATCHERINTERFACE_H
