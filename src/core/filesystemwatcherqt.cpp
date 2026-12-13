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

#include <QFile>
#include <QFileSystemWatcher>
#include <QSet>
#include <QString>
#include <QStringList>

#include "core/logging.h"
#include "filesystemwatcherqt.h"

FileSystemWatcherQt::FileSystemWatcherQt(QObject *parent) : FileSystemWatcherInterface(parent), watcher_(new QFileSystemWatcher(this)) {

  QObject::connect(watcher_, &QFileSystemWatcher::directoryChanged, this, &FileSystemWatcherQt::PathChanged);

}

void FileSystemWatcherQt::AddPaths(const QStringList &paths) {

  // QFileSystemWatcher fails to add paths which are already watched.
  const QStringList watched_paths = watcher_->directories();
  const QSet<QString> watched_paths_set(watched_paths.constBegin(), watched_paths.constEnd());
  QStringList paths_to_add;
  for (const QString &path : paths) {
    if (!watched_paths_set.contains(path)) paths_to_add << path;
  }
  if (paths_to_add.isEmpty()) return;

  const QStringList paths_failed = watcher_->addPaths(paths_to_add);
  if (!paths_failed.isEmpty()) {
    qLog(Error) << "Failed to add watch for paths" << paths_failed;
  }

}

void FileSystemWatcherQt::AddPath(const QString &path) {

  if (!watcher_->addPath(path)) {
    qLog(Error) << "Failed to add watch for path" << path;
  }

}

void FileSystemWatcherQt::RemovePath(const QString &path) {

  if (!watcher_->removePath(path)) {
    qLog(Error) << "Failed to remove watch for path" << path;
  }

}

void FileSystemWatcherQt::RemovePaths(const QStringList &paths) {

  // Directories which don't exist anymore can't be removed, their watches are already gone.
  QStringList paths_failed = watcher_->removePaths(paths);
  paths_failed.removeIf([](const QString &path) { return !QFile::exists(path); });
  if (!paths_failed.isEmpty()) {
    qLog(Error) << "Failed to remove watch for paths" << paths_failed;
  }

}

void FileSystemWatcherQt::RenewPaths(const QStringList &paths) {

  // QFileSystemWatcher has removed the watches of directories which were deleted already, removing them again would fail.
  const QStringList watched_paths = watcher_->directories();
  const QSet<QString> watched_paths_set(watched_paths.constBegin(), watched_paths.constEnd());
  QStringList paths_to_remove;
  for (const QString &path : paths) {
    if (watched_paths_set.contains(path)) paths_to_remove << path;
  }
  if (!paths_to_remove.isEmpty()) {
    watcher_->removePaths(paths_to_remove);
  }

  AddPaths(paths);

}

void FileSystemWatcherQt::Clear() {

  watcher_->removePaths(watcher_->directories());
  watcher_->removePaths(watcher_->files());

}
