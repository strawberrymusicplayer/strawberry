/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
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

#ifndef DEVICELISTER_H
#define DEVICELISTER_H

#include "config.h"

#include <QtGlobal>
#include <QObject>
#include <QList>
#include <QMutex>
#include <QSet>
#include <QMetaType>
#include <QVariantList>
#include <QVariantMap>
#include <QString>
#include <QStringList>
#include <QUrl>

class QThread;

class DeviceLister : public QObject {
  Q_OBJECT

 public:
  explicit DeviceLister(QObject *parent = nullptr);
  ~DeviceLister() override;

  virtual void Start();
  void StopThread();
  virtual void ExitAsync();

  virtual int priority() const { return 100; }

  virtual QStringList DeviceUniqueIDs() = 0;
  virtual QVariantList DeviceIcons(const QString &id) = 0;
  virtual QString DeviceManufacturer(const QString &id) = 0;
  virtual QString DeviceModel(const QString &id) = 0;
  virtual quint64 DeviceCapacity(const QString &id) = 0;
  virtual quint64 DeviceFreeSpace(const QString &id) = 0;
  virtual QVariantMap DeviceHardwareInfo(const QString &id) = 0;
  virtual bool DeviceNeedsMount(const QString &id) { Q_UNUSED(id); return false; }
  virtual bool CanUnmountDevice(const QString &id) { Q_UNUSED(id); return true; }

  virtual bool AskForScan(const QString &id) const { Q_UNUSED(id); return true; }

  virtual QString OldUniqueId(const QString &id) const { Q_UNUSED(id); return QString(); }

  virtual QString MakeFriendlyName(const QString &id) = 0;
  virtual QList<QUrl> MakeDeviceUrls(const QString &id) = 0;

  virtual int MountDeviceAsync(const QString &id);

  virtual void UnmountDeviceAsync(const QString &id);
  bool IsUnmountingDevice(const QString &id);

  virtual void SetDeviceFreeSpace(const QString &id, const quint64 free_space);

  virtual bool CopyMusic() { return true; }

 public Q_SLOTS:
  virtual void UpdateDeviceFreeSpace(const QString &id) = 0;
  virtual void ShutDown() {}
  virtual void MountDevice(const QString &id, const int request_id);
  virtual bool UnmountDevice(const QString &id) { Q_UNUSED(id); return false; }
  virtual void Exit();

 Q_SIGNALS:
  void DeviceAdded(const QString &id);
  void DeviceRemoved(const QString &id);
  void DeviceChanged(const QString &id);
  void DeviceMounted(const QString &id, const int request_id, const bool success);
  void DeviceMountFailed(const QString &id, const QString &error);
  void DeviceUnmountFailed(const QString &id, const QString &error);
  void ExitFinished();

 protected:
  virtual bool Init() = 0;
  bool DeviceUnmountStarted(const QString &id);
  void DeviceUnmountFinished(const QString &id);
  static QUrl MakeUrlFromLocalPath(const QString &path, const bool is_ipod);
  static bool IsIpod(const QString &path);

  static QVariantList GuessIconForPath(const QString &path);
  static QVariantList GuessIconForModel(const QString &vendor, const QString &model);

 protected:
  QThread *thread_;
  QThread *original_thread_;
  int next_mount_request_id_;

 private Q_SLOTS:
  void ThreadStarted();

 private:
  QMutex mutex_unmounting_ids_;
  QSet<QString> unmounting_ids_;

  Q_DISABLE_COPY(DeviceLister)
};

#endif  // DEVICELISTER_H
