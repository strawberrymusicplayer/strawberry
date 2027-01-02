/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <atomic>
#include <memory>
#include <functional>

#include "gtest_include.h"

#include <gst/gst.h>

#include <QCoreApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QListWidget>
#include <QRadioButton>
#include <QStackedWidget>
#include <QString>
#include <QStringList>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>
#include <QTranslator>
#include <QUrl>
#include <QVariantMap>

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "core/musicstorage.h"
#include "core/song.h"
#include "core/taskmanager.h"
#include "covermanager/albumcoverloader.h"
#include "device/connecteddevice.h"
#include "device/devicedatabasebackend.h"
#include "device/deviceinfo.h"
#include "device/devicelister.h"
#include "device/devicemanager.h"
#include "device/deviceproperties.h"
#include "tagger/taggerclient.h"
#include "transcoder/transcoder.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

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
    return 0;
  }
  quint64 DeviceFreeSpace(const QString &id) override {
    Q_UNUSED(id)
    return 0;
  }
  QVariantMap DeviceHardwareInfo(const QString &id) override {
    Q_UNUSED(id)
    return hardware_info;
  }
  QString MakeFriendlyName(const QString &id) override {
    Q_UNUSED(id)
    return QString();
  }
  QList<QUrl> MakeDeviceUrls(const QString &id) override {
    Q_UNUSED(id)
    return QList<QUrl>();
  }
  void UpdateDeviceFreeSpace(const QString &id) override { Q_UNUSED(id) }

  QVariantMap hardware_info;

 protected:
  bool Init() override { return true; }
};

// Translates a label of the lister, the test lister has the class name of the base class.
class TestTranslator : public QTranslator {
 public:
  bool isEmpty() const override { return false; }
  QString translate(const char *context, const char *source_text, const char *disambiguation, int n) const override {
    Q_UNUSED(disambiguation)
    Q_UNUSED(n)
    return QLatin1String(context) == "DeviceLister"_L1 && QLatin1String(source_text) == "Serial number"_L1 ? u"Seriennummer"_s : QString();
  }
};

class TestDevice : public ConnectedDevice {
 public:
  using ConnectedDevice::ConnectedDevice;

  ~TestDevice() override {
    if (deleted_in_thread) *deleted_in_thread = QThread::currentThread();
  }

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
  bool GetSupportedFiletypes(QList<Song::FileType> &filetypes) override {
    ++format_requests;
    while (block_formats && block_formats->load()) {
      QThread::msleep(10);
    }
    filetypes << Song::FileType::FLAC << Song::FileType::MPEG;
    return true;
  }

  std::atomic<int> format_requests = 0;
  // Loading the formats waits while this is set, like for a device which takes long to reply.
  std::atomic<bool> *block_formats = nullptr;
  // Set to the thread the device is deleted in.
  std::atomic<QThread*> *deleted_in_thread = nullptr;
};

class DevicePropertiesTest : public ::testing::Test {
 protected:
  void SetUp() override {

    gst_init(nullptr, nullptr);
    ASSERT_TRUE(temp_dir_.isValid());

    task_manager_ = make_shared<TaskManager>();
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    tagger_client_ = make_shared<TaggerClient>();
    albumcover_loader_ = make_shared<AlbumCoverLoader>(tagger_client_);

    DeviceDatabaseBackend backend;
    backend.Init(database_);
    DeviceDatabaseBackend::Device device;
    device.unique_id_ = u"test"_s;
    device.friendly_name_ = u"Test"_s;
    const int database_id = backend.AddDevice(device);
    ASSERT_NE(-1, database_id);

    device_manager_ = make_shared<DeviceManager>(task_manager_, database_, tagger_client_, albumcover_loader_);
    // The computer running the test can have devices too, like a CD drive.
    ASSERT_TRUE(WaitFor([this]() { return TestDeviceIndex().isValid(); }));
    index_ = TestDeviceIndex();

    DeviceInfo *info = device_manager_->GetDevice(index_);
    ASSERT_TRUE(info);
    info->transcode_mode_ = MusicStorage::TranscodeMode::Transcode_Always;
    info->transcode_format_ = Song::FileType::FLAC;
    info->backends_ << DeviceInfo::Backend(&lister_, u"test"_s);
    device_ = make_shared<TestDevice>(QUrl(u"test:device"_s), &lister_, u"test"_s, &*device_manager_, task_manager_, database_, tagger_client_, albumcover_loader_, database_id, false);
    device_->block_formats = &block_formats_;
    device_->deleted_in_thread = &device_deleted_in_thread_;
    info->device_ = device_;

    dialog_ = std::make_unique<DeviceProperties>();
    dialog_->Init(device_manager_);

  }

  void TearDown() override {
    // Loading the formats is not left waiting when a test failed, and it's finished, so the device is not deleted after this test.
    block_formats_ = false;
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();
    dialog_.reset();
    DeviceInfo *info = device_manager_->GetDevice(index_);
    info->device_.reset();
    info->backends_.clear();
    device_.reset();
    device_manager_.reset();
    QCoreApplication::processEvents();
    database_->Close();
  }

  QModelIndex TestDeviceIndex() const {
    for (int row = 0; row < device_manager_->rowCount(QModelIndex()); ++row) {
      const QModelIndex idx = device_manager_->index(row, 0, QModelIndex());
      if (idx.data(DeviceManager::Role_UniqueId).toString() == u"test"_s) return idx;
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

  QRadioButton *RadioButton(const QString &name) const { return dialog_->findChild<QRadioButton*>(name); }
  QComboBox *FormatComboBox() const { return dialog_->findChild<QComboBox*>(u"transcode_format"_s); }
  QListWidget *IconList() const { return dialog_->findChild<QListWidget*>(u"icon"_s); }
  QStackedWidget *FormatsStack() const { return dialog_->findChild<QStackedWidget*>(u"formats_stack"_s); }

  bool FormatsLoaded() const { return FormatsStack()->currentWidget()->objectName() == u"formats_page"_s; }

  // Progress of a scan or copy changes the device in the model.
  void ProgressChanged() {
    for (int i = 0; i < 3; ++i) {
      Q_EMIT device_manager_->dataChanged(index_, index_);
      QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
  }

  QTemporaryDir temp_dir_;
  SharedPtr<TaskManager> task_manager_;
  SharedPtr<Database> database_;
  SharedPtr<TaggerClient> tagger_client_;
  SharedPtr<AlbumCoverLoader> albumcover_loader_;
  SharedPtr<DeviceManager> device_manager_;
  QPersistentModelIndex index_;
  TestLister lister_;
  SharedPtr<TestDevice> device_;
  std::unique_ptr<DeviceProperties> dialog_;
  // Kept here, not in the test, so they outlive the device also when a test failed.
  std::atomic<bool> block_formats_ = false;
  std::atomic<QThread*> device_deleted_in_thread_ = nullptr;
};

// Regression test: every change of the device in the model set the saved choices again, and replaced the page with the choices with the loading page.
TEST_F(DevicePropertiesTest, ProgressKeepsUnsavedChoices) {

  dialog_->ShowDevice(index_);
  ASSERT_TRUE(WaitFor([this]() { return FormatsLoaded(); }));
  ASSERT_TRUE(RadioButton(u"transcode_all"_s)->isChecked());
  ASSERT_EQ(1, device_->format_requests.load());

  const QString saved_format = FormatComboBox()->currentText();
  int other_format_index = -1;
  for (int i = 0; i < FormatComboBox()->count() && other_format_index == -1; ++i) {
    if (FormatComboBox()->itemText(i) != saved_format) other_format_index = i;
  }
  ASSERT_NE(-1, other_format_index);
  FormatComboBox()->setCurrentIndex(other_format_index);
  const QString chosen_format = FormatComboBox()->currentText();
  RadioButton(u"transcode_off"_s)->setChecked(true);

  ProgressChanged();

  EXPECT_TRUE(FormatsLoaded());
  EXPECT_EQ(1, device_->format_requests.load());
  EXPECT_TRUE(RadioButton(u"transcode_off"_s)->isChecked());
  EXPECT_EQ(chosen_format, FormatComboBox()->currentText());

}

// Opening the dialog again shows what's saved, not what was not saved the last time.
TEST_F(DevicePropertiesTest, OpeningDialogLoadsSavedChoices) {

  dialog_->ShowDevice(index_);
  ASSERT_TRUE(WaitFor([this]() { return FormatsLoaded(); }));
  const QString saved_format = FormatComboBox()->currentText();
  RadioButton(u"transcode_off"_s)->setChecked(true);
  FormatComboBox()->setCurrentIndex(FormatComboBox()->currentIndex() == 0 ? 1 : 0);
  ASSERT_NE(saved_format, FormatComboBox()->currentText());

  dialog_->ShowDevice(index_);

  EXPECT_TRUE(RadioButton(u"transcode_all"_s)->isChecked());
  ASSERT_TRUE(WaitFor([this]() { return device_->format_requests.load() == 2 && FormatsLoaded(); }));
  EXPECT_EQ(saved_format, FormatComboBox()->currentText());

}

TEST_F(DevicePropertiesTest, AlbumCoverOptionsAreLoadedAndSaved) {

  DeviceInfo *info = device_manager_->GetDevice(index_);
  info->albumcover_options_.copy = true;
  info->albumcover_options_.type = MusicStorage::AlbumCoverType::Embedded;
  info->albumcover_options_.max_size = 500;

  dialog_->ShowDevice(index_);

  QCheckBox *copy = dialog_->findChild<QCheckBox*>(u"albumcover_copy"_s);
  QComboBox *type = dialog_->findChild<QComboBox*>(u"albumcover_type"_s);
  QComboBox *max_size = dialog_->findChild<QComboBox*>(u"albumcover_max_size"_s);
  ASSERT_TRUE(copy && type && max_size);
  EXPECT_TRUE(copy->isChecked());
  EXPECT_EQ(static_cast<int>(MusicStorage::AlbumCoverType::Embedded), type->currentData().toInt());
  EXPECT_EQ(500, max_size->currentData().toInt());
  EXPECT_TRUE(type->isEnabled());

  // The type and size don't apply when the album covers are not copied.
  copy->setChecked(false);
  EXPECT_FALSE(type->isEnabled());
  EXPECT_FALSE(max_size->isEnabled());
  type->setCurrentIndex(type->findData(static_cast<int>(MusicStorage::AlbumCoverType::AlbumDirectory)));
  max_size->setCurrentIndex(max_size->findData(1000));

  dialog_->accept();

  EXPECT_FALSE(index_.data(DeviceManager::Role_AlbumCoverCopy).toBool());
  EXPECT_EQ(static_cast<int>(MusicStorage::AlbumCoverType::AlbumDirectory), index_.data(DeviceManager::Role_AlbumCoverType).toInt());
  EXPECT_EQ(1000, index_.data(DeviceManager::Role_AlbumCoverMaxSize).toInt());

}

// Regression test: when the device was closed while its formats were loaded, the thread-pool thread loading them had the last reference to the device, so the device was deleted in that thread instead of its own.
TEST_F(DevicePropertiesTest, DeviceClosedWhileLoadingFormatsIsDeletedInItsThread) {

  TestDevice *device = &*device_;
  block_formats_ = true;

  dialog_->ShowDevice(index_);
  ASSERT_TRUE(WaitFor([device]() { return device->format_requests.load() == 1; }));

  // The device is closed, so loading the formats has the last reference.
  device_manager_->GetDevice(index_)->device_.reset();
  device_.reset();
  ASSERT_EQ(nullptr, device_deleted_in_thread_.load());
  block_formats_ = false;

  ASSERT_TRUE(WaitFor([this]() { return device_deleted_in_thread_.load() != nullptr; }));
  EXPECT_EQ(QThread::currentThread(), device_deleted_in_thread_.load());

}

// Regression test: the format was saved from the format list also when the formats of the device were not loaded, like when the device is not connected, so the saved format was replaced with the first format in the list or the format of the device shown before.
TEST_F(DevicePropertiesTest, FormatIsKeptWhenFormatsAreNotLoaded) {

  // The formats are being loaded.
  TestDevice *device = &*device_;
  block_formats_ = true;
  dialog_->ShowDevice(index_);
  ASSERT_TRUE(WaitFor([device]() { return device->format_requests.load() == 1; }));
  ASSERT_FALSE(FormatsLoaded());
  // The format list isn't set for the device yet, it has the first format.
  ASSERT_NE(Transcoder::PresetForFileType(Song::FileType::FLAC).name_, FormatComboBox()->currentText());
  dialog_->accept();
  EXPECT_EQ(static_cast<int>(Song::FileType::FLAC), index_.data(DeviceManager::Role_TranscodeFormat).toInt());

  // The device is not connected.
  block_formats_ = false;
  device_manager_->GetDevice(index_)->device_.reset();
  dialog_->ShowDevice(index_);
  ASSERT_EQ(u"formats_page_not_connected"_s, FormatsStack()->currentWidget()->objectName());
  dialog_->accept();
  EXPECT_EQ(static_cast<int>(Song::FileType::FLAC), index_.data(DeviceManager::Role_TranscodeFormat).toInt());

}

// Regression test: an icon which isn't in the list, like one from the system theme, was replaced with the default icon, or with the icon of the device shown before.
TEST_F(DevicePropertiesTest, IconWhichIsNotInListIsKept) {

  DeviceInfo *info = device_manager_->GetDevice(index_);

  info->LoadIcon(QVariantList() << u"device-phone"_s, QString());
  dialog_->ShowDevice(index_);
  ASSERT_TRUE(IconList()->currentItem());
  EXPECT_EQ(u"device-phone"_s, IconList()->currentItem()->data(Qt::UserRole).toString());
  const int icon_count = IconList()->count();

  info->LoadIcon(QVariantList() << u"edit-delete"_s, QString());
  ASSERT_EQ(u"edit-delete"_s, index_.data(DeviceManager::Role_IconName).toString());
  dialog_->ShowDevice(index_);
  ASSERT_TRUE(IconList()->currentItem());
  EXPECT_EQ(u"edit-delete"_s, IconList()->currentItem()->data(Qt::UserRole).toString());
  EXPECT_FALSE(IconList()->currentItem()->icon().isNull());
  EXPECT_EQ(icon_count + 1, IconList()->count());
  // The icon is added last, so the list must be scrolled to it.
  EXPECT_TRUE(WaitFor([this]() { return IconList()->viewport()->rect().contains(IconList()->visualItemRect(IconList()->currentItem())); }));
  dialog_->accept();
  EXPECT_EQ(u"edit-delete"_s, index_.data(DeviceManager::Role_IconName).toString());

  // The icon is only in the list for this device.
  info->LoadIcon(QVariantList() << u"device-ipod"_s, QString());
  dialog_->ShowDevice(index_);
  EXPECT_EQ(icon_count, IconList()->count());
  EXPECT_EQ(u"device-ipod"_s, IconList()->currentItem()->data(Qt::UserRole).toString());

  // Another icon can still be chosen.
  IconList()->setCurrentRow(0);
  dialog_->accept();
  EXPECT_EQ(u"device"_s, index_.data(DeviceManager::Role_IconName).toString());

}

// Regression test: the labels of the hardware information were marked for translation, but not translated.
TEST_F(DevicePropertiesTest, HardwareInfoLabelsAreTranslated) {

  lister_.hardware_info.insert(u"Serial number"_s, u"1234"_s);
  lister_.hardware_info.insert(u"UUID"_s, u"5678"_s);

  TestTranslator translator;
  ASSERT_TRUE(QCoreApplication::installTranslator(&translator));
  dialog_->ShowDevice(index_);
  QCoreApplication::removeTranslator(&translator);

  const QTableWidget *hardware_info = dialog_->findChild<QTableWidget*>(u"hardware_info"_s);
  ASSERT_TRUE(hardware_info);
  QVariantMap shown_info;
  for (int row = 0; row < hardware_info->rowCount(); ++row) {
    shown_info.insert(hardware_info->item(row, 0)->text(), hardware_info->item(row, 1)->text());
  }
  EXPECT_EQ(4, shown_info.count());
  EXPECT_EQ(u"1234"_s, shown_info.value(u"Seriennummer"_s).toString());
  // A label without a translation is shown as it is.
  EXPECT_EQ(u"5678"_s, shown_info.value(u"UUID"_s).toString());

}

}  // namespace
