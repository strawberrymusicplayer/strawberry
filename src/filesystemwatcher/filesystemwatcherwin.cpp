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

#include <windows.h>
#include <fileapi.h>
#include <cfgmgr32.h>

#include <iterator>
#include <utility>
#include <vector>

#include <QList>
#include <QMap>
#include <QMetaObject>
#include <QMutexLocker>
#include <QString>
#include <QStringList>
#include <QDir>
#include <QFileInfo>

#include "includes/shared_ptr.h"
#include "utilities/fileutils.h"
#include "core/logging.h"
#include "filesystemwatcherwin.h"
#include "filesystemwatcherwinthread.h"

using namespace Qt::StringLiterals;
using std::make_shared;

namespace {

constexpr DWORD kFileNotifyChangeFlags = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;

// Defined here instead of through ioevent.h, which needs initguid.h to be included first.
constexpr GUID kGuidIoVolumeLock = { 0x50708874L, 0xC9AF, 0x11D1, { 0x8F, 0xEF, 0x00, 0xA0, 0xC9, 0xA0, 0x6D, 0x32 } };
constexpr GUID kGuidIoVolumeLockFailed = { 0xAE2EED10L, 0x0BA8, 0x11D2, { 0x8F, 0xFB, 0x00, 0xA0, 0xC9, 0xA0, 0x6D, 0x32 } };
constexpr GUID kGuidIoVolumeUnlock = { 0x9A8C3D68L, 0xD0CB, 0x11D1, { 0x8F, 0xEF, 0x00, 0xA0, 0xC9, 0xA0, 0x6D, 0x32 } };

// Collapses spelling differences (separators, redundant elements, trailing slash and case) so the same directory is only ever watched once on Windows' case-insensitive filesystem.
// Used purely as an internal lookup key; the original path is what gets reported back through PathChanged().
QString CleanNativePath(const QString &path) {

  QString native_path = QDir::toNativeSeparators(QDir::cleanPath(path));
  if (!native_path.endsWith('\\'_L1)) {
    native_path.append('\\'_L1);
  }

  return native_path.toCaseFolded();

}

// Returns the name of the volume the path is on, like "\\\\?\\Volume{GUID}\\", which is also found for a volume mounted in a directory, or an empty string when it's not a local volume.
QString VolumeName(const QString &native_path) {

  // The mount point is a part of the path, with a backslash at the end.
  std::vector<wchar_t> mount_point(static_cast<size_t>(native_path.size()) + MAX_PATH);
  if (!GetVolumePathNameW(reinterpret_cast<const wchar_t*>(native_path.utf16()), mount_point.data(), static_cast<DWORD>(mount_point.size()))) {
    return QString();
  }

  // The mount point has the long path prefix of the path, which isn't needed for a drive letter or a directory on it.
  QString mount_point_path = QString::fromWCharArray(mount_point.data());
  if (mount_point_path.startsWith("\\\\?\\"_L1) && mount_point_path.size() > 5 && mount_point_path.at(5) == u':') {
    mount_point_path.remove(0, 4);
  }

  // The documented size of the longest volume name.
  wchar_t volume_name[50] {};
  if (!GetVolumeNameForVolumeMountPointW(reinterpret_cast<const wchar_t*>(mount_point_path.utf16()), volume_name, static_cast<DWORD>(std::size(volume_name)))) {
    return QString();
  }

  return QString::fromWCharArray(volume_name);

}

}  // namespace

struct FileSystemWatcherWin::Volume {

  Volume(FileSystemWatcherWin *_watcher, const QString &_name) : watcher(_watcher), name(_name), notification(nullptr), locked(false), removing(false) {}

  bool IsReleased() const { return locked || removing; }

  static DWORD CALLBACK NotificationCallback(HCMNOTIFICATION notification, PVOID context, CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA event_data, DWORD event_data_size);

  FileSystemWatcherWin *const watcher;
  const QString name;
  HCMNOTIFICATION notification;
  // Another process locks the volume, like Explorer does before ejecting a USB flash drive.
  bool locked;
  // The device is about to be removed, like with "Safely Remove Hardware".
  bool removing;
  // The directories to watch again when the volume isn't ejected, by their keys.
  QMap<QString, QString> released_paths;

};

// Called from another thread, the handles must be closed before this returns, so it doesn't wait for the thread of the watcher, which can be busy scanning.
DWORD CALLBACK FileSystemWatcherWin::Volume::NotificationCallback(HCMNOTIFICATION notification, PVOID context, CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA event_data, DWORD event_data_size) {

  Q_UNUSED(notification)
  Q_UNUSED(event_data_size)

  Volume *volume = static_cast<Volume*>(context);
  FileSystemWatcherWin *watcher = volume->watcher;
  const QString name = volume->name;

  bool restore = false;
  switch (action) {
    case CM_NOTIFY_ACTION_DEVICEQUERYREMOVE:{
      {
        QMutexLocker locker(&watcher->mutex_);
        volume->removing = true;
      }
      watcher->ReleaseVolume(volume);
      break;
    }
    case CM_NOTIFY_ACTION_DEVICEQUERYREMOVEFAILED:{
      QMutexLocker locker(&watcher->mutex_);
      volume->removing = false;
      restore = true;
      break;
    }
    case CM_NOTIFY_ACTION_DEVICEREMOVECOMPLETE:
      // The notification can't be unregistered from its own callback.
      QMetaObject::invokeMethod(watcher, [watcher, name]() { watcher->RemoveVolume(name); }, Qt::QueuedConnection);
      break;
    case CM_NOTIFY_ACTION_DEVICECUSTOMEVENT:{
      const GUID &event_guid = event_data->u.DeviceHandle.EventGuid;
      if (IsEqualGUID(event_guid, kGuidIoVolumeLock)) {
        {
          QMutexLocker locker(&watcher->mutex_);
          volume->locked = true;
        }
        watcher->ReleaseVolume(volume);
      }
      else if (IsEqualGUID(event_guid, kGuidIoVolumeLockFailed) || IsEqualGUID(event_guid, kGuidIoVolumeUnlock)) {
        QMutexLocker locker(&watcher->mutex_);
        volume->locked = false;
        restore = true;
      }
      break;
    }
    default:
      break;
  }

  if (restore) {
    QMetaObject::invokeMethod(watcher, [watcher, name]() { watcher->RestoreVolume(name); }, Qt::QueuedConnection);
  }

  return ERROR_SUCCESS;

}

FileSystemWatcherWin::FileSystemWatcherWin(QObject *parent) : FileSystemWatcherInterface(parent) {}

FileSystemWatcherWin::~FileSystemWatcherWin() {

  // Waits for the notifications in progress, so they're not using the threads below.
  const QStringList volume_names = volumes_.keys();
  for (const QString &volume_name : volume_names) {
    RemoveVolume(volume_name);
  }

  for (FileSystemWatcherWinThread *thread : std::as_const(threads_)) {
    QObject::disconnect(thread, nullptr, this, nullptr);
    thread->Stop();
  }
  for (FileSystemWatcherWinThread *thread : std::as_const(threads_)) {
    thread->wait();
  }
  qDeleteAll(threads_);

}

// Returns the volume of the path, which is registered for notifications when it's a new one, or null when the path isn't on a local volume.
FileSystemWatcherWin::VolumePtr FileSystemWatcherWin::GetVolume(const QString &native_path) {

  const QString volume_name = VolumeName(native_path);
  if (volume_name.isEmpty()) return VolumePtr();

  if (volumes_.contains(volume_name)) return volumes_.value(volume_name);

  VolumePtr volume = make_shared<Volume>(this, volume_name);
  // Also added when registering fails, so it's not tried again for each directory.
  volumes_.insert(volume_name, volume);

  // Without the backslash at the end it's the volume, not its root directory.
  const QString device_name = volume_name.chopped(1);
  const HANDLE handle = CreateFileW(reinterpret_cast<const wchar_t*>(device_name.utf16()), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    qLog(Warning) << "Failed to open volume" << volume_name << "error" << GetLastError();
    return volume;
  }

  CM_NOTIFY_FILTER filter{};
  filter.cbSize = sizeof(filter);
  filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE;
  filter.u.DeviceHandle.hTarget = handle;
  const CONFIGRET result = CM_Register_Notification(&filter, &*volume, &Volume::NotificationCallback, &volume->notification);
  if (result != CR_SUCCESS) {
    qLog(Warning) << "Failed to register for notifications of volume" << volume_name << "error" << result;
    volume->notification = nullptr;
  }

  // The notifications are still received when the handle is closed, Qt does the same, an open handle would prevent the volume from being ejected.
  CloseHandle(handle);

  return volume;

}

// Closes the handles of the directories on the volume, which are kept so they can be watched again, called from the thread of the notification.
void FileSystemWatcherWin::ReleaseVolume(Volume *volume) {

  QMutexLocker locker(&mutex_);

  QStringList keys;
  for (QMap<QString, VolumePtr>::const_iterator it = volume_from_key_.constBegin(); it != volume_from_key_.constEnd(); ++it) {
    if (&*it.value() == volume) {
      keys << it.key();
      volume->released_paths.insert(it.key(), original_path_from_key_.value(it.key()));
    }
  }
  if (keys.isEmpty()) return;

  qLog(Debug) << "Volume" << volume->name << "is about to be ejected, releasing" << keys.count() << "watched directories";

  RemoveKeys(keys);
  for (FileSystemWatcherWinThread *thread : std::as_const(threads_)) {
    thread->WaitForClosedHandles();
  }

}

// Watches the directories on the volume again, when it's not ejected after all.
void FileSystemWatcherWin::RestoreVolume(const QString &volume_name) {

  const VolumePtr volume = volumes_.value(volume_name);
  if (!volume) return;

  QStringList paths;
  {
    QMutexLocker locker(&mutex_);
    // It can be locked or ejected again since the notification was received.
    if (volume->IsReleased()) return;
    paths = std::exchange(volume->released_paths, QMap<QString, QString>()).values();
  }

  // The directories are gone when only the media was ejected.
  paths.removeIf([](const QString &path) { return !QFileInfo::exists(path); });
  AddPaths(paths);

}

// Unregisters the notification for a volume which is gone.
void FileSystemWatcherWin::RemoveVolume(const QString &volume_name) {

  const VolumePtr volume = volumes_.take(volume_name);
  if (!volume) return;

  if (volume->notification) {
    CM_Unregister_Notification(volume->notification);
  }

  QMutexLocker locker(&mutex_);
  volume_from_key_.removeIf([&volume](const std::pair<const QString&, VolumePtr&> &item) { return item.second == volume; });

}

void FileSystemWatcherWin::AddPaths(const QStringList &paths) {

  for (const QString &path : paths) {

    const QString key = CleanNativePath(path);
    {
      QMutexLocker locker(&mutex_);
      if (thread_from_path_.contains(key)) {
        continue;
      }
    }

    // With the long path prefix, otherwise a directory with a path longer than MAX_PATH could not be watched.
    QString native_path = Utilities::LongNativePath(path);
    if (!native_path.endsWith('\\'_L1)) {
      native_path.append('\\'_L1);
    }

    const VolumePtr volume = GetVolume(native_path);

    QMutexLocker locker(&mutex_);

    // A new handle would prevent the volume from being ejected, it's watched when the volume isn't ejected after all.
    if (volume && volume->IsReleased()) {
      volume->released_paths.insert(key, path);
      continue;
    }

    const HANDLE handle = FindFirstChangeNotification(reinterpret_cast<const wchar_t*>(native_path.utf16()), FALSE, kFileNotifyChangeFlags);
    if (handle == INVALID_HANDLE_VALUE || handle == nullptr) {
      qLog(Error) << "Failed to add watch for path" << path << "error" << GetLastError();
      continue;
    }

    // Find a running thread with spare capacity, otherwise start a new one. A thread that has stopped (but isn't cleaned up yet) is skipped, otherwise the watch would never be serviced.
    FileSystemWatcherWinThread *chosen_thread = nullptr;
    for (FileSystemWatcherWinThread *thread : std::as_const(threads_)) {
      if (thread->isRunning() && thread->AddPath(path, handle)) {
        chosen_thread = thread;
        break;
      }
    }
    if (!chosen_thread) {
      chosen_thread = new FileSystemWatcherWinThread;
      QObject::connect(chosen_thread, &FileSystemWatcherWinThread::PathChanged, this, &FileSystemWatcherWin::PathChanged);
      QObject::connect(chosen_thread, &FileSystemWatcherWinThread::WatchDropped, this, &FileSystemWatcherWin::WatchDropped);
      QObject::connect(chosen_thread, &QThread::finished, this, &FileSystemWatcherWin::ThreadFinished);
      if (!chosen_thread->AddPath(path, handle)) {
        qLog(Error) << "Failed to assign watch for path" << path;
        FindCloseChangeNotification(handle);
        delete chosen_thread;
        continue;
      }
      chosen_thread->start();
      threads_.append(chosen_thread);
    }

    thread_from_path_.insert(key, chosen_thread);
    original_path_from_key_.insert(key, path);
    if (volume) {
      volume_from_key_.insert(key, volume);
    }
  }

}

void FileSystemWatcherWin::AddPath(const QString &path) {

  AddPaths(QStringList() << path);

}

void FileSystemWatcherWin::RemovePaths(const QStringList &paths) {

  QStringList keys;
  keys.reserve(paths.count());
  for (const QString &path : paths) {
    keys << CleanNativePath(path);
  }

  QMutexLocker locker(&mutex_);

  for (const VolumePtr &volume : std::as_const(volumes_)) {
    for (const QString &key : std::as_const(keys)) {
      volume->released_paths.remove(key);
    }
  }

  RemoveKeys(keys);

}

void FileSystemWatcherWin::RemovePath(const QString &path) {

  RemovePaths(QStringList() << path);

}

// Stops watching the paths, the mutex must be locked.
void FileSystemWatcherWin::RemoveKeys(const QStringList &keys) {

  for (const QString &key : keys) {

    FileSystemWatcherWinThread *thread = thread_from_path_.take(key);
    if (!thread) {
      continue;
    }

    volume_from_key_.remove(key);

    // Pass the exact path the worker was given in AddPath() so its own bookkeeping matches.
    thread->RemovePath(original_path_from_key_.take(key));

    RemoveThreadIfEmpty(thread);

  }

}

// Discards the thread if it doesn't watch anything, the mutex must be locked.
void FileSystemWatcherWin::RemoveThreadIfEmpty(FileSystemWatcherWinThread *thread) {

  if (!thread->IsEmpty()) return;

  // Disconnect before tearing down so the finished()/WatchDropped() slots can't fire for a thread we're about to delete.
  QObject::disconnect(thread, nullptr, this, nullptr);
  thread->Stop();
  thread->wait();
  // Closes the handles now if the thread had stopped before closing them, instead of when it's deleted.
  thread->WaitForClosedHandles();
  threads_.removeAll(thread);
  thread->deleteLater();

}

void FileSystemWatcherWin::Clear() {

  QMutexLocker locker(&mutex_);

  for (const VolumePtr &volume : std::as_const(volumes_)) {
    volume->released_paths.clear();
  }

  RemoveKeys(thread_from_path_.keys());

}

// A worker dropped a single watch (directory removed); forget the path so it can be re-added.
void FileSystemWatcherWin::WatchDropped(const QString &path) {

  FileSystemWatcherWinThread *thread = qobject_cast<FileSystemWatcherWinThread*>(sender());

  const QString key = CleanNativePath(path);

  QString original_path;
  {
    QMutexLocker locker(&mutex_);

    // Ignore a stale drop from a worker that no longer owns this key: a replacement worker may have taken the path over (e.g. via ThreadFinished re-registration) after this queued signal was sent.
    // Use value() rather than operator[] so a missing key isn't inserted.
    if (!thread || thread_from_path_.value(key) != thread) {
      return;
    }

    original_path = original_path_from_key_.value(key, path);
    thread_from_path_.remove(key);
    original_path_from_key_.remove(key);
    volume_from_key_.remove(key);
  }

  // Re-arming the notification failed. If the directory still exists (for example it was replaced), re-establish the watch so monitoring continues; otherwise it is genuinely gone.
  if (QFileInfo::exists(original_path)) {
    AddPath(original_path);
  }

  // Discard the worker if it no longer watches anything (the re-registration above may have reused it, in which case it is no longer empty).
  QMutexLocker locker(&mutex_);
  if (threads_.contains(thread)) {
    RemoveThreadIfEmpty(thread);
  }

}

// A worker thread terminated (e.g. an unrecoverable wait failure):
// Forget all its watches and discard the thread, so its paths can be re-added and its slot isn't picked for new watches.
void FileSystemWatcherWin::ThreadFinished() {

  FileSystemWatcherWinThread *thread = qobject_cast<FileSystemWatcherWinThread*>(sender());
  if (!thread) return;

  QMutexLocker locker(&mutex_);

  if (!threads_.contains(thread)) {
    return;  // Unknown thread, or one already torn down explicitly by RemovePaths()/the destructor.
  }

  // The thread exited unexpectedly (e.g. an unrecoverable wait failure).
  // Re-register every path it was responsible for so monitoring continues.
  QStringList paths_to_restore;
  for (QMap<QString, FileSystemWatcherWinThread*>::iterator it = thread_from_path_.begin(); it != thread_from_path_.end();) {
    if (it.value() == thread) {
      const QString key = it.key();
      if (original_path_from_key_.contains(key)) {
        paths_to_restore.append(original_path_from_key_.take(key));
      }
      volume_from_key_.remove(key);
      it = thread_from_path_.erase(it);
    }
    else {
      ++it;
    }
  }

  threads_.removeAll(thread);
  thread->deleteLater();

  locker.unlock();

  if (!paths_to_restore.isEmpty()) {
    AddPaths(paths_to_restore);
  }

}
