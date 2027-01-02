/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2019-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <libmtp.h>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>

#include <QThread>
#include <QMutex>
#include <QFile>
#include <QFileInfo>
#include <QByteArray>
#include <QList>
#include <QString>
#include <QUrl>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/musicstorage.h"
#include "collection/collectionmodel.h"
#include "collection/collectionbackend.h"
#include "connecteddevice.h"
#include "devicelister.h"
#include "mtpdevice.h"
#include "mtploader.h"
#include "mtpconnection.h"

using namespace Qt::Literals::StringLiterals;

class TaskManager;
class Database;
class AlbumCoverLoader;
class DeviceManager;

bool MtpDevice::sInitializedLibMTP = false;

MtpDevice::MtpDevice(const QUrl &url,
                     DeviceLister *lister,
                     const QString &unique_id,
                     DeviceManager *device_manager,
                     const SharedPtr<TaskManager> task_manager,
                     const SharedPtr<Database> database,
                     const SharedPtr<TaggerClient> tagger_client,
                     const SharedPtr<AlbumCoverLoader> albumcover_loader,
                     const int database_id,
                     const bool first_time,
                     QObject *parent)
    : ConnectedDevice(url, lister, unique_id, device_manager, task_manager, database, tagger_client, albumcover_loader, database_id, first_time, parent),
      task_manager_(task_manager),
      loader_(nullptr),
      loader_thread_(nullptr),
      closing_(false),
      db_busy_locked_(false) {

  if (!sInitializedLibMTP) {
    LIBMTP_Init();
    sInitializedLibMTP = true;
  }

}

MtpDevice::~MtpDevice() {

  if (loader_) {
    loader_thread_->exit();
    loader_thread_->wait();
    loader_->deleteLater();
    loader_ = nullptr;
    if (db_busy_locked_) {
      db_busy_.unlock();
      db_busy_locked_ = false;
    }
    loader_thread_->deleteLater();
  }

}

bool MtpDevice::Init() {

  InitBackendDirectory(u"/"_s, first_time_, false);
  collection_model_->Init();

  loader_ = new MtpLoader(url_, task_manager_, collection_backend_);
  loader_thread_ = new QThread();
  loader_->moveToThread(loader_thread_);

  QObject::connect(loader_, &MtpLoader::Error, this, &MtpDevice::LoaderError);
  QObject::connect(loader_, &MtpLoader::TaskStarted, this, &MtpDevice::TaskStarted);
  QObject::connect(loader_, &MtpLoader::LoadFinished, this, &MtpDevice::LoadFinished);
  QObject::connect(loader_thread_, &QThread::started, loader_, &MtpLoader::LoadDatabase);

  return true;

}

void MtpDevice::ConnectAsync() {

  db_busy_.lock();
  db_busy_locked_ = true;
  loader_thread_->start();

}

void MtpDevice::Close() {

  closing_ = true;

  if (IsLoading()) {
    loader_->Abort();
  }
  else {
    ConnectedDevice::Close();
  }

}

void MtpDevice::LoadFinished(const bool success, MtpConnection *connection) {

  connection_.reset(connection);
  songs_by_filename_ = loader_->songs_by_filename();

  loader_thread_->exit();
  loader_thread_->wait();
  loader_thread_->deleteLater();
  loader_thread_ = nullptr;
  loader_->deleteLater();
  loader_ = nullptr;
  db_busy_.unlock();
  db_busy_locked_ = false;
  if (closing_) {
    ConnectedDevice::Close();
  }
  else {
    Q_EMIT DeviceConnectFinished(unique_id_, success);
  }

}

void MtpDevice::LoaderError(const QString &message) {
  Q_EMIT Error(message);
}

bool MtpDevice::Start() {

  // Ensure only one "organize files" can be active at any one time
  db_busy_.lock();

  // The caller always calls FinishCopy() or FinishDelete(), also when this fails, which unlocks db_busy_, so don't call it here.
  return connection_ && connection_->is_valid();

}

bool MtpDevice::StartCopy(QList<Song::FileType> &supported_filetypes) {

  if (!Start()) return false;

  return GetSupportedFiletypes(supported_filetypes, connection_->device());

}

// All songs are sent to the same folder on the device, and Android refuses a file when there is already one with the same name, so a number is added for another song.
// The same song keeps its filename, so it's up to the device if it can be copied again, otherwise each copy would be added with a new number.
QString MtpDevice::UniqueFilename(const Song &song) const {

  const QFileInfo fileinfo(song.basefilename());
  const QString suffix = fileinfo.suffix().isEmpty() ? QString() : QString(u'.' + fileinfo.suffix());

  QString filename = song.basefilename();
  for (int number = 1;; ++number) {
    const SongList existing_songs = songs_by_filename_.values(MtpLoader::FilenameKey(filename));
    if (existing_songs.isEmpty()) return filename;
    for (const Song &existing_song : existing_songs) {
      // The album artist is sent as the artist, but the device can also read the artist from the file.
      const bool same_artist = existing_song.artist() == song.effective_albumartist() || existing_song.artist() == song.artist();
      if (same_artist && existing_song.title() == song.title() && existing_song.album() == song.album()) return filename;
    }
    filename = fileinfo.completeBaseName() + u'_' + QString::number(number) + suffix;
  }

}

static int ProgressCallback(uint64_t const sent, uint64_t const total, void const *const data) {

  const MusicStorage::CopyJob *job = reinterpret_cast<const MusicStorage::CopyJob*>(data);
  job->progress_(total > 0 ? static_cast<float>(sent) / static_cast<float>(total) : 0.0F);

  return 0;

}

bool MtpDevice::CopyToStorage(const CopyJob &job, QString &error_text) {

  if (!connection_ || !connection_->is_valid()) return false;

  // Convert metadata
  // Allocated by libmtp, which initializes the fields not set by ToMTP(), and frees the strings set by it.
  ScopedPtr<LIBMTP_track_t, decltype(&LIBMTP_destroy_track_t)> track(LIBMTP_new_track_t(), &LIBMTP_destroy_track_t);
  if (!track) {
    error_text = tr("Could not allocate the MTP track");
    qLog(Error) << error_text;
    return false;
  }
  Song song(job.metadata_);
  song.set_basefilename(UniqueFilename(song));
  song.ToMTP(&*track);
  // libmtp only sends this many bytes, and the file can have changed since its size was read, then the track would be cut off.
  track->filesize = static_cast<uint64_t>(QFileInfo(job.source_).size());

  // Send the file
  int ret = LIBMTP_Send_Track_From_File(connection_->device(), job.source_.toUtf8().constData(), &*track, ProgressCallback, &job);
  if (ret != 0) {
    LIBMTP_error_struct *error = LIBMTP_Get_Errorstack(connection_->device());
    if (error) {
      error_text = QString::fromUtf8(error->error_text);
      qLog(Error) << error_text;
      LIBMTP_Clear_Errorstack(connection_->device());
    }
    return false;
  }

  // Add it to our CollectionModel
  Song metadata_on_device(Song::Source::Device);
  metadata_on_device.InitFromMTP(&*track, url_.host());
  metadata_on_device.set_directory_id(1);
  metadata_on_device.set_artist(metadata_on_device.effective_albumartist());
  metadata_on_device.set_albumartist(""_L1);
  songs_to_add_ << metadata_on_device;
  songs_by_filename_.insert(MtpLoader::FilenameKey(song.basefilename()), metadata_on_device);

  // Remove the original if requested.
  // The track is on the device now, so it's added to the collection even when this fails, but the move failed.
  if (job.remove_original_ && !QFile::remove(job.original())) {
    error_text = tr("Could not remove original file %1").arg(job.original());
    qLog(Error) << error_text;
    return false;
  }

  return true;

}

bool MtpDevice::FinishCopy(const bool success, QString &error_text) {

  // Update the collection with the tracks which were sent or deleted, also when others failed, since they are on the device or removed from it.
  if (!songs_to_add_.isEmpty()) collection_backend_->AddOrUpdateSongs(songs_to_add_);
  if (!songs_to_remove_.isEmpty()) collection_backend_->DeleteSongs(songs_to_remove_);

  songs_to_add_.clear();
  songs_to_remove_.clear();

  // This is done in the organize thread so close the unique DB connection.
  collection_backend_->Close();

  const bool connected = connection_ && connection_->is_valid();
  const std::optional<quint64> free_space = connected ? ReadFreeSpace() : std::nullopt;

  db_busy_.unlock();

  if (!connected) {
    return ConnectedDevice::FinishCopy(success, error_text);
  }

  if (free_space) {
    lister_->SetDeviceFreeSpace(unique_id_, *free_space);
  }

  return success;

}

// Uses the connection the device already holds, since the lister can't open another one at the same time.
// Returns nothing when the free space could not be read, or the device doesn't report it.
std::optional<quint64> MtpDevice::ReadFreeSpace() {

  LIBMTP_mtpdevice_t *device = connection_->device();

  if (LIBMTP_Get_Storage(device, LIBMTP_STORAGE_SORTBY_NOTSORTED) == -1) {
    qLog(Warning) << "Could not read the free space of the MTP device";
    // The errors are removed, otherwise they would be shown as the reason when a song can't be copied later.
    LIBMTP_Clear_Errorstack(device);
    return std::nullopt;
  }

  quint64 free_space = 0;
  for (const LIBMTP_devicestorage_t *storage = device->storage; storage; storage = storage->next) {
    if (storage->FreeSpaceInBytes == std::numeric_limits<uint64_t>::max()) return std::nullopt;
    free_space += storage->FreeSpaceInBytes;
  }

  return free_space;

}

void MtpDevice::StartDelete() { Start(); }

bool MtpDevice::DeleteFromStorage(const DeleteJob &job) {

  if (!connection_ || !connection_->is_valid()) return false;

  // Extract the ID from the song's URL
  QString filename = job.metadata_.url().path();
  filename.remove(u'/');

  bool ok = false;
  uint32_t id = filename.toUInt(&ok);
  if (!ok) return false;

  // Remove the file
  int ret = LIBMTP_Delete_Object(connection_->device(), id);
  if (ret != 0) return false;

  // Remove it from our collection model
  songs_to_remove_ << job.metadata_;
  const QUrl url = job.metadata_.url();
  songs_by_filename_.removeIf([&url](const QMultiHash<QString, Song>::iterator it) { return it.value().url() == url; });

  return true;

}

bool MtpDevice::FinishDelete(const bool success, QString &error_text) { return FinishCopy(success, error_text); }

bool MtpDevice::GetSupportedFiletypes(QList<Song::FileType> &filetypes) {

  QMutexLocker l(&db_busy_);

  // Use the connection the device already holds, many MTP devices only allow one connection at a time.
  if (connection_ && connection_->is_valid()) {
    return GetSupportedFiletypes(filetypes, connection_->device());
  }

  // There's no connection, for example when loading the device failed, so open one only for this.
  MtpConnection connection(url_);

  if (!connection.is_valid()) {
    qLog(Warning) << "Error connecting to MTP device, couldn't get list of supported filetypes";
    return false;
  }

  return GetSupportedFiletypes(filetypes, connection.device());

}

bool MtpDevice::GetSupportedFiletypes(QList<Song::FileType> &filetypes, LIBMTP_mtpdevice_t *device) {

  uint16_t *list = nullptr;
  uint16_t length = 0;

  if (LIBMTP_Get_Supported_Filetypes(device, &list, &length) != 0 || !list || !length) {
    return false;
  }

  for (int i = 0; i < length; ++i) {
    switch (static_cast<LIBMTP_filetype_t>(list[i])) {
      case LIBMTP_FILETYPE_WAV: filetypes << Song::FileType::WAV; break;
      case LIBMTP_FILETYPE_MP2:
      case LIBMTP_FILETYPE_MP3: filetypes << Song::FileType::MPEG; break;
      case LIBMTP_FILETYPE_WMA: filetypes << Song::FileType::ASF; break;
      case LIBMTP_FILETYPE_MP4:
      case LIBMTP_FILETYPE_M4A:
      case LIBMTP_FILETYPE_AAC: filetypes << Song::FileType::MP4; break;
      case LIBMTP_FILETYPE_FLAC:
        filetypes << Song::FileType::FLAC;
        filetypes << Song::FileType::OggFlac;
        break;
      case LIBMTP_FILETYPE_OGG:
        filetypes << Song::FileType::OggVorbis;
        filetypes << Song::FileType::OggSpeex;
        filetypes << Song::FileType::OggFlac;
        break;
      default:
        qLog(Error) << "Unknown MTP file format" << LIBMTP_Get_Filetype_Description(static_cast<LIBMTP_filetype_t>(list[i]));
        break;
    }
  }

  free(list);
  return true;

}
