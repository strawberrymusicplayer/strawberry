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

#include <memory>
#include <utility>

#include <QtGlobal>
#include <QObject>
#include <QThread>
#include <QMutexLocker>
#include <QList>
#include <QUrl>
#include <QSettings>
#include <QtConcurrentRun>
#include <QFuture>
#include <QFutureWatcher>

#include "core/taskmanager.h"
#include "core/database.h"
#include "core/thread.h"
#include "core/song.h"
#include "core/logging.h"
#include "core/settings.h"
#include "tagger/taggerclient.h"
#include "utilities/threadutils.h"
#include "collectionmanager.h"
#include "collectionwatcher.h"
#include "collectionbackend.h"
#include "collectionmodel.h"
#include "constants/collectionsettings.h"

using std::make_shared;

const char *CollectionManager::kSongsTable = "songs";
const char *CollectionManager::kDirsTable = "directories";
const char *CollectionManager::kSubdirsTable = "subdirectories";

CollectionManager::CollectionManager(const SharedPtr<Database> database,
                                     const SharedPtr<TaskManager> task_manager,
                                     const SharedPtr<TaggerClient> tagger_client,
                                     const SharedPtr<AlbumCoverLoader> albumcover_loader,
                                     QObject *parent)
    : QObject(parent),
      task_manager_(task_manager),
      tagger_client_(tagger_client),
      backend_(nullptr),
      model_(nullptr),
      watcher_(nullptr),
      watcher_thread_(nullptr),
      original_thread_(thread()),
      save_playcounts_to_files_(false),
      save_ratings_to_files_(false),
      save_lyrics_to_files_(false),
      abort_sync_playcount_and_rating_(false),
      sync_playcount_and_rating_pending_(false),
      lyrics_saves_running_(0),
      exiting_(false),
      exit_backend_after_lyrics_saves_(false),
      backend_exiting_(false) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));

  backend_ = make_shared<CollectionBackend>();
  backend()->moveToThread(database->thread());
  qLog(Debug) << &*backend_ << "moved to thread" << database->thread();

  backend_->Init(database, task_manager, Song::Source::Collection, QLatin1String(kSongsTable), QLatin1String(kDirsTable), QLatin1String(kSubdirsTable));

  model_ = new CollectionModel(backend_, albumcover_loader, this);

  full_rescan_revisions_[21] = tr("Support for sort tags artist, album, album artist, title, composer and performer");
  full_rescan_revisions_[26] = tr("Support for synchronized lyrics");
  full_rescan_revisions_[27] = tr("Support for synchronized lyrics from LRC files");
  full_rescan_revisions_[34] = tr("Support for songs marked as explicit");

  ReloadSettings();

}

CollectionManager::~CollectionManager() {

  // Normally already done by Exit(), the sync must not outlive this object.
  abort_sync_playcount_and_rating_ = true;
  sync_playcount_and_rating_future_.waitForFinished();

  if (watcher_) {
    watcher_->Abort();
    watcher_->deleteLater();
  }
  if (watcher_thread_) {
    watcher_thread_->exit();
    watcher_thread_->wait(5000);
  }

}

void CollectionManager::Init() {

  watcher_ = new CollectionWatcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher_thread_ = new Thread(this);
  watcher_thread_->setObjectName(watcher_->objectName());

  watcher_thread_->SetIoPriority(Utilities::IoPriority::IOPRIO_CLASS_IDLE);

  watcher_->moveToThread(watcher_thread_);

  qLog(Debug) << watcher_ << "moved to thread" << watcher_thread_;

  watcher_thread_->start(QThread::IdlePriority);

  QObject::connect(&*task_manager_, &TaskManager::PauseCollectionWatchers, this, &CollectionManager::UpdateWatcherPaused);
  QObject::connect(&*task_manager_, &TaskManager::ResumeCollectionWatchers, this, &CollectionManager::UpdateWatcherPaused);

  QObject::connect(&*backend_, &CollectionBackend::Error, this, &CollectionManager::Error);
  QObject::connect(&*backend_, &CollectionBackend::DirectoryAdded, watcher_, &CollectionWatcher::AddDirectory);
  QObject::connect(&*backend_, &CollectionBackend::DirectoryDeleted, watcher_, &CollectionWatcher::RemoveDirectory);
  QObject::connect(&*backend_, &CollectionBackend::SongsRatingChanged, this, &CollectionManager::SongsRatingChanged);
  QObject::connect(&*backend_, &CollectionBackend::SongsStatisticsChanged, this, &CollectionManager::SongsPlaycountChanged);
  QObject::connect(&*backend_, &CollectionBackend::SongsLyricsChanged, this, &CollectionManager::SongsLyricsChanged);
  QObject::connect(&*backend_, &CollectionBackend::SongsMoved, this, &CollectionManager::SongsMoved);

  QObject::connect(watcher_, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(watcher_, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
  QObject::connect(watcher_, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
  QObject::connect(watcher_, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(watcher_, &CollectionWatcher::SongsReadded, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(watcher_, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(watcher_, &CollectionWatcher::SubdirsMTimeUpdated, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(watcher_, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  QObject::connect(watcher_, &CollectionWatcher::CompilationsNeedUpdating, &*backend_, &CollectionBackend::CompilationsNeedUpdating);
  QObject::connect(watcher_, &CollectionWatcher::UpdateLastSeen, &*backend_, &CollectionBackend::UpdateLastSeen);

  // This will start the watcher checking for updates
  backend_->LoadDirectoriesAsync();

}

void CollectionManager::Exit() {

  exiting_ = true;

  // Abort syncing playcounts and ratings to the files, and wait for it before saving the deferred playcounts and ratings.
  // The sync writes the songs read when it started, which could overwrite them with older values.
  sync_playcount_and_rating_pending_ = false;
  if (sync_playcount_and_rating_future_.isRunning()) {
    abort_sync_playcount_and_rating_ = true;
    QFutureWatcher<void> *sync_watcher = new QFutureWatcher<void>(this);
    QObject::connect(sync_watcher, &QFutureWatcher<void>::finished, this, [this, sync_watcher]() {
      sync_watcher->deleteLater();
      SavePendingSongSavesAndExit();
    });
    sync_watcher->setFuture(sync_playcount_and_rating_future_);
    return;
  }

  SavePendingSongSavesAndExit();

}

void CollectionManager::SavePendingSongSavesAndExit() {

  // Save the playcounts, ratings and lyrics deferred for the playing song, playback is not stopped when exiting without fadeout.
  // The tagger exits after the collection, so these are saved.
  SetCurrentSongUrl(QUrl());
  if (!pending_song_saves_.isEmpty()) {
    SavePendingSongSaves();
  }

  // The lyrics changed in the backend just before exiting are saved too, the backend's signal for them is received before the reply of this call, which is queued after them.
  QMetaObject::invokeMethod(&*backend_, [this]() { QMetaObject::invokeMethod(this, &CollectionManager::BackendChangesReceived, Qt::QueuedConnection); }, Qt::QueuedConnection);

}

void CollectionManager::BackendChangesReceived() {

  // The backend exits when the lyrics are saved, since their storage type is updated in the backend.
  exit_backend_after_lyrics_saves_ = true;
  if (lyrics_saves_running_ == 0) {
    ExitBackendAndWatcher();
  }

}

void CollectionManager::ExitBackendAndWatcher() {

  if (backend_exiting_) return;

  backend_exiting_ = true;

  wait_for_exit_ << &*backend_ << watcher_;

  QObject::disconnect(&*backend_, nullptr, watcher_, nullptr);
  QObject::disconnect(watcher_, nullptr, &*backend_, nullptr);

  QObject::connect(&*backend_, &CollectionBackend::ExitFinished, this, &CollectionManager::ExitReceived);
  QObject::connect(watcher_, &CollectionWatcher::ExitFinished, this, &CollectionManager::ExitReceived);
  backend_->ExitAsync();
  watcher_->Abort();
  watcher_->ExitAsync();

}

void CollectionManager::ExitReceived() {

  QObject *obj = sender();
  QObject::disconnect(obj, nullptr, this, nullptr);
  qLog(Debug) << obj << "successfully exited.";
  wait_for_exit_.removeAll(obj);
  CheckExitFinished();

}

void CollectionManager::CheckExitFinished() {

  // No lyrics are saved after the backend started exiting.
  if (backend_exiting_ && wait_for_exit_.isEmpty()) {
    Q_EMIT ExitFinished();
  }

}

void CollectionManager::LyricsSaveFinished() {

  --lyrics_saves_running_;

  // The backend exits when the deferred saves are started, the changes of the backend before exiting are received, and the lyrics are saved.
  if (exit_backend_after_lyrics_saves_ && lyrics_saves_running_ == 0) {
    ExitBackendAndWatcher();
  }

}

void CollectionManager::IncrementalScan() { watcher_->IncrementalScanAsync(); }

void CollectionManager::FullScan() { watcher_->FullScanAsync(); }

void CollectionManager::StopScan() { watcher_->Stop(); }

void CollectionManager::Rescan(const SongList &songs) {

  qLog(Debug) << "Rescan" << songs.size() << "songs";
  if (!songs.isEmpty()) {
    watcher_->RescanSongsAsync(songs);
  }

}

void CollectionManager::UpdateWatcherPaused() {

  // The pause and resume signals from the task manager can be received in another order than they were emitted from different threads, so the current state is used, not the signal, otherwise the collection watcher could be resumed while another delete or organize is still running.
  watcher_->SetRescanPausedAsync(task_manager_->BlocksCollectionScans());

}

void CollectionManager::ReloadSettings() {

  if (watcher_) {
    watcher_->ReloadSettingsAsync();
  }

  model_->ReloadSettings();

  Settings s;
  s.beginGroup(CollectionSettings::kSettingsGroup);
  save_playcounts_to_files_ = s.value(CollectionSettings::kSavePlayCounts, CollectionSettings::kDefaultSavePlayCounts).toBool();
  save_ratings_to_files_ = s.value(CollectionSettings::kSaveRatings, CollectionSettings::kDefaultSaveRatings).toBool();
  save_lyrics_to_files_ = s.value(CollectionSettings::kSaveLyrics, CollectionSettings::kDefaultSaveLyrics).toBool();
  s.endGroup();

}

void CollectionManager::CurrentSongChanged(const Song &song) {

  if (exiting_) return;

  SetCurrentSongUrl(song.url());

  if (!pending_song_saves_.isEmpty()) {
    SavePendingSongSaves();
  }

}

void CollectionManager::Stopped() {

  if (exiting_) return;

  SetCurrentSongUrl(QUrl());

  if (!pending_song_saves_.isEmpty()) {
    SavePendingSongSaves();
  }

}

void CollectionManager::SyncPlaycountAndRatingToFilesAsync() {

  // Exit() waited for the sync, it must not be started again, it uses this object and the backend.
  if (exiting_) return;

  if (sync_playcount_and_rating_future_.isRunning()) {
    // The running sync might have read the songs before they changed, so sync again when it finishes.
    qLog(Debug) << "Already saving playcounts and ratings to the files, saving again when finished";
    sync_playcount_and_rating_pending_ = true;
    return;
  }

  abort_sync_playcount_and_rating_ = false;
  sync_playcount_and_rating_pending_ = false;
  sync_playcount_and_rating_future_ = QtConcurrent::run(&CollectionManager::SyncPlaycountAndRatingToFiles, this);

  QFutureWatcher<void> *watcher = new QFutureWatcher<void>(this);
  QObject::connect(watcher, &QFutureWatcher<void>::finished, this, [this, watcher]() {
    watcher->deleteLater();
    if (sync_playcount_and_rating_pending_ && !abort_sync_playcount_and_rating_) {
      SyncPlaycountAndRatingToFilesAsync();
    }
  });
  watcher->setFuture(sync_playcount_and_rating_future_);

}

void CollectionManager::SyncPlaycountAndRatingToFiles() {

  const int task_id = task_manager_->StartTask(tr("Saving playcounts and ratings"));
  task_manager_->SetTaskBlocksCollectionScans(task_id);

  const SongList songs = backend_->GetAllSongs();
  const quint64 nb_songs = static_cast<quint64>(songs.size());
  SaveTagsOptions save_tags_options;
  save_tags_options.setFlag(SaveTagsOption::Playcount);
  save_tags_options.setFlag(SaveTagsOption::Rating);
  quint64 i = 0;
  for (const Song &song : songs) {
    if (abort_sync_playcount_and_rating_) break;
    if (!CanSaveToFile(song)) {
      task_manager_->SetTaskProgress(task_id, ++i, nb_songs);
      continue;
    }
    // The song is read from the database again while the file is locked, the songs were read before, so a play count or rating changed since then, which is saved to the file at the same time, is not overwritten with the one read before.
    const int song_id = song.id();
    const QUrl url = song.url();
    (void)tagger_client_->WriteFileBlocking(url.toLocalFile(), [this, song_id, &url](Song &current_song) {
      current_song = backend_->GetSongById(song_id);
      if (!current_song.is_valid() || current_song.url() != url || !CanSaveToFile(current_song)) return false;
      // Checked just before the file is written, the playing song can change while the songs are saved.
      if (IsCurrentSongSaveDeferred(current_song, CurrentSongUrl())) {
        QMetaObject::invokeMethod(this, [this, current_song]() {
          DeferPlaycountAndRatingSave(current_song, true, true);
          // It can have stopped playing since it was checked.
          SavePendingSongSaves();
        }, Qt::QueuedConnection);
        return false;
      }
      return true;
    }, save_tags_options);
    task_manager_->SetTaskProgress(task_id, ++i, nb_songs);
  }

  // This is done in a concurrent thread so close the unique DB connection.
  backend_->Close();

  task_manager_->SetTaskFinished(task_id);

}

void CollectionManager::SongsPlaycountChanged(const SongList &songs, const bool save_tags) {

  if (save_tags || save_playcounts_to_files_) {
    SongList songs_to_save_now;
    for (const Song &song : songs) {
      if (!CanSaveToFile(song)) continue;
      if (IsCurrentSongSaveDeferred(song, current_song_url_)) {
        DeferPlaycountAndRatingSave(song, true, false);
      }
      else {
        songs_to_save_now << song;
      }
    }
    if (!songs_to_save_now.isEmpty()) {
      tagger_client_->SaveSongsPlaycountAsync(songs_to_save_now);
    }
  }

}

void CollectionManager::SongsRatingChanged(const SongList &songs, const bool save_tags) {

  if (save_tags || save_ratings_to_files_) {
    SongList songs_to_save_now;
    for (const Song &song : songs) {
      if (!CanSaveToFile(song)) continue;
      if (IsCurrentSongSaveDeferred(song, current_song_url_)) {
        DeferPlaycountAndRatingSave(song, false, true);
      }
      else {
        songs_to_save_now << song;
      }
    }
    if (!songs_to_save_now.isEmpty()) {
      tagger_client_->SaveSongsRatingAsync(songs_to_save_now);
    }
  }

}

// Saves lyrics found automatically for a collection song, to the tags if enabled in the settings, otherwise to the database only.
void CollectionManager::SaveLyrics(const Song &song, const QString &lyrics, const QString &synced_lyrics) {

  if (!song.is_local_collection_song() || song.id() == -1 || (lyrics.isEmpty() && synced_lyrics.isEmpty())) return;

  // Always save to the database first, the storage type is changed to the tags once they have been written successfully.
  // Only if the song still has no lyrics, they could have been added while searching.
  if (!lyrics.isEmpty()) {
    backend_->UpdateSongLyricsAsync(song.id(), false, lyrics, Song::StorageType::Database, true, save_lyrics_to_files_);
  }
  if (!synced_lyrics.isEmpty()) {
    backend_->UpdateSongLyricsAsync(song.id(), true, synced_lyrics, Song::StorageType::Database, true, save_lyrics_to_files_);
  }

}

void CollectionManager::SongsLyricsChanged(const SongList &songs, const bool save_lyrics_tags, const bool save_synced_lyrics_tags) {

  if (!save_lyrics_tags && !save_synced_lyrics_tags) return;

  // Lyrics changed after the backend started exiting are kept in the database, the storage type can't be updated when they're saved to the tags.
  if (backend_exiting_) {
    qLog(Debug) << "Not saving lyrics to the tags while exiting, they're kept in the collection";
    return;
  }

  for (const Song &song : songs) {

    // CUE tracks share one media file, so their lyrics are kept in the database, the tags would be for all tracks.
    if (!CanSaveToFile(song)) continue;

    // Only lyrics just saved to the database are written, and only when the file type can store them in the tags.
    // SaveLyricsToFile() saves all lyrics with the storage type set to the tags, so only the lyrics to save have it, the other lyrics in the song could already be stored in the tags.
    Song song_to_save(song);
    const bool save_lyrics = save_lyrics_tags && song.lyrics_storage_type() == Song::StorageType::Database && !song.lyrics().isEmpty() && song.lyrics_supported();
    const bool save_synced_lyrics = save_synced_lyrics_tags && song.synced_lyrics_storage_type() == Song::StorageType::Database && !song.synced_lyrics().isEmpty() && song.synced_lyrics_supported();
    song_to_save.set_lyrics_storage_type(save_lyrics ? Song::StorageType::Tag : Song::StorageType::None);
    song_to_save.set_synced_lyrics_storage_type(save_synced_lyrics ? Song::StorageType::Tag : Song::StorageType::None);
    if (!save_lyrics && !save_synced_lyrics) continue;

    if (IsCurrentSongSaveDeferred(song, current_song_url_)) {
      qLog(Debug) << "Deferring lyrics save for currently playing file" << song.url().toLocalFile();
      if (pending_song_saves_.contains(song.url())) {
        // Only take the lyrics saved now, so lyrics already waiting to be saved are kept.
        // If no lyrics were waiting to be saved, the song is from a playcount or rating save, where lyrics could already be stored in the tags, so none of them are to be saved yet.
        SharedPtr<PendingSongSave> pending_song_save = pending_song_saves_.value(song.url());
        if (!pending_song_save->save_lyrics) {
          pending_song_save->song.set_lyrics_storage_type(Song::StorageType::None);
          pending_song_save->song.set_synced_lyrics_storage_type(Song::StorageType::None);
        }
        pending_song_save->save_lyrics = true;
        if (save_lyrics) {
          pending_song_save->song.set_lyrics(song_to_save.lyrics());
          pending_song_save->song.set_lyrics_storage_type(song_to_save.lyrics_storage_type());
        }
        if (save_synced_lyrics) {
          pending_song_save->song.set_synced_lyrics(song_to_save.synced_lyrics());
          pending_song_save->song.set_synced_lyrics_storage_type(song_to_save.synced_lyrics_storage_type());
        }
      }
      else {
        SharedPtr<PendingSongSave> pending_song_save = make_shared<PendingSongSave>();
        pending_song_save->save_lyrics = true;
        pending_song_save->song = song_to_save;
        pending_song_saves_.insert(song.url(), pending_song_save);
      }
    }
    else {
      SaveLyricsToFile(song_to_save);
    }

  }

}

// The playing song keeps playing when its file is moved, so the deferred saves are for the file at the new path, and new saves for it must still be deferred.
void CollectionManager::SongsMoved(const QMap<QUrl, QUrl> &new_urls) {

  const QUrl current_song_url = CurrentSongUrl();
  if (new_urls.contains(current_song_url)) {
    SetCurrentSongUrl(new_urls.value(current_song_url));
  }

  const QMap<QUrl, SharedPtr<PendingSongSave>> pending_song_saves = std::exchange(pending_song_saves_, QMap<QUrl, SharedPtr<PendingSongSave>>());
  for (QMap<QUrl, SharedPtr<PendingSongSave>>::const_iterator it = pending_song_saves.constBegin(); it != pending_song_saves.constEnd(); ++it) {
    const QUrl url = new_urls.value(it.key(), it.key());
    it.value()->song.set_url(url);
    pending_song_saves_.insert(url, it.value());
  }

}

Song CollectionManager::CurrentLyricsToSave(const SharedPtr<CollectionBackend> &backend, const Song &song) {

  // Called by QtConcurrentRun, so the collection is not queried in the GUI thread.
  // Static and given the backend, so it does not depend on CollectionManager still existing, playback is often stopped when exiting.
  // The lyrics could have been changed while the save was deferred, for example in the tag editor, so only save lyrics which are still the same in the collection and still only stored in the database.
  // Otherwise the tags would be overwritten with older lyrics.
  const Song collection_song = backend->GetSongById(song.id());
  // This is done in a concurrent thread so close the unique DB connection.
  backend->Close();
  Song song_to_save(song);
  if (song.lyrics_storage_type() == Song::StorageType::Tag && (!collection_song.is_valid() || collection_song.lyrics() != song.lyrics() || collection_song.lyrics_storage_type() != Song::StorageType::Database)) {
    qLog(Debug) << "Lyrics for" << song.url().toLocalFile() << "changed while the save was deferred, not saving them";
    // Anything but the tags, SaveLyricsToFile() only saves lyrics with the storage type set to the tags.
    song_to_save.set_lyrics_storage_type(Song::StorageType::Database);
  }
  if (song.synced_lyrics_storage_type() == Song::StorageType::Tag && (!collection_song.is_valid() || collection_song.synced_lyrics() != song.synced_lyrics() || collection_song.synced_lyrics_storage_type() != Song::StorageType::Database)) {
    qLog(Debug) << "Synchronized lyrics for" << song.url().toLocalFile() << "changed while the save was deferred, not saving them";
    song_to_save.set_synced_lyrics_storage_type(Song::StorageType::Database);
  }

  return song_to_save;

}

void CollectionManager::SaveLyricsToFile(const Song &song) {

  // Only the lyrics with the storage type set to the tags are saved, without writing the other tags.
  const QString filename = song.url().toLocalFile();
  const int song_id = song.id();

  if (song.lyrics_storage_type() == Song::StorageType::Tag) {
    const QString lyrics = song.lyrics();
    ++lyrics_saves_running_;
    TaggerReplyPtr reply = tagger_client_->SaveSongLyricsAsync(filename, lyrics);
    SharedPtr<QMetaObject::Connection> connection = make_shared<QMetaObject::Connection>();
    *connection = QObject::connect(&*reply, &TaggerReply::Finished, this, [this, reply, filename, song_id, lyrics, connection]() {
      QObject::disconnect(*connection);
      if (reply->success()) {
        // The lyrics are in the tags now, update where they are stored, unless they were changed in the meantime.
        backend_->UpdateSongLyricsStorageTypeAsync(song_id, false, lyrics, Song::StorageType::Database, Song::StorageType::Tag);
      }
      else {
        qLog(Error) << "Could not save lyrics to" << filename << reply->error();
      }
      LyricsSaveFinished();
    }, Qt::QueuedConnection);
  }

  if (song.synced_lyrics_storage_type() == Song::StorageType::Tag) {
    const QString synced_lyrics = song.synced_lyrics();
    ++lyrics_saves_running_;
    TaggerReplyPtr reply = tagger_client_->SaveSongSyncedLyricsAsync(filename, synced_lyrics);
    SharedPtr<QMetaObject::Connection> connection = make_shared<QMetaObject::Connection>();
    *connection = QObject::connect(&*reply, &TaggerReply::Finished, this, [this, reply, filename, song_id, synced_lyrics, connection]() {
      QObject::disconnect(*connection);
      if (reply->success()) {
        // The synchronized lyrics are in the tags now, update where they are stored, unless they were changed in the meantime.
        backend_->UpdateSongLyricsStorageTypeAsync(song_id, true, synced_lyrics, Song::StorageType::Database, Song::StorageType::Tag);
      }
      else {
        qLog(Error) << "Could not save synchronized lyrics to" << filename << reply->error();
      }
      LyricsSaveFinished();
    }, Qt::QueuedConnection);
  }

}

bool CollectionManager::CanSaveToFile(const Song &song) {

  // CUE tracks share one media file, so their playcounts, ratings and lyrics are only kept in the database, the tags would be for all tracks of the file.
  return song.url().isLocalFile() && !song.has_cue();

}

bool CollectionManager::IsCurrentSongSaveDeferred(const Song &song, const QUrl &current_song_url) {

  // Writing to these file types while they are playing can interrupt playback, so the save is deferred until the song is no longer playing.
  return song.url().isLocalFile() && song.url() == current_song_url && (song.filetype() == Song::FileType::OggFlac || song.filetype() == Song::FileType::OggVorbis || song.filetype() == Song::FileType::OggOpus || song.filetype() == Song::FileType::MPEG);

}

void CollectionManager::SetCurrentSongUrl(const QUrl &url) {

  QMutexLocker l(&mutex_current_song_url_);
  current_song_url_ = url;

}

QUrl CollectionManager::CurrentSongUrl() const {

  QMutexLocker l(&mutex_current_song_url_);
  return current_song_url_;

}

void CollectionManager::DeferPlaycountAndRatingSave(const Song &song, const bool save_playcount, const bool save_rating) {

  qLog(Debug) << "Deferring playcount or rating save for currently playing file" << song.url().toLocalFile();

  SharedPtr<PendingSongSave> pending_song_save = pending_song_saves_.value(song.url());
  if (!pending_song_save) {
    pending_song_save = make_shared<PendingSongSave>();
    pending_song_save->song = song;
    pending_song_saves_.insert(song.url(), pending_song_save);
  }
  if (save_playcount) {
    pending_song_save->save_playcount = true;
    pending_song_save->song.set_playcount(song.playcount());
  }
  if (save_rating) {
    pending_song_save->save_rating = true;
    pending_song_save->song.set_rating(song.rating());
  }

}

void CollectionManager::SavePendingSongSaves() {

  for (QMap<QUrl, SharedPtr<PendingSongSave>>::iterator it = pending_song_saves_.begin(); it != pending_song_saves_.end();) {
    const QUrl url = it.key();
    SharedPtr<PendingSongSave> pending_song_save = it.value();
    if (url == current_song_url_) {
      ++it;
      continue;
    }
    qLog(Debug) << "Saving deferred playcount, rating or lyrics for" << url.toLocalFile();
    if (pending_song_save->save_playcount || pending_song_save->save_rating) {
      // Both are saved at once, and the file is only written when it doesn't have them already.
      SaveTagsOptions save_tags_options;
      save_tags_options.setFlag(SaveTagsOption::Playcount, pending_song_save->save_playcount);
      save_tags_options.setFlag(SaveTagsOption::Rating, pending_song_save->save_rating);
      (void)tagger_client_->WriteFileAsync(url.toLocalFile(), pending_song_save->song, save_tags_options);
    }
    if (pending_song_save->save_lyrics) {
      // Check the lyrics against the collection outside the GUI thread, and save them when that is done.
      ++lyrics_saves_running_;
      QFuture<Song> future = QtConcurrent::run([backend = backend_, song = pending_song_save->song]() { return CurrentLyricsToSave(backend, song); });
      QFutureWatcher<Song> *watcher = new QFutureWatcher<Song>(this);
      QObject::connect(watcher, &QFutureWatcher<Song>::finished, this, [this, watcher]() {
        const Song song = watcher->result();
        watcher->deleteLater();
        SaveLyricsToFile(song);
        LyricsSaveFinished();
      });
      watcher->setFuture(future);
    }
    it = pending_song_saves_.erase(it);
  }

}
