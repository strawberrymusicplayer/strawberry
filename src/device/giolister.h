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

#ifndef GIOLISTER_H
#define GIOLISTER_H

#include "config.h"

#include <glib.h>
#include <glib-object.h>
#include <gio/gio.h>

#include <QtGlobal>
#include <QObject>
#include <QMutex>
#include <QPointer>
#include <QList>
#include <QMap>
#include <QSet>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantList>

#include "includes/scopedgobject.h"
#include "devicelister.h"

class GioLister : public DeviceLister {
  Q_OBJECT

 public:
  explicit GioLister(QObject *parent = nullptr) : DeviceLister(parent) {}
  ~GioLister() override;

  void Start() override;

  int priority() const override { return 50; }

  QStringList DeviceUniqueIDs() override;
  QVariantList DeviceIcons(const QString &id) override;
  QString DeviceManufacturer(const QString &id) override;
  QString DeviceModel(const QString &id) override;
  quint64 DeviceCapacity(const QString &id) override;
  quint64 DeviceFreeSpace(const QString &id) override;
  QVariantMap DeviceHardwareInfo(const QString &id) override;
  bool DeviceNeedsMount(const QString &id) override;
  bool CanUnmountDevice(const QString &id) override;

  QString MakeFriendlyName(const QString &id) override;
  QList<QUrl> MakeDeviceUrls(const QString &id) override;

 public Q_SLOTS:
  void MountDevice(const QString &id, const int request_id) override;
  void UnmountDevice(const QString &id) override;
  void UpdateDeviceFreeSpace(const QString &id) override;

 protected:
  bool Init() override;

 private:
  struct DeviceInfo {
    DeviceInfo() : volume_is_device(false), volume_can_eject(false), drive_removable(false), filesystem_size(0), filesystem_free(0), is_ipod(false), invalid_enclosing_mount(false), is_system_internal(false) {}

    QString unique_id() const;
    bool is_suitable() const;

    static QString ConvertAndFree(char *str);
    static bool IsDeviceVolume(GVolume *volume);
    void ReadDriveInfo(GDrive *drive);
    void ReadVolumeInfo(GVolume *volume);
    void ReadMountInfo(GMount *mount);
    void ReadFilesystemInfo();
    void ReadIpodInfo();

    ScopedGObject<GVolume> volume_ptr;
    QString volume_name;
    QString volume_unix_device;
    QString volume_root_uri;
    QString volume_uuid;
    bool volume_is_device;
    bool volume_can_eject;

    ScopedGObject<GDrive> drive_ptr;
    QString drive_name;
    bool drive_removable;

    ScopedGObject<GMount> mount_ptr;
    ScopedGObject<GFile> mount_root_ptr;
    QString mount_path;
    QString mount_uri;
    QString mount_name;
    QStringList mount_icon_names;
    QString mount_uuid;
    quint64 filesystem_size;
    quint64 filesystem_free;
    QString filesystem_type;
    bool is_ipod;
    QVariantList ipod_icons;

    bool invalid_enclosing_mount;
    bool is_system_internal;
  };

  struct DeviceRequest {
    QPointer<GioLister> lister;
    QString id;
  };

  void VolumeAdded(GVolume *volume);
  void VolumeRemoved(GVolume *volume);
  void VolumeUnmounted(GVolume *volume);

  void MountAdded(GMount *mount);
  void MountChanged(GMount *mount);
  void MountRemoved(GMount *mount);

  static bool IsHandledByOtherLister(const DeviceInfo &device_info);
  void AddVolume(DeviceInfo device_info);
  void AddMount(DeviceInfo device_info);
  void ChangeMount(DeviceInfo device_info);
  void RemoveDevice(const QString &id);

  static void VolumeAddedCallback(GVolumeMonitor *volume_monitor, GVolume *volume, gpointer instance);
  static void VolumeRemovedCallback(GVolumeMonitor *volume_monitor, GVolume *volume, gpointer instance);

  static void MountAddedCallback(GVolumeMonitor *volume_monitor, GMount *mount, gpointer instance);
  static void MountChangedCallback(GVolumeMonitor *volume_monitor, GMount *mount, gpointer instance);
  static void MountRemovedCallback(GVolumeMonitor *volume_monitor, GMount *mount, gpointer instance);

  static void VolumeMountFinished(GObject *object, GAsyncResult *result, gpointer instance);
  static void UnmountFinished(const QString &error, DeviceRequest *device_request);
  static void VolumeEjectFinished(GObject *object, GAsyncResult *result, gpointer instance);
  static void MountEjectFinished(GObject *object, GAsyncResult *result, gpointer instance);
  static void MountUnmountFinished(GObject *object, GAsyncResult *result, gpointer instance);

  QString FindUniqueIdByMount(GMount *mount) const;
  QString FindUniqueIdByVolume(GVolume *volume) const;

  template<typename T>
  T LockAndGetDeviceInfo(const QString &id, T DeviceInfo::*field);

 private:
  ScopedGObject<GVolumeMonitor> monitor_;
  QList<gulong> signals_;

  QMutex mutex_;
  QMap<QString, DeviceInfo> devices_;
  QSet<QString> mounting_ids_;
};

template<typename T>
T GioLister::LockAndGetDeviceInfo(const QString &id, T DeviceInfo::*field) {
  QMutexLocker l(&mutex_);
  if (!devices_.contains(id)) return T();

  return devices_.value(id).*field;
}

#endif  // GIOLISTER_H
