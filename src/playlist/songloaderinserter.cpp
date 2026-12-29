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

#include <utility>

#include <QtConcurrentRun>
#include <QtAlgorithms>
#include <QDir>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QUuid>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/urlhandlers.h"
#include "core/taskmanager.h"
#include "core/songloader.h"
#include "collection/collectionbackend.h"
#include "utilities/strutils.h"
#include "playlist.h"
#include "songloaderinserter.h"

SongLoaderInserter::SongLoaderInserter(const SharedPtr<TaskManager> task_manager,
                                       const SharedPtr<TaggerClient> tagger_client,
                                       const SharedPtr<UrlHandlers> url_handlers,
                                       const SharedPtr<CollectionBackendInterface> collection_backend,
                                       QObject *parent)
    : QObject(parent),
      task_manager_(task_manager),
      tagger_client_(tagger_client),
      url_handlers_(url_handlers),
      collection_backend_(collection_backend),
      destination_(nullptr),
      row_(-1),
      play_now_(true),
      enqueue_(false),
      enqueue_next_(false),
      signal_(false),
      new_playlist_(false),
      cancelled_(false),
      load_metadata_first_(false),
      errors_reported_(false),
      destination_released_(false) {}

SongLoaderInserter::~SongLoaderInserter() { qDeleteAll(pending_); }

// If new_playlist is set, the playlist is renamed to the name in the playlist file, the name of an existing playlist is not changed.
void SongLoaderInserter::Load(Playlist *destination, const int row, const bool play_now, const bool enqueue, const bool enqueue_next, const QList<QUrl> &urls, const bool signal, const bool new_playlist) {

  destination_ = destination;
  row_ = row;
  play_now_ = play_now;
  enqueue_ = enqueue;
  enqueue_next_ = enqueue_next;
  signal_ = signal;
  new_playlist_ = new_playlist;
  load_metadata_first_ = destination->insert_uses_metadata();
  urls_ = urls;

  QObject::connect(destination, &Playlist::destroyed, this, &SongLoaderInserter::ReleaseDestination);
  QObject::connect(destination, &Playlist::PendingInsertsCancelled, this, &SongLoaderInserter::CancelInserts);
  QObject::connect(this, &SongLoaderInserter::PreloadFinished, this, &SongLoaderInserter::InsertSongs);
  QObject::connect(this, &SongLoaderInserter::EffectiveLoadFinished, this, &SongLoaderInserter::UpdateItems);

  loaded_songs_.resize(urls.count());

  for (qsizetype i = 0; i < urls.count(); ++i) {
    const QUrl &url = urls.at(i);
    SongLoader *loader = new SongLoader(url_handlers_, collection_backend_, tagger_client_, this);

    const SongLoader::Result result = loader->Load(url);

    if (result == SongLoader::Result::BlockingLoadRequired) {
      pending_.append(loader);
      pending_positions_.append(i);
      continue;
    }

    if (result == SongLoader::Result::Success) {
      loaded_songs_[i] = loader->songs();
      playlist_name_ = loader->playlist_name();
    }

    // Always check for errors, even on success (e.g., playlist parsed but some songs failed to load)
    ReportErrors(loader->errors());

    delete loader;
  }

  if (pending_.isEmpty()) {
    CollectLoadedSongs();
    ReportNoSongs();
    InsertSongs();
    deleteLater();
  }
  else {
    (void)QtConcurrent::run(&SongLoaderInserter::AsyncLoad, this);
  }

}

// Load audio CD tracks:
// First, we add tracks (without metadata) into the playlist
// In the meantime, MusicBrainz will be queried to get songs' metadata.
// AudioCDTagsLoaded will be called next, and playlist's items will be updated.
void SongLoaderInserter::LoadAudioCD(Playlist *destination, const int row, const bool play_now, const bool enqueue, const bool enqueue_next) {

  destination_ = destination;
  row_ = row;
  play_now_ = play_now;
  enqueue_ = enqueue;
  enqueue_next_ = enqueue_next;

  // The tracks are inserted and updated later, so stop using the playlist if it is closed while the audio CD is loading.
  QObject::connect(destination, &Playlist::destroyed, this, &SongLoaderInserter::ReleaseDestination);
  QObject::connect(destination, &Playlist::PendingInsertsCancelled, this, &SongLoaderInserter::CancelInserts);

  SongLoader *loader = new SongLoader(url_handlers_, collection_backend_, tagger_client_, this);
  QObject::connect(loader, &SongLoader::AudioCDTracksLoaded, this, &SongLoaderInserter::AudioCDTracksLoadedSlot);
  QObject::connect(loader, &SongLoader::AudioCDTracksUpdated, this, &SongLoaderInserter::AudioCDTracksUpdatedSlot);
  QObject::connect(loader, &SongLoader::AudioCDLoadingFinished, this, &SongLoaderInserter::AudioCDLoadingFinishedSlot);
  qLog(Info) << "Loading audio CD...";
  const SongLoader::Result result = loader->LoadAudioCD();
  if (result == SongLoader::Result::Error) {
    if (loader->errors().isEmpty()) {
      Q_EMIT Error(tr("Error while loading audio CD."));
    }
    else {
      const QStringList errors = loader->errors();
      for (const QString &error : errors) {
        Q_EMIT Error(error);
      }
    }
    delete loader;
    // Nothing will be loaded, so AudioCDLoadingFinishedSlot is never called to delete this.
    deleteLater();
    return;
  }

  // Songs will be loaded later: see AudioCDTracksLoadFinished and AudioCDTagsLoaded slots

}

// Loads the metadata of songs which are already in the playlist, and updates the items with the UUIDs.
void SongLoaderInserter::LoadMetadata(Playlist *destination, const SongList &songs, const QSet<QUuid> &uuids) {

  destination_ = destination;
  songs_ = songs;
  inserted_uuids_ = uuids;

  QObject::connect(destination, &Playlist::destroyed, this, &SongLoaderInserter::ReleaseDestination);
  QObject::connect(this, &SongLoaderInserter::EffectiveLoadFinished, this, &SongLoaderInserter::UpdateItems);
  QObject::connect(destination, &Playlist::FileTasksCancelled, this, &SongLoaderInserter::ReleaseDestination);

  SongLoader *loader = new SongLoader(url_handlers_, collection_backend_, tagger_client_, this);
  // The files can be on a slow or unreachable network share, so they are read in the file threads of the playlists.
  (void)QtConcurrent::run(Playlist::FileThreadPool(), &SongLoaderInserter::AsyncLoadMetadata, this, loader);

}

void SongLoaderInserter::ReleaseDestination() {

  destination_ = nullptr;
  destination_released_ = true;

  // The songs are not used anymore, so stop loading them, otherwise exiting waits for all of them.
  for (SongLoader *loader : std::as_const(pending_)) {
    loader->Stop();
  }

}

void SongLoaderInserter::CancelInserts() {

  cancelled_ = true;

  // The items which are already inserted are still updated, since removing them can be undone.
  if (inserted_uuids_.isEmpty()) {
    ReleaseDestination();
  }

}

void SongLoaderInserter::AudioCDTracksLoadedSlot() {

  SongLoader *loader = qobject_cast<SongLoader*>(sender());
  if (!loader) return;

  songs_ = loader->songs();
  if (songs_.isEmpty()) {
    const QStringList errors = loader->errors();
    for (const QString &error : errors) {
      Q_EMIT Error(error);
    }
  }
  else {
    InsertSongs();
  }

}

void SongLoaderInserter::AudioCDTracksUpdatedSlot() {

  SongLoader *loader = qobject_cast<SongLoader*>(sender());
  if (!loader || loader->songs().isEmpty()) return;

  UpdateItems(loader->songs());

}

void SongLoaderInserter::AudioCDLoadingFinishedSlot(const bool success) {

  Q_UNUSED(success)

  deleteLater();

}

void SongLoaderInserter::InsertSongs() {

  // Insert songs (that haven't been completely loaded) to allow user to see and play them while not loaded completely
  if (destination_ && !cancelled_) {
    const QList<QUuid> uuids = destination_->InsertSongsOrCollectionItems(songs_, new_playlist_ ? playlist_name_ : QString(), row_, play_now_, enqueue_, enqueue_next_, signal_);
    inserted_uuids_ = QSet<QUuid>(uuids.begin(), uuids.end());
  }

}

void SongLoaderInserter::CollectLoadedSongs() {

  for (const SongList &songs : std::as_const(loaded_songs_)) {
    songs_ << songs;
  }
  loaded_songs_.clear();

}

void SongLoaderInserter::ReportErrors(const QStringList &errors) {

  for (const QString &error : errors) {
    Q_EMIT Error(error);
  }

  if (!errors.isEmpty()) errors_reported_ = true;

}

// Files which are not songs or playlists are skipped without an error, since they can be added together with songs, like the cover and the log file of an album.
// It's only an error when there are no songs at all, otherwise nothing would happen without telling why.
void SongLoaderInserter::ReportNoSongs() {

  if (!songs_.isEmpty() || errors_reported_ || destination_released_ || cancelled_ || urls_.isEmpty()) return;

  if (urls_.count() == 1) {
    const QUrl url = urls_.constFirst();
    Q_EMIT Error(tr("No songs were found in %1.").arg(url.isLocalFile() ? QDir::toNativeSeparators(url.toLocalFile()) : Utilities::UrlForLog(url)));
  }
  else {
    Q_EMIT Error(tr("No songs were found in the added files."));
  }

}

void SongLoaderInserter::UpdateItems(const SongList &songs) {

  // Only the items from this load are updated, otherwise another item with the same URL in the playlist would get the metadata instead.
  if (destination_ && !inserted_uuids_.isEmpty()) {
    destination_->UpdateItems(songs, inserted_uuids_);
  }

}

void SongLoaderInserter::AsyncLoad() {

  // First, quick load raw songs.
  int async_progress = 0;
  int async_load_id = task_manager_->StartTask(tr("Loading tracks"));
  task_manager_->SetTaskProgress(async_load_id, static_cast<quint64>(async_progress), static_cast<quint64>(pending_.count()));
  bool first_loaded = false;
  int metadata_loaded_index = -1;
  for (int i = 0; i < pending_.count(); ++i) {
    if (destination_released_) break;
    SongLoader *loader = pending_.value(i);
    const SongLoader::Result result = loader->LoadFilenamesBlocking();
    if (destination_released_) break;
    task_manager_->SetTaskProgress(async_load_id, static_cast<quint64>(++async_progress));

    // Always check for errors, even on success (e.g., playlist parsed but some songs failed to load)
    ReportErrors(loader->errors());

    if (result == SongLoader::Result::Error) {
      continue;
    }

    if (!first_loaded && !loader->songs().isEmpty()) {
      // Load everything from the first song.
      // It'll start playing as soon as we emit PreloadFinished, so it needs to have the duration set to show properly in the UI.
      // The other songs, like the rest of a folder, are loaded after they are inserted, unless inserting them uses the metadata.
      if (load_metadata_first_) {
        loader->LoadMetadataBlocking();
        metadata_loaded_index = i;
      }
      else {
        loader->LoadFirstMetadataBlocking();
      }
      first_loaded = true;
    }

    loaded_songs_[pending_positions_.value(i)] = loader->songs();
    playlist_name_ = loader->playlist_name();

  }
  CollectLoadedSongs();
  ReportNoSongs();
  task_manager_->SetTaskFinished(async_load_id);
  Q_EMIT PreloadFinished();

  // Songs are inserted in playlist, now load them completely.
  async_progress = 0;
  async_load_id = task_manager_->StartTask(tr("Loading tracks info"));
  task_manager_->SetTaskProgress(async_load_id, static_cast<quint64>(async_progress), static_cast<quint64>(songs_.count()));
  SongList songs;
  for (int i = 0; i < pending_.count(); ++i) {
    if (destination_released_) break;
    SongLoader *loader = pending_.value(i);
    if (i != metadata_loaded_index) {
      loader->LoadMetadataBlocking();
    }
    songs << loader->songs();
    task_manager_->SetTaskProgress(async_load_id, static_cast<quint64>(songs.count()));
  }
  task_manager_->SetTaskFinished(async_load_id);

  // The song loaders query the collection in this concurrent thread, so close the unique DB connection.
  if (collection_backend_) {
    collection_backend_->Close();
  }

  // Replace the partially-loaded items by the new ones, fully loaded.
  Q_EMIT EffectiveLoadFinished(songs);

  // This runs in a concurrent thread, the signals above are queued to the thread of this object, so deleteLater() is queued after them.
  // Calling it from here could delete this object before the queued signals are handled, when deferred deletes are processed first, then the songs would not be inserted.
  QMetaObject::invokeMethod(this, &SongLoaderInserter::deleteLater, Qt::QueuedConnection);

}

void SongLoaderInserter::AsyncLoadMetadata(SongLoader *loader) {

  const int async_load_id = task_manager_->StartTask(tr("Loading tracks info"));
  SongList loaded_songs;
  quint64 async_progress = 0;
  for (const Song &song : std::as_const(songs_)) {
    if (destination_released_) break;
    Song loaded_song = song;
    loader->EffectiveSongLoad(loaded_song);
    // The items of files which don't exist are not updated, otherwise the playlist would be saved each time it's restored.
    if (loaded_song.is_linked_collection_song() || loaded_song.mtime() > 0) {
      loaded_songs << loaded_song;
    }
    task_manager_->SetTaskProgress(async_load_id, ++async_progress, static_cast<quint64>(songs_.count()));
  }
  task_manager_->SetTaskFinished(async_load_id);

  // The song loader queries the collection in this concurrent thread, so close the unique DB connection.
  if (collection_backend_) {
    collection_backend_->Close();
  }

  if (!loaded_songs.isEmpty()) {
    Q_EMIT EffectiveLoadFinished(loaded_songs);
  }

  // Queued after the signal above, see AsyncLoad().
  QMetaObject::invokeMethod(this, &SongLoaderInserter::deleteLater, Qt::QueuedConnection);

}
