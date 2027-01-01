/*
 * Strawberry Music Player
 * Copyright 2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <atomic>
#include <functional>
#include <memory>

#include "gtest_include.h"

#include <glib-object.h>
#include <gst/gst.h>

#include <cdio/types.h>
#include <cdio/cdio.h>
#include <cdio/mmc.h>
#include <cdio/mmc_ll_cmds.h>

#include <QCoreApplication>
#include <QList>
#include <QMutex>
#include <QMutexLocker>
#include <QSemaphore>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUrl>
#include <QVariant>

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "core/taskmanager.h"
#include "covermanager/albumcoverloader.h"
#include "device/cddadevice.h"
#include "device/cddalister.h"
#include "device/devicedatabasebackend.h"
#include "device/devicelister.h"
#include "tagger/taggerclient.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

int test_drive = 0;
std::atomic<bool> drive_exists = true;
std::atomic<bool> drive_has_disc = false;
std::atomic<bool> drive_media_changed = false;
std::atomic<bool> drive_is_slow = false;
std::atomic<int> drives_open = 0;
std::atomic<int> loaded_count = 0;
QSemaphore command_started;
QSemaphore command_continue;
QMutex mutex_calls;
QStringList calls_in_main_thread;

void AddCall(const QString &function) {

  if (QThread::currentThread() != QCoreApplication::instance()->thread()) return;

  QMutexLocker l(&mutex_calls);
  calls_in_main_thread << function;

}

QStringList CallsInMainThread() {

  QMutexLocker l(&mutex_calls);
  return calls_in_main_thread;

}

bool WaitFor(const std::function<bool()> &condition) {
  return QTest::qWaitFor(condition, 10000);
}

GstStateChangeReturn ChangeState(GstElement *element, GstStateChange transition) {

  Q_UNUSED(element)
  if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
    ++loaded_count;
    drive_media_changed = true;
  }

  return GST_STATE_CHANGE_FAILURE;

}

void SetSourceProperty(GObject *object, guint property_id, const GValue *value, GParamSpec *param_spec) {

  Q_UNUSED(object)
  Q_UNUSED(property_id)
  Q_UNUSED(value)
  Q_UNUSED(param_spec)

}

void InitSourceClass(gpointer source_class, gpointer data) {

  Q_UNUSED(data)
  G_OBJECT_CLASS(source_class)->set_property = SetSourceProperty;
  g_object_class_install_property(G_OBJECT_CLASS(source_class), 1, g_param_spec_string("device", "Device", "Device", nullptr, G_PARAM_WRITABLE));
  GST_ELEMENT_CLASS(source_class)->change_state = ChangeState;
  gst_element_class_set_static_metadata(GST_ELEMENT_CLASS(source_class), "Test CD source", "Source/File", "CD which can't be read", "Strawberry");

}

// The CD source of GStreamer also uses libcdio, so it's replaced by one where no disc can be read, and the drive reports the disc as changed after it was loaded.
void RegisterSource() {

  static bool registered = false;
  if (registered) return;
  registered = true;

  const GType source_type = g_type_register_static_simple(GST_TYPE_ELEMENT, "StrawberryTestCdSource", sizeof(GstElementClass), InitSourceClass, sizeof(GstElement), nullptr, static_cast<GTypeFlags>(0));
  ASSERT_TRUE(gst_element_register(nullptr, "cdiocddasrc", GST_RANK_PRIMARY, source_type));

}

class TestDeviceLister : public DeviceLister {
 public:
  QStringList DeviceUniqueIDs() override { return QStringList(); }
  QVariantList DeviceIcons(const QString &id) override { Q_UNUSED(id) return QVariantList(); }
  QString DeviceManufacturer(const QString &id) override { Q_UNUSED(id) return QString(); }
  QString DeviceModel(const QString &id) override { Q_UNUSED(id) return QString(); }
  quint64 DeviceCapacity(const QString &id) override { Q_UNUSED(id) return 0; }
  quint64 DeviceFreeSpace(const QString &id) override { Q_UNUSED(id) return 0; }
  QVariantMap DeviceHardwareInfo(const QString &id) override { Q_UNUSED(id) return QVariantMap(); }
  QString MakeFriendlyName(const QString &id) override { Q_UNUSED(id) return QString(); }
  QList<QUrl> MakeDeviceUrls(const QString &id) override { Q_UNUSED(id) return QList<QUrl>(); }
  void UpdateDeviceFreeSpace(const QString &id) override { Q_UNUSED(id) }

 protected:
  bool Init() override { return true; }
};

}  // namespace

extern "C" {

CdIo_t *cdio_open(const char *psz_source, driver_id_t driver_id) {

  Q_UNUSED(psz_source)
  Q_UNUSED(driver_id)
  AddCall(u"open"_s);
  if (drive_is_slow) {
    command_started.release();
    command_continue.acquire();
  }
  if (!drive_exists) return nullptr;
  ++drives_open;

  return reinterpret_cast<CdIo_t*>(&test_drive);

}

void cdio_destroy(CdIo_t *p_cdio) {
  if (p_cdio) --drives_open;
}

char **cdio_get_devices(driver_id_t driver_id) {

  Q_UNUSED(driver_id)
  AddCall(u"get_devices"_s);
  char **devices = g_new0(char*, 2);
  devices[0] = g_strdup("/dev/strawberry-test-drive");

  return devices;

}

void cdio_free_device_list(char *device_list[]) {
  g_strfreev(device_list);
}

bool cdio_get_hwinfo(const CdIo_t *p_cdio, cdio_hwinfo_t *p_hw_info) {

  Q_UNUSED(p_cdio)
  AddCall(u"get_hwinfo"_s);
  *p_hw_info = cdio_hwinfo_t();
  std::strcpy(p_hw_info->psz_vendor, "TEST");
  std::strcpy(p_hw_info->psz_model, "Test drive  ");

  return true;

}

int cdio_get_media_changed(CdIo_t *p_cdio) {

  Q_UNUSED(p_cdio)
  AddCall(u"get_media_changed"_s);

  return drive_media_changed.exchange(false) ? 1 : 0;

}

driver_return_code_t mmc_get_event_status(const CdIo_t *p_cdio, uint8_t out_buf[2]) {

  Q_UNUSED(p_cdio)
  AddCall(u"get_event_status"_s);
  if (drive_is_slow) {
    command_started.release();
    command_continue.acquire();
  }
  out_buf[0] = 0;
  out_buf[1] = drive_has_disc ? 0x02 : 0;

  return DRIVER_OP_SUCCESS;

}

driver_return_code_t mmc_test_unit_ready(const CdIo_t *p_cdio, unsigned int i_timeout_ms) {

  Q_UNUSED(p_cdio)
  Q_UNUSED(i_timeout_ms)
  AddCall(u"test_unit_ready"_s);

  return DRIVER_OP_SUCCESS;

}

}  // extern "C"

namespace {

class CDDADriveTest : public ::testing::Test {
 protected:
  void SetUp() override {

    gst_init(nullptr, nullptr);
    RegisterSource();
    ASSERT_TRUE(temp_dir_.isValid());

    drive_exists = true;
    drive_has_disc = false;
    drive_media_changed = false;
    drive_is_slow = false;
    loaded_count = 0;
    {
      QMutexLocker l(&mutex_calls);
      calls_in_main_thread.clear();
    }

    task_manager_ = make_shared<TaskManager>();
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    DeviceDatabaseBackend device_backend;
    device_backend.Init(database_);
    DeviceDatabaseBackend::Device database_device;
    database_device.unique_id_ = u"test"_s;
    const int database_id = device_backend.AddDevice(database_device);
    ASSERT_NE(-1, database_id);

    albumcover_loader_ = make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>());
    device_ = std::make_unique<CDDADevice>(QUrl(u"cdda:/dev/strawberry-test-drive"_s), &lister_, u"test"_s, nullptr, task_manager_, database_, SharedPtr<TaggerClient>(), albumcover_loader_, database_id, true);

  }

  void TearDown() override {

    device_.reset();
    QCoreApplication::processEvents();
    database_->Close();
    EXPECT_EQ(0, drives_open);
    EXPECT_EQ(QStringList(), CallsInMainThread());

  }

  QTemporaryDir temp_dir_;
  TestDeviceLister lister_;
  SharedPtr<TaskManager> task_manager_;
  SharedPtr<Database> database_;
  SharedPtr<AlbumCoverLoader> albumcover_loader_;
  std::unique_ptr<CDDADevice> device_;
};

// Regression test: the drive was opened and read in the GUI thread each second, which waited for a slow drive.
TEST_F(CDDADriveTest, DriveIsNotReadInMainThread) {

  drive_has_disc = true;
  QSignalSpy connect_spy(&*device_, &ConnectedDevice::DeviceConnectFinished);
  QSignalSpy error_spy(&*device_, &ConnectedDevice::Error);

  ASSERT_TRUE(device_->Init());
  device_->ConnectAsync();
  ASSERT_TRUE(WaitFor([&connect_spy]() { return !connect_spy.isEmpty(); }));
  EXPECT_TRUE(connect_spy.first().at(1).toBool());

  // The disc can't be read.
  ASSERT_TRUE(WaitFor([&error_spy]() { return !error_spy.isEmpty(); }));
  EXPECT_EQ(1, loaded_count);

  // Another disc is inserted.
  QTest::qWait(1500);
  EXPECT_EQ(1, loaded_count);
  drive_media_changed = true;
  ASSERT_TRUE(WaitFor([&error_spy]() { return error_spy.count() == 2; }));
  EXPECT_EQ(2, loaded_count);

}

TEST_F(CDDADriveTest, FailedOpenIsReported) {

  drive_exists = false;
  QSignalSpy connect_spy(&*device_, &ConnectedDevice::DeviceConnectFinished);

  ASSERT_TRUE(device_->Init());
  device_->ConnectAsync();
  ASSERT_TRUE(WaitFor([&connect_spy]() { return !connect_spy.isEmpty(); }));
  EXPECT_FALSE(connect_spy.first().at(1).toBool());
  EXPECT_EQ(0, loaded_count);

}

// An empty drive is not an error, and a disc is loaded once when it's inserted, also when the drive reports it as changed after that.
TEST_F(CDDADriveTest, InsertedDiscIsLoadedOnce) {

  QSignalSpy error_spy(&*device_, &ConnectedDevice::Error);

  ASSERT_TRUE(device_->Init());
  device_->ConnectAsync();
  ASSERT_TRUE(WaitFor([]() { return loaded_count == 1; }));
  QTest::qWait(1500);
  EXPECT_EQ(0, error_spy.count());
  EXPECT_EQ(1, loaded_count);

  drive_has_disc = true;
  ASSERT_TRUE(WaitFor([&error_spy]() { return error_spy.count() == 1; }));
  QTest::qWait(2500);
  EXPECT_EQ(1, error_spy.count());
  EXPECT_EQ(2, loaded_count);

}

// The drive can't be ejected while it's open, so the device isn't closed until the drive has answered.
TEST_F(CDDADriveTest, DeviceIsClosedAfterDriveWasRead) {

  drive_is_slow = true;
  QSignalSpy connect_spy(&*device_, &ConnectedDevice::DeviceConnectFinished);
  QSignalSpy close_spy(&*device_, &ConnectedDevice::DeviceCloseFinished);

  ASSERT_TRUE(device_->Init());
  device_->ConnectAsync();
  ASSERT_TRUE(command_started.tryAcquire(1, 10000));

  device_->Close();
  QTest::qWait(200);
  EXPECT_EQ(0, close_spy.count());

  drive_is_slow = false;
  command_continue.release();
  EXPECT_TRUE(WaitFor([&close_spy]() { return !close_spy.isEmpty(); }));
  QTest::qWait(1200);
  EXPECT_EQ(1, close_spy.count());
  EXPECT_EQ(0, connect_spy.count());
  EXPECT_EQ(0, loaded_count);

}

// Regression test: the drive was opened in the GUI thread each time its name was read.
TEST_F(CDDADriveTest, DriveNameIsNotReadInMainThread) {

  const QString id = u"/dev/strawberry-test-drive"_s;

  CDDALister lister;
  QSignalSpy spy(&lister, &DeviceLister::DeviceAdded);
  lister.Start();
  ASSERT_TRUE(WaitFor([&spy]() { return !spy.isEmpty(); }));
  EXPECT_EQ(QStringList() << id, lister.DeviceUniqueIDs());
  EXPECT_EQ(u"Test drive"_s, lister.MakeFriendlyName(id));
  EXPECT_EQ(u"Test drive  "_s, lister.DeviceModel(id));
  EXPECT_EQ(u"TEST"_s, lister.DeviceManufacturer(id));
  lister.StopThread();

}

}  // namespace
