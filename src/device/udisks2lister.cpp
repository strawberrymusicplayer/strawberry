/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2016, Valeriy Malov <jazzvoid@gmail.com>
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

#include "config.h"

#include <utility>
#include <limits>
#include <memory>

#include <QtGlobal>
#include <QMutex>
#include <QList>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QReadLocker>
#include <QWriteLocker>
#include <QDBusObjectPath>
#include <QDBusConnection>
#include <QDBusError>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusArgument>
#include <QJsonArray>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "utilities/diskutils.h"

#include "udisks2lister.h"

#include "objectmanager.h"
#include "udisks2block.h"
#include "udisks2drive.h"
#include "udisks2filesystem.h"
#include "udisks2job.h"

using namespace Qt::Literals::StringLiterals;
using std::make_unique;
using std::make_shared;

namespace {
constexpr char kUDisks2Service[] = "org.freedesktop.UDisks2";
// libdbus never times out a call with this timeout.
constexpr int kNoTimeout = std::numeric_limits<int>::max();
}

Udisks2Lister::Udisks2Lister(QObject *parent) : DeviceLister(parent) {}

Udisks2Lister::~Udisks2Lister() = default;

QStringList Udisks2Lister::DeviceUniqueIDs() {
  QReadLocker locker(&device_data_lock_);
  return device_data_.keys();
}

QVariantList Udisks2Lister::DeviceIcons(const QString &id) {

  // Read the data once, instead of locking again through DeviceManufacturer() and DeviceModel().
  // QReadWriteLock is not recursive, so locking again would deadlock if a write lock is waiting in between.
  PartitionData data;
  {
    QReadLocker locker(&device_data_lock_);
    if (!device_data_.contains(id)) return QVariantList();
    data = device_data_.value(id);
  }

  return QVariantList() << data.ipod_icons << GuessIconForModel(data.vendor, data.model);

}

QString Udisks2Lister::DeviceManufacturer(const QString &id) {

  QReadLocker locker(&device_data_lock_);
  if (!device_data_.contains(id)) return ""_L1;
  return device_data_.value(id).vendor;

}

QString Udisks2Lister::DeviceModel(const QString &id) {

  QReadLocker locker(&device_data_lock_);
  if (!device_data_.contains(id)) return ""_L1;
  return device_data_.value(id).model;

}

quint64 Udisks2Lister::DeviceCapacity(const QString &id) {

  QReadLocker locker(&device_data_lock_);
  if (!device_data_.contains(id)) return 0;
  return device_data_.value(id).capacity;

}

quint64 Udisks2Lister::DeviceFreeSpace(const QString &id) {

  QReadLocker locker(&device_data_lock_);
  if (!device_data_.contains(id)) return 0;
  return device_data_.value(id).free_space;

}

QVariantMap Udisks2Lister::DeviceHardwareInfo(const QString &id) {

  QReadLocker locker(&device_data_lock_);
  if (!device_data_.contains(id)) return QVariantMap();

  QVariantMap result;

  const PartitionData data = device_data_.value(id);
  result[QStringLiteral(QT_TR_NOOP("D-Bus path"))] = data.dbus_path;
  result[QStringLiteral(QT_TR_NOOP("Serial number"))] = data.serial;
  result[QStringLiteral(QT_TR_NOOP("Mount points"))] = data.mount_paths.join(", "_L1);
  result[QStringLiteral(QT_TR_NOOP("Partition label"))] = data.label;
  result[QStringLiteral(QT_TR_NOOP("UUID"))] = data.uuid;

  return result;

}

QString Udisks2Lister::MakeFriendlyName(const QString &id) {

  QReadLocker locker(&device_data_lock_);
  if (!device_data_.contains(id)) return ""_L1;
  return device_data_.value(id).friendly_name;

}

QList<QUrl> Udisks2Lister::MakeDeviceUrls(const QString &id) {

  QReadLocker locker(&device_data_lock_);
  QList<QUrl> ret;
  if (!device_data_.contains(id)) return ret;
  const PartitionData data = device_data_.value(id);
  if (data.mount_paths.isEmpty()) return ret;
  ret << MakeUrlFromLocalPath(data.mount_paths.at(0), data.is_ipod);
  return ret;

}

// Unmounting can take minutes, when a lot of data written by other programs is still written to a slow device, or when a password is asked for.
// So the calls have no timeout, and they don't block the thread, other devices can be added and removed, and Strawberry can be closed in the meantime.
void Udisks2Lister::UnmountDevice(const QString &id) {

  if (unmounting_ids_.contains(id)) return;

  QString dbus_path;
  QString dbus_drive_path;
  {
    QReadLocker locker(&device_data_lock_);
    if (!device_data_.contains(id)) return;
    const PartitionData data = device_data_.value(id);
    dbus_path = data.dbus_path;
    dbus_drive_path = data.dbus_drive_path;
  }

  OrgFreedesktopUDisks2FilesystemInterface filesystem(QLatin1String(kUDisks2Service), dbus_path, QDBusConnection::systemBus());
  if (!filesystem.isValid()) return;

  filesystem.setTimeout(kNoTimeout);
  unmounting_ids_.insert(id);
  QDBusPendingCallWatcher *watcher = new QDBusPendingCallWatcher(filesystem.Unmount(QVariantMap()), this);
  QObject::connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, id, dbus_drive_path](QDBusPendingCallWatcher *finished_watcher) {
    finished_watcher->deleteLater();
    UnmountFinished(id, dbus_drive_path, finished_watcher->error());
  });

}

void Udisks2Lister::UnmountFinished(const QString &id, const QString &dbus_drive_path, const QDBusError &error) {

  unmounting_ids_.remove(id);

  if (error.isValid()) {
    qLog(Warning) << "Failed to unmount " << id << ": " << error;
    // It can be unmounted by another program in the meantime.
    if (error.name() != "org.freedesktop.UDisks2.Error.NotMounted"_L1) {
      Q_EMIT DeviceUnmountFailed(id, error.message());
    }
    return;
  }

  // The device might already have been removed, when the unmount was noticed.
  // It's removed before it's ejected, since it can be mounted again by another program in the meantime.
  bool removed = false;
  {
    QWriteLocker locker(&device_data_lock_);
    removed = device_data_.remove(id) > 0;
  }
  if (removed) {
    Q_EMIT DeviceRemoved(id);
  }

  OrgFreedesktopUDisks2DriveInterface drive(QLatin1String(kUDisks2Service), dbus_drive_path, QDBusConnection::systemBus());
  if (!drive.isValid()) return;

  // The device is unmounted, so it can be unplugged also when ejecting it fails.
  drive.setTimeout(kNoTimeout);
  QDBusPendingCallWatcher *watcher = new QDBusPendingCallWatcher(drive.Eject(QVariantMap()), this);
  QObject::connect(watcher, &QDBusPendingCallWatcher::finished, this, [id](QDBusPendingCallWatcher *finished_watcher) {
    finished_watcher->deleteLater();
    if (finished_watcher->isError()) {
      qLog(Warning) << "Failed to eject " << id << ": " << finished_watcher->error();
    }
  });

}

// The free space is read without the lock, since it can block on a slow device, and the GUI thread reads the device data.
void Udisks2Lister::UpdateDeviceFreeSpace(const QString &id) {

  QString mount_path;
  {
    QReadLocker locker(&device_data_lock_);
    if (!device_data_.contains(id)) return;
    mount_path = device_data_.value(id).mount_paths.value(0);
  }

  const quint64 free_space = Utilities::FileSystemFreeSpace(mount_path);

  {
    QWriteLocker locker(&device_data_lock_);
    // The device might have been removed or mounted somewhere else in the meantime.
    if (!device_data_.contains(id) || device_data_.value(id).mount_paths.value(0) != mount_path) return;
    device_data_[id].free_space = free_space;
  }

  Q_EMIT DeviceChanged(id);

}

// The signals are connected before the devices are read, so changes in the meantime are handled when this is done.
bool Udisks2Lister::Init() {

  udisks2_interface_ = make_unique<OrgFreedesktopDBusObjectManagerInterface>(QLatin1String(kUDisks2Service), u"/org/freedesktop/UDisks2"_s, QDBusConnection::systemBus());

  QObject::connect(&*udisks2_interface_, &OrgFreedesktopDBusObjectManagerInterface::InterfacesAdded, this, &Udisks2Lister::DBusInterfaceAdded);
  QObject::connect(&*udisks2_interface_, &OrgFreedesktopDBusObjectManagerInterface::InterfacesRemoved, this, &Udisks2Lister::DBusInterfaceRemoved);

  QDBusPendingReply<ManagedObjectList> reply = udisks2_interface_->GetManagedObjects();
  reply.waitForFinished();

  if (!reply.isValid()) {
    qLog(Warning) << "Error enumerating udisks2 devices:" << reply.error().name() << reply.error().message();
    udisks2_interface_.reset();
    return false;
  }

  const ManagedObjectList objects = reply.value();
  for (auto object = objects.constBegin(); object != objects.constEnd(); ++object) {
    const QDBusObjectPath &path = object.key();

    // A job which is already running.
    DBusInterfaceAdded(path, object.value());

    PartitionData partition_data = ReadPartitionData(path);

    if (!partition_data.dbus_path.isEmpty()) {
      QWriteLocker locker(&device_data_lock_);
      device_data_[partition_data.unique_id()] = partition_data;
    }
  }

  const QStringList ids = device_data_.keys();
  for (const QString &id : ids) {
    Q_EMIT DeviceAdded(id);
  }

  return true;

}

// The properties of the job are taken from the signal, since a fast job can already be finished and removed, then they can't be read anymore.
void Udisks2Lister::DBusInterfaceAdded(const QDBusObjectPath &path, const InterfacesAndProperties &interfaces) {

  const auto interface = interfaces.constFind(u"org.freedesktop.UDisks2.Job"_s);
  if (interface == interfaces.constEnd()) return;

  const QString operation = interface->value(u"Operation"_s).toString();
  const bool is_mount_job = operation == "filesystem-mount"_L1;
  if (!is_mount_job && operation != "filesystem-unmount"_L1) return;

  const QList<QDBusObjectPath> mounted_partitions = qdbus_cast<QList<QDBusObjectPath>>(interface->value(u"Objects"_s));
  if (mounted_partitions.isEmpty()) {
    qLog(Warning) << "Empty Udisks2 mount/umount job " << path.path();
    return;
  }

  qLog(Debug) << "Adding pending job | DBus Path = " << path.path() << " | IsMountJob = " << is_mount_job << " | First partition = " << mounted_partitions.at(0).path();

  Udisks2Job job;
  job.is_mount = is_mount_job;
  job.mounted_partitions = mounted_partitions;
  job.dbus_interface = make_shared<OrgFreedesktopUDisks2JobInterface>(QLatin1String(kUDisks2Service), path.path(), QDBusConnection::systemBus());
  QObject::connect(&*job.dbus_interface, &OrgFreedesktopUDisks2JobInterface::Completed, this, &Udisks2Lister::JobCompleted);

  QMutexLocker locker(&jobs_lock_);
  mounting_jobs_[path] = job;

}

// A fast job can be completed before its signal is connected, so it's finished when it's removed.
// The mount points are read then, so it doesn't matter if the job failed.
void Udisks2Lister::DBusInterfaceRemoved(const QDBusObjectPath &path, const QStringList &interfaces) {

  Q_UNUSED(interfaces);

  Udisks2Job job;
  {
    QMutexLocker locker(&jobs_lock_);
    job = mounting_jobs_.take(path);
  }

  if (!job.dbus_interface) {
    RemoveDevice(path);
  }
  else if (!job.finished) {
    FinishJob(job);
  }

}

void Udisks2Lister::RemoveDevice(const QDBusObjectPath &device_path) {

  QWriteLocker locker(&device_data_lock_);
  QString id;
  for (const PartitionData &data : std::as_const(device_data_)) {
    if (data.dbus_path == device_path.path()) {
      id = data.unique_id();
      break;
    }
  }

  if (id.isEmpty()) return;

  qLog(Debug) << "UDisks2 device removed: " << device_path.path();
  device_data_.remove(id);

  Q_EMIT DeviceRemoved(id);

}

void Udisks2Lister::JobCompleted(const bool success, const QString &message) {

  Q_UNUSED(message);

  OrgFreedesktopUDisks2JobInterface *job = qobject_cast<OrgFreedesktopUDisks2JobInterface*>(sender());
  if (!job) return;
  QDBusObjectPath jobPath(job->path());

  if (!job->isValid() || !success) {
    return;
  }

  // Copy the job under the lock, then release it before doing DBus I/O below.
  Udisks2Job finished_job;
  {
    QMutexLocker locker(&jobs_lock_);
    const auto it = mounting_jobs_.find(jobPath);
    if (it == mounting_jobs_.end()) return;
    it->finished = true;
    finished_job = *it;
  }

  FinishJob(finished_job);

}

void Udisks2Lister::FinishJob(const Udisks2Job &job) {

  qLog(Debug) << "Pending job finished | Path = " << job.dbus_interface->path() << " | Mount? = " << job.is_mount;

  for (const QDBusObjectPath &mounted_object : std::as_const(job.mounted_partitions)) {
    if (job.is_mount) {
      const PartitionData partition_data = ReadPartitionData(mounted_object);
      if (partition_data.dbus_path.isEmpty()) continue;
      HandleFinishedMountJob(partition_data);
    }
    else {
      // Partition data can't be read for a partition that is no longer mounted, so it's found by its DBus path instead.
      HandleFinishedUnmountJob(mounted_object);
    }
  }

}

void Udisks2Lister::HandleFinishedMountJob(const PartitionData &partition_data) {

  qLog(Debug) << "UDisks2 mount job finished: Drive = " << partition_data.dbus_drive_path << " | Partition = " << partition_data.dbus_path;
  QWriteLocker locker(&device_data_lock_);
  device_data_[partition_data.unique_id()] = partition_data;

  Q_EMIT DeviceAdded(partition_data.unique_id());

}

void Udisks2Lister::HandleFinishedUnmountJob(const QDBusObjectPath &partition_path) {

  // The filesystem can still be mounted somewhere else, read the mount points that are left before taking the lock.
  // Only an empty list of mount points means it's unmounted, if they can't be read, leave the device alone.
  // A partition that is removed is handled by DBusInterfaceRemoved().
  OrgFreedesktopUDisks2FilesystemInterface filesystem(QLatin1String(kUDisks2Service), partition_path.path(), QDBusConnection::systemBus());
  if (!filesystem.isValid()) {
    qLog(Warning) << "UDisks2 umount job finished, but the filesystem of" << partition_path.path() << "is not available:" << filesystem.lastError().message();
    return;
  }
  const QVariant mountpoints_value = filesystem.property("MountPoints");
  if (!mountpoints_value.isValid()) {
    qLog(Warning) << "UDisks2 umount job finished, but the mount points of" << partition_path.path() << "could not be read:" << filesystem.lastError().message();
    return;
  }
  const QList<QByteArray> mountpoints = qvariant_cast<QList<QByteArray>>(mountpoints_value);
  QStringList mount_paths;
  mount_paths.reserve(mountpoints.count());
  for (const QByteArray &p : mountpoints) {
    mount_paths << QString::fromUtf8(p.data(), static_cast<qint64>(qstrlen(p.data())));
  }

  QWriteLocker locker(&device_data_lock_);
  QString id;
  for (PartitionData &data : device_data_) {
    if (data.dbus_path == partition_path.path()) {
      qLog(Debug) << "UDisks2 umount job finished, found corresponding device: Drive = " << data.dbus_drive_path << " | Partition = " << data.dbus_path;
      data.mount_paths = mount_paths;
      if (data.mount_paths.isEmpty()) id = data.unique_id();
      break;
    }
  }

  if (!id.isEmpty()) {
    qLog(Debug) << "Partition " << partition_path.path() << " has no more mount points, removing it from device list";
    device_data_.remove(id);
    locker.unlock();
    Q_EMIT DeviceRemoved(id);
  }

}

Udisks2Lister::PartitionData Udisks2Lister::ReadPartitionData(const QDBusObjectPath &path) {

  PartitionData result;
  OrgFreedesktopUDisks2FilesystemInterface filesystem(QLatin1String(kUDisks2Service), path.path(), QDBusConnection::systemBus());
  OrgFreedesktopUDisks2BlockInterface block(QLatin1String(kUDisks2Service), path.path(), QDBusConnection::systemBus());

  if (filesystem.isValid() && block.isValid() && !filesystem.mountPoints().empty()) {
    OrgFreedesktopUDisks2DriveInterface drive(QLatin1String(kUDisks2Service), block.drive().path(), QDBusConnection::systemBus());

    if (drive.isValid() && drive.mediaRemovable()) {
      result.dbus_path = path.path();
      result.dbus_drive_path = block.drive().path();

      result.serial = drive.serial();
      result.vendor = drive.vendor();
      result.model = drive.model();

      result.label = block.idLabel();
      result.uuid = block.idUUID();
      result.drive_size = drive.size();

      if (result.label.isEmpty()) {
        result.friendly_name = result.model + QLatin1Char(' ') + result.uuid;
      }
      else {
        result.friendly_name = result.label;
      }

      const QList<QByteArray> mountpoints = filesystem.mountPoints();
      for (const QByteArray &p : mountpoints) {
        const QString mountpoint = QString::fromUtf8(p.data(), static_cast<qint64>(qstrlen(p.data())));
        result.mount_paths.push_back(mountpoint);
      }

      // The drive can have more than one partition.
      result.capacity = Utilities::FileSystemCapacity(result.mount_paths.at(0));
      if (result.capacity == 0) result.capacity = result.drive_size;
      result.free_space = Utilities::FileSystemFreeSpace(result.mount_paths.at(0));
      result.is_ipod = IsIpod(result.mount_paths.at(0));
      result.ipod_icons = GuessIconForPath(result.mount_paths.at(0));
    }
  }

  return result;

}

// The size of the drive is part of the ID instead of the capacity of the partition, since devices are saved with this ID.
QString Udisks2Lister::PartitionData::unique_id() const {
  return u"Udisks2/%1/%2/%3/%4/%5"_s.arg(serial, vendor, model).arg(drive_size).arg(uuid);
}

Udisks2Lister::Udisks2Job::Udisks2Job() : is_mount(true), finished(false) {}

Udisks2Lister::PartitionData::PartitionData() : drive_size(0), capacity(0), free_space(0), is_ipod(false) {}
