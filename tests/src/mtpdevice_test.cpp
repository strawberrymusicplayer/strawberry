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

#include <cstdint>
#include <cstdlib>
#include <memory>

#include "gtest_include.h"

#include <libmtp.h>

#include <QCoreApplication>
#include <QByteArray>
#include <QFile>
#include <QIODevice>
#include <QList>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QUrl>
#include <QVariant>

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "core/musicstorage.h"
#include "core/song.h"
#include "core/taskmanager.h"
#include "covermanager/albumcoverloader.h"
#include "device/devicedatabasebackend.h"
#include "device/devicelister.h"
#include "device/mtpdevice.h"
#include "tagger/taggerclient.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

LIBMTP_mtpdevice_t test_device;
QByteArray sent_data;

}  // namespace

// These functions are used instead of the ones of libmtp, so no device is needed.
LIBMTP_mtpdevice_t *LIBMTP_Open_Raw_Device(LIBMTP_raw_device_t *raw_device) {
  Q_UNUSED(raw_device)
  return &test_device;
}

void LIBMTP_Release_Device(LIBMTP_mtpdevice_t *device) { Q_UNUSED(device) }

LIBMTP_track_t *LIBMTP_Get_Tracklisting_With_Callback(LIBMTP_mtpdevice_t *device, LIBMTP_progressfunc_t const callback, void const *const data) {
  Q_UNUSED(device)
  Q_UNUSED(callback)
  Q_UNUSED(data)
  return nullptr;
}

int LIBMTP_Get_Supported_Filetypes(LIBMTP_mtpdevice_t *device, uint16_t **const filetypes, uint16_t *const length) {

  Q_UNUSED(device)

  *filetypes = static_cast<uint16_t*>(malloc(sizeof(uint16_t)));
  (*filetypes)[0] = LIBMTP_FILETYPE_MP3;
  *length = 1;

  return 0;

}

// Like libmtp, this sends as many bytes as the size of the track.
int LIBMTP_Send_Track_From_File(LIBMTP_mtpdevice_t *device, char const *const path, LIBMTP_track_t *const metadata, LIBMTP_progressfunc_t const callback, void const *const data) {

  Q_UNUSED(device)
  Q_UNUSED(callback)
  Q_UNUSED(data)

  QFile file(QString::fromUtf8(path));
  if (!file.open(QIODevice::ReadOnly)) return -1;
  sent_data = file.read(static_cast<qint64>(metadata->filesize));
  metadata->item_id = 1;

  return 0;

}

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

class MtpDeviceTest : public ::testing::Test {
 protected:
  void SetUp() override {

    sent_data.clear();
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
    device_ = std::make_unique<MtpDevice>(QUrl(u"mtp://usb-1-2/?vendor=Test&product=Test"_s), &lister_, u"test"_s, nullptr, task_manager_, database_, SharedPtr<TaggerClient>(), albumcover_loader_, database_id, true);
    ASSERT_TRUE(device_->Init());
    QSignalSpy spy(&*device_, &ConnectedDevice::DeviceConnectFinished);
    device_->ConnectAsync();
    ASSERT_TRUE(spy.wait(10000));
    ASSERT_TRUE(spy.first().at(1).toBool());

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
  std::unique_ptr<MtpDevice> device_;
};

// Regression test: only the size in the collection was sent, so a file which was larger since its last scan was cut off, and the original was removed when it was moved.
TEST_F(MtpDeviceTest, WholeFileIsSentWhenSizeChanged) {

  const QByteArray file_data(1000, 'x');
  const QString filename = temp_dir_.filePath(u"song.mp3"_s);
  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  ASSERT_EQ(file_data.size(), file.write(file_data));
  file.close();

  MusicStorage::CopyJob job;
  job.source_ = filename;
  job.remove_original_ = true;
  job.metadata_.set_valid(true);
  job.metadata_.set_title(u"Song"_s);
  job.metadata_.set_url(QUrl::fromLocalFile(filename));
  job.metadata_.set_basefilename(u"song.mp3"_s);
  job.metadata_.set_filetype(Song::FileType::MPEG);
  job.metadata_.set_filesize(400);

  QList<Song::FileType> supported_filetypes;
  ASSERT_TRUE(device_->StartCopy(supported_filetypes));
  QString error_text;
  EXPECT_TRUE(device_->CopyToStorage(job, error_text)) << error_text.toStdString();
  EXPECT_TRUE(device_->FinishCopy(true, error_text));

  EXPECT_EQ(file_data, sent_data);
  EXPECT_FALSE(QFile::exists(filename));

}

}  // namespace
