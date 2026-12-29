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

#ifndef FILESYSTEMWATCHERWINTHREAD_H
#define FILESYSTEMWATCHERWINTHREAD_H

#include <windows.h>

#include <QThread>
#include <QMutex>
#include <QWaitCondition>
#include <QList>
#include <QMap>
#include <QString>

class FileSystemWatcherWinThread : public QThread {
  Q_OBJECT

 public:
  explicit FileSystemWatcherWinThread();
  ~FileSystemWatcherWinThread() override;

  bool AddPath(const QString &path, HANDLE handle);
  bool RemovePath(const QString &path);
  bool IsEmpty();
  void WaitForClosedHandles();
  void Stop();

 Q_SIGNALS:
  void PathChanged(const QString &path);
  void WatchDropped(const QString &path);

 protected:
  void run() override;

 private:
  void ClosePending();

  QMutex mutex_;
  QWaitCondition handles_closed_;
  QList<HANDLE> handles_;
  QMap<QString, HANDLE> handle_from_path_;
  QMap<HANDLE, QString> path_from_handle_;
  QList<HANDLE> pending_close_;
  int msg_;
};

#endif  // FILESYSTEMWATCHERWINTHREAD_H
