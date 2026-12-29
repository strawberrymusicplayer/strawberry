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

#include "gtest_include.h"

#include <QtGlobal>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSignalSpy>

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "core/sqlquery.h"
#include "device/devicedatabasebackend.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

class DeviceDatabaseBackendTest : public ::testing::Test {
 protected:
  void SetUp() override {

    ASSERT_TRUE(database_dir_.isValid());
    database_ = make_shared<Database>(nullptr, nullptr, database_dir_.filePath(u"strawberry.db"_s));
    ASSERT_TRUE(database_->startup_error().isEmpty()) << database_->startup_error().toStdString();
    backend_ = make_shared<DeviceDatabaseBackend>();
    backend_->Init(database_);

    device_.unique_id_ = u"test"_s;
    device_.friendly_name_ = u"Test device"_s;

  }

  void TearDown() override {
    database_->Close();
  }

  int DeviceCount() {
    QSqlDatabase db = database_->Connect();
    SqlQuery q(db);
    q.prepare(u"SELECT COUNT(*) FROM devices"_s);
    if (!q.Exec() || !q.next()) return -1;
    return q.value(0).toInt();
  }

  QStringList DeviceTables() {
    QSqlDatabase db = database_->Connect();
    return db.tables().filter(u"device_"_s);
  }

  QTemporaryDir database_dir_;
  SharedPtr<Database> database_;
  SharedPtr<DeviceDatabaseBackend> backend_;
  DeviceDatabaseBackend::Device device_;
};

TEST_F(DeviceDatabaseBackendTest, AddDeviceAddsRowAndTables) {

  const int id = backend_->AddDevice(device_);

  ASSERT_NE(-1, id);
  EXPECT_EQ(1, DeviceCount());
  EXPECT_TRUE(DeviceTables().contains(QStringLiteral("device_%1_songs").arg(id))) << DeviceTables().join(u' ').toStdString();

}

// Regression test: the songs of a device had no index for their URL, so looking up each song added by its URL went through all songs, loading a device with many songs took very long.
TEST_F(DeviceDatabaseBackendTest, SongsAreLookedUpByUrlWithIndex) {

  const int id = backend_->AddDevice(device_);
  ASSERT_NE(-1, id);

  // The lookup of CollectionBackend::AddOrUpdateSongs() for songs which are not in the database yet.
  QSqlDatabase db = database_->Connect();
  SqlQuery q(db);
  q.prepare(QStringLiteral("EXPLAIN QUERY PLAN SELECT ROWID FROM device_%1_songs WHERE (url = :url1 OR url = :url2 OR url = :url3 OR url = :url4) AND beginning = :beginning AND IFNULL(cue_path, '') = :cue_path ORDER BY unavailable ASC LIMIT 1").arg(id));
  q.BindValue(u":url1"_s, u"file:///music/song.mp3"_s);
  q.BindValue(u":url2"_s, u"file:///music/song.mp3"_s);
  q.BindValue(u":url3"_s, u"file:///music/song.mp3"_s);
  q.BindValue(u":url4"_s, u"file:///music/song.mp3"_s);
  q.BindValue(u":beginning"_s, 0);
  q.BindValue(u":cue_path"_s, QString());
  ASSERT_TRUE(q.Exec()) << q.lastError().text().toStdString();
  QStringList query_plan;
  while (q.next()) {
    query_plan << q.value(3).toString();
  }
  EXPECT_TRUE(query_plan.join(u'\n').contains(QStringLiteral("USING INDEX idx_device_%1_songs_url_beginning_cue_path").arg(id))) << query_plan.join(u'\n').toStdString();

}

// Regression test: when the transaction couldn't be started, the device row and its tables were saved outside of it, but the device wasn't connected.
TEST_F(DeviceDatabaseBackendTest, AddDeviceWithoutTransactionAddsNothing) {

  // A transaction which is already open on the same connection makes starting another one fail.
  QSqlDatabase db = database_->Connect();
  ASSERT_TRUE(db.transaction());

  QSignalSpy spy_error(&*database_, &Database::Error);
  const int id = backend_->AddDevice(device_);
  ASSERT_TRUE(db.commit());

  EXPECT_EQ(-1, id);
  EXPECT_EQ(0, DeviceCount());
  EXPECT_TRUE(DeviceTables().isEmpty()) << DeviceTables().join(u' ').toStdString();
  ASSERT_EQ(1, spy_error.count());
  EXPECT_TRUE(spy_error.at(0).at(0).toString().contains(device_.friendly_name_)) << spy_error.at(0).at(0).toString().toStdString();

}

// Regression test: when the transaction couldn't be started, the device row and its tables were removed one by one outside of it.
TEST_F(DeviceDatabaseBackendTest, RemoveDeviceWithoutTransactionRemovesNothing) {

  const int id = backend_->AddDevice(device_);
  ASSERT_NE(-1, id);
  const QStringList tables = DeviceTables();
  ASSERT_FALSE(tables.isEmpty());

  // A transaction which is already open on the same connection makes starting another one fail.
  QSqlDatabase db = database_->Connect();
  ASSERT_TRUE(db.transaction());
  QSignalSpy spy_error(&*database_, &Database::Error);
  backend_->RemoveDevice(id);
  ASSERT_TRUE(db.commit());

  EXPECT_EQ(1, DeviceCount());
  EXPECT_EQ(tables, DeviceTables());
  // The user is told about it.
  EXPECT_EQ(1, spy_error.count());

  // It can be removed when the transaction can be started.
  backend_->RemoveDevice(id);
  EXPECT_EQ(0, DeviceCount());
  EXPECT_TRUE(DeviceTables().isEmpty()) << DeviceTables().join(u' ').toStdString();
  EXPECT_EQ(1, spy_error.count());

}

// Regression test: when removing a device couldn't be saved, it was only logged.
TEST_F(DeviceDatabaseBackendTest, RemoveDeviceReportsFailedCommit) {

  const int id = backend_->AddDevice(device_);
  ASSERT_NE(-1, id);
  const QStringList tables = DeviceTables();

  // The foreign key is only checked by the commit, which fails.
  {
    QSqlDatabase db = database_->Connect();
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(u"PRAGMA foreign_keys = ON"_s));
    ASSERT_TRUE(q.exec(u"CREATE TABLE commit_parent (id INTEGER PRIMARY KEY)"_s));
    ASSERT_TRUE(q.exec(u"CREATE TABLE commit_child (parent_id INTEGER REFERENCES commit_parent (id) DEFERRABLE INITIALLY DEFERRED)"_s));
    ASSERT_TRUE(q.exec(u"CREATE TRIGGER fail_commit AFTER DELETE ON devices BEGIN INSERT INTO commit_child (parent_id) VALUES (1); END"_s));
  }

  QSignalSpy spy_error(&*database_, &Database::Error);
  backend_->RemoveDevice(id);

  EXPECT_EQ(1, spy_error.count());
  EXPECT_EQ(1, DeviceCount());
  EXPECT_EQ(tables, DeviceTables());

}

TEST_F(DeviceDatabaseBackendTest, AlbumCoverOptionsAreSaved) {

  device_.albumcover_options_.copy = false;
  device_.albumcover_options_.type = MusicStorage::AlbumCoverType::AlbumDirectory;
  device_.albumcover_options_.max_size = 500;
  const int id = backend_->AddDevice(device_);
  ASSERT_NE(-1, id);

  DeviceDatabaseBackend::DeviceList devices = backend_->GetAllDevices();
  ASSERT_EQ(1, devices.count());
  EXPECT_FALSE(devices.first().albumcover_options_.copy);
  EXPECT_EQ(MusicStorage::AlbumCoverType::AlbumDirectory, devices.first().albumcover_options_.type);
  EXPECT_EQ(500, devices.first().albumcover_options_.max_size);

  MusicStorage::AlbumCoverOptions albumcover_options;
  albumcover_options.copy = true;
  albumcover_options.type = MusicStorage::AlbumCoverType::Embedded;
  albumcover_options.max_size = 1000;
  backend_->SetDeviceOptions(id, device_.friendly_name_, device_.icon_name_, device_.transcode_mode_, device_.transcode_format_, albumcover_options);

  devices = backend_->GetAllDevices();
  ASSERT_EQ(1, devices.count());
  EXPECT_TRUE(devices.first().albumcover_options_.copy);
  EXPECT_EQ(MusicStorage::AlbumCoverType::Embedded, devices.first().albumcover_options_.type);
  EXPECT_EQ(1000, devices.first().albumcover_options_.max_size);

}

// Devices saved before the album cover options were added copy the album covers as they are.
TEST_F(DeviceDatabaseBackendTest, AlbumCoverOptionsDefaultToCopyingAsIs) {

  const int id = backend_->AddDevice(device_);
  ASSERT_NE(-1, id);

  {
    QSqlDatabase db = database_->Connect();
    SqlQuery q(db);
    q.prepare(u"INSERT INTO devices (unique_id, friendly_name, schema_version) VALUES ('old', 'Old device', (SELECT schema_version FROM devices WHERE ROWID=:id))"_s);
    q.BindValue(u":id"_s, id);
    ASSERT_TRUE(q.Exec());
  }

  const DeviceDatabaseBackend::DeviceList devices = backend_->GetAllDevices();
  ASSERT_EQ(2, devices.count());
  int old_devices = 0;
  for (const DeviceDatabaseBackend::Device &device : devices) {
    if (device.unique_id_ != "old"_L1) continue;
    ++old_devices;
    EXPECT_TRUE(device.albumcover_options_.copy);
    EXPECT_EQ(MusicStorage::AlbumCoverType::PreserveAsIs, device.albumcover_options_.type);
    EXPECT_EQ(0, device.albumcover_options_.max_size);
  }
  EXPECT_EQ(1, old_devices);

}

}  // namespace
