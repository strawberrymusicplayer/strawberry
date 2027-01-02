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

#include <memory>
#include <future>
#include <thread>
#include <chrono>

#include <algorithm>
#include <cmath>

#include <gst/gst.h>

#include "gtest_include.h"

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QFile>
#include <QIODevice>
#include <QMap>
#include <QList>
#include <QPair>
#include <QSignalSpy>
#include <QHash>
#include <QImage>
#include <QSet>
#include <QCoreApplication>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QTemporaryDir>
#include <QProcess>
#include <QProcessEnvironment>
#include <QThread>
#include <QTimer>
#include <QSqlDatabase>
#include <QSqlQuery>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "core/database.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "tagger/taggerclient.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "collection/collectiondirectory.h"
#include "collection/collectionsubdirectory.h"
#include "collection/collectionwatcher.h"
#include "filesystemwatcher/filesystemwatcherinterface.h"
#include "constants/collectionsettings.h"
#include "constants/timeconstants.h"
#include "settings/settings.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

// clazy:excludeall=non-pod-global-static,returning-void-expression

// Declared at file scope so that the "friend class CollectionWatcherTestAccess;" in CollectionWatcher resolves to this class.
class CollectionWatcherTestAccess {
 public:
  // Returns the file system watcher which was used.
  static FileSystemWatcherInterface *SetFileSystemWatcher(CollectionWatcher &watcher, FileSystemWatcherInterface *fs_watcher) {
    FileSystemWatcherInterface *previous_fs_watcher = watcher.fs_watcher_;
    watcher.fs_watcher_ = fs_watcher;
    return previous_fs_watcher;
  }
  static void RestoreWatches(CollectionWatcher &watcher, const QStringList &changed_paths) { watcher.RestoreWatches(changed_paths); }
  static void FullScan(CollectionWatcher &watcher) { watcher.FullScanNow(); }
  // The case-insensitive filesystem of the tests is a tmpfs, which is not scanned otherwise.
  static void ScanAllFileSystems(CollectionWatcher &watcher) { watcher.rejected_filesystems_.clear(); }
  static void IncrementalScanCheck(CollectionWatcher &watcher) { watcher.IncrementalScanCheck(); }
  static qint64 LastScanTime(const CollectionWatcher &watcher) { return watcher.last_scan_time_; }
  static bool OverflowScanPending(const CollectionWatcher &watcher) { return watcher.overflow_scan_pending_; }
  static void SetLastScanTime(CollectionWatcher &watcher, const qint64 last_scan_time) { watcher.last_scan_time_ = last_scan_time; }
  static bool IsDirectoryUnchanged(CollectionWatcher &watcher, const int directory_id, const QString &path) {
    CollectionWatcher::ScanTransaction transaction(&watcher, directory_id, true, false);
    return watcher.IsDirectoryUnchanged(transaction, path, 1, 1);
  }
  static qint64 PeriodicScanInterval(const CollectionWatcher &watcher) { return watcher.periodic_scan_timer_->interval(); }
  static bool HasSameAudio(const Song &song, const Song &collection_song) { return CollectionWatcher::HasSameAudio(song, collection_song); }
};

namespace {

// Records the paths which are added and renewed, without watching them.
class RecordingFileSystemWatcher : public FileSystemWatcherInterface {
 public:
  void AddPaths(const QStringList &paths) override { added_paths << paths; }
  void RemovePaths(const QStringList &paths) override {
    removed_paths << paths;
    ++remove_calls;
  }
  void AddPath(const QString &path) override { added_paths << path; }
  void RemovePath(const QString &path) override {
    removed_paths << path;
    ++remove_calls;
  }
  void Clear() override {}
  void RenewPaths(const QStringList &paths) override { renewed_paths << paths; }

  QStringList added_paths;
  QStringList removed_paths;
  QStringList renewed_paths;
  int remove_calls = 0;
};

// Stops the scan when the path is added.
class StoppingFileSystemWatcher : public RecordingFileSystemWatcher {
 public:
  explicit StoppingFileSystemWatcher(CollectionWatcher *watcher, const QString &stop_path) : watcher_(watcher), stop_path_(stop_path) {}
  void AddPath(const QString &path) override {
    RecordingFileSystemWatcher::AddPath(path);
    if (path == stop_path_) {
      removed_paths_when_stopped = removed_paths;
      watcher_->Stop();
    }
  }

  QStringList removed_paths_when_stopped;

 private:
  CollectionWatcher *watcher_;
  QString stop_path_;
};

// Sets a collection setting, and removes it again when it goes out of scope, also when a test returns early because an assertion failed, the settings are shared by all the tests.
class ScopedCollectionSetting {
 public:
  explicit ScopedCollectionSetting(const char *key, const QVariant &value) : key_(key) {
    Settings s;
    s.beginGroup(CollectionSettings::kSettingsGroup);
    s.setValue(key_, value);
    s.endGroup();
  }
  ~ScopedCollectionSetting() {
    Settings s;
    s.beginGroup(CollectionSettings::kSettingsGroup);
    s.remove(key_);
    s.endGroup();
  }

 private:
  Q_DISABLE_COPY_MOVE(ScopedCollectionSetting)
  const char *key_;
};

// Counts how often the collection directories are read.
class CountingCollectionBackend : public CollectionBackend {
 public:
  CollectionDirectoryList GetAllDirectories() override {
    ++get_all_directories_calls;
    return CollectionBackend::GetAllDirectories();
  }
  int get_all_directories_calls = 0;
};

class CollectionWatcherTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // For the fingerprints with Chromaprint.
    gst_init(nullptr, nullptr);
    tagger_client_thread_ = new QThread();
    tagger_client_ = SharedPtr<TaggerClient>(new TaggerClient(), [](TaggerClient *tagger_client) { tagger_client->deleteLater(); });
    tagger_client_->moveToThread(tagger_client_thread_);
    tagger_client_thread_->start();

    task_manager_ = make_shared<TaskManager>();
    database_ = make_shared<MemoryDatabase>(nullptr);
    backend_ = make_shared<CollectionBackend>();
    backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  }

  // Uses a database file instead of the database in memory, which has separate data for each thread.
  void UseDatabaseFile() {
    ASSERT_TRUE(database_dir_.isValid());
    database_ = make_shared<Database>(nullptr, nullptr, database_dir_.filePath(u"strawberry.db"_s));
    backend_ = make_shared<CollectionBackend>();
    backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  }

  void TearDown() override {
    backend_.reset();
    database_.reset();
    tagger_client_.reset();
    tagger_client_thread_->exit();
    tagger_client_thread_->wait(5000);
    delete tagger_client_thread_;
  }

  // Scans the directory like a newly added collection directory, and returns the songs found.
  SongList ScanDirectory(const QString &path) {
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    QSignalSpy spy(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
    CollectionDirectory dir;
    dir.id = 1;
    dir.path = path;
    watcher.AddDirectory(dir, CollectionSubdirectoryList());
    SongList songs;
    for (const QList<QVariant> &arguments : std::as_const(spy)) {
      songs << arguments.at(0).value<SongList>();
    }
    return songs;
  }

  // Scans the directory like the collection does, storing the songs in the collection backend.
  // Returns the number of songs which were added or updated, deleted, marked unavailable and rescanned without changes.
  struct ScanResult {
    int new_or_updated = 0;
    int deleted = 0;
    int unavailable = 0;
    int touched = 0;
    int readded = 0;
  };
  // With subdirectories, only those are scanned, in that order, in one transaction, like the incremental scan on startup, their mtime is not set, so they are always scanned.
  ScanResult ScanDirectoryToCollection(const QString &path, const bool song_tracking = false, const QStringList &subdirectories = QStringList()) {
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    if (song_tracking) {
      // The settings are in a temporary directory for the tests, the setting is removed again after the scan.
      Settings s;
      s.beginGroup(CollectionSettings::kSettingsGroup);
      s.setValue(CollectionSettings::kSongTracking, true);
      s.endGroup();
      watcher.ReloadSettingsAsync();
      QCoreApplication::processEvents();
    }
    QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
    QObject::connect(&watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
    QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
    QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
    // Like CollectionManager, songs which are restored without changes are marked available again.
    QObject::connect(&watcher, &CollectionWatcher::SongsReadded, &*backend_, &CollectionBackend::MarkSongsUnavailable);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
    QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
    QSignalSpy spy_deleted(&watcher, &CollectionWatcher::SongsDeleted);
    QSignalSpy spy_unavailable(&watcher, &CollectionWatcher::SongsUnavailable);
    QSignalSpy spy_touched(&watcher, &CollectionWatcher::SongsMTimeUpdated);
    QSignalSpy spy_readded(&watcher, &CollectionWatcher::SongsReadded);
    CollectionDirectory dir;
    dir.id = 1;
    dir.path = path;
    CollectionSubdirectoryList subdirs;
    for (const QString &subdirectory : subdirectories) {
      CollectionSubdirectory subdir;
      subdir.directory_id = dir.id;
      subdir.path = subdirectory;
      subdirs << subdir;
    }
    watcher.AddDirectory(dir, subdirs);
    ScanResult result;
    for (const QList<QVariant> &arguments : std::as_const(spy_new_or_updated)) result.new_or_updated += static_cast<int>(arguments.at(0).value<SongList>().count());
    for (const QList<QVariant> &arguments : std::as_const(spy_deleted)) result.deleted += static_cast<int>(arguments.at(0).value<SongList>().count());
    for (const QList<QVariant> &arguments : std::as_const(spy_unavailable)) result.unavailable += static_cast<int>(arguments.at(0).value<SongList>().count());
    for (const QList<QVariant> &arguments : std::as_const(spy_touched)) result.touched += static_cast<int>(arguments.at(0).value<SongList>().count());
    for (const QList<QVariant> &arguments : std::as_const(spy_readded)) result.readded += static_cast<int>(arguments.at(0).value<SongList>().count());
    if (song_tracking) {
      Settings s;
      s.beginGroup(CollectionSettings::kSettingsGroup);
      s.remove(CollectionSettings::kSongTracking);
      s.endGroup();
    }
    return result;
  }

  // Scans the directory in another thread, like the collection does, the loudness can't be analyzed in the main thread.
  // UseDatabaseFile() must be called first.
  ScanResult ScanDirectoryToCollectionInThread(const QString &path) {
    ScanResult result;
    const std::unique_ptr<QThread> thread(QThread::create([this, &path, &result]() {
      result = ScanDirectoryToCollection(path);
      backend_->Close();
    }));
    thread->start();
    thread->wait();
    // The songs are stored in the collection backend in this thread.
    QCoreApplication::processEvents();
    return result;
  }

  // Creates the directory with CD1.mp3, CD2.mp3 and Album.cue with songs for both media files.
  static void CreateAlbumWithCueSheet(const QTemporaryDir &temp_dir) {
    for (const QString &filename : QStringList{u"CD1.mp3"_s, u"CD2.mp3"_s}) {
      ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(filename)));
      // Files copied from the resources are read-only.
      ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(filename), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
    }
    QByteArray cue;
    cue += "PERFORMER \"Artist\"\n";
    cue += "TITLE \"Album\"\n";
    cue += "FILE \"CD1.mp3\" MP3\n";
    cue += "  TRACK 01 AUDIO\n";
    cue += "    TITLE \"First\"\n";
    cue += "    INDEX 01 00:00:00\n";
    cue += "  TRACK 02 AUDIO\n";
    cue += "    TITLE \"Second\"\n";
    cue += "    INDEX 01 00:01:00\n";
    cue += "FILE \"CD2.mp3\" MP3\n";
    cue += "  TRACK 03 AUDIO\n";
    cue += "    TITLE \"Third\"\n";
    cue += "    INDEX 01 00:00:00\n";
    QFile cue_file(temp_dir.filePath(u"Album.cue"_s));
    ASSERT_TRUE(cue_file.open(QIODevice::WriteOnly));
    ASSERT_EQ(cue.size(), cue_file.write(cue));
    cue_file.close();
  }

  // Returns the titles of the available songs, with the CUE sheet path, and the number of unavailable songs.
  QStringList AvailableSongs(int *unavailable = nullptr) const {
    QStringList songs;
    int unavailable_songs = 0;
    const SongList all_songs = backend_->GetAllSongs();
    for (const Song &song : all_songs) {
      if (song.unavailable()) {
        ++unavailable_songs;
      }
      else {
        songs << song.title() + u'|' + song.cue_path();
      }
    }
    songs.sort();
    if (unavailable) *unavailable = unavailable_songs;
    return songs;
  }

  static void WriteFile(const QString &filename, const QByteArray &data) {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  // Makes the file unreadable, returns false when it can still be read, for example when the test is running as root.
  static bool MakeUnreadable(const QString &filename) {
    if (!QFile::setPermissions(filename, QFile::Permissions())) return false;
    QFile file(filename);
    if (file.open(QIODevice::ReadOnly)) {
      MakeReadable(filename);
      return false;
    }
    return true;
  }

  // Writes a mono 16-bit WAV file with tones changing every 100 ms, long enough for a fingerprint, the seed makes a different file.
  static void WriteWavFile(const QString &filename, const quint32 seed, const int seconds = 20) {
    constexpr int sample_rate = 44100;
    const quint32 samples = static_cast<quint32>(sample_rate * seconds);
    QByteArray data;
    data.reserve(static_cast<qsizetype>(samples * 2 + 44));
    const auto append_u32 = [&data](const quint32 value) { for (int i = 0; i < 4; ++i) data.append(static_cast<char>((value >> (i * 8)) & 0xFF)); };
    const auto append_u16 = [&data](const quint16 value) { data.append(static_cast<char>(value & 0xFF)); data.append(static_cast<char>((value >> 8) & 0xFF)); };
    data.append("RIFF");
    append_u32(36 + samples * 2);
    data.append("WAVEfmt ");
    append_u32(16);
    append_u16(1);
    append_u16(1);
    append_u32(sample_rate);
    append_u32(sample_rate * 2);
    append_u16(2);
    append_u16(16);
    data.append("data");
    append_u32(samples * 2);
    quint32 state = seed;
    double frequency = 440.0;
    double phase = 0.0;
    for (quint32 i = 0; i < samples; ++i) {
      if (i % (sample_rate / 10) == 0) {
        state = state * 1664525U + 1013904223U;
        frequency = 200.0 + static_cast<double>(state % 2000U);
      }
      phase += 2.0 * M_PI * frequency / sample_rate;
      append_u16(static_cast<quint16>(static_cast<qint16>(std::sin(phase) * 12000.0)));
    }
    WriteFile(filename, data);
  }

  static void SetModificationTime(const QString &filename, const QDateTime &mtime) {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::ReadWrite));
    ASSERT_TRUE(file.setFileTime(mtime, QFileDevice::FileModificationTime));
    file.close();
  }

  static void MakeReadable(const QString &filename) {
    QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser);
  }

  QThread *tagger_client_thread_ = nullptr;
  SharedPtr<TaggerClient> tagger_client_;
  SharedPtr<TaskManager> task_manager_;
  QTemporaryDir database_dir_;
  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> backend_;
};

// A CUE sheet with several FILE sections, which is not named after the media files, gives each media file only its own songs.
TEST_F(CollectionWatcherTest, CueSheetWithSeveralMediaFiles) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;

  const SongList songs = ScanDirectory(temp_dir.path());

  QMap<QString, QStringList> titles_by_file;
  for (const Song &song : songs) {
    EXPECT_EQ(temp_dir.filePath(u"Album.cue"_s), song.cue_path());
    titles_by_file[song.url().toLocalFile()] << song.title();
  }

  ASSERT_EQ(2, titles_by_file.count());
  QStringList cd1_titles = titles_by_file.value(temp_dir.filePath(u"CD1.mp3"_s));
  cd1_titles.sort();
  EXPECT_EQ(QStringList() << u"First"_s << u"Second"_s, cd1_titles);
  EXPECT_EQ(QStringList() << u"Third"_s, titles_by_file.value(temp_dir.filePath(u"CD2.mp3"_s)));

}

// Files can't be made unreadable with permissions on Windows.
#ifndef Q_OS_WIN
// A CUE sheet which can't be read makes the CUE songs unavailable, and the media files are used as songs for the whole media files.
// When it can be read again, the CUE songs are restored, and the songs for the whole media files are not used anymore.
TEST_F(CollectionWatcherTest, UnreadableCueSheetUsesMediaFilesUntilReadable) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());
  int unavailable = 0;
  ASSERT_EQ(QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename << u"Third|"_s + cue_filename, AvailableSongs(&unavailable));
  QList<int> cue_song_ids;
  const SongList cue_songs = backend_->GetAllSongs();
  for (const Song &song : cue_songs) cue_song_ids << song.id();
  std::sort(cue_song_ids.begin(), cue_song_ids.end());

  // Make the CUE sheet unreadable.
  const QFile::Permissions permissions = QFile::permissions(cue_filename);
  ASSERT_TRUE(QFile::setPermissions(cue_filename, QFile::Permissions()));
  {
    QFile cue_file(cue_filename);
    if (cue_file.open(QIODevice::ReadOnly)) {
      QFile::setPermissions(cue_filename, permissions);
      GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";
    }
  }

  ScanDirectoryToCollection(temp_dir.path());

  // The media files are songs for the whole media files, with the title from their tags.
  const QStringList songs_while_unreadable = AvailableSongs(&unavailable);
  ASSERT_TRUE(QFile::setPermissions(cue_filename, permissions));
  ASSERT_EQ(2, songs_while_unreadable.count());
  for (const QString &song : songs_while_unreadable) {
    EXPECT_TRUE(song.endsWith(u'|')) << song.toStdString();
  }

  // Scanning again while it's unreadable doesn't change anything.
  ASSERT_TRUE(QFile::setPermissions(cue_filename, QFile::Permissions()));
  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  ASSERT_TRUE(QFile::setPermissions(cue_filename, permissions));
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

  // The CUE sheet can be read again.
  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename << u"Third|"_s + cue_filename, AvailableSongs(&unavailable));

  // The CUE songs are restored, not added again, when unavailable songs are kept.
  if (unavailable > 0) {
    QList<int> restored_ids;
    const SongList all_songs = backend_->GetAllSongs();
    for (const Song &song : all_songs) {
      if (song.has_cue() && !song.unavailable()) restored_ids << song.id();
    }
    std::sort(restored_ids.begin(), restored_ids.end());
    EXPECT_EQ(cue_song_ids, restored_ids);
  }

  // Scanning again doesn't change anything.
  const ScanResult final_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, final_scan.new_or_updated);
  EXPECT_EQ(0, final_scan.deleted);
  EXPECT_EQ(0, final_scan.unavailable);
  EXPECT_EQ(0, final_scan.touched);
  EXPECT_EQ(0, final_scan.readded);

}
#endif  // Q_OS_WIN

// Regression test: when the CUE sheet was deleted after it was unreadable and readable again, the CUE song became the song for the whole media file, which conflicted with the unavailable song for the whole media file.
TEST_F(CollectionWatcherTest, DeletedCueSheetAfterUnreadableReusesWholeFileSong) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());
  if (!MakeUnreadable(cue_filename)) GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";
  ScanDirectoryToCollection(temp_dir.path());
  MakeReadable(cue_filename);
  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(3, AvailableSongs().count());

  ASSERT_TRUE(QFile::remove(cue_filename));
  ScanDirectoryToCollection(temp_dir.path());

  const QStringList songs = AvailableSongs();
  ASSERT_EQ(2, songs.count());
  for (const QString &song : songs) {
    EXPECT_TRUE(song.endsWith(u'|')) << song.toStdString();
  }

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// When the CUE sheet of the songs can't be read, but another CUE sheet has songs for the media file, that's used instead of the song for the whole media file.
TEST_F(CollectionWatcherTest, UnreadableCueSheetWithReplacementUsesReplacement) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  const QString replacement_cue_filename = temp_dir.filePath(u"Replacement.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());

  QByteArray cue;
  cue += "FILE \"CD1.mp3\" MP3\n";
  cue += "  TRACK 01 AUDIO\n";
  cue += "    TITLE \"Replacement\"\n";
  cue += "    INDEX 01 00:00:00\n";
  WriteFile(replacement_cue_filename, cue);
  if (HasFatalFailure()) return;
  if (!MakeUnreadable(cue_filename)) GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";

  ScanDirectoryToCollection(temp_dir.path());
  const QStringList songs = AvailableSongs();
  MakeReadable(cue_filename);

  // CD1 uses the replacement CUE sheet, CD2 uses the song for the whole media file.
  ASSERT_EQ(2, songs.count());
  EXPECT_TRUE(songs.contains(u"Replacement|"_s + replacement_cue_filename)) << songs.join(u", "_s).toStdString();

}

// Regression test: a CUE sheet without tracks for a media file used to claim it, so the tracks of another CUE sheet for the media file were not used.
TEST_F(CollectionWatcherTest, CueSheetWithoutTracksDoesNotClaimMediaFile) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  // Sorted before Album.cue.
  WriteFile(temp_dir.filePath(u"0-empty.cue"_s), "FILE \"CD1.mp3\" MP3\n");
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename << u"Third|"_s + cue_filename, AvailableSongs());

}

// Regression test: while the CUE sheet can't be read, an added LRC file for the song for the whole media file used to be ignored.
TEST_F(CollectionWatcherTest, UnreadableCueSheetDetectsAddedLrcFile) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());
  if (!MakeUnreadable(cue_filename)) GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";
  ScanDirectoryToCollection(temp_dir.path());

  WriteFile(temp_dir.filePath(u"CD1.lrc"_s), "[00:00.00]Lyrics\n");
  if (HasFatalFailure()) return;
  ScanDirectoryToCollection(temp_dir.path());
  MakeReadable(cue_filename);

  bool found = false;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (!song.unavailable() && !song.has_cue() && song.url().toLocalFile().endsWith(u"/CD1.mp3"_s)) {
      found = true;
      EXPECT_NE(0, song.lrc_mtime());
    }
  }
  EXPECT_TRUE(found);

}

// Regression test: after a CUE sheet newer than the media file lost its tracks, the song for the whole media file was considered changed on every scan, since the mtime of the CUE sheet was still used.
TEST_F(CollectionWatcherTest, CueSheetWithoutTracksAnymoreIsNotRescanned) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(3, AvailableSongs().count());

  WriteFile(cue_filename, "TITLE \"Album\"\n");
  if (HasFatalFailure()) return;
  SetModificationTime(cue_filename, QDateTime::currentDateTime().addSecs(3600));
  if (HasFatalFailure()) return;
  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(2, AvailableSongs().count());

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: when the media files were restored without the CUE sheet, the unavailable CUE songs were restored instead of using the songs for the whole media files.
TEST_F(CollectionWatcherTest, MediaFilesRestoredWithoutCueSheetUseWholeFileSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QTemporaryDir moved_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(moved_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  // The CUE songs have the mtime of the media files then, so the restored media files are not considered changed.
  SetModificationTime(cue_filename, QFileInfo(temp_dir.filePath(u"CD1.mp3"_s)).lastModified().addSecs(-3600));
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(3, AvailableSongs().count());

  const QStringList filenames = QStringList() << u"CD1.mp3"_s << u"CD2.mp3"_s << u"Album.cue"_s;
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::rename(temp_dir.filePath(filename), moved_dir.filePath(filename)));
  }
  ScanDirectoryToCollection(temp_dir.path());
  int unavailable = 0;
  ASSERT_EQ(0, AvailableSongs(&unavailable).count());
  if (unavailable == 0) GTEST_SKIP() << "Unavailable songs are deleted";

  // Restore the media files without the CUE sheet.
  ASSERT_TRUE(QFile::rename(moved_dir.filePath(u"CD1.mp3"_s), temp_dir.filePath(u"CD1.mp3"_s)));
  ASSERT_TRUE(QFile::rename(moved_dir.filePath(u"CD2.mp3"_s), temp_dir.filePath(u"CD2.mp3"_s)));
  ScanDirectoryToCollection(temp_dir.path());

  const QStringList songs = AvailableSongs();
  ASSERT_EQ(2, songs.count());
  for (const QString &song : songs) {
    EXPECT_TRUE(song.endsWith(u'|')) << song.toStdString();
  }

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: when the song for the whole media file, used while the CUE sheet can't be read, could no longer be read, it was kept available.
TEST_F(CollectionWatcherTest, UnreadableCueSheetRetiresUnreadableWholeFileSong) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  const QString cd1_filename = temp_dir.filePath(u"CD1.mp3"_s);

  ScanDirectoryToCollection(temp_dir.path());
  if (!MakeUnreadable(cue_filename)) GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";
  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(2, AvailableSongs().count());

  // Change the media file so it's read again, and make it unreadable.
  SetModificationTime(cd1_filename, QDateTime::currentDateTime().addSecs(3600));
  if (HasFatalFailure()) return;
  ASSERT_TRUE(MakeUnreadable(cd1_filename));
  ScanDirectoryToCollection(temp_dir.path());
  MakeReadable(cd1_filename);
  MakeReadable(cue_filename);

  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (song.url().toLocalFile() == cd1_filename) {
      EXPECT_TRUE(song.unavailable()) << song.title().toStdString() << " " << song.cue_path().toStdString();
    }
  }
  EXPECT_EQ(1, AvailableSongs().count());

}

// Regression test: after switching to another CUE sheet while the CUE sheet couldn't be read, and back when it could be read again, only some of the songs of the CUE sheet were restored, together with the song of the other CUE sheet.
TEST_F(CollectionWatcherTest, CueSheetReadableAgainAfterReplacementRestoresAllSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  const QString replacement_cue_filename = temp_dir.filePath(u"Replacement.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());
  const QStringList album_songs = QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename << u"Third|"_s + cue_filename;
  ASSERT_EQ(album_songs, AvailableSongs());
  QList<int> album_song_ids;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) album_song_ids << song.id();
  std::sort(album_song_ids.begin(), album_song_ids.end());

  // Album.cue can't be read, CD1 uses Replacement.cue.
  QByteArray cue;
  cue += "FILE \"CD1.mp3\" MP3\n";
  cue += "  TRACK 01 AUDIO\n";
  cue += "    TITLE \"Replacement\"\n";
  cue += "    INDEX 01 00:00:00\n";
  WriteFile(replacement_cue_filename, cue);
  if (HasFatalFailure()) return;
  if (!MakeUnreadable(cue_filename)) GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";
  ScanDirectoryToCollection(temp_dir.path());
  MakeReadable(cue_filename);
  int unavailable = 0;
  const QStringList songs_while_unreadable = AvailableSongs(&unavailable);
  ASSERT_TRUE(songs_while_unreadable.contains(u"Replacement|"_s + replacement_cue_filename)) << songs_while_unreadable.join(u", "_s).toStdString();

  // Album.cue can be read again, and is used before Replacement.cue since it's sorted first.
  ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(album_songs, AvailableSongs(&unavailable));

  // The songs keep their IDs, when unavailable songs are kept.
  if (unavailable > 0) {
    QList<int> restored_ids;
    const SongList all_songs = backend_->GetAllSongs();
    for (const Song &song : all_songs) {
      if (!song.unavailable()) restored_ids << song.id();
    }
    std::sort(restored_ids.begin(), restored_ids.end());
    EXPECT_EQ(album_song_ids, restored_ids);
  }

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: a CUE sheet named after the media file with an uppercase suffix was not preferred over another CUE sheet sorted before it.
TEST_F(CollectionWatcherTest, CueSheetNamedAfterMediaFileWithUppercaseSuffixIsPreferred) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"CD1.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"CD1.mp3"_s));
  WriteFile(temp_dir.filePath(u"0-album.cue"_s), "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Other\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  const QString named_cue_filename = temp_dir.filePath(u"CD1.CUE"_s);
  WriteFile(named_cue_filename, "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Named\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"Named|"_s + named_cue_filename, AvailableSongs());

}

// Regression test: when the media files were restored with a renamed CUE sheet, the unavailable CUE songs were not reused, so the songs were added again without their statistics.
TEST_F(CollectionWatcherTest, MediaFilesRestoredWithRenamedCueSheetReuseSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QTemporaryDir moved_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(moved_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(3, AvailableSongs().count());
  QList<int> song_ids;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) song_ids << song.id();
  std::sort(song_ids.begin(), song_ids.end());

  const QStringList filenames = QStringList() << u"CD1.mp3"_s << u"CD2.mp3"_s << u"Album.cue"_s;
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::rename(temp_dir.filePath(filename), moved_dir.filePath(filename)));
  }
  ScanDirectoryToCollection(temp_dir.path());
  int unavailable = 0;
  ASSERT_EQ(0, AvailableSongs(&unavailable).count());
  if (unavailable == 0) GTEST_SKIP() << "Unavailable songs are deleted";

  // Restore the media files with the CUE sheet renamed.
  ASSERT_TRUE(QFile::rename(moved_dir.filePath(u"CD1.mp3"_s), temp_dir.filePath(u"CD1.mp3"_s)));
  ASSERT_TRUE(QFile::rename(moved_dir.filePath(u"CD2.mp3"_s), temp_dir.filePath(u"CD2.mp3"_s)));
  const QString renamed_cue_filename = temp_dir.filePath(u"Renamed.cue"_s);
  ASSERT_TRUE(QFile::rename(moved_dir.filePath(u"Album.cue"_s), renamed_cue_filename));
  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"First|"_s + renamed_cue_filename << u"Second|"_s + renamed_cue_filename << u"Third|"_s + renamed_cue_filename, AvailableSongs(&unavailable));
  EXPECT_EQ(0, unavailable);
  QList<int> restored_ids;
  const SongList restored_songs = backend_->GetAllSongs();
  for (const Song &song : restored_songs) restored_ids << song.id();
  std::sort(restored_ids.begin(), restored_ids.end());
  EXPECT_EQ(song_ids, restored_ids);

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: a CUE sheet named after the media file with a different Unicode normalization form was not preferred over another CUE sheet sorted before it.
TEST_F(CollectionWatcherTest, CueSheetNamedAfterMediaFileWithOtherNormalizationIsPreferred) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString media_name = u"Caf\u00e9.mp3"_s;
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(media_name)));
  MakeReadable(temp_dir.filePath(media_name));
  const QByteArray file_line = "FILE \"" + media_name.toUtf8() + "\" MP3\n";
  WriteFile(temp_dir.filePath(u"0-album.cue"_s), file_line + "  TRACK 01 AUDIO\n    TITLE \"Other\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  // The CUE sheet is named in the decomposed form.
  const QString named_cue_filename = temp_dir.filePath(QString(media_name + u".cue"_s).normalized(QString::NormalizationForm_D));
  WriteFile(named_cue_filename, file_line + "  TRACK 01 AUDIO\n    TITLE \"Named\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  if (QDir(temp_dir.path()).entryList(QStringList() << u"*.cue"_s, QDir::Files).count() != 2) GTEST_SKIP() << "The filesystem normalizes the filenames";
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());

  const QStringList songs = AvailableSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_TRUE(songs.first().startsWith(u"Named|"_s)) << songs.first().toStdString();

}

// Regression test: when the media files were restored unchanged after a replacement CUE sheet was used for some of the songs, only the songs kept for the CUE sheet were restored, not all songs of the CUE sheet.
TEST_F(CollectionWatcherTest, MediaFilesRestoredAfterReplacementRestoreAllCueSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QTemporaryDir moved_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(moved_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  const QString replacement_cue_filename = temp_dir.filePath(u"Replacement.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());
  const QStringList album_songs = QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename << u"Third|"_s + cue_filename;
  ASSERT_EQ(album_songs, AvailableSongs());
  QList<int> song_ids;
  int first_song_id = -1;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    song_ids << song.id();
    if (song.title() == u"First"_s) first_song_id = song.id();
  }
  std::sort(song_ids.begin(), song_ids.end());
  ASSERT_NE(-1, first_song_id);
  backend_->IncrementPlayCount(first_song_id);

  // Album.cue can't be read, CD1 uses Replacement.cue, which reuses the first song of Album.cue.
  WriteFile(replacement_cue_filename, "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Replacement\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  if (!MakeUnreadable(cue_filename)) GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";
  ScanDirectoryToCollection(temp_dir.path());

  // The media files are removed.
  const QStringList filenames = QStringList() << u"CD1.mp3"_s << u"CD2.mp3"_s;
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::rename(temp_dir.filePath(filename), moved_dir.filePath(filename)));
  }
  ScanDirectoryToCollection(temp_dir.path());
  MakeReadable(cue_filename);
  int unavailable = 0;
  ASSERT_EQ(0, AvailableSongs(&unavailable).count());
  if (unavailable == 0) GTEST_SKIP() << "Unavailable songs are deleted";

  // The media files are restored unchanged, Album.cue can be read again, and Replacement.cue is removed.
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::rename(moved_dir.filePath(filename), temp_dir.filePath(filename)));
  }
  ASSERT_TRUE(QFile::remove(replacement_cue_filename));
  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(album_songs, AvailableSongs());

  // The songs keep their IDs and statistics.
  QList<int> restored_ids;
  const SongList restored_songs = backend_->GetAllSongs();
  for (const Song &song : restored_songs) {
    if (song.unavailable()) continue;
    restored_ids << song.id();
    if (song.title() == u"First"_s) {
      EXPECT_EQ(first_song_id, song.id());
      EXPECT_EQ(1, song.playcount());
    }
  }
  std::sort(restored_ids.begin(), restored_ids.end());
  EXPECT_EQ(song_ids, restored_ids);

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: when the CUE sheet was renamed to another Unicode normalization form, the old path was kept, since the normalized paths were compared.
TEST_F(CollectionWatcherTest, CueSheetRenamedToOtherNormalizationStoresNewPath) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  const QString composed_cue_filename = temp_dir.filePath(u"Caf\u00e9.cue"_s);
  const QString decomposed_cue_filename = temp_dir.filePath(QString(u"Caf\u00e9.cue"_s).normalized(QString::NormalizationForm_D));
  ASSERT_TRUE(QFile::rename(temp_dir.filePath(u"Album.cue"_s), composed_cue_filename));
  // The media files are newer than the CUE sheet, so the songs have the mtime of the media files.
  SetModificationTime(composed_cue_filename, QFileInfo(temp_dir.filePath(u"CD1.mp3"_s)).lastModified().addSecs(-3600));
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(QStringList() << u"First|"_s + composed_cue_filename << u"Second|"_s + composed_cue_filename << u"Third|"_s + composed_cue_filename, AvailableSongs());

  // On filesystems which don't distinguish Unicode normalization forms, the decomposed name refers to the same file.
  if (QFile::exists(decomposed_cue_filename)) GTEST_SKIP() << "The filesystem normalizes the filenames";
  ASSERT_TRUE(QFile::rename(composed_cue_filename, decomposed_cue_filename));
  if (QFile::exists(composed_cue_filename)) GTEST_SKIP() << "The filesystem normalizes the filenames";
  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"First|"_s + decomposed_cue_filename << u"Second|"_s + decomposed_cue_filename << u"Third|"_s + decomposed_cue_filename, AvailableSongs());

}

// Regression test: on case-insensitive filesystems, a CUE sheet named after the media file in another case was not preferred over another CUE sheet sorted before it.
// On case-sensitive filesystems the names are different, so the CUE sheet sorted first is used.
TEST_F(CollectionWatcherTest, CueSheetNamedAfterMediaFileInOtherCase) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"CD1.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"CD1.mp3"_s));
  const QString other_cue_filename = temp_dir.filePath(u"0-album.cue"_s);
  WriteFile(other_cue_filename, "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Other\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  const QString named_cue_filename = temp_dir.filePath(u"cd1.cue"_s);
  WriteFile(named_cue_filename, "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Named\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  const bool case_insensitive = QFile::exists(temp_dir.filePath(u"CD1.cue"_s));
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());

  const QStringList songs = AvailableSongs();
  ASSERT_EQ(1, songs.count());
  if (case_insensitive) {
    EXPECT_TRUE(songs.first().startsWith(u"Named|"_s)) << songs.first().toStdString();
  }
  else {
    EXPECT_EQ(u"Other|"_s + other_cue_filename, songs.first());
  }

}

// Regression test: on case-insensitive filesystems, a CUE sheet with a FILE line in another case than the media file was not associated with it.
// On case-sensitive filesystems, the FILE line refers to another file, which doesn't exist.
TEST_F(CollectionWatcherTest, CueSheetFileLineInOtherCase) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString media_filename = temp_dir.filePath(u"CD1.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, media_filename));
  MakeReadable(media_filename);
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  WriteFile(cue_filename, "FILE \"cd1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"First\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:01:00\n");
  if (HasFatalFailure()) return;
  const bool case_insensitive = QFile::exists(temp_dir.filePath(u"cd1.mp3"_s));
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());

  const QStringList songs = AvailableSongs();
  if (case_insensitive) {
    EXPECT_EQ(QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename, songs);
    // The songs have the name of the media file on disk.
    const SongList all_songs = backend_->GetAllSongs();
    for (const Song &song : all_songs) {
      EXPECT_EQ(QUrl::fromLocalFile(media_filename), song.url());
    }
    const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
    EXPECT_EQ(0, unchanged_scan.new_or_updated);
    EXPECT_EQ(0, unchanged_scan.deleted);
    EXPECT_EQ(0, unchanged_scan.unavailable);
    EXPECT_EQ(0, unchanged_scan.touched);
    EXPECT_EQ(0, unchanged_scan.readded);
  }
  else {
    ASSERT_EQ(1, songs.count());
    EXPECT_TRUE(songs.first().endsWith(u'|')) << songs.first().toStdString();
  }

}

// Regression test: when the CUE sheet was renamed while it couldn't be read, only the song for the whole media file was reused, so the other CUE songs were added again without their statistics.
TEST_F(CollectionWatcherTest, CueSheetRenamedWhileUnreadableReusesSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  const QString renamed_cue_filename = temp_dir.filePath(u"Renamed.cue"_s);

  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(3, AvailableSongs().count());
  QList<int> song_ids;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) song_ids << song.id();
  std::sort(song_ids.begin(), song_ids.end());

  if (!MakeUnreadable(cue_filename)) GTEST_SKIP() << "The CUE sheet can still be read, the test is probably running as root";
  ScanDirectoryToCollection(temp_dir.path());
  int unavailable = 0;
  const QStringList songs_while_unreadable = AvailableSongs(&unavailable);
  if (unavailable == 0) {
    MakeReadable(cue_filename);
    GTEST_SKIP() << "Unavailable songs are deleted";
  }
  ASSERT_EQ(2, songs_while_unreadable.count());

  ASSERT_TRUE(QFile::rename(cue_filename, renamed_cue_filename));
  MakeReadable(renamed_cue_filename);
  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"First|"_s + renamed_cue_filename << u"Second|"_s + renamed_cue_filename << u"Third|"_s + renamed_cue_filename, AvailableSongs());
  QList<int> restored_ids;
  const SongList all_songs = backend_->GetAllSongs();
  for (const Song &song : all_songs) {
    if (!song.unavailable()) restored_ids << song.id();
  }
  std::sort(restored_ids.begin(), restored_ids.end());
  EXPECT_EQ(song_ids, restored_ids);

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: two CUE sheets whose names only differ in Unicode normalization form were treated as the same CUE sheet, so the songs of one were used for the media file of the other.
TEST_F(CollectionWatcherTest, CueSheetsWithNamesInDifferentNormalizationFormsAreDifferent) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  for (const QString &filename : QStringList{u"CD1.mp3"_s, u"CD2.mp3"_s}) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(filename)));
    MakeReadable(temp_dir.filePath(filename));
  }
  const QString composed_cue_filename = temp_dir.filePath(u"Caf\u00e9.cue"_s);
  const QString decomposed_cue_filename = temp_dir.filePath(QString(u"Caf\u00e9.cue"_s).normalized(QString::NormalizationForm_D));
  WriteFile(composed_cue_filename, "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Composed\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  if (QFile::exists(decomposed_cue_filename)) GTEST_SKIP() << "The filesystem normalizes the filenames";
  WriteFile(decomposed_cue_filename, "FILE \"CD2.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Decomposed\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());

  QStringList expected_songs = QStringList() << u"Composed|"_s + composed_cue_filename << u"Decomposed|"_s + decomposed_cue_filename;
  expected_songs.sort();
  EXPECT_EQ(expected_songs, AvailableSongs());

}

// Regression test: two media files whose names only differ in Unicode normalization form were treated as the same media file, so the CUE songs of one were also added for the other.
TEST_F(CollectionWatcherTest, MediaFilesWithNamesInDifferentNormalizationFormsAreDifferent) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString composed_media_name = u"Caf\u00e9.mp3"_s;
  const QString decomposed_media_name = composed_media_name.normalized(QString::NormalizationForm_D);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(composed_media_name)));
  MakeReadable(temp_dir.filePath(composed_media_name));
  if (QFile::exists(temp_dir.filePath(decomposed_media_name))) GTEST_SKIP() << "The filesystem normalizes the filenames";
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(decomposed_media_name)));
  MakeReadable(temp_dir.filePath(decomposed_media_name));
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  WriteFile(cue_filename, "FILE \"" + composed_media_name.toUtf8() + "\" MP3\n  TRACK 01 AUDIO\n    TITLE \"First\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:01:00\n");
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());

  int cue_songs = 0;
  int file_songs = 0;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (song.has_cue()) {
      ++cue_songs;
      EXPECT_EQ(QUrl::fromLocalFile(temp_dir.filePath(composed_media_name)), song.url());
    }
    else {
      ++file_songs;
      EXPECT_EQ(QUrl::fromLocalFile(temp_dir.filePath(decomposed_media_name)), song.url());
    }
  }
  EXPECT_EQ(2, cue_songs);
  EXPECT_EQ(1, file_songs);

  // Scanning again doesn't mix the songs of the two media files.
  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);
  EXPECT_EQ(3, AvailableSongs().count());

}

// Regression test: on case-sensitive filesystems, another CUE sheet named after the media file in another case made a CUE sheet in another case preferred.
TEST_F(CollectionWatcherTest, CueSheetInOtherCaseIsNotPreferredBecauseOfAnotherFile) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"CD1.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"CD1.mp3"_s));
  const QString other_cue_filename = temp_dir.filePath(u"0-album.cue"_s);
  WriteFile(other_cue_filename, "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Other\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  WriteFile(temp_dir.filePath(u"cd1.cue"_s), "FILE \"CD1.mp3\" MP3\n  TRACK 01 AUDIO\n    TITLE \"Lowercase\"\n    INDEX 01 00:00:00\n");
  if (HasFatalFailure()) return;
  if (QFile::exists(temp_dir.filePath(u"CD1.cue"_s))) GTEST_SKIP() << "The filesystem is case-insensitive";
  // A separate CUE sheet named after the media file, without tracks.
  WriteFile(temp_dir.filePath(u"CD1.cue"_s), "TITLE \"Empty\"\n");
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"Other|"_s + other_cue_filename, AvailableSongs());

}

// When a CUE sheet is added, the CUE songs are added as new songs, the song for the whole media file is not used for them, and is marked unavailable or deleted.
TEST_F(CollectionWatcherTest, CueSheetAddedAddsCueSongsAsNewSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  QFile cue_file(cue_filename);
  ASSERT_TRUE(cue_file.open(QIODevice::ReadOnly));
  const QByteArray cue = cue_file.readAll();
  cue_file.close();
  ASSERT_TRUE(QFile::remove(cue_filename));
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  QSet<int> file_song_ids;
  const SongList file_songs = backend_->GetAllSongs();
  ASSERT_EQ(2, file_songs.count());
  for (const Song &song : file_songs) {
    ASSERT_FALSE(song.has_cue());
    file_song_ids.insert(song.id());
    backend_->IncrementPlayCount(song.id());
  }

  // An album cover in the directory, added before the CUE sheet, so the songs for the whole media files are not rescanned for it first.
  const QString cover_filename = temp_dir.filePath(u"cover.png"_s);
  QImage cover(16, 16, QImage::Format_RGB32);
  cover.fill(Qt::red);
  ASSERT_TRUE(cover.save(cover_filename, "PNG"));

  WriteFile(cue_filename, cue);
  if (HasFatalFailure()) return;
  ScanDirectoryToCollection(temp_dir.path());

  EXPECT_EQ(QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename << u"Third|"_s + cue_filename, AvailableSongs());
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (song.has_cue()) {
      EXPECT_FALSE(file_song_ids.contains(song.id())) << song.title().toStdString();
      EXPECT_EQ(0, song.playcount()) << song.title().toStdString();
      // The new CUE songs have the album cover of the directory.
      EXPECT_EQ(QUrl::fromLocalFile(cover_filename), song.art_automatic()) << song.title().toStdString();
      EXPECT_NE(0, song.art_automatic_mtime()) << song.title().toStdString();
    }
    else {
      EXPECT_TRUE(song.unavailable());
      EXPECT_EQ(1, song.playcount());
    }
  }

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// When a CUE sheet is deleted, the media file is added as a new song, the CUE songs are not used for it, and are marked unavailable or deleted.
TEST_F(CollectionWatcherTest, CueSheetDeletedAddsMediaFileAsNewSong) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  CreateAlbumWithCueSheet(temp_dir);
  if (HasFatalFailure()) return;
  const QString cue_filename = temp_dir.filePath(u"Album.cue"_s);
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  QSet<int> cue_song_ids;
  const SongList cue_songs = backend_->GetAllSongs();
  ASSERT_EQ(3, cue_songs.count());
  for (const Song &song : cue_songs) {
    ASSERT_TRUE(song.has_cue());
    cue_song_ids.insert(song.id());
    backend_->IncrementPlayCount(song.id());
  }

  ASSERT_TRUE(QFile::remove(cue_filename));
  ScanDirectoryToCollection(temp_dir.path());

  const QStringList available_songs = AvailableSongs();
  ASSERT_EQ(2, available_songs.count());
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (song.has_cue()) {
      EXPECT_TRUE(song.unavailable()) << song.title().toStdString();
      EXPECT_EQ(1, song.playcount()) << song.title().toStdString();
    }
    else {
      EXPECT_FALSE(song.unavailable());
      EXPECT_FALSE(cue_song_ids.contains(song.id()));
      EXPECT_EQ(0, song.playcount());
    }
  }

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: on filesystems which don't distinguish the case or Unicode normalization form, an absolute FILE line with a directory in another spelling was not associated with the media file.
TEST_F(CollectionWatcherTest, CueSheetAbsoluteFileLineWithDirectoryInOtherSpelling) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString directory_name = u"Caf\u00e9"_s;
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(directory_name));
  const QString album_path = temp_dir.filePath(directory_name);
  // The directory in the FILE line in decomposed form and uppercase.
  const QString other_album_path = temp_dir.filePath(directory_name.normalized(QString::NormalizationForm_D).toUpper());
  if (!QFileInfo::exists(other_album_path)) GTEST_SKIP() << "The filesystem distinguishes the case and Unicode normalization form";

  const QString media_filename = album_path + u"/CD1.mp3"_s;
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, media_filename));
  MakeReadable(media_filename);
  const QString cue_filename = album_path + u"/Album.cue"_s;
  WriteFile(cue_filename, "FILE \"" + (other_album_path + u"/CD1.mp3"_s).toUtf8() + "\" MP3\n  TRACK 01 AUDIO\n    TITLE \"First\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Second\"\n    INDEX 01 00:01:00\n");
  if (HasFatalFailure()) return;
  backend_->AddDirectory(album_path);

  ScanDirectoryToCollection(album_path);

  EXPECT_EQ(QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename, AvailableSongs());
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    EXPECT_EQ(QUrl::fromLocalFile(media_filename), song.url());
  }

  const ScanResult unchanged_scan = ScanDirectoryToCollection(album_path);
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: after deleting one of two media files whose names only differ in Unicode normalization form, its songs were used for the other media file, and were never marked unavailable or deleted.
TEST_F(CollectionWatcherTest, DeletedMediaFileWithNameInOtherNormalizationFormIsDeleted) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString composed_filename = temp_dir.filePath(u"Caf\u00e9.mp3"_s);
  const QString decomposed_filename = temp_dir.filePath(QString(u"Caf\u00e9.mp3"_s).normalized(QString::NormalizationForm_D));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, composed_filename));
  MakeReadable(composed_filename);
  if (QFile::exists(decomposed_filename)) GTEST_SKIP() << "The filesystem normalizes the filenames";
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, decomposed_filename));
  MakeReadable(decomposed_filename);
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(2, AvailableSongs().count());

  ASSERT_TRUE(QFile::remove(decomposed_filename));
  ScanDirectoryToCollection(temp_dir.path());

  const SongList songs = backend_->GetAllSongs();
  int available = 0;
  for (const Song &song : songs) {
    if (song.unavailable()) {
      EXPECT_EQ(QUrl::fromLocalFile(decomposed_filename), song.url());
    }
    else {
      ++available;
      EXPECT_EQ(QUrl::fromLocalFile(composed_filename), song.url());
    }
  }
  EXPECT_EQ(1, available);

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: on case-insensitive filesystems, a collection directory added with another case than on disk lost its CUE songs, since the media files of the CUE sheets used the spelling on disk.
TEST_F(CollectionWatcherTest, CollectionDirectoryInOtherCaseUsesCueSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"Album"_s));
  const QString other_case_path = temp_dir.filePath(u"album"_s);
  if (!QFileInfo::exists(other_case_path)) GTEST_SKIP() << "The filesystem is case-sensitive";

  QTemporaryDir album_dir(temp_dir.filePath(u"Album/XXXXXX"_s));
  ASSERT_TRUE(album_dir.isValid());
  CreateAlbumWithCueSheet(album_dir);
  if (HasFatalFailure()) return;
  // The collection directory with the other case.
  const QString collection_path = other_case_path + u'/' + QFileInfo(album_dir.path()).fileName();
  backend_->AddDirectory(collection_path);

  ScanDirectoryToCollection(collection_path);

  const QString cue_filename = collection_path + u"/Album.cue"_s;
  EXPECT_EQ(QStringList() << u"First|"_s + cue_filename << u"Second|"_s + cue_filename << u"Third|"_s + cue_filename, AvailableSongs());
  // The songs have the spelling of the collection directory, like the media files scanned.
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    EXPECT_TRUE(song.url().toLocalFile().startsWith(collection_path + u'/')) << song.url().toLocalFile().toStdString();
  }

  const ScanResult unchanged_scan = ScanDirectoryToCollection(collection_path);
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);

}

// Regression test: the songs of two directories whose names only differ in Unicode normalization form were mixed, so the song of the other directory was marked unavailable or deleted.
TEST_F(CollectionWatcherTest, DirectoriesWithNamesInDifferentNormalizationFormsAreDifferent) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString composed_name = u"Caf\u00e9"_s;
  const QString decomposed_name = composed_name.normalized(QString::NormalizationForm_D);
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(composed_name));
  if (QFileInfo::exists(temp_dir.filePath(decomposed_name))) GTEST_SKIP() << "The filesystem normalizes the filenames";
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(decomposed_name));
  for (const QString &directory_name : QStringList{composed_name, decomposed_name}) {
    const QString filename = temp_dir.filePath(directory_name + u"/track.mp3"_s);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    MakeReadable(filename);
  }
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(2, AvailableSongs().count());

  const ScanResult unchanged_scan = ScanDirectoryToCollection(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.deleted);
  EXPECT_EQ(0, unchanged_scan.unavailable);
  EXPECT_EQ(0, unchanged_scan.touched);
  EXPECT_EQ(0, unchanged_scan.readded);
  EXPECT_EQ(2, AvailableSongs().count());

}

// Regression test: on filesystems which don't distinguish the Unicode normalization form, the songs of a directory scanned with a parent directory in another normalization form were not used, so they were added again.
TEST_F(CollectionWatcherTest, DirectoryWithParentInOtherNormalizationFormKeepsSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString composed_name = u"Caf\u00e9"_s;
  const QString decomposed_name = composed_name.normalized(QString::NormalizationForm_D);
  ASSERT_TRUE(QDir(temp_dir.path()).mkpath(composed_name + u"/Album"_s));
  const QString composed_path = temp_dir.filePath(composed_name + u"/Album"_s);
  const QString decomposed_path = temp_dir.filePath(decomposed_name + u"/Album"_s);
  if (!QFileInfo::exists(decomposed_path)) GTEST_SKIP() << "The filesystem distinguishes the Unicode normalization form";
  const QString filename = composed_path + u"/track.mp3"_s;
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  MakeReadable(filename);
  backend_->AddDirectory(composed_path);

  ScanDirectoryToCollection(composed_path);
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  const int song_id = songs.first().id();

  // The same directory, with the parent directory in the decomposed form.
  const ScanResult scan = ScanDirectoryToCollection(decomposed_path);
  EXPECT_EQ(0, scan.new_or_updated);
  EXPECT_EQ(0, scan.deleted);
  EXPECT_EQ(0, scan.unavailable);

  const SongList songs_after_scan = backend_->GetAllSongs();
  ASSERT_EQ(1, songs_after_scan.count());
  EXPECT_EQ(song_id, songs_after_scan.first().id());
  EXPECT_FALSE(songs_after_scan.first().unavailable());

}

#ifdef HAVE_EBUR128
// The loudness of a song is of its audio, it's not analysed again when only the tags are read again, like in a full rescan.
// The first scan is without the analysis, and the measures are set in the collection, so a full rescan with the analysis enabled only keeps them.
// The analysis can't run in the main thread, the collection runs the watcher in its own thread, so the test would also stop at the assertion if the file was analysed again.
TEST_F(CollectionWatcherTest, FullRescanKeepsLoudnessOfUnchangedMediaFile) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"track.wav"_s);
  WriteWavFile(filename, 1, 3);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path());
  SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  Song song = songs.first();
  song.set_ebur128_integrated_loudness_lufs(-20.5);
  song.set_ebur128_loudness_range_lu(4.5);
  backend_->AddOrUpdateSongs(SongList() << song);

  const ScopedCollectionSetting loudness_analysis(CollectionSettings::kSongENUR128LoudnessAnalysis, true);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  QSignalSpy spy_touched(&watcher, &CollectionWatcher::SongsMTimeUpdated);
  CollectionWatcherTestAccess::FullScan(watcher);

  // The full rescan read the tags again, and found the song unchanged, with the same loudness.
  ASSERT_EQ(1, spy_touched.count());
  songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(std::optional<double>(-20.5), songs.first().ebur128_integrated_loudness_lufs());
  EXPECT_EQ(std::optional<double>(4.5), songs.first().ebur128_loudness_range_lu());

}
#endif  // HAVE_EBUR128

// The loudness and the fingerprint are kept only for the same audio, the media file changed when its mtime or its size changed, and a CUE song when its part of the media file changed.
TEST_F(CollectionWatcherTest, SameAudioIsTheUnchangedMediaFileOrPartOfIt) {

  Song collection_song(Song::Source::Collection);
  collection_song.set_valid(true);
  collection_song.set_mtime(1000);
  collection_song.set_filesize(5000);
  collection_song.set_beginning_nanosec(0);
  collection_song.set_end_nanosec(3 * kNsecPerSec);

  Song song(collection_song);
  EXPECT_TRUE(CollectionWatcherTestAccess::HasSameAudio(song, collection_song));
  EXPECT_FALSE(CollectionWatcherTestAccess::HasSameAudio(song, Song()));

  song.set_mtime(1001);
  EXPECT_FALSE(CollectionWatcherTestAccess::HasSameAudio(song, collection_song));
  song.set_mtime(1000);
  song.set_filesize(5001);
  EXPECT_FALSE(CollectionWatcherTestAccess::HasSameAudio(song, collection_song));
  song.set_filesize(5000);

  // The length of a song for the whole media file can change with a newer tag reader, its audio is the same.
  song.set_end_nanosec(3 * kNsecPerSec + 1);
  EXPECT_TRUE(CollectionWatcherTestAccess::HasSameAudio(song, collection_song));

  // A CUE song is the same audio when it's the same part of the media file.
  collection_song.set_cue_path(u"/music/album.cue"_s);
  song.set_cue_path(u"/music/album.cue"_s);
  song.set_end_nanosec(3 * kNsecPerSec);
  EXPECT_TRUE(CollectionWatcherTestAccess::HasSameAudio(song, collection_song));
  song.set_end_nanosec(2 * kNsecPerSec);
  EXPECT_FALSE(CollectionWatcherTestAccess::HasSameAudio(song, collection_song));
  song.set_end_nanosec(3 * kNsecPerSec);
  song.set_beginning_nanosec(kNsecPerSec);
  EXPECT_FALSE(CollectionWatcherTestAccess::HasSameAudio(song, collection_song));

}

#ifdef HAVE_SONGTRACKING
// Like the loudness, the fingerprint is not made again when only the tags are read again, but when the media file changed.
TEST_F(CollectionWatcherTest, FullRescanKeepsFingerprintOfUnchangedMediaFile) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"track.wav"_s);
  WriteWavFile(filename, 1);
  if (HasFatalFailure()) return;
  SetModificationTime(filename, QDateTime::currentDateTime().addSecs(-60));
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  const ScopedCollectionSetting song_tracking(CollectionSettings::kSongTracking, true);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  if (songs.first().fingerprint().isEmpty() || songs.first().fingerprint() == u"NONE"_s) GTEST_SKIP() << "No fingerprint for the test media file";

  // A fingerprint which Chromaprint doesn't make, so it's seen whether the fingerprint was made again.
  Song song = songs.first();
  song.set_fingerprint(u"Fingerprint stored before"_s);
  backend_->AddOrUpdateSongs(SongList() << song);

  CollectionWatcherTestAccess::FullScan(watcher);
  songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(u"Fingerprint stored before"_s, songs.first().fingerprint());

  // A changed media file of the same size gets a new fingerprint.
  WriteWavFile(filename, 2);
  if (HasFatalFailure()) return;
  SetModificationTime(filename, QDateTime::currentDateTime().addSecs(-30));
  if (HasFatalFailure()) return;
  CollectionWatcherTestAccess::FullScan(watcher);
  songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_NE(u"Fingerprint stored before"_s, songs.first().fingerprint());
  EXPECT_FALSE(songs.first().fingerprint().isEmpty());

}
#endif  // HAVE_SONGTRACKING

// A media file moved to another directory in the collection is found by fingerprint, and keeps its song, also when the old directory is scanned in the same transaction.
TEST_F(CollectionWatcherTest, MediaFileMovedToAnotherDirectoryIsFoundByFingerprint) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  // One media file is moved to a directory scanned after the old directory, and one to a directory scanned before the old directory.
  for (const QStringList &directory_names : QList<QStringList>{{u"A"_s, u"B"_s}, {u"D"_s, u"C"_s}}) {
    const QString old_directory = temp_dir.filePath(directory_names.at(0));
    const QString new_directory = temp_dir.filePath(directory_names.at(1));
    ASSERT_TRUE(QDir().mkpath(old_directory));
    ASSERT_TRUE(QDir().mkpath(new_directory));
  }
  const QString old_filename = temp_dir.filePath(u"A/track.wav"_s);
  const QString old_filename2 = temp_dir.filePath(u"D/track2.wav"_s);
  WriteWavFile(old_filename, 1);
  if (HasFatalFailure()) return;
  WriteWavFile(old_filename2, 2);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path(), true);
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(2, songs.count());
  for (const Song &song : songs) {
    if (song.fingerprint().isEmpty() || song.fingerprint() == u"NONE"_s) GTEST_SKIP() << "No fingerprint for the test media file";
  }
  // The song ID of each media file, so each moved media file is checked against its own song.
  QHash<QString, int> song_ids;
  for (const Song &song : songs) song_ids.insert(song.url().toLocalFile(), song.id());
  ASSERT_TRUE(song_ids.contains(old_filename));
  ASSERT_TRUE(song_ids.contains(old_filename2));

  // Move the media files, from A to B, which is scanned after A, and from D to C, which is scanned before D.
  // The directories are scanned in this order in one transaction, the order of the directories found when scanning the whole directory isn't defined.
  const QString new_filename = temp_dir.filePath(u"B/track.wav"_s);
  const QString new_filename2 = temp_dir.filePath(u"C/track2.wav"_s);
  ASSERT_TRUE(QFile::rename(old_filename, new_filename));
  ASSERT_TRUE(QFile::rename(old_filename2, new_filename2));
  const QStringList subdirectories = QStringList() << temp_dir.filePath(u"A"_s) << temp_dir.filePath(u"B"_s) << temp_dir.filePath(u"C"_s) << temp_dir.filePath(u"D"_s);
  const ScanResult scan = ScanDirectoryToCollection(temp_dir.path(), true, subdirectories);
  EXPECT_EQ(0, scan.deleted);
  EXPECT_EQ(0, scan.unavailable);

  QHash<QString, int> moved_song_ids;
  const SongList moved_songs = backend_->GetAllSongs();
  ASSERT_EQ(2, moved_songs.count());
  for (const Song &song : moved_songs) {
    EXPECT_FALSE(song.unavailable()) << song.url().toLocalFile().toStdString();
    moved_song_ids.insert(song.url().toLocalFile(), song.id());
  }
  ASSERT_TRUE(moved_song_ids.contains(new_filename));
  ASSERT_TRUE(moved_song_ids.contains(new_filename2));
  EXPECT_EQ(song_ids.value(old_filename), moved_song_ids.value(new_filename));
  EXPECT_EQ(song_ids.value(old_filename2), moved_song_ids.value(new_filename2));

}

// Identical media files moved together, by renaming their directory, all keep their own song.
TEST_F(CollectionWatcherTest, IdenticalMediaFilesMovedTogetherKeepTheirSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"A"_s)));
  const QStringList names = QStringList() << u"four.wav"_s << u"one.wav"_s << u"three.wav"_s << u"two.wav"_s;
  for (const QString &name : names) {
    WriteWavFile(temp_dir.filePath(u"A/"_s + name), 1);
    if (HasFatalFailure()) return;
  }
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path(), true);
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(names.count(), songs.count());
  QHash<QString, int> song_ids;
  for (const Song &song : songs) {
    if (song.fingerprint().isEmpty() || song.fingerprint() == u"NONE"_s) GTEST_SKIP() << "No fingerprint for the test media file";
    song_ids.insert(song.url().fileName(), song.id());
  }

  ASSERT_TRUE(QDir().rename(temp_dir.filePath(u"A"_s), temp_dir.filePath(u"B"_s)));
  const ScanResult scan = ScanDirectoryToCollection(temp_dir.path(), true, QStringList() << temp_dir.filePath(u"A"_s) << temp_dir.filePath(u"B"_s));
  EXPECT_EQ(0, scan.deleted);
  EXPECT_EQ(0, scan.unavailable);

  const SongList moved_songs = backend_->GetAllSongs();
  ASSERT_EQ(names.count(), moved_songs.count());
  QHash<QString, int> moved_song_ids;
  for (const Song &song : moved_songs) {
    EXPECT_FALSE(song.unavailable()) << song.url().toLocalFile().toStdString();
    EXPECT_EQ(temp_dir.filePath(u"B/"_s + song.url().fileName()), song.url().toLocalFile());
    moved_song_ids.insert(song.url().fileName(), song.id());
  }
  EXPECT_EQ(song_ids, moved_song_ids);

}

// When a media file is moved and also copied, one of them keeps the song, and the other one is added as a new song.
TEST_F(CollectionWatcherTest, MediaFileMovedAndCopiedAddsBoth) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"A"_s)));
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"B"_s)));
  const QString old_filename = temp_dir.filePath(u"A/one.wav"_s);
  WriteWavFile(old_filename, 1);
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path(), true);
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  if (songs.first().fingerprint().isEmpty() || songs.first().fingerprint() == u"NONE"_s) GTEST_SKIP() << "No fingerprint for the test media file";

  ASSERT_TRUE(QFile::copy(old_filename, temp_dir.filePath(u"B/copy.wav"_s)));
  ASSERT_TRUE(QFile::rename(old_filename, temp_dir.filePath(u"B/one.wav"_s)));
  const ScanResult scan = ScanDirectoryToCollection(temp_dir.path(), true, QStringList() << temp_dir.filePath(u"A"_s) << temp_dir.filePath(u"B"_s));
  EXPECT_EQ(0, scan.deleted);
  EXPECT_EQ(0, scan.unavailable);

  const SongList songs_after_scan = backend_->GetAllSongs();
  ASSERT_EQ(2, songs_after_scan.count());
  QStringList filenames;
  bool song_kept = false;
  for (const Song &song : songs_after_scan) {
    EXPECT_FALSE(song.unavailable()) << song.url().toLocalFile().toStdString();
    filenames << song.url().fileName();
    if (song.id() == songs.first().id()) song_kept = true;
  }
  filenames.sort();
  EXPECT_EQ(QStringList() << u"copy.wav"_s << u"one.wav"_s, filenames);
  EXPECT_TRUE(song_kept);

}

// Identical media files with their own CUE sheets moved together keep the CUE songs of their own CUE sheet.
TEST_F(CollectionWatcherTest, IdenticalMediaFilesWithCueSheetsMovedTogetherKeepTheirSongs) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"A"_s)));
  const QStringList names = QStringList() << u"one"_s << u"two"_s;
  for (const QString &name : names) {
    WriteWavFile(temp_dir.filePath(u"A/"_s + name + u".wav"_s), 1);
    if (HasFatalFailure()) return;
    QByteArray cue;
    cue += "PERFORMER \"Artist\"\n";
    cue += "TITLE \"Album\"\n";
    cue += "FILE \"" + name.toUtf8() + ".wav\" WAVE\n";
    cue += "  TRACK 01 AUDIO\n";
    cue += "    TITLE \"" + name.toUtf8() + " first\"\n";
    cue += "    INDEX 01 00:00:00\n";
    cue += "  TRACK 02 AUDIO\n";
    cue += "    TITLE \"" + name.toUtf8() + " second\"\n";
    cue += "    INDEX 01 00:05:00\n";
    WriteFile(temp_dir.filePath(u"A/"_s + name + u".cue"_s), cue);
    if (HasFatalFailure()) return;
  }
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollection(temp_dir.path(), true);
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(4, songs.count());
  QHash<QString, int> song_ids;
  for (const Song &song : songs) {
    if (song.fingerprint().isEmpty() || song.fingerprint() == u"NONE"_s) GTEST_SKIP() << "No fingerprint for the test media file";
    song_ids.insert(song.title(), song.id());
  }
  ASSERT_EQ(4, song_ids.count());

  ASSERT_TRUE(QDir().rename(temp_dir.filePath(u"A"_s), temp_dir.filePath(u"B"_s)));
  const ScanResult scan = ScanDirectoryToCollection(temp_dir.path(), true, QStringList() << temp_dir.filePath(u"A"_s) << temp_dir.filePath(u"B"_s));
  EXPECT_EQ(0, scan.deleted);
  EXPECT_EQ(0, scan.unavailable);

  const SongList moved_songs = backend_->GetAllSongs();
  ASSERT_EQ(4, moved_songs.count());
  QHash<QString, int> moved_song_ids;
  for (const Song &song : moved_songs) {
    EXPECT_FALSE(song.unavailable()) << song.title().toStdString();
    EXPECT_EQ(temp_dir.filePath(u"B"_s), song.url().toLocalFile().section(u'/', 0, -2));
    moved_song_ids.insert(song.title(), song.id());
  }
  EXPECT_EQ(song_ids, moved_song_ids);

}

#ifdef HAVE_EBUR128
// A media file which can't be decoded is only analyzed once, not on every scan, until it changes.
TEST_F(CollectionWatcherTest, FailedLoudnessAnalysisIsNotRepeated) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"track.wav"_s);
  WriteWavFile(filename, 1, 5);
  if (HasFatalFailure()) return;
  QByteArray valid_data;
  {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    valid_data = file.readAll();
  }
  // Set an unknown format in the header, the tags can still be read, but the audio can't be decoded.
  QByteArray invalid_data = valid_data;
  invalid_data[20] = '\x34';
  invalid_data[21] = '\x12';
  WriteFile(filename, invalid_data);
  if (HasFatalFailure()) return;
  SetModificationTime(filename, QDateTime::currentDateTime().addSecs(-60));
  if (HasFatalFailure()) return;

  const ScopedCollectionSetting loudness_analysis(CollectionSettings::kSongENUR128LoudnessAnalysis, true);
  UseDatabaseFile();
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollectionInThread(temp_dir.path());
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_TRUE(songs.first().ebur128_analysis_failed());
  EXPECT_FALSE(songs.first().ebur128_integrated_loudness_lufs().has_value());
  EXPECT_FALSE(songs.first().ebur128_loudness_range_lu().has_value());
  EXPECT_TRUE(backend_->SongsWithMissingLoudnessCharacteristics(1).isEmpty());

  // The media file is not read again.
  const ScanResult unchanged_scan = ScanDirectoryToCollectionInThread(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.touched);

  // When the media file is replaced, it's analyzed again.
  WriteFile(filename, valid_data);
  if (HasFatalFailure()) return;
  ScanDirectoryToCollectionInThread(temp_dir.path());
  const SongList changed_songs = backend_->GetAllSongs();
  ASSERT_EQ(1, changed_songs.count());
  EXPECT_EQ(songs.first().id(), changed_songs.first().id());
  EXPECT_FALSE(changed_songs.first().ebur128_analysis_failed());
  EXPECT_TRUE(changed_songs.first().ebur128_integrated_loudness_lufs().has_value());
  EXPECT_TRUE(changed_songs.first().ebur128_loudness_range_lu().has_value());
  EXPECT_TRUE(backend_->SongsWithMissingLoudnessCharacteristics(1).isEmpty());

}

// Regression test: a silent song was stored with an infinite loudness.
TEST_F(CollectionWatcherTest, SilentSongHasNoLoudness) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"track.wav"_s);
  WriteWavFile(filename, 1, 5);
  if (HasFatalFailure()) return;
  QByteArray data;
  {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    data = file.readAll();
  }
  constexpr qsizetype kHeaderSize = 44;
  ASSERT_GT(data.size(), kHeaderSize);
  WriteFile(filename, data.left(kHeaderSize) + QByteArray(data.size() - kHeaderSize, '\0'));
  if (HasFatalFailure()) return;
  SetModificationTime(filename, QDateTime::currentDateTime().addSecs(-60));
  if (HasFatalFailure()) return;

  const ScopedCollectionSetting loudness_analysis(CollectionSettings::kSongENUR128LoudnessAnalysis, true);
  UseDatabaseFile();
  if (HasFatalFailure()) return;
  backend_->AddDirectory(temp_dir.path());

  ScanDirectoryToCollectionInThread(temp_dir.path());
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_TRUE(songs.first().ebur128_analysis_failed());
  EXPECT_FALSE(songs.first().ebur128_integrated_loudness_lufs().has_value());
  EXPECT_FALSE(songs.first().ebur128_loudness_range_lu().has_value());

  // It's not analyzed again.
  EXPECT_TRUE(backend_->SongsWithMissingLoudnessCharacteristics(1).isEmpty());
  const ScanResult unchanged_scan = ScanDirectoryToCollectionInThread(temp_dir.path());
  EXPECT_EQ(0, unchanged_scan.new_or_updated);
  EXPECT_EQ(0, unchanged_scan.touched);

}
#endif  // HAVE_EBUR128

// Regression test: a new directory was only watched when its scan was finished, so files added or changed after the directory was listed were missed, like when an album was still being copied.
TEST_F(CollectionWatcherTest, ChangesInNewDirectoryDuringScanAreFound) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());

  const auto copy_song = [](const QString &filename) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    // Files copied from the resources are read-only.
    ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  };

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsMTimeUpdated, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);

  // The directory was listed and its songs were read when the scan emits the new directories, then a song is added and another one is changed.
  QStringList scanned_paths;
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &watcher, [&scanned_paths, &copy_song](const CollectionSubdirectoryList &subdirs) {
    // The modification times are in seconds.
    QThread::msleep(1100);
    for (const CollectionSubdirectory &subdir : subdirs) {
      scanned_paths << subdir.path;
      copy_song(subdir.path + u"/02.mp3"_s);
      QFile file(subdir.path + u"/01.mp3"_s);
      ASSERT_TRUE(file.open(QIODevice::Append));
      ASSERT_EQ(1000, file.write(QByteArray(1000, '\0')));
      file.close();
    }
  });

  const auto wait_for_songs = [this](const QString &path) {
    const QString changed_file = path + u"/01.mp3"_s;
    const QString added_file = path + u"/02.mp3"_s;
    QElapsedTimer timer;
    timer.start();
    bool changed_found = false;
    bool added_found = false;
    while (!(changed_found && added_found) && timer.elapsed() < 10000) {
      QEventLoop loop;
      QTimer::singleShot(100, &loop, &QEventLoop::quit);
      loop.exec();
      const SongList songs = backend_->GetAllSongs();
      for (const Song &song : songs) {
        const QString filename = song.url().toLocalFile();
        if (filename == changed_file && song.filesize() == QFileInfo(changed_file).size()) changed_found = true;
        if (filename == added_file) added_found = true;
      }
    }
    EXPECT_TRUE(changed_found) << path.toStdString();
    EXPECT_TRUE(added_found) << path.toStdString();
  };

  // A new collection directory.
  copy_song(temp_dir.filePath(u"01.mp3"_s));
  if (HasFatalFailure()) return;
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  if (HasFatalFailure()) return;
  ASSERT_EQ(QStringList() << temp_dir.path(), scanned_paths);
  wait_for_songs(temp_dir.path());

  // A new directory in it.
  const QString album_path = temp_dir.filePath(u"Album"_s);
  ASSERT_TRUE(QDir().mkdir(album_path));
  copy_song(album_path + u"/01.mp3"_s);
  if (HasFatalFailure()) return;
  wait_for_songs(album_path);
  EXPECT_EQ(QStringList() << temp_dir.path() << album_path, scanned_paths);
  EXPECT_EQ(4, backend_->GetAllSongs().count());

}

// Regression test: a collection directory which didn't exist on startup, like when the drive is mounted later, was not watched after a scan found it.
TEST_F(CollectionWatcherTest, CollectionDirectoryMissingOnStartupIsWatchedAfterScan) {

  for (const bool scan_on_startup : {true, false}) {
    SCOPED_TRACE(scan_on_startup);

    // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
    QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
    ASSERT_TRUE(temp_dir.isValid());
    const QString collection_path = temp_dir.filePath(u"Collection"_s);
    const QString unmounted_path = temp_dir.filePath(u"Unmounted"_s);
    const QString album_path = collection_path + u"/Album"_s;
    ASSERT_TRUE(QDir().mkpath(album_path));

    database_ = make_shared<MemoryDatabase>(nullptr);
    backend_ = make_shared<CollectionBackend>();
    backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    backend_->AddDirectory(collection_path);
    ScanDirectoryToCollection(collection_path);
    ASSERT_EQ(2, backend_->SubdirsInDirectory(1).count());
    ASSERT_TRUE(QDir().rename(collection_path, unmounted_path));

    const ScopedCollectionSetting startup_scan(CollectionSettings::kStartupScan, scan_on_startup);
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsMTimeUpdated, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
    CollectionDirectory dir;
    dir.id = 1;
    dir.path = collection_path;
    watcher.AddDirectory(dir, backend_->SubdirsInDirectory(1));

    ASSERT_TRUE(QDir().rename(unmounted_path, collection_path));
    watcher.IncrementalScanAsync();
    QCoreApplication::processEvents();

    // Songs are added to the album and in a new album, which are only found when both the album and the collection directory are watched.
    const QString new_album_path = collection_path + u"/New album"_s;
    ASSERT_TRUE(QDir().mkdir(new_album_path));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, album_path + u"/01.mp3"_s));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, new_album_path + u"/01.mp3"_s));
    QElapsedTimer timer;
    timer.start();
    while (backend_->GetAllSongs().count() < 2 && timer.elapsed() < 10000) {
      QEventLoop loop;
      QTimer::singleShot(100, &loop, &QEventLoop::quit);
      loop.exec();
    }
    EXPECT_EQ(2, backend_->GetAllSongs().count());
  }

}

// Regression test: when a drive is mounted over an existing directory, the file system watcher doesn't notice it, and the directory which was there before was still watched.
TEST_F(CollectionWatcherTest, ReplacedCollectionDirectoryIsWatchedAfterScan) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Collection"_s);
  ASSERT_TRUE(QDir().mkpath(collection_path));

  backend_->AddDirectory(collection_path);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  // Doesn't notice that the directory is replaced, like when a drive is mounted.
  RecordingFileSystemWatcher recording_fs_watcher;
  FileSystemWatcherInterface *previous_fs_watcher = CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, &recording_fs_watcher);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  EXPECT_EQ(QStringList() << collection_path, recording_fs_watcher.added_paths);

  // The same directory is not watched again.
  watcher.IncrementalScanAsync();
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList() << collection_path, recording_fs_watcher.added_paths);
  EXPECT_TRUE(recording_fs_watcher.renewed_paths.isEmpty());

  ASSERT_TRUE(QDir().rename(collection_path, temp_dir.filePath(u"Old"_s)));
  ASSERT_TRUE(QDir().mkdir(collection_path));
  watcher.IncrementalScanAsync();
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList() << collection_path, recording_fs_watcher.renewed_paths);

  CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, previous_fs_watcher);

}

// The directories of a stopped scan are not stored, so they must not be watched either, otherwise a change in one of them would store only that directory.
TEST_F(CollectionWatcherTest, StoppedScanOfNewDirectoryRemovesWatches) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString album_path = temp_dir.filePath(u"Album"_s);
  ASSERT_TRUE(QDir().mkdir(album_path));

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  StoppingFileSystemWatcher fs_watcher(&watcher, album_path);
  FileSystemWatcherInterface *previous_fs_watcher = CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, &fs_watcher);
  QSignalSpy spy_subdirs(&watcher, &CollectionWatcher::SubdirsDiscovered);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, previous_fs_watcher);

  EXPECT_EQ(0, spy_subdirs.count());
  EXPECT_EQ(QStringList() << temp_dir.path() << album_path, fs_watcher.added_paths);
  fs_watcher.removed_paths.sort();
  EXPECT_EQ(QStringList() << temp_dir.path() << album_path, fs_watcher.removed_paths);

}

// The old name of a renamed directory is removed before the new name is watched, and when the scan is stopped, the old name is still known, so it's watched again when the directory is renamed back.
TEST_F(CollectionWatcherTest, RenamedDirectoryWatches) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString old_path = temp_dir.filePath(u"Old"_s);
  const QString new_path = temp_dir.filePath(u"New"_s);
  ASSERT_TRUE(QDir().mkdir(old_path));

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  RecordingFileSystemWatcher first_fs_watcher;
  FileSystemWatcherInterface *previous_fs_watcher = CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, &first_fs_watcher);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  EXPECT_EQ(QStringList() << temp_dir.path() << old_path, first_fs_watcher.added_paths);

  ASSERT_TRUE(QDir().rename(old_path, new_path));
  StoppingFileSystemWatcher stopping_fs_watcher(&watcher, new_path);
  CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, &stopping_fs_watcher);
  CollectionWatcherTestAccess::FullScan(watcher);
  EXPECT_EQ(QStringList() << new_path, stopping_fs_watcher.added_paths);
  EXPECT_EQ(QStringList() << old_path, stopping_fs_watcher.removed_paths_when_stopped);
  EXPECT_EQ(QStringList() << old_path << new_path, stopping_fs_watcher.removed_paths);

  ASSERT_TRUE(QDir().rename(new_path, old_path));
  RecordingFileSystemWatcher last_fs_watcher;
  CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, &last_fs_watcher);
  CollectionWatcherTestAccess::RestoreWatches(watcher, QStringList() << temp_dir.path());
  CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, previous_fs_watcher);
  EXPECT_TRUE(last_fs_watcher.added_paths.contains(old_path));
  EXPECT_FALSE(last_fs_watcher.added_paths.contains(new_path));

}

// When the file system watcher lost changes, the collection is scanned, so a new directory is found before the next full scan.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowFindsNewDirectory) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
  ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(u"01.mp3"_s), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  // Without monitoring, the new directory is only found by the scan for the overflow, not by the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // The modification times are in seconds, the collection directory needs a new one to be scanned again.
  QThread::sleep(1);
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"New album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"New album/01.mp3"_s)));

  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  ASSERT_TRUE(spy_new_or_updated.wait(10000));

  QStringList filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    filenames << song.url().toLocalFile();
  }
  filenames.sort();
  EXPECT_EQ(QStringList() << temp_dir.filePath(u"01.mp3"_s) << temp_dir.filePath(u"New album/01.mp3"_s), filenames);

}

// Regression test: with the settings to overwrite the play count and rating, a changed file without them cleared the play count and rating in the collection.
TEST_F(CollectionWatcherTest, OverwritePlayCountAndRatingOnlyWhenFileHasThem) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  MakeReadable(filename);

  const ScopedCollectionSetting overwrite_playcount(CollectionSettings::kOverwritePlaycount, true);
  const ScopedCollectionSetting overwrite_rating(CollectionSettings::kOverwriteRating, true);

  backend_->AddDirectory(temp_dir.path());
  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(1, backend_->GetAllSongs().count());
  const int song_id = backend_->GetAllSongs().first().id();
  backend_->IncrementPlayCount(song_id);
  backend_->UpdateSongRating(song_id, 0.8F);

  // Changed without a play count and rating.
  SetModificationTime(filename, QDateTime::currentDateTime().addSecs(10));
  if (HasFatalFailure()) return;
  EXPECT_EQ(1, ScanDirectoryToCollection(temp_dir.path()).touched);
  EXPECT_EQ(1U, backend_->GetSongById(song_id).playcount());
  EXPECT_FLOAT_EQ(0.8F, backend_->GetSongById(song_id).rating());

  // Only the play count.
  ASSERT_TRUE(tagger_client_->SaveSongPlaycountBlocking(filename, 7).success());
  SetModificationTime(filename, QDateTime::currentDateTime().addSecs(20));
  if (HasFatalFailure()) return;
  EXPECT_EQ(1, ScanDirectoryToCollection(temp_dir.path()).new_or_updated);
  EXPECT_EQ(7U, backend_->GetSongById(song_id).playcount());
  EXPECT_FLOAT_EQ(0.8F, backend_->GetSongById(song_id).rating());

  // Both, also when the play count is lower than in the collection.
  ASSERT_TRUE(tagger_client_->SaveSongPlaycountBlocking(filename, 3).success());
  ASSERT_TRUE(tagger_client_->SaveSongRatingBlocking(filename, 0.4F).success());
  SetModificationTime(filename, QDateTime::currentDateTime().addSecs(30));
  if (HasFatalFailure()) return;
  EXPECT_EQ(1, ScanDirectoryToCollection(temp_dir.path()).new_or_updated);
  EXPECT_EQ(3U, backend_->GetSongById(song_id).playcount());
  EXPECT_FLOAT_EQ(0.4F, backend_->GetSongById(song_id).rating());

}

// Regression test: a song which organize moved during the scan got the old path back when the scan was finished, then the next scan added the moved file as a new song, without the play count and rating.
TEST_F(CollectionWatcherTest, SongMovedDuringScanKeepsPlayCountAndRating) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString old_filename = temp_dir.filePath(u"old.mp3"_s);
  const QString new_filename = temp_dir.filePath(u"new.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, old_filename));
  MakeReadable(old_filename);

  backend_->AddDirectory(temp_dir.path());
  ScanDirectoryToCollection(temp_dir.path());
  ASSERT_EQ(1, backend_->GetAllSongs().count());
  const int song_id = backend_->GetAllSongs().first().id();
  backend_->IncrementPlayCount(song_id);
  backend_->UpdateSongRating(song_id, 0.8F);
  const Song song = backend_->GetSongById(song_id);

  // The song gets a cover, so the scan updates it.
  QFile cover_file(temp_dir.filePath(u"cover.jpg"_s));
  ASSERT_TRUE(cover_file.open(QIODevice::WriteOnly));
  ASSERT_EQ(5, cover_file.write("cover"));
  cover_file.close();

  {
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    // Connected first, so the song is moved after the scan read it, and before the scan is stored.
    QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, [this, &old_filename, &new_filename, &song]() {
      EXPECT_TRUE(QFile::rename(old_filename, new_filename));
      backend_->SongPathChanged(song, QFileInfo(new_filename), std::nullopt);
    });
    QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
    QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
    CollectionDirectory dir;
    dir.id = 1;
    dir.path = temp_dir.path();
    watcher.AddDirectory(dir, CollectionSubdirectoryList());
    ASSERT_EQ(1, spy_new_or_updated.count());
  }
  EXPECT_EQ(QUrl::fromLocalFile(new_filename), backend_->GetSongById(song_id).url());

  ScanDirectoryToCollection(temp_dir.path());
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(song_id, songs.first().id());
  EXPECT_EQ(QUrl::fromLocalFile(new_filename), songs.first().url());
  EXPECT_FALSE(songs.first().unavailable());
  EXPECT_EQ(1U, songs.first().playcount());
  EXPECT_FLOAT_EQ(0.8F, songs.first().rating());
  // The change which wasn't stored by the first scan is found again.
  EXPECT_EQ(QUrl::fromLocalFile(temp_dir.filePath(u"cover.jpg"_s)), songs.first().art_automatic());

}

#ifdef Q_OS_UNIX
// Regression test: a link to a directory above it was scanned again and again through the link, up to the limit of links in a path, which added the songs many times.
TEST_F(CollectionWatcherTest, LinkToParentDirectoryIsNotScanned) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  ASSERT_TRUE(QDir().mkpath(collection_path + u"/Album"_s));
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Other/A"_s)));
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Other/B"_s)));
  for (const QString &filename : QStringList{collection_path + u"/Album/01.mp3"_s, temp_dir.filePath(u"Other/A/02.mp3"_s), temp_dir.filePath(u"Other/B/03.mp3"_s)}) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    MakeReadable(filename);
  }
  // Links to the directories above the songs.
  ASSERT_TRUE(QFile::link(temp_dir.path(), collection_path + u"/Album/Up"_s));
  ASSERT_TRUE(QFile::link(collection_path + u"/Album"_s, collection_path + u"/Album/Self"_s));
  // Links to directories outside the collection, which are scanned, A and B link to each other.
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Other/A"_s), collection_path + u"/A"_s));
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Other/B"_s), temp_dir.filePath(u"Other/A/B"_s)));
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Other/A"_s), temp_dir.filePath(u"Other/B/A"_s)));

  backend_->AddDirectory(collection_path);
  const ScanResult result = ScanDirectoryToCollection(collection_path);
  EXPECT_EQ(3, result.new_or_updated);

  QStringList filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    filenames << song.url().toLocalFile();
  }
  filenames.sort();
  EXPECT_EQ(QStringList() << collection_path + u"/A/02.mp3"_s << collection_path + u"/A/B/03.mp3"_s << collection_path + u"/Album/01.mp3"_s, filenames);

}

// Regression test: only the collection directories added to the watcher were checked, they're added one by one when the collection is loaded, so a link to a collection directory added after the one with the link was scanned, and its songs were in the collection twice.
TEST_F(CollectionWatcherTest, LinkToOtherCollectionDirectoryIsNotScanned) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  const QString other_collection_path = temp_dir.filePath(u"Other"_s);
  ASSERT_TRUE(QDir().mkpath(collection_path));
  ASSERT_TRUE(QDir().mkpath(other_collection_path + u"/Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, other_collection_path + u"/Album/01.mp3"_s));
  MakeReadable(other_collection_path + u"/Album/01.mp3"_s);
  ASSERT_TRUE(QFile::link(other_collection_path + u"/Album"_s, collection_path + u"/Linked"_s));

  backend_->AddDirectory(collection_path);
  backend_->AddDirectory(other_collection_path);
  const ScanResult result = ScanDirectoryToCollection(collection_path);
  EXPECT_EQ(0, result.new_or_updated);
  EXPECT_TRUE(backend_->GetAllSongs().isEmpty());
  const CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(1);
  for (const CollectionSubdirectory &subdir : subdirs) {
    EXPECT_NE(collection_path + u"/Linked"_s, subdir.path);
  }

}

// Regression test: a directory in a link to a collection directory was skipped, so when the link was scanned before the other directory was added to the collection, its songs were never removed, and it stayed watched with the same watch as the other directory.
TEST_F(CollectionWatcherTest, LinkScannedBeforeOtherCollectionDirectoryWasAddedIsRemoved) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  const QString other_collection_path = temp_dir.filePath(u"Other"_s);
  const QString link_path = collection_path + u"/Linked"_s;
  ASSERT_TRUE(QDir().mkpath(collection_path));
  ASSERT_TRUE(QDir().mkpath(other_collection_path + u"/Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, other_collection_path + u"/Album/01.mp3"_s));
  MakeReadable(other_collection_path + u"/Album/01.mp3"_s);
  ASSERT_TRUE(QFile::link(other_collection_path + u"/Album"_s, link_path));

  backend_->AddDirectory(collection_path);
  ScanDirectoryToCollection(collection_path);
  ASSERT_EQ(1, AvailableSongs().count());

  // The other directory is added, and the collection is loaded again with the scan on startup.
  backend_->AddDirectory(other_collection_path);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  RecordingFileSystemWatcher recording_fs_watcher;
  FileSystemWatcherInterface *fs_watcher = CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, &recording_fs_watcher);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  const CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(dir.id);
  ASSERT_TRUE(std::any_of(subdirs.begin(), subdirs.end(), [&link_path](const CollectionSubdirectory &subdir) { return subdir.path == link_path; }));
  watcher.AddDirectory(dir, subdirs);
  CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, fs_watcher);

  EXPECT_TRUE(AvailableSongs().isEmpty());
  const CollectionSubdirectoryList new_subdirs = backend_->SubdirsInDirectory(dir.id);
  for (const CollectionSubdirectory &subdir : new_subdirs) {
    EXPECT_NE(link_path, subdir.path);
  }
  // The link is the same directory as the one in the other collection directory, which has the same watch.
  EXPECT_FALSE(recording_fs_watcher.added_paths.contains(link_path));
  EXPECT_FALSE(recording_fs_watcher.removed_paths.contains(link_path));

}

// Regression test: the collection directories were read from the database for every directory in a link, also for a link to a directory outside the collection, which made the scan on startup slow.
TEST_F(CollectionWatcherTest, CollectionDirectoriesAreReadOnceForDirectoriesInLink) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  const QString other_collection_path = temp_dir.filePath(u"Other"_s);
  ASSERT_TRUE(QDir().mkpath(collection_path));
  ASSERT_TRUE(QDir().mkpath(other_collection_path));
  for (int i = 0; i < 5; ++i) {
    ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Disk2/Album%1/CD1"_s.arg(i))));
  }
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Disk2"_s), collection_path + u"/Disk2"_s));

  SharedPtr<CountingCollectionBackend> backend = make_shared<CountingCollectionBackend>();
  backend->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  backend->AddDirectory(collection_path);
  backend->AddDirectory(other_collection_path);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  EXPECT_EQ(12, backend->SubdirsInDirectory(dir.id).count());
  EXPECT_EQ(1, backend->get_all_directories_calls);

  // They're read again when a collection directory is added, once for all the directories in the link which are checked for links to the added directory, and once for the scan.
  backend->get_all_directories_calls = 0;
  CollectionDirectory other_dir;
  other_dir.id = 2;
  other_dir.path = other_collection_path;
  watcher.AddDirectory(other_dir, CollectionSubdirectoryList());
  EXPECT_EQ(1, backend->get_all_directories_calls);
  backend->get_all_directories_calls = 0;
  watcher.AddDirectory(dir, backend->SubdirsInDirectory(dir.id));
  EXPECT_EQ(1, backend->get_all_directories_calls);

}

// Regression test: the links of the collection directories were only resolved when a collection directory was added or removed, so a link to a collection directory which is a link to a directory which was mounted later was scanned, and its songs were in both collection directories.
TEST_F(CollectionWatcherTest, LinkToCollectionDirectoryMountedLaterIsNotScanned) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString mount_path = temp_dir.filePath(u"NAS/Music"_s);
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  const QString other_collection_path = temp_dir.filePath(u"Other"_s);
  // The collection directory is a link to the directory which is not mounted yet.
  ASSERT_TRUE(QFile::link(mount_path, collection_path));
  ASSERT_TRUE(QDir().mkpath(other_collection_path));
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Elsewhere"_s)));
  // A link in the other collection directory, so the collection directories are resolved when it's scanned.
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Elsewhere"_s), other_collection_path + u"/Elsewhere"_s));
  ASSERT_TRUE(QFile::link(mount_path + u"/Jazz"_s, other_collection_path + u"/Jazz"_s));

  backend_->AddDirectory(collection_path);
  backend_->AddDirectory(other_collection_path);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  CollectionDirectory other_dir;
  other_dir.id = 2;
  other_dir.path = other_collection_path;
  watcher.AddDirectory(other_dir, CollectionSubdirectoryList());
  ASSERT_TRUE(backend_->GetAllSongs().isEmpty());

  // The directory is mounted.
  ASSERT_TRUE(QDir().mkpath(mount_path + u"/Jazz"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, mount_path + u"/Jazz/01.mp3"_s));
  MakeReadable(mount_path + u"/Jazz/01.mp3"_s);

  CollectionWatcherTestAccess::FullScan(watcher);

  QStringList filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (!song.unavailable()) filenames << song.url().toLocalFile();
  }
  EXPECT_EQ(QStringList() << collection_path + u"/Jazz/01.mp3"_s, filenames);

}

// Regression test: a link to a collection directory is not scanned, but when that collection directory was removed, the directory with the link was not scanned again until it changed, so the songs in the link were missing.
TEST_F(CollectionWatcherTest, LinkToRemovedCollectionDirectoryIsScanned) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  const QString other_collection_path = temp_dir.filePath(u"Other"_s);
  const QString link_path = collection_path + u"/Linked"_s;
  ASSERT_TRUE(QDir().mkpath(collection_path));
  ASSERT_TRUE(QDir().mkpath(other_collection_path + u"/Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, other_collection_path + u"/Album/01.mp3"_s));
  MakeReadable(other_collection_path + u"/Album/01.mp3"_s);
  ASSERT_TRUE(QFile::link(other_collection_path + u"/Album"_s, link_path));

  backend_->AddDirectory(collection_path);
  backend_->AddDirectory(other_collection_path);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  QObject::connect(&*backend_, &CollectionBackend::DirectoryDeleted, &watcher, &CollectionWatcher::RemoveDirectory);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  CollectionDirectory other_dir;
  other_dir.id = 2;
  other_dir.path = other_collection_path;
  watcher.AddDirectory(other_dir, CollectionSubdirectoryList());
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  ASSERT_EQ(2, songs.constFirst().directory_id());

  // The rescan timer takes 2 seconds.
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  backend_->RemoveDirectory(other_dir);
  ASSERT_TRUE(spy_compilations.wait(10000));

  QStringList filenames;
  const SongList new_songs = backend_->GetAllSongs();
  for (const Song &song : new_songs) {
    if (!song.unavailable()) filenames << song.url().toLocalFile();
  }
  EXPECT_EQ(QStringList() << link_path + u"/01.mp3"_s, filenames);

}

// Regression test: the stop requested for a scan was still requested when a collection directory was removed, so the links to it were not found.
TEST_F(CollectionWatcherTest, LinkToRemovedCollectionDirectoryIsScannedAfterScanWasStopped) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  const QString other_collection_path = temp_dir.filePath(u"Other"_s);
  const QString link_path = collection_path + u"/Linked"_s;
  ASSERT_TRUE(QDir().mkpath(collection_path));
  ASSERT_TRUE(QDir().mkpath(other_collection_path + u"/Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, other_collection_path + u"/Album/01.mp3"_s));
  MakeReadable(other_collection_path + u"/Album/01.mp3"_s);
  ASSERT_TRUE(QFile::link(other_collection_path + u"/Album"_s, link_path));

  backend_->AddDirectory(collection_path);
  backend_->AddDirectory(other_collection_path);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  QObject::connect(&*backend_, &CollectionBackend::DirectoryDeleted, &watcher, &CollectionWatcher::RemoveDirectory);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  CollectionDirectory other_dir;
  other_dir.id = 2;
  other_dir.path = other_collection_path;
  watcher.AddDirectory(other_dir, CollectionSubdirectoryList());
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  ASSERT_EQ(2, songs.constFirst().directory_id());

  // A scan was stopped before the directory was removed.
  watcher.Stop();

  // The rescan timer takes 2 seconds.
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  backend_->RemoveDirectory(other_dir);
  ASSERT_TRUE(spy_compilations.wait(10000));

  QStringList filenames;
  const SongList new_songs = backend_->GetAllSongs();
  for (const Song &song : new_songs) {
    if (!song.unavailable()) filenames << song.url().toLocalFile();
  }
  EXPECT_EQ(QStringList() << link_path + u"/01.mp3"_s, filenames);

}

TEST_F(CollectionWatcherTest, LinkToAddedCollectionDirectoryIsRemoved) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  const QString other_collection_path = temp_dir.filePath(u"Other"_s);
  const QString link_path = collection_path + u"/Linked"_s;
  ASSERT_TRUE(QDir().mkpath(collection_path));
  ASSERT_TRUE(QDir().mkpath(other_collection_path + u"/Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, other_collection_path + u"/Album/01.mp3"_s));
  MakeReadable(other_collection_path + u"/Album/01.mp3"_s);
  ASSERT_TRUE(QFile::link(other_collection_path + u"/Album"_s, link_path));

  backend_->AddDirectory(collection_path);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  ASSERT_EQ(link_path + u"/01.mp3"_s, songs.constFirst().url().toLocalFile());

  backend_->AddDirectory(other_collection_path);
  CollectionDirectory other_dir;
  other_dir.id = 2;
  other_dir.path = other_collection_path;
  watcher.AddDirectory(other_dir, CollectionSubdirectoryList());

  // The rescan timer takes 2 seconds.
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(spy_compilations.wait(10000));

  QStringList filenames;
  const SongList new_songs = backend_->GetAllSongs();
  for (const Song &song : new_songs) {
    if (!song.unavailable()) filenames << song.url().toLocalFile();
  }
  EXPECT_EQ(QStringList() << other_collection_path + u"/Album/01.mp3"_s, filenames);

}

TEST_F(CollectionWatcherTest, LinkToDirectoryWithRemovedCollectionDirectoryIsScanned) {

  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  const QString other_collection_path = temp_dir.filePath(u"Data/Other"_s);
  const QString link_path = collection_path + u"/Linked"_s;
  ASSERT_TRUE(QDir().mkpath(collection_path));
  ASSERT_TRUE(QDir().mkpath(other_collection_path + u"/Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, other_collection_path + u"/Album/01.mp3"_s));
  MakeReadable(other_collection_path + u"/Album/01.mp3"_s);
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Data"_s), link_path));

  backend_->AddDirectory(collection_path);
  backend_->AddDirectory(other_collection_path);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  QObject::connect(&*backend_, &CollectionBackend::DirectoryDeleted, &watcher, &CollectionWatcher::RemoveDirectory);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  CollectionDirectory other_dir;
  other_dir.id = 2;
  other_dir.path = other_collection_path;
  watcher.AddDirectory(other_dir, CollectionSubdirectoryList());
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  ASSERT_EQ(2, songs.constFirst().directory_id());

  // Linked/Other is not a link, but it's in a link to the directory with the removed collection directory.
  // The rescan timer takes 2 seconds.
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  backend_->RemoveDirectory(other_dir);
  ASSERT_TRUE(spy_compilations.wait(10000));

  QStringList filenames;
  const SongList new_songs = backend_->GetAllSongs();
  for (const Song &song : new_songs) {
    if (!song.unavailable()) filenames << song.url().toLocalFile();
  }
  EXPECT_EQ(QStringList() << link_path + u"/Other/Album/01.mp3"_s, filenames);

}

// The collection directory is a link, so the directory the link in it points to is only above the collection directory with the links resolved.
TEST_F(CollectionWatcherTest, LinkToParentDirectoryOfLinkedCollectionIsNotScanned) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Data/Music/Album"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Data/Music/Album/01.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"Data/Music/Album/01.mp3"_s));
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Data/Music"_s), collection_path));
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Data"_s), temp_dir.filePath(u"Data/Music/Album/Up"_s)));

  backend_->AddDirectory(collection_path);
  const ScanResult result = ScanDirectoryToCollection(collection_path);
  EXPECT_EQ(1, result.new_or_updated);
  EXPECT_EQ(1, backend_->GetAllSongs().count());

}

// Regression test: the collection directory is a link to the directory it's in, it was not scanned, since it's a link to a directory above it.
TEST_F(CollectionWatcherTest, CollectionDirectoryLinkToParentDirectoryIsScanned) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Album"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Album/01.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"Album/01.mp3"_s));
  const QString collection_path = temp_dir.filePath(u"Library"_s);
  ASSERT_TRUE(QFile::link(temp_dir.path(), collection_path));

  backend_->AddDirectory(collection_path);
  const ScanResult result = ScanDirectoryToCollection(collection_path);
  EXPECT_EQ(1, result.new_or_updated);

  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(collection_path + u"/Album/01.mp3"_s, songs.first().url().toLocalFile());

}

// Regression test: a subdirectory in a link to a directory above it, which was saved before, is not a link itself, so it was scanned again, its songs are removed instead.
TEST_F(CollectionWatcherTest, SavedSubdirectoryInLinkToParentDirectoryIsRemoved) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  ASSERT_TRUE(QDir().mkpath(collection_path + u"/Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, collection_path + u"/Album/01.mp3"_s));
  MakeReadable(collection_path + u"/Album/01.mp3"_s);
  ASSERT_TRUE(QFile::link(temp_dir.path(), collection_path + u"/Album/Up"_s));
  const QString linked_album_path = collection_path + u"/Album/Up/Music/Album"_s;

  // The songs in the link were saved by a version which scanned it, it's scanned like a collection directory, since that's not checked.
  backend_->AddDirectory(collection_path);
  ScanDirectoryToCollection(linked_album_path);
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  const ScanResult result = ScanDirectoryToCollection(collection_path, false, QStringList() << collection_path << linked_album_path);
  EXPECT_EQ(1, result.new_or_updated);
  // Like a deleted file, the song is deleted or marked unavailable, depending on the settings.
  EXPECT_EQ(1, result.deleted + result.unavailable);

  QStringList available_filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (!song.unavailable()) available_filenames << song.url().toLocalFile();
  }
  EXPECT_EQ(QStringList() << collection_path + u"/Album/01.mp3"_s, available_filenames);

  // The subdirectory is removed, so it's not watched anymore.
  const CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(1);
  for (const CollectionSubdirectory &subdir : subdirs) {
    EXPECT_FALSE(subdir.path.startsWith(collection_path + u"/Album/Up"_s)) << subdir.path.toStdString();
  }

}

// Regression test: when a link to a directory outside the collection was replaced by a link to a directory above it, only the directory with the link was changed, and the known subdirectory in it was not scanned, so its songs and subdirectories were kept.
TEST_F(CollectionWatcherTest, LinkReplacedByLinkToParentDirectoryRemovesSavedSubdirectories) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  ASSERT_TRUE(QDir().mkpath(collection_path));
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Other/Album"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Other/Album/01.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"Other/Album/01.mp3"_s));
  const QString link_path = collection_path + u"/External"_s;
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"Other"_s), link_path));

  backend_->AddDirectory(collection_path);
  ScanDirectoryToCollection(collection_path);
  ASSERT_EQ(1, backend_->GetAllSongs().count());
  ASSERT_EQ(3, backend_->SubdirsInDirectory(1).count());

  ASSERT_TRUE(QFile::remove(link_path));
  ASSERT_TRUE(QFile::link(temp_dir.path(), link_path));

  // Only the changed directory is scanned, not the saved subdirectories.
  const ScopedCollectionSetting startup_scan_disabled(CollectionSettings::kStartupScan, false);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, backend_->SubdirsInDirectory(1));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "DirectoryChanged", Q_ARG(QString, collection_path)));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "RescanPathsNow"));

  int unavailable = 0;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (song.unavailable()) ++unavailable;
  }
  // Like a deleted file, the song is deleted or marked unavailable, depending on the settings.
  EXPECT_EQ(songs.count(), unavailable);
  const CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(1);
  ASSERT_EQ(1, subdirs.count());
  EXPECT_EQ(collection_path, subdirs.first().path);

}

// Regression test: a saved subdirectory in a link to a directory above it got the same watch as the directory it is, so removing it also removed the watch of that directory, and changes to it were not found anymore.
TEST_F(CollectionWatcherTest, RemovedSubdirectoryInLinkToParentDirectoryKeepsWatch) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  const QString album_path = collection_path + u"/Album"_s;
  ASSERT_TRUE(QDir().mkpath(album_path));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, album_path + u"/01.mp3"_s));
  MakeReadable(album_path + u"/01.mp3"_s);
  ASSERT_TRUE(QFile::link(temp_dir.path(), album_path + u"/Up"_s));

  // The subdirectory in the link was saved by a version which scanned it, it's watched after the album directory, which it is.
  // The directories are saved with their modification times, so only the subdirectory in the link is scanned, like at startup.
  backend_->AddDirectory(collection_path);
  ScanDirectoryToCollection(collection_path);
  const QStringList subdir_paths = QStringList() << collection_path << album_path << album_path + u"/Up/Music/Album"_s;
  CollectionSubdirectoryList subdirs;
  for (const QString &path : subdir_paths) {
    CollectionSubdirectory subdir;
    subdir.directory_id = 1;
    subdir.path = path;
    subdir.mtime = QFileInfo(path).lastModified().toSecsSinceEpoch();
    subdirs << subdir;
  }
  backend_->AddOrUpdateSubdirs(subdirs);

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, subdirs);
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // A file added to the album directory is found by watching it.
  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, album_path + u"/02.mp3"_s));
  MakeReadable(album_path + u"/02.mp3"_s);
  ASSERT_TRUE(spy_new_or_updated.wait(10000));
  QStringList filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    filenames << song.url().toLocalFile();
  }
  EXPECT_TRUE(filenames.contains(album_path + u"/02.mp3"_s));

}

// Regression test: after the file system watcher overflowed, a saved subdirectory in a link to a directory above it was watched again, so removing it also removed the watch of the directory it is.
TEST_F(CollectionWatcherTest, OverflowWithSubdirectoryInLinkToParentDirectoryKeepsWatch) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  const QString album_path = collection_path + u"/Album"_s;
  ASSERT_TRUE(QDir().mkpath(album_path));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, album_path + u"/01.mp3"_s));
  MakeReadable(album_path + u"/01.mp3"_s);
  ASSERT_TRUE(QFile::link(temp_dir.path(), album_path + u"/Up"_s));

  // The subdirectory in the link was saved by a version which scanned it.
  backend_->AddDirectory(collection_path);
  ScanDirectoryToCollection(collection_path);
  const QStringList subdir_paths = QStringList() << collection_path << album_path << album_path + u"/Up/Music/Album"_s;
  CollectionSubdirectoryList subdirs;
  for (const QString &path : subdir_paths) {
    CollectionSubdirectory subdir;
    subdir.directory_id = 1;
    subdir.path = path;
    subdir.mtime = QFileInfo(path).lastModified().toSecsSinceEpoch();
    subdirs << subdir;
  }
  backend_->AddOrUpdateSubdirs(subdirs);
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // Without the scan at startup, the subdirectory in the link is still there when the watches are added again after the overflow, and it's removed by the scan for the overflow.
  const ScopedCollectionSetting startup_scan_disabled(CollectionSettings::kStartupScan, false);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, subdirs);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "RescanPathsNow"));
  QCoreApplication::processEvents();
  ASSERT_EQ(2, backend_->SubdirsInDirectory(1).count());

  // A file added to the album directory is found by watching it.
  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, album_path + u"/02.mp3"_s));
  MakeReadable(album_path + u"/02.mp3"_s);
  ASSERT_TRUE(spy_new_or_updated.wait(10000));
  QStringList filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    filenames << song.url().toLocalFile();
  }
  EXPECT_TRUE(filenames.contains(album_path + u"/02.mp3"_s));

}

// Regression test: with the collection in the root directory, the directories above the path were checked up to the root directory, which is its own parent, so it never stopped.
TEST_F(CollectionWatcherTest, LinkCheckStopsAtRootDirectoryCollection) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"Album"_s)));
  ASSERT_TRUE(QFile::link(temp_dir.path(), temp_dir.filePath(u"Album/Up"_s)));
  const QString root_path = QDir::rootPath();

  // Checked in another thread, so the test fails instead of hanging when it doesn't stop, the thread is left running then.
  const auto check = [root_path](const QString &path) {
    auto result = std::make_shared<std::promise<bool>>();
    std::future<bool> future = result->get_future();
    std::thread([result, root_path, path]() { result->set_value(CollectionWatcher::IsInsideLinkToParentDirectory(root_path, path)); }).detach();
    return future;
  };

  std::future<bool> album = check(temp_dir.filePath(u"Album"_s));
  ASSERT_EQ(std::future_status::ready, album.wait_for(std::chrono::seconds(10)));
  EXPECT_FALSE(album.get());

  std::future<bool> linked_album = check(temp_dir.filePath(u"Album/Up/Album"_s));
  ASSERT_EQ(std::future_status::ready, linked_album.wait_for(std::chrono::seconds(10)));
  EXPECT_TRUE(linked_album.get());

  // The collection directory itself is not checked.
  std::future<bool> root = check(root_path);
  ASSERT_EQ(std::future_status::ready, root.wait_for(std::chrono::seconds(10)));
  EXPECT_FALSE(root.get());

}

// When a link to a directory above it changes, the subdirectories in it which were saved before are not changed themselves, they're also removed.
TEST_F(CollectionWatcherTest, ChangedLinkToParentDirectoryRemovesSavedSubdirectories) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString collection_path = temp_dir.filePath(u"Music"_s);
  ASSERT_TRUE(QDir().mkpath(collection_path + u"/Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, collection_path + u"/Album/01.mp3"_s));
  MakeReadable(collection_path + u"/Album/01.mp3"_s);
  const QString link_path = collection_path + u"/Up"_s;
  ASSERT_TRUE(QFile::link(temp_dir.path(), link_path));

  // The songs and subdirectories in the link were saved by a version which scanned it, it's scanned like a collection directory, since that's not checked.
  backend_->AddDirectory(collection_path);
  ScanDirectoryToCollection(link_path + u"/Music"_s);
  CollectionSubdirectory link_subdir;
  link_subdir.directory_id = 1;
  link_subdir.path = link_path;
  backend_->AddOrUpdateSubdirs(CollectionSubdirectoryList() << link_subdir);
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // Only the changed directory is scanned, not the saved subdirectories.
  const ScopedCollectionSetting startup_scan_disabled(CollectionSettings::kStartupScan, false);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, backend_->SubdirsInDirectory(1));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "DirectoryChanged", Q_ARG(QString, link_path)));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "RescanPathsNow"));

  int unavailable = 0;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    if (song.unavailable()) ++unavailable;
  }
  // Like a deleted file, the song is deleted or marked unavailable, depending on the settings.
  EXPECT_EQ(songs.count(), unavailable);
  EXPECT_TRUE(backend_->SubdirsInDirectory(1).isEmpty());

}
#endif

// When the file system watcher lost changes, a changed file in a directory which wasn't changed itself is also found.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowFindsChangedFile) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"01.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  // Without monitoring, the changed file is only found by the scan for the overflow, not by the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());
  const QDateTime directory_mtime = QFileInfo(temp_dir.path()).lastModified();

  // Changing a file in place doesn't change the modification time of the directory.
  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::ReadWrite));
  const QDateTime file_mtime = QDateTime::currentDateTime().addSecs(10);
  ASSERT_TRUE(file.setFileTime(file_mtime, QFileDevice::FileModificationTime));
  file.close();
  ASSERT_EQ(directory_mtime, QFileInfo(temp_dir.path()).lastModified());

  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  QSignalSpy spy_touched(&watcher, &CollectionWatcher::SongsMTimeUpdated);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  // The rescan of the changed paths and the scan for the overflow.
  ASSERT_TRUE(spy_compilations.wait(10000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(10000));
  }

  EXPECT_GT(spy_new_or_updated.count() + spy_touched.count(), 0);
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(file_mtime.toSecsSinceEpoch(), songs.first().mtime());

}

// When the scan for the overflow is stopped, it's done again when the rescan is resumed.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowScanStoppedIsDoneAgain) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
  ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(u"01.mp3"_s), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  // Without monitoring, the new directory is only found by the scan for the overflow, not by the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // The modification times are in seconds, the collection directory needs a new one to be scanned again.
  QThread::sleep(1);
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"New album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"New album/01.mp3"_s)));

  // Stop the scan for the overflow when it starts, like the user stopping the scan, there are no changed paths, so it's the only scan.
  QMetaObject::Connection stop_connection = QObject::connect(&watcher, &CollectionWatcher::ScanStarted, &watcher, &CollectionWatcher::Stop, Qt::DirectConnection);
  QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  // The rescan of the changed paths and the scan for the overflow.
  ASSERT_TRUE(spy_compilations.wait(10000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(10000));
  }
  QObject::disconnect(stop_connection);
  ASSERT_EQ(1, spy_scan_started.count());
  EXPECT_EQ(1, backend_->GetAllSongs().count());

  // Resuming the rescan does the scan for the overflow again.
  watcher.SetRescanPaused(false);
  EXPECT_EQ(2, backend_->GetAllSongs().count());

}

// Regression test: when the scan for the overflow was stopped, an incremental scan didn't do it again, so a file which was changed without changing the modification time of its directory was not updated.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowScanStoppedIsDoneByIncrementalScan) {

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  // The changes are only the ones given here.
  RecordingFileSystemWatcher recording_fs_watcher;
  FileSystemWatcherInterface *previous_fs_watcher = CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, &recording_fs_watcher);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsMTimeUpdated, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString file = temp_dir.filePath(u"01.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, file));
  MakeReadable(file);
  backend_->AddDirectory(temp_dir.path());
  const CollectionDirectoryList dirs = backend_->GetAllDirectories();
  ASSERT_EQ(1, dirs.count());
  watcher.AddDirectory(dirs.first(), CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // The file is changed without changing the modification time of its directory.
  const QDateTime file_mtime = QDateTime::currentDateTime().addSecs(3600);
  SetModificationTime(file, file_mtime);
  if (HasFatalFailure()) return;

  // Like the user stopping the scan for the overflow, there are no changed paths, so it's the only scan.
  QMetaObject::Connection stop_connection = QObject::connect(&watcher, &CollectionWatcher::ScanStarted, &watcher, &CollectionWatcher::Stop, Qt::DirectConnection);
  QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  ASSERT_TRUE(spy_compilations.wait(10000));
  QObject::disconnect(stop_connection);
  ASSERT_EQ(1, spy_scan_started.count());
  ASSERT_NE(file_mtime.toSecsSinceEpoch(), backend_->GetAllSongs().constFirst().mtime());

  // The scan for the overflow is done before the incremental scan.
  watcher.IncrementalScanAsync();
  QCoreApplication::processEvents();
  EXPECT_EQ(file_mtime.toSecsSinceEpoch(), backend_->GetAllSongs().constFirst().mtime());
  EXPECT_EQ(3, spy_scan_started.count());

  // It's not done again.
  watcher.IncrementalScanAsync();
  QCoreApplication::processEvents();
  EXPECT_EQ(4, spy_scan_started.count());

  CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, previous_fs_watcher);

}

// Regression test: when the scan for the overflow was stopped, it was still done after a full scan, which already found the changes.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowScanStoppedIsNotDoneAfterFullScan) {

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  // The changes are only the ones given here.
  RecordingFileSystemWatcher recording_fs_watcher;
  FileSystemWatcherInterface *previous_fs_watcher = CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, &recording_fs_watcher);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsMTimeUpdated, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QString file = temp_dir.filePath(u"01.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, file));
  MakeReadable(file);
  backend_->AddDirectory(temp_dir.path());
  const CollectionDirectoryList dirs = backend_->GetAllDirectories();
  ASSERT_EQ(1, dirs.count());
  watcher.AddDirectory(dirs.first(), CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // The file is changed without changing the modification time of its directory.
  const QDateTime file_mtime = QDateTime::currentDateTime().addSecs(3600);
  SetModificationTime(file, file_mtime);
  if (HasFatalFailure()) return;

  // Like the user stopping the scan for the overflow, there are no changed paths, so it's the only scan.
  QMetaObject::Connection stop_connection = QObject::connect(&watcher, &CollectionWatcher::ScanStarted, &watcher, &CollectionWatcher::Stop, Qt::DirectConnection);
  QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  ASSERT_TRUE(spy_compilations.wait(10000));
  QObject::disconnect(stop_connection);
  ASSERT_EQ(1, spy_scan_started.count());
  ASSERT_NE(file_mtime.toSecsSinceEpoch(), backend_->GetAllSongs().constFirst().mtime());

  // A stopped full scan didn't scan all directories, so the scan for the overflow is still done by the next scan.
  stop_connection = QObject::connect(&watcher, &CollectionWatcher::ScanStarted, &watcher, &CollectionWatcher::Stop, Qt::DirectConnection);
  watcher.FullScanAsync();
  QCoreApplication::processEvents();
  QObject::disconnect(stop_connection);
  ASSERT_EQ(2, spy_scan_started.count());
  EXPECT_TRUE(CollectionWatcherTestAccess::OverflowScanPending(watcher));

  watcher.FullScanAsync();
  QCoreApplication::processEvents();
  EXPECT_EQ(file_mtime.toSecsSinceEpoch(), backend_->GetAllSongs().constFirst().mtime());
  EXPECT_EQ(3, spy_scan_started.count());
  EXPECT_FALSE(CollectionWatcherTestAccess::OverflowScanPending(watcher));

  // Only the changed path is scanned.
  spy_compilations.clear();
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "DirectoryChanged", Q_ARG(QString, temp_dir.path())));
  ASSERT_TRUE(spy_compilations.wait(10000));
  EXPECT_EQ(4, spy_scan_started.count());

  CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, previous_fs_watcher);

}

// Regression test: when a rescan was stopped, the changed paths were thrown away, so a file which was changed without changing the modification time of its directory was only updated by a full scan.
TEST_F(CollectionWatcherTest, ChangedPathsOfStoppedRescanAreScannedByIncrementalScan) {

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  // The changes are only the ones given here.
  RecordingFileSystemWatcher recording_fs_watcher;
  FileSystemWatcherInterface *previous_fs_watcher = CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, &recording_fs_watcher);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsMTimeUpdated, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QStringList collection_paths = QStringList() << temp_dir.filePath(u"Collection 1"_s) << temp_dir.filePath(u"Collection 2"_s);
  for (const QString &collection_path : collection_paths) {
    ASSERT_TRUE(QDir().mkdir(collection_path));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, collection_path + u"/01.mp3"_s));
    MakeReadable(collection_path + u"/01.mp3"_s);
    backend_->AddDirectory(collection_path);
  }
  const CollectionDirectoryList dirs = backend_->GetAllDirectories();
  ASSERT_EQ(2, dirs.count());
  for (const CollectionDirectory &dir : dirs) {
    watcher.AddDirectory(dir, CollectionSubdirectoryList());
  }
  ASSERT_EQ(2, backend_->GetAllSongs().count());

  const auto updated_songs = [this]() {
    int count = 0;
    const SongList songs = backend_->GetAllSongs();
    for (const Song &song : songs) {
      if (song.mtime() == QFileInfo(song.url().toLocalFile()).lastModified().toSecsSinceEpoch()) ++count;
    }
    return count;
  };

  for (const QString &collection_path : collection_paths) {
    SetModificationTime(collection_path + u"/01.mp3"_s, QDateTime::currentDateTime().addSecs(3600));
    if (HasFatalFailure()) return;
  }
  ASSERT_EQ(0, updated_songs());

  // Like the user stopping the scan while the second collection directory is scanned.
  int scans_started = 0;
  QMetaObject::Connection stop_connection = QObject::connect(&watcher, &CollectionWatcher::ScanStarted, &watcher, [&watcher, &scans_started]() {
    if (++scans_started == 2) watcher.Stop();
  }, Qt::DirectConnection);
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  for (const QString &collection_path : collection_paths) {
    ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "DirectoryChanged", Q_ARG(QString, collection_path)));
  }
  ASSERT_TRUE(spy_compilations.wait(10000));
  QObject::disconnect(stop_connection);
  ASSERT_EQ(2, scans_started);
  EXPECT_EQ(1, updated_songs());

  // Only the stopped collection directory is rescanned, then both are scanned by the incremental scan.
  QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);
  watcher.IncrementalScanAsync();
  QCoreApplication::processEvents();
  EXPECT_EQ(2, updated_songs());
  EXPECT_EQ(3, spy_scan_started.count());

  // Nothing is left to rescan.
  watcher.IncrementalScanAsync();
  QCoreApplication::processEvents();
  EXPECT_EQ(5, spy_scan_started.count());

  CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, previous_fs_watcher);

}

// Regression test: a watched directory which was deleted and created again before the changes were scanned was not watched anymore, so files added to it later were not found.
TEST_F(CollectionWatcherTest, DirectoryRecreatedBeforeRescanIsWatched) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QDir root(temp_dir.path());
  ASSERT_TRUE(root.mkdir(u"Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Album/01.mp3"_s)));

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QDir(temp_dir.filePath(u"Album"_s)).removeRecursively());
  ASSERT_TRUE(root.mkdir(u"Album"_s));
  ASSERT_TRUE(spy_compilations.wait(10000));

  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Album/02.mp3"_s)));
  ASSERT_TRUE(spy_new_or_updated.wait(10000));
  const SongList songs = spy_new_or_updated.at(0).at(0).value<SongList>();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(temp_dir.filePath(u"Album/02.mp3"_s), songs.at(0).url().toLocalFile());

}

// When a directory is moved away and replaced, there are no events for the directories in it, their watches followed the directories which were moved.
TEST_F(CollectionWatcherTest, DirectoryInReplacedDirectoryIsWatched) {

#ifdef Q_OS_WIN32
  // Windows doesn't rename a directory while a directory in it is open, which the watch of the directory in it is.
  GTEST_SKIP() << "A watched directory can't be replaced on Windows";
#endif

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QDir root(temp_dir.path());
  ASSERT_TRUE(root.mkpath(u"Collection/Album/CD1"_s));
  ASSERT_TRUE(root.mkpath(u"New/CD1"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Collection/Album/CD1/01.mp3"_s)));

  const QString collection_path = temp_dir.filePath(u"Collection"_s);
  backend_->AddDirectory(collection_path);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(root.rename(u"Collection/Album"_s, u"Old"_s));
  ASSERT_TRUE(root.rename(u"New"_s, u"Collection/Album"_s));
  ASSERT_TRUE(spy_compilations.wait(10000));

  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Collection/Album/CD1/02.mp3"_s)));
  ASSERT_TRUE(spy_new_or_updated.wait(10000));
  const SongList songs = spy_new_or_updated.at(0).at(0).value<SongList>();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(temp_dir.filePath(u"Collection/Album/CD1/02.mp3"_s), songs.at(0).url().toLocalFile());

}

// Regression test: the watches of the removed directories were removed one by one, which restarts the event stream of the file system watcher of Qt on macOS for each of them, and each removal went through all the watched directories.
TEST_F(CollectionWatcherTest, WatchesOfRemovedDirectoriesAreRemovedTogether) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QDir root(temp_dir.path());
  QStringList album_paths;
  for (int i = 1; i <= 5; ++i) {
    ASSERT_TRUE(root.mkpath(u"Collection/Album %1"_s.arg(i)));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Collection/Album %1/01.mp3"_s.arg(i))));
    album_paths << temp_dir.filePath(u"Collection/Album %1"_s.arg(i));
  }
  const QString collection_path = temp_dir.filePath(u"Collection"_s);
  backend_->AddDirectory(collection_path);

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(5, backend_->GetAllSongs().count());

  // The watches are removed from the file system watcher first, Windows doesn't delete a directory which is watched.
  FileSystemWatcherInterface *fs_watcher = watcher.findChild<FileSystemWatcherInterface*>();
  ASSERT_TRUE(fs_watcher);
  fs_watcher->Clear();
  for (const QString &album_path : std::as_const(album_paths)) {
    ASSERT_TRUE(QDir(album_path).removeRecursively());
  }

  // Like the scan on startup when the directories were removed while Strawberry wasn't running.
  RecordingFileSystemWatcher recording_fs_watcher;
  CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, &recording_fs_watcher);
  CollectionWatcherTestAccess::FullScan(watcher);
  CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, fs_watcher);

  EXPECT_EQ(1, recording_fs_watcher.remove_calls);
  recording_fs_watcher.removed_paths.sort();
  EXPECT_EQ(album_paths, recording_fs_watcher.removed_paths);

}

// Regression test: the incremental scan listed every file of the collection to count the files for the progress, also in the directories which it doesn't scan again since they're unchanged.
TEST_F(CollectionWatcherTest, IncrementalScanCountsUnchangedDirectoriesAsOne) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QDir root(temp_dir.path());
  const QStringList albums = QStringList() << u"Album 1"_s << u"Album 2"_s << u"Album 3"_s;
  for (const QString &album : albums) {
    ASSERT_TRUE(root.mkpath(u"Collection/"_s + album));
    for (int i = 1; i <= 3; ++i) {
      ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Collection/%1/%2.mp3"_s.arg(album).arg(i))));
    }
  }
  const QString collection_path = temp_dir.filePath(u"Collection"_s);
  backend_->AddDirectory(collection_path);

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(9, backend_->GetAllSongs().count());

  // A file is added to one album, its directory is changed since the last scan, the modification time is only known in seconds, so it's set to an earlier time.
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Collection/Album 2/4.mp3"_s)));
  CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(dir.id);
  ASSERT_EQ(4, subdirs.count());
  for (CollectionSubdirectory &subdir : subdirs) {
    if (subdir.path == temp_dir.filePath(u"Collection/Album 2"_s)) subdir.mtime -= 10;
  }

  quint64 progress_max = 0;
  QObject::connect(&*task_manager_, &TaskManager::TasksChanged, &watcher, [this, &progress_max]() {
    for (const TaskManager::Task &task : task_manager_->GetTasks()) {
      progress_max = std::max(progress_max, task.progress_max);
    }
  });
  CollectionWatcher incremental_watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&incremental_watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&incremental_watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  incremental_watcher.AddDirectory(dir, subdirs);

  // The collection directory and the two unchanged albums are one each, the changed album has four files.
  EXPECT_EQ(7, progress_max);
  EXPECT_EQ(10, backend_->GetAllSongs().count());

}

// Regression test: all the watches in a changed directory were renewed, which removes and adds them again on Windows, also for the directories which were not replaced.
TEST_F(CollectionWatcherTest, OnlyReplacedDirectoriesAreRenewed) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QDir root(temp_dir.path());
  ASSERT_TRUE(root.mkpath(u"Collection/Album 1/CD1"_s));
  ASSERT_TRUE(root.mkpath(u"Collection/Album 2/CD1"_s));
  ASSERT_TRUE(root.mkpath(u"New/CD1"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Collection/Album 1/CD1/01.mp3"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Collection/Album 2/CD1/01.mp3"_s)));

  const QString collection_path = temp_dir.filePath(u"Collection"_s);
  backend_->AddDirectory(collection_path);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  watcher.AddDirectory(dir, CollectionSubdirectoryList());

#ifdef Q_OS_WIN32
  // Windows doesn't rename a directory while a directory in it is open, which the watch of the directory in it is, so the watches are removed first.
  FileSystemWatcherInterface *fs_watcher = watcher.findChild<FileSystemWatcherInterface*>();
  ASSERT_TRUE(fs_watcher);
  fs_watcher->Clear();
#endif
  ASSERT_TRUE(root.rename(u"Collection/Album 1"_s, u"Old"_s));
  ASSERT_TRUE(root.rename(u"New"_s, u"Collection/Album 1"_s));

  RecordingFileSystemWatcher recording_fs_watcher;
  FileSystemWatcherInterface *previous_fs_watcher = CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, &recording_fs_watcher);
  CollectionWatcherTestAccess::RestoreWatches(watcher, QStringList() << collection_path);
  CollectionWatcherTestAccess::SetFileSystemWatcher(watcher, previous_fs_watcher);

  recording_fs_watcher.renewed_paths.sort();
  EXPECT_EQ(QStringList() << temp_dir.filePath(u"Collection/Album 1"_s) << temp_dir.filePath(u"Collection/Album 1/CD1"_s), recording_fs_watcher.renewed_paths);
  EXPECT_TRUE(recording_fs_watcher.added_paths.contains(temp_dir.filePath(u"Collection/Album 2/CD1"_s)));
  EXPECT_FALSE(recording_fs_watcher.added_paths.contains(temp_dir.filePath(u"Collection/Album 1/CD1"_s)));
  EXPECT_TRUE(recording_fs_watcher.removed_paths.isEmpty());

}

// When a watched directory is deleted and created again while the file system watcher overflows, the removal of its watch is lost too, it's watched again after the overflow.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowWatchesRecreatedDirectory) {

  QFile max_queued_events_file(u"/proc/sys/fs/inotify/max_queued_events"_s);
  const int max_queued_events = max_queued_events_file.open(QIODevice::ReadOnly) ? max_queued_events_file.readAll().trimmed().toInt() : -1;
  if (max_queued_events <= 0 || max_queued_events > 100000) {
    GTEST_SKIP() << "Can't overflow the inotify event queue, max_queued_events is" << max_queued_events;
  }

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QDir root(temp_dir.path());
  ASSERT_TRUE(root.mkdir(u"Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Album/01.mp3"_s)));

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // Fill the event queue before the events are read, so the events for deleting the directory and creating it again are lost.
  // The changes alternate between two files, the kernel only merges an event with the same event before it.
  const QStringList filenames_to_change = QStringList() << temp_dir.filePath(u"a.jpg"_s) << temp_dir.filePath(u"b.jpg"_s);
  for (const QString &filename : filenames_to_change) {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }
  for (int i = 0; i < max_queued_events; ++i) {
    const QFileDevice::Permissions permissions = (i / 2) % 2 == 0 ? (QFile::ReadOwner | QFile::WriteOwner) : (QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup);
    ASSERT_TRUE(QFile::setPermissions(filenames_to_change.value(i % 2), permissions));
  }
  ASSERT_TRUE(QDir(temp_dir.filePath(u"Album"_s)).removeRecursively());
  ASSERT_TRUE(root.mkdir(u"Album"_s));

  // The rescan of the changed paths and the scan for the overflow.
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(spy_compilations.wait(10000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(10000));
  }

  // A file added to the directory created again is found by watching it.
  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Album/02.mp3"_s)));
  ASSERT_TRUE(spy_new_or_updated.wait(10000));
  QStringList filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    filenames << song.url().toLocalFile();
  }
  EXPECT_TRUE(filenames.contains(temp_dir.filePath(u"Album/02.mp3"_s)));

}

// Adding the watches again after the file system watcher overflowed doesn't overflow it again, even with more watched directories than events fit in the event queue.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowWithManyDirectoriesDoesNotOverflowAgain) {

  QFile max_queued_events_file(u"/proc/sys/fs/inotify/max_queued_events"_s);
  const int max_queued_events = max_queued_events_file.open(QIODevice::ReadOnly) ? max_queued_events_file.readAll().trimmed().toInt() : -1;
  if (max_queued_events <= 0 || max_queued_events > 100000) {
    GTEST_SKIP() << "Can't overflow the inotify event queue, max_queued_events is" << max_queued_events;
  }

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QDir root(temp_dir.path());
  for (int i = 0; i <= max_queued_events; ++i) {
    ASSERT_TRUE(root.mkdir(QString::number(i)));
  }

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());

  FileSystemWatcherInterface *fs_watcher = watcher.findChild<FileSystemWatcherInterface*>();
  ASSERT_TRUE(fs_watcher);
  QSignalSpy spy_overflow(fs_watcher, &FileSystemWatcherInterface::Overflow);
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));

  // The rescan of the changed paths and the scan for the overflow.
  ASSERT_TRUE(spy_compilations.wait(30000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(30000));
  }
  QCoreApplication::processEvents();
  EXPECT_EQ(0, spy_overflow.count());

}

// When the rescan is paused after the overflow, the scan for it is done when the rescan is resumed.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowScanWaitsForPausedRescan) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
  ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(u"01.mp3"_s), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  // Without monitoring, the new directory is only found by the scan for the overflow, not by the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // The modification times are in seconds, the collection directory needs a new one to be scanned again.
  QThread::sleep(1);
  ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"New album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"New album/01.mp3"_s)));

  // The rescan timer is started before the rescan is paused.
  QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  watcher.SetRescanPaused(true);
  // Nothing is scanned while the rescan is paused, the rescan timer takes 2 seconds.
  EXPECT_FALSE(spy_compilations.wait(3000));
  EXPECT_EQ(0, spy_scan_started.count());
  EXPECT_EQ(1, backend_->GetAllSongs().count());

  watcher.SetRescanPaused(false);
  EXPECT_EQ(2, backend_->GetAllSongs().count());

}

// Regression test: the changed paths were scanned while the rescan was paused, like while files are organized, when the rescan timer was started before it was paused.
TEST_F(CollectionWatcherTest, ChangedPathsWaitForPausedRescan) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"01.mp3"_s));

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"02.mp3"_s)));
  MakeReadable(temp_dir.filePath(u"02.mp3"_s));

  // The rescan timer is started before the rescan is paused, the change from the file system watcher only queues the path while it's paused.
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "DirectoryChanged", Q_ARG(QString, temp_dir.path())));
  watcher.SetRescanPaused(true);
  // Nothing is scanned while the rescan is paused, the rescan timer takes 2 seconds, also not when it's rescanned now.
  EXPECT_FALSE(spy_compilations.wait(3000));
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "RescanPathsNow"));
  EXPECT_EQ(0, spy_compilations.count());
  EXPECT_EQ(1, backend_->GetAllSongs().count());

  // The changed path is scanned when the rescan is resumed.
  watcher.SetRescanPaused(false);
  EXPECT_EQ(2, backend_->GetAllSongs().count());

}

// Regression test: only the changed paths waited while the rescan was paused, like while files are organized, the other scans deleted the song of a file which was moved, before the collection had its new path, and its play count was lost.
TEST_F(CollectionWatcherTest, ScansWaitForPausedRescan) {

  enum class Scan { Incremental, Periodic, Full, RescanSongs };

  // Unavailable songs are deleted.
  const ScopedCollectionSetting mark_songs_unavailable(CollectionSettings::kMarkSongsUnavailable, false);
  // Only the requested scans find the moved file, not the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);

  for (const Scan scan : {Scan::Incremental, Scan::Periodic, Scan::Full, Scan::RescanSongs}) {

    SCOPED_TRACE(static_cast<int>(scan));

    // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
    QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
    ASSERT_TRUE(temp_dir.isValid());
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
    MakeReadable(temp_dir.filePath(u"01.mp3"_s));

    backend_->AddDirectory(temp_dir.path());
    const CollectionDirectory dir = backend_->GetAllDirectories().constLast();
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
    QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsMTimeUpdated, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
    watcher.AddDirectory(dir, CollectionSubdirectoryList());
    ASSERT_EQ(1, backend_->FindSongsInDirectory(dir.id).count());
    const Song song = backend_->FindSongsInDirectory(dir.id).constFirst();
    backend_->IncrementPlayCount(song.id());

    // The modification times are in seconds, the collection directory needs a new one to be scanned again.
    QThread::sleep(1);
    watcher.SetRescanPaused(true);
    ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"New"_s));
    ASSERT_TRUE(QFile::rename(temp_dir.filePath(u"01.mp3"_s), temp_dir.filePath(u"New/01.mp3"_s)));

    QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);
    switch (scan) {
      case Scan::Incremental:
        watcher.IncrementalScanAsync();
        break;
      case Scan::Periodic:
        CollectionWatcherTestAccess::SetLastScanTime(watcher, 0);
        CollectionWatcherTestAccess::IncrementalScanCheck(watcher);
        break;
      case Scan::Full:
        watcher.FullScanAsync();
        break;
      case Scan::RescanSongs:
        watcher.RescanSongsAsync(SongList() << song);
        break;
    }
    QCoreApplication::processEvents();
    EXPECT_EQ(0, spy_scan_started.count());

    // The collection gets the new path after the scan was requested.
    backend_->SongPathChanged(song, QFileInfo(temp_dir.filePath(u"New/01.mp3"_s)), dir.id);

    // The scan is done once when the rescan is resumed.
    watcher.SetRescanPaused(false);
    EXPECT_EQ(1, spy_scan_started.count());
    watcher.SetRescanPaused(false);
    EXPECT_EQ(1, spy_scan_started.count());

    const SongList songs = backend_->FindSongsInDirectory(dir.id);
    ASSERT_EQ(1, songs.count());
    EXPECT_EQ(song.id(), songs.constFirst().id());
    EXPECT_EQ(QUrl::fromLocalFile(temp_dir.filePath(u"New/01.mp3"_s)), songs.constFirst().url());
    EXPECT_EQ(1, songs.constFirst().playcount());

  }

}

// Regression test: rescanning songs used a transaction for each directory of the songs, each of them read all the songs of the collection directory, so rescanning several albums of a large collection took minutes.
TEST_F(CollectionWatcherTest, RescanSongsUsesOneScanForEachCollectionDirectory) {

  // Only the requested scan finds the added files, not the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QStringList album_paths = QStringList() << u"First/A"_s << u"First/B"_s << u"First/NotSelected"_s << u"Second/A"_s << u"Second/B"_s;
  for (const QString &album_path : album_paths) {
    ASSERT_TRUE(QDir(temp_dir.path()).mkpath(album_path));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(album_path + u"/01.mp3"_s)));
    MakeReadable(temp_dir.filePath(album_path + u"/01.mp3"_s));
  }
  backend_->AddDirectory(temp_dir.filePath(u"First"_s));
  backend_->AddDirectory(temp_dir.filePath(u"Second"_s));
  const CollectionDirectoryList dirs = backend_->GetAllDirectories();
  ASSERT_EQ(2, dirs.count());

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsMTimeUpdated, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  SongList selected_songs;
  for (const CollectionDirectory &dir : dirs) {
    watcher.AddDirectory(dir, CollectionSubdirectoryList());
    const SongList songs = backend_->FindSongsInDirectory(dir.id);
    for (const Song &song : songs) {
      if (!song.url().toLocalFile().contains(u"NotSelected"_s)) selected_songs << song;
    }
  }
  ASSERT_EQ(4, selected_songs.count());

  for (const QString &album_path : album_paths) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(album_path + u"/02.mp3"_s)));
    MakeReadable(temp_dir.filePath(album_path + u"/02.mp3"_s));
  }

  QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);
  watcher.RescanSongsAsync(selected_songs);
  QCoreApplication::processEvents();
  EXPECT_EQ(2, spy_scan_started.count());

  // The added files are found in the directories of the selected songs, but not in the other directory.
  QStringList added_files;
  for (const CollectionDirectory &dir : dirs) {
    const SongList songs = backend_->FindSongsInDirectory(dir.id);
    for (const Song &song : songs) {
      const QString filename = song.url().toLocalFile();
      if (filename.endsWith(u"02.mp3"_s)) added_files << QDir(temp_dir.path()).relativeFilePath(filename);
    }
  }
  added_files.sort();
  EXPECT_EQ(QStringList() << u"First/A/02.mp3"_s << u"First/B/02.mp3"_s << u"Second/A/02.mp3"_s << u"Second/B/02.mp3"_s, added_files);

}

// Regression test: the directories of songs with the path in another Unicode normalization form in the collection than the directory were not scanned when rescanning the songs, or on startup when the fingerprint or the loudness characteristics were missing.
TEST_F(CollectionWatcherTest, DirectoryOfSongInOtherNormalizationFormIsScanned) {

  // Only the requested scan finds the added files, not the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);

  const QString composed_name = u"Caf\u00e9"_s;
  const QString decomposed_name = composed_name.normalized(QString::NormalizationForm_D);
  const QList<QStringList> names = QList<QStringList>() << (QStringList() << composed_name << decomposed_name) << (QStringList() << decomposed_name << composed_name);
  int directory_id = 0;
  for (const QStringList &directory_and_song_name : names) {
    ++directory_id;
    // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
    QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
    ASSERT_TRUE(temp_dir.isValid());
    const QString directory_path = temp_dir.filePath(directory_and_song_name.at(0));
    ASSERT_TRUE(QDir(temp_dir.path()).mkdir(directory_and_song_name.at(0)));
    ASSERT_TRUE(QDir(temp_dir.path()).mkdir(u"Other"_s));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, directory_path + u"/01.mp3"_s));
    MakeReadable(directory_path + u"/01.mp3"_s);
    backend_->AddDirectory(temp_dir.path());

    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
    CollectionDirectory dir;
    dir.id = directory_id;
    dir.path = temp_dir.path();
    watcher.AddDirectory(dir, CollectionSubdirectoryList());
    SongList songs = backend_->FindSongsInDirectory(directory_id);
    ASSERT_EQ(1, songs.count());

    songs.first().set_url(QUrl::fromLocalFile(temp_dir.filePath(directory_and_song_name.at(1)) + u"/01.mp3"_s));
    backend_->AddOrUpdateSongs(songs);

#ifdef HAVE_SONGTRACKING
    {
      const ScopedCollectionSetting song_tracking(CollectionSettings::kSongTracking, true);
      CollectionWatcher incremental_watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
      EXPECT_FALSE(CollectionWatcherTestAccess::IsDirectoryUnchanged(incremental_watcher, directory_id, directory_path));
      EXPECT_TRUE(CollectionWatcherTestAccess::IsDirectoryUnchanged(incremental_watcher, directory_id, temp_dir.filePath(u"Other"_s)));
    }
#endif
#ifdef HAVE_EBUR128
    {
      const ScopedCollectionSetting loudness_analysis(CollectionSettings::kSongENUR128LoudnessAnalysis, true);
      CollectionWatcher incremental_watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
      EXPECT_FALSE(CollectionWatcherTestAccess::IsDirectoryUnchanged(incremental_watcher, directory_id, directory_path));
      EXPECT_TRUE(CollectionWatcherTestAccess::IsDirectoryUnchanged(incremental_watcher, directory_id, temp_dir.filePath(u"Other"_s)));
    }
#endif

    // The added file is found when the song is rescanned, and the song is kept.
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, directory_path + u"/02.mp3"_s));
    MakeReadable(directory_path + u"/02.mp3"_s);
    watcher.RescanSongsAsync(songs);
    QCoreApplication::processEvents();
    const SongList rescanned_songs = backend_->FindSongsInDirectory(directory_id);
    EXPECT_EQ(2, rescanned_songs.count());
    EXPECT_TRUE(backend_->GetSongById(songs.first().id()).is_valid());
  }

}

// Regression test: a directory added while the rescan was paused, like while files are organized, was scanned right away.
TEST_F(CollectionWatcherTest, AddedDirectoriesWaitForPausedRescan) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QStringList names = QStringList() << u"First"_s << u"Removed"_s;
  for (const QString &name : names) {
    ASSERT_TRUE(QDir(temp_dir.path()).mkdir(name));
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(name + u"/01.mp3"_s)));
    MakeReadable(temp_dir.filePath(name + u"/01.mp3"_s));
    backend_->AddDirectory(temp_dir.filePath(name));
  }
  const CollectionDirectoryList dirs = backend_->GetAllDirectories();
  ASSERT_EQ(2, dirs.count());

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);

  watcher.SetRescanPaused(true);
  for (const CollectionDirectory &dir : dirs) {
    watcher.AddDirectory(dir, CollectionSubdirectoryList());
  }
  EXPECT_EQ(0, spy_scan_started.count());
  EXPECT_EQ(0, backend_->GetAllSongs().count());

  // A directory which is removed again before the rescan is resumed is not scanned.
  watcher.RemoveDirectory(dirs.at(1));

  watcher.SetRescanPaused(false);
  EXPECT_EQ(1, spy_scan_started.count());
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(dirs.at(0).id, songs.constFirst().directory_id());

}

// A song which the scan for the overflow marks unavailable was last seen when the scan started, so it's not expired right away because it was last seen long ago.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowScanUpdatesLastSeen) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QStringList filenames = QStringList() << u"01.mp3"_s << u"02.mp3"_s;
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(filename)));
    ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(filename), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  }

  // Without monitoring, the deleted file is only found by the scan for the overflow, not by the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::UpdateLastSeen, &*backend_, &CollectionBackend::UpdateLastSeen);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(2, backend_->GetAllSongs().count());

  // The songs were last seen long ago.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET lastseen = 1").arg(QLatin1String(CollectionManager::kSongsTable))));
  }

  ASSERT_TRUE(QFile::remove(temp_dir.filePath(u"02.mp3"_s)));

  const qint64 scan_time = QDateTime::currentSecsSinceEpoch();
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  // The rescan of the changed paths and the scan for the overflow.
  ASSERT_TRUE(spy_compilations.wait(10000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(10000));
  }

  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(2, songs.count());
  for (const Song &song : songs) {
    EXPECT_EQ(song.url().toLocalFile() == temp_dir.filePath(u"02.mp3"_s), song.unavailable()) << song.url().toLocalFile().toStdString();
    EXPECT_GE(song.lastseen(), scan_time) << song.url().toLocalFile().toStdString();
  }

}

// A song which the rescan of a path changed before the overflow marks unavailable was last seen when the scans started too, the path is rescanned before the scan for the overflow.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowUpdatesLastSeenBeforeRescanningChangedPaths) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QStringList filenames = QStringList() << u"01.mp3"_s << u"02.mp3"_s;
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(filename)));
    ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(filename), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  }

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::UpdateLastSeen, &*backend_, &CollectionBackend::UpdateLastSeen);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(2, backend_->GetAllSongs().count());

  // The songs were last seen long ago.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET lastseen = 1").arg(QLatin1String(CollectionManager::kSongsTable))));
  }

  // The deletion is reported by the file system watcher, so the directory is queued for rescanning before the overflow.
  FileSystemWatcherInterface *fs_watcher = watcher.findChild<FileSystemWatcherInterface*>();
  ASSERT_TRUE(fs_watcher);
  QSignalSpy spy_path_changed(fs_watcher, &FileSystemWatcherInterface::PathChanged);
  ASSERT_TRUE(QFile::remove(temp_dir.filePath(u"02.mp3"_s)));
  ASSERT_TRUE(spy_path_changed.wait(5000));

  const qint64 scan_time = QDateTime::currentSecsSinceEpoch();
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  // The rescan of the changed paths and the scan for the overflow.
  ASSERT_TRUE(spy_compilations.wait(10000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(10000));
  }

  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(2, songs.count());
  for (const Song &song : songs) {
    EXPECT_EQ(song.url().toLocalFile() == temp_dir.filePath(u"02.mp3"_s), song.unavailable()) << song.url().toLocalFile().toStdString();
    EXPECT_GE(song.lastseen(), scan_time) << song.url().toLocalFile().toStdString();
  }

}

// A watched directory which didn't exist when the file system watcher overflowed, but was created again before the scan for the overflow, is watched again.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowWatchesDirectoryCreatedAgainBeforeScan) {

  QFile max_queued_events_file(u"/proc/sys/fs/inotify/max_queued_events"_s);
  const int max_queued_events = max_queued_events_file.open(QIODevice::ReadOnly) ? max_queued_events_file.readAll().trimmed().toInt() : -1;
  if (max_queued_events <= 0 || max_queued_events > 100000) {
    GTEST_SKIP() << "Can't overflow the inotify event queue, max_queued_events is" << max_queued_events;
  }

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  QDir root(temp_dir.path());
  ASSERT_TRUE(root.mkdir(u"Album"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Album/01.mp3"_s)));
  const QStringList filenames_to_change = QStringList() << temp_dir.filePath(u"a.jpg"_s) << temp_dir.filePath(u"b.jpg"_s);
  for (const QString &filename : filenames_to_change) {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  // Fill the event queue before the events are read, so the events for deleting the directory are lost.
  // The changes alternate between two files, the kernel only merges an event with the same event before it.
  for (int i = 0; i < max_queued_events; ++i) {
    const QFileDevice::Permissions permissions = (i / 2) % 2 == 0 ? (QFile::ReadOwner | QFile::WriteOwner) : (QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup);
    ASSERT_TRUE(QFile::setPermissions(filenames_to_change.value(i % 2), permissions));
  }
  ASSERT_TRUE(QDir(temp_dir.filePath(u"Album"_s)).removeRecursively());

  // The directory doesn't exist when the overflow is handled, it's created again before the scan for the overflow.
  FileSystemWatcherInterface *fs_watcher = watcher.findChild<FileSystemWatcherInterface*>();
  ASSERT_TRUE(fs_watcher);
  QSignalSpy spy_overflow(fs_watcher, &FileSystemWatcherInterface::Overflow);
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(spy_overflow.wait(5000));
  ASSERT_TRUE(root.mkdir(u"Album"_s));

  // The rescan of the changed paths and the scan for the overflow.
  ASSERT_TRUE(spy_compilations.wait(10000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(10000));
  }

  // A file added to the directory created again is found by watching it.
  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"Album/02.mp3"_s)));
  ASSERT_TRUE(spy_new_or_updated.wait(10000));
  QStringList filenames;
  const SongList songs = backend_->GetAllSongs();
  for (const Song &song : songs) {
    filenames << song.url().toLocalFile();
  }
  EXPECT_TRUE(filenames.contains(temp_dir.filePath(u"Album/02.mp3"_s)));

}

// A song which the incremental scan on startup marks unavailable is last seen when it became unavailable, so it's not expired right away when Strawberry wasn't started for a long time, for example when the drive with the music isn't mounted yet.
TEST_F(CollectionWatcherTest, StartupScanDoesNotExpireSongsLastSeenLongAgo) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QStringList filenames = QStringList() << u"01.mp3"_s << u"02.mp3"_s;
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(filename)));
    ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(filename), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  }

  backend_->AddDirectory(temp_dir.path());
  ASSERT_EQ(2, ScanDirectoryToCollection(temp_dir.path()).new_or_updated);
  ASSERT_EQ(2, backend_->GetAllSongs().count());

  // The songs were last seen by a scan long ago, and the subdirectory is rescanned on startup.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET lastseen = 1").arg(QLatin1String(CollectionManager::kSongsTable))));
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET mtime = 0").arg(QLatin1String(CollectionManager::kSubdirsTable))));
  }
  const CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(1);
  ASSERT_FALSE(subdirs.isEmpty());

  ASSERT_TRUE(QFile::remove(temp_dir.filePath(u"02.mp3"_s)));

  // The incremental scan on startup, with the default expiry of unavailable songs.
  const qint64 scan_time = QDateTime::currentSecsSinceEpoch();
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SongsReadded, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::UpdateLastSeen, &*backend_, &CollectionBackend::UpdateLastSeen);
  QSignalSpy spy_last_seen(&watcher, &CollectionWatcher::UpdateLastSeen);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, subdirs);
  ASSERT_EQ(1, spy_last_seen.count());

  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(2, songs.count());
  for (const Song &song : songs) {
    EXPECT_EQ(song.url().toLocalFile() == temp_dir.filePath(u"02.mp3"_s), song.unavailable()) << song.url().toLocalFile().toStdString();
    EXPECT_GE(song.lastseen(), scan_time) << song.url().toLocalFile().toStdString();
  }

}

// The play count of a song played while a scan is running isn't reverted by the scan, which only updates the songs when it's finished, with the songs it read when it started.
TEST_F(CollectionWatcherTest, ScanKeepsPlayCountChangedDuringScan) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
  ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(u"01.mp3"_s), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  backend_->AddDirectory(temp_dir.path());
  ASSERT_EQ(1, ScanDirectoryToCollection(temp_dir.path()).new_or_updated);
  SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  const int song_id = songs.first().id();
  const QString title = songs.first().title();
  ASSERT_FALSE(title.isEmpty());

  // The song is rescanned with the title from the file, which differs from the collection.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET title = 'Old title', mtime = 0").arg(QLatin1String(CollectionManager::kSongsTable))));
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET mtime = 0").arg(QLatin1String(CollectionManager::kSubdirsTable))));
  }
  const CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(1);
  ASSERT_FALSE(subdirs.isEmpty());

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  // The song is played after the scan read it, before the scan updates it.
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, [this, song_id]() { backend_->IncrementPlayCount(song_id); });
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QSignalSpy spy_new_or_updated(&watcher, &CollectionWatcher::NewOrUpdatedSongs);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, subdirs);
  ASSERT_EQ(1, spy_new_or_updated.count());

  songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(title, songs.first().title());
  EXPECT_EQ(1U, songs.first().playcount());

}

// After the scan for the overflow, the songs which are available again were last seen now, and the unavailable songs are expired like after the incremental scan.
TEST_F(CollectionWatcherTest, FileSystemWatcherOverflowScanUpdatesLastSeenAndExpiresAfterScan) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  const QStringList filenames = QStringList() << u"01.mp3"_s << u"02.mp3"_s;
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(filename)));
    ASSERT_TRUE(QFile::setPermissions(temp_dir.filePath(filename), QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  }

  // Without monitoring, the changes are only found by the scan for the overflow, not by the file system watcher.
  const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
  const ScopedCollectionSetting expire_unavailable_songs(CollectionSettings::kExpireUnavailableSongs, 1);

  backend_->AddDirectory(temp_dir.path());
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  // Like CollectionManager, songs which are restored without changes are marked available again.
  QObject::connect(&watcher, &CollectionWatcher::SongsReadded, &*backend_, &CollectionBackend::MarkSongsUnavailable);
  QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
  QObject::connect(&watcher, &CollectionWatcher::UpdateLastSeen, &*backend_, &CollectionBackend::UpdateLastSeen);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  ASSERT_EQ(2, backend_->GetAllSongs().count());

  // Both songs were unavailable since long ago, 01.mp3 is available again, 02.mp3 is still deleted.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET unavailable = 1, lastseen = 1").arg(QLatin1String(CollectionManager::kSongsTable))));
  }
  ASSERT_TRUE(QFile::remove(temp_dir.filePath(u"02.mp3"_s)));

  const qint64 scan_time = QDateTime::currentSecsSinceEpoch();
  QSignalSpy spy_compilations(&watcher, &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QMetaObject::invokeMethod(&watcher, "FileSystemWatcherOverflow"));
  // The rescan of the changed paths and the scan for the overflow.
  ASSERT_TRUE(spy_compilations.wait(10000));
  if (spy_compilations.count() < 2) {
    ASSERT_TRUE(spy_compilations.wait(10000));
  }

  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(temp_dir.filePath(u"01.mp3"_s), songs.first().url().toLocalFile());
  EXPECT_FALSE(songs.first().unavailable());
  EXPECT_GE(songs.first().lastseen(), scan_time);

}

// The periodic scan runs less than an hour after a day has passed since the last scan, not only at the next check a day later.
TEST_F(CollectionWatcherTest, PeriodicScanRunsADayAfterTheLastScan) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());
  QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);

  // The last scan finished a minute after a check of the timer, the checks after it are simulated by moving the time of the last scan back.
  const qint64 interval_secs = CollectionWatcherTestAccess::PeriodicScanInterval(watcher) / kMsecPerSec;
  ASSERT_GT(interval_secs, 60);
  qint64 secs_since_last_scan = 0;
  for (qint64 check = 1; check <= 2 * kSecsPerDay / interval_secs && spy_scan_started.isEmpty(); ++check) {
    secs_since_last_scan = (check * interval_secs) - 60;
    CollectionWatcherTestAccess::SetLastScanTime(watcher, QDateTime::currentSecsSinceEpoch() - secs_since_last_scan);
    CollectionWatcherTestAccess::IncrementalScanCheck(watcher);
  }
  ASSERT_EQ(1, spy_scan_started.count());
  EXPECT_GE(secs_since_last_scan, kSecsPerDay);
  EXPECT_LT(secs_since_last_scan, kSecsPerDay + 3600);

}

// A stopped scan didn't scan all directories, so it doesn't postpone the periodic scan.
TEST_F(CollectionWatcherTest, StoppedScanDoesNotPostponePeriodicScan) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = temp_dir.path();
  watcher.AddDirectory(dir, CollectionSubdirectoryList());

  const qint64 last_scan_time = QDateTime::currentSecsSinceEpoch() - kSecsPerDay - 60;
  CollectionWatcherTestAccess::SetLastScanTime(watcher, last_scan_time);

  // The scan is stopped when it starts, like with the stop button of the task.
  const QMetaObject::Connection connection = QObject::connect(&watcher, &CollectionWatcher::ScanStarted, &watcher, [&watcher]() { watcher.Stop(); }, Qt::DirectConnection);
  CollectionWatcherTestAccess::FullScan(watcher);
  QObject::disconnect(connection);
  EXPECT_EQ(last_scan_time, CollectionWatcherTestAccess::LastScanTime(watcher));

  // So the next check of the timer scans.
  QSignalSpy spy_scan_started(&watcher, &CollectionWatcher::ScanStarted);
  const qint64 scan_time = QDateTime::currentSecsSinceEpoch();
  CollectionWatcherTestAccess::IncrementalScanCheck(watcher);
  EXPECT_EQ(1, spy_scan_started.count());
  EXPECT_GE(CollectionWatcherTestAccess::LastScanTime(watcher), scan_time);

}

// An unreadable image matching the best cover art pattern isn't used, the readable image matching the next pattern is used, not the biggest image.
TEST_F(CollectionWatcherTest, UnreadableArtMatchingBestPatternUsesNextPattern) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
  // The default patterns are "front" and "cover".
  WriteFile(temp_dir.filePath(u"front.jpg"_s), QByteArray());
  if (HasFatalFailure()) return;
  QImage cover(16, 16, QImage::Format_RGB32);
  cover.fill(Qt::red);
  ASSERT_TRUE(cover.save(temp_dir.filePath(u"cover.png"_s), "PNG"));
  QImage folder(32, 32, QImage::Format_RGB32);
  folder.fill(Qt::blue);
  ASSERT_TRUE(folder.save(temp_dir.filePath(u"folder.png"_s), "PNG"));

  const SongList songs = ScanDirectory(temp_dir.path());
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(QUrl::fromLocalFile(temp_dir.filePath(u"cover.png"_s)), songs.first().art_automatic());

}

// When no image matching a cover art pattern can be read, the biggest readable image is used.
TEST_F(CollectionWatcherTest, UnreadableArtMatchingPatternUsesOtherImage) {

  // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
  QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
  WriteFile(temp_dir.filePath(u"cover.jpg"_s), "Not an image");
  if (HasFatalFailure()) return;
  QImage folder(16, 16, QImage::Format_RGB32);
  folder.fill(Qt::blue);
  ASSERT_TRUE(folder.save(temp_dir.filePath(u"folder.png"_s), "PNG"));

  const SongList songs = ScanDirectory(temp_dir.path());
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(QUrl::fromLocalFile(temp_dir.filePath(u"folder.png"_s)), songs.first().art_automatic());

}

// A cover art pattern matches an image whose file name is in another Unicode normalization form, like file names from macOS or a SMB share.
TEST_F(CollectionWatcherTest, ArtPatternMatchesFileNameInOtherNormalizationForm) {

  const QString composed = u"car\u00e1tula"_s;
  const QString decomposed = u"cara\u0301tula"_s;

  // The pattern in NFC and the file name in NFD, and the other way around.
  const QList<QPair<QString, QString>> patterns_and_filenames = QList<QPair<QString, QString>>() << qMakePair(composed, decomposed) << qMakePair(decomposed, composed);
  for (const QPair<QString, QString> &pattern_and_filename : patterns_and_filenames) {
    const ScopedCollectionSetting cover_art_patterns(CollectionSettings::kCoverArtPatterns, QStringList() << pattern_and_filename.first);

    // Not in the temporary directory, which is often a tmpfs, which the collection watcher ignores.
    QTemporaryDir temp_dir(QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s));
    ASSERT_TRUE(temp_dir.isValid());
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"01.mp3"_s)));
    const QString cover_filename = temp_dir.filePath(pattern_and_filename.second + u".png"_s);
    QImage cover(16, 16, QImage::Format_RGB32);
    cover.fill(Qt::red);
    ASSERT_TRUE(cover.save(cover_filename, "PNG"));
    // A bigger image, which is used when the pattern doesn't match.
    QImage folder(32, 32, QImage::Format_RGB32);
    folder.fill(Qt::blue);
    ASSERT_TRUE(folder.save(temp_dir.filePath(u"folder.png"_s), "PNG"));

    const SongList songs = ScanDirectory(temp_dir.path());
    ASSERT_EQ(1, songs.count());
    // Compared in NFC, on macOS Qt returns the file names of a directory in NFC, regardless of the form they were created in.
    EXPECT_EQ(cover_filename.normalized(QString::NormalizationForm_C), songs.first().art_automatic().toLocalFile().normalized(QString::NormalizationForm_C)) << pattern_and_filename.first.toStdString();
  }

}

#ifdef Q_OS_LINUX

// The tests of case-insensitive filesystems run in a case-insensitive directory given by this environment variable.
// CollectionWatcherTest.CaseInsensitiveFilesystem runs them on a case-insensitive tmpfs, mounted in a user and mount namespace, so it doesn't need root.
constexpr char kCaseInsensitiveDirEnv[] = "STRAWBERRY_TEST_CASE_INSENSITIVE_DIR";

// The collection backend and the tagger client are used to scan directories on the case-insensitive filesystem.
class CollectionWatcherCaseInsensitiveTest : public CollectionWatcherTest {
 protected:
  void SetUp() override {
    const QString case_insensitive_path = qEnvironmentVariable(kCaseInsensitiveDirEnv);
    if (case_insensitive_path.isEmpty()) {
      GTEST_SKIP() << "Runs on a case-insensitive filesystem from CollectionWatcherTest.CaseInsensitiveFilesystem.";
    }
    CollectionWatcherTest::SetUp();
    // The files are created in a directory of their own, which is removed afterwards, so nothing else in the directory is changed.
    temp_dir_ = std::make_unique<QTemporaryDir>(case_insensitive_path + u"/strawberry_test-XXXXXX"_s);
    ASSERT_TRUE(temp_dir_->isValid());
    ASSERT_TRUE(QDir().mkpath(temp_dir_->filePath(u"Data/Music/Album"_s)));
    // Make sure the directory really is case-insensitive.
    ASSERT_TRUE(QFileInfo(temp_dir_->filePath(u"DATA/MUSIC/ALBUM"_s)).isDir());
  }

  void TearDown() override {
    // The temporary directory is removed before the backend, the tagger client is stopped by the base class.
    temp_dir_.reset();
    if (backend_) CollectionWatcherTest::TearDown();
  }

  std::unique_ptr<QTemporaryDir> temp_dir_;
};

// Regression test: the target of the link has another case than the directory, so the canonical path of the target, which keeps its case, was not found in the paths of the directories above the link.
TEST_F(CollectionWatcherCaseInsensitiveTest, LinkToParentDirectoryInOtherCase) {

  const QString collection_path = temp_dir_->filePath(u"Data/Music"_s);
  const QString album_path = collection_path + u"/Album"_s;
  ASSERT_TRUE(QFile::link(temp_dir_->filePath(u"data"_s), album_path + u"/Up"_s));
  ASSERT_TRUE(QFile::link(temp_dir_->filePath(u"data/music/album"_s), album_path + u"/Self"_s));
  ASSERT_TRUE(QFileInfo(album_path + u"/Up"_s).isDir());
  ASSERT_TRUE(QFileInfo(album_path + u"/Self"_s).isDir());

  EXPECT_TRUE(CollectionWatcher::IsInsideLinkToParentDirectory(collection_path, album_path + u"/Up"_s));
  EXPECT_TRUE(CollectionWatcher::IsInsideLinkToParentDirectory(collection_path, album_path + u"/Up/Music/Album"_s));
  EXPECT_TRUE(CollectionWatcher::IsInsideLinkToParentDirectory(collection_path, album_path + u"/Self"_s));
  EXPECT_FALSE(CollectionWatcher::IsInsideLinkToParentDirectory(collection_path, album_path));

}

// Regression test: a directory renamed to another case still exists with the old name on a case-insensitive filesystem, so it was kept, and the directory with the new name was added too, then all its songs were in the collection twice.
TEST_F(CollectionWatcherCaseInsensitiveTest, DirectoryRenamedToOtherCaseIsNotDuplicated) {

  const QString collection_path = temp_dir_->filePath(u"Data/Music"_s);
  ASSERT_TRUE(QDir().mkpath(collection_path + u"/abba"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, collection_path + u"/abba/01.mp3"_s));
  MakeReadable(collection_path + u"/abba/01.mp3"_s);
  backend_->AddDirectory(collection_path);

  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  const auto scan = [this, &dir]() {
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    CollectionWatcherTestAccess::ScanAllFileSystems(watcher);
    QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
    QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
    QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
    QObject::connect(&watcher, &CollectionWatcher::SongsReadded, &*backend_, &CollectionBackend::MarkSongsUnavailable);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
    watcher.AddDirectory(dir, backend_->SubdirsInDirectory(dir.id));
  };

  scan();
  ASSERT_EQ(1, AvailableSongs().count());

  // The modification times are in seconds, the collection directory needs a new one to be scanned again.
  QThread::sleep(1);
  ASSERT_TRUE(QDir(collection_path).rename(u"abba"_s, u"ABBA"_s));
  ASSERT_TRUE(QDir(collection_path).entryList(QDir::Dirs | QDir::NoDotAndDotDot).contains(u"ABBA"_s));

  scan();
  const SongList songs = backend_->GetAllSongs();
  QStringList available_files;
  for (const Song &song : songs) {
    if (!song.unavailable()) available_files << song.url().toLocalFile();
  }
  EXPECT_EQ(QStringList() << collection_path + u"/ABBA/01.mp3"_s, available_files);
  QStringList subdir_paths;
  const CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(dir.id);
  for (const CollectionSubdirectory &subdir : subdirs) {
    subdir_paths << subdir.path;
  }
  EXPECT_FALSE(subdir_paths.contains(collection_path + u"/abba"_s)) << subdir_paths.join(u", "_s).toStdString();
  EXPECT_TRUE(subdir_paths.contains(collection_path + u"/ABBA"_s)) << subdir_paths.join(u", "_s).toStdString();

}

// The renamed directory keeps its modification time, it's only found by its parent, also when it's scanned before its parent.
TEST_F(CollectionWatcherCaseInsensitiveTest, DirectoryRenamedToOtherCaseIsNotDuplicatedWhenScannedBeforeParent) {

  const QString collection_path = temp_dir_->filePath(u"Data/Music"_s);
  ASSERT_TRUE(QDir().mkpath(collection_path + u"/abba"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, collection_path + u"/abba/01.mp3"_s));
  MakeReadable(collection_path + u"/abba/01.mp3"_s);
  backend_->AddDirectory(collection_path);

  CollectionDirectory dir;
  dir.id = 1;
  dir.path = collection_path;
  const auto scan = [this, &dir]() {
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagger_client_, backend_);
    CollectionWatcherTestAccess::ScanAllFileSystems(watcher);
    QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
    QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteMissingSongs);
    QObject::connect(&watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
    QObject::connect(&watcher, &CollectionWatcher::SongsReadded, &*backend_, &CollectionBackend::MarkSongsUnavailable);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
    QObject::connect(&watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
    CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(dir.id);
    std::reverse(subdirs.begin(), subdirs.end());
    watcher.AddDirectory(dir, subdirs);
  };

  scan();
  ASSERT_EQ(1, AvailableSongs().count());
  // The directories are scanned in reverse order, so the renamed directory is scanned before the collection directory.
  const CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(dir.id);
  qint64 abba_index = -1;
  qint64 collection_index = -1;
  for (qint64 i = 0; i < subdirs.count(); ++i) {
    if (subdirs[i].path == collection_path + u"/abba"_s) abba_index = i;
    if (subdirs[i].path == collection_path) collection_index = i;
  }
  ASSERT_NE(-1, abba_index);
  ASSERT_LT(collection_index, abba_index);

  // The modification times are in seconds, the collection directory needs a new one to be scanned again.
  QThread::sleep(1);
  ASSERT_TRUE(QDir(collection_path).rename(u"abba"_s, u"ABBA"_s));
  ASSERT_TRUE(QDir(collection_path).entryList(QDir::Dirs | QDir::NoDotAndDotDot).contains(u"ABBA"_s));
  ASSERT_EQ(subdirs[abba_index].mtime, QFileInfo(collection_path + u"/ABBA"_s).lastModified().toSecsSinceEpoch());

  scan();
  const SongList songs = backend_->GetAllSongs();
  QStringList available_files;
  for (const Song &song : songs) {
    if (!song.unavailable()) available_files << song.url().toLocalFile();
  }
  EXPECT_EQ(QStringList() << collection_path + u"/ABBA/01.mp3"_s, available_files);
  QStringList subdir_paths;
  const CollectionSubdirectoryList new_subdirs = backend_->SubdirsInDirectory(dir.id);
  for (const CollectionSubdirectory &subdir : new_subdirs) {
    subdir_paths << subdir.path;
  }
  EXPECT_FALSE(subdir_paths.contains(collection_path + u"/abba"_s)) << subdir_paths.join(u", "_s).toStdString();
  EXPECT_TRUE(subdir_paths.contains(collection_path + u"/ABBA"_s)) << subdir_paths.join(u", "_s).toStdString();

}

// Runs the tests of case-insensitive filesystems on a case-insensitive tmpfs, which Linux supports since 6.13, in a user and mount namespace.
TEST(CollectionWatcherCaseInsensitiveFilesystemTest, CaseInsensitiveFilesystem) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString mount_path = temp_dir.filePath(u"case-insensitive"_s);
  ASSERT_TRUE(QDir().mkpath(mount_path));
  // The tmpfs is only mounted in the namespace, so it's gone when the process in it exits.
  // A directory is case-insensitive when it's empty and the casefold flag is set on it.
  const QString script = u"mount -t tmpfs -o casefold tmpfs \"$1\" && mkdir \"$1/music\" && chattr +F \"$1/music\" || exit 77\n"_s
                         u"%1=\"$1/music\" exec \"$2\" --gtest_color=no --gtest_filter=CollectionWatcherCaseInsensitiveTest.*"_s.arg(QLatin1String(kCaseInsensitiveDirEnv));
  QProcess process;
  process.setProcessChannelMode(QProcess::MergedChannels);
  // The tests are run in one process, also when this test is run in shards.
  QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
  environment.remove(u"GTEST_TOTAL_SHARDS"_s);
  environment.remove(u"GTEST_SHARD_INDEX"_s);
  environment.remove(u"GTEST_SHARD_STATUS_FILE"_s);
  process.setProcessEnvironment(environment);
  process.start(u"unshare"_s, QStringList() << u"--user"_s << u"--map-root-user"_s << u"--mount"_s << u"sh"_s << u"-c"_s << script << u"sh"_s << mount_path << QCoreApplication::applicationFilePath());
  if (!process.waitForStarted()) {
    GTEST_SKIP() << "unshare is not available.";
  }
  ASSERT_TRUE(process.waitForFinished(60000));
  const QByteArray output = process.readAll();
  // unshare fails when user namespaces are not allowed, and the script exits with 77 when a case-insensitive tmpfs is not supported.
  if (process.exitCode() == 77 || !output.contains("CollectionWatcherCaseInsensitiveTest")) {
    GTEST_SKIP() << "No case-insensitive filesystem: " << output.toStdString();
  }
  EXPECT_EQ(0, process.exitCode()) << output.toStdString();
  EXPECT_TRUE(output.contains("[  PASSED  ] 3 tests.")) << output.toStdString();

}

#endif  // Q_OS_LINUX

}  // namespace
