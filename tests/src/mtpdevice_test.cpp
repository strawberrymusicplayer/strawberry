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
#include <cstring>
#include <limits>
#include <memory>

#include "gtest_include.h"

#include <libmtp.h>

#include <QCoreApplication>
#include <QByteArray>
#include <QFile>
#include <QIODevice>
#include <QList>
#include <QMap>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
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
// The files in the music folder of the device with their IDs.
QMap<QString, uint32_t> device_files;
LIBMTP_devicestorage_t device_storage;
bool device_empty = false;
bool device_locked = false;
bool device_can_open = true;
uint64_t device_free_space = 1000;
int open_connections = 0;
int errors_cleared = 0;

}  // namespace

// These functions are used instead of the ones of libmtp, so no device is needed.
LIBMTP_mtpdevice_t *LIBMTP_Open_Raw_Device(LIBMTP_raw_device_t *raw_device) {
  Q_UNUSED(raw_device)
  if (!device_can_open) return nullptr;
  test_device.storage = device_locked ? nullptr : &device_storage;
  ++open_connections;
  return &test_device;
}

void LIBMTP_Release_Device(LIBMTP_mtpdevice_t *device) {
  Q_UNUSED(device)
  --open_connections;
}

LIBMTP_track_t *LIBMTP_Get_Tracklisting_With_Callback(LIBMTP_mtpdevice_t *device, LIBMTP_progressfunc_t const callback, void const *const data) {
  Q_UNUSED(device)
  Q_UNUSED(callback)
  Q_UNUSED(data)

  if (device_empty || device_locked) return nullptr;

  // One song is already on the device.
  device_files.insert(u"01 - Intro.mp3"_s, 1);
  LIBMTP_track_t *track = LIBMTP_new_track_t();
  track->item_id = 1;
  track->filename = strdup("01 - Intro.mp3");
  track->title = strdup("Intro");
  track->artist = strdup("Artist");
  track->album = strdup("First");
  track->filetype = LIBMTP_FILETYPE_MP3;

  return track;

}

int LIBMTP_Get_Supported_Filetypes(LIBMTP_mtpdevice_t *device, uint16_t **const filetypes, uint16_t *const length) {

  Q_UNUSED(device)

  *filetypes = static_cast<uint16_t*>(malloc(sizeof(uint16_t)));
  (*filetypes)[0] = LIBMTP_FILETYPE_MP3;
  *length = 1;

  return 0;

}

int LIBMTP_Delete_Object(LIBMTP_mtpdevice_t *device, uint32_t object_id) {

  Q_UNUSED(device)

  const QString filename = device_files.key(object_id);
  return device_files.remove(filename) == 1 ? 0 : -1;

}

LIBMTP_error_t *LIBMTP_Get_Errorstack(LIBMTP_mtpdevice_t *device) {
  Q_UNUSED(device)
  return nullptr;
}

void LIBMTP_Clear_Errorstack(LIBMTP_mtpdevice_t *device) {
  Q_UNUSED(device)
  ++errors_cleared;
}

int LIBMTP_Get_Storage(LIBMTP_mtpdevice_t *device, int const sortby) {

  Q_UNUSED(sortby)

  // Like libmtp, the storages are removed when they can't be read.
  device->storage = device_locked ? nullptr : &device_storage;
  device_storage.FreeSpaceInBytes = device_free_space;

  return device_locked ? -1 : 0;

}

// Like libmtp, this sends as many bytes as the size of the track.
// Like Android, this refuses a file when there is already one with the same name.
int LIBMTP_Send_Track_From_File(LIBMTP_mtpdevice_t *device, char const *const path, LIBMTP_track_t *const metadata, LIBMTP_progressfunc_t const callback, void const *const data) {

  Q_UNUSED(device)
  Q_UNUSED(callback)
  Q_UNUSED(data)

  const QString filename = QString::fromUtf8(metadata->filename);
  if (device_files.contains(filename)) return -1;

  QFile file(QString::fromUtf8(path));
  if (!file.open(QIODevice::ReadOnly)) return -1;
  sent_data = file.read(static_cast<qint64>(metadata->filesize));
  static uint32_t last_item_id = 1;
  metadata->item_id = ++last_item_id;
  device_files.insert(filename, metadata->item_id);
  if (device_free_space != std::numeric_limits<uint64_t>::max()) device_free_space -= metadata->filesize;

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
  void UpdateDeviceFreeSpace(const QString &id) override {
    Q_UNUSED(id)
    ++updates;
    connections_when_updated = open_connections;
  }
  void SetDeviceFreeSpace(const QString &id, const quint64 free_space) override {
    EXPECT_EQ(u"test"_s, id);
    free_spaces << free_space;
  }

  int updates = 0;
  int connections_when_updated = 0;
  QList<quint64> free_spaces;

 protected:
  bool Init() override { return true; }
};

class MtpDeviceTest : public ::testing::Test {
 protected:
  void SetUp() override {

    sent_data.clear();
    device_files.clear();
    device_empty = false;
    device_locked = false;
    device_can_open = true;
    device_free_space = 1000;
    ASSERT_TRUE(temp_dir_.isValid());

    task_manager_ = make_shared<TaskManager>();
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    DeviceDatabaseBackend device_backend;
    device_backend.Init(database_);
    DeviceDatabaseBackend::Device database_device;
    database_device.unique_id_ = u"test"_s;
    database_id_ = device_backend.AddDevice(database_device);
    ASSERT_NE(-1, database_id_);

    albumcover_loader_ = make_shared<AlbumCoverLoader>(SharedPtr<TaggerClient>());
    ASSERT_TRUE(Connect());

  }

  // Connects the device again when it's connected, returns if it was loaded.
  bool Connect() {

    device_ = std::make_unique<MtpDevice>(QUrl(u"mtp://usb-1-2/?vendor=Test&product=Test"_s), &lister_, u"test"_s, nullptr, task_manager_, database_, SharedPtr<TaggerClient>(), albumcover_loader_, database_id_, true);
    EXPECT_TRUE(device_->Init());
    errors_.clear();
    QObject::connect(&*device_, &ConnectedDevice::Error, &*device_, [this](const QString &error) { errors_ << error; });
    QSignalSpy spy(&*device_, &ConnectedDevice::DeviceConnectFinished);
    device_->ConnectAsync();
    EXPECT_TRUE(spy.wait(10000));

    return spy.count() == 1 && spy.first().at(1).toBool();

  }

  int SavedSongCount() {

    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    EXPECT_TRUE(q.exec(u"SELECT COUNT(*) FROM device_%1_songs WHERE unavailable = 0"_s.arg(database_id_)));
    return q.next() ? q.value(0).toInt() : -1;

  }

  void TearDown() override {
    device_.reset();
    QCoreApplication::processEvents();
    database_->Close();
  }

  // Copies a song like Organize, returns if the device accepted it.
  bool CopySong(const QString &filename, const QString &title, const QString &album) {

    const QString source = temp_dir_.filePath(u"source.mp3"_s);
    QFile file(source);
    EXPECT_TRUE(file.open(QIODevice::WriteOnly));
    EXPECT_EQ(4, file.write("data"));
    file.close();

    MusicStorage::CopyJob job;
    job.source_ = source;
    job.metadata_.set_valid(true);
    job.metadata_.set_title(title);
    job.metadata_.set_artist(u"Artist"_s);
    job.metadata_.set_album(album);
    job.metadata_.set_basefilename(filename);
    job.metadata_.set_filetype(Song::FileType::MPEG);

    QList<Song::FileType> supported_filetypes;
    EXPECT_TRUE(device_->StartCopy(supported_filetypes));
    QString error_text;
    const bool success = device_->CopyToStorage(job, error_text);
    device_->FinishCopy(success, error_text);

    return success;

  }

  QTemporaryDir temp_dir_;
  TestDeviceLister lister_;
  SharedPtr<TaskManager> task_manager_;
  SharedPtr<Database> database_;
  SharedPtr<AlbumCoverLoader> albumcover_loader_;
  std::unique_ptr<MtpDevice> device_;
  int database_id_ = -1;
  QStringList errors_;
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

// Regression test: another song with the same filename was refused, like the first track of two albums, since all songs are sent to the same folder.
TEST_F(MtpDeviceTest, OtherSongWithSameFilenameIsCopied) {

  EXPECT_TRUE(CopySong(u"01 - Intro.mp3"_s, u"Intro"_s, u"Second"_s));
  EXPECT_TRUE(CopySong(u"01 - INTRO.mp3"_s, u"Intro"_s, u"Third"_s));
  EXPECT_TRUE(CopySong(u"02 - Other.mp3"_s, u"Other"_s, u"Second"_s));

  EXPECT_EQ(QStringList() << u"01 - INTRO_2.mp3"_s << u"01 - Intro.mp3"_s << u"01 - Intro_1.mp3"_s << u"02 - Other.mp3"_s, device_files.keys());

}

// The same song isn't added again with another filename.
TEST_F(MtpDeviceTest, SameSongKeepsItsFilename) {

  EXPECT_FALSE(CopySong(u"01 - Intro.mp3"_s, u"Intro"_s, u"First"_s));

  EXPECT_TRUE(CopySong(u"01 - Intro.mp3"_s, u"Intro"_s, u"Second"_s));
  EXPECT_FALSE(CopySong(u"01 - Intro.mp3"_s, u"Intro"_s, u"Second"_s));

  EXPECT_EQ(QStringList() << u"01 - Intro.mp3"_s << u"01 - Intro_1.mp3"_s, device_files.keys());

}

TEST_F(MtpDeviceTest, FilenameOfDeletedSongIsUsedAgain) {

  MusicStorage::DeleteJob job;
  job.metadata_.set_url(QUrl(u"mtp://usb-1-2/1"_s));
  device_->StartDelete();
  EXPECT_TRUE(device_->DeleteFromStorage(job));
  QString error_text;
  EXPECT_TRUE(device_->FinishDelete(true, error_text));

  EXPECT_TRUE(CopySong(u"01 - Intro.mp3"_s, u"Intro"_s, u"Second"_s));
  EXPECT_EQ(QStringList() << u"01 - Intro.mp3"_s, device_files.keys());

}

// Regression test: a phone which was locked was shown without songs and without an error, and its saved songs were removed.
TEST_F(MtpDeviceTest, LockedDeviceIsReportedAndKeepsSavedSongs) {

  ASSERT_EQ(1, SavedSongCount());

  device_locked = true;
  EXPECT_FALSE(Connect());
  EXPECT_EQ(1, errors_.count());
  EXPECT_EQ(1, SavedSongCount());

  // It can be opened when it was unlocked.
  device_locked = false;
  EXPECT_TRUE(Connect());
  EXPECT_TRUE(errors_.isEmpty());
  EXPECT_EQ(1, SavedSongCount());

}

TEST_F(MtpDeviceTest, EmptyDeviceIsNotAnError) {

  device_empty = true;
  EXPECT_TRUE(Connect());
  EXPECT_TRUE(errors_.isEmpty());
  EXPECT_EQ(0, SavedSongCount());

}

// Regression test: the free space wasn't updated on macOS, since the lister tried to open a second connection to read it.
TEST_F(MtpDeviceTest, FreeSpaceIsReadThroughOpenConnection) {

  EXPECT_TRUE(CopySong(u"01 - Intro.mp3"_s, u"Intro"_s, u"Second"_s));
  EXPECT_TRUE(CopySong(u"02 - Other.mp3"_s, u"Other"_s, u"Second"_s));
  EXPECT_EQ(QList<quint64>() << 996 << 992, lister_.free_spaces);

  MusicStorage::DeleteJob job;
  job.metadata_.set_url(QUrl(u"mtp://usb-1-2/1"_s));
  device_->StartDelete();
  EXPECT_TRUE(device_->DeleteFromStorage(job));
  device_free_space = 1500;
  QString error_text;
  EXPECT_TRUE(device_->FinishDelete(true, error_text));
  EXPECT_EQ(QList<quint64>() << 996 << 992 << 1500, lister_.free_spaces);

  EXPECT_EQ(0, lister_.updates);

}

TEST_F(MtpDeviceTest, UnknownFreeSpaceIsNotUsed) {

  device_free_space = std::numeric_limits<uint64_t>::max();
  EXPECT_TRUE(CopySong(u"02 - Other.mp3"_s, u"Other"_s, u"Second"_s));

  device_free_space = 1000;
  device_locked = true;
  errors_cleared = 0;
  EXPECT_TRUE(CopySong(u"03 - Third.mp3"_s, u"Third"_s, u"Second"_s));
  EXPECT_EQ(1, errors_cleared);

  EXPECT_TRUE(lister_.free_spaces.isEmpty());
  EXPECT_EQ(0, lister_.updates);

}

// There is no connection when the device could not be opened, then the lister can read it.
TEST_F(MtpDeviceTest, ListerReadsFreeSpaceWithoutConnection) {

  device_can_open = false;
  EXPECT_FALSE(Connect());

  QList<Song::FileType> supported_filetypes;
  EXPECT_FALSE(device_->StartCopy(supported_filetypes));
  QString error_text;
  EXPECT_FALSE(device_->FinishCopy(false, error_text));

  EXPECT_TRUE(lister_.free_spaces.isEmpty());
  EXPECT_EQ(1, lister_.updates);
  EXPECT_EQ(0, lister_.connections_when_updated);

}

}  // namespace
