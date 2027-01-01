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
#include <memory>

#include <glib.h>
#include <gpod/itdb.h>

#include <QtGlobal>
#include <QThread>
#include <QMutex>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QImage>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/standardpaths.h"
#include "core/temporaryfile.h"
#include "core/taskmanager.h"
#include "core/database.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmodel.h"
#include "covermanager/albumcoverloader.h"
#include "connecteddevice.h"
#include "gpoddevice.h"
#include "gpodloader.h"

class DeviceLister;
class DeviceManager;

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

GPodDevice::GPodDevice(const QUrl &url,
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
      db_(nullptr),
      closing_(false) {}

bool GPodDevice::Init() {

  InitBackendDirectory(url_.path(), first_time_);
  collection_model_->Init();

  // The loader doesn't hold the device, that made a reference cycle, which kept the device alive when it was never connected.
  loader_ = new GPodLoader(url_.path(), task_manager_, collection_backend_);
  // The loader is only moved to its thread when connecting, so a loader that was never started still lives in this thread, and can be deleted here.
  loader_thread_ = new QThread();

  QObject::connect(loader_, &GPodLoader::Error, this, &GPodDevice::LoaderError);
  QObject::connect(loader_, &GPodLoader::TaskStarted, this, &GPodDevice::TaskStarted);
  QObject::connect(loader_, &GPodLoader::LoadFinished, this, &GPodDevice::LoadFinished);
  QObject::connect(loader_thread_, &QThread::started, loader_, &GPodLoader::LoadDatabase);

  return true;

}

GPodDevice::~GPodDevice() {

  if (loader_) {
    // The loader can still be loading, abort it and wait for the thread to finish, deleting a running QThread crashes.
    loader_->Abort();
    loader_thread_->quit();
    loader_thread_->wait();
    // The loader is back in this thread, it was either never moved to the loader thread, or LoadDatabase() moved it back before the thread finished.
    // Deleting it also frees the database if LoadFinished() was not handled yet.
    delete loader_;
    loader_ = nullptr;
    delete loader_thread_;
    loader_thread_ = nullptr;
  }

  if (db_) {
    itdb_free(db_);
    db_ = nullptr;
  }

}

void GPodDevice::ConnectAsync() {

  // Already loading or loaded.
  if (!loader_ || !loader_thread_ || loader_thread_->isRunning()) return;

  loader_->moveToThread(loader_thread_);
  loader_thread_->start();

}

void GPodDevice::Close() {

  closing_ = true;

  if (IsLoading()) {
    loader_->Abort();
  }
  else {
    ConnectedDevice::Close();
  }

}

void GPodDevice::LoadFinished(const bool success) {

  QMutexLocker l(&db_mutex_);
  db_ = loader_->TakeDatabase();
  db_wait_cond_.wakeAll();

  if (loader_thread_) {
    // The loading is done, so the thread finishes right away, wait for it without a timeout, deleting a running QThread crashes.
    loader_thread_->quit();
    loader_thread_->wait();
    loader_thread_->deleteLater();
    loader_thread_ = nullptr;
  }

  loader_->deleteLater();
  loader_ = nullptr;

  if (closing_) {
    ConnectedDevice::Close();
  }
  else {
    Q_EMIT DeviceConnectFinished(unique_id_, success);
  }

}

void GPodDevice::LoaderError(const QString &message) {
  Q_EMIT Error(message);
}

// Called with db_mutex_ locked, which is released while waiting.
void GPodDevice::WaitForDatabase() {

  db_wait_cond_.wait(&db_mutex_);

}

bool GPodDevice::Start() {

  {
    // Wait for the database to be loaded, it stays null when loading it failed or was aborted, there is no loader anymore then.
    QMutexLocker l(&db_mutex_);
    while (!db_ && loader_) WaitForDatabase();
    if (!db_) return false;
  }

  // Ensure only one "organize files" can be active at any one time
  db_busy_.lock();

  return true;

}

bool GPodDevice::StartCopy(QList<Song::FileType> &supported_filetypes) {

  if (!Start()) return false;

  return GetSupportedFiletypes(supported_filetypes);

}

Itdb_Track *GPodDevice::AddTrackToITunesDb(const Song &metadata) {

  // Create the track
  Itdb_Track *track = itdb_track_new();
  metadata.ToItdb(track);

  // Add it to the DB and the master playlist
  // The DB takes ownership of the track
  itdb_track_add(db_, track, -1);
  Itdb_Playlist *mpl = itdb_playlist_mpl(db_);
  itdb_playlist_add_track(mpl, track, -1);

  return track;

}

void GPodDevice::AddTrackToModel(Itdb_Track *track, const QString &prefix) {

  // Add it to our CollectionModel
  Song metadata_on_device;
  metadata_on_device.InitFromItdb(track, prefix);
  metadata_on_device.set_directory_id(1);
  songs_to_add_ << metadata_on_device;

}

bool GPodDevice::CopyToStorage(const CopyJob &job, QString &error_text) {

  Q_ASSERT(db_);

  Itdb_Track *track = AddTrackToITunesDb(job.metadata_);

  if (job.albumcover_) {
    bool result = false;
    if (!job.cover_image_.isNull()) {
#ifdef Q_OS_LINUX
      QString temp_path = StandardPaths::WritableLocation(StandardPaths::StandardLocation::CacheLocation) + u"/organize"_s;
#else
      QString temp_path = StandardPaths::WritableLocation(StandardPaths::StandardLocation::TempLocation);
#endif
      if (!QDir(temp_path).exists()) QDir().mkpath(temp_path);
      SharedPtr<TemporaryFile> cover_file = make_shared<TemporaryFile>(temp_path + u"/track-albumcover-XXXXXX.jpg"_s);
      if (!cover_file->filename().isEmpty()) {
        const QImage &image = job.cover_image_;
        if (image.save(cover_file->filename(), "JPG")) {
          const QByteArray filename = QFile::encodeName(cover_file->filename());
          result = itdb_track_set_thumbnails(track, filename.constData());
          if (result) {
            cover_files_ << cover_file;
            track->has_artwork = 1;
          }
        }
        else {
          qLog(Error) << "Failed to save" << cover_file->filename();
        }
      }
      else {
        qLog(Error) << "Failed to obtain temporary file";
      }
    }
    else if (!job.cover_source_.isEmpty()) {
      const QByteArray filename = QFile::encodeName(job.cover_source_);
      result = itdb_track_set_thumbnails(track, filename.constData());
      if (result) track->has_artwork = 1;
    }
    else {
      result = true;
    }
    if (!result) {
      qLog(Error) << "Failed to set album cover image";
    }
  }

  // Copy the file
  GError *error = nullptr;
  itdb_cp_track_to_ipod(track, QDir::toNativeSeparators(job.source_).toLocal8Bit().constData(), &error);
  if (error) {
    error_text = tr("Could not copy %1 to %2: %3").arg(job.metadata_.url().toLocalFile(), url_.path(), QString::fromUtf8(error->message));
    g_error_free(error);
    qLog(Error) << error_text;
    Q_EMIT Error(error_text);

    // Need to remove the track from the db again, and from the master playlist it was added to.
    RemoveTrackFromITunesDb(track);
    return false;
  }

  // Put the track in the playlist, if one is specified
  if (!job.playlist_.isEmpty()) {
    // Does the playlist already exist?
    QByteArray playlist_name = job.playlist_.toUtf8();
    Itdb_Playlist *playlist = itdb_playlist_by_name(db_, playlist_name.data());
    if (!playlist) {
      // Create the playlist
      playlist = itdb_playlist_new(playlist_name.data(), false);
      itdb_playlist_add(db_, playlist, -1);
    }
    // Playlist should exist so add the track to the playlist
    itdb_playlist_add_track(playlist, track, -1);
  }

  AddTrackToModel(track, url_.path());

  // Remove the original if it was requested, but only when the database is written, otherwise the track is not on the device.
  if (job.remove_original_) {
    files_to_remove_.insert(job.original());
  }

  return true;

}

bool GPodDevice::WriteDatabase(QString &error_text) {

  // Write the itunes database
  GError *error = nullptr;
  const bool success = itdb_write(db_, &error);
  cover_files_.clear();
  if (!success) {
    if (error) {
      error_text = tr("Writing database failed: %1").arg(QString::fromUtf8(error->message));
      g_error_free(error);
    }
    else {
      error_text = tr("Writing database failed.");
    }
    Q_EMIT Error(error_text);
  }

  return success;

}

// The tracks copied are removed from the iPod again when the database couldn't be written, otherwise they would be added the next time it's written, without being in the collection.
void GPodDevice::RemoveCopiedTracks() {

  for (const Song &song : std::as_const(songs_to_add_)) {
    const QString filename = song.url().toLocalFile();
    Itdb_Track *track = FindTrackInITunesDb(filename, url_.path());
    if (track) RemoveTrackFromITunesDb(track);
    if (QFile::exists(filename) && !QFile::remove(filename)) {
      qLog(Error) << "Failed to remove" << filename;
    }
  }

}

// The songs deleted are kept when the database couldn't be written, since their files are already deleted, so they're removed the next time it's written.
void GPodDevice::Finish(const bool success) {

  // Update the collection model
  if (success) {
    if (!songs_to_add_.isEmpty()) collection_backend_->AddOrUpdateSongs(songs_to_add_);
    if (!songs_to_remove_.isEmpty()) collection_backend_->DeleteSongs(songs_to_remove_);
    songs_to_remove_.clear();
  }
  else {
    RemoveCopiedTracks();
  }

  // This is done in the organize thread so close the unique DB connection.
  collection_backend_->Close();

  songs_to_add_.clear();
  files_to_remove_.clear();
  cover_files_.clear();

  // It's only locked when the database was loaded, the finish functions are also called when starting failed.
  if (db_) db_busy_.unlock();

}

bool GPodDevice::FinishCopy(bool success, QString &error_text) {

  // Write the database when any track was copied, also when copying others failed, otherwise the copied tracks are on the device, but not in the database.
  // It's also written when deleted songs are left from when it couldn't be written.
  const bool database_written = (songs_to_add_.isEmpty() && songs_to_remove_.isEmpty()) || WriteDatabase(error_text);

  // Only remove the originals of moved files when the tracks are in the database.
  // A failed removal fails the move, since the file is left in both places.
  QStringList remove_errors;
  if (database_written) {
    for (const QString &filename : std::as_const(files_to_remove_)) {
      if (!QFile::remove(filename)) {
        const QString remove_error = tr("Could not remove original file %1").arg(filename);
        qLog(Error) << remove_error;
        remove_errors << remove_error;
      }
    }
  }
  if (!remove_errors.isEmpty()) {
    error_text = remove_errors.join(u'\n');
  }

  Finish(database_written);

  return ConnectedDevice::FinishCopy(success && database_written && remove_errors.isEmpty(), error_text);

}

void GPodDevice::StartDelete() { Start(); }

Itdb_Track *GPodDevice::FindTrackInITunesDb(const QString &path, const QString &relative_to) const {

  QString ipod_filename = path;
  if (!relative_to.isEmpty() && path.startsWith(relative_to)) {
    ipod_filename.remove(0, relative_to.length() + (relative_to.endsWith(u'/') ? -1 : 0));
  }

  ipod_filename.replace(u'/', u':');

  // Find the track in the itdb, identify it by its filename
  for (GList *tracks = db_->tracks; tracks != nullptr; tracks = tracks->next) {
    Itdb_Track *track = static_cast<Itdb_Track*>(tracks->data);
    if (QString::fromUtf8(track->ipod_path) == ipod_filename) {
      return track;
    }
  }

  return nullptr;

}

void GPodDevice::RemoveTrackFromITunesDb(Itdb_Track *track) {

  // Remove the track from all playlists first, since itdb_track_remove() only removes it from the track list, so the playlists would keep a pointer to the freed track.
  for (GList *playlists = db_->playlists; playlists != nullptr; playlists = playlists->next) {
    Itdb_Playlist *playlist = static_cast<Itdb_Playlist*>(playlists->data);

    // itdb_playlist_remove_track() only removes the first occurrence, and a playlist can contain the same track more than once.
    while (itdb_playlist_contains_track(playlist, track)) {
      itdb_playlist_remove_track(playlist, track);
    }
  }

  // Remove the track from the database, this frees the struct too
  itdb_track_remove(track);

}

bool GPodDevice::DeleteFromStorage(const DeleteJob &job) {

  // The database couldn't be loaded.
  if (!db_) return false;

  const QString filename = job.metadata_.url().toLocalFile();

  Itdb_Track *track = FindTrackInITunesDb(filename, url_.path());
  if (!track) {
    // It was already deleted, but the database couldn't be written, that is tried again when finishing.
    const QUrl url = job.metadata_.url();
    if (std::any_of(songs_to_remove_.cbegin(), songs_to_remove_.cend(), [&url](const Song &song) { return song.url() == url; })) return true;
    qLog(Warning) << "Couldn't find song" << filename << "in iTunesDB";
    return false;
  }

  // Remove the file before the track, so the track stays in the database when removing the file fails, since the database is written when other files were removed.
  // A file that is already missing is removed from the database too, otherwise the track can never be removed.
  if (QFile::exists(filename) && !QFile::remove(filename)) {
    qLog(Error) << "Failed to remove" << filename;
    return false;
  }

  RemoveTrackFromITunesDb(track);

  // Remove it from our collection model
  songs_to_remove_ << job.metadata_;

  return true;

}

bool GPodDevice::FinishDelete(bool success, QString &error_text) {

  // Write the database when any file was deleted, also when deleting others failed, otherwise the database still has the deleted files.
  const bool database_written = songs_to_remove_.isEmpty() || WriteDatabase(error_text);

  Finish(database_written);

  return ConnectedDevice::FinishDelete(success && database_written, error_text);

}

bool GPodDevice::GetSupportedFiletypes(QList<Song::FileType> &filetypes) {
  filetypes << Song::FileType::MP4;
  filetypes << Song::FileType::MPEG;
  filetypes << Song::FileType::ALAC;
  return true;
}
