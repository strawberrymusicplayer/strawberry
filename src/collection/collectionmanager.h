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

#ifndef COLLECTIONMANAGER_H
#define COLLECTIONMANAGER_H

#include "config.h"

#include <atomic>

#include <QObject>
#include <QFuture>
#include <QList>
#include <QHash>
#include <QMap>
#include <QMutex>
#include <QString>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "core/song.h"

class QThread;
class Thread;
class Database;
class TaskManager;
class TaggerClient;
class CollectionBackend;
class CollectionModel;
class CollectionWatcher;
class AlbumCoverLoader;

class CollectionManager : public QObject {
  Q_OBJECT

 public:
  explicit CollectionManager(const SharedPtr<Database> database,
                             const SharedPtr<TaskManager> task_manager,
                             const SharedPtr<TaggerClient> tagger_client,
                             const SharedPtr<AlbumCoverLoader> albumcover_loader,
                             QObject *parent = nullptr);

  ~CollectionManager() override;

  static const char *kSongsTable;
  static const char *kDirsTable;
  static const char *kSubdirsTable;

  void Init();
  void Exit();

  SharedPtr<CollectionBackend> backend() const { return backend_; }
  CollectionWatcher *watcher() const { return watcher_; }
  CollectionModel *model() const { return model_; }

  QString full_rescan_reason(const int schema_version) const { return full_rescan_revisions_.value(schema_version, QString()); }

  void SyncPlaycountAndRatingToFilesAsync();

 private:
  void SyncPlaycountAndRatingToFiles();
  void DeferPlaycountAndRatingSave(const Song &song, const bool save_playcount, const bool save_rating);
  void SavePendingSongSaves();
  static Song CurrentLyricsToSave(const SharedPtr<CollectionBackend> &backend, const Song &song);
  void SaveLyricsToFile(const Song &song);
  void LyricsSaveFinished();
  void SavePendingSongSavesAndExit();
  void BackendChangesReceived();
  void ExitBackendAndWatcher();
  void CheckExitFinished();
  void SetCurrentSongUrl(const QUrl &url);
  QUrl CurrentSongUrl() const;
  static bool IsCurrentSongSaveDeferred(const Song &song, const QUrl &current_song_url);
  static bool CanSaveToFile(const Song &song);

 public Q_SLOTS:
  void ReloadSettings();

  void UpdateWatcherPaused();

  void FullScan();
  void StopScan();
  void Rescan(const SongList &songs);

  void IncrementalScan();

  void CurrentSongChanged(const Song &song);
  void Stopped();

  // Saves lyrics found automatically for a collection song, to the tags if enabled in the settings, otherwise to the database only.
  void SaveLyrics(const Song &song, const QString &lyrics, const QString &synced_lyrics);

 private Q_SLOTS:
  void ExitReceived();
  void SongsPlaycountChanged(const SongList &songs, const bool save_tags = false);
  void SongsRatingChanged(const SongList &songs, const bool save_tags = false);
  void SongsLyricsChanged(const SongList &songs, const bool save_lyrics_tags, const bool save_synced_lyrics_tags);
  void SongsMoved(const QMap<QUrl, QUrl> &new_urls);

 Q_SIGNALS:
  void Error(const QString &error);
  void ExitFinished();

 private:
  class PendingSongSave {
   public:
    Song song;
    bool save_playcount = false;
    bool save_rating = false;
    bool save_lyrics = false;
  };

  const SharedPtr<TaskManager> task_manager_;
  const SharedPtr<TaggerClient> tagger_client_;

  SharedPtr<CollectionBackend> backend_;
  CollectionModel *model_;

  CollectionWatcher *watcher_;
  Thread *watcher_thread_;
  QThread *original_thread_;

  // DB schema versions which should trigger a full collection rescan (each of those with a short reason why).
  QHash<int, QString> full_rescan_revisions_;

  QList<QObject*> wait_for_exit_;

  bool save_playcounts_to_files_;
  bool save_ratings_to_files_;
  bool save_lyrics_to_files_;

  QUrl current_song_url_;
  mutable QMutex mutex_current_song_url_;

  QMap<QUrl, SharedPtr<PendingSongSave>> pending_song_saves_;

  // The sync runs in a concurrent thread using this object, so it is aborted and waited for when exiting.
  QFuture<void> sync_playcount_and_rating_future_;
  std::atomic<bool> abort_sync_playcount_and_rating_;
  // A sync was requested while one was running, which might have read the songs before they changed.
  bool sync_playcount_and_rating_pending_;

  // Lyrics being saved to the files, the storage type is updated in the backend when they are saved, so the backend exits after them.
  int lyrics_saves_running_;
  bool exiting_;
  bool exit_backend_after_lyrics_saves_;
  bool backend_exiting_;
};

#endif
