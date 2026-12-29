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

#ifndef FILESYSTEMWATCHERWIN_H
#define FILESYSTEMWATCHERWIN_H

#include <QList>
#include <QMap>
#include <QMutex>
#include <QString>
#include <QStringList>

#include "includes/shared_ptr.h"
#include "filesystemwatcherinterface.h"

class FileSystemWatcherWinThread;

class FileSystemWatcherWin : public FileSystemWatcherInterface {
  Q_OBJECT

 public:
  explicit FileSystemWatcherWin(QObject *parent = nullptr);
  ~FileSystemWatcherWin() override;

  void AddPaths(const QStringList &paths) override;
  void RemovePaths(const QStringList &paths) override;
  void AddPath(const QString &path) override;
  void RemovePath(const QString &path) override;
  void Clear() override;

 private Q_SLOTS:
  // A worker dropped a single watch (directory removed); forget the path so it can be re-added.
  void WatchDropped(const QString &path);
  // A worker thread terminated (e.g. an unrecoverable wait failure):
  // Forget all its watches and discard the thread, so its paths can be re-added and its slot isn't picked for new watches.
  void ThreadFinished();

 private:
  // A volume with watched directories, with a notification for when it's ejected.
  // An open change notification handle prevents the volume from being ejected, so the handles of its directories are closed when Windows asks for it.
  struct Volume;
  using VolumePtr = SharedPtr<Volume>;

  // Returns the volume of the path, which is registered for notifications when it's a new one, or null when the path isn't on a local volume.
  VolumePtr GetVolume(const QString &native_path);
  // Closes the handles of the directories on the volume, which are kept so they can be watched again, called from the thread of the notification.
  void ReleaseVolume(Volume *volume);
  // Watches the directories on the volume again, when it's not ejected after all.
  void RestoreVolume(const QString &volume_name);
  // Unregisters the notification for a volume which is gone.
  void RemoveVolume(const QString &volume_name);
  // Stops watching the paths, the mutex must be locked.
  void RemoveKeys(const QStringList &keys);
  // Discards the thread if it doesn't watch anything, the mutex must be locked.
  void RemoveThreadIfEmpty(FileSystemWatcherWinThread *thread);

  // Only used from the thread of this object.
  QMap<QString, VolumePtr> volumes_;

  // Protects everything below, and the state of the volumes, since the device notifications are received in other threads.
  // It's not locked while registering or unregistering a notification, unregistering waits for the notifications in progress, which lock it.
  QMutex mutex_;
  QList<FileSystemWatcherWinThread*> threads_;
  QMap<QString, FileSystemWatcherWinThread*> thread_from_path_;
  QMap<QString, QString> original_path_from_key_;
  QMap<QString, VolumePtr> volume_from_key_;
};

#endif  // FILESYSTEMWATCHERWIN_H
