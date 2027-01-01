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

#include "config.h"

#include <functional>
#include <utility>

#include <glib.h>
#include <glib-object.h>
#include <gio/gio.h>
#ifdef HAVE_GIO_UNIX
#  include <gio/gunixmounts.h>
#endif

#include <QtGlobal>
#include <QCoreApplication>
#include <QMetaObject>
#include <QMutex>
#include <QList>
#include <QVariantList>
#include <QVariantMap>
#include <QString>
#include <QStringList>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>

#include "includes/scoped_ptr.h"
#include "core/logging.h"
#include "core/signalchecker.h"
#include "devicelister.h"
#include "giolister.h"

using namespace Qt::Literals::StringLiterals;

QString GioLister::DeviceInfo::unique_id() const {

  if (!volume_root_uri.isEmpty()) return volume_root_uri;

  if (mount_ptr) {
    // Prefer the volume UUID (e.g. the FAT volume serial) when available
    if (!volume_uuid.isEmpty()) {
      return QStringLiteral("Gio/%1/%2/%3").arg(mount_uuid, filesystem_type, volume_uuid);
    }
    return QStringLiteral("Gio/%1/%2/%3").arg(mount_uuid, filesystem_type).arg(filesystem_size);
  }

  return QStringLiteral("Gio/unmounted/%1").arg(reinterpret_cast<qulonglong>(volume_ptr.get()));

}

bool GioLister::DeviceInfo::is_suitable() const {

  if (!volume_ptr) return false;  // This excludes smb or ssh mounts

  if (is_system_internal) return false;

  if (drive_ptr && !drive_removable) return false;  // This excludes internal drives

  if (!drive_ptr && !volume_is_device) return false;  // This excludes network shares in fstab and online accounts

  if (filesystem_type.isEmpty()) return true;

  return filesystem_type != "udf"_L1 && filesystem_type != "smb"_L1 && filesystem_type != "cifs"_L1 && filesystem_type != "ssh"_L1 && filesystem_type != "isofs"_L1;

}

// Returns the error, or nothing when it succeeded, or when the error isn't shown, because it was already shown, or the device was already mounted or unmounted.
template<typename T, typename F>
QString OperationFinished(F f, GObject *object, GAsyncResult *result) {

  T *obj = reinterpret_cast<T*>(object);
  GError *error = nullptr;

  f(obj, result, &error);

  QString error_text;
  if (error) {
    qLog(Error) << "Mount/unmount error:" << error->message;
    if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_FAILED_HANDLED) && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_ALREADY_MOUNTED) && !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_MOUNTED)) {
      error_text = QString::fromUtf8(error->message);
    }
    g_error_free(error);
  }

  return error_text;

}

// The lister can be deleted before the device is mounted.
void GioLister::VolumeMountFinished(GObject *object, GAsyncResult *result, gpointer instance) {

  const ScopedPtr<DeviceRequest> request(static_cast<DeviceRequest*>(instance));
  const QString error = OperationFinished<GVolume>(std::bind(g_volume_mount_finish, std::placeholders::_1, std::placeholders::_2, std::placeholders::_3), object, result);
  if (!request->lister) return;

  {
    QMutexLocker l(&request->lister->mutex_);
    request->lister->mounting_ids_.remove(request->id);
  }

  if (!error.isEmpty()) {
    Q_EMIT request->lister->DeviceMountFailed(request->id, error);
  }

}

// The volume monitor can only be used in the main thread, that's where its signals are sent.
// Created in another thread, GVfs updates the volumes and mounts in that thread, while they are read by the signal handlers in the main thread, which can crash.
// So the volumes, drives and mounts are only used in the main thread, only the file system is read in the thread of the lister, since that can block.
void GioLister::Start() {

  monitor_.reset_without_add(g_volume_monitor_get());

  // Get existing volumes
  GList *const volumes = g_volume_monitor_get_volumes(monitor_);
  for (GList *p = volumes; p; p = p->next) {
    GVolume *volume = static_cast<GVolume*>(p->data);

    VolumeAdded(volume);
    g_object_unref(volume);
  }
  g_list_free(volumes);

  // Get existing mounts
  GList *const mounts = g_volume_monitor_get_mounts(monitor_);
  for (GList *p = mounts; p; p = p->next) {
    GMount *mount = static_cast<GMount*>(p->data);

    MountAdded(mount);
    g_object_unref(mount);
  }
  g_list_free(mounts);

  // Connect signals from the monitor
  signals_.append(CHECKED_GCONNECT(monitor_, "volume-added", &VolumeAddedCallback, this));
  signals_.append(CHECKED_GCONNECT(monitor_, "volume-removed", &VolumeRemovedCallback, this));
  signals_.append(CHECKED_GCONNECT(monitor_, "mount-added", &MountAddedCallback, this));
  signals_.append(CHECKED_GCONNECT(monitor_, "mount-changed", &MountChangedCallback, this));
  signals_.append(CHECKED_GCONNECT(monitor_, "mount-removed", &MountRemovedCallback, this));

  DeviceLister::Start();

}

bool GioLister::Init() { return true; }

GioLister::~GioLister() {
  for (gulong signal : std::as_const(signals_)) {
    g_signal_handler_disconnect(monitor_, signal);
  }
}

QStringList GioLister::DeviceUniqueIDs() {
  QMutexLocker l(&mutex_);
  return devices_.keys();
}

QVariantList GioLister::DeviceIcons(const QString &id) {

  QVariantList ret;
  QMutexLocker l(&mutex_);
  if (!devices_.contains(id)) return ret;

  const DeviceInfo device_info = devices_.value(id);

  if (device_info.mount_ptr) {
    ret << device_info.ipod_icons;
    ret << device_info.mount_icon_names;
  }

  ret << DeviceLister::GuessIconForModel(QString(), device_info.mount_name);

  return ret;

}

QString GioLister::DeviceManufacturer(const QString &id) {
  Q_UNUSED(id);
  return QString();
}

QString GioLister::DeviceModel(const QString &id) {

  QMutexLocker l(&mutex_);
  if (!devices_.contains(id)) return QString();
  const DeviceInfo device_info = devices_.value(id);

  return device_info.drive_name.isEmpty() ? device_info.volume_name : device_info.drive_name;

}

quint64 GioLister::DeviceCapacity(const QString &id) {
  return LockAndGetDeviceInfo(id, &DeviceInfo::filesystem_size);
}

quint64 GioLister::DeviceFreeSpace(const QString &id) {
  return LockAndGetDeviceInfo(id, &DeviceInfo::filesystem_free);
}

QString GioLister::MakeFriendlyName(const QString &id) {
  return DeviceModel(id);
}

QVariantMap GioLister::DeviceHardwareInfo(const QString &id) {

  QVariantMap ret;

  QMutexLocker l(&mutex_);
  if (!devices_.contains(id)) return ret;
  const DeviceInfo device_info = devices_.value(id);

  ret[QStringLiteral(QT_TR_NOOP("Mount point"))] = device_info.mount_path;
  ret[QStringLiteral(QT_TR_NOOP("Device"))] = device_info.volume_unix_device;
  ret[QStringLiteral(QT_TR_NOOP("URI"))] = device_info.mount_uri;
  return ret;

}

QList<QUrl> GioLister::MakeDeviceUrls(const QString &id) {

  QString volume_root_uri;
  QString mount_point;
  QString mount_uri;
  QString unix_device;
  bool is_ipod = false;

  {
    QMutexLocker l(&mutex_);
    // The device can be removed already, operator[] would add an empty device for it.
    if (!devices_.contains(id)) return QList<QUrl>();
    const DeviceInfo device_info = devices_.value(id);
    volume_root_uri = device_info.volume_root_uri;
    mount_point = device_info.mount_path;
    mount_uri = device_info.mount_uri;
    unix_device = device_info.volume_unix_device;
    is_ipod = device_info.is_ipod;
  }

  QStringList uris;
  if (!volume_root_uri.isEmpty()) {
    uris << volume_root_uri;
  }

  if (!mount_uri.isEmpty()) {
    uris << mount_uri;
  }

  QList<QUrl> ret;

  for (QString uri : std::as_const(uris)) {

    // gphoto2 gives invalid hostnames with []:, characters in
    static const QRegularExpression regex_url_usb(u"//\\[usb:(\\d+),(\\d+)\\]"_s);
    uri.replace(regex_url_usb, u"//usb-\\1-\\2"_s);

    QUrl url;

    static const QRegularExpression regex_url_schema(u"..+:.*"_s);
    if (uri.contains(regex_url_schema)) {
      url = QUrl::fromEncoded(uri.toUtf8());
    }
    else {
      url = MakeUrlFromLocalPath(uri, is_ipod);
    }

    if (url.isValid()) {

      // Special case for file:// GIO URIs - we have to check whether they point to an ipod.
      if (url.isLocalFile() && is_ipod) {
        url.setScheme(u"ipod"_s);
      }

      static const QRegularExpression regex_usb_digit(u"usb/(\\d+)/(\\d+)"_s);
      QRegularExpression device_re(regex_usb_digit);
      QRegularExpressionMatch re_match = device_re.match(unix_device);
      if (re_match.hasMatch()) {
        QUrlQuery url_query(url);
        url_query.addQueryItem(u"busnum"_s, re_match.captured(1));
        url_query.addQueryItem(u"devnum"_s, re_match.captured(2));
        url.setQuery(url_query);
      }

      ret << url;  // clazy:exclude=reserve-candidates

    }
  }

  if (!mount_point.isEmpty()) {
    QUrl url = MakeUrlFromLocalPath(mount_point, is_ipod);
    if (url.isValid()) ret << url;
  }

  return ret;

}

void GioLister::VolumeAddedCallback(GVolumeMonitor *volume_monitor, GVolume *volume, gpointer instance) {
  Q_UNUSED(volume_monitor)
  static_cast<GioLister*>(instance)->VolumeAdded(volume);
}

void GioLister::VolumeRemovedCallback(GVolumeMonitor *volume_monitor, GVolume *volume, gpointer instance) {
  Q_UNUSED(volume_monitor)
  static_cast<GioLister*>(instance)->VolumeRemoved(volume);
}

void GioLister::MountAddedCallback(GVolumeMonitor *volume_monitor, GMount *mount, gpointer instance) {
  Q_UNUSED(volume_monitor)
  static_cast<GioLister*>(instance)->MountAdded(mount);
}

void GioLister::MountChangedCallback(GVolumeMonitor *volume_monitor, GMount *mount, gpointer instance) {
  Q_UNUSED(volume_monitor)
  static_cast<GioLister*>(instance)->MountChanged(mount);
}

void GioLister::MountRemovedCallback(GVolumeMonitor *volume_monitor, GMount *mount, gpointer instance) {
  Q_UNUSED(volume_monitor)
  static_cast<GioLister*>(instance)->MountRemoved(mount);
}

bool GioLister::IsHandledByOtherLister(const DeviceInfo &device_info) {

  // Handled by iLister.
  if (device_info.volume_root_uri.startsWith("afc://"_L1) || device_info.volume_root_uri.startsWith("gphoto2://"_L1)) return true;

#ifdef HAVE_AUDIOCD
  // Audio CD devices are already handled by CDDA lister
  if (device_info.volume_root_uri.startsWith("cdda"_L1)) return true;
#endif

  return false;

}

void GioLister::VolumeAdded(GVolume *volume) {

  g_object_ref(volume);

  DeviceInfo device_info;
  device_info.ReadVolumeInfo(volume);
  if (IsHandledByOtherLister(device_info)) return;
  device_info.ReadDriveInfo(g_volume_get_drive(volume));
  device_info.ReadMountInfo(g_volume_get_mount(volume));
  if (!device_info.is_suitable()) return;

  QMetaObject::invokeMethod(this, [this, device_info]() { AddVolume(device_info); }, Qt::QueuedConnection);

}

void GioLister::AddVolume(DeviceInfo device_info) {

  device_info.ReadFilesystemInfo();
  if (!device_info.is_suitable()) return;
  device_info.ReadIpodInfo();

  {
    QMutexLocker l(&mutex_);
    devices_[device_info.unique_id()] = device_info;
  }

  Q_EMIT DeviceAdded(device_info.unique_id());

}

void GioLister::VolumeRemoved(GVolume *volume) {

  ScopedGObject<GVolume> volume_ptr;
  volume_ptr.reset(volume);

  QMetaObject::invokeMethod(this, [this, volume_ptr]() {
    QMutexLocker l(&mutex_);
    const QString id = FindUniqueIdByVolume(volume_ptr);
    l.unlock();
    RemoveDevice(id);
  }, Qt::QueuedConnection);

}

void GioLister::RemoveDevice(const QString &id) {

  if (id.isNull()) return;

  {
    QMutexLocker l(&mutex_);
    devices_.remove(id);
  }

  Q_EMIT DeviceRemoved(id);

}

void GioLister::MountAdded(GMount *mount) {

  g_object_ref(mount);

  DeviceInfo device_info;
  device_info.ReadMountInfo(mount);
  device_info.ReadVolumeInfo(g_mount_get_volume(mount));
  if (IsHandledByOtherLister(device_info)) return;
  device_info.ReadDriveInfo(g_mount_get_drive(mount));
  if (!device_info.is_suitable()) return;

  QMetaObject::invokeMethod(this, [this, device_info]() { AddMount(device_info); }, Qt::QueuedConnection);

}

// The type of the file system is only known after the volume is mounted, so a volume which isn't suitable might already be listed as unmounted.
void GioLister::AddMount(DeviceInfo device_info) {

  device_info.ReadFilesystemInfo();
  const bool suitable = device_info.is_suitable();
  if (suitable) device_info.ReadIpodInfo();

  QString old_id;
  {
    QMutexLocker l(&mutex_);

    // The volume might already exist - either mounted or unmounted.
    const QStringList ids = devices_.keys();
    for (const QString &id : ids) {
      if (devices_[id].volume_ptr == device_info.volume_ptr) {
        old_id = id;
        break;
      }
    }

    if (!old_id.isEmpty() && (!suitable || old_id != device_info.unique_id())) {
      // If the ID has changed (for example, after it's been mounted), we need
      // to remove the old device.
      devices_.remove(old_id);
      Q_EMIT DeviceRemoved(old_id);

      old_id = QString();
    }

    if (!suitable) return;

    devices_[device_info.unique_id()] = device_info;
  }

  if (old_id.isEmpty()) {
    Q_EMIT DeviceAdded(device_info.unique_id());
  }
  else {
    Q_EMIT DeviceChanged(old_id);
  }

}

void GioLister::MountChanged(GMount *mount) {

  g_object_ref(mount);

  DeviceInfo device_info;
  device_info.ReadMountInfo(mount);
  device_info.ReadVolumeInfo(g_mount_get_volume(mount));
  device_info.ReadDriveInfo(g_mount_get_drive(mount));

  QMetaObject::invokeMethod(this, [this, device_info]() { ChangeMount(device_info); }, Qt::QueuedConnection);

}

// The ID changes when the file system could not be read before, then the device is added again with the new ID, otherwise it's not found by its new ID when it's removed.
void GioLister::ChangeMount(DeviceInfo device_info) {

  // The volume can be removed before the mount is.
  if (!device_info.volume_ptr) return;

  QString id;
  {
    QMutexLocker l(&mutex_);
    id = FindUniqueIdByMount(device_info.mount_ptr);
    if (id.isNull()) return;
  }

  device_info.ReadFilesystemInfo();
  device_info.ReadIpodInfo();

  QString new_id;
  {
    QMutexLocker l(&mutex_);

    // Ignore the change if the new info is useless
    if (device_info.invalid_enclosing_mount || (devices_.value(id).filesystem_size != 0 && device_info.filesystem_size == 0) || (!devices_[id].filesystem_type.isEmpty() && device_info.filesystem_type.isEmpty())) {
      return;
    }

    new_id = device_info.unique_id();
    if (new_id != id) devices_.remove(id);
    devices_[new_id] = device_info;
  }

  if (new_id == id) {
    Q_EMIT DeviceChanged(id);
  }
  else {
    Q_EMIT DeviceRemoved(id);
    Q_EMIT DeviceAdded(new_id);
  }

}

void GioLister::MountRemoved(GMount *mount) {

  ScopedGObject<GMount> mount_ptr;
  mount_ptr.reset(mount);

  QMetaObject::invokeMethod(this, [this, mount_ptr]() {
    QMutexLocker l(&mutex_);
    const QString id = FindUniqueIdByMount(mount_ptr);
    if (id.isNull()) return;
    const ScopedGObject<GVolume> volume_ptr = devices_.value(id).volume_ptr;
    l.unlock();
    RemoveDevice(id);
    QMetaObject::invokeMethod(qApp, [lister = QPointer<GioLister>(this), volume_ptr]() {
      if (lister) lister->VolumeUnmounted(volume_ptr);
    }, Qt::QueuedConnection);
  }, Qt::QueuedConnection);

}

// The volume is still there when it was only unmounted, then it's listed as unmounted, so it can be mounted again, like a volume which was unmounted from the start.
// When the device was unplugged or ejected, the monitor doesn't have the volume any more.
void GioLister::VolumeUnmounted(GVolume *volume) {

  GList *const volumes = g_volume_monitor_get_volumes(monitor_);
  const bool volume_exists = g_list_find(volumes, volume) != nullptr;
  g_list_free_full(volumes, g_object_unref);

  if (volume_exists) VolumeAdded(volume);

}

QString GioLister::DeviceInfo::ConvertAndFree(char *str) {

  QString ret = QString::fromUtf8(str);
  g_free(str);
  return ret;

}

void GioLister::DeviceInfo::ReadMountInfo(GMount *mount) {

  // Get basic information
  mount_ptr.reset_without_add(mount);
  if (!mount) return;

  mount_name = ConvertAndFree(g_mount_get_name(mount));

  // Get the icon name(s)
  mount_icon_names.clear();
  GIcon *icon = g_mount_get_icon(mount);
  if (G_IS_THEMED_ICON(icon)) {
    const char *const *icons = g_themed_icon_get_names(G_THEMED_ICON(icon));
    for (const char *const *p = icons; *p; ++p) {
      mount_icon_names << QString::fromUtf8(*p);
    }
  }
  g_object_unref(icon);

  // Get the mount path
  mount_root_ptr.reset_without_add(g_mount_get_root(mount));
  if (!mount_root_ptr) return;
  mount_path = ConvertAndFree(g_file_get_path(mount_root_ptr));
  mount_uri = ConvertAndFree(g_file_get_uri(mount_root_ptr));

}

// Reads what isn't already known by the mount, this can block.
void GioLister::DeviceInfo::ReadFilesystemInfo() {

  if (!mount_root_ptr) return;

  // Do a sanity check to make sure the root is actually this mount
  // when a device is unmounted GIO sends a changed signal before the removed signal,
  // and we end up reading information about the / filesystem by mistake.
  GError *error = nullptr;
  GMount *actual_mount = g_file_find_enclosing_mount(mount_root_ptr, nullptr, &error);
  if (error || !actual_mount) {
    g_error_free(error);
    invalid_enclosing_mount = true;
  }
  else if (actual_mount) {
    g_object_unref(actual_mount);
  }

#ifdef HAVE_GIO_UNIX
  gchar *root_path = g_file_get_path(mount_root_ptr);
#  ifdef GLIB_VERSION_2_84
  GUnixMountEntry *unix_mount = root_path ? g_unix_mount_entry_for(root_path, nullptr) : nullptr;
#  else
  GUnixMountEntry *unix_mount = root_path ? g_unix_mount_for(root_path, nullptr) : nullptr;
#  endif
  g_free(root_path);
  if (unix_mount) {
    // The GIO's definition of system internal mounts include filesystems like autofs, tmpfs, sysfs, etc,
    // and various system directories, including the root, /boot, /var, /home, etc.
#  ifdef GLIB_VERSION_2_84
    is_system_internal = g_unix_mount_entry_is_system_internal(unix_mount);
    g_unix_mount_entry_free(unix_mount);
#  else
    is_system_internal = g_unix_mount_is_system_internal(unix_mount);
    g_unix_mount_free(unix_mount);
#  endif
    // Although checking most of the internal mounts is safe, we really don't want to touch autofs filesystems, as that would trigger automounting.
    if (is_system_internal) return;
  }
#endif

  // Query the filesystem info for size, free space, and type
  error = nullptr;
  GFileInfo *info = g_file_query_filesystem_info(mount_root_ptr, G_FILE_ATTRIBUTE_FILESYSTEM_SIZE "," G_FILE_ATTRIBUTE_FILESYSTEM_FREE "," G_FILE_ATTRIBUTE_FILESYSTEM_TYPE, nullptr, &error);
  if (error) {
    qLog(Warning) << error->message;
    g_error_free(error);
  }
  else {
    filesystem_size = g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_FILESYSTEM_SIZE);
    filesystem_free = g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_FILESYSTEM_FREE);
    filesystem_type = QString::fromUtf8(g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_FILESYSTEM_TYPE));
    g_object_unref(info);
  }

  // Query the file's info for a filesystem ID
  // Only afc devices (that I know of) give reliably unique IDs
  if (filesystem_type == "afc"_L1) {
    error = nullptr;
    info = g_file_query_info(mount_root_ptr, G_FILE_ATTRIBUTE_ID_FILESYSTEM, G_FILE_QUERY_INFO_NONE, nullptr, &error);
    if (error) {
      qLog(Warning) << error->message;
      g_error_free(error);
    }
    else {
      mount_uuid = QString::fromUtf8(g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILESYSTEM));
      g_object_unref(info);
    }
  }

}

// Reads if the mounted device is an iPod, this can block.
void GioLister::DeviceInfo::ReadIpodInfo() {

  if (mount_path.isEmpty()) return;

  is_ipod = IsIpod(mount_path);
  ipod_icons = GuessIconForPath(mount_path);

}

// Volumes of devices don't always have a drive, GLib's own volume monitor never has any.
// Network shares have no UUID, label or device, except for the path of the share (//server/share), and online accounts have the network class.
bool GioLister::DeviceInfo::IsDeviceVolume(GVolume *volume) {

  if (ConvertAndFree(g_volume_get_identifier(volume, G_VOLUME_IDENTIFIER_KIND_CLASS)) == "network"_L1) return false;

  const QString unix_device = ConvertAndFree(g_volume_get_identifier(volume, G_VOLUME_IDENTIFIER_KIND_UNIX_DEVICE));
  if (!unix_device.isEmpty()) return !unix_device.startsWith("//"_L1);

  return !ConvertAndFree(g_volume_get_uuid(volume)).isEmpty() ||
         !ConvertAndFree(g_volume_get_identifier(volume, G_VOLUME_IDENTIFIER_KIND_UUID)).isEmpty() ||
         !ConvertAndFree(g_volume_get_identifier(volume, G_VOLUME_IDENTIFIER_KIND_LABEL)).isEmpty();

}

void GioLister::DeviceInfo::ReadVolumeInfo(GVolume *volume) {

  volume_ptr.reset_without_add(volume);
  if (!volume) return;

  volume_name = ConvertAndFree(g_volume_get_name(volume));
  volume_uuid = ConvertAndFree(g_volume_get_uuid(volume));
  volume_unix_device = ConvertAndFree(g_volume_get_identifier(volume, G_VOLUME_IDENTIFIER_KIND_UNIX_DEVICE));

  GFile *root = g_volume_get_activation_root(volume);
  if (root) {
    volume_root_uri = ConvertAndFree(g_file_get_uri(root));
    g_object_unref(root);
  }

  volume_is_device = IsDeviceVolume(volume);
  volume_can_eject = g_volume_can_eject(volume);

}

void GioLister::DeviceInfo::ReadDriveInfo(GDrive *drive) {

  drive_ptr.reset_without_add(drive);
  if (!drive) return;

  drive_name = ConvertAndFree(g_drive_get_name(drive));
  drive_removable = g_drive_is_media_removable(drive) || g_drive_is_removable(drive);

}

// You MUST hold the mutex while calling this function
QString GioLister::FindUniqueIdByMount(GMount *mount) const {

  for (const DeviceInfo &device_info : devices_) {
    if (device_info.mount_ptr == mount) return device_info.unique_id();
  }
  return QString();

}

QString GioLister::FindUniqueIdByVolume(GVolume *volume) const {

  for (const DeviceInfo &device_info : devices_) {
    if (device_info.volume_ptr == volume) return device_info.unique_id();
  }
  return QString();

}

// The lister can be deleted before the device is unmounted.
void GioLister::UnmountFinished(const QString &error, DeviceRequest *device_request) {

  const ScopedPtr<DeviceRequest> request(device_request);
  if (!request->lister) return;

  request->lister->DeviceUnmountFinished(request->id);
  if (!error.isEmpty()) {
    Q_EMIT request->lister->DeviceUnmountFailed(request->id, error);
  }

}

void GioLister::VolumeEjectFinished(GObject *object, GAsyncResult *result, gpointer instance) {
  UnmountFinished(OperationFinished<GVolume>(std::bind(g_volume_eject_with_operation_finish, std::placeholders::_1, std::placeholders::_2, std::placeholders::_3), object, result), static_cast<DeviceRequest*>(instance));
}

void GioLister::MountEjectFinished(GObject *object, GAsyncResult *result, gpointer instance) {
  UnmountFinished(OperationFinished<GMount>(std::bind(g_mount_eject_with_operation_finish, std::placeholders::_1, std::placeholders::_2, std::placeholders::_3), object, result), static_cast<DeviceRequest*>(instance));
}

void GioLister::MountUnmountFinished(GObject *object, GAsyncResult *result, gpointer instance) {
  UnmountFinished(OperationFinished<GMount>(std::bind(g_mount_unmount_with_operation_finish, std::placeholders::_1, std::placeholders::_2, std::placeholders::_3), object, result), static_cast<DeviceRequest*>(instance));
}

// The free space is read without the lock, since it can block on a slow device, and the GUI thread reads the device data.
void GioLister::UpdateDeviceFreeSpace(const QString &id) {

  ScopedGObject<GFile> mount_root_ptr;
  {
    QMutexLocker l(&mutex_);
    if (!devices_.contains(id) || !devices_[id].mount_root_ptr || devices_[id].volume_root_uri.startsWith("mtp://"_L1)) return;
    mount_root_ptr = devices_[id].mount_root_ptr;
  }

  GError *error = nullptr;
  GFileInfo *file_info = g_file_query_filesystem_info(mount_root_ptr, G_FILE_ATTRIBUTE_FILESYSTEM_FREE, nullptr, &error);
  if (error) {
    qLog(Warning) << error->message;
    g_error_free(error);
  }
  else {
    const quint64 filesystem_free = g_file_info_get_attribute_uint64(file_info, G_FILE_ATTRIBUTE_FILESYSTEM_FREE);
    g_object_unref(file_info);
    QMutexLocker l(&mutex_);
    // The device might have been removed in the meantime.
    if (!devices_.contains(id)) return;
    devices_[id].filesystem_free = filesystem_free;
  }

  Q_EMIT DeviceChanged(id);

}

bool GioLister::DeviceNeedsMount(const QString &id) {

  QMutexLocker l(&mutex_);
  return devices_.contains(id) && !devices_[id].mount_ptr && !devices_[id].volume_root_uri.startsWith("mtp://"_L1) && !devices_[id].volume_root_uri.startsWith("gphoto2://"_L1);

}

// A device which is already being mounted isn't mounted again, since that fails, and the error would be shown although the device is mounted later.
void GioLister::MountDevice(const QString &id, const int request_id) {

  QMutexLocker l(&mutex_);
  if (!devices_.contains(id)) {
    Q_EMIT DeviceMounted(id, request_id, false);
    return;
  }

  const DeviceInfo device_info = devices_.value(id);
  if (device_info.mount_ptr) {
    // Already mounted
    Q_EMIT DeviceMounted(id, request_id, true);
    return;
  }

  if (mounting_ids_.contains(id)) {
    Q_EMIT DeviceMounted(id, request_id, true);
    return;
  }
  mounting_ids_.insert(id);

  const ScopedGObject<GVolume> volume_ptr = device_info.volume_ptr;
  const DeviceRequest request{this, id};
  QMetaObject::invokeMethod(qApp, [volume_ptr, request]() {
    g_volume_mount(volume_ptr, G_MOUNT_MOUNT_NONE, nullptr, nullptr, VolumeMountFinished, new DeviceRequest(request));
  }, Qt::QueuedConnection);
  Q_EMIT DeviceMounted(id, request_id, true);

}

bool GioLister::CanUnmountDevice(const QString &id) {

  QMutexLocker l(&mutex_);
  if (!devices_.contains(id) || devices_.value(id).volume_root_uri.startsWith("mtp://"_L1)) return false;

  return devices_.value(id).mount_ptr || devices_.value(id).volume_can_eject;

}

// A device which isn't mounted is only ejected.
bool GioLister::UnmountDevice(const QString &id) {

  QMutexLocker l(&mutex_);
  if (!devices_.contains(id) || devices_.value(id).volume_root_uri.startsWith("mtp://"_L1)) return false;

  const DeviceInfo device_info = devices_.value(id);

  if (!device_info.volume_ptr) return false;

  const ScopedGObject<GVolume> volume_ptr = device_info.volume_ptr;
  const ScopedGObject<GMount> mount_ptr = device_info.mount_ptr;
  const DeviceRequest request{this, id};
  QMetaObject::invokeMethod(qApp, [volume_ptr, mount_ptr, request]() {
    if (g_volume_can_eject(volume_ptr)) {
      g_volume_eject_with_operation(volume_ptr, G_MOUNT_UNMOUNT_NONE, nullptr, nullptr, VolumeEjectFinished, new DeviceRequest(request));
    }
    else if (mount_ptr && g_mount_can_eject(mount_ptr)) {
      g_mount_eject_with_operation(mount_ptr, G_MOUNT_UNMOUNT_NONE, nullptr, nullptr, MountEjectFinished, new DeviceRequest(request));
    }
    else if (mount_ptr && g_mount_can_unmount(mount_ptr)) {
      g_mount_unmount_with_operation(mount_ptr, G_MOUNT_UNMOUNT_NONE, nullptr, nullptr, MountUnmountFinished, new DeviceRequest(request));
    }
    else if (request.lister) {
      request.lister->DeviceUnmountFinished(request.id);
      Q_EMIT request.lister->DeviceUnmountFailed(request.id, QString());
    }
  }, Qt::QueuedConnection);

  return true;

}
