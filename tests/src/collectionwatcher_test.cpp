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
#include <QFileInfo>
#include <QFile>
#include <QIODevice>
#include <QMap>
#include <QSignalSpy>
#include <QHash>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QCoreApplication>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QTemporaryDir>
#include <QProcess>
#include <QProcessEnvironment>
#include <QThread>
#include <QSqlDatabase>
#include <QSqlQuery>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "tagreader/tagreaderclient.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "collection/collectiondirectory.h"
#include "collection/collectionwatcher.h"
#include "core/filesystemwatcherinterface.h"
#include "constants/collectionsettings.h"
#include "core/settings.h"
#ifdef HAVE_NAS
#  include <functional>
#  include <QElapsedTimer>
#  include <QEventLoop>
#  include <QProcess>
#  include <QUuid>
#  include "core/nasfileengine.h"
#endif

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

// clazy:excludeall=non-pod-global-static,returning-void-expression

namespace {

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

class CollectionWatcherTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // For the fingerprints with Chromaprint.
    gst_init(nullptr, nullptr);
    tagreader_client_thread_ = new QThread();
    tagreader_client_ = SharedPtr<TagReaderClient>(new TagReaderClient(), [](TagReaderClient *tagreader_client) { tagreader_client->deleteLater(); });
    tagreader_client_->moveToThread(tagreader_client_thread_);
    tagreader_client_thread_->start();

    task_manager_ = make_shared<TaskManager>();
    database_ = make_shared<MemoryDatabase>(nullptr);
    backend_ = make_shared<CollectionBackend>();
    backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  }

  void TearDown() override {
    backend_.reset();
    database_.reset();
    tagreader_client_.reset();
    tagreader_client_thread_->exit();
    tagreader_client_thread_->wait(5000);
    delete tagreader_client_thread_;
  }

  // Scans the directory like a newly added collection directory, and returns the songs found.
  SongList ScanDirectory(const QString &path) {
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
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
    CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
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
    QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteSongs);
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

  QThread *tagreader_client_thread_ = nullptr;
  SharedPtr<TagReaderClient> tagreader_client_;
  SharedPtr<TaskManager> task_manager_;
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
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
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
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteSongs);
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

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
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
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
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
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
  watcher.ReloadSettingsAsync();
  QCoreApplication::processEvents();
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteSongs);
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
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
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
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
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
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteSongs);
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
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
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
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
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
  ASSERT_TRUE(spy_compilations.wait(10000));
  EXPECT_EQ(0, spy_scan_started.count());
  EXPECT_EQ(1, backend_->GetAllSongs().count());

  watcher.SetRescanPaused(false);
  EXPECT_EQ(2, backend_->GetAllSongs().count());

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
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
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
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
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
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
  QObject::connect(&watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
  QObject::connect(&watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteSongs);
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
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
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

  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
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
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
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

#ifdef HAVE_NAS
TEST_F(CollectionWatcherTest, OfflineNasDoesNotDeleteOrExpireExistingSongs) {
  Nas::Install();
  Nas::SetLocations({});
  const QString path = QStringLiteral("/strawberry-nas/12345678-1234-1234-1234-123456789abc");
  backend_->AddDirectory(path);
  Song song;
  song.Init(u"Existing NAS track"_s, u"Test artist"_s, u"Test album"_s, 1000000000);
  song.set_source(Song::Source::Collection);
  song.set_directory_id(1);
  song.set_url(QUrl::fromLocalFile(path + u"/track.mp3"_s));
  song.set_filetype(Song::FileType::MPEG);
  backend_->AddOrUpdateSongs({song});
  ASSERT_EQ(backend_->GetAllSongs().size(), 1);
  const ScopedCollectionSetting startup_scan(CollectionSettings::kStartupScan, true);
  const ScopedCollectionSetting expire_songs(CollectionSettings::kExpireUnavailableSongs, 1);
  CollectionWatcher watcher(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
  QSignalSpy deleted(&watcher, &CollectionWatcher::SongsDeleted);
  QSignalSpy unavailable(&watcher, &CollectionWatcher::SongsUnavailable);
  QSignalSpy last_seen(&watcher, &CollectionWatcher::UpdateLastSeen);
  const quint64 before = Nas::FailureSerial();
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = path;
  watcher.AddDirectory(dir, {});
  EXPECT_GT(Nas::FailureSerial(), before);
  EXPECT_EQ(deleted.count(), 0);
  EXPECT_EQ(unavailable.count(), 0);
  EXPECT_EQ(last_seen.count(), 0);
  EXPECT_EQ(backend_->GetAllSongs().size(), 1);
}

// Monitors a NAS folder served by the loopback SMB2 fixture, whose files the tests change directly.
class CollectionWatcherNasTest : public CollectionWatcherTest {
 protected:
  void SetUp() override {
    python_ = qEnvironmentVariable("STRAWBERRY_NAS_TEST_PYTHON");
    if (python_.isEmpty()) GTEST_SKIP() << "Set STRAWBERRY_NAS_TEST_PYTHON to an interpreter with impacket for loopback SMB2 integration tests";
    CollectionWatcherTest::SetUp();
    ASSERT_TRUE(root_.isValid());
    location_ = {QUuid::createUuid().toString(QUuid::WithoutBraces), QString(), u"music"_s, u"album"_s, u"strawberry-test"_s, u"fixture-only"_s, QString()};
    Nas::Install();
    StartServer();
    backend_->AddDirectory(location_.path());
  }
  void TearDown() override {
    if (python_.isEmpty()) return;
    watcher_.reset();
    StopServer();
    Nas::SetLocations({});
    CollectionWatcherTest::TearDown();
  }

  // A port of 0 starts the server on a new port, which changes the NAS location.
  void StartServer(const int port = 0) {
    const QString script = QFileInfo(QString::fromUtf8(__FILE__)).dir().absoluteFilePath(u"../data/nas_server.py"_s);
    server_.start(python_, {script, root_.path(), QString::number(port)});
    ASSERT_TRUE(server_.waitForStarted(5000));
    ASSERT_TRUE(server_.waitForReadyRead(10000)) << server_.readAllStandardError().constData();
    bool ok = false;
    port_ = server_.readLine().trimmed().toInt(&ok);
    ASSERT_TRUE(ok);
    location_.server = u"127.0.0.1:"_s + QString::number(port_);
    Nas::SetLocations({location_});
  }
  void StopServer() {
    server_.closeWriteChannel();
    if (server_.state() != QProcess::NotRunning && !server_.waitForFinished(3000)) {
      server_.terminate();
      if (!server_.waitForFinished(3000)) { server_.kill(); server_.waitForFinished(3000); }
    }
  }
  void FixtureCommand(const QByteArray &command) {
    server_.write(command + '\n');
    ASSERT_TRUE(server_.waitForReadyRead(5000));
    server_.readLine();
  }
  // The number of sessions the fixture has negotiated.
  int FixtureSessions() {
    server_.write("stats\n");
    if (!server_.waitForReadyRead(5000)) return -1;
    return QJsonDocument::fromJson(server_.readLine()).object().value(u"negotiate"_s).toInt(-1);
  }

  // Scans the NAS folder like a new collection directory, with the watcher connected to the collection backend like CollectionManager does.
  void StartWatcher(const int songs = 3) {
    watcher_ = std::make_unique<CollectionWatcher>(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
    CollectionWatcher *watcher = watcher_.get();
    QObject::connect(watcher, &CollectionWatcher::NewOrUpdatedSongs, &*backend_, &CollectionBackend::AddOrUpdateScannedSongs);
    QObject::connect(watcher, &CollectionWatcher::SongsMTimeUpdated, &*backend_, &CollectionBackend::UpdateMTimesOnly);
    QObject::connect(watcher, &CollectionWatcher::SongsDeleted, &*backend_, &CollectionBackend::DeleteSongs);
    QObject::connect(watcher, &CollectionWatcher::SongsUnavailable, &*backend_, &CollectionBackend::MarkSongsUnavailable);
    QObject::connect(watcher, &CollectionWatcher::SongsReadded, &*backend_, &CollectionBackend::MarkSongsUnavailable);
    QObject::connect(watcher, &CollectionWatcher::SubdirsDiscovered, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
    QObject::connect(watcher, &CollectionWatcher::SubdirsMTimeUpdated, &*backend_, &CollectionBackend::AddOrUpdateSubdirs);
    QObject::connect(watcher, &CollectionWatcher::SubdirsDeleted, &*backend_, &CollectionBackend::DeleteSubdirs);
    CollectionDirectory dir;
    dir.id = 1;
    dir.path = location_.path();
    QSignalSpy scanned(watcher, &CollectionWatcher::CompilationsNeedUpdating);
    watcher->AddDirectory(dir, {});
    ASSERT_EQ(songs, backend_->GetAllSongs().count());
    // The monitor reconciles the folder once its handle is open, the tests change the files after that.
    ASSERT_TRUE(WaitForScans(scanned, 2, 10000));
  }

  bool WaitForScans(const QSignalSpy &scanned, const qsizetype count, const int timeout_ms) {
    QElapsedTimer timer;
    timer.start();
    while (scanned.count() < count && timer.elapsed() < timeout_ms) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
      QThread::msleep(50);
    }
    return scanned.count() >= count;
  }

  // Returns the song of the file below the NAS folder, or an invalid song.
  Song NasSong(const QString &relative_path) const {
    const SongList songs = backend_->GetAllSongs();
    for (const Song &song : songs) {
      if (song.url().toLocalFile() == location_.path() + u'/' + relative_path) return song;
    }
    return Song();
  }

  // Waits until the monitor has changed the song, processing the scans it requests.
  bool WaitForSong(const QString &relative_path, const std::function<bool(const Song &song)> &condition, const int timeout_ms) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeout_ms) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
      if (condition(NasSong(relative_path))) return true;
      QThread::msleep(50);
    }
    return false;
  }

  // Changes the file in place with a different size, keeping the modification times of the file and its folder.
  void ChangeInPlace(const QString &relative_path) {
    const QString filename = root_.filePath(u"album/"_s + relative_path);
    const QString folder = QFileInfo(filename).path();
    const QDateTime file_mtime = QFileInfo(filename).lastModified();
    const QDateTime folder_mtime = QFileInfo(folder).lastModified();
    WriteWavFile(filename, 7, 1);
    SetModificationTime(filename, file_mtime);
    ASSERT_EQ(folder_mtime, QFileInfo(folder).lastModified());
  }

  QString python_;
  QTemporaryDir root_{QDir::current().filePath(u"collectionwatcher_test-XXXXXX"_s)};
  QProcess server_;
  int port_ = 0;
  Nas::Location location_;
  std::unique_ptr<CollectionWatcher> watcher_;
};

TEST_F(CollectionWatcherNasTest, AuthenticationFailurePausesMonitorUntilLocationChanges) {
  const ScopedCollectionSetting monitor_enabled(CollectionSettings::kMonitor, true);
  Nas::Location invalid = location_;
  invalid.password = u"incorrect-fixture"_s;
  Nas::SetLocations({invalid});

  watcher_ = std::make_unique<CollectionWatcher>(Song::Source::Collection, task_manager_, tagreader_client_, backend_);
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = location_.path();
  watcher_->AddDirectory(dir, {});

  QThread::msleep(1000);
  const int initial_sessions = FixtureSessions();
  ASSERT_GT(initial_sessions, 0);
  QThread::msleep(6000);
  EXPECT_EQ(FixtureSessions(), initial_sessions);

  Nas::SetLocations({location_});
  QElapsedTimer timer;
  timer.start();
  int resumed_sessions = initial_sessions;
  while (resumed_sessions <= initial_sessions && timer.elapsed() < 5000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
    QThread::msleep(50);
    resumed_sessions = FixtureSessions();
  }
  EXPECT_GT(resumed_sessions, initial_sessions);
}

TEST_F(CollectionWatcherNasTest, NotifiedAdditionIsScanned) {
  FixtureCommand("notify hold");
  StartWatcher();
  ASSERT_TRUE(QFile::copy(root_.filePath(u"album/track.wav"_s), root_.filePath(u"album/first/new.wav"_s)));
  FixtureCommand("name first/new.wav");
  FixtureCommand("notify change once");
  EXPECT_TRUE(WaitForSong(u"first/new.wav"_s, [](const Song &song) { return song.is_valid() && !song.unavailable(); }, 20000));
  EXPECT_EQ(4, backend_->GetAllSongs().count());
}

TEST_F(CollectionWatcherNasTest, NotifiedRemovalIsScanned) {
  FixtureCommand("notify hold");
  StartWatcher();
  ASSERT_TRUE(QFile::remove(root_.filePath(u"album/second/track.wav"_s)));
  FixtureCommand("name second/track.wav");
  FixtureCommand("notify change once");
  EXPECT_TRUE(WaitForSong(u"second/track.wav"_s, [](const Song &song) { return !song.is_valid() || song.unavailable(); }, 20000));
  EXPECT_TRUE(NasSong(u"first/track.wav"_s).is_valid());
}

// A notification rescans only the notified folder, with the metadata of its listing instead of a session per known file.
TEST_F(CollectionWatcherNasTest, NotifiedRescanReusesListing) {
  for (int i = 0; i < 16; ++i) {
    ASSERT_TRUE(QFile::copy(root_.filePath(u"album/track.wav"_s), root_.filePath(u"album/first/copy-%1.wav"_s.arg(i))));
  }
  FixtureCommand("notify queue");
  StartWatcher(19);
  const int sessions = FixtureSessions();
  ASSERT_GE(sessions, 0);
  // Not reported, the notification only names the folder "first", so a change here is not scanned.
  ChangeInPlace(u"second/track.wav"_s);
  ASSERT_TRUE(QFile::copy(root_.filePath(u"album/track.wav"_s), root_.filePath(u"album/first/new.wav"_s)));
  FixtureCommand("name first/new.wav");
  FixtureCommand("event");
  EXPECT_TRUE(WaitForSong(u"first/new.wav"_s, [](const Song &song) { return song.is_valid() && !song.unavailable(); }, 20000));
  EXPECT_LT(FixtureSessions() - sessions, 16);
  EXPECT_EQ(8000, NasSong(u"second/track.wav"_s).samplerate());
}

// After lost notifications, all folders are scanned, so an in-place change which only changed the size of a file is found.
TEST_F(CollectionWatcherNasTest, OverflowReconcilesInPlaceChanges) {
  FixtureCommand("notify hold");
  StartWatcher();
  ASSERT_EQ(8000, NasSong(u"first/track.wav"_s).samplerate());
  ChangeInPlace(u"first/track.wav"_s);
  FixtureCommand("notify overflow once");
  EXPECT_TRUE(WaitForSong(u"first/track.wav"_s, [](const Song &song) { return song.samplerate() == 44100; }, 20000));
}

// Without change notifications, the folder is scanned at the interval of the setting, at least one minute.
TEST_F(CollectionWatcherNasTest, UnsupportedNotificationsFallBackToPolling) {
  const ScopedCollectionSetting polling(CollectionSettings::kNasPollingMinutes, 1);
  StartWatcher();
  ASSERT_TRUE(QFile::copy(root_.filePath(u"album/track.wav"_s), root_.filePath(u"album/second/new.wav"_s)));
  QElapsedTimer timer;
  timer.start();
  EXPECT_TRUE(WaitForSong(u"second/new.wav"_s, [](const Song &song) { return song.is_valid(); }, 90000));
  EXPECT_GE(timer.elapsed(), 50000);
}

// Changes made while the NAS can't be reached are found after reconnecting, and nothing is deleted while it's away.
TEST_F(CollectionWatcherNasTest, ReconnectReconcilesWithoutDeletingSongs) {
  FixtureCommand("notify hold");
  StartWatcher();
  QSignalSpy deleted(watcher_.get(), &CollectionWatcher::SongsDeleted);
  QSignalSpy unavailable(watcher_.get(), &CollectionWatcher::SongsUnavailable);
  server_.terminate();
  ASSERT_TRUE(server_.waitForFinished(3000));
  ASSERT_TRUE(QFile::copy(root_.filePath(u"album/track.wav"_s), root_.filePath(u"album/first/offline.wav"_s)));
  ChangeInPlace(u"second/track.wav"_s);
  // The monitor notices the disconnect, and retries without scanning while the NAS is away.
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < 3000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
    QThread::msleep(50);
  }
  EXPECT_EQ(3, backend_->GetAllSongs().count());
  StartServer();
  EXPECT_TRUE(WaitForSong(u"first/offline.wav"_s, [](const Song &song) { return song.is_valid(); }, 30000));
  EXPECT_TRUE(WaitForSong(u"second/track.wav"_s, [](const Song &song) { return song.samplerate() == 44100; }, 5000));
  EXPECT_EQ(0, deleted.count());
  EXPECT_EQ(0, unavailable.count());
  int unavailable_songs = 0;
  AvailableSongs(&unavailable_songs);
  EXPECT_EQ(0, unavailable_songs);
  EXPECT_EQ(4, backend_->GetAllSongs().count());
}

// A notified scan which is cancelled is retried, its results were discarded.
TEST_F(CollectionWatcherNasTest, CancelledScanIsRetried) {
  FixtureCommand("notify queue");
  StartWatcher();
  int cancelled_task = -1;
  QObject::connect(watcher_.get(), &CollectionWatcher::ScanStarted, watcher_.get(), [this, &cancelled_task](const int task_id) {
    if (cancelled_task != -1) return;
    cancelled_task = task_id;
    task_manager_->RequestTaskCancellation(task_id);
  });
  QSignalSpy scanned(watcher_.get(), &CollectionWatcher::CompilationsNeedUpdating);
  ASSERT_TRUE(QFile::copy(root_.filePath(u"album/track.wav"_s), root_.filePath(u"album/first/new.wav"_s)));
  FixtureCommand("name first/new.wav");
  FixtureCommand("event");
  ASSERT_TRUE(WaitForScans(scanned, 1, 10000));
  EXPECT_NE(-1, cancelled_task);
  EXPECT_FALSE(NasSong(u"first/new.wav"_s).is_valid());
  EXPECT_TRUE(WaitForSong(u"first/new.wav"_s, [](const Song &song) { return song.is_valid() && !song.unavailable(); }, 20000));
}

// A cancelled rescan of a notified folder is retried as a rescan of that folder, not as a full reconcile.
TEST_F(CollectionWatcherNasTest, CancelledPartialRescanIsRetriedAsPartialScan) {
  for (int i = 0; i < 16; ++i) {
    ASSERT_TRUE(QFile::copy(root_.filePath(u"album/track.wav"_s), root_.filePath(u"album/second/copy-%1.wav"_s.arg(i))));
  }
  FixtureCommand("notify queue");
  StartWatcher(19);
  int cancelled_task = -1;
  QObject::connect(watcher_.get(), &CollectionWatcher::ScanStarted, watcher_.get(), [this, &cancelled_task](const int task_id) {
    if (cancelled_task != -1) return;
    cancelled_task = task_id;
    task_manager_->RequestTaskCancellation(task_id);
  });
  const int sessions = FixtureSessions();
  ASSERT_GE(sessions, 0);
  // Only found by a full reconcile.
  ChangeInPlace(u"second/track.wav"_s);
  ASSERT_TRUE(QFile::copy(root_.filePath(u"album/track.wav"_s), root_.filePath(u"album/first/new.wav"_s)));
  FixtureCommand("name first/new.wav");
  FixtureCommand("event");
  EXPECT_TRUE(WaitForSong(u"first/new.wav"_s, [](const Song &song) { return song.is_valid() && !song.unavailable(); }, 30000));
  EXPECT_NE(-1, cancelled_task);
  EXPECT_LT(FixtureSessions() - sessions, 16);
  EXPECT_EQ(8000, NasSong(u"second/track.wav"_s).samplerate());
}

// Suspended monitors, like on Android in the background, notice nothing, and catch up with the changes made meanwhile when started again.
TEST_F(CollectionWatcherNasTest, SuspendedMonitorsCatchUpWhenResumed) {
  FixtureCommand("notify queue");
  StartWatcher();
  watcher_->SetNasMonitorsSuspendedAsync(true);
  QCoreApplication::processEvents();
  ASSERT_TRUE(QFile::copy(root_.filePath(u"album/track.wav"_s), root_.filePath(u"album/first/background.wav"_s)));
  FixtureCommand("name first/background.wav");
  FixtureCommand("event");
  EXPECT_FALSE(WaitForSong(u"first/background.wav"_s, [](const Song &song) { return song.is_valid(); }, 5000));
  // State changes which arrive while the monitors are stopping or starting are applied in order.
  watcher_->SetNasMonitorsSuspendedAsync(false);
  watcher_->SetNasMonitorsSuspendedAsync(true);
  watcher_->SetNasMonitorsSuspendedAsync(false);
  EXPECT_TRUE(WaitForSong(u"first/background.wav"_s, [](const Song &song) { return song.is_valid() && !song.unavailable(); }, 20000));
}

// Suspending while a scan runs stops it, so the monitors start again promptly instead of after the whole scan.
TEST_F(CollectionWatcherNasTest, SuspendDuringScanResumesPromptly) {
  FixtureCommand("notify hold");
  StartWatcher();
  bool suspended = false;
  QObject::connect(watcher_.get(), &CollectionWatcher::ScanStarted, watcher_.get(), [this, &suspended](const int) {
    if (suspended) return;
    suspended = true;
    // Like hiding the app and showing it again while the scan runs, the change made meanwhile is found by the catch-up.
    QFile::copy(root_.filePath(u"album/track.wav"_s), root_.filePath(u"album/first/background.wav"_s));
    watcher_->SetNasMonitorsSuspendedAsync(true);
    watcher_->SetNasMonitorsSuspendedAsync(false);
  });
  // Only found if the reconcile which is stopped runs to the end.
  ChangeInPlace(u"second/track.wav"_s);
  FixtureCommand("notify overflow once");
  EXPECT_TRUE(WaitForSong(u"first/background.wav"_s, [](const Song &song) { return song.is_valid() && !song.unavailable(); }, 20000));
  EXPECT_TRUE(suspended);
  EXPECT_EQ(8000, NasSong(u"second/track.wav"_s).samplerate());
}

// The catch-up after resuming only scans the folders whose modification time changed, like the update on startup.
TEST_F(CollectionWatcherNasTest, ResumeCatchUpScansOnlyChangedFolders) {
  for (int i = 0; i < 16; ++i) {
    ASSERT_TRUE(QFile::copy(root_.filePath(u"album/track.wav"_s), root_.filePath(u"album/second/copy-%1.wav"_s.arg(i))));
  }
  FixtureCommand("notify queue");
  StartWatcher(19);
  watcher_->SetNasMonitorsSuspendedAsync(true);
  QCoreApplication::processEvents();
  const int sessions = FixtureSessions();
  ASSERT_GE(sessions, 0);
  // An in-place change made while suspended waits for the next full reconcile.
  ChangeInPlace(u"second/track.wav"_s);
  ASSERT_TRUE(QFile::copy(root_.filePath(u"album/track.wav"_s), root_.filePath(u"album/first/background.wav"_s)));
  watcher_->SetNasMonitorsSuspendedAsync(false);
  EXPECT_TRUE(WaitForSong(u"first/background.wav"_s, [](const Song &song) { return song.is_valid() && !song.unavailable(); }, 20000));
  EXPECT_LT(FixtureSessions() - sessions, 16);
  EXPECT_EQ(8000, NasSong(u"second/track.wav"_s).samplerate());
}

// A NAS which can't be reached when monitoring is enabled again is reconciled once it can.
TEST_F(CollectionWatcherNasTest, RestartReconcilesOfflineNas) {
  FixtureCommand("notify queue");
  StartWatcher();
  {
    const ScopedCollectionSetting monitor_disabled(CollectionSettings::kMonitor, false);
    watcher_->ReloadSettingsAsync();
    QCoreApplication::processEvents();
  }
  StopServer();
  ASSERT_TRUE(QFile::copy(root_.filePath(u"album/track.wav"_s), root_.filePath(u"album/first/offline.wav"_s)));
  watcher_->ReloadSettingsAsync();
  QCoreApplication::processEvents();
  // The same port, so the location doesn't change and only the restarted monitor can reconcile.
  QThread::msleep(1000);
  StartServer(port_);
  EXPECT_TRUE(WaitForSong(u"first/offline.wav"_s, [](const Song &song) { return song.is_valid(); }, 30000));
}
#endif
#ifdef Q_OS_LINUX

// The tests of case-insensitive filesystems run in a case-insensitive directory given by this environment variable.
// CollectionWatcherTest.CaseInsensitiveFilesystem runs them on a case-insensitive tmpfs, mounted in a user and mount namespace, so it doesn't need root.
constexpr char kCaseInsensitiveDirEnv[] = "STRAWBERRY_TEST_CASE_INSENSITIVE_DIR";

class CollectionWatcherCaseInsensitiveTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const QString case_insensitive_path = qEnvironmentVariable(kCaseInsensitiveDirEnv);
    if (case_insensitive_path.isEmpty()) {
      GTEST_SKIP() << "Runs on a case-insensitive filesystem from CollectionWatcherTest.CaseInsensitiveFilesystem.";
    }
    // The files are created in a directory of their own, which is removed afterwards, so nothing else in the directory is changed.
    temp_dir_ = std::make_unique<QTemporaryDir>(case_insensitive_path + u"/strawberry_test-XXXXXX"_s);
    ASSERT_TRUE(temp_dir_->isValid());
    ASSERT_TRUE(QDir().mkpath(temp_dir_->filePath(u"Data/Music/Album"_s)));
    // Make sure the directory really is case-insensitive.
    ASSERT_TRUE(QFileInfo(temp_dir_->filePath(u"DATA/MUSIC/ALBUM"_s)).isDir());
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
  EXPECT_TRUE(output.contains("[  PASSED  ] 1 test.")) << output.toStdString();

}

#endif  // Q_OS_LINUX

}  // namespace
