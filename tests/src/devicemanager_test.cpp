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

#include <atomic>
#include <memory>
#include <functional>
#include <optional>

#include "gtest_include.h"

#include <gst/gst.h>

#include <QtGlobal>
#include <QAction>
#include <QApplication>
#include <QContextMenuEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QMessageBox>
#include <QModelIndex>
#include <QModelIndexList>
#include <QMutexLocker>
#include <QMutex>
#include <QAbstractButton>
#include <QList>
#include <QMetaObject>
#include <QPersistentModelIndex>
#include <QPoint>
#include <QPointer>
#include <QFutureWatcher>
#include <QItemSelectionModel>
#include <QScopeGuard>
#include <QSemaphore>
#include <QThreadPool>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QVariantMap>
#include <QWidget>

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "core/musicstorage.h"
#include "core/song.h"
#include "core/taskmanager.h"
#include "covermanager/albumcoverloader.h"
#include "collection/collectionbackend.h"
#include "collection/collectiondirectory.h"
#include "collection/collectionmodel.h"
#include "device/connecteddevice.h"
#include "device/devicedatabasebackend.h"
#include "device/deviceinfo.h"
#include "device/devicelister.h"
#include "device/devicemanager.h"
#include "device/devicestatefiltermodel.h"
#include "device/deviceview.h"
#include "organize/organizedialog.h"
#include "tagger/taggerclient.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

// Declared at file scope so that DeviceManager's "friend class DeviceManagerTestAccess;" resolves to this class.
class DeviceManagerTestAccess {
 public:
  // The device manager owns the lister, and starts it in its own thread.
  static void AddLister(DeviceManager &device_manager, DeviceLister *lister) { device_manager.AddLister(lister); }
  // Like when it was built without support for the devices with the URL scheme.
  static void RemoveDeviceClass(DeviceManager &device_manager, const QString &scheme) { device_manager.device_classes_.remove(scheme); }
  static void CloseFailedDevice(DeviceManager &device_manager, const SharedPtr<ConnectedDevice> connected_device, const int remove_database_id) { device_manager.CloseFailedDevice(connected_device, remove_database_id); }
};

namespace {

// A lister which counts how many times the URLs of the device are requested, which is done when connecting it, without giving URLs, so no device is created.
class TestLister : public DeviceLister {
 public:
  QStringList DeviceUniqueIDs() override { return QStringList(); }
  QVariantList DeviceIcons(const QString &id) override {
    Q_UNUSED(id)
    return QVariantList();
  }
  QString DeviceManufacturer(const QString &id) override {
    Q_UNUSED(id)
    return QString();
  }
  QString DeviceModel(const QString &id) override {
    Q_UNUSED(id)
    return QString();
  }
  quint64 DeviceCapacity(const QString &id) override {
    Q_UNUSED(id)
    return capacity;
  }
  quint64 DeviceFreeSpace(const QString &id) override {
    Q_UNUSED(id)
    return 0;
  }
  QVariantMap DeviceHardwareInfo(const QString &id) override {
    Q_UNUSED(id)
    return QVariantMap();
  }
  QString MakeFriendlyName(const QString &id) override {
    Q_UNUSED(id)
    return QString();
  }
  QList<QUrl> MakeDeviceUrls(const QString &id) override {
    Q_UNUSED(id)
    ++connect_requests;
    return urls;
  }
  bool DeviceNeedsMount(const QString &id) override { return unmounted_volumes.contains(id); }
  bool CanUnmountDevice(const QString &id) override { return !unmounted_volumes.contains(id); }
  int MountDeviceAsync(const QString &id) override {
    mounted_ids << id;
    return 0;
  }
  void UpdateDeviceFreeSpace(const QString &id) override { Q_UNUSED(id) }
  bool UnmountDevice(const QString &id) override {
    unmounted_ids << id;
    return unmount_is_slow;
  }

  using DeviceLister::DeviceUnmountFinished;

  QString OldUniqueId(const QString &id) const override { return id.contains(u'/') ? id.section(u'/', 0, 0) : QString(); }

  quint64 capacity = 0;
  std::atomic<int> connect_requests = 0;
  bool unmount_is_slow = false;
  QStringList unmounted_ids;
  QStringList unmounted_volumes;
  QStringList mounted_ids;
  QList<QUrl> urls;

 protected:
  bool Init() override { return true; }
};

// The order of the requests to a lister which runs in its own thread, the lister is deleted by the device manager, the order is kept.
struct ListerEvents {
  QMutex mutex;
  QStringList events;
  QStringList Events() {
    QMutexLocker l(&mutex);
    return events;
  }
};

class EventsLister : public TestLister {
 public:
  explicit EventsLister(const SharedPtr<ListerEvents> &lister_events) : lister_events_(lister_events) {}
  bool UnmountDevice(const QString &id) override {
    QMutexLocker l(&lister_events_->mutex);
    lister_events_->events << u"unmount "_s + id;
    return false;
  }
  void ShutDown() override {
    QMutexLocker l(&lister_events_->mutex);
    lister_events_->events << u"shutdown"_s;
  }

 private:
  SharedPtr<ListerEvents> lister_events_;
};

// A device which is connected without a real device.
class TestDevice : public ConnectedDevice {
 public:
  using ConnectedDevice::ConnectedDevice;
  using ConnectedDevice::InitBackendDirectory;

  bool Init() override { return true; }
  bool CopyToStorage(const CopyJob &job, QString &error_text) override {
    Q_UNUSED(job)
    Q_UNUSED(error_text)
    return true;
  }
  bool DeleteFromStorage(const DeleteJob &job) override {
    Q_UNUSED(job)
    return true;
  }

  bool CanDeleteSongs() const override { return can_delete_songs; }
  QString LocalPath() const override { return local_path; }
  bool SongsAreLocalFiles() const override { return songs_are_local_files || ConnectedDevice::SongsAreLocalFiles(); }

  SharedPtr<CollectionBackend> backend() const { return collection_backend_; }

  bool can_delete_songs = true;
  QString local_path;
  bool songs_are_local_files = false;
};

class DeviceManagerTest : public ::testing::Test {
 protected:
  void SetUp() override {

    gst_init(nullptr, nullptr);
    ASSERT_TRUE(temp_dir_.isValid());

    task_manager_ = make_shared<TaskManager>();
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    tagger_client_ = make_shared<TaggerClient>();
    albumcover_loader_ = make_shared<AlbumCoverLoader>(tagger_client_);

    // The device is loaded from the database to have it in the model, then it is made a device which was never connected.
    DeviceDatabaseBackend backend;
    backend.Init(database_);
    DeviceDatabaseBackend::Device device;
    device.unique_id_ = u"test"_s;
    device.friendly_name_ = u"Test"_s;
    ASSERT_NE(-1, backend.AddDevice(device));

    device_manager_ = make_shared<DeviceManager>(task_manager_, database_, tagger_client_, albumcover_loader_);
    // The listers of this computer can add its devices before the device is loaded from the database, so the device is found by its unique ID, not by its row.
    ASSERT_TRUE(WaitFor([this]() { return TestDeviceIndex().isValid(); }));
    index_ = TestDeviceIndex();

    DeviceInfo *device_info = device_manager_->GetDevice(index_);
    ASSERT_TRUE(device_info);
    device_info->database_id_ = -1;
    // The device loaded from the database has a backend without a lister, which is replaced by the backend of the attached device.
    device_info->backends_ = QList<DeviceInfo::Backend>() << DeviceInfo::Backend(&lister_, u"test"_s);

  }

  void TearDown() override {
    if (index_.isValid()) {
      device_manager_->GetDevice(index_)->backends_.clear();
    }
    device_manager_.reset();
    QCoreApplication::processEvents();
    database_->Close();
  }

  QModelIndex TestDeviceIndex() const { return DeviceIndex(u"test"_s); }

  QModelIndex DeviceIndex(const QString &id) const {
    for (int row = 0; row < device_manager_->rowCount(QModelIndex()); ++row) {
      const QModelIndex idx = device_manager_->index(row, 0, QModelIndex());
      if (idx.data(DeviceManager::Role_UniqueId).toString() == id) return idx;
    }
    return QModelIndex();
  }

  static bool WaitFor(const std::function<bool()> &condition) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
      if (timer.elapsed() > 10000) return false;
      QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    return true;
  }

  // Waits for the dialog asking to connect the device, runs the action while it is open, then clicks "Connect device".
  void ConnectWhenAsked(const std::function<void()> &action) { ClickWhenAsked(QMessageBox::AcceptRole, action); }

  void ClickWhenAsked(const QMessageBox::ButtonRole button_role, const std::function<void()> &action) {
    QTimer *timer = new QTimer(&*device_manager_);
    QObject::connect(timer, &QTimer::timeout, timer, [this, timer, button_role, action]() {
      QMessageBox *messagebox = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
      if (!messagebox) return;
      timer->stop();
      timer->deleteLater();
      asked_ = true;
      action();
      // The URLs are also requested when the real listers add devices of this computer, so only the requests after this are counted.
      connect_requests_when_asked_ = lister_.connect_requests.load();
      for (QAbstractButton *button : messagebox->buttons()) {
        if (messagebox->buttonRole(button) == button_role) button->click();
      }
    });
    timer->start(10);
  }

  // Connects the device, and closes it to unmount it, like safely removing it does when the device has been closed.
  SharedPtr<TestDevice> ConnectTestDevice() {
    DeviceInfo *device_info = device_manager_->GetDevice(index_);
    if (!device_info) return SharedPtr<TestDevice>();
    device_info->database_id_ = 1;
    SharedPtr<TestDevice> device = make_shared<TestDevice>(QUrl(u"test:device"_s), &lister_, u"test"_s, &*device_manager_, task_manager_, database_, tagger_client_, albumcover_loader_, 1, false);
    device_info->device_ = device;
    device_info->unmount_ = true;
    return device;
  }

  // Waits for the warning shown for the device, and clicks "Abort".
  void AbortWhenWarned() {
    QTimer *timer = new QTimer(&*device_manager_);
    QObject::connect(timer, &QTimer::timeout, timer, [this, timer]() {
      QMessageBox *messagebox = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
      if (!messagebox) return;
      timer->stop();
      timer->deleteLater();
      asked_ = true;
      messagebox->button(QMessageBox::Abort)->click();
    });
    timer->start(10);
  }

  // Clicks "Ignore" in each warning shown for the device, until the returned timer is deleted.
  std::unique_ptr<QTimer> IgnoreWarnings() {
    std::unique_ptr<QTimer> timer = std::make_unique<QTimer>();
    QObject::connect(timer.get(), &QTimer::timeout, timer.get(), [this, ignored = QPointer<QMessageBox>()]() mutable {
      QMessageBox *messagebox = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
      if (!messagebox || messagebox == ignored) return;
      ignored = messagebox;
      ++warnings_;
      messagebox->button(QMessageBox::Ignore)->click();
    });
    timer->start(10);
    return timer;
  }

  // The number of devices stored in the database, the device added in SetUp() is one.
  int DevicesInDatabase() const {
    DeviceDatabaseBackend backend;
    backend.Init(database_);
    return static_cast<int>(backend.GetAllDevices().count());
  }

  // Starts again with the saved device, and attaches it without processing events, so the saved devices are not in the list yet.
  void AttachDeviceBeforeDevicesAreLoaded() {
    device_manager_->GetDevice(index_)->backends_.clear();
    device_manager_ = make_shared<DeviceManager>(task_manager_, database_, tagger_client_, albumcover_loader_);
    TestLister *lister = new TestLister;
    lister->urls << QUrl::fromLocalFile(temp_dir_.path());
    DeviceManagerTestAccess::AddLister(*device_manager_, lister);
    Q_EMIT lister->DeviceAdded(u"test"_s);
    index_ = TestDeviceIndex();
  }

  void DeviceCloseFinished() {
    QMetaObject::invokeMethod(&*device_manager_, "DeviceCloseFinished", Qt::DirectConnection, Q_ARG(QString, u"test"_s));
  }

  QTemporaryDir temp_dir_;
  SharedPtr<TaskManager> task_manager_;
  SharedPtr<Database> database_;
  SharedPtr<TaggerClient> tagger_client_;
  SharedPtr<AlbumCoverLoader> albumcover_loader_;
  SharedPtr<DeviceManager> device_manager_;
  QPersistentModelIndex index_;
  TestLister lister_;
  bool asked_ = false;
  int connect_requests_when_asked_ = 0;
  int warnings_ = 0;
};

TEST_F(DeviceManagerTest, ConnectingNewDeviceAsksAndConnects) {

  ConnectWhenAsked([]() {});

  device_manager_->data(index_, MusicStorage::Role_StorageForceConnect);

  EXPECT_TRUE(asked_);
  EXPECT_EQ(connect_requests_when_asked_ + 1, lister_.connect_requests.load());

}

// Regression test: the device was used after it was deleted, when it was removed while the dialog asking to connect it was open.
TEST_F(DeviceManagerTest, DeviceRemovedWhileAskingIsNotConnected) {

  ConnectWhenAsked([this]() {
    QMetaObject::invokeMethod(&*device_manager_, "PhysicalDeviceRemoved", Qt::DirectConnection, Q_ARG(QString, u"test"_s));
  });

  const QVariant storage = device_manager_->data(index_, MusicStorage::Role_StorageForceConnect);

  EXPECT_TRUE(asked_);
  EXPECT_FALSE(index_.isValid());
  EXPECT_FALSE(storage.value<SharedPtr<MusicStorage>>());
  EXPECT_EQ(connect_requests_when_asked_, lister_.connect_requests.load());

}

// Regression test: when a forgotten device had a backend which was not attached, removing the attached backend kept the device without a lister, and connecting it crashed.
TEST_F(DeviceManagerTest, ForgottenDeviceIsRemovedWithLastAttachedBackend) {

  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  ASSERT_TRUE(device_info);
  device_info->backends_ = QList<DeviceInfo::Backend>() << DeviceInfo::Backend(nullptr, u"other"_s) << DeviceInfo::Backend(&lister_, u"test"_s);

  QMetaObject::invokeMethod(&*device_manager_, "PhysicalDeviceRemoved", Qt::DirectConnection, Q_ARG(QString, u"test"_s));

  EXPECT_FALSE(index_.isValid());

}

// Regression test: the index from before the question was asked was used to remove the device, so the wrong row was removed when a device above it was removed while the question was open.
TEST_F(DeviceManagerTest, ForgottenDeviceIsRemovedFromItsRowWhenRowsChangeWhileAsking) {

  // The device of the fixture isn't remembered, so it's removed from the list when it's unplugged, the other device is remembered and below it.
  TestLister *lister = new TestLister;
  DeviceManagerTestAccess::AddLister(*device_manager_, lister);
  Q_EMIT lister->DeviceAdded(u"other"_s);
  QPersistentModelIndex other_index;
  ASSERT_TRUE(WaitFor([this, &other_index]() {
    other_index = DeviceIndex(u"other"_s);
    return other_index.isValid();
  }));
  ASSERT_GT(other_index.row(), index_.row());
  DeviceDatabaseBackend backend;
  backend.Init(database_);
  DeviceDatabaseBackend::Device device;
  device.unique_id_ = u"other"_s;
  device.friendly_name_ = u"Other"_s;
  const int database_id = backend.AddDevice(device);
  ASSERT_NE(-1, database_id);
  device_manager_->GetDevice(other_index)->database_id_ = database_id;

  DeviceView view;
  view.Init(task_manager_, tagger_client_, device_manager_, nullptr);
  const QModelIndexList view_indexes = view.model()->match(view.model()->index(0, 0), DeviceManager::Role_UniqueId, u"other"_s, 1, Qt::MatchExactly);
  ASSERT_EQ(1, view_indexes.count());
  view.setCurrentIndex(view_indexes.first());

  QAction *forget_action = nullptr;
  {
    const QPoint pos = view.visualRect(view_indexes.first()).center();
#if QT_VERSION >= QT_VERSION_CHECK(6, 13, 0)
    QContextMenuEvent e(pos, view.viewport()->mapToGlobal(pos));
#else
    QContextMenuEvent e(QContextMenuEvent::Mouse, pos, view.viewport()->mapToGlobal(pos));
#endif
    QCoreApplication::sendEvent(view.viewport(), &e);
    QWidget *popup = QApplication::activePopupWidget();
    ASSERT_TRUE(popup);
    const QList<QAction*> actions = popup->actions();
    for (QAction *action : actions) {
      if (action->text() == u"Forget device"_s) forget_action = action;
    }
    popup->close();
  }
  ASSERT_TRUE(forget_action);
  ASSERT_TRUE(forget_action->isEnabled());

  QStringList removed_devices;
  QObject::connect(&*device_manager_, &DeviceManager::rowsAboutToBeRemoved, &view, [this, &other_index, &removed_devices](const QModelIndex &parent, const int first, const int last) {
    Q_UNUSED(last)
    const QModelIndex idx = device_manager_->index(first, 0, parent);
    if (!idx.isValid()) removed_devices << u"row which doesn't exist"_s;
    else if (idx == index_) removed_devices << u"test"_s;
    else if (idx == other_index) removed_devices << u"other"_s;
    else removed_devices << u"another device"_s;
  });

  ClickWhenAsked(QMessageBox::DestructiveRole, [this]() {
    QMetaObject::invokeMethod(&*device_manager_, "PhysicalDeviceRemoved", Qt::DirectConnection, Q_ARG(QString, u"test"_s));
    QMetaObject::invokeMethod(&*device_manager_, "PhysicalDeviceRemoved", Qt::DirectConnection, Q_ARG(QString, u"other"_s));
  });
  forget_action->trigger();

  EXPECT_TRUE(asked_);
  EXPECT_EQ(QStringList() << u"test"_s << u"other"_s, removed_devices);
  EXPECT_FALSE(other_index.isValid());
  EXPECT_FALSE(DeviceIndex(u"other"_s).isValid());
  EXPECT_TRUE(view.model()->match(view.model()->index(0, 0), DeviceManager::Role_UniqueId, u"other"_s, 1, Qt::MatchExactly).isEmpty());

}

// Regression test: songs could be copied to a device which wasn't mounted, which only mounted it, for a saved device already when it was selected.
TEST_F(DeviceManagerTest, UnmountedDeviceIsNotInConnectedDevices) {

  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  device_info->database_id_ = 1;
  device_info->friendly_name_ = u"Saved"_s;
  device_info->backends_ = QList<DeviceInfo::Backend>() << DeviceInfo::Backend(nullptr, u"saved"_s);

  TestLister *lister = new TestLister;
  lister->unmounted_volumes << u"saved"_s << u"new"_s;
  DeviceManagerTestAccess::AddLister(*device_manager_, lister);

  QComboBox destination;
  destination.setModel(device_manager_->connected_devices_model());

  // Like the destination in the copy dialog, which reads the storage of the selected device.
  QObject::connect(&destination, &QComboBox::currentIndexChanged, &destination, [&destination](const int row) { destination.model()->index(row, 0).data(MusicStorage::Role_Storage); });

  Q_EMIT lister->DeviceAdded(u"saved"_s);
  Q_EMIT lister->DeviceAdded(u"new"_s);
  device_manager_->GetDevice(DeviceIndex(u"new"_s))->friendly_name_ = u"New"_s;
  destination.setCurrentIndex(destination.findText(u"Saved"_s));
  EXPECT_EQ(-1, destination.findText(u"Saved"_s));
  EXPECT_EQ(-1, destination.findText(u"New"_s));
  EXPECT_EQ(QStringList(), lister->mounted_ids);

  // They are added when they are mounted, with the same ID or another one.
  lister->unmounted_volumes.clear();
  Q_EMIT lister->DeviceChanged(u"saved"_s);
  Q_EMIT lister->DeviceRemoved(u"new"_s);
  Q_EMIT lister->DeviceAdded(u"mounted"_s);
  device_manager_->GetDevice(DeviceIndex(u"mounted"_s))->friendly_name_ = u"New"_s;
  EXPECT_NE(-1, destination.findText(u"Saved"_s));
  EXPECT_NE(-1, destination.findText(u"New"_s));

  // And removed when they are unmounted.
  lister->unmounted_volumes << u"saved"_s;
  Q_EMIT lister->DeviceChanged(u"saved"_s);
  EXPECT_EQ(-1, destination.findText(u"Saved"_s));

  device_info->backends_.clear();

}

TEST_F(DeviceManagerTest, DeviceCanBeUnmountedWhenAttachedAndListerCanUnmountIt) {

  TestLister *lister = new TestLister;
  lister->unmounted_volumes << u"unmounted"_s;
  DeviceManagerTestAccess::AddLister(*device_manager_, lister);
  Q_EMIT lister->DeviceAdded(u"unmounted"_s);
  Q_EMIT lister->DeviceAdded(u"mounted"_s);

  EXPECT_FALSE(device_manager_->CanUnmount(DeviceIndex(u"unmounted"_s)));
  EXPECT_TRUE(device_manager_->CanUnmount(DeviceIndex(u"mounted"_s)));
  EXPECT_FALSE(device_manager_->CanUnmount(QModelIndex()));

  // A device which is only remembered.
  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  device_info->backends_ = QList<DeviceInfo::Backend>() << DeviceInfo::Backend(nullptr, u"test"_s);
  EXPECT_FALSE(device_manager_->CanUnmount(index_));

  // A connected device is closed, also when the lister can't unmount it.
  device_info->backends_ = QList<DeviceInfo::Backend>() << DeviceInfo::Backend(lister, u"test"_s);
  lister->unmounted_volumes << u"test"_s;
  EXPECT_FALSE(device_manager_->CanUnmount(index_));
  ConnectTestDevice();
  EXPECT_TRUE(device_manager_->CanUnmount(index_));

}

// Regression test: nothing was shown when a device could not be mounted.
TEST_F(DeviceManagerTest, FailedMountIsShown) {

  TestLister *lister = new TestLister;
  DeviceManagerTestAccess::AddLister(*device_manager_, lister);
  Q_EMIT lister->DeviceAdded(u"other"_s);
  ASSERT_TRUE(WaitFor([this]() { return DeviceIndex(u"other"_s).isValid(); }));
  device_manager_->GetDevice(DeviceIndex(u"other"_s))->friendly_name_ = u"Other"_s;

  QSignalSpy error_spy(&*device_manager_, &DeviceManager::DeviceError);
  Q_EMIT lister->DeviceMountFailed(u"other"_s, u"A passphrase is required"_s);
  ASSERT_TRUE(WaitFor([&error_spy]() { return error_spy.count() == 1; }));
  EXPECT_TRUE(error_spy[0][0].toString().contains(u"\"Other\""_s));
  EXPECT_TRUE(error_spy[0][0].toString().contains(u"A passphrase is required"_s));

  // The device was unplugged in the meantime.
  Q_EMIT lister->DeviceRemoved(u"other"_s);
  ASSERT_TRUE(WaitFor([this]() { return !DeviceIndex(u"other"_s).isValid(); }));
  Q_EMIT lister->DeviceMountFailed(u"other"_s, u"A passphrase is required"_s);
  QCoreApplication::processEvents();
  EXPECT_EQ(1, error_spy.count());

}

// Regression test: nothing was shown when a device could not be unmounted.
TEST_F(DeviceManagerTest, FailedUnmountIsShown) {

  TestLister *lister = new TestLister;
  DeviceManagerTestAccess::AddLister(*device_manager_, lister);
  Q_EMIT lister->DeviceAdded(u"other"_s);
  ASSERT_TRUE(WaitFor([this]() { return DeviceIndex(u"other"_s).isValid(); }));
  device_manager_->GetDevice(DeviceIndex(u"other"_s))->friendly_name_ = u"Other"_s;

  QSignalSpy error_spy(&*device_manager_, &DeviceManager::DeviceError);
  Q_EMIT lister->DeviceUnmountFailed(u"other"_s, u"Device is busy"_s);
  Q_EMIT lister->DeviceUnmountFailed(u"other"_s, QString());
  ASSERT_TRUE(WaitFor([&error_spy]() { return error_spy.count() == 2; }));
  EXPECT_TRUE(error_spy[0][0].toString().contains(u"\"Other\""_s));
  EXPECT_TRUE(error_spy[0][0].toString().contains(u"Device is busy"_s));
  EXPECT_TRUE(error_spy[1][0].toString().contains(u"\"Other\""_s));

  // The device was unplugged in the meantime.
  Q_EMIT lister->DeviceRemoved(u"other"_s);
  ASSERT_TRUE(WaitFor([this]() { return !DeviceIndex(u"other"_s).isValid(); }));
  Q_EMIT lister->DeviceUnmountFailed(u"other"_s, u"Device is busy"_s);
  QCoreApplication::processEvents();
  EXPECT_EQ(2, error_spy.count());

}

// Regression test: the unique IDs of a saved device are separated by commas, so an ID with a comma was split, and the device was listed again when it was attached after a restart.
TEST_F(DeviceManagerTest, SavedDeviceWithCommaInUniqueIdIsRecognized) {

  const QString udisks2_id = u"Udisks2/123/Vendor, Inc./Model/1000/1234-ABCD"_s;
  const QString gio_id = u"Gio//msdos/1234-ABCD"_s;
  {
    DeviceInfo device_info(DeviceInfo::Type::Device);
    device_info.friendly_name_ = u"Comma"_s;
    device_info.backends_ << DeviceInfo::Backend(nullptr, udisks2_id) << DeviceInfo::Backend(nullptr, gio_id);
    DeviceDatabaseBackend backend;
    backend.Init(database_);
    ASSERT_NE(-1, backend.AddDevice(device_info.SaveToDb()));
  }

  DeviceManager device_manager(task_manager_, database_, tagger_client_, albumcover_loader_);
  const auto device_rows = [&device_manager]() {
    QList<int> rows;
    for (int row = 0; row < device_manager.rowCount(QModelIndex()); ++row) {
      if (device_manager.GetDevice(device_manager.index(row, 0, QModelIndex()))->friendly_name_ == u"Comma"_s) rows << row;
    }
    return rows;
  };
  ASSERT_TRUE(WaitFor([&device_rows]() { return !device_rows().isEmpty(); }));
  ASSERT_EQ(1, device_rows().count());
  const DeviceInfo *device_info = device_manager.GetDevice(device_manager.index(device_rows().first(), 0, QModelIndex()));
  ASSERT_EQ(2, device_info->backends_.count());
  EXPECT_EQ(udisks2_id, device_info->backends_[0].unique_id_);
  EXPECT_EQ(gio_id, device_info->backends_[1].unique_id_);

  // The attached device is the saved one.
  TestLister *lister = new TestLister;
  DeviceManagerTestAccess::AddLister(device_manager, lister);
  Q_EMIT lister->DeviceAdded(udisks2_id);
  ASSERT_TRUE(WaitFor([&device_manager, &udisks2_id, lister]() {
    const DeviceInfo *attached_device_info = device_manager.FindDeviceById(udisks2_id);
    return attached_device_info && attached_device_info->BestBackend()->lister_ == lister;
  }));
  EXPECT_EQ(device_info, device_manager.FindDeviceById(udisks2_id));
  EXPECT_NE(-1, device_info->database_id_);

}

// Regression test: a device saved with the unique ID of only one lister was listed twice when another lister added it first.
TEST_F(DeviceManagerTest, SavedDeviceAddedByOtherListerFirstIsListedOnce) {

  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  device_info->database_id_ = 1;
  device_info->backends_ = QList<DeviceInfo::Backend>() << DeviceInfo::Backend(nullptr, u"test"_s);

  TestLister *known_lister = new TestLister;
  known_lister->urls << QUrl(u"test:device"_s);
  DeviceManagerTestAccess::AddLister(*device_manager_, known_lister);
  TestLister *other_lister = new TestLister;
  other_lister->urls << QUrl(u"test:device"_s);
  DeviceManagerTestAccess::AddLister(*device_manager_, other_lister);

  Q_EMIT other_lister->DeviceAdded(u"other"_s);
  ASSERT_TRUE(WaitFor([this]() { return DeviceIndex(u"other"_s).isValid(); }));
  const QPersistentModelIndex other_index = DeviceIndex(u"other"_s);
  ASSERT_NE(index_, other_index);

  // A device which is saved itself is kept.
  device_manager_->GetDevice(other_index)->database_id_ = 2;
  Q_EMIT known_lister->DeviceAdded(u"test"_s);
  ASSERT_TRUE(WaitFor([this, known_lister]() { return device_manager_->GetLister(index_) == known_lister; }));
  EXPECT_TRUE(other_index.isValid());
  Q_EMIT known_lister->DeviceRemoved(u"test"_s);
  ASSERT_TRUE(WaitFor([this]() { return !device_manager_->GetLister(index_); }));
  device_manager_->GetDevice(other_index)->database_id_ = -1;

  Q_EMIT known_lister->DeviceAdded(u"test"_s);
  ASSERT_TRUE(WaitFor([this, known_lister]() { return device_manager_->GetLister(index_) == known_lister; }));
  EXPECT_FALSE(other_index.isValid());
  ASSERT_TRUE(index_.isValid());
  EXPECT_EQ(device_info, device_manager_->FindDeviceById(u"test"_s));
  EXPECT_EQ(device_info, device_manager_->FindDeviceById(u"other"_s));
  ASSERT_EQ(2, device_info->backends_.count());
  EXPECT_EQ(other_lister, device_info->backends_[1].lister_);

  // The saved device is kept when it's removed, and has both unique IDs now.
  Q_EMIT other_lister->DeviceRemoved(u"other"_s);
  Q_EMIT known_lister->DeviceRemoved(u"test"_s);
  ASSERT_TRUE(WaitFor([this]() { return !device_manager_->GetLister(index_); }));
  const int device_count = device_manager_->rowCount(QModelIndex());
  Q_EMIT other_lister->DeviceAdded(u"other"_s);
  ASSERT_TRUE(WaitFor([this, other_lister]() { return device_manager_->GetLister(index_) == other_lister; }));
  EXPECT_EQ(device_count, device_manager_->rowCount(QModelIndex()));

}

// Regression test: a saved device which was connected before the saved devices were in the list was added to the database again, and listed twice.
TEST_F(DeviceManagerTest, SavedDeviceConnectedBeforeDevicesAreLoadedIsNotAddedAgain) {

  ASSERT_EQ(1, DevicesInDatabase());
  AttachDeviceBeforeDevicesAreLoaded();
  ASSERT_TRUE(index_.isValid());
  ASSERT_EQ(-1, device_manager_->GetDatabaseId(index_));

  EXPECT_TRUE(device_manager_->Connect(index_));
  EXPECT_EQ(1, DevicesInDatabase());

  // The saved devices are not added again when they're reported as loaded.
  QCoreApplication::sendPostedEvents(&*device_manager_);
  EXPECT_NE(-1, device_manager_->GetDatabaseId(index_));
  int test_devices = 0;
  for (int row = 0; row < device_manager_->rowCount(QModelIndex()); ++row) {
    if (device_manager_->index(row, 0, QModelIndex()).data(DeviceManager::Role_FriendlyName).toString() == u"Test"_s) ++test_devices;
  }
  EXPECT_EQ(1, test_devices);

}

// Regression test: a saved device was taken for a new one, and asked to be connected, before the saved devices were in the list.
TEST_F(DeviceManagerTest, SavedDeviceConnectedBeforeDevicesAreLoadedDoesNotAsk) {

  AttachDeviceBeforeDevicesAreLoaded();
  ASSERT_TRUE(index_.isValid());
  ASSERT_EQ(-1, device_manager_->GetDatabaseId(index_));

  ConnectWhenAsked([]() {});
  EXPECT_TRUE(device_manager_->data(index_, MusicStorage::Role_StorageForceConnect).value<SharedPtr<MusicStorage>>());
  EXPECT_FALSE(asked_);
  EXPECT_EQ(1, DevicesInDatabase());

}

// Regression test: all partitions of a device had the same ID on macOS, a device saved with that ID is only used for the partition it was saved for, which gets the new ID.
TEST_F(DeviceManagerTest, SavedDeviceWithOldIdIsUsedForPartitionWithSameCapacity) {

  const auto saved_id = [this]() {
    DeviceDatabaseBackend backend;
    backend.Init(database_);
    const DeviceDatabaseBackend::DeviceList devices = backend.GetAllDevices();
    return devices.count() == 1 ? devices.first().unique_id_ : QString();
  };

  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  device_info->database_id_ = 1;
  device_info->size_ = 1000;
  device_info->backends_ = QList<DeviceInfo::Backend>() << DeviceInfo::Backend(nullptr, u"old"_s);

  TestLister *lister = new TestLister;
  DeviceManagerTestAccess::AddLister(*device_manager_, lister);

  lister->capacity = 400;
  Q_EMIT lister->DeviceAdded(u"old/1"_s);
  ASSERT_TRUE(DeviceIndex(u"old/1"_s).isValid());
  EXPECT_NE(index_, DeviceIndex(u"old/1"_s));
  EXPECT_EQ(nullptr, device_manager_->GetLister(index_));
  EXPECT_EQ(u"test"_s, saved_id());

  lister->capacity = 1000;
  Q_EMIT lister->DeviceAdded(u"old/2"_s);
  EXPECT_EQ(index_, DeviceIndex(u"old/2"_s));
  EXPECT_EQ(lister, device_manager_->GetLister(index_));
  EXPECT_EQ(u"old/2"_s, saved_id());

  // Another partition with the same capacity is another device.
  Q_EMIT lister->DeviceAdded(u"old/3"_s);
  EXPECT_TRUE(DeviceIndex(u"old/3"_s).isValid());
  EXPECT_NE(index_, DeviceIndex(u"old/3"_s));

  // Removing one partition keeps the others.
  Q_EMIT lister->DeviceRemoved(u"old/3"_s);
  EXPECT_FALSE(DeviceIndex(u"old/3"_s).isValid());
  EXPECT_TRUE(DeviceIndex(u"old/1"_s).isValid());
  EXPECT_EQ(lister, device_manager_->GetLister(index_));

}

// The same when the partitions are attached before the saved devices are loaded.
TEST_F(DeviceManagerTest, SavedDeviceWithOldIdIsUsedForPartitionAttachedBeforeDevicesAreLoaded) {

  DeviceDatabaseBackend backend;
  backend.Init(database_);
  DeviceDatabaseBackend::Device device;
  device.unique_id_ = u"old"_s;
  device.friendly_name_ = u"Old"_s;
  device.size_ = 1000;
  const int database_id = backend.AddDevice(device);
  ASSERT_NE(-1, database_id);

  device_manager_->GetDevice(index_)->backends_.clear();
  device_manager_ = make_shared<DeviceManager>(task_manager_, database_, tagger_client_, albumcover_loader_);
  TestLister *lister = new TestLister;
  DeviceManagerTestAccess::AddLister(*device_manager_, lister);
  lister->capacity = 400;
  Q_EMIT lister->DeviceAdded(u"old/1"_s);
  lister->capacity = 1000;
  Q_EMIT lister->DeviceAdded(u"old/2"_s);
  ASSERT_EQ(-1, device_manager_->GetDatabaseId(DeviceIndex(u"old/2"_s)));

  EXPECT_TRUE(WaitFor([this, database_id]() { return device_manager_->GetDatabaseId(DeviceIndex(u"old/2"_s)) == database_id; }));
  EXPECT_EQ(-1, device_manager_->GetDatabaseId(DeviceIndex(u"old/1"_s)));
  EXPECT_EQ(u"Old"_s, DeviceIndex(u"old/2"_s).data(DeviceManager::Role_FriendlyName).toString());
  EXPECT_FALSE(DeviceIndex(u"old"_s).isValid());

  QStringList saved_ids;
  const DeviceDatabaseBackend::DeviceList devices = backend.GetAllDevices();
  for (const DeviceDatabaseBackend::Device &saved_device : devices) {
    saved_ids << saved_device.unique_id_;
  }
  EXPECT_EQ(QStringList() << u"test"_s << u"old/2"_s, saved_ids);

}

// Regression test: a saved device kept its saved capacity when it was attached, also when the lister had another one.
TEST_F(DeviceManagerTest, SavedDeviceUsesCapacityOfAttachedDevice) {

  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  device_info->database_id_ = 1;
  device_info->size_ = 1000;
  device_info->backends_ = QList<DeviceInfo::Backend>() << DeviceInfo::Backend(nullptr, u"test"_s);

  TestLister *lister = new TestLister;
  DeviceManagerTestAccess::AddLister(*device_manager_, lister);

  // The saved capacity is kept when the capacity isn't known.
  Q_EMIT lister->DeviceAdded(u"test"_s);
  EXPECT_EQ(lister, device_manager_->GetLister(index_));
  EXPECT_EQ(1000U, index_.data(DeviceManager::Role_Capacity).toULongLong());

  Q_EMIT lister->DeviceRemoved(u"test"_s);
  lister->capacity = 400;
  Q_EMIT lister->DeviceAdded(u"test"_s);
  EXPECT_EQ(400U, index_.data(DeviceManager::Role_Capacity).toULongLong());

}

// Regression test: connecting a device which was never saved and which has no lister crashed, it is not attached, so it is not connected.
TEST_F(DeviceManagerTest, ConnectingNewDeviceWithoutListerDoesNothing) {

  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  ASSERT_TRUE(device_info);
  device_info->backends_ = QList<DeviceInfo::Backend>() << DeviceInfo::Backend(nullptr, u"test"_s);
  ConnectWhenAsked([]() {});

  const QVariant storage = device_manager_->data(index_, MusicStorage::Role_StorageForceConnect);

  EXPECT_FALSE(asked_);
  EXPECT_FALSE(storage.value<SharedPtr<MusicStorage>>());
  EXPECT_TRUE(index_.isValid());

}

// Regression test: safely removing a saved device which was attached, but not connected, did nothing.
TEST_F(DeviceManagerTest, SafelyRemovingSavedDeviceUnmountsIt) {

  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  ASSERT_TRUE(device_info);
  device_info->database_id_ = 1;
  ASSERT_FALSE(device_info->device_);

  device_manager_->Unmount(index_);

  EXPECT_TRUE(WaitFor([this]() { return !lister_.unmounted_ids.isEmpty(); }));
  EXPECT_EQ(QStringList() << u"test"_s, lister_.unmounted_ids);

}

// A device which is not attached has nothing to unmount.
TEST_F(DeviceManagerTest, SafelyRemovingDeviceWithoutListerDoesNothing) {

  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  ASSERT_TRUE(device_info);
  device_info->database_id_ = 1;
  device_info->backends_ = QList<DeviceInfo::Backend>() << DeviceInfo::Backend(nullptr, u"test"_s);

  device_manager_->Unmount(index_);
  QCoreApplication::processEvents();

  EXPECT_TRUE(lister_.unmounted_ids.isEmpty());
  EXPECT_TRUE(index_.isValid());

}

// Regression test: safely removing a device while files were copied to it unmounted it in the middle of copying, the copy keeps the device.
TEST_F(DeviceManagerTest, DeviceInUseIsUnmountedWhenNoLongerUsed) {

  SharedPtr<TestDevice> device = ConnectTestDevice();
  ASSERT_TRUE(device);
  // The device is held by the copy, like Organize holds it.
  SharedPtr<MusicStorage> copy_destination = device;
  device.reset();

  DeviceCloseFinished();
  QCoreApplication::processEvents();
  EXPECT_FALSE(device_manager_->GetDevice(index_)->device_);
  EXPECT_TRUE(lister_.unmounted_ids.isEmpty());

  // The copy finished.
  copy_destination.reset();
  EXPECT_TRUE(WaitFor([this]() { return !lister_.unmounted_ids.isEmpty(); }));
  EXPECT_EQ(QStringList() << u"test"_s, lister_.unmounted_ids);

}

// Regression test: safely removing the device again while it was still used unmounted it right away.
TEST_F(DeviceManagerTest, RemovingDeviceInUseAgainDoesNotUnmountIt) {

  SharedPtr<TestDevice> device = ConnectTestDevice();
  ASSERT_TRUE(device);
  SharedPtr<MusicStorage> copy_destination = device;
  device.reset();
  DeviceCloseFinished();

  device_manager_->Unmount(index_);
  QCoreApplication::processEvents();
  EXPECT_TRUE(lister_.unmounted_ids.isEmpty());

  // It is unmounted once when the copy finished.
  copy_destination.reset();
  EXPECT_TRUE(WaitFor([this]() { return !lister_.unmounted_ids.isEmpty(); }));
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList() << u"test"_s, lister_.unmounted_ids);

}

// Regression test: the device could be connected again while it was still used after it was closed to unmount it, and the new device was unmounted when the old one was no longer used.
TEST_F(DeviceManagerTest, DeviceInUseIsNotConnectedAgainBeforeUnmounting) {

  SharedPtr<TestDevice> device = ConnectTestDevice();
  ASSERT_TRUE(device);
  SharedPtr<MusicStorage> copy_destination = device;
  device.reset();
  DeviceCloseFinished();

  const int connect_requests = lister_.connect_requests;
  EXPECT_FALSE(device_manager_->Connect(index_));
  EXPECT_EQ(connect_requests, lister_.connect_requests);

  // It can be connected again when it was unmounted.
  copy_destination.reset();
  EXPECT_TRUE(WaitFor([this]() { return !lister_.unmounted_ids.isEmpty(); }));
  // The URLs are also requested when the real listers add devices of this computer while waiting, so only the requests after this are counted.
  const int connect_requests_unmounted = lister_.connect_requests;
  device_manager_->Connect(index_);
  EXPECT_EQ(connect_requests_unmounted + 1, lister_.connect_requests);

}

// Regression test: the device could be connected again while it was being unmounted by the lister.
TEST_F(DeviceManagerTest, DeviceIsNotConnectedWhileItIsUnmounted) {

  TestLister *lister = new TestLister;
  lister->unmount_is_slow = true;
  DeviceManagerTestAccess::AddLister(*device_manager_, lister);
  Q_EMIT lister->DeviceAdded(u"slow"_s);
  const QPersistentModelIndex slow_index = DeviceIndex(u"slow"_s);
  ASSERT_TRUE(slow_index.isValid());

  // It's also not connected before the lister has started to unmount it.
  device_manager_->Unmount(slow_index);
  const int connect_requests = lister->connect_requests;
  EXPECT_FALSE(device_manager_->Connect(slow_index));
  ASSERT_TRUE(WaitFor([lister]() { return !lister->unmounted_ids.isEmpty(); }));
  EXPECT_FALSE(device_manager_->Connect(slow_index));
  EXPECT_EQ(connect_requests, lister->connect_requests);

  // The reason is shown when the user opens the device or copies songs to it, but not when the device is only selected as the destination.
  QSignalSpy error_spy(&*device_manager_, &DeviceManager::DeviceError);
  device_manager_->GetDevice(slow_index)->friendly_name_ = u"Slow device"_s;
  // A saved device, otherwise it's asked if it should be scanned.
  device_manager_->GetDevice(slow_index)->database_id_ = 1;
  EXPECT_FALSE(slow_index.data(MusicStorage::Role_Storage).isValid());
  EXPECT_EQ(0, error_spy.count());
  EXPECT_FALSE(slow_index.data(MusicStorage::Role_StorageForceConnect).isValid());
  ASSERT_EQ(1, error_spy.count());
  EXPECT_TRUE(error_spy.first().first().toString().contains(u"Slow device"_s));
  device_manager_->GetDevice(slow_index)->database_id_ = -1;
  EXPECT_EQ(connect_requests, lister->connect_requests);

  // It's only unmounted once.
  device_manager_->Unmount(slow_index);
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList() << u"slow"_s, lister->unmounted_ids);

  // It can be connected and unmounted again when unmounting it failed.
  lister->DeviceUnmountFinished(u"slow"_s);
  device_manager_->Connect(slow_index);
  EXPECT_EQ(connect_requests + 1, lister->connect_requests);
  device_manager_->Unmount(slow_index);
  EXPECT_TRUE(WaitFor([lister]() { return lister->unmounted_ids.count() == 2; }));

}

// Regression test: exiting while a device which was safely removed was still used closed the listers before the device was unmounted, so it was not unmounted.
TEST_F(DeviceManagerTest, ExitWaitsForDeviceInUseToUnmount) {

  SharedPtr<TestDevice> device = ConnectTestDevice();
  ASSERT_TRUE(device);
  SharedPtr<MusicStorage> copy_destination = device;
  device.reset();
  DeviceCloseFinished();

  QSignalSpy exit_finished_spy(&*device_manager_, &DeviceManager::ExitFinished);
  device_manager_->Exit();
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < 1000 && exit_finished_spy.isEmpty()) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  }
  EXPECT_TRUE(exit_finished_spy.isEmpty());

  // The copy finished, the device is unmounted, then exiting finishes.
  copy_destination.reset();
  EXPECT_TRUE(WaitFor([&exit_finished_spy]() { return !exit_finished_spy.isEmpty(); }));
  EXPECT_EQ(QStringList() << u"test"_s, lister_.unmounted_ids);

}

// Regression test: a saved device which was safely removed while it was still used, and then removed and attached again, was unmounted when the old device was no longer used, and could not be connected until then.
TEST_F(DeviceManagerTest, DeviceAttachedAgainIsNotUnmountedByOlderRemoval) {

  QObject::connect(&lister_, SIGNAL(DeviceRemoved(QString)), &*device_manager_, SLOT(PhysicalDeviceRemoved(QString)));

  SharedPtr<TestDevice> device = ConnectTestDevice();
  ASSERT_TRUE(device);
  SharedPtr<MusicStorage> copy_destination = device;
  device.reset();
  DeviceCloseFinished();

  // The device is removed, and attached again.
  Q_EMIT lister_.DeviceRemoved(u"test"_s);
  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  ASSERT_TRUE(device_info);
  ASSERT_EQ(1, device_info->backends_.count());
  ASSERT_EQ(nullptr, device_info->backends_[0].lister_);
  device_info->backends_[0].lister_ = &lister_;

  const int connect_requests = lister_.connect_requests;
  device_manager_->Connect(index_);
  EXPECT_EQ(connect_requests + 1, lister_.connect_requests);

  copy_destination.reset();
  QCoreApplication::processEvents();
  EXPECT_TRUE(lister_.unmounted_ids.isEmpty());

}

// Regression test: exiting before the device which was safely removed was closed, while it was still used, closed the listers before the unmount was requested.
TEST_F(DeviceManagerTest, ExitBeforeCloseFinishedUnmountsBeforeClosingListers) {

  SharedPtr<ListerEvents> lister_events = make_shared<ListerEvents>();
  EventsLister *events_lister = new EventsLister(lister_events);
  DeviceManagerTestAccess::AddLister(*device_manager_, events_lister);

  SharedPtr<TestDevice> device = ConnectTestDevice();
  ASSERT_TRUE(device);
  device_manager_->GetDevice(index_)->backends_ = QList<DeviceInfo::Backend>() << DeviceInfo::Backend(events_lister, u"test"_s);
  SharedPtr<MusicStorage> copy_destination = device;
  device.reset();

  QSignalSpy exit_finished_spy(&*device_manager_, &DeviceManager::ExitFinished);
  device_manager_->Exit();
  DeviceCloseFinished();

  copy_destination.reset();
  EXPECT_TRUE(WaitFor([&exit_finished_spy]() { return !exit_finished_spy.isEmpty(); }));
  EXPECT_EQ(QStringList() << u"unmount test"_s << u"shutdown"_s, lister_events->Events());

}

// Regression test: the device could be connected while the warning for the device was shown, after it was closed to unmount it, and the new device was unmounted when the old one was no longer used.
TEST_F(DeviceManagerTest, DeviceInUseIsNotConnectedAfterWarning) {

  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  ASSERT_TRUE(device_info);
  device_info->database_id_ = 1;
  // The first URL shows the warning, the second can be connected.
  lister_.urls = QList<QUrl>() << QUrl(u"gphoto2://test"_s) << QUrl::fromLocalFile(temp_dir_.path());

  SharedPtr<MusicStorage> copy_destination;
  ConnectWhenAsked([this, &copy_destination]() {
    SharedPtr<TestDevice> device = ConnectTestDevice();
    copy_destination = device;
    DeviceCloseFinished();
  });
  EXPECT_FALSE(device_manager_->Connect(index_));
  EXPECT_TRUE(asked_);
  EXPECT_FALSE(device_manager_->GetDevice(index_)->device_);

  copy_destination.reset();
  EXPECT_TRUE(WaitFor([this]() { return !lister_.unmounted_ids.isEmpty(); }));

}

// Regression test: the device could be connected again while it was reported as disconnected, before the unmount was pending, and that was unmounted when the old device was no longer used.
TEST_F(DeviceManagerTest, DeviceInUseIsNotConnectedWhenReportedDisconnected) {

  SharedPtr<TestDevice> device = ConnectTestDevice();
  ASSERT_TRUE(device);
  SharedPtr<MusicStorage> copy_destination = device;
  device.reset();

  const int connect_requests = lister_.connect_requests;
  bool reported = false;
  QObject::connect(&*device_manager_, &DeviceManager::DeviceDisconnected, &*device_manager_, [this, &reported]() {
    reported = true;
    device_manager_->Connect(index_);
  });
  DeviceCloseFinished();
  EXPECT_TRUE(reported);
  EXPECT_EQ(connect_requests, lister_.connect_requests);

}

// A device which is not used any more is unmounted when it is closed.
TEST_F(DeviceManagerTest, DeviceNotInUseIsUnmountedWhenClosed) {

  SharedPtr<TestDevice> device = ConnectTestDevice();
  ASSERT_TRUE(device);
  device.reset();

  DeviceCloseFinished();

  EXPECT_TRUE(WaitFor([this]() { return !lister_.unmounted_ids.isEmpty(); }));
  EXPECT_EQ(QStringList() << u"test"_s, lister_.unmounted_ids);

}

// Regression test: a device connected the first time was stored in the database before it was known that it could be connected, so a device of a type which is not supported was remembered.
TEST_F(DeviceManagerTest, UnsupportedDeviceIsNotRemembered) {

  lister_.urls = QList<QUrl>() << QUrl(u"unsupported://test"_s);

  EXPECT_FALSE(device_manager_->Connect(index_));
  EXPECT_EQ(-1, device_manager_->GetDevice(index_)->database_id_);
  EXPECT_EQ(1, DevicesInDatabase());

}

// Regression test: a device connected the first time was remembered when connecting it was aborted on the warning shown for it.
TEST_F(DeviceManagerTest, DeviceAbortedOnWarningIsNotRemembered) {

  lister_.urls = QList<QUrl>() << QUrl(u"gphoto2://test"_s);

  AbortWhenWarned();
  EXPECT_FALSE(device_manager_->Connect(index_));
  EXPECT_TRUE(asked_);
  EXPECT_EQ(-1, device_manager_->GetDevice(index_)->database_id_);
  EXPECT_EQ(1, DevicesInDatabase());

}

// Regression test: an iPod was not opened when the warning that it's not supported was ignored, and the warning was shown for each URL.
TEST_F(DeviceManagerTest, IpodIsOpenedAsFilesystemDeviceWhenWarningIsIgnored) {

  DeviceManagerTestAccess::RemoveDeviceClass(*device_manager_, u"ipod"_s);
  QUrl url;
  url.setScheme(u"ipod"_s);
  url.setPath(temp_dir_.path());
  lister_.urls << url << url;
  QSignalSpy error_spy(&*device_manager_, &DeviceManager::DeviceError);

  {
    const std::unique_ptr<QTimer> timer = IgnoreWarnings();
    const SharedPtr<ConnectedDevice> device = device_manager_->Connect(index_);
    ASSERT_TRUE(device);
    EXPECT_EQ(QUrl::fromLocalFile(temp_dir_.path()), device->url());
    EXPECT_EQ(QDir(temp_dir_.path()), QDir(device->LocalPath()));
    device->Close();
  }

  EXPECT_EQ(1, warnings_);
  EXPECT_EQ(0, error_spy.count());
  EXPECT_TRUE(WaitFor([this]() { return !device_manager_->GetConnectedDevice(index_); }));

}

// Regression test: the warning for an MTP device was shown for each URL.
TEST_F(DeviceManagerTest, MtpWarningIsOnlyShownOnce) {

  DeviceManagerTestAccess::RemoveDeviceClass(*device_manager_, u"mtp"_s);
  lister_.urls << QUrl(u"mtp://test/"_s) << QUrl(u"mtp://test/"_s) << QUrl::fromLocalFile(temp_dir_.path());

  {
    const std::unique_ptr<QTimer> timer = IgnoreWarnings();
    const SharedPtr<ConnectedDevice> device = device_manager_->Connect(index_);
    ASSERT_TRUE(device);
    EXPECT_EQ(QUrl::fromLocalFile(temp_dir_.path()), device->url());
    device->Close();
  }

  EXPECT_EQ(1, warnings_);
  EXPECT_TRUE(WaitFor([this]() { return !device_manager_->GetConnectedDevice(index_); }));

}

#ifdef HAVE_AUDIOCD
// Regression test: a device connected the first time was remembered when the device could not be opened.
TEST_F(DeviceManagerTest, DeviceWhichCouldNotBeOpenedIsNotRemembered) {

  // A CD drive which doesn't exist can't be opened, which is known when it was tried in the thread pool.
  lister_.urls = QList<QUrl>() << QUrl(u"cdda://"_s + temp_dir_.filePath(u"cdrom"_s));

  QSignalSpy spy(&*device_manager_, &DeviceManager::DeviceConnected);
  device_manager_->Connect(index_);
  // The device is removed from the database after it was closed.
  EXPECT_TRUE(WaitFor([this]() { return !device_manager_->GetConnectedDevice(index_) && DevicesInDatabase() == 1; }));
  EXPECT_EQ(-1, device_manager_->GetDevice(index_)->database_id_);
  EXPECT_EQ(0, spy.count());

}
#endif  // HAVE_AUDIOCD

// Regression test: a device connected the first time which could be created, but not connected, like an MTP device or iPod which could not be opened, was remembered.
TEST_F(DeviceManagerTest, DeviceWhichCouldNotBeConnectedIsNotRemembered) {

  DeviceDatabaseBackend backend;
  backend.Init(database_);
  DeviceDatabaseBackend::Device database_device;
  database_device.unique_id_ = u"test"_s;
  const int database_id = backend.AddDevice(database_device);
  ASSERT_NE(-1, database_id);
  ASSERT_EQ(2, DevicesInDatabase());

  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  device_info->database_id_ = database_id;
  device_info->device_ = make_shared<TestDevice>(QUrl(u"test:device"_s), &lister_, u"test"_s, &*device_manager_, task_manager_, database_, tagger_client_, albumcover_loader_, database_id, true);

  QMetaObject::invokeMethod(&*device_manager_, "DeviceConnectFinished", Qt::DirectConnection, Q_ARG(QString, u"test"_s), Q_ARG(bool, false));
  DeviceCloseFinished();

  EXPECT_FALSE(device_manager_->GetDevice(index_)->device_);
  EXPECT_EQ(-1, device_manager_->GetDevice(index_)->database_id_);
  EXPECT_EQ(1, DevicesInDatabase());

}

// Regression test: a device which could not be connected the first time was removed from the database after it was reported as disconnected, so when it was connected again while it was reported, the new device used the database entry which was then removed.
TEST_F(DeviceManagerTest, DeviceConnectedAgainAfterFailedFirstConnectionIsRemembered) {

  DeviceDatabaseBackend backend;
  backend.Init(database_);
  DeviceDatabaseBackend::Device database_device;
  database_device.unique_id_ = u"test"_s;
  const int database_id = backend.AddDevice(database_device);
  ASSERT_NE(-1, database_id);

  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  device_info->database_id_ = database_id;
  device_info->device_ = make_shared<TestDevice>(QUrl(u"test:device"_s), &lister_, u"test"_s, &*device_manager_, task_manager_, database_, tagger_client_, albumcover_loader_, database_id, true);

  // The device is connected again while it's reported as disconnected.
  lister_.urls = QList<QUrl>() << QUrl::fromLocalFile(temp_dir_.path());
  SharedPtr<ConnectedDevice> connected_again;
  QObject::connect(&*device_manager_, &DeviceManager::DeviceDisconnected, &*device_manager_, [this, &connected_again]() {
    connected_again = device_manager_->Connect(index_);
  });

  QMetaObject::invokeMethod(&*device_manager_, "DeviceConnectFinished", Qt::DirectConnection, Q_ARG(QString, u"test"_s), Q_ARG(bool, false));
  DeviceCloseFinished();

  ASSERT_TRUE(connected_again);
  EXPECT_EQ(connected_again, device_manager_->GetDevice(index_)->device_);
  EXPECT_NE(-1, device_manager_->GetDevice(index_)->database_id_);
  EXPECT_EQ(2, DevicesInDatabase());

}

// A device which was remembered before is kept when it could not be connected.
TEST_F(DeviceManagerTest, RememberedDeviceWhichCouldNotBeConnectedIsKept) {

  SharedPtr<TestDevice> device = ConnectTestDevice();
  ASSERT_TRUE(device);
  device_manager_->GetDevice(index_)->unmount_ = false;
  device.reset();

  QMetaObject::invokeMethod(&*device_manager_, "DeviceConnectFinished", Qt::DirectConnection, Q_ARG(QString, u"test"_s), Q_ARG(bool, false));
  DeviceCloseFinished();

  EXPECT_FALSE(device_manager_->GetDevice(index_)->device_);
  EXPECT_EQ(1, device_manager_->GetDevice(index_)->database_id_);
  EXPECT_EQ(1, DevicesInDatabase());

}

// Regression test: a device connected the first time, which was closed before it finished connecting, like an MTP device or iPod unplugged while its songs were loaded, was remembered, since only a failed connection removed it from the database.
TEST_F(DeviceManagerTest, DeviceClosedWhileConnectingFirstTimeIsNotRemembered) {

  DeviceDatabaseBackend backend;
  backend.Init(database_);
  DeviceDatabaseBackend::Device database_device;
  database_device.unique_id_ = u"test"_s;
  const int database_id = backend.AddDevice(database_device);
  ASSERT_NE(-1, database_id);
  ASSERT_EQ(2, DevicesInDatabase());

  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  device_info->database_id_ = database_id;
  device_info->device_ = make_shared<TestDevice>(QUrl(u"test:device"_s), &lister_, u"test"_s, &*device_manager_, task_manager_, database_, tagger_client_, albumcover_loader_, database_id, true);

  // The device is closed without finishing connecting.
  DeviceCloseFinished();

  EXPECT_FALSE(device_manager_->GetDevice(index_)->device_);
  EXPECT_EQ(-1, device_manager_->GetDevice(index_)->database_id_);
  EXPECT_EQ(1, DevicesInDatabase());

}

// A device connected the first time is remembered when it finished connecting before it was closed.
TEST_F(DeviceManagerTest, DeviceConnectedFirstTimeIsRememberedWhenClosed) {

  DeviceDatabaseBackend backend;
  backend.Init(database_);
  DeviceDatabaseBackend::Device database_device;
  database_device.unique_id_ = u"test"_s;
  const int database_id = backend.AddDevice(database_device);
  ASSERT_NE(-1, database_id);

  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  device_info->database_id_ = database_id;
  device_info->device_ = make_shared<TestDevice>(QUrl(u"test:device"_s), &lister_, u"test"_s, &*device_manager_, task_manager_, database_, tagger_client_, albumcover_loader_, database_id, true);

  QMetaObject::invokeMethod(&*device_manager_, "DeviceConnectFinished", Qt::DirectConnection, Q_ARG(QString, u"test"_s), Q_ARG(bool, true));
  DeviceCloseFinished();

  EXPECT_FALSE(device_manager_->GetDevice(index_)->device_);
  EXPECT_EQ(database_id, device_manager_->GetDevice(index_)->database_id_);
  EXPECT_EQ(2, DevicesInDatabase());

}

// Regression test: a device which was not remembered, and removed while it was reported as disconnected, like while a warning was shown for connecting it again, was deleted, and then used.
TEST_F(DeviceManagerTest, DeviceRemovedWhileReportedAsDisconnectedIsNotUsed) {

  DeviceDatabaseBackend backend;
  backend.Init(database_);
  DeviceDatabaseBackend::Device database_device;
  database_device.unique_id_ = u"test"_s;
  const int database_id = backend.AddDevice(database_device);
  ASSERT_NE(-1, database_id);

  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  device_info->database_id_ = database_id;
  device_info->device_ = make_shared<TestDevice>(QUrl(u"test:device"_s), &lister_, u"test"_s, &*device_manager_, task_manager_, database_, tagger_client_, albumcover_loader_, database_id, true);

  QSignalSpy spy_data_changed(&*device_manager_, &DeviceManager::dataChanged);
  QObject::connect(&*device_manager_, &DeviceManager::DeviceDisconnected, &*device_manager_, [this]() {
    QMetaObject::invokeMethod(&*device_manager_, "PhysicalDeviceRemoved", Qt::DirectConnection, Q_ARG(QString, u"test"_s));
  });

  QMetaObject::invokeMethod(&*device_manager_, "DeviceConnectFinished", Qt::DirectConnection, Q_ARG(QString, u"test"_s), Q_ARG(bool, false));
  DeviceCloseFinished();

  EXPECT_FALSE(index_.isValid());
  EXPECT_FALSE(TestDeviceIndex().isValid());
  EXPECT_EQ(0, spy_data_changed.count());
  EXPECT_EQ(1, DevicesInDatabase());

}

// Regression test: the options of a device which was forgotten while it was attached were kept, and saved again when it was connected again.
TEST_F(DeviceManagerTest, ForgottenDeviceHasDefaultOptions) {

  const DeviceInfo new_device(DeviceInfo::Type::Device);
  DeviceInfo *device_info = device_manager_->GetDevice(index_);

  // The device added to the database in SetUp().
  device_info->database_id_ = 1;
  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.copy = !new_device.albumcover_options_.copy;
  albumcover_options.type = MusicStorage::AlbumCoverType::Embedded;
  albumcover_options.max_size = 300;
  device_manager_->SetDeviceOptions(index_, u"Renamed"_s, u"device-phone"_s, MusicStorage::TranscodeMode::Transcode_Always, Song::FileType::MPEG, albumcover_options);
  ASSERT_NE(new_device.transcode_mode_, device_info->transcode_mode_);

  device_manager_->Forget(index_);

  ASSERT_TRUE(index_.isValid());
  EXPECT_EQ(-1, device_info->database_id_);
  EXPECT_EQ(0, DevicesInDatabase());
  EXPECT_EQ(new_device.transcode_mode_, device_info->transcode_mode_);
  EXPECT_EQ(new_device.transcode_format_, device_info->transcode_format_);
  EXPECT_EQ(new_device.albumcover_options_.copy, device_info->albumcover_options_.copy);
  EXPECT_EQ(new_device.albumcover_options_.type, device_info->albumcover_options_.type);
  EXPECT_EQ(new_device.albumcover_options_.max_size, device_info->albumcover_options_.max_size);

}

// Regression test: the database entry and tables of a device which was forgotten when it was closed were removed while the device was still used, like for copying files to it, then the songs copied were written to the tables which were removed.
TEST_F(DeviceManagerTest, ForgottenDeviceStillUsedIsRemovedFromDatabaseWhenNotUsed) {

  DeviceDatabaseBackend backend;
  backend.Init(database_);
  DeviceDatabaseBackend::Device database_device;
  database_device.unique_id_ = u"test"_s;
  const int database_id = backend.AddDevice(database_device);
  ASSERT_NE(-1, database_id);
  ASSERT_EQ(2, DevicesInDatabase());

  // A device connected the first time is closed while connecting, while it's still used.
  SharedPtr<TestDevice> device = make_shared<TestDevice>(QUrl(u"test:device"_s), &lister_, u"test"_s, &*device_manager_, task_manager_, database_, tagger_client_, albumcover_loader_, database_id, true);
  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  device_info->database_id_ = database_id;
  device_info->device_ = device;

  DeviceCloseFinished();

  EXPECT_EQ(-1, device_manager_->GetDevice(index_)->database_id_);
  EXPECT_EQ(2, DevicesInDatabase());

  device.reset();

  EXPECT_EQ(1, DevicesInDatabase());

}

// Regression test: exiting while a device which was forgotten was still used didn't wait for it, it's removed from the database when it was deleted, so it could be closed before that, and the device was remembered after a restart.
TEST_F(DeviceManagerTest, ExitWaitsForForgottenDeviceInUse) {

  DeviceDatabaseBackend backend;
  backend.Init(database_);
  DeviceDatabaseBackend::Device database_device;
  database_device.unique_id_ = u"test"_s;
  const int database_id = backend.AddDevice(database_device);
  ASSERT_NE(-1, database_id);

  // A device connected the first time is closed while connecting, while it's still used.
  SharedPtr<TestDevice> device = make_shared<TestDevice>(QUrl(u"test:device"_s), &lister_, u"test"_s, &*device_manager_, task_manager_, database_, tagger_client_, albumcover_loader_, database_id, true);
  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  device_info->database_id_ = database_id;
  device_info->device_ = device;
  DeviceCloseFinished();
  ASSERT_EQ(2, DevicesInDatabase());

  QSignalSpy exit_finished_spy(&*device_manager_, &DeviceManager::ExitFinished);
  device_manager_->Exit();
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < 500 && exit_finished_spy.isEmpty()) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
  }
  EXPECT_TRUE(exit_finished_spy.isEmpty());

  // The device is not used any more, it's removed from the database, then exiting finishes.
  device.reset();
  EXPECT_TRUE(WaitFor([&exit_finished_spy]() { return !exit_finished_spy.isEmpty(); }));
  EXPECT_EQ(1, DevicesInDatabase());

}

// Regression test: when a device was deleted while its songs were still loaded in the thread pool, its tables could be removed from the database before the songs were loaded from them, like when it was forgotten.
TEST_F(DeviceManagerTest, ForgottenDeviceSongsAreLoadedBeforeTablesAreRemoved) {

  DeviceDatabaseBackend backend;
  backend.Init(database_);
  DeviceDatabaseBackend::Device database_device;
  database_device.unique_id_ = u"test"_s;
  const int database_id = backend.AddDevice(database_device);
  ASSERT_NE(-1, database_id);

  // The errors are counted until the device was deleted, which can load the songs.
  std::atomic<int> errors = 0;
  SharedPtr<TestDevice> device = make_shared<TestDevice>(QUrl(u"test:device"_s), &lister_, u"test"_s, &*device_manager_, task_manager_, database_, tagger_client_, albumcover_loader_, database_id, true);
  QObject::connect(&*device->backend(), &CollectionBackend::Error, &*device->backend(), [&errors]() { ++errors; }, Qt::DirectConnection);

  // The thread pool is busy, so loading the songs waits.
  // The semaphores are shared with the task, so they're kept until it finished, and the thread pool is restored, also when the test fails before that.
  QThreadPool *thread_pool = QThreadPool::globalInstance();
  const int max_thread_count = thread_pool->maxThreadCount();
  const SharedPtr<QSemaphore> thread_pool_busy = make_shared<QSemaphore>();
  const SharedPtr<QSemaphore> thread_pool_started = make_shared<QSemaphore>();
  const auto restore_thread_pool = qScopeGuard([thread_pool, max_thread_count, thread_pool_busy]() {
    thread_pool_busy->release();
    thread_pool->waitForDone(5000);
    thread_pool->setMaxThreadCount(max_thread_count);
  });
  thread_pool->setMaxThreadCount(1);
  thread_pool->start([thread_pool_busy, thread_pool_started]() {
    thread_pool_started->release();
    thread_pool_busy->acquire();
  });
  ASSERT_TRUE(thread_pool_started->tryAcquire(1, 5000));

  CollectionModel *collection_model = device->collection_model();
  collection_model->Init();
  const bool loading = WaitFor([collection_model]() { return !collection_model->findChildren<QFutureWatcherBase*>(Qt::FindDirectChildrenOnly).isEmpty(); });

  // The device is forgotten while its songs are loaded, and deleted.
  DeviceInfo *device_info = device_manager_->GetDevice(index_);
  device_info->database_id_ = database_id;
  device_info->device_ = device;
  device.reset();
  DeviceCloseFinished();

  // The songs are loaded in the thread pool when they were not loaded before the device was deleted.
  thread_pool_busy->release();
  thread_pool->waitForDone(5000);

  ASSERT_TRUE(loading);
  EXPECT_EQ(1, DevicesInDatabase());
  EXPECT_EQ(0, errors);

}

// Regression test: a device connected the first time which could not be connected was removed from the database when it was closed, before it was deleted, so its songs still loaded in the thread pool were loaded from tables which were removed.
TEST_F(DeviceManagerTest, FailedDeviceSongsAreLoadedBeforeTablesAreRemoved) {

  DeviceDatabaseBackend backend;
  backend.Init(database_);
  DeviceDatabaseBackend::Device database_device;
  database_device.unique_id_ = u"test"_s;
  const int database_id = backend.AddDevice(database_device);
  ASSERT_NE(-1, database_id);

  // The errors are counted until the device was deleted, which can load the songs.
  std::atomic<int> errors = 0;
  SharedPtr<TestDevice> device = make_shared<TestDevice>(QUrl(u"test:device"_s), &lister_, u"test"_s, &*device_manager_, task_manager_, database_, tagger_client_, albumcover_loader_, database_id, true);
  QObject::connect(&*device->backend(), &CollectionBackend::Error, &*device->backend(), [&errors]() { ++errors; }, Qt::DirectConnection);

  // The thread pool is busy, so loading the songs waits.
  // The semaphores are shared with the task, so they're kept until it finished, and the thread pool is restored, also when the test fails before that.
  QThreadPool *thread_pool = QThreadPool::globalInstance();
  const int max_thread_count = thread_pool->maxThreadCount();
  const SharedPtr<QSemaphore> thread_pool_busy = make_shared<QSemaphore>();
  const SharedPtr<QSemaphore> thread_pool_started = make_shared<QSemaphore>();
  const auto restore_thread_pool = qScopeGuard([thread_pool, max_thread_count, thread_pool_busy]() {
    thread_pool_busy->release();
    thread_pool->waitForDone(5000);
    thread_pool->setMaxThreadCount(max_thread_count);
  });
  thread_pool->setMaxThreadCount(1);
  thread_pool->start([thread_pool_busy, thread_pool_started]() {
    thread_pool_started->release();
    thread_pool_busy->acquire();
  });
  ASSERT_TRUE(thread_pool_started->tryAcquire(1, 5000));

  CollectionModel *collection_model = device->collection_model();
  collection_model->Init();
  const bool loading = WaitFor([collection_model]() { return !collection_model->findChildren<QFutureWatcherBase*>(Qt::FindDirectChildrenOnly).isEmpty(); });

  // Connecting the device failed, it's closed, and deleted when it was closed.
  DeviceManagerTestAccess::CloseFailedDevice(*device_manager_, device, database_id);
  device.reset();
  const bool removed = WaitFor([this]() { return DevicesInDatabase() == 1; });

  // The songs are loaded in the thread pool when they were not loaded before the device was deleted.
  thread_pool_busy->release();
  thread_pool->waitForDone(5000);

  ASSERT_TRUE(loading);
  EXPECT_TRUE(removed);
  EXPECT_EQ(0, errors);

}

// Regression test: a device which failed to connect, and was not deleted yet when the device manager was deleted, was deleted after the members used when it's deleted were destroyed.
TEST_F(DeviceManagerTest, FailedDeviceIsRemovedFromDatabaseWhenDeviceManagerIsDeleted) {

  DeviceDatabaseBackend backend;
  backend.Init(database_);
  DeviceDatabaseBackend::Device database_device;
  database_device.unique_id_ = u"test"_s;
  const int database_id = backend.AddDevice(database_device);
  ASSERT_NE(-1, database_id);
  ASSERT_EQ(2, DevicesInDatabase());

  SharedPtr<TestDevice> device = make_shared<TestDevice>(QUrl(u"test:device"_s), &lister_, u"test"_s, &*device_manager_, task_manager_, database_, tagger_client_, albumcover_loader_, database_id, true);
  DeviceManagerTestAccess::CloseFailedDevice(*device_manager_, device, database_id);
  device.reset();

  // The device manager is deleted before the device was deleted.
  index_ = QPersistentModelIndex();
  device_manager_.reset();

  EXPECT_EQ(1, DevicesInDatabase());

}

// Regression test: when the path of a device mounted at another path could not be changed, the directory was loaded with the old path, which doesn't exist anymore, so the watcher deleted all the songs.
TEST_F(DeviceManagerTest, DirectoryIsNotLoadedWhenPathCouldNotBeChanged) {

  const SharedPtr<TestDevice> device = ConnectTestDevice();
  ASSERT_TRUE(device);
  device->InitBackendDirectory(u"/mnt/old"_s, true);
  ASSERT_EQ(1, device->backend()->GetAllDirectories().count());

  // Changing the directory violates a deferred foreign key, which is only checked by the commit.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(u"PRAGMA foreign_keys = ON"_s));
    ASSERT_TRUE(q.exec(u"CREATE TABLE commit_parent (id INTEGER PRIMARY KEY)"_s));
    ASSERT_TRUE(q.exec(u"CREATE TABLE commit_child (parent_id INTEGER REFERENCES commit_parent(id) DEFERRABLE INITIALLY DEFERRED)"_s));
    ASSERT_TRUE(q.exec(u"CREATE TRIGGER fail_commit AFTER UPDATE ON device_1_directories BEGIN INSERT INTO commit_child (parent_id) VALUES (1); END"_s));
  }

  // The watcher scans the directories which are added.
  QSignalSpy spy(&*device->backend(), &CollectionBackend::DirectoryAdded);
  device->InitBackendDirectory(u"/mnt/new"_s, false);
  QCoreApplication::processEvents();
  EXPECT_EQ(0, spy.count());
  ASSERT_EQ(1, device->backend()->GetAllDirectories().count());
  EXPECT_EQ(u"/mnt/old"_s, device->backend()->GetAllDirectories().constFirst().path);

  // The path is changed the next time the device is connected.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(u"DROP TRIGGER fail_commit"_s));
  }
  spy.clear();
  device->InitBackendDirectory(u"/mnt/new"_s, false);
  ASSERT_TRUE(WaitFor([&spy]() { return spy.count() > 0; }));
  EXPECT_EQ(1, spy.count());
  EXPECT_EQ(u"/mnt/new"_s, spy.constFirst().constFirst().value<CollectionDirectory>().path);

}

// Regression test: the device which was last clicked was expanded, instead of the device which was connected, for example when songs were copied to it.
TEST_F(DeviceManagerTest, ConnectedDeviceIsExpandedInView) {

  TestLister *lister = new TestLister;
  DeviceManagerTestAccess::AddLister(*device_manager_, lister);
  Q_EMIT lister->DeviceAdded(u"other"_s);
  ASSERT_TRUE(WaitFor([this]() { return DeviceIndex(u"other"_s).isValid(); }));

  DeviceView view;
  view.Init(task_manager_, tagger_client_, device_manager_, nullptr);
  const auto view_index = [&view](const QString &unique_id) {
    return QPersistentModelIndex(view.model()->match(view.model()->index(0, 0), DeviceManager::Role_UniqueId, unique_id, 1, Qt::MatchExactly).value(0));
  };
  const QPersistentModelIndex test_index = view_index(u"test"_s);
  const QPersistentModelIndex other_index = view_index(u"other"_s);
  ASSERT_TRUE(test_index.isValid());
  ASSERT_TRUE(other_index.isValid());

  // The menu was last opened for the other device.
  view.setCurrentIndex(other_index);
  const QPoint pos = view.visualRect(other_index).center();
#if QT_VERSION >= QT_VERSION_CHECK(6, 13, 0)
  QContextMenuEvent e(pos, view.viewport()->mapToGlobal(pos));
#else
  QContextMenuEvent e(QContextMenuEvent::Mouse, pos, view.viewport()->mapToGlobal(pos));
#endif
  QCoreApplication::sendEvent(view.viewport(), &e);
  QWidget *popup = QApplication::activePopupWidget();
  ASSERT_TRUE(popup);
  popup->close();

  ASSERT_TRUE(ConnectTestDevice());
  Q_EMIT device_manager_->DeviceConnected(index_);

  EXPECT_TRUE(view.isExpanded(test_index));
  EXPECT_FALSE(view.isExpanded(other_index));

}

// Regression test: deleting songs on a CD was offered, and failed for each song, and copying songs of several devices to the collection skipped the songs without a local file, like songs on a CD or MTP device.
TEST_F(DeviceManagerTest, ActionsAreDisabledForSongsWhichCannotBeCopiedOrDeleted) {

  TestLister *lister = new TestLister;
  DeviceManagerTestAccess::AddLister(*device_manager_, lister);
  Q_EMIT lister->DeviceAdded(u"other"_s);
  const QPersistentModelIndex other_index = DeviceIndex(u"other"_s);
  ASSERT_TRUE(other_index.isValid());

  DeviceView view;
  view.Init(task_manager_, tagger_client_, device_manager_, nullptr);

  const SharedPtr<TestDevice> device = ConnectTestDevice();
  ASSERT_TRUE(device);
  const SharedPtr<TestDevice> other_device = make_shared<TestDevice>(QUrl(u"test:other"_s), lister, u"other"_s, &*device_manager_, task_manager_, database_, tagger_client_, albumcover_loader_, 1, false);
  other_device->can_delete_songs = false;
  device->local_path = temp_dir_.path();
  device_manager_->GetDevice(other_index)->device_ = other_device;

  // Adds a song to the device, and returns its artist in the view.
  const auto add_song = [this, &view](const SharedPtr<TestDevice> &connected_device, const QModelIndex &device_index) {
    Q_EMIT device_manager_->DeviceConnected(device_index);
    Song song(Song::Source::Device);
    song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
    song.set_id(1);
    song.set_url(QUrl(u"test:song"_s));
    connected_device->collection_model()->AddReAddOrUpdate(SongList() << song);
    const QPersistentModelIndex view_index(view.model()->match(view.model()->index(0, 0), DeviceManager::Role_UniqueId, connected_device->unique_id(), 1, Qt::MatchExactly).value(0));
    QPersistentModelIndex artist_index;
    EXPECT_TRUE(WaitFor([&view, &view_index, &artist_index]() {
      artist_index = view.model()->match(view.model()->index(0, 0, view_index), Qt::DisplayRole, u"Artist"_s, 1, Qt::MatchExactly).value(0);
      return artist_index.isValid();
    }));
    return artist_index;
  };
  const QPersistentModelIndex song_index = add_song(device, index_);
  const QPersistentModelIndex other_song_index = add_song(other_device, other_index);

  const auto action_enabled = [&view](const QString &text, const QModelIndexList &selected_indexes) {
    view.setCurrentIndex(selected_indexes.first());
    for (const QModelIndex &selected_index : selected_indexes) {
      view.selectionModel()->select(selected_index, QItemSelectionModel::Select);
    }
    const QPoint pos = view.visualRect(selected_indexes.first()).center();
#if QT_VERSION >= QT_VERSION_CHECK(6, 13, 0)
    QContextMenuEvent e(pos, view.viewport()->mapToGlobal(pos));
#else
    QContextMenuEvent e(QContextMenuEvent::Mouse, pos, view.viewport()->mapToGlobal(pos));
#endif
    QCoreApplication::sendEvent(view.viewport(), &e);
    QWidget *popup = QApplication::activePopupWidget();
    if (!popup) return std::optional<bool>();
    std::optional<bool> enabled;
    const QList<QAction*> actions = popup->actions();
    for (const QAction *action : actions) {
      if (action->text() == text) enabled = action->isEnabled();
    }
    popup->close();
    return enabled;
  };

  const QStringList texts = QStringList() << u"Delete from device..."_s << u"Copy to collection..."_s;
  for (const QString &text : texts) {
    SCOPED_TRACE(text.toStdString());
    EXPECT_EQ(std::optional<bool>(true), action_enabled(text, QModelIndexList() << song_index));
    EXPECT_EQ(std::optional<bool>(false), action_enabled(text, QModelIndexList() << other_song_index));
    EXPECT_EQ(std::optional<bool>(false), action_enabled(text, QModelIndexList() << song_index << other_song_index));
    EXPECT_EQ(std::optional<bool>(false), action_enabled(text, QModelIndexList() << other_song_index << song_index));
    EXPECT_EQ(std::optional<bool>(true), action_enabled(text, QModelIndexList() << song_index));
  }

}

// Regression test: songs on an iPod could not be copied to the collection, they can only be copied, not moved, since the files are also in the database of the iPod.
TEST_F(DeviceManagerTest, SongsOnIpodCanBeCopiedButNotMoved) {

  DeviceView view;
  view.Init(task_manager_, tagger_client_, device_manager_, nullptr);

  const SharedPtr<TestDevice> device = ConnectTestDevice();
  ASSERT_TRUE(device);
  Q_EMIT device_manager_->DeviceConnected(index_);
  Song song(Song::Source::Device);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_id(1);
  song.set_url(QUrl::fromLocalFile(temp_dir_.filePath(u"song.mp3"_s)));
  device->collection_model()->AddReAddOrUpdate(SongList() << song);
  const QPersistentModelIndex view_index(view.model()->match(view.model()->index(0, 0), DeviceManager::Role_UniqueId, u"test"_s, 1, Qt::MatchExactly).value(0));
  QPersistentModelIndex artist_index;
  ASSERT_TRUE(WaitFor([&view, &view_index, &artist_index]() {
    artist_index = view.model()->match(view.model()->index(0, 0, view_index), Qt::DisplayRole, u"Artist"_s, 1, Qt::MatchExactly).value(0);
    return artist_index.isValid();
  }));
  view.setCurrentIndex(artist_index);

  const auto copy_to_collection = [&view, &artist_index]() {
    const QPoint pos = view.visualRect(artist_index).center();
#if QT_VERSION >= QT_VERSION_CHECK(6, 13, 0)
    QContextMenuEvent e(pos, view.viewport()->mapToGlobal(pos));
#else
    QContextMenuEvent e(QContextMenuEvent::Mouse, pos, view.viewport()->mapToGlobal(pos));
#endif
    QCoreApplication::sendEvent(view.viewport(), &e);
    QWidget *popup = QApplication::activePopupWidget();
    if (!popup) return false;
    bool triggered = false;
    const QList<QAction*> actions = popup->actions();
    for (QAction *action : actions) {
      if (action->text() == u"Copy to collection..."_s && action->isEnabled()) {
        action->trigger();
        triggered = true;
      }
    }
    popup->close();
    return triggered;
  };
  const auto after_copying = []() -> QComboBox* {
    const QWidgetList widgets = QApplication::topLevelWidgets();
    for (const QWidget *widget : widgets) {
      if (widget->isVisible() && qobject_cast<const OrganizeDialog*>(widget)) return widget->findChild<QComboBox*>(u"aftercopying"_s);
    }
    return nullptr;
  };

  // Like an MTP device.
  EXPECT_FALSE(copy_to_collection());

  // Like an iPod.
  device->songs_are_local_files = true;
  ASSERT_TRUE(copy_to_collection());
  ASSERT_TRUE(after_copying());
  EXPECT_FALSE(after_copying()->isEnabled());
  EXPECT_EQ(0, after_copying()->currentIndex());

  // Like a USB drive, moving is possible again.
  device->local_path = temp_dir_.path();
  ASSERT_TRUE(copy_to_collection());
  ASSERT_TRUE(after_copying());
  EXPECT_TRUE(after_copying()->isEnabled());

}

}  // namespace
