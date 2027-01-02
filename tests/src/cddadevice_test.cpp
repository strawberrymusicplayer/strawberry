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

#include <memory>

#include "gtest_include.h"

#include <gst/gst.h>

#include <QCoreApplication>
#include <QList>
#include <QMetaObject>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QUrl>
#include <QVariant>

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "core/song.h"
#include "core/taskmanager.h"
#include "covermanager/albumcoverloader.h"
#include "device/cddadevice.h"
#include "device/devicedatabasebackend.h"
#include "device/devicelister.h"
#include "tagger/taggerclient.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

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

// The device isn't initialized, so no drive of this computer is used.
class CDDADeviceTest : public ::testing::Test {
 protected:
  void SetUp() override {

    gst_init(nullptr, nullptr);
    ASSERT_TRUE(temp_dir_.isValid());

    task_manager_ = make_shared<TaskManager>();
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    DeviceDatabaseBackend device_backend;
    device_backend.Init(database_);
    DeviceDatabaseBackend::Device database_device;
    database_device.unique_id_ = u"test"_s;
    const int database_id = device_backend.AddDevice(database_device);
    ASSERT_NE(-1, database_id);

    albumcover_loader_ = make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>());
    device_ = std::make_unique<CDDADevice>(QUrl(u"cdda:/dev/strawberry-test-missing"_s), &lister_, u"test"_s, nullptr, task_manager_, database_, SharedPtr<TaggerClient>(), albumcover_loader_, database_id, true);

  }

  void TearDown() override {
    device_.reset();
    QCoreApplication::processEvents();
    database_->Close();
  }

  QTemporaryDir temp_dir_;
  TestDeviceLister lister_;
  SharedPtr<TaskManager> task_manager_;
  SharedPtr<Database> database_;
  SharedPtr<AlbumCoverLoader> albumcover_loader_;
  std::unique_ptr<CDDADevice> device_;
};

// Regression test: a CD which could not be read was shown without songs and without an error.
TEST_F(CDDADeviceTest, ReadErrorIsReported) {

  QSignalSpy spy(&*device_, &ConnectedDevice::Error);
  device_->LoadSongs();
  ASSERT_TRUE(spy.wait(10000));
  QCoreApplication::processEvents();
  EXPECT_EQ(1, spy.count());

}

// The songs can be played without the tags, so it's not reported when only loading the tags failed, for example when offline.
TEST_F(CDDADeviceTest, TagErrorIsNotReportedWhenSongsAreLoaded) {

  QSignalSpy spy(&*device_, &ConnectedDevice::Error);
  Song song(Song::Source::CDDA);
  song.set_valid(true);
  song.set_title(u"Track 1"_s);
  song.set_url(QUrl(u"cdda:///dev/sr0/1"_s));
  ASSERT_TRUE(QMetaObject::invokeMethod(&*device_, "SongsLoaded", Qt::DirectConnection, Q_ARG(SongList, SongList() << song)));
  ASSERT_TRUE(QMetaObject::invokeMethod(&*device_, "SongLoadingError", Qt::DirectConnection, Q_ARG(QString, u"Host not found"_s)));
  EXPECT_EQ(0, spy.count());

}

TEST_F(CDDADeviceTest, SongsCannotBeDeleted) {
  EXPECT_FALSE(device_->CanDeleteSongs());
}

}  // namespace
