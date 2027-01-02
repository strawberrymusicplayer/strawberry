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

#include <algorithm>
#include <utility>
#include <functional>
#include <memory>

#include <QtGlobal>
#include <QApplication>
#include <QObject>
#include <QMetaObject>
#include <QThread>
#include <QtConcurrentRun>
#include <QAbstractItemModel>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QDir>
#include <QList>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QPixmap>
#include <QPainter>
#include <QMessageBox>
#include <QPushButton>

#include "devicemanager.h"

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/database.h"
#include "core/iconloader.h"
#include "core/musicstorage.h"
#include "core/taskmanager.h"
#include "models/simpletreemodel.h"
#include "utilities/strutils.h"
#include "filesystemdevice.h"
#include "connecteddevice.h"
#include "devicelister.h"
#include "devicedatabasebackend.h"
#include "devicestatefiltermodel.h"
#include "deviceinfo.h"

#ifdef HAVE_GIO
#  include "giolister.h"
#endif
#ifdef HAVE_AUDIOCD
#  include "cddalister.h"
#  include "cddadevice.h"
#endif
#ifdef HAVE_UDISKS2
#  include "udisks2lister.h"
#endif
#ifdef HAVE_MTP
#  include "mtpdevice.h"
#endif
#ifdef Q_OS_MACOS
#  include "macosdevicelister.h"
#endif
#ifdef Q_OS_WIN32
#  include "win32devicelister.h"
#endif
#ifdef HAVE_GPOD
#  include "gpoddevice.h"
#endif

using namespace Qt::Literals::StringLiterals;
using std::make_unique;

const int DeviceManager::kDeviceIconSize = 32;
const int DeviceManager::kDeviceIconOverlaySize = 16;

DeviceManager::DeviceManager(const SharedPtr<TaskManager> task_manager,
                             const SharedPtr<Database> database,
                             const SharedPtr<TaggerClient> tagger_client,
                             const SharedPtr<AlbumCoverLoader> albumcover_loader,
                             QObject *parent)
    : SimpleTreeModel<DeviceInfo>(new DeviceInfo(this), parent),
      task_manager_(task_manager),
      database_(database),
      tagger_client_(tagger_client),
      albumcover_loader_(albumcover_loader),
      not_connected_overlay_(IconLoader::Load(u"edit-delete"_s)),
      devices_loaded_(false) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));

  thread_pool_.setMaxThreadCount(1);
  QObject::connect(&*task_manager, &TaskManager::TasksChanged, this, &DeviceManager::TasksChanged);

  // Create the backend in the database thread
  backend_ = make_unique<DeviceDatabaseBackend>();
  backend_->moveToThread(database->thread());
  backend_->Init(database);

  QObject::connect(this, &DeviceManager::DevicesLoaded, this, &DeviceManager::AddDevicesFromDB);

  // This reads from the database and contents on the database mutex, which can be very slow on startup.
  devices_future_ = QtConcurrent::run(&thread_pool_, &DeviceManager::LoadAllDevices, this);

  // This proxy model only shows connected devices
  connected_devices_model_ = new DeviceStateFilterModel(this);
  connected_devices_model_->setSourceModel(this);

// CD devices are detected via the DiskArbitration framework instead on MacOs.
#if defined(HAVE_AUDIOCD) && !defined(Q_OS_MACOS)
  AddLister(new CDDALister);
#endif
#ifdef HAVE_UDISKS2
  AddLister(new Udisks2Lister);
#endif
#ifdef HAVE_GIO
  AddLister(new GioLister);
#endif
#ifdef Q_OS_MACOS
  AddLister(new MacOsDeviceLister);
#endif
#ifdef Q_OS_WIN32
  AddLister(new Win32DeviceLister);
#endif

#ifdef HAVE_AUDIOCD
  AddDeviceClass<CDDADevice>();
#endif

  AddDeviceClass<FilesystemDevice>();

#ifdef HAVE_GPOD
  AddDeviceClass<GPodDevice>();
#endif

#ifdef HAVE_MTP
  AddDeviceClass<MtpDevice>();
#endif

}

DeviceManager::~DeviceManager() {

  for (DeviceLister *lister : std::as_const(listers_)) {
    lister->ShutDown();
    // Stop the lister's thread before deleting it, so it is not still delivering events to the object once the derived destructor has run.
    // Normally Exit() has already moved the lister back to this thread, but this destructor also runs when the event loop ended without that happening.
    lister->StopThread();
    delete lister;
  }
  listers_.clear();

  // A device which failed to connect, and was not deleted yet, is removed from the database when it's deleted, that's done now, while the members used for it still exist.
  failed_devices_.clear();

  delete root_;
  root_ = nullptr;

}

void DeviceManager::Exit() {
  CloseDevices();
}

void DeviceManager::CloseDevices() {

  const QList<DeviceInfo*> devices = root_->children;
  for (DeviceInfo *device_info : devices) {
    if (!device_info->device_) continue;
    if (wait_for_exit_.contains(&*device_info->device_)) continue;
    wait_for_exit_ << &*device_info->device_;
    QObject::connect(&*device_info->device_, &ConnectedDevice::destroyed, this, &DeviceManager::DeviceDestroyed);
    device_info->device_->Close();
  }
  // Devices which failed to connect are already closing, wait until they are deleted.
  for (const SharedPtr<ConnectedDevice> &failed_device : std::as_const(failed_devices_)) {
    if (wait_for_exit_.contains(&*failed_device)) continue;
    wait_for_exit_ << &*failed_device;
    QObject::connect(&*failed_device, &ConnectedDevice::destroyed, this, &DeviceManager::DeviceDestroyed);
  }
  // Devices which are unmounted when they are no longer used are already closed, wait until they are deleted, so the listers are closed after the unmount was requested.
  for (const PendingUnmount &pending_unmount : std::as_const(pending_unmounts_)) {
    if (!pending_unmount.connected_device || wait_for_exit_.contains(pending_unmount.connected_device.data())) continue;
    wait_for_exit_ << pending_unmount.connected_device.data();
    QObject::connect(pending_unmount.connected_device.data(), &ConnectedDevice::destroyed, this, &DeviceManager::DeviceDestroyed);
  }
  // Devices which were forgotten while they were still used are removed from the database when they are deleted, wait until then, otherwise they would be remembered after a restart.
  for (ConnectedDevice *forgotten_device : std::as_const(forgotten_devices_in_use_)) {
    if (wait_for_exit_.contains(forgotten_device)) continue;
    wait_for_exit_ << forgotten_device;
    QObject::connect(forgotten_device, &ConnectedDevice::destroyed, this, &DeviceManager::DeviceDestroyed);
  }
  if (wait_for_exit_.isEmpty()) CloseListers();

}

void DeviceManager::CloseListers() {

  for (DeviceLister *lister : std::as_const(listers_)) {
    if (wait_for_exit_.contains(lister)) continue;
    wait_for_exit_ << lister;
    QObject::connect(lister, &DeviceLister::ExitFinished, this, &DeviceManager::ListerClosed);
    lister->ExitAsync();
  }
  if (wait_for_exit_.isEmpty()) CloseBackend();

}

void DeviceManager::CloseBackend() {

  if (!backend_ || wait_for_exit_.contains(&*backend_)) return;
  wait_for_exit_ << &*backend_;
  QObject::connect(&*backend_, &DeviceDatabaseBackend::ExitFinished, this, &DeviceManager::BackendClosed);
  backend_->ExitAsync();

}

void DeviceManager::BackendClosed() {

  QObject *obj = sender();
  QObject::disconnect(obj, nullptr, this, nullptr);
  qLog(Debug) << obj << "successfully closed.";
  wait_for_exit_.removeAll(obj);
  if (wait_for_exit_.isEmpty()) Q_EMIT ExitFinished();

}

void DeviceManager::ListerClosed() {

  DeviceLister *lister = qobject_cast<DeviceLister*>(sender());
  if (!lister) return;

  QObject::disconnect(lister, nullptr, this, nullptr);
  qLog(Debug) << lister << "successfully closed.";
  wait_for_exit_.removeAll(lister);

  if (wait_for_exit_.isEmpty()) CloseBackend();

}

void DeviceManager::DeviceDestroyed() {

  ConnectedDevice *connected_device = static_cast<ConnectedDevice*>(sender());
  if (!wait_for_exit_.contains(connected_device) || !backend_) return;

  // The unmount of a device which was closed to unmount it, after exiting started, is requested before the listers are closed, otherwise it is requested on a lister which was already closed.
  FinishPendingUnmount(connected_device);

  wait_for_exit_.removeAll(connected_device);
  if (wait_for_exit_.isEmpty()) CloseListers();

}

DeviceDatabaseBackend::DeviceList DeviceManager::LoadAllDevices() {

  Q_ASSERT(QThread::currentThread() != qApp->thread());

  const DeviceDatabaseBackend::DeviceList devices = backend_->GetAllDevices();

  Q_EMIT DevicesLoaded(devices);

  // This is done in a concurrent thread so close the unique DB connection.
  backend_->Close();

  return devices;

}

// A device which is connected before the saved devices are in the list would be added to the database again, so they are added now instead of when DevicesLoaded is delivered.
void DeviceManager::WaitForDevicesLoaded() {

  if (devices_loaded_) return;

  devices_future_.waitForFinished();
  AddDevicesFromDB(devices_future_.result());

}

void DeviceManager::AddDevicesFromDB(const DeviceDatabaseBackend::DeviceList &devices) {

  if (devices_loaded_) return;
  devices_loaded_ = true;

  for (const DeviceDatabaseBackend::Device &device : devices) {
    const QStringList unique_ids = DeviceInfo::SplitUniqueIds(device.unique_id_);
    DeviceInfo *device_info = FindEquivalentDevice(unique_ids);
    const bool has_old_id = !device_info;
    if (has_old_id) device_info = FindAttachedDeviceByOldId(unique_ids, device.size_);
    if (device_info && device_info->database_id_ == -1) {
      qLog(Info) << "Database device linked to physical device:" << device.friendly_name_;
      device_info->database_id_ = device.id_;
      if (has_old_id) backend_->SetUniqueId(device.id_, device_info->SaveToDb().unique_id_);
      // Use the saved settings, the physical device only has the defaults, which would be saved over them when the device properties are saved.
      device_info->friendly_name_ = device.friendly_name_;
      device_info->transcode_mode_ = device.transcode_mode_;
      device_info->transcode_format_ = device.transcode_format_;
      device_info->albumcover_options_ = device.albumcover_options_;
      device_info->icon_name_ = device.icon_name_;
      device_info->InitIcon();
      const QModelIndex idx = ItemToIndex(device_info);
      if (idx.isValid()) {
        Q_EMIT dataChanged(idx, idx);
      }
    }
    else {
      qLog(Info) << "Database device:" << device.friendly_name_;
      beginInsertRows(ItemToIndex(root_), static_cast<int>(root_->children.count()), static_cast<int>(root_->children.count()));
      device_info = new DeviceInfo(DeviceInfo::Type::Device, root_);
      device_info->InitFromDb(device);
      endInsertRows();
    }
  }

}

QVariant DeviceManager::data(const QModelIndex &idx, int role) const {

  if (!idx.isValid() || idx.column() != 0) return QVariant();

  DeviceInfo *device_info = IndexToItem(idx);
  if (!device_info) return QVariant();

  switch (role) {
    case Qt::DisplayRole:{
      QString text;
      if (!device_info->friendly_name_.isEmpty()) {
        text = device_info->friendly_name_;
      }
      else if (device_info->BestBackend()) {
        text = device_info->BestBackend()->unique_id_;
      }

      if (device_info->size_ > 0) {
        text = text + QStringLiteral(" (%1)").arg(Utilities::PrettySize(device_info->size_));
      }
      return text;
    }

    case Qt::DecorationRole:{
      QPixmap pixmap = device_info->icon_.pixmap(kDeviceIconSize);

      if (device_info->backends_.isEmpty() || !device_info->BestBackend() || !device_info->BestBackend()->lister_) {
        // Disconnected but remembered
        QPainter p(&pixmap);
        p.drawPixmap(kDeviceIconSize - kDeviceIconOverlaySize, kDeviceIconSize - kDeviceIconOverlaySize, not_connected_overlay_.pixmap(kDeviceIconOverlaySize));
      }

      return pixmap;
    }

    case Role_FriendlyName:
      return device_info->friendly_name_;

    case Role_UniqueId:
      if (!device_info->BestBackend()) return QString();
      return device_info->BestBackend()->unique_id_;

    case Role_IconName:
      return device_info->icon_name_;

    case Role_Capacity:
    case MusicStorage::Role_Capacity:
      return device_info->size_;

    case Role_FreeSpace:
    case MusicStorage::Role_FreeSpace:
      return ((device_info->BestBackend() && device_info->BestBackend()->lister_) ? device_info->BestBackend()->lister_->DeviceFreeSpace(device_info->BestBackend()->unique_id_) : QVariant());

    case Role_State:
      if (device_info->device_) return QVariant::fromValue(State::Connected);
      if (device_info->BestBackend() && device_info->BestBackend()->lister_) {
        if (device_info->BestBackend()->lister_->DeviceNeedsMount(device_info->BestBackend()->unique_id_)) return QVariant::fromValue(State::NotMounted);
        return QVariant::fromValue(State::NotConnected);
      }
      return QVariant::fromValue(State::Remembered);

    case Role_UpdatingPercentage:
      if (device_info->task_percentage_ == -1) return QVariant();
      return device_info->task_percentage_;

    case MusicStorage::Role_Storage:
      if (!device_info->device_ && device_info->database_id_ != -1) {
        // Connect() can show a warning, while the device can be removed from the model, so the device it returns is used.
        const SharedPtr<ConnectedDevice> connected_device = const_cast<DeviceManager*>(this)->Connect(device_info);
        if (!connected_device) return QVariant();
        return QVariant::fromValue<SharedPtr<MusicStorage>>(connected_device);
      }
      if (!device_info->device_) return QVariant();
      return QVariant::fromValue<SharedPtr<MusicStorage>>(device_info->device_);

    case MusicStorage::Role_StorageForceConnect:
      if (!device_info->BestBackend()) return QVariant();
      if (!device_info->device_) {
        const_cast<DeviceManager*>(this)->WaitForDevicesLoaded();
        // Connect() doesn't connect it then, so tell why, this role is only used when the user opens the device or copies songs to it.
        if (UnmountPending(device_info)) {
          Q_EMIT const_cast<DeviceManager*>(this)->DeviceError(tr("Could not open device \"%1\", it's being safely removed.").arg(device_info->friendly_name_));
          return QVariant();
        }
        // A device which is not attached has no lister, Connect() doesn't connect it.
        if (device_info->database_id_ == -1 && device_info->BestBackend()->lister_ && !device_info->BestBackend()->lister_->DeviceNeedsMount(device_info->BestBackend()->unique_id_)) {
          if (device_info->BestBackend()->lister_->AskForScan(device_info->BestBackend()->unique_id_)) {
            // The device can be removed from the model, which deletes it, while the dialog is open.
            const QPersistentModelIndex persistent_idx(idx);
            ScopedPtr<QMessageBox> dialog(new QMessageBox(QMessageBox::Information, tr("Connect device"), tr("This is the first time you have connected this device.  Strawberry will now scan the device to find music files - this may take some time."), QMessageBox::Cancel));
            QPushButton *pushbutton = dialog->addButton(tr("Connect device"), QMessageBox::AcceptRole);
            dialog->exec();
            if (dialog->clickedButton() != pushbutton) return QVariant();
            if (!persistent_idx.isValid()) return QVariant();
          }
        }
        // Connect() can show a warning, while the device can be removed from the model, so the device it returns is used.
        const SharedPtr<ConnectedDevice> connected_device = const_cast<DeviceManager*>(this)->Connect(device_info);
        if (!connected_device) return QVariant();
        return QVariant::fromValue<SharedPtr<MusicStorage>>(connected_device);
      }
      if (!device_info->device_) return QVariant();
      return QVariant::fromValue<SharedPtr<MusicStorage>>(device_info->device_);

    case Role_MountPath:{
      if (!device_info->device_) return QVariant();

      QString ret = device_info->device_->url().path();
#ifdef Q_OS_WIN32
      if (ret.startsWith(u'/')) ret.remove(0, 1);
#endif
      return QDir::toNativeSeparators(ret);
    }

    case Role_TranscodeMode:
      return static_cast<int>(device_info->transcode_mode_);

    case Role_TranscodeFormat:
      return static_cast<int>(device_info->transcode_format_);

    case Role_AlbumCoverCopy:
      return device_info->albumcover_options_.copy;

    case Role_AlbumCoverType:
      return static_cast<int>(device_info->albumcover_options_.type);

    case Role_AlbumCoverMaxSize:
      return device_info->albumcover_options_.max_size;

    case Role_SongCount:
      if (!device_info->device_) return QVariant();
      return device_info->device_->song_count();

    case Role_CopyMusic:
      if (device_info->BestBackend() && device_info->BestBackend()->lister_) return device_info->BestBackend()->lister_->CopyMusic();
      else return false;

    default:
      return QVariant();
  }

}

void DeviceManager::AddLister(DeviceLister *lister) {

  listers_ << lister;
  QObject::connect(lister, &DeviceLister::DeviceAdded, this, &DeviceManager::PhysicalDeviceAdded);
  QObject::connect(lister, &DeviceLister::DeviceRemoved, this, &DeviceManager::PhysicalDeviceRemoved);
  QObject::connect(lister, &DeviceLister::DeviceChanged, this, &DeviceManager::PhysicalDeviceChanged);
  QObject::connect(lister, &DeviceLister::DeviceMountFailed, this, &DeviceManager::DeviceMountFailed);
  QObject::connect(lister, &DeviceLister::DeviceUnmountFailed, this, &DeviceManager::DeviceUnmountFailed);

  lister->Start();

}

DeviceInfo *DeviceManager::FindDeviceById(const QString &id) const {

  for (DeviceInfo *device_info : std::as_const(root_->children)) {
    for (const DeviceInfo::Backend &backend : std::as_const(device_info->backends_)) {
      if (backend.unique_id_ == id) {
        return device_info;
      }
    }
  }

  return nullptr;

}

DeviceInfo *DeviceManager::FindDeviceByUrl(const QList<QUrl> &urls) const {

  if (urls.isEmpty()) return nullptr;

  for (DeviceInfo *device_info : std::as_const(root_->children)) {
    for (const DeviceInfo::Backend &backend : std::as_const(device_info->backends_)) {
      if (!backend.lister_) continue;
      const QList<QUrl> device_urls = backend.lister_->MakeDeviceUrls(backend.unique_id_);
      for (const QUrl &url : device_urls) {
        if (urls.contains(url)) {
          return device_info;
        }
      }
    }
  }

  return nullptr;

}

DeviceInfo *DeviceManager::FindEquivalentDevice(const QStringList &unique_ids) const {

  for (const QString &unique_id : unique_ids) {
    DeviceInfo *device_info_match = FindDeviceById(unique_id);
    if (device_info_match) {
      return device_info_match;
    }
  }

  return nullptr;

}

// The unique ID of a device can be different from the one it was saved with by an older version, which used the same ID for all partitions of a device.
// So the capacity is compared too, otherwise the settings and songs would be used for another partition.
DeviceInfo *DeviceManager::FindSavedDeviceByOldId(const DeviceLister *lister, const QString &id, const quint64 capacity) const {

  const QString old_id = lister->OldUniqueId(id);
  if (old_id.isEmpty()) return nullptr;

  DeviceInfo *device_info = FindDeviceById(old_id);
  if (!device_info || device_info->database_id_ == -1 || (device_info->size_ != 0 && device_info->size_ != capacity)) return nullptr;

  // The old ID is still used by an attached device.
  for (const DeviceInfo::Backend &backend : std::as_const(device_info->backends_)) {
    if (backend.lister_) return nullptr;
  }

  return device_info;

}

// Finds the device like FindSavedDeviceByOldId(), when it was attached before the saved devices were loaded.
DeviceInfo *DeviceManager::FindAttachedDeviceByOldId(const QStringList &old_unique_ids, const quint64 capacity) const {

  for (DeviceInfo *device_info : std::as_const(root_->children)) {
    if (device_info->database_id_ != -1 || (capacity != 0 && device_info->size_ != capacity)) continue;
    for (const DeviceInfo::Backend &backend : std::as_const(device_info->backends_)) {
      if (!backend.lister_) continue;
      const QString old_id = backend.lister_->OldUniqueId(backend.unique_id_);
      if (!old_id.isEmpty() && old_unique_ids.contains(old_id)) return device_info;
    }
  }

  return nullptr;

}

void DeviceManager::PhysicalDeviceAdded(const QString &id) {

  DeviceLister *lister = qobject_cast<DeviceLister*>(sender());
  if (!lister) return;

  qLog(Info) << "Device added:" << id << lister->DeviceUniqueIDs();

  // Do we have this device already?
  DeviceInfo *device_info = FindDeviceById(id);
  if (!device_info) {
    device_info = FindSavedDeviceByOldId(lister, id, lister->DeviceCapacity(id));
    if (device_info) {
      const QString old_id = lister->OldUniqueId(id);
      for (DeviceInfo::Backend &backend : device_info->backends_) {
        if (backend.unique_id_ == old_id) backend.unique_id_ = id;
      }
      backend_->SetUniqueId(device_info->database_id_, device_info->SaveToDb().unique_id_);
    }
  }
  if (device_info) {
    if (device_info->database_id_ != -1) {
      AddBackendsOfSameDevice(device_info, lister->MakeDeviceUrls(id));
    }
    for (int backend_index = 0; backend_index < device_info->backends_.count(); ++backend_index) {
      if (device_info->backends_[backend_index].unique_id_ == id) {
        device_info->backends_[backend_index].lister_ = lister;
        break;
      }
    }
    // The saved capacity can be outdated.
    const DeviceInfo::Backend *backend = device_info->BestBackend();
    if (backend && backend->lister_ == lister && backend->unique_id_ == id) {
      const quint64 capacity = lister->DeviceCapacity(id);
      if (capacity > 0) device_info->size_ = capacity;
    }
    QModelIndex idx = ItemToIndex(device_info);
    if (idx.isValid()) Q_EMIT dataChanged(idx, idx);
  }
  else {
    // Check if we have another device with the same URL
    device_info = FindDeviceByUrl(lister->MakeDeviceUrls(id));
    if (device_info) {
      // Add this device's lister to the existing device
      device_info->backends_ << DeviceInfo::Backend(lister, id);

      // If the user hasn't saved the device in the DB yet then overwrite the device's name and icon etc.
      if (device_info->database_id_ == -1 && device_info->BestBackend() && device_info->BestBackend()->lister_ == lister) {
        device_info->friendly_name_ = lister->MakeFriendlyName(id);
        device_info->size_ = lister->DeviceCapacity(id);
        device_info->LoadIcon(lister->DeviceIcons(id), device_info->friendly_name_);
      }
      QModelIndex idx = ItemToIndex(device_info);
      if (idx.isValid()) Q_EMIT dataChanged(idx, idx);
    }
    else {
      // It's a completely new device
      beginInsertRows(ItemToIndex(root_), static_cast<int>(root_->children.count()), static_cast<int>(root_->children.count()));
      device_info = new DeviceInfo(DeviceInfo::Type::Device, root_);
      device_info->backends_ << DeviceInfo::Backend(lister, id);
      device_info->friendly_name_ = lister->MakeFriendlyName(id);
      device_info->size_ = lister->DeviceCapacity(id);
      device_info->LoadIcon(lister->DeviceIcons(id), device_info->friendly_name_);
      endInsertRows();
    }
  }

}

void DeviceManager::PhysicalDeviceRemoved(const QString &id) {

  DeviceLister *lister = qobject_cast<DeviceLister*>(sender());

  qLog(Info) << "Device removed:" << id;

  // A device which is unmounted when it is no longer used is not attached any more, so when it is attached again, that is not unmounted.
  for (QHash<ConnectedDevice*, PendingUnmount>::iterator it = pending_unmounts_.begin(); it != pending_unmounts_.end();) {
    if (it->lister == lister && it->unique_id == id) {
      it = pending_unmounts_.erase(it);
    }
    else {
      ++it;
    }
  }

  DeviceInfo *device_info = FindDeviceById(id);
  if (!device_info) return;

  const QModelIndex idx = ItemToIndex(device_info);
  if (!idx.isValid()) return;

  if (device_info->database_id_ != -1) {
    // Keep the structure around, but just "disconnect" it
    for (int backend_index = 0; backend_index < device_info->backends_.count(); ++backend_index) {
      if (device_info->backends_[backend_index].unique_id_ == id) {
        device_info->backends_[backend_index].lister_ = nullptr;
        break;
      }
    }

    if (device_info->device_ && device_info->device_->lister() == lister) {
      device_info->device_->Close();
    }

    if (!device_info->device_) Q_EMIT DeviceDisconnected(idx);

    Q_EMIT dataChanged(idx, idx);
  }
  else {
    // If this was the last lister for the device then remove it from the model
    for (int backend_index = 0; backend_index < device_info->backends_.count(); ++backend_index) {
      if (device_info->backends_[backend_index].unique_id_ == id) {
        device_info->backends_.removeAt(backend_index);
        break;
      }
    }

    // The other backends can be without a lister, like backends of a device which was forgotten, which were not attached, then the device is not attached any more either.
    if (std::none_of(device_info->backends_.cbegin(), device_info->backends_.cend(), [](const DeviceInfo::Backend &backend) { return backend.lister_ != nullptr; })) {
      beginRemoveRows(ItemToIndex(root_), idx.row(), idx.row());
      root_->Delete(device_info->row);
      endRemoveRows();
    }
  }

}

// A saved device might not have the unique ID of each lister, when a lister with an unknown ID was first, the device was added as a new device.
// So when the saved device is attached, the backends of the new device are moved to it, and the new device is removed, unless it's already used or saved.
void DeviceManager::AddBackendsOfSameDevice(DeviceInfo *device_info, const QList<QUrl> &urls) {

  DeviceInfo *new_device_info = FindDeviceByUrl(urls);
  if (!new_device_info || new_device_info == device_info || new_device_info->database_id_ != -1 || new_device_info->device_) return;

  const QModelIndex idx = ItemToIndex(new_device_info);
  if (!idx.isValid()) return;

  const QList<DeviceInfo::Backend> backends = new_device_info->backends_;
  beginRemoveRows(ItemToIndex(root_), idx.row(), idx.row());
  root_->Delete(new_device_info->row);
  endRemoveRows();

  device_info->backends_ << backends;

}

void DeviceManager::PhysicalDeviceChanged(const QString &id) {

  DeviceLister *lister = qobject_cast<DeviceLister*>(sender());
  if (!lister) return;

  DeviceInfo *device_info = FindDeviceById(id);
  if (!device_info) return;

  // Refresh the name, capacity and icon if they come from this lister, but keep them for devices saved in the database, the user can change the name and icon of those.
  const DeviceInfo::Backend *backend = device_info->BestBackend();
  if (device_info->database_id_ == -1 && backend && backend->lister_ == lister && backend->unique_id_ == id) {
    device_info->friendly_name_ = lister->MakeFriendlyName(id);
    device_info->size_ = lister->DeviceCapacity(id);
    device_info->LoadIcon(lister->DeviceIcons(id), device_info->friendly_name_);
  }

  // Free space is read from the lister, so this also updates it for saved devices.
  const QModelIndex idx = ItemToIndex(device_info);
  if (idx.isValid()) Q_EMIT dataChanged(idx, idx);

}

void DeviceManager::DeviceMountFailed(const QString &id, const QString &error) {

  // The device can be unplugged in the meantime.
  const DeviceInfo *device_info = FindDeviceById(id);
  if (!device_info || !device_info->BestBackend() || !device_info->BestBackend()->lister_) return;

  Q_EMIT DeviceError(tr("Could not mount device \"%1\": %2").arg(device_info->friendly_name_, error));

}

// The device is already closed when it's unmounted, so without an error it looks like it can be unplugged.
void DeviceManager::DeviceUnmountFailed(const QString &id, const QString &error) {

  // The device can be unplugged in the meantime.
  const DeviceInfo *device_info = FindDeviceById(id);
  if (!device_info || !device_info->BestBackend() || !device_info->BestBackend()->lister_) return;

  if (error.isEmpty()) {
    Q_EMIT DeviceError(tr("Could not safely remove device \"%1\", it might still be in use.").arg(device_info->friendly_name_));
  }
  else {
    Q_EMIT DeviceError(tr("Could not safely remove device \"%1\": %2").arg(device_info->friendly_name_, error));
  }

}

SharedPtr<ConnectedDevice> DeviceManager::Connect(const QModelIndex &idx) {

  SharedPtr<ConnectedDevice> ret;

  DeviceInfo *device_info = IndexToItem(idx);
  if (!device_info) return ret;

  return Connect(device_info);

}

SharedPtr<ConnectedDevice> DeviceManager::Connect(DeviceInfo *device_info) {

  if (!device_info) {
    return SharedPtr<ConnectedDevice>();
  }

  WaitForDevicesLoaded();

  if (device_info->device_) {  // Already connected
    return device_info->device_;
  }

  if (UnmountPending(device_info)) {
    qLog(Info) << "Not connecting" << device_info->friendly_name_ << "it is being unmounted";
    return SharedPtr<ConnectedDevice>();
  }

  if (!device_info->BestBackend() || !device_info->BestBackend()->lister_) {  // Not physically connected
    return SharedPtr<ConnectedDevice>();
  }

  if (device_info->BestBackend()->lister_->DeviceNeedsMount(device_info->BestBackend()->unique_id_)) {  // Mount the device
    device_info->BestBackend()->lister_->MountDeviceAsync(device_info->BestBackend()->unique_id_);
    return SharedPtr<ConnectedDevice>();
  }

  // Get the device URLs
  const QList<QUrl> urls = device_info->BestBackend()->lister_->MakeDeviceUrls(device_info->BestBackend()->unique_id_);
  if (urls.isEmpty()) return SharedPtr<ConnectedDevice>();

  // The device can be removed from the model, which deletes it, while a warning is shown.
  const QPersistentModelIndex persistent_idx = ItemToIndex(device_info);
  bool warning_shown = false;

  // Take the first URL that we have a handler for
  QUrl device_url;
  for (const QUrl &url : urls) {
    qLog(Info) << "Connecting" << url;

    // Find a device class for this URL's scheme
    if (device_classes_.contains(url.scheme())) {
      device_url = url;
      break;
    }

    // If we get here it means that this URL scheme wasn't supported.
    // If it was "ipod" or "mtp" then the user compiled out support and the device won't work properly.
    // It's only asked once, the device can have more than one URL.
    if ((url.scheme() == "mtp"_L1 || url.scheme() == "gphoto2"_L1) && !warning_shown) {
      warning_shown = true;
      if (QMessageBox::critical(nullptr, tr("This device will not work properly"),
          tr("This is an MTP device, but you compiled Strawberry without libmtp support.") + u"  "_s +
          tr("If you continue, this device will work slowly and songs copied to it may not work."),
              QMessageBox::Abort, QMessageBox::Ignore) == QMessageBox::Abort)
        return SharedPtr<ConnectedDevice>();
    }

    if (url.scheme() == "ipod"_L1) {
      warning_shown = true;
      if (QMessageBox::critical(nullptr, tr("This device will not work properly"),
          tr("This is an iPod, but you compiled Strawberry without libgpod support.") + "  "_L1 +
          tr("If you continue, this device will work slowly and songs copied to it may not work."),
              QMessageBox::Abort, QMessageBox::Ignore) == QMessageBox::Abort)
        return SharedPtr<ConnectedDevice>();
      // All URLs of an iPod have this scheme, so open it as a file system device.
      device_url = QUrl::fromLocalFile(url.path());
      break;
    }
  }

  if (device_url.isEmpty()) {
    // Munge the URL list into a string list
    QStringList url_strings;
    url_strings.reserve(urls.count());
    for (const QUrl &url : urls) {
      url_strings << url.toString();
    }

    Q_EMIT DeviceError(tr("This type of device is not supported: %1").arg(url_strings.join(", "_L1)));
    return SharedPtr<ConnectedDevice>();
  }

  if (warning_shown) {
    if (!persistent_idx.isValid()) return SharedPtr<ConnectedDevice>();
    // The device can also have been connected or disconnected meanwhile.
    if (device_info->device_) return device_info->device_;
    if (!device_info->BestBackend() || !device_info->BestBackend()->lister_) return SharedPtr<ConnectedDevice>();
    // Or closed to unmount it.
    if (UnmountPending(device_info)) return SharedPtr<ConnectedDevice>();
  }

  // The device is stored in the database when it's connected the first time, only after it's known that it can be connected, otherwise a device which was not connected would be remembered.
  const bool first_time = device_info->database_id_ == -1;
  if (first_time) {
    device_info->database_id_ = backend_->AddDevice(device_info->SaveToDb());
    // Without the database row and the device's tables, the device's songs can't be stored, the error is reported by the database.
    if (device_info->database_id_ == -1) {
      return SharedPtr<ConnectedDevice>();
    }
  }

  QMetaObject meta_object = device_classes_.value(device_url.scheme());
  QObject *instance = meta_object.newInstance(
      Q_ARG(QUrl, device_url),
      Q_ARG(DeviceLister*, device_info->BestBackend()->lister_),
      Q_ARG(QString, device_info->BestBackend()->unique_id_),
      Q_ARG(DeviceManager*, this),
      Q_ARG(SharedPtr<TaskManager>, task_manager_),
      Q_ARG(SharedPtr<Database>, database_),
      Q_ARG(SharedPtr<TaggerClient>, tagger_client_),
      Q_ARG(SharedPtr<AlbumCoverLoader>, albumcover_loader_),
      Q_ARG(int, device_info->database_id_),
      Q_ARG(bool, first_time));

  SharedPtr<ConnectedDevice> connected_device = SharedPtr<ConnectedDevice>(qobject_cast<ConnectedDevice*>(instance));
  if (!connected_device) {
    qLog(Warning) << "Could not create device for" << device_url.toString();
    delete instance;
    if (first_time) {
      backend_->RemoveDevice(device_info->database_id_);
      device_info->database_id_ = -1;
    }
    return nullptr;
  }

  bool result = connected_device->Init();
  if (!result) {
    qLog(Warning) << "Could not connect to device" << device_url.toString();
    // A device connected the first time is removed from the database again, after the device was closed, since its collection backend can still use the device's tables until then.
    CloseFailedDevice(connected_device, first_time ? device_info->database_id_ : -1);
    if (first_time) {
      device_info->database_id_ = -1;
    }
    return SharedPtr<ConnectedDevice>();
  }
  device_info->device_ = connected_device;

  QModelIndex idx = ItemToIndex(device_info);
  if (!idx.isValid()) return connected_device;

  Q_EMIT dataChanged(idx, idx);

  QObject::connect(&*device_info->device_, &ConnectedDevice::TaskStarted, this, &DeviceManager::DeviceTaskStarted);
  QObject::connect(&*device_info->device_, &ConnectedDevice::SongCountUpdated, this, &DeviceManager::DeviceSongCountUpdated);
  QObject::connect(&*device_info->device_, &ConnectedDevice::DeviceConnectFinished, this, &DeviceManager::DeviceConnectFinished);
  QObject::connect(&*device_info->device_, &ConnectedDevice::DeviceCloseFinished, this, &DeviceManager::DeviceCloseFinished);
  QObject::connect(&*device_info->device_, &ConnectedDevice::Error, this, &DeviceManager::DeviceError);

  connected_device->ConnectAsync();

  return connected_device;

}

void DeviceManager::CloseFailedDevice(SharedPtr<ConnectedDevice> connected_device, const int remove_database_id) {

  // The collection backend of the device lives in the database thread, and can have queued queries, like counting the songs.
  // Close the device, which moves the backend back to this thread after the queued queries, and keep the device until then, instead of deleting it while a query can still use the backend.
  failed_devices_ << connected_device;
  ConnectedDevice *failed_device = &*connected_device;
  // The device's tables are removed when the device was deleted, after its songs which are still loaded in the thread pool were loaded, like it's done for a forgotten device.
  if (remove_database_id != -1) {
    forgotten_devices_in_use_.insert(failed_device);
    QObject::connect(failed_device, &QObject::destroyed, this, [this, failed_device, remove_database_id]() {
      forgotten_devices_in_use_.remove(failed_device);
      backend_->RemoveDevice(remove_database_id);
    });
  }
  QObject::connect(failed_device, &ConnectedDevice::DeviceCloseFinished, this, [this, failed_device]() {
    // Delete the device after it finished emitting the signal.
    QMetaObject::invokeMethod(this, [this, failed_device]() {
      failed_devices_.removeIf([failed_device](const SharedPtr<ConnectedDevice> device) { return &*device == failed_device; });
    }, Qt::QueuedConnection);
  });
  connected_device->Close();

}

void DeviceManager::DeviceConnectFinished(const QString &id, const bool success) {

  DeviceInfo *device_info = FindDeviceById(id);
  if (!device_info) return;

  QModelIndex idx = ItemToIndex(device_info);
  if (!idx.isValid()) return;

  if (success) {
    if (device_info->device_) device_info->device_->set_connected();
    Q_EMIT DeviceConnected(idx);
  }
  else {
    // A device connected the first time, which can also fail after it was created, like MTP devices and iPods, is removed from the database again when it was closed, see DeviceCloseFinished().
    device_info->device_->Close();
  }

}

void DeviceManager::DeviceCloseFinished(const QString &id) {

  DeviceInfo *device_info = FindDeviceById(id);
  if (!device_info) return;

  // The device can still be used, like for copying or deleting files, it is kept until then.
  SharedPtr<ConnectedDevice> connected_device = std::move(device_info->device_);

  // Unmounting and forgetting only apply to this close, the device info is kept while the device is still attached or remembered, so a later close must not unmount or forget the device again.
  const bool unmount = device_info->unmount_;
  // A device connected the first time which didn't finish connecting, because connecting failed, or it was closed while connecting, like when it was unplugged while the songs of an MTP device or iPod were loaded, is not remembered.
  const bool forget = device_info->forget_ || (connected_device && connected_device->first_time() && !connected_device->connected());
  device_info->unmount_ = false;
  device_info->forget_ = false;

  const QModelIndex idx = ItemToIndex(device_info);
  if (!idx.isValid()) return;

  // The unmount is pending before the device is reported as disconnected, otherwise it can be connected again while it is reported, and that is unmounted when the old device is no longer used.
  if (unmount && device_info->BestBackend() && device_info->BestBackend()->lister_) {
    DeviceLister *lister = device_info->BestBackend()->lister_;
    const QString unique_id = device_info->BestBackend()->unique_id_;
    // Files can still be copied to the device or deleted from it, so it is unmounted when the device was deleted, which is right away when it is not used any more, otherwise it is unmounted in the middle of copying.
    if (connected_device) {
      // Until then, the device is not connected again, and removing it again doesn't unmount it right away, otherwise the device is unmounted while it is still used.
      ConnectedDevice *pending_device = &*connected_device;
      pending_unmounts_.insert(pending_device, PendingUnmount{connected_device.get(), lister, unique_id});
      QObject::connect(pending_device, &QObject::destroyed, this, [this, pending_device]() { FinishPendingUnmount(pending_device); });
    }
    else {
      lister->UnmountDeviceAsync(unique_id);
    }
  }

  // The device is removed from the database before it's reported as disconnected, otherwise it can be connected again while it's reported, and the new device would use the database entry which is removed.
  if (forget) {
    RemoveFromDB(device_info, connected_device);
  }

  // The device can be connected again while it's reported, and removed while a warning is shown for it then, the device info is deleted when it's not remembered, so it's found again with the index.
  const QPersistentModelIndex persistent_idx(idx);

  Q_EMIT DeviceDisconnected(idx);
  if (!persistent_idx.isValid()) return;

  Q_EMIT dataChanged(persistent_idx, persistent_idx);
  if (!persistent_idx.isValid()) return;

  device_info = IndexToItem(persistent_idx);
  if (!device_info) return;

  // When the device was connected again while it was reported, it was added to the database again, and it's kept.
  if (forget && device_info->database_id_ == -1 && !device_info->device_) {
    RemoveForgottenDevice(device_info);
  }

}

// The device is either closed to unmount it and still used, or it's being unmounted by its lister, which can take a while.
bool DeviceManager::UnmountPending(const DeviceInfo *device_info) const {

  if (std::any_of(device_info->backends_.cbegin(), device_info->backends_.cend(), [](const DeviceInfo::Backend &backend) { return backend.lister_ && backend.lister_->IsUnmountingDevice(backend.unique_id_); })) {
    return true;
  }

  return std::any_of(pending_unmounts_.cbegin(), pending_unmounts_.cend(), [device_info](const PendingUnmount &pending_unmount) {
    return std::any_of(device_info->backends_.cbegin(), device_info->backends_.cend(), [&pending_unmount](const DeviceInfo::Backend &backend) {
      return backend.unique_id_ == pending_unmount.unique_id;
    });
  });

}

void DeviceManager::FinishPendingUnmount(ConnectedDevice *connected_device) {

  // The pointer is only used as a key, the device is deleted.
  // The device was removed while it was used, then the unmount is not pending any more, and a device attached after that is not unmounted.
  const PendingUnmount pending_unmount = pending_unmounts_.take(connected_device);
  if (pending_unmount.lister) {
    pending_unmount.lister->UnmountDeviceAsync(pending_unmount.unique_id);
  }

}

DeviceInfo *DeviceManager::GetDevice(const QModelIndex &idx) const {

  DeviceInfo *device_info = IndexToItem(idx);
  return device_info;

}

SharedPtr<ConnectedDevice> DeviceManager::GetConnectedDevice(const QModelIndex &idx) const {

  SharedPtr<ConnectedDevice> connected_device;
  DeviceInfo *device_info = IndexToItem(idx);
  if (!device_info) return connected_device;
  return device_info->device_;

}

SharedPtr<ConnectedDevice> DeviceManager::GetConnectedDevice(DeviceInfo *device_info) const {

  SharedPtr<ConnectedDevice> connected_device;
  if (!device_info) return connected_device;
  return device_info->device_;

}

int DeviceManager::GetDatabaseId(const QModelIndex &idx) const {

  if (!idx.isValid()) return -1;

  DeviceInfo *device_info = IndexToItem(idx);
  if (!device_info) return -1;
  return device_info->database_id_;

}

DeviceLister *DeviceManager::GetLister(const QModelIndex &idx) const {

  if (!idx.isValid()) return nullptr;

  DeviceInfo *device_info = IndexToItem(idx);
  if (!device_info || !device_info->BestBackend()) return nullptr;
  return device_info->BestBackend()->lister_;

}

// A connected device is closed, also when its lister doesn't unmount it.
bool DeviceManager::CanUnmount(const QModelIndex &idx) const {

  DeviceLister *lister = GetLister(idx);
  if (!lister) return false;

  return GetConnectedDevice(idx) || lister->CanUnmountDevice(idx.data(Role_UniqueId).toString());

}

void DeviceManager::Disconnect(DeviceInfo *device_info, const QModelIndex &idx) {

  Q_UNUSED(idx);

  device_info->device_->Close();

}

void DeviceManager::Forget(const QModelIndex &idx) {

  if (!idx.isValid()) return;

  DeviceInfo *device_info = IndexToItem(idx);
  if (!device_info) return;

  if (device_info->database_id_ == -1) return;

  if (device_info->device_) {
    device_info->forget_ = true;
    Disconnect(device_info, idx);
  }
  else {
    RemoveFromDB(device_info);
    RemoveForgottenDevice(device_info);
  }

}

void DeviceManager::RemoveFromDB(DeviceInfo *device_info, const SharedPtr<ConnectedDevice> connected_device) {

  const int database_id = device_info->database_id_;
  device_info->database_id_ = -1;
  if (database_id == -1) return;

  // The device can still be used, like for copying files to it, then its songs are still written to its tables, so they're removed when the device was deleted, which is right away when it's not used any more.
  // The device info doesn't have the database entry any more, so a device connected again gets a new one.
  if (connected_device) {
    ConnectedDevice *forgotten_device = &*connected_device;
    forgotten_devices_in_use_.insert(forgotten_device);
    QObject::connect(forgotten_device, &QObject::destroyed, this, [this, forgotten_device, database_id]() {
      forgotten_devices_in_use_.remove(forgotten_device);
      backend_->RemoveDevice(database_id);
    });
  }
  else {
    backend_->RemoveDevice(database_id);
  }

}

// Removes a device which was removed from the database from the list when it's not attached, otherwise sets the name and icon back to the ones from the lister, and the options back to the defaults.
void DeviceManager::RemoveForgottenDevice(DeviceInfo *device_info) {

  const QModelIndex idx = ItemToIndex(device_info);
  if (!idx.isValid()) return;

  if (!device_info->BestBackend() || !device_info->BestBackend()->lister_) {  // It's not attached any more so remove it from the list
    beginRemoveRows(ItemToIndex(root_), idx.row(), idx.row());
    root_->Delete(device_info->row);
    endRemoveRows();
  }
  else {  // It's still attached, set the name, icon and options back to what they were originally
    const QString id = device_info->BestBackend()->unique_id_;

    device_info->friendly_name_ = device_info->BestBackend()->lister_->MakeFriendlyName(id);
    device_info->LoadIcon(device_info->BestBackend()->lister_->DeviceIcons(id), device_info->friendly_name_);
    device_info->transcode_mode_ = MusicStorage::TranscodeMode::Transcode_Unsupported;
    device_info->transcode_format_ = Song::FileType::Unknown;
    device_info->albumcover_options_ = MusicStorage::AlbumCoverOptions();
    Q_EMIT dataChanged(idx, idx);
  }

}

void DeviceManager::SetDeviceOptions(const QModelIndex &idx, const QString &friendly_name, const QString &icon_name, const MusicStorage::TranscodeMode mode, const Song::FileType format, const MusicStorage::AlbumCoverOptions &albumcover_options) {

  if (!idx.isValid()) return;

  DeviceInfo *device_info = IndexToItem(idx);
  if (!device_info) return;

  device_info->friendly_name_ = friendly_name;
  device_info->LoadIcon(QVariantList() << icon_name, friendly_name);
  device_info->transcode_mode_ = mode;
  device_info->transcode_format_ = format;
  device_info->albumcover_options_ = albumcover_options;

  Q_EMIT dataChanged(idx, idx);

  if (device_info->database_id_ != -1) {
    backend_->SetDeviceOptions(device_info->database_id_, friendly_name, icon_name, mode, format, albumcover_options);
  }

}

void DeviceManager::DeviceTaskStarted(const int id) {

  ConnectedDevice *device = qobject_cast<ConnectedDevice*>(sender());
  if (!device) return;

  for (DeviceInfo *device_info : std::as_const(root_->children)) {
    if (device_info->device_ && &*device_info->device_ == device) {
      QModelIndex index = ItemToIndex(device_info);
      if (!index.isValid()) continue;
      active_tasks_[id] = index;
      device_info->task_percentage_ = 0;
      Q_EMIT dataChanged(index, index);
      return;
    }
  }

}

void DeviceManager::TasksChanged() {

  const QList<TaskManager::Task> tasks = task_manager_->GetTasks();
  QList<QPersistentModelIndex> finished_tasks = active_tasks_.values();

  for (const TaskManager::Task &task : tasks) {
    if (!active_tasks_.contains(task.id)) continue;

    const QPersistentModelIndex idx = active_tasks_.value(task.id);
    if (!idx.isValid()) continue;

    DeviceInfo *device_info = IndexToItem(idx);
    if (!device_info) continue;
    device_info->task_percentage_ = std::max(task.percentage(), 0);

    Q_EMIT dataChanged(idx, idx);
    finished_tasks.removeAll(idx);

  }

  for (const QPersistentModelIndex &idx : std::as_const(finished_tasks)) {

    if (!idx.isValid()) continue;

    DeviceInfo *device_info = IndexToItem(idx);
    if (!device_info) continue;

    device_info->task_percentage_ = -1;
    Q_EMIT dataChanged(idx, idx);

    active_tasks_.remove(active_tasks_.key(idx));
  }

}

void DeviceManager::UnmountAsync(const QModelIndex &idx) {

  if (!QMetaObject::invokeMethod(this, "Unmount", Q_ARG(QModelIndex, idx))) {
    qLog(Error) << "Failed to invoke Unmount.";
  }

}

void DeviceManager::Unmount(const QModelIndex &idx) {

  if (!idx.isValid()) return;

  DeviceInfo *device_info = IndexToItem(idx);
  if (!device_info) return;

  // A saved device which is attached but not connected is unmounted by its lister too.
  if (device_info->device_) {
    device_info->unmount_ = true;
    Disconnect(device_info, idx);
  }
  // The device is already being unmounted.
  else if (UnmountPending(device_info)) {
    return;
  }
  else if (device_info->BestBackend() && device_info->BestBackend()->lister_) {
    device_info->BestBackend()->lister_->UnmountDeviceAsync(device_info->BestBackend()->unique_id_);
  }

}

void DeviceManager::DeviceSongCountUpdated(const int count) {

  Q_UNUSED(count);

  ConnectedDevice *connected_device = qobject_cast<ConnectedDevice*>(sender());
  if (!connected_device) return;

  DeviceInfo *device_info = FindDeviceById(connected_device->unique_id());
  if (!device_info) return;

  QModelIndex idx = ItemToIndex(device_info);
  if (!idx.isValid()) return;

  Q_EMIT dataChanged(idx, idx);

}

QString DeviceManager::DeviceNameByID(const QString &unique_id) {

  DeviceInfo *device_info = FindDeviceById(unique_id);
  if (!device_info) return QString();

  QModelIndex idx = ItemToIndex(device_info);
  if (!idx.isValid()) return QString();

  return data(idx, DeviceManager::Role_FriendlyName).toString();

}
