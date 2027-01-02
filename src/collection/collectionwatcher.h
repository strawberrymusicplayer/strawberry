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

#ifndef COLLECTIONWATCHER_H
#define COLLECTIONWATCHER_H

#include "config.h"

#include <QtGlobal>
#include <QObject>
#include <QHash>
#include <QByteArrayList>
#include <QMap>
#include <QMultiMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QMutex>

#include "collectiondirectory.h"
#include "collectionsubdirectory.h"
#include "includes/shared_ptr.h"
#include "core/song.h"

class QThread;
class QTimer;

class TaskManager;
class TaggerClient;
class CollectionBackend;
class FileSystemWatcherInterface;
class CueParser;

class CollectionWatcher : public QObject {
  Q_OBJECT

  friend class CollectionWatcherTestAccess;

 public:
  explicit CollectionWatcher(const Song::Source source,
                             const SharedPtr<TaskManager> task_manager,
                             const SharedPtr<TaggerClient> tagger_client,
                             const SharedPtr<CollectionBackend> backend,
                             QObject *parent = nullptr);

  ~CollectionWatcher() override;

  Song::Source source() const { return source_; }

  void set_device_name(const QString &device_name) { device_name_ = device_name; }

  void IncrementalScanAsync();
  void FullScanAsync();
  void SetRescanPausedAsync(const bool pause);
  bool rescan_paused() const { return rescan_paused_; }
  void ReloadSettingsAsync();

  void Stop();
  void CancelStop();
  void Abort();

  static bool IsInsideLinkToParentDirectory(const QString &root_path, const QString &path);

  void ExitAsync();

  void RescanSongsAsync(const SongList &songs);

 Q_SIGNALS:
  void NewOrUpdatedSongs(const SongList &songs, const SongList &previous_songs);
  void SongsMTimeUpdated(const SongList &songs);
  void SongsDeleted(const SongList &songs);
  void SongsUnavailable(const SongList &songs, const bool unavailable = true);
  void SongsReadded(const SongList &songs, const bool unavailable = false);
  void SubdirsDiscovered(const CollectionSubdirectoryList &subdirs);
  void SubdirsMTimeUpdated(const CollectionSubdirectoryList &subdirs);
  void SubdirsDeleted(const CollectionSubdirectoryList &subdirs);
  void CompilationsNeedUpdating();
  void UpdateLastSeen(const int directory_id, const int expire_unavailable_songs_days);
  void ExitFinished();

  void ScanStarted(const int task_id);

 public Q_SLOTS:
  void AddDirectory(const CollectionDirectory &dir, const CollectionSubdirectoryList &subdirs);
  void RemoveDirectory(const CollectionDirectory &dir);
  void SetRescanPaused(bool pause);

 private:
  class ScanTransaction {
   public:
    ScanTransaction(CollectionWatcher *watcher, const int dir_id, const bool incremental, const bool ignores_mtime);
    ~ScanTransaction();

    SongList FindSongsInSubdirectory(const QString &path);
    bool HasSongsWithMissingFingerprint(const QString &path);
    bool HasSongsWithMissingLoudnessCharacteristics(const QString &path);
    bool HasSeenSubdir(const QString &path);
    bool HasScannedPath(const QString &path);
    void MarkPathScanned(const QString &path);
    void SetKnownSubdirs(const CollectionSubdirectoryList &subdirs);
    CollectionSubdirectoryList GetImmediateSubdirs(const QString &path);
    CollectionSubdirectoryList GetAllSubdirs();

    void AddToProgress(const quint64 n = 1);
    void AddToProgressMax(const quint64 n);

    void CommitNewOrUpdatedSongs();
    void LogChanges() const;

    int dir_id() const { return dir_id_; }
    bool is_incremental() const { return incremental_; }
    bool ignores_mtime() const { return ignores_mtime_; }

    SongList deleted_songs;
    SongList readded_songs;
    SongList new_songs;
    SongList previous_songs;
    SongList touched_songs;
    QHash<int, QStringList> song_changes;
    CollectionSubdirectoryList new_subdirs;
    CollectionSubdirectoryList touched_subdirs;
    CollectionSubdirectoryList deleted_subdirs;
    CollectionSubdirectoryList added_watches;
    qsizetype removed_watches_count = 0;

    QHash<QString, QSet<QString>> directory_entries_;

    QSet<int> matched_song_ids_;

   private:
    ScanTransaction &operator=(const ScanTransaction &transaction) { Q_UNUSED(transaction); return *this; }

    CollectionWatcher *watcher_;

    int dir_id_;

    bool incremental_;
    bool ignores_mtime_;

    bool mark_songs_unavailable_;
    int expire_unavailable_songs_days_;

    int task_id_;

    quint64 progress_max_;
    quint64 progress_;

    QMultiMap<QString, Song> cached_songs_;
    bool cached_songs_dirty_;

    QMultiMap<QString, Song> cached_songs_missing_fingerprint_;
    bool cached_songs_missing_fingerprint_dirty_;

    QMultiMap<QString, Song> cached_songs_missing_loudness_characteristics_;
    bool cached_songs_missing_loudness_characteristics_dirty_;

    CollectionSubdirectoryList known_subdirs_;
    bool known_subdirs_dirty_;
    QSet<QString> known_subdir_paths_;
    QHash<QString, CollectionSubdirectoryList> known_subdirs_by_parent_;

    QSet<QString> scanned_paths_;
  };

 private Q_SLOTS:
  void ReloadSettings();
  void Exit();
  void DirectoryChanged(const QString &subdir);
  void FileSystemWatcherOverflow();
  void IncrementalScanCheck();
  void IncrementalScanNow();
  void FullScanNow();
  void RescanPathsNow();
  void ScanSubdirectory(const CollectionDirectory &dir, const QString &path, const CollectionSubdirectory &subdir, const quint64 files_count, CollectionWatcher::ScanTransaction &t, const bool force_noincremental = false);
  void RescanSongs(const SongList &songs);

 private:
  bool stop_requested() const;
  bool abort_requested() const;
  bool stop_or_abort_requested() const;
  static QHash<QString, SongList> SongsByPath(const SongList &songs);
  static bool FindSongsByPath(const QHash<QString, SongList> &songs_by_path, const QString &path, const QSet<QString> &files_on_disk, SongList &songs_out);
  bool FindSongsByFingerprint(const QString &file, const QString &fingerprint, const ScanTransaction &t, SongList &songs_out) const;
  static bool FindSongsByFingerprint(const QString &file, const SongList &songs, const QString &fingerprint, SongList &songs_out);
  inline static QString ExtensionPart(const QString &fileName);
  inline static QString DirectoryPart(const QString &fileName);
  QString PickBestArt(const QStringList &art_automatic_list);
  QUrl ArtForSong(const QString &path, QMap<QString, QStringList> &art_automatic_list);
  static qint64 ArtAutomaticMtime(const QUrl &art_automatic, QHash<QString, qint64> &art_automatic_mtimes);
  void AddWatch(const CollectionDirectory &dir, const QString &path);
  void RemoveWatches(const CollectionDirectory &dir, const CollectionSubdirectoryList &subdirs);
  void UpdateWatchForKnownDirectory(const CollectionDirectory &dir, const QString &path);
  void AddWatchForNewDirectory(const CollectionDirectory &dir, const QString &path, ScanTransaction &t);
  void RevertWatches(const CollectionDirectory &dir, const ScanTransaction &t);
  bool TakeWatchedPath(const CollectionDirectory &dir, const QString &path);
  void RestoreWatches(const QStringList &changed_paths = QStringList());
  static quint64 GetMtimeForPath(const QString &path);
  static QString ReadSyncedLyricsFromLrc(const QString &lrc_file);
  static void SetLyricsFromStorage(Song &song, const Song &matching_song, const QString &lrc_file);
  void ScanAddedDirectory(const CollectionDirectory &dir, const CollectionSubdirectoryList &subdirs);
  void PerformScan(const bool incremental, const bool ignore_mtimes);

  QHash<QString, QString> FindCueSheets(const QStringList &cue_files, const QString &path, QSet<QString> &unreadable_cue_sheets, QHash<QString, QSet<QString>> &directory_entries) const;
  bool LoadCueSongs(const QString &file, const QString &cue_file, const QString &path, QHash<QString, QMap<QString, SongList>> &loaded_cue_sheets, QSet<QString> &unreadable_cue_sheets, QHash<QString, QSet<QString>> &directory_entries, SongList &songs) const;
  static bool IsLinkToParentDirectory(const QFileInfo &fileinfo);
  bool IsInsideLinkToCollectionDirectory(const QString &root_path, const QString &path) const;
  const QStringList &CollectionDirectoryPaths() const;
  void RescanLinksToRemovedDirectory(const CollectionDirectory &removed_dir);
  void RescanLinksToAddedDirectory(const CollectionDirectory &added_dir);
  static QString PathKey(const QString &filename);
  static const QSet<QString> &DirectoryEntries(const QString &path, QHash<QString, QSet<QString>> &directory_entries);
  static QString OnDiskFilename(const QString &filename, QHash<QString, QSet<QString>> &directory_entries);
  static QString OnDiskPath(const QString &path, QHash<QString, QSet<QString>> &directory_entries);
  static bool IsSpelledAsOnDisk(const QString &dir_path, const QString &path, QHash<QString, QSet<QString>> &directory_entries);
  static QString ScanPath(const QString &filename_on_disk, const QString &path, QHash<QString, QSet<QString>> &directory_entries);
  static int CueSheetPriority(const QString &media_file, const QString &cue_filename, QHash<QString, QSet<QString>> &directory_entries);

  void UpdateCueAssociatedSongs(const QString &fingerprint, const SongList &cue_songs, const QUrl &art_automatic, const SongList &old_cue_songs, QHash<QString, qint64> &art_automatic_mtimes, ScanTransaction &t) const;
  void UpdateCueSongs(const QString &fingerprint, const SongList &cue_songs, const QUrl &art_automatic, const QString &cue_file, const SongList &matching_songs, QHash<QString, qint64> &art_automatic_mtimes, ScanTransaction &t) const;
  void UseMediaFileWhileCueSheetUnreadable(const QString &file, const QFileInfo &fileinfo, const SongList &cue_songs_in_db, const SongList &file_songs_in_db, const QUrl &art_automatic, const QString &lrc_file, QHash<QString, qint64> &art_automatic_mtimes, ScanTransaction &t);
  bool UpdateNonCueAssociatedSong(const QString &file, const QString &fingerprint, const SongList &matching_songs, const QUrl &art_automatic, const QString &lrc_file, const bool cue_deleted, QHash<QString, qint64> &art_automatic_mtimes, ScanTransaction &t);
  SongList ScanNewFile(const QString &file, const QString &fingerprint, const SongList &cue_songs, const QString &lrc_file) const;

  static void AddChangedSong(const Song &matching_song, const Song &new_song, ScanTransaction &t);

  // Measures the loudness of the song, or keeps the measures of the song in the collection it was made from when its audio is the same.
  void PerformEBUR128Analysis(Song &song, const Song &collection_song = Song()) const;
  static bool HasSameAudio(const Song &song, const Song &collection_song);

  quint64 FilesCountForPath(ScanTransaction &t, const QString &path, const qint64 subdir_mtime = 0);
  bool IsDirectoryUnchanged(ScanTransaction &t, const QString &path, const qint64 subdir_mtime, const qint64 path_mtime);
  quint64 FilesCountForSubdirs(ScanTransaction &t, const CollectionSubdirectoryList &subdirs, QMap<QString, quint64> &subdir_files_count);

 private:
  const Song::Source source_;

  const SharedPtr<TaskManager> task_manager_;
  const SharedPtr<TaggerClient> tagger_client_;
  const SharedPtr<CollectionBackend> backend_;

  QString device_name_;

  FileSystemWatcherInterface *fs_watcher_;
  QThread *original_thread_;
  QHash<QString, CollectionDirectory> subdir_mapping_;
  QHash<QString, QByteArray> watched_paths_;

  QStringList best_art_filters_;

  QByteArrayList rejected_filesystems_;

  mutable QStringList collection_directory_paths_;
  mutable bool collection_directory_paths_read_;

  bool scan_on_startup_;
  bool monitor_;
  bool song_tracking_;
  bool song_ebur128_loudness_analysis_;
  bool mark_songs_unavailable_;
  int expire_unavailable_songs_days_;
  bool overwrite_playcount_;
  bool overwrite_rating_;

  mutable QMutex mutex_stop_;
  bool stop_requested_;

  mutable QMutex mutex_abort_;
  bool abort_requested_;

  QMap<int, CollectionDirectory> watched_dirs_;
  QTimer *rescan_timer_;
  QTimer *periodic_scan_timer_;
  QMap<int, QStringList> rescan_queue_;
  bool rescan_paused_;
  bool overflow_scan_pending_;
  bool incremental_scan_pending_;
  bool full_scan_pending_;
  QMap<int, CollectionSubdirectoryList> pending_directory_scans_;
  SongList pending_rescan_songs_;

  CueParser *cue_parser_;

  qint64 last_scan_time_;
};

inline QString CollectionWatcher::ExtensionPart(const QString &fileName) {
  const QString name = fileName.section(u'/', -1, -1);
  return name.contains(u'.') ? name.mid(name.lastIndexOf(u'.') + 1).toLower() : QLatin1String("");
}
inline QString CollectionWatcher::DirectoryPart(const QString &fileName) {
  return fileName.section(u'/', 0, -2);
}

#endif  // COLLECTIONWATCHER_H
