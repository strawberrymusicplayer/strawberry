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

#include <limits>
#include <memory>
#include <functional>
#include <algorithm>
#include <utility>
#include <optional>

#include "gtest_include.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSet>
#include <QPair>
#include <QSignalSpy>
#include <QUrl>
#include <QStringList>
#include <QDateTime>
#include <QSqlQuery>
#include <QSqlDatabase>
#include <QThread>
#include <QtDebug>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/song.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "utilities/coverutils.h"
#include "constants/timeconstants.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"

using namespace Qt::Literals::StringLiterals;
using std::make_unique;
using std::make_shared;

// clazy:excludeall=non-pod-global-static,returning-void-expression

namespace {

class CollectionBackendTest : public ::testing::Test {
 protected:
  void SetUp() override {
    database_ = make_shared<MemoryDatabase>(nullptr);
    backend_ = make_unique<CollectionBackend>();
    backend_->Init(database_, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  }

  static Song MakeDummySong(int directory_id) {
    // Returns a valid song with all the required fields set
    Song ret;
    ret.set_directory_id(directory_id);
    ret.set_url(QUrl::fromLocalFile(u"foo.flac"_s));
    ret.set_mtime(1);
    ret.set_ctime(1);
    ret.set_filesize(1);
    return ret;
  }

  // An album in one directory with songs by different artists, "Bad" is between the others.
  static SongList MakeCompilationSongs() {
    SongList songs;
    const QStringList titles = QStringList() << u"First"_s << u"Bad"_s << u"Last"_s;
    for (const QString &title : titles) {
      Song song = MakeDummySong(1);
      song.set_title(title);
      song.set_artist(u"Artist "_s + title);
      song.set_album(u"Album"_s);
      song.set_url(QUrl::fromLocalFile(u"/tmp/album/"_s + title + u".flac"_s));
      songs << song;
    }
    return songs;
  }

  static CollectionSubdirectory Subdir(const int directory_id, const QString &path) {
    CollectionSubdirectory subdir;
    subdir.directory_id = directory_id;
    subdir.path = path;
    subdir.mtime = 1;
    return subdir;
  }

  SharedPtr<Database> database_;
  ScopedPtr<CollectionBackend> backend_;
};

TEST_F(CollectionBackendTest, EmptyDatabase) {

  // Check the database is empty to start with
  QStringList artists = backend_->GetAllArtists();
  EXPECT_TRUE(artists.isEmpty());

  CollectionBackend::AlbumList albums = backend_->GetAllAlbums();
  EXPECT_TRUE(albums.isEmpty());

}

TEST_F(CollectionBackendTest, AddDirectory) {

  QSignalSpy spy(&*backend_, &CollectionBackend::DirectoryAdded);

  backend_->AddDirectory(u"/tmp"_s);

  // Check the signal was emitted correctly
  ASSERT_EQ(1, spy.count());
  CollectionDirectory dir = spy[0][0].value<CollectionDirectory>();
  EXPECT_EQ(u"/tmp"_s, dir.path);
  EXPECT_EQ(1, dir.id);
  EXPECT_EQ(0, spy[0][1].value<CollectionSubdirectoryList>().size());

}

TEST_F(CollectionBackendTest, RemoveDirectory) {

  // Add a directory
  CollectionDirectory dir;
  dir.id = 1;
  dir.path = u"/tmp"_s;
  backend_->AddDirectory(dir.path);

  QSignalSpy spy(&*backend_, &CollectionBackend::DirectoryDeleted);

  // Remove the directory again
  backend_->RemoveDirectory(dir);

  // Check the signal was emitted correctly
  ASSERT_EQ(1, spy.count());
  dir = spy[0][0].value<CollectionDirectory>();
  EXPECT_EQ(u"/tmp"_s, dir.path);
  EXPECT_EQ(1, dir.id);

}

// Regression test: a directory removed twice, like when the settings were saved again before it was known that it was removed, also removed the directory added since then, which got its ID.
TEST_F(CollectionBackendTest, DirectoryRemovedTwiceDoesNotRemoveDirectoryWithItsID) {

  backend_->AddDirectory(u"/music/removed"_s);
  const CollectionDirectoryList removed_dirs = backend_->GetAllDirectories();
  ASSERT_EQ(1, removed_dirs.count());
  const CollectionDirectory removed_dir = removed_dirs.constFirst();
  backend_->RemoveDirectory(removed_dir);

  backend_->AddDirectory(u"/music/added"_s);
  const CollectionDirectoryList added_dirs = backend_->GetAllDirectories();
  ASSERT_EQ(1, added_dirs.count());
  const CollectionDirectory added_dir = added_dirs.constFirst();
  ASSERT_EQ(removed_dir.id, added_dir.id);
  Song song = MakeDummySong(added_dir.id);
  song.set_url(QUrl::fromLocalFile(u"/music/added/song.flac"_s));
  backend_->AddOrUpdateSongs(SongList() << song);
  backend_->AddOrUpdateSubdirs(CollectionSubdirectoryList() << Subdir(added_dir.id, u"/music/added/album"_s));
  ASSERT_EQ(1, backend_->GetAllSongs().count());

  QSignalSpy spy(&*backend_, &CollectionBackend::DirectoryDeleted);
  backend_->RemoveDirectory(removed_dir);

  EXPECT_EQ(0, spy.count());
  const CollectionDirectoryList dirs = backend_->GetAllDirectories();
  ASSERT_EQ(1, dirs.count());
  EXPECT_EQ(u"/music/added"_s, dirs.constFirst().path);
  EXPECT_EQ(1, backend_->GetAllSongs().count());
  EXPECT_EQ(1, backend_->SubdirsInDirectory(added_dir.id).count());

}

// Regression test: a scan finishing after the directory was removed added its subdirectories again, for a directory which doesn't exist.
TEST_F(CollectionBackendTest, SubdirsForRemovedDirectoryAreNotAdded) {

  QSignalSpy spy(&*backend_, &CollectionBackend::DirectoryAdded);
  backend_->AddDirectory(u"/music/removed"_s);
  ASSERT_EQ(1, spy.count());
  const CollectionDirectory removed_dir = spy.takeFirst().value(0).value<CollectionDirectory>();

  backend_->RemoveDirectory(removed_dir);

  // The scan of the removed directory finishes.
  backend_->AddOrUpdateSubdirs(CollectionSubdirectoryList() << Subdir(removed_dir.id, u"/music/removed/album"_s));
  EXPECT_TRUE(backend_->SubdirsInDirectory(removed_dir.id).isEmpty());

  // The next directory gets the same ID, and has no subdirectories.
  backend_->AddDirectory(u"/music/next"_s);
  ASSERT_EQ(1, spy.count());
  const CollectionDirectory next_dir = spy.takeFirst().value(0).value<CollectionDirectory>();
  EXPECT_EQ(removed_dir.id, next_dir.id);
  EXPECT_TRUE(backend_->SubdirsInDirectory(next_dir.id).isEmpty());

}

// Regression test: the directory IDs are reused, when another directory was added before the scan of the removed directory finished, the subdirectories were added for that directory.
TEST_F(CollectionBackendTest, SubdirsForReplacedDirectoryAreNotAdded) {

  QSignalSpy spy(&*backend_, &CollectionBackend::DirectoryAdded);
  backend_->AddDirectory(u"/music/removed"_s);
  ASSERT_EQ(1, spy.count());
  const CollectionDirectory removed_dir = spy.takeFirst().value(0).value<CollectionDirectory>();

  backend_->RemoveDirectory(removed_dir);
  backend_->AddDirectory(u"/music/next"_s);
  ASSERT_EQ(1, spy.count());
  const CollectionDirectory next_dir = spy.takeFirst().value(0).value<CollectionDirectory>();
  ASSERT_EQ(removed_dir.id, next_dir.id);

  // The scan of the removed directory finishes, its root subdirectory and a subdirectory, and a directory with the same start of the path is not in the directory either.
  backend_->AddOrUpdateSubdirs(CollectionSubdirectoryList() << Subdir(removed_dir.id, u"/music/removed"_s) << Subdir(removed_dir.id, u"/music/removed/album"_s) << Subdir(removed_dir.id, u"/music/next2/album"_s));
  EXPECT_TRUE(backend_->SubdirsInDirectory(next_dir.id).isEmpty());

  // The scan of the next directory finishes, its root subdirectory and a subdirectory.
  backend_->AddOrUpdateSubdirs(CollectionSubdirectoryList() << Subdir(next_dir.id, u"/music/next"_s) << Subdir(next_dir.id, u"/music/next/album"_s));
  QStringList paths;
  for (const CollectionSubdirectory &subdir : backend_->SubdirsInDirectory(next_dir.id)) {
    paths << subdir.path;
  }
  paths.sort();
  EXPECT_EQ(QStringList() << u"/music/next"_s << u"/music/next/album"_s, paths);

}

// A directory which is removed and added again gets the subdirectories of the scan that finishes after, they're in the same path.
TEST_F(CollectionBackendTest, SubdirsForReaddedDirectoryAreAdded) {

  QSignalSpy spy(&*backend_, &CollectionBackend::DirectoryAdded);
  backend_->AddDirectory(u"/music"_s);
  ASSERT_EQ(1, spy.count());
  const CollectionDirectory dir = spy.takeFirst().value(0).value<CollectionDirectory>();

  backend_->RemoveDirectory(dir);
  backend_->AddDirectory(u"/music"_s);
  ASSERT_EQ(1, spy.count());
  ASSERT_EQ(dir.id, spy.takeFirst().value(0).value<CollectionDirectory>().id);

  backend_->AddOrUpdateSubdirs(CollectionSubdirectoryList() << Subdir(dir.id, u"/music/album"_s));
  ASSERT_EQ(1, backend_->SubdirsInDirectory(dir.id).count());

}

// The subdirectories are still added for directories which exist, also in the same batch as subdirectories for a removed directory, and in the root directory.
TEST_F(CollectionBackendTest, SubdirsForExistingDirectoryAreAdded) {

  QSignalSpy spy(&*backend_, &CollectionBackend::DirectoryAdded);
  backend_->AddDirectory(u"/music/removed"_s);
  backend_->AddDirectory(u"/music/kept"_s);
  backend_->AddDirectory(u"/"_s);
  ASSERT_EQ(3, spy.count());
  const CollectionDirectory removed_dir = spy.at(0).value(0).value<CollectionDirectory>();
  const CollectionDirectory kept_dir = spy.at(1).value(0).value<CollectionDirectory>();
  const CollectionDirectory root_dir = spy.at(2).value(0).value<CollectionDirectory>();

  backend_->RemoveDirectory(removed_dir);

  CollectionSubdirectory kept_subdir = Subdir(kept_dir.id, u"/music/kept/album"_s);
  backend_->AddOrUpdateSubdirs(CollectionSubdirectoryList() << Subdir(removed_dir.id, u"/music/removed/album"_s) << kept_subdir << Subdir(root_dir.id, u"/album"_s));

  const CollectionSubdirectoryList kept_subdirs = backend_->SubdirsInDirectory(kept_dir.id);
  ASSERT_EQ(1, kept_subdirs.count());
  EXPECT_EQ(u"/music/kept/album"_s, kept_subdirs.first().path);
  EXPECT_TRUE(backend_->SubdirsInDirectory(removed_dir.id).isEmpty());
  EXPECT_EQ(1, backend_->SubdirsInDirectory(root_dir.id).count());

  // Updating the mtime of an existing subdirectory still works.
  kept_subdir.mtime = 2;
  backend_->AddOrUpdateSubdirs(CollectionSubdirectoryList() << kept_subdir);
  ASSERT_EQ(1, backend_->SubdirsInDirectory(kept_dir.id).count());
  EXPECT_EQ(2, backend_->SubdirsInDirectory(kept_dir.id).first().mtime);

}

// A song which can't be added is skipped, the other songs of the batch are still added.
TEST_F(CollectionBackendTest, AddOrUpdateSongsSkipsFailedSong) {

  backend_->AddDirectory(u"/tmp"_s);

  // Make the database reject one of the songs.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("CREATE TRIGGER reject_bad_song BEFORE INSERT ON %1 WHEN NEW.title = 'Bad' BEGIN SELECT RAISE(ABORT, 'Rejected'); END").arg(QLatin1String(CollectionManager::kSongsTable))));
  }

  SongList songs;
  for (const QString &title : QStringList{u"First"_s, u"Bad"_s, u"Last"_s}) {
    Song song = MakeDummySong(1);
    song.set_title(title);
    song.set_url(QUrl::fromLocalFile(u"/tmp/"_s + title + u".flac"_s));
    songs << song;
  }

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsAdded);
  backend_->AddOrUpdateSongs(songs);

  QStringList titles;
  const SongList all_songs = backend_->GetAllSongs();
  for (const Song &song : all_songs) {
    titles << song.title();
  }
  titles.sort();
  EXPECT_EQ(QStringList() << u"First"_s << u"Last"_s, titles);

  ASSERT_EQ(1, spy.count());
  EXPECT_EQ(2, spy[0][0].value<SongList>().count());

}

// When a failure ends the whole transaction, like when the disk is full, the songs before it were not saved, so none are reported as added, and the songs after it are not saved outside of the transaction.
TEST_F(CollectionBackendTest, AddOrUpdateSongsStopsWhenTransactionEnded) {

  backend_->AddDirectory(u"/tmp"_s);

  // Make the database roll back the transaction for one of the songs.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("CREATE TRIGGER rollback_bad_song BEFORE INSERT ON %1 WHEN NEW.title = 'Bad' BEGIN SELECT RAISE(ROLLBACK, 'Rolled back'); END").arg(QLatin1String(CollectionManager::kSongsTable))));
  }

  SongList songs;
  for (const QString &title : QStringList{u"First"_s, u"Bad"_s, u"Last"_s}) {
    Song song = MakeDummySong(1);
    song.set_title(title);
    song.set_url(QUrl::fromLocalFile(u"/tmp/"_s + title + u".flac"_s));
    songs << song;
  }

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsAdded);
  backend_->AddOrUpdateSongs(songs);

  EXPECT_TRUE(backend_->GetAllSongs().isEmpty());
  EXPECT_EQ(0, spy.count());

}

// Makes the next commit fail, a deleted or changed song adds a row which breaks a deferred foreign key, which is only checked when the transaction is committed.
void FailCommitOnChangedSong(const SharedPtr<Database> &database) {

  QSqlDatabase db(database->Connect());
  QSqlQuery q(db);
  ASSERT_TRUE(q.exec(u"PRAGMA foreign_keys = ON"_s));
  ASSERT_TRUE(q.exec(u"CREATE TABLE commit_parent (id INTEGER PRIMARY KEY)"_s));
  ASSERT_TRUE(q.exec(u"CREATE TABLE commit_child (parent_id INTEGER REFERENCES commit_parent(id) DEFERRABLE INITIALLY DEFERRED)"_s));
  ASSERT_TRUE(q.exec(QStringLiteral("CREATE TRIGGER fail_commit_on_delete AFTER DELETE ON %1 BEGIN INSERT INTO commit_child (parent_id) VALUES (1); END").arg(QLatin1String(CollectionManager::kSongsTable))));
  ASSERT_TRUE(q.exec(QStringLiteral("CREATE TRIGGER fail_commit_on_update AFTER UPDATE ON %1 BEGIN INSERT INTO commit_child (parent_id) VALUES (1); END").arg(QLatin1String(CollectionManager::kSongsTable))));

}

TEST_F(CollectionBackendTest, DeleteSongsIsNotReportedWhenCommitFails) {

  backend_->AddDirectory(u"/tmp"_s);
  backend_->AddOrUpdateSongs(SongList() << MakeDummySong(1));
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  ASSERT_NO_FATAL_FAILURE(FailCommitOnChangedSong(database_));

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsDeleted);
  backend_->DeleteSongs(songs);

  EXPECT_EQ(0, spy.count());
  EXPECT_EQ(1, backend_->GetAllSongs().count());

}

// Regression test: the directory was reported as removed when the commit failed, so it was gone from the settings and not watched anymore, but it was still in the database.
TEST_F(CollectionBackendTest, RemoveDirectoryIsNotReportedWhenCommitFails) {

  backend_->AddDirectory(u"/tmp"_s);
  const CollectionDirectoryList dirs = backend_->GetAllDirectories();
  ASSERT_EQ(1, dirs.count());
  ASSERT_NO_FATAL_FAILURE(FailCommitOnChangedSong(database_));
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("CREATE TRIGGER fail_commit_on_delete_directory AFTER DELETE ON %1 BEGIN INSERT INTO commit_child (parent_id) VALUES (1); END").arg(QLatin1String(CollectionManager::kDirsTable))));
  }

  QSignalSpy spy(&*backend_, &CollectionBackend::DirectoryDeleted);
  backend_->RemoveDirectory(dirs.constFirst());

  EXPECT_EQ(0, spy.count());
  EXPECT_EQ(1, backend_->GetAllDirectories().count());

}

// Regression test: the songs were deleted before the directory in a transaction of their own, so they were lost when the directory could not be removed.
TEST_F(CollectionBackendTest, RemoveDirectoryKeepsSongsWhenDirectoryIsNotRemoved) {

  backend_->AddDirectory(u"/tmp"_s);
  backend_->AddDirectory(u"/other"_s);
  const CollectionDirectoryList dirs = backend_->GetAllDirectories();
  ASSERT_EQ(2, dirs.count());
  ASSERT_EQ(u"/tmp"_s, dirs.at(0).path);
  Song other_song = MakeDummySong(dirs.at(1).id);
  other_song.set_url(QUrl::fromLocalFile(u"/other/song.flac"_s));
  backend_->AddOrUpdateSongs(SongList() << MakeDummySong(dirs.at(0).id) << other_song);
  ASSERT_EQ(2, backend_->GetAllSongs().count());

  QSqlDatabase db(database_->Connect());
  {
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("CREATE TRIGGER reject_delete_directory BEFORE DELETE ON %1 BEGIN SELECT RAISE(ABORT, 'Rejected'); END").arg(QLatin1String(CollectionManager::kDirsTable))));
  }

  QSignalSpy songs_spy(&*backend_, &CollectionBackend::SongsDeleted);
  QSignalSpy directory_spy(&*backend_, &CollectionBackend::DirectoryDeleted);
  backend_->RemoveDirectory(dirs.at(0));

  EXPECT_EQ(0, songs_spy.count());
  EXPECT_EQ(0, directory_spy.count());
  EXPECT_EQ(2, backend_->GetAllDirectories().count());
  EXPECT_EQ(2, backend_->GetAllSongs().count());

  // When the directory can be removed, only its songs are deleted.
  {
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(u"DROP TRIGGER reject_delete_directory"_s));
  }
  songs_spy.clear();
  directory_spy.clear();
  backend_->RemoveDirectory(dirs.at(0));

  ASSERT_EQ(1, songs_spy.count());
  EXPECT_EQ(1, songs_spy.at(0).at(0).value<SongList>().count());
  EXPECT_EQ(1, directory_spy.count());
  EXPECT_EQ(1, backend_->GetAllDirectories().count());
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(other_song.url(), songs.constFirst().url());

}

// Regression test: the directory was removed when its songs could not be deleted, so the songs were kept without a directory.
TEST_F(CollectionBackendTest, RemoveDirectoryKeepsDirectoryWhenSongsAreNotDeleted) {

  backend_->AddDirectory(u"/tmp"_s);
  const CollectionDirectoryList dirs = backend_->GetAllDirectories();
  ASSERT_EQ(1, dirs.count());
  backend_->AddOrUpdateSongs(SongList() << MakeDummySong(dirs.constFirst().id));
  ASSERT_EQ(1, backend_->GetAllSongs().count());
  ASSERT_NO_FATAL_FAILURE(FailCommitOnChangedSong(database_));

  QSignalSpy songs_spy(&*backend_, &CollectionBackend::SongsDeleted);
  QSignalSpy directory_spy(&*backend_, &CollectionBackend::DirectoryDeleted);
  backend_->RemoveDirectory(dirs.constFirst());

  EXPECT_EQ(0, songs_spy.count());
  EXPECT_EQ(0, directory_spy.count());
  EXPECT_EQ(1, backend_->GetAllDirectories().count());
  EXPECT_EQ(1, backend_->GetAllSongs().count());

}

TEST_F(CollectionBackendTest, MarkSongsUnavailableIsNotReportedWhenCommitFails) {

  backend_->AddDirectory(u"/tmp"_s);
  backend_->AddOrUpdateSongs(SongList() << MakeDummySong(1));
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  ASSERT_NO_FATAL_FAILURE(FailCommitOnChangedSong(database_));

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsDeleted);
  backend_->MarkSongsUnavailable(songs);

  EXPECT_EQ(0, spy.count());
  const SongList all_songs = backend_->GetAllSongs();
  ASSERT_EQ(1, all_songs.count());
  EXPECT_FALSE(all_songs.constFirst().unavailable());

}

TEST_F(CollectionBackendTest, UpdateSongsBySongIDIsNotReportedWhenCommitFails) {

  SongMap songs;
  for (const QString &title : QStringList{u"Changed"_s, u"Deleted"_s}) {
    Song song(Song::Source::Tidal);
    song.set_song_id(title);
    song.set_title(title);
    song.set_url(QUrl(u"tidal:"_s + title));
    song.set_directory_id(0);
    songs.insert(song.song_id(), song);
  }
  backend_->UpdateSongsBySongID(songs);
  ASSERT_EQ(2, backend_->GetAllSongs().count());
  ASSERT_NO_FATAL_FAILURE(FailCommitOnChangedSong(database_));

  Song changed_song = songs.value(u"Changed"_s);
  changed_song.set_title(u"New title"_s);
  Song added_song = changed_song;
  added_song.set_song_id(u"Added"_s);
  added_song.set_url(QUrl(u"tidal:Added"_s));
  SongMap new_songs;
  new_songs.insert(changed_song.song_id(), changed_song);
  new_songs.insert(added_song.song_id(), added_song);

  QSignalSpy added_spy(&*backend_, &CollectionBackend::SongsAdded);
  QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
  QSignalSpy deleted_spy(&*backend_, &CollectionBackend::SongsDeleted);
  backend_->UpdateSongsBySongID(new_songs);

  EXPECT_EQ(0, added_spy.count());
  EXPECT_EQ(0, changed_spy.count());
  EXPECT_EQ(0, deleted_spy.count());
  QStringList titles;
  const SongList all_songs = backend_->GetAllSongs();
  for (const Song &song : all_songs) {
    titles << song.title();
  }
  titles.sort();
  EXPECT_EQ(QStringList() << u"Changed"_s << u"Deleted"_s, titles);

}

TEST_F(CollectionBackendTest, CompilationsNeedUpdatingIsNotReportedWhenCommitFails) {

  backend_->AddDirectory(u"/tmp"_s);
  backend_->AddOrUpdateSongs(MakeCompilationSongs());
  ASSERT_NO_FATAL_FAILURE(FailCommitOnChangedSong(database_));

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsChanged);
  backend_->CompilationsNeedUpdating();

  EXPECT_EQ(0, spy.count());
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(3, songs.count());
  for (const Song &song : songs) {
    EXPECT_FALSE(song.compilation_detected());
  }

}

// Regression test: a song changed by a scan was not in the detected compilation anymore until the compilations were updated, which is only done after all directories are scanned.
TEST_F(CollectionBackendTest, ScannedSongsStayInDetectedCompilation) {

  backend_->AddDirectory(u"/tmp"_s);
  backend_->AddOrUpdateSongs(MakeCompilationSongs());
  backend_->CompilationsNeedUpdating();
  const SongList previous_songs = backend_->GetAllSongs();
  ASSERT_EQ(3, previous_songs.count());

  // The songs read from the files don't have it set.
  SongList scanned_songs;
  for (const Song &previous_song : previous_songs) {
    ASSERT_TRUE(previous_song.compilation_detected());
    Song scanned_song(previous_song);
    scanned_song.set_genre(u"New genre"_s);
    scanned_song.set_compilation_detected(false);
    scanned_songs << scanned_song;
  }

  {
    QSignalSpy spy(&*backend_, &CollectionBackend::SongsChanged);
    backend_->AddOrUpdateScannedSongs(scanned_songs, previous_songs);
    ASSERT_EQ(1, spy.count());
    const SongList changed_songs = spy.at(0).at(0).value<SongList>();
    ASSERT_EQ(3, changed_songs.count());
    for (const Song &song : changed_songs) {
      EXPECT_EQ(u"New genre"_s, song.genre());
      EXPECT_TRUE(song.is_compilation());
      EXPECT_TRUE(backend_->GetSongById(song.id()).compilation_detected());
    }

    // The compilation is the same, so nothing is changed when the scan is finished.
    backend_->CompilationsNeedUpdating();
    EXPECT_EQ(1, spy.count());
  }

  // A scanned song which wasn't matched to the song in the collection by the scan.
  Song unmatched_song(scanned_songs.at(0));
  unmatched_song.set_id(-1);
  backend_->AddOrUpdateSongs(SongList() << unmatched_song);
  ASSERT_EQ(3, backend_->GetAllSongs().count());
  EXPECT_TRUE(backend_->GetSongById(scanned_songs.at(0).id()).compilation_detected());

  // Songs with another album or without an album are not in the compilation anymore.
  scanned_songs[0].set_album(u"Another album"_s);
  scanned_songs[1].set_album(QString());
  backend_->AddOrUpdateScannedSongs(scanned_songs, previous_songs);
  EXPECT_FALSE(backend_->GetSongById(scanned_songs.at(0).id()).compilation_detected());
  EXPECT_FALSE(backend_->GetSongById(scanned_songs.at(1).id()).compilation_detected());
  EXPECT_TRUE(backend_->GetSongById(scanned_songs.at(2).id()).compilation_detected());

  // Only one artist is left.
  backend_->CompilationsNeedUpdating();
  EXPECT_FALSE(backend_->GetSongById(scanned_songs.at(2).id()).compilation_detected());

}

// Only the songs which were updated are reported, none when the failure ended the whole transaction.
TEST_F(CollectionBackendTest, CompilationsNeedUpdatingOnlyReportsUpdatedSongs) {

  backend_->AddDirectory(u"/tmp"_s);
  backend_->AddOrUpdateSongs(MakeCompilationSongs());

  for (const bool rollback : {true, false}) {
    SCOPED_TRACE(rollback ? "Rollback" : "Abort");

    {
      QSqlDatabase db(database_->Connect());
      QSqlQuery q(db);
      ASSERT_TRUE(q.exec(u"DROP TRIGGER IF EXISTS reject_bad_song"_s));
      ASSERT_TRUE(q.exec(QStringLiteral("CREATE TRIGGER reject_bad_song BEFORE UPDATE ON %1 WHEN NEW.title = 'Bad' BEGIN SELECT RAISE(%2, 'Rejected'); END").arg(QLatin1String(CollectionManager::kSongsTable), rollback ? u"ROLLBACK"_s : u"ABORT"_s)));
    }

    QSignalSpy spy(&*backend_, &CollectionBackend::SongsChanged);
    backend_->CompilationsNeedUpdating();

    QSet<int> updated_ids;
    const SongList songs = backend_->GetAllSongs();
    for (const Song &song : songs) {
      EXPECT_EQ(!rollback && song.title() != u"Bad"_s, song.compilation_detected());
      if (song.compilation_detected()) updated_ids << song.id();
    }

    QSet<int> reported_ids;
    for (const QList<QVariant> &arguments : std::as_const(spy)) {
      const SongList reported_songs = arguments.at(0).value<SongList>();
      for (const Song &song : reported_songs) {
        reported_ids << song.id();
      }
    }
    EXPECT_EQ(updated_ids, reported_ids);
  }

}

// Without a transaction of its own, the songs would be deleted in the transaction which is open, which can still be rolled back.
TEST_F(CollectionBackendTest, DeleteSongsIsNotReportedWithoutTransaction) {

  backend_->AddDirectory(u"/tmp"_s);
  backend_->AddOrUpdateSongs(SongList() << MakeDummySong(1));
  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());

  QSqlDatabase db(database_->Connect());
  ASSERT_TRUE(db.transaction());
  QSignalSpy spy(&*backend_, &CollectionBackend::SongsDeleted);
  backend_->DeleteSongs(songs);
  ASSERT_TRUE(db.rollback());

  EXPECT_EQ(0, spy.count());
  EXPECT_EQ(1, backend_->GetAllSongs().count());

}

// Regression test: the changes were still made when the transaction could not be started, without telling the views about them.
TEST_F(CollectionBackendTest, NothingIsChangedWithoutTransaction) {

  backend_->AddDirectory(u"/tmp"_s);
  Song song = MakeDummySong(1);
  song.set_title(u"Title"_s);
  song.set_url(QUrl::fromLocalFile(u"/tmp/song.flac"_s));
  backend_->AddOrUpdateSongs(SongList() << song);
  const CollectionSubdirectory subdir = Subdir(1, u"/tmp/album"_s);
  backend_->AddOrUpdateSubdirs(CollectionSubdirectoryList() << subdir);
  ASSERT_EQ(1, backend_->GetAllSongs().count());
  ASSERT_EQ(1, backend_->SubdirsInDirectory(1).count());

  Song changed_song = backend_->GetAllSongs().constFirst();
  changed_song.set_title(u"Changed"_s);
  changed_song.set_lyrics(u"Lyrics"_s);
  Song new_song = MakeDummySong(1);
  new_song.set_url(QUrl::fromLocalFile(u"/tmp/new.flac"_s));

  QSignalSpy spy_added(&*backend_, &CollectionBackend::SongsAdded);
  QSignalSpy spy_changed(&*backend_, &CollectionBackend::SongsChanged);
  QSignalSpy spy_reset(&*backend_, &CollectionBackend::DatabaseReset);

  // Another transaction can't be started while this one is open.
  // It's committed, so changes made without a transaction would be kept.
  QSqlDatabase db(database_->Connect());
  const auto call_without_transaction = [this, &db](const std::function<void()> &function) {
    ASSERT_TRUE(db.transaction());
    function();
    ASSERT_TRUE(db.commit());
    const SongList songs = backend_->GetAllSongs();
    ASSERT_EQ(1, songs.count());
    EXPECT_EQ(u"Title"_s, songs.constFirst().title());
    EXPECT_TRUE(songs.constFirst().lyrics().isEmpty());
    EXPECT_FALSE(songs.constFirst().art_embedded());
    const CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(1);
    ASSERT_EQ(1, subdirs.count());
    EXPECT_EQ(u"/tmp/album"_s, subdirs.constFirst().path);
  };

  {
    SCOPED_TRACE("AddOrUpdateSubdirs");
    call_without_transaction([this]() { backend_->AddOrUpdateSubdirs(CollectionSubdirectoryList() << Subdir(1, u"/tmp/new"_s)); });
  }
  {
    SCOPED_TRACE("UpdateEmbeddedAlbumArtByUrls");
    call_without_transaction([this, &song]() { backend_->UpdateEmbeddedAlbumArtByUrls(QList<QUrl>() << song.url(), true); });
  }
  {
    SCOPED_TRACE("UpdateSongsLyrics");
    call_without_transaction([this, &changed_song]() { backend_->UpdateSongsLyrics(SongList() << changed_song, SongList()); });
  }
  {
    SCOPED_TRACE("AddOrUpdateSongs");
    call_without_transaction([this, &changed_song, &new_song]() { backend_->AddOrUpdateSongs(SongList() << changed_song << new_song); });
  }
  {
    SCOPED_TRACE("DeleteSubdirs");
    call_without_transaction([this, &subdir]() { backend_->DeleteSubdirs(CollectionSubdirectoryList() << subdir); });
  }
  {
    SCOPED_TRACE("DeleteAll");
    call_without_transaction([this]() { backend_->DeleteAll(); });
  }

  EXPECT_EQ(0, spy_added.count());
  EXPECT_EQ(0, spy_changed.count());
  EXPECT_EQ(0, spy_reset.count());

}

// Test adding a single song to the database, then getting various information back about it.
// Regression test: when some of the songs of a streaming service could not be fetched, the songs missing from the results were deleted.
TEST_F(CollectionBackendTest, UpdateSongsBySongIDKeepsMissingSongs) {

  SongMap songs;
  for (const QString &title : QStringList{u"First"_s, u"Second"_s, u"Third"_s}) {
    Song song(Song::Source::Tidal);
    song.set_song_id(title);
    song.set_title(title);
    song.set_url(QUrl(u"tidal:"_s + title));
    song.set_directory_id(0);
    songs.insert(song.song_id(), song);
  }
  backend_->UpdateSongsBySongID(songs);
  ASSERT_EQ(3, backend_->GetAllSongs().count());

  // Only the first song was fetched, the others are kept.
  SongMap fetched_songs;
  fetched_songs.insert(u"First"_s, songs.value(u"First"_s));
  backend_->UpdateSongsBySongID(fetched_songs, false);
  EXPECT_EQ(3, backend_->GetAllSongs().count());

  // All songs were fetched, the songs no longer there are deleted.
  backend_->UpdateSongsBySongID(fetched_songs);
  const SongList all_songs = backend_->GetAllSongs();
  ASSERT_EQ(1, all_songs.count());
  EXPECT_EQ(u"First"_s, all_songs.first().song_id());

}

// Regression test: refreshing the songs of a streaming service cleared the cover set by the user, the service doesn't have it, so the songs also looked changed.
TEST_F(CollectionBackendTest, UpdateSongsBySongIDKeepsManualCover) {

  Song song(Song::Source::Subsonic);
  song.set_song_id(u"song"_s);
  song.set_title(u"Title"_s);
  song.set_artist(u"Artist"_s);
  song.set_album(u"Album"_s);
  song.set_url(QUrl(u"subsonic:song"_s));
  song.set_directory_id(0);
  song.set_art_automatic(QUrl(u"https://localhost/cover"_s));
  SongMap songs;
  songs.insert(song.song_id(), song);
  backend_->UpdateSongsBySongID(songs);
  ASSERT_EQ(1, backend_->GetAllSongs().count());
  const int id = backend_->GetAllSongs().constFirst().id();

  const QUrl cover_url = QUrl::fromLocalFile(u"/tmp/cover.jpg"_s);
  backend_->UpdateManualAlbumArt(song.effective_albumartist(), song.album(), song.disc(), cover_url);
  ASSERT_EQ(cover_url, backend_->GetSongById(id).art_manual());

  // Nothing changed on the server.
  QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
  backend_->UpdateSongsBySongID(songs);
  EXPECT_EQ(0, changed_spy.count());
  EXPECT_EQ(cover_url, backend_->GetSongById(id).art_manual());

  // The song and its cover were changed on the server.
  song.set_title(u"New title"_s);
  song.set_art_automatic(QUrl(u"https://localhost/newcover"_s));
  songs.insert(song.song_id(), song);
  changed_spy.clear();
  backend_->UpdateSongsBySongID(songs);
  ASSERT_EQ(1, changed_spy.count());
  const SongList changed_songs = changed_spy.at(0).at(0).value<SongList>();
  ASSERT_EQ(1, changed_songs.count());
  EXPECT_EQ(id, changed_songs.at(0).id());
  EXPECT_EQ(cover_url, changed_songs.at(0).art_manual());
  const Song stored_song = backend_->GetSongById(id);
  EXPECT_EQ(u"New title"_s, stored_song.title());
  EXPECT_EQ(song.art_automatic(), stored_song.art_automatic());
  EXPECT_EQ(cover_url, stored_song.art_manual());

}

// Regression test: adding a song of a streaming service to the favorites again cleared its manual cover.
TEST_F(CollectionBackendTest, AddOrUpdateSongsWithSongIDKeepsManualCover) {

  Song song(Song::Source::Tidal);
  song.set_song_id(u"song"_s);
  song.set_title(u"Title"_s);
  song.set_artist(u"Artist"_s);
  song.set_album(u"Album"_s);
  song.set_url(QUrl(u"tidal:song"_s));
  song.set_directory_id(0);
  song.set_art_automatic(QUrl(u"https://localhost/cover"_s));

  CollectionBackend backend;
  backend.Init(database_, nullptr, Song::Source::Tidal, u"tidal_songs"_s);
  backend.AddOrUpdateSongs(SongList() << song);
  ASSERT_EQ(1, backend.GetAllSongs().count());
  const int id = backend.GetAllSongs().constFirst().id();

  const QUrl cover_url = QUrl::fromLocalFile(u"/tmp/cover.jpg"_s);
  backend.UpdateManualAlbumArt(song.effective_albumartist(), song.album(), song.disc(), cover_url);
  ASSERT_EQ(cover_url, backend.GetSongById(id).art_manual());

  // The song from the search has no manual cover, and its title was changed on the server.
  song.set_title(u"New title"_s);
  QSignalSpy added_spy(&backend, &CollectionBackend::SongsAdded);
  QSignalSpy changed_spy(&backend, &CollectionBackend::SongsChanged);
  backend.AddOrUpdateSongs(SongList() << song);
  EXPECT_EQ(0, added_spy.count());
  ASSERT_EQ(1, changed_spy.count());
  const SongList changed_songs = changed_spy.at(0).at(0).value<SongList>();
  ASSERT_EQ(1, changed_songs.count());
  EXPECT_EQ(id, changed_songs.at(0).id());
  EXPECT_EQ(cover_url, changed_songs.at(0).art_manual());
  ASSERT_EQ(1, backend.GetAllSongs().count());
  const Song stored_song = backend.GetSongById(id);
  EXPECT_EQ(u"New title"_s, stored_song.title());
  EXPECT_EQ(song.art_automatic(), stored_song.art_automatic());
  EXPECT_EQ(cover_url, stored_song.art_manual());

}

// Regression test: songs of a streaming service were not updated when only their URL or file information changed, for example when their file type was recognized by a newer version.
TEST_F(CollectionBackendTest, UpdateSongsBySongIDUpdatesFileInformation) {

  Song song(Song::Source::Subsonic);
  song.set_song_id(u"song"_s);
  song.set_title(u"Title"_s);
  song.set_url(QUrl(u"subsonic:song"_s));
  song.set_directory_id(0);
  song.set_filetype(Song::FileType::Stream);
  // The file size and the times are not set, like for Jellyfin songs.

  const auto update = [this](const Song &updated_song) {
    SongMap songs;
    songs.insert(updated_song.song_id(), updated_song);
    QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
    backend_->UpdateSongsBySongID(songs);
    return changed_spy.count();
  };
  const auto stored_song = [this]() {
    const SongList songs = backend_->GetAllSongs();
    return songs.count() == 1 ? songs.first() : Song();
  };

  update(song);
  const int id = stored_song().id();
  ASSERT_NE(-1, id);

  // Nothing changed.
  EXPECT_EQ(0, update(song));

  song.set_filetype(Song::FileType::OggVorbis);
  EXPECT_EQ(1, update(song));
  EXPECT_EQ(Song::FileType::OggVorbis, stored_song().filetype());

  song.set_url(QUrl(u"subsonic:new song"_s));
  EXPECT_EQ(1, update(song));
  EXPECT_EQ(song.url(), stored_song().url());

  song.set_filesize(1000);
  EXPECT_EQ(1, update(song));
  EXPECT_EQ(1000, stored_song().filesize());

  song.set_mtime(2000);
  EXPECT_EQ(1, update(song));
  EXPECT_EQ(2000, stored_song().mtime());

  song.set_ctime(3000);
  EXPECT_EQ(1, update(song));
  EXPECT_EQ(3000, stored_song().ctime());

  EXPECT_EQ(0, update(song));
  EXPECT_EQ(id, stored_song().id());

  // The stream URL is temporary, it's not stored.
  song.set_stream_url(QUrl(u"https://example.com/stream"_s));
  EXPECT_EQ(0, update(song));

}

// Removing one song of a streaming service album or artist from the favorites removes the whole album or artist from the favorites, so all its songs are deleted.
TEST_F(CollectionBackendTest, DeleteSongsOfAlbumsDeletesAllSongsOfTheAlbums) {

  SongMap songs;
  for (const QString &title : QStringList{u"First"_s, u"Second"_s, u"Third"_s}) {
    Song song(Song::Source::Tidal);
    song.set_song_id(title);
    song.set_title(title);
    song.set_url(QUrl(u"tidal:"_s + title));
    song.set_directory_id(0);
    song.set_artist_id(u"artist"_s);
    song.set_album_id(title == u"Third"_s ? u"other album"_s : u"album"_s);
    songs.insert(song.song_id(), song);
  }
  backend_->UpdateSongsBySongID(songs);
  ASSERT_EQ(3, backend_->GetAllSongs().count());

  QSignalSpy deleted_spy(&*backend_, &CollectionBackend::SongsDeleted);
  backend_->DeleteSongsOfAlbums(backend_->GetSongsBySongId(QStringList() << u"First"_s));

  ASSERT_EQ(1, deleted_spy.count());
  EXPECT_EQ(2, deleted_spy[0][0].value<SongList>().count());
  const SongList all_songs = backend_->GetAllSongs();
  ASSERT_EQ(1, all_songs.count());
  EXPECT_EQ(u"Third"_s, all_songs.first().song_id());

}

TEST_F(CollectionBackendTest, DeleteSongsOfArtistsDeletesAllSongsOfTheArtists) {

  SongMap songs;
  for (const QString &title : QStringList{u"First"_s, u"Second"_s, u"Third"_s}) {
    Song song(Song::Source::Tidal);
    song.set_song_id(title);
    song.set_title(title);
    song.set_url(QUrl(u"tidal:"_s + title));
    song.set_directory_id(0);
    song.set_artist_id(title == u"Third"_s ? u"other artist"_s : u"artist"_s);
    song.set_album_id(title);
    songs.insert(song.song_id(), song);
  }
  backend_->UpdateSongsBySongID(songs);
  ASSERT_EQ(3, backend_->GetAllSongs().count());

  QSignalSpy deleted_spy(&*backend_, &CollectionBackend::SongsDeleted);
  backend_->DeleteSongsOfArtists(backend_->GetSongsBySongId(QStringList() << u"Second"_s));

  ASSERT_EQ(1, deleted_spy.count());
  EXPECT_EQ(2, deleted_spy[0][0].value<SongList>().count());
  const SongList all_songs = backend_->GetAllSongs();
  ASSERT_EQ(1, all_songs.count());
  EXPECT_EQ(u"Third"_s, all_songs.first().song_id());

}

class SingleSong : public CollectionBackendTest {
 protected:
  void SetUp() override {
    CollectionBackendTest::SetUp();

    // Add a directory - this will get ID 1
    backend_->AddDirectory(u"/tmp"_s);

    // Make a song in that directory
    song_ = MakeDummySong(1);
    song_.set_title(u"Title"_s);
    song_.set_artist(u"Artist"_s);
    song_.set_album(u"Album"_s);
    song_.set_url(QUrl::fromLocalFile(u"foo.flac"_s));
  }

  void AddDummySong() {
    QSignalSpy added_spy(&*backend_, &CollectionBackend::SongsAdded);
    QSignalSpy deleted_spy(&*backend_, &CollectionBackend::SongsDeleted);

    // Add the song
    backend_->AddOrUpdateSongs(SongList() << song_);

    // Check the correct signals were emitted
    EXPECT_EQ(0, deleted_spy.count());
    ASSERT_EQ(1, added_spy.count());

    SongList list = *(reinterpret_cast<SongList*>(added_spy[0][0].data()));
    ASSERT_EQ(1, list.count());
    EXPECT_EQ(song_.title(), list[0].title());
    EXPECT_EQ(song_.artist(), list[0].artist());
    EXPECT_EQ(song_.album(), list[0].album());
    EXPECT_EQ(1, list[0].id());
    EXPECT_EQ(1, list[0].directory_id());
  }

  Song song_;

};

TEST_F(SingleSong, GetSongWithNoAlbum) {

  song_.set_album(""_L1);
  AddDummySong();
  if (HasFatalFailure()) return;

  EXPECT_EQ(1, backend_->GetAllArtists().size());
  CollectionBackend::AlbumList albums = backend_->GetAllAlbums();
  EXPECT_EQ(1, albums.size());
  EXPECT_EQ(u"Artist"_s, albums[0].album_artist);
  EXPECT_EQ(""_L1, albums[0].album);

}

TEST_F(SingleSong, GetAllArtists) {

  AddDummySong();
  if (HasFatalFailure()) return;

  QStringList artists = backend_->GetAllArtists();
  ASSERT_EQ(1, artists.size());
  EXPECT_EQ(song_.artist(), artists[0]);

}

TEST_F(SingleSong, GetAllAlbums) {

  AddDummySong();
  if (HasFatalFailure()) return;

  CollectionBackend::AlbumList albums = backend_->GetAllAlbums();
  ASSERT_EQ(1, albums.size());
  EXPECT_EQ(song_.album(), albums[0].album);
  EXPECT_EQ(song_.artist(), albums[0].album_artist);

}

TEST_F(SingleSong, GetAlbumsByArtist) {

  AddDummySong();
  if (HasFatalFailure()) return;

  CollectionBackend::AlbumList albums = backend_->GetAlbumsByArtist(u"Artist"_s);
  ASSERT_EQ(1, albums.size());
  EXPECT_EQ(song_.album(), albums[0].album);
  EXPECT_EQ(song_.artist(), albums[0].album_artist);

}

TEST_F(SingleSong, GetSongs) {

  AddDummySong();
  if (HasFatalFailure()) return;

  SongList songs = backend_->GetAlbumSongs(u"Artist"_s, u"Album"_s);
  ASSERT_EQ(1, songs.size());
  EXPECT_EQ(song_.album(), songs[0].album());
  EXPECT_EQ(song_.artist(), songs[0].artist());
  EXPECT_EQ(song_.title(), songs[0].title());
  EXPECT_EQ(1, songs[0].id());

}

// Regression test: the songs of compilations were left out, so the embedded cover of a compilation couldn't be saved.
TEST_F(SingleSong, GetAlbumSongsIncludesCompilation) {

  song_.set_compilation(true);
  AddDummySong();
  if (HasFatalFailure()) return;

  const SongList songs = backend_->GetAlbumSongs(song_.collection_albumartist(), u"Album"_s);
  ASSERT_EQ(1, songs.size());
  EXPECT_TRUE(songs[0].is_compilation());

}

TEST_F(SingleSong, GetSongById) {

  AddDummySong();
  if (HasFatalFailure()) return;

  Song song = backend_->GetSongById(1);
  EXPECT_EQ(song_.album(), song.album());
  EXPECT_EQ(song_.artist(), song.artist());
  EXPECT_EQ(song_.title(), song.title());
  EXPECT_EQ(1, song.id());

}

// Regression test: deleting and unsetting a cover removes the embedded cover after the cover is unset, which reset art_unset, so the cover was detected or fetched again.
TEST_F(SingleSong, UpdateEmbeddedAlbumArtKeepsArtUnset) {

  song_.set_art_embedded(true);
  AddDummySong();
  if (HasFatalFailure()) return;

  backend_->UnsetAlbumArt(song_.effective_albumartist(), song_.album(), song_.disc());
  backend_->UpdateEmbeddedAlbumArt(song_.effective_albumartist(), song_.album(), song_.disc(), false);
  Song song = backend_->GetSongById(1);
  EXPECT_FALSE(song.art_embedded());
  EXPECT_TRUE(song.art_unset());

  // Embedding a cover sets the cover again.
  backend_->UpdateEmbeddedAlbumArt(song_.effective_albumartist(), song_.album(), song_.disc(), true);
  song = backend_->GetSongById(1);
  EXPECT_TRUE(song.art_embedded());
  EXPECT_FALSE(song.art_unset());

}

// Lyrics found automatically are saved with UpdateSongLyrics(), and their storage type is changed with UpdateSongLyricsStorageType() once they are written to the tags.

TEST_F(SingleSong, UpdateSongLyrics) {

  AddDummySong();
  if (HasFatalFailure()) return;

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsLyricsChanged);

  backend_->UpdateSongLyrics(1, false, u"strawberry lyrics"_s, static_cast<int>(Song::StorageType::Database), false, true);

  // Only the lyrics are to be saved to the tags, not the synchronized lyrics.
  ASSERT_EQ(1, spy.count());
  const SongList songs = *(reinterpret_cast<SongList*>(spy[0][0].data()));
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(u"strawberry lyrics"_s, songs[0].lyrics());
  EXPECT_TRUE(spy[0][1].toBool());
  EXPECT_FALSE(spy[0][2].toBool());

  const Song song = backend_->GetSongById(1);
  EXPECT_EQ(u"strawberry lyrics"_s, song.lyrics());
  EXPECT_EQ(Song::StorageType::Database, song.lyrics_storage_type());
  EXPECT_TRUE(song.synced_lyrics().isEmpty());
  EXPECT_EQ(Song::StorageType::None, song.synced_lyrics_storage_type());
  // Other columns are not changed.
  EXPECT_EQ(song_.title(), song.title());

}

TEST_F(SingleSong, UpdateSongSyncedLyrics) {

  AddDummySong();
  if (HasFatalFailure()) return;

  backend_->UpdateSongLyrics(1, false, u"strawberry lyrics"_s, static_cast<int>(Song::StorageType::Tag), false, false);

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsLyricsChanged);

  backend_->UpdateSongLyrics(1, true, u"[00:01.00]Line one"_s, static_cast<int>(Song::StorageType::Database), false, true);

  // Only the synchronized lyrics are to be saved to the tags.
  ASSERT_EQ(1, spy.count());
  EXPECT_FALSE(spy[0][1].toBool());
  EXPECT_TRUE(spy[0][2].toBool());

  // The lyrics are not changed.
  const Song song = backend_->GetSongById(1);
  EXPECT_EQ(u"[00:01.00]Line one"_s, song.synced_lyrics());
  EXPECT_EQ(Song::StorageType::Database, song.synced_lyrics_storage_type());
  EXPECT_EQ(u"strawberry lyrics"_s, song.lyrics());
  EXPECT_EQ(Song::StorageType::Tag, song.lyrics_storage_type());

}

TEST_F(SingleSong, UpdateSongLyricsNotSavingTags) {

  AddDummySong();
  if (HasFatalFailure()) return;

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsLyricsChanged);

  backend_->UpdateSongLyrics(1, false, u"strawberry lyrics"_s, static_cast<int>(Song::StorageType::Database), false, false);

  ASSERT_EQ(1, spy.count());
  EXPECT_FALSE(spy[0][1].toBool());
  EXPECT_FALSE(spy[0][2].toBool());

}

TEST_F(SingleSong, UpdateSongLyricsOnlyIfEmpty) {

  AddDummySong();
  if (HasFatalFailure()) return;

  backend_->UpdateSongLyrics(1, false, u"existing lyrics"_s, static_cast<int>(Song::StorageType::Tag), false, false);

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsLyricsChanged);

  // Lyrics added in the meantime are not replaced by lyrics found automatically.
  backend_->UpdateSongLyrics(1, false, u"fetched lyrics"_s, static_cast<int>(Song::StorageType::Database), true, true);
  EXPECT_EQ(0, spy.count());
  {
    const Song song = backend_->GetSongById(1);
    EXPECT_EQ(u"existing lyrics"_s, song.lyrics());
    EXPECT_EQ(Song::StorageType::Tag, song.lyrics_storage_type());
  }

  // The synchronized lyrics are still empty, so they are set.
  backend_->UpdateSongLyrics(1, true, u"[00:01.00]Line one"_s, static_cast<int>(Song::StorageType::Database), true, true);
  EXPECT_EQ(1, spy.count());
  {
    const Song song = backend_->GetSongById(1);
    EXPECT_EQ(u"[00:01.00]Line one"_s, song.synced_lyrics());
    EXPECT_EQ(Song::StorageType::Database, song.synced_lyrics_storage_type());
  }

}

TEST_F(SingleSong, UpdateSongLyricsOnlyIfEmptyCleared) {

  AddDummySong();
  if (HasFatalFailure()) return;

  // Empty lyrics stored in the database are lyrics cleared on purpose.
  backend_->UpdateSongLyrics(1, false, QString(), static_cast<int>(Song::StorageType::Database), false, false);

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsLyricsChanged);

  backend_->UpdateSongLyrics(1, false, u"fetched lyrics"_s, static_cast<int>(Song::StorageType::Database), true, true);
  EXPECT_EQ(0, spy.count());

  const Song song = backend_->GetSongById(1);
  EXPECT_TRUE(song.lyrics().isEmpty());
  EXPECT_EQ(Song::StorageType::Database, song.lyrics_storage_type());

}

TEST_F(SingleSong, UpdateSongLyricsClear) {

  AddDummySong();
  if (HasFatalFailure()) return;

  backend_->UpdateSongLyrics(1, false, u"strawberry lyrics"_s, static_cast<int>(Song::StorageType::Database), false, false);
  backend_->UpdateSongLyrics(1, false, QString(), static_cast<int>(Song::StorageType::None), false, false);

  const Song song = backend_->GetSongById(1);
  EXPECT_TRUE(song.lyrics().isEmpty());
  EXPECT_EQ(Song::StorageType::None, song.lyrics_storage_type());

}

TEST_F(SingleSong, UpdateSongLyricsStorageType) {

  AddDummySong();
  if (HasFatalFailure()) return;

  backend_->UpdateSongLyrics(1, false, u"strawberry lyrics"_s, static_cast<int>(Song::StorageType::Database), false, false);

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsLyricsChanged);

  backend_->UpdateSongLyricsStorageType(1, false, u"strawberry lyrics"_s, static_cast<int>(Song::StorageType::Database), static_cast<int>(Song::StorageType::Tag));

  // Nothing more is saved to the tags after changing the storage type.
  ASSERT_EQ(1, spy.count());
  EXPECT_FALSE(spy[0][1].toBool());
  EXPECT_FALSE(spy[0][2].toBool());

  const Song song = backend_->GetSongById(1);
  EXPECT_EQ(u"strawberry lyrics"_s, song.lyrics());
  EXPECT_EQ(Song::StorageType::Tag, song.lyrics_storage_type());

}

TEST_F(SingleSong, UpdateSongLyricsStorageTypeChangedLyrics) {

  AddDummySong();
  if (HasFatalFailure()) return;

  // The lyrics were changed while they were being written to the tags.
  backend_->UpdateSongLyrics(1, false, u"newer lyrics"_s, static_cast<int>(Song::StorageType::Database), false, false);

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsLyricsChanged);

  backend_->UpdateSongLyricsStorageType(1, false, u"strawberry lyrics"_s, static_cast<int>(Song::StorageType::Database), static_cast<int>(Song::StorageType::Tag));
  EXPECT_EQ(0, spy.count());

  const Song song = backend_->GetSongById(1);
  EXPECT_EQ(u"newer lyrics"_s, song.lyrics());
  EXPECT_EQ(Song::StorageType::Database, song.lyrics_storage_type());

}

TEST_F(SingleSong, UpdateSongLyricsStorageTypeChangedStorageType) {

  AddDummySong();
  if (HasFatalFailure()) return;

  // The same synchronized lyrics were saved to an LRC file while they were being written to the tags.
  backend_->UpdateSongLyrics(1, true, u"[00:01.00]Line one"_s, static_cast<int>(Song::StorageType::File), false, false);

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsLyricsChanged);

  backend_->UpdateSongLyricsStorageType(1, true, u"[00:01.00]Line one"_s, static_cast<int>(Song::StorageType::Database), static_cast<int>(Song::StorageType::Tag));
  EXPECT_EQ(0, spy.count());

  const Song song = backend_->GetSongById(1);
  EXPECT_EQ(Song::StorageType::File, song.synced_lyrics_storage_type());

}

TEST_F(SingleSong, FindSongsInDirectory) {

  AddDummySong();
  if (HasFatalFailure()) return;

  SongList songs = backend_->FindSongsInDirectory(1);
  ASSERT_EQ(1, songs.size());
  EXPECT_EQ(song_.album(), songs[0].album());
  EXPECT_EQ(song_.artist(), songs[0].artist());
  EXPECT_EQ(song_.title(), songs[0].title());
  EXPECT_EQ(1, songs[0].id());

}

TEST_F(SingleSong, UpdateSong) {

  AddDummySong();
  if (HasFatalFailure()) return;

  Song new_song(song_);
  new_song.set_id(1);
  new_song.set_title(u"A different title"_s);

  QSignalSpy added_spy(&*backend_, &CollectionBackend::SongsAdded);
  QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
  QSignalSpy deleted_spy(&*backend_, &CollectionBackend::SongsDeleted);

  backend_->AddOrUpdateSongs(SongList() << new_song);

  ASSERT_EQ(0, added_spy.size());
  ASSERT_EQ(1, changed_spy.size());
  ASSERT_EQ(0, deleted_spy.size());

  SongList songs_changed = *(reinterpret_cast<SongList*>(changed_spy[0][0].data()));
  ASSERT_EQ(1, songs_changed.size());
  EXPECT_EQ(u"A different title"_s, songs_changed[0].title());
  EXPECT_EQ(1, songs_changed[0].id());

}

TEST_F(SingleSong, DeleteSongs) {

  AddDummySong();
  if (HasFatalFailure()) return;

  Song new_song(song_);
  new_song.set_id(1);

  QSignalSpy deleted_spy(&*backend_, &CollectionBackend::SongsDeleted);

  backend_->DeleteSongs(SongList() << new_song);

  ASSERT_EQ(1, deleted_spy.size());

  SongList songs_deleted = *(reinterpret_cast<SongList*>(deleted_spy[0][0].data()));
  ASSERT_EQ(1, songs_deleted.size());
  EXPECT_EQ(u"Title"_s, songs_deleted[0].title());
  EXPECT_EQ(1, songs_deleted[0].id());

  // Check we can't retrieve that song any more
  Song song = backend_->GetSongById(1);
  EXPECT_FALSE(song.is_valid());
  EXPECT_EQ(-1, song.id());

  // And the artist or album shouldn't show up either
  QStringList artists = backend_->GetAllArtists();
  EXPECT_EQ(0, artists.size());

  CollectionBackend::AlbumList albums = backend_->GetAllAlbums();
  EXPECT_EQ(0, albums.size());

}

TEST_F(SingleSong, MarkSongsUnavailable) {

  AddDummySong();
  if (HasFatalFailure()) return;

  Song new_song(song_);
  new_song.set_id(1);

  QSignalSpy deleted_spy(&*backend_, &CollectionBackend::SongsDeleted);

  backend_->MarkSongsUnavailable(SongList() << new_song);

  ASSERT_EQ(1, deleted_spy.size());

  SongList songs_deleted = *(reinterpret_cast<SongList*>(deleted_spy[0][0].data()));
  ASSERT_EQ(1, songs_deleted.size());
  EXPECT_EQ(u"Title"_s, songs_deleted[0].title());
  EXPECT_EQ(1, songs_deleted[0].id());

  // Check the song is marked as deleted.
  Song song = backend_->GetSongById(1);
  EXPECT_TRUE(song.is_valid());
  EXPECT_TRUE(song.unavailable());

  // And the artist or album shouldn't show up either
  QStringList artists = backend_->GetAllArtists();
  EXPECT_EQ(0, artists.size());

  CollectionBackend::AlbumList albums = backend_->GetAllAlbums();
  EXPECT_EQ(0, albums.size());

}

// A song which becomes unavailable is last seen now, so it's expired by when it became unavailable, a song which was already unavailable keeps when it was last seen.
TEST_F(SingleSong, MarkSongsUnavailableUpdatesLastSeen) {

  AddDummySong();
  if (HasFatalFailure()) return;

  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET lastseen = 1").arg(QLatin1String(CollectionManager::kSongsTable))));
  }

  const qint64 time = QDateTime::currentSecsSinceEpoch();
  Song song = backend_->GetSongById(1);
  ASSERT_TRUE(song.is_valid());
  backend_->MarkSongsUnavailable(SongList() << song);
  song = backend_->GetSongById(1);
  EXPECT_TRUE(song.unavailable());
  EXPECT_GE(song.lastseen(), time);

  // Marking it unavailable again doesn't change when it was last seen.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET lastseen = 2").arg(QLatin1String(CollectionManager::kSongsTable))));
  }
  backend_->MarkSongsUnavailable(SongList() << song);
  song = backend_->GetSongById(1);
  EXPECT_TRUE(song.unavailable());
  EXPECT_EQ(2, song.lastseen());

  // Neither does marking it available, the scan updates it for available songs.
  backend_->MarkSongsUnavailable(SongList() << song, false);
  song = backend_->GetSongById(1);
  EXPECT_FALSE(song.unavailable());
  EXPECT_EQ(2, song.lastseen());

}

// Regression test: the songs which were made available again were reported as the scan read them, so changes made during the scan, like the play count, were not shown.
TEST_F(SingleSong, MarkSongsAvailableReportsCurrentSongs) {

  AddDummySong();
  if (HasFatalFailure()) return;

  backend_->MarkSongsUnavailable(SongList() << backend_->GetSongById(1));
  const Song scanned_song = backend_->GetSongById(1);
  ASSERT_TRUE(scanned_song.is_valid());
  ASSERT_TRUE(scanned_song.unavailable());
  ASSERT_EQ(0U, scanned_song.playcount());

  // The song is played and rated after the scan read it.
  backend_->IncrementPlayCount(1);
  backend_->UpdateSongRating(1, 0.8F);

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsAdded);
  backend_->MarkSongsUnavailable(SongList() << scanned_song, false);

  ASSERT_EQ(1, spy.count());
  const SongList songs = spy.at(0).at(0).value<SongList>();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(1, songs.at(0).id());
  EXPECT_FALSE(songs.at(0).unavailable());
  EXPECT_EQ(1U, songs.at(0).playcount());
  EXPECT_FLOAT_EQ(0.8F, songs.at(0).rating());

}

// Regression test: a song moved to the path of another song, like when a file is overwritten by organizing, couldn't be updated, the URL is unique, so the song kept the old path, and its statistics were lost.
TEST_F(CollectionBackendTest, SongMovedToPathOfOtherSongReplacesIt) {

  backend_->AddDirectory(u"/tmp"_s);
  Song moved_song = MakeDummySong(1);
  moved_song.set_url(QUrl::fromLocalFile(u"/tmp/moved.flac"_s));
  moved_song.set_playcount(5);
  Song other_song = MakeDummySong(1);
  other_song.set_url(QUrl::fromLocalFile(u"/tmp/other.flac"_s));
  backend_->AddOrUpdateSongs(SongList() << moved_song << other_song);
  moved_song = backend_->GetSongsByUrl(QUrl::fromLocalFile(u"/tmp/moved.flac"_s)).value(0);
  other_song = backend_->GetSongsByUrl(QUrl::fromLocalFile(u"/tmp/other.flac"_s)).value(0);
  ASSERT_TRUE(moved_song.is_valid());
  ASSERT_TRUE(other_song.is_valid());

  QSignalSpy spy_deleted(&*backend_, &CollectionBackend::SongsDeleted);
  backend_->SongPathChanged(moved_song, QFileInfo(u"/tmp/other.flac"_s), std::nullopt);

  const Song song = backend_->GetSongById(moved_song.id());
  ASSERT_TRUE(song.is_valid());
  EXPECT_EQ(QUrl::fromLocalFile(u"/tmp/other.flac"_s), song.url());
  EXPECT_EQ(5U, song.playcount());
  EXPECT_FALSE(backend_->GetSongById(other_song.id()).is_valid());
  ASSERT_EQ(1, spy_deleted.count());
  const SongList deleted_songs = spy_deleted.at(0).at(0).value<SongList>();
  ASSERT_EQ(1, deleted_songs.count());
  EXPECT_EQ(other_song.id(), deleted_songs.at(0).id());

}

// Regression test: the song from when the organize job was set up was saved with the new path, so the changes made while the file was moved, like playing it, were reverted.
TEST_F(CollectionBackendTest, SongPathChangedKeepsChangesMadeWhileMoving) {

  backend_->AddDirectory(u"/tmp"_s);
  Song song = MakeDummySong(1);
  song.set_url(QUrl::fromLocalFile(u"/tmp/moved.flac"_s));
  backend_->AddOrUpdateSongs(SongList() << song);
  const Song organized_song = backend_->GetSongsByUrl(QUrl::fromLocalFile(u"/tmp/moved.flac"_s)).value(0);
  ASSERT_TRUE(organized_song.is_valid());

  // Played, rated and analyzed while it's moved, and the scan found the original file missing.
  Song changed_song = organized_song;
  changed_song.set_playcount(5);
  changed_song.set_rating(0.8F);
  changed_song.set_fingerprint(u"fingerprint"_s);
  changed_song.set_ebur128_integrated_loudness_lufs(-14.0);
  backend_->AddOrUpdateSongs(SongList() << changed_song);
  backend_->MarkSongsUnavailable(SongList() << changed_song);
  ASSERT_TRUE(backend_->GetSongById(organized_song.id()).unavailable());

  backend_->SongPathChanged(organized_song, QFileInfo(u"/tmp/new/moved.flac"_s), std::nullopt);

  const Song moved_song = backend_->GetSongById(organized_song.id());
  ASSERT_TRUE(moved_song.is_valid());
  EXPECT_EQ(QUrl::fromLocalFile(u"/tmp/new/moved.flac"_s), moved_song.url());
  EXPECT_EQ(u"moved.flac"_s, moved_song.basefilename());
  EXPECT_FALSE(moved_song.unavailable());
  EXPECT_EQ(5U, moved_song.playcount());
  EXPECT_FLOAT_EQ(0.8F, moved_song.rating());
  EXPECT_EQ(u"fingerprint"_s, moved_song.fingerprint());
  EXPECT_EQ(std::optional<double>(-14.0), moved_song.ebur128_integrated_loudness_lufs());

}

// Regression test: songs which were too short or too quiet to be measured are stored with an infinite loudness in existing databases.
TEST_F(CollectionBackendTest, InfiniteLoudnessIsReadAsFailedAnalysis) {

  backend_->AddDirectory(u"/tmp"_s);
  Song song = MakeDummySong(1);
  song.set_url(QUrl::fromLocalFile(u"/tmp/silent.flac"_s));
  song.set_ebur128_integrated_loudness_lufs(-std::numeric_limits<double>::infinity());
  song.set_ebur128_loudness_range_lu(0.0);
  backend_->AddOrUpdateSongs(SongList() << song);

  const Song silent_song = backend_->GetSongsByUrl(QUrl::fromLocalFile(u"/tmp/silent.flac"_s)).value(0);
  ASSERT_TRUE(silent_song.is_valid());
  EXPECT_FALSE(silent_song.ebur128_integrated_loudness_lufs().has_value());
  EXPECT_FALSE(silent_song.ebur128_loudness_range_lu().has_value());
  EXPECT_TRUE(silent_song.ebur128_analysis_failed());

}

// A song which was deleted while it was moved is not added again.
TEST_F(CollectionBackendTest, SongPathChangedDoesNotAddDeletedSong) {

  backend_->AddDirectory(u"/tmp"_s);
  Song song = MakeDummySong(1);
  song.set_url(QUrl::fromLocalFile(u"/tmp/moved.flac"_s));
  backend_->AddOrUpdateSongs(SongList() << song);
  const Song organized_song = backend_->GetSongsByUrl(QUrl::fromLocalFile(u"/tmp/moved.flac"_s)).value(0);
  ASSERT_TRUE(organized_song.is_valid());
  backend_->DeleteSongs(SongList() << organized_song);

  backend_->SongPathChanged(organized_song, QFileInfo(u"/tmp/new/moved.flac"_s), std::nullopt);

  EXPECT_TRUE(backend_->GetAllSongs().isEmpty());

}

// Two songs which are swapped in one update don't remove each other.
TEST_F(CollectionBackendTest, SwappedSongsAreNotRemoved) {

  backend_->AddDirectory(u"/tmp"_s);
  Song song1 = MakeDummySong(1);
  song1.set_url(QUrl::fromLocalFile(u"/tmp/1.flac"_s));
  Song song2 = MakeDummySong(1);
  song2.set_url(QUrl::fromLocalFile(u"/tmp/2.flac"_s));
  backend_->AddOrUpdateSongs(SongList() << song1 << song2);
  song1 = backend_->GetSongsByUrl(QUrl::fromLocalFile(u"/tmp/1.flac"_s)).value(0);
  song2 = backend_->GetSongsByUrl(QUrl::fromLocalFile(u"/tmp/2.flac"_s)).value(0);
  ASSERT_TRUE(song1.is_valid());
  ASSERT_TRUE(song2.is_valid());

  song1.set_url(QUrl::fromLocalFile(u"/tmp/2.flac"_s));
  song2.set_url(QUrl::fromLocalFile(u"/tmp/1.flac"_s));
  backend_->AddOrUpdateSongs(SongList() << song1 << song2);

  EXPECT_TRUE(backend_->GetSongById(song1.id()).is_valid());
  EXPECT_TRUE(backend_->GetSongById(song2.id()).is_valid());

}

// Regression test: an unavailable song wasn't expired when a playlist item of another source had the same ID, like a song of a streaming service.
TEST_F(SingleSong, ExpireSongsIgnoresPlaylistItemsOfOtherSources) {

  AddDummySong();
  if (HasFatalFailure()) return;

  Song song = backend_->GetSongById(1);
  ASSERT_TRUE(song.is_valid());
  backend_->MarkSongsUnavailable(SongList() << song);
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET lastseen = 1").arg(QLatin1String(CollectionManager::kSongsTable))));
    ASSERT_TRUE(q.exec(QStringLiteral("INSERT INTO playlist_items (playlist, type, collection_id) VALUES (1, %1, 1)").arg(static_cast<int>(Song::Source::Subsonic))));
  }

  // A playlist item of the song itself keeps it.
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("INSERT INTO playlist_items (playlist, type, collection_id) VALUES (2, %1, 1)").arg(static_cast<int>(Song::Source::Collection))));
  }
  backend_->ExpireSongs(1, 1);
  EXPECT_TRUE(backend_->GetSongById(1).is_valid());

  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(u"DELETE FROM playlist_items WHERE playlist = 2"_s));
  }
  backend_->ExpireSongs(1, 1);
  EXPECT_FALSE(backend_->GetSongById(1).is_valid());

}

// Regression test: a song moved to another collection directory could be marked unavailable at the new path, when the scan of the directory it was in found it before it was updated with the new path by the scan of the other directory.
TEST_F(SingleSong, MarkSongsUnavailableIgnoresMovedSongs) {

  AddDummySong();
  if (HasFatalFailure()) return;

  const Song song_before_move = backend_->GetSongById(1);
  ASSERT_TRUE(song_before_move.is_valid());

  Song moved_song = song_before_move;
  moved_song.set_url(QUrl::fromLocalFile(u"/tmp/moved/foo.flac"_s));
  backend_->AddOrUpdateSongs(SongList() << moved_song);
  ASSERT_EQ(QUrl::fromLocalFile(u"/tmp/moved/foo.flac"_s), backend_->GetSongById(1).url());

  QSignalSpy spy_deleted(&*backend_, &CollectionBackend::SongsDeleted);
  backend_->MarkSongsUnavailable(SongList() << song_before_move);
  EXPECT_FALSE(backend_->GetSongById(1).unavailable());
  EXPECT_EQ(0, spy_deleted.count());

  // The song with the new path is still marked unavailable.
  backend_->MarkSongsUnavailable(SongList() << backend_->GetSongById(1));
  EXPECT_TRUE(backend_->GetSongById(1).unavailable());
  EXPECT_EQ(1, spy_deleted.count());

  // And it's not marked available again with the old path.
  QSignalSpy spy_added(&*backend_, &CollectionBackend::SongsAdded);
  backend_->MarkSongsUnavailable(SongList() << song_before_move, false);
  EXPECT_TRUE(backend_->GetSongById(1).unavailable());
  EXPECT_EQ(0, spy_added.count());

}

// A scan only updates the songs when it's finished, the user set data changed since the scan read the song, for example by playing the song during the scan, is kept.
TEST_F(SingleSong, ScannedSongKeepsUserSetDataChangedDuringScan) {

  AddDummySong();
  if (HasFatalFailure()) return;

  const Song previous_song = backend_->GetSongById(1);
  ASSERT_TRUE(previous_song.is_valid());

  // Changed while the scan was running.
  backend_->IncrementPlayCount(1);
  backend_->UpdateSongRating(1, 0.8F);
  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET art_manual = 'file:///cover.jpg', compilation_on = 1, lyrics = 'Lyrics', lyrics_storage_type = %2").arg(QLatin1String(CollectionManager::kSongsTable)).arg(static_cast<int>(Song::StorageType::Database))));
  }

  // The scan read new tags.
  Song scanned_song(previous_song);
  scanned_song.set_title(u"New title"_s);

  QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
  backend_->AddOrUpdateScannedSongs(SongList() << scanned_song, SongList() << previous_song);

  const Song song = backend_->GetSongById(1);
  EXPECT_EQ(u"New title"_s, song.title());
  EXPECT_EQ(1U, song.playcount());
  EXPECT_GT(song.lastplayed(), 0);
  EXPECT_FLOAT_EQ(0.8F, song.rating());
  EXPECT_EQ(QUrl(u"file:///cover.jpg"_s), song.art_manual());
  EXPECT_TRUE(song.compilation_on());
  EXPECT_EQ(u"Lyrics"_s, song.lyrics());
  EXPECT_EQ(Song::StorageType::Database, song.lyrics_storage_type());

  // The models are updated with the kept data too.
  ASSERT_EQ(1, changed_spy.count());
  const SongList changed_songs = changed_spy[0][0].value<SongList>();
  ASSERT_EQ(1, changed_songs.count());
  EXPECT_EQ(1U, changed_songs[0].playcount());
  EXPECT_FLOAT_EQ(0.8F, changed_songs[0].rating());

}

// Regression test: a song which was moved during the scan, like by organize, got the old path back when the scan was finished.
TEST_F(SingleSong, ScannedSongMovedDuringScanKeepsNewPath) {

  AddDummySong();
  if (HasFatalFailure()) return;

  const Song previous_song = backend_->GetSongById(1);
  ASSERT_TRUE(previous_song.is_valid());

  Song scanned_song(previous_song);
  scanned_song.set_title(u"New title"_s);

  backend_->SongPathChanged(previous_song, QFileInfo(u"/tmp/moved.flac"_s), std::nullopt);

  QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
  backend_->AddOrUpdateScannedSongs(SongList() << scanned_song, SongList() << previous_song);
  EXPECT_EQ(0, changed_spy.count());
  EXPECT_EQ(QUrl::fromLocalFile(u"/tmp/moved.flac"_s), backend_->GetSongById(1).url());

  // A scan which found the song at the new path updates it, also when it started before the path was changed.
  scanned_song.set_url(QUrl::fromLocalFile(u"/tmp/moved.flac"_s));
  backend_->AddOrUpdateScannedSongs(SongList() << scanned_song, SongList() << previous_song);
  EXPECT_EQ(1, changed_spy.count());
  EXPECT_EQ(QUrl::fromLocalFile(u"/tmp/moved.flac"_s), backend_->GetSongById(1).url());
  EXPECT_EQ(u"New title"_s, backend_->GetSongById(1).title());

}

// Regression test: a song which was moved during the scan, like by organize, was deleted when the scan didn't find it at the old path.
TEST_F(SingleSong, MissingSongMovedDuringScanIsNotDeleted) {

  AddDummySong();
  if (HasFatalFailure()) return;

  const Song song_before_move = backend_->GetSongById(1);
  ASSERT_TRUE(song_before_move.is_valid());
  backend_->SongPathChanged(song_before_move, QFileInfo(u"/tmp/moved.flac"_s), std::nullopt);

  QSignalSpy deleted_spy(&*backend_, &CollectionBackend::SongsDeleted);
  backend_->DeleteMissingSongs(SongList() << song_before_move);
  EXPECT_EQ(0, deleted_spy.count());
  const Song moved_song = backend_->GetSongById(1);
  ASSERT_TRUE(moved_song.is_valid());

  // It's deleted when it's missing at the path it has now.
  backend_->DeleteMissingSongs(SongList() << moved_song);
  ASSERT_EQ(1, deleted_spy.count());
  EXPECT_EQ(1, deleted_spy.at(0).at(0).value<SongList>().count());
  EXPECT_FALSE(backend_->GetSongById(1).is_valid());

}

// What was edited is saved, and the other changes to the song while it was edited are kept.
TEST_F(SingleSong, EditedSongKeepsChangesWhileEdited) {

  AddDummySong();
  if (HasFatalFailure()) return;

  backend_->UpdateSongRating(1, 0.4F);
  backend_->IncrementPlayCount(1);
  const Song previous_song = backend_->GetSongById(1);
  ASSERT_TRUE(previous_song.is_valid());
  ASSERT_EQ(Song::StorageType::None, previous_song.synced_lyrics_storage_type());

  // Played, rated, analyzed and moved while it's edited.
  Song changed_song = previous_song;
  changed_song.set_playcount(5);
  changed_song.set_skipcount(2);
  changed_song.set_lastplayed(previous_song.lastplayed() + 100);
  changed_song.set_rating(0.8F);
  changed_song.set_fingerprint(u"fingerprint"_s);
  changed_song.set_ebur128_integrated_loudness_lufs(-14.0);
  changed_song.set_art_manual(QUrl(u"file:///cover.jpg"_s));
  changed_song.set_compilation_on(true);
  changed_song.set_synced_lyrics(u"[00:01.00]Synced lyrics"_s);
  changed_song.set_synced_lyrics_storage_type(Song::StorageType::Database);
  backend_->AddOrUpdateSongs(SongList() << changed_song);
  backend_->SongPathChanged(previous_song, QFileInfo(u"/tmp/moved.flac"_s), std::nullopt);

  Song edited_song = previous_song;
  edited_song.set_title(u"New title"_s);
  // Preselected by the editor.
  edited_song.set_synced_lyrics_storage_type(Song::StorageType::Tag);
  QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
  backend_->UpdateEditedSongs(SongList() << edited_song, SongList() << previous_song);

  Song song = backend_->GetSongById(1);
  EXPECT_EQ(u"New title"_s, song.title());
  EXPECT_EQ(QUrl::fromLocalFile(u"/tmp/moved.flac"_s), song.url());
  EXPECT_EQ(5U, song.playcount());
  EXPECT_EQ(2U, song.skipcount());
  EXPECT_EQ(previous_song.lastplayed() + 100, song.lastplayed());
  EXPECT_FLOAT_EQ(0.8F, song.rating());
  EXPECT_EQ(u"fingerprint"_s, song.fingerprint());
  EXPECT_EQ(std::optional<double>(-14.0), song.ebur128_integrated_loudness_lufs());
  EXPECT_EQ(QUrl(u"file:///cover.jpg"_s), song.art_manual());
  EXPECT_TRUE(song.compilation_on());
  EXPECT_EQ(u"[00:01.00]Synced lyrics"_s, song.synced_lyrics());
  EXPECT_EQ(Song::StorageType::Database, song.synced_lyrics_storage_type());

  // The models are updated with the kept changes too.
  ASSERT_EQ(1, changed_spy.count());
  const SongList changed_songs = changed_spy.at(0).at(0).value<SongList>();
  ASSERT_EQ(1, changed_songs.count());
  EXPECT_EQ(5U, changed_songs.first().playcount());

  // The rating, the cover, the lyrics and resetting the play statistics are saved when they were edited, also when they were changed in the meantime.
  edited_song = previous_song;
  edited_song.set_playcount(0);
  edited_song.set_lastplayed(-1);
  edited_song.set_rating(0.2F);
  edited_song.set_art_manual(QUrl(u"file:///edited.jpg"_s));
  edited_song.set_synced_lyrics(u"[00:01.00]Edited lyrics"_s);
  edited_song.set_synced_lyrics_storage_type(Song::StorageType::Database);
  backend_->UpdateEditedSongs(SongList() << edited_song, SongList() << previous_song);

  song = backend_->GetSongById(1);
  EXPECT_EQ(0U, song.playcount());
  EXPECT_EQ(-1, song.lastplayed());
  EXPECT_FLOAT_EQ(0.2F, song.rating());
  EXPECT_EQ(QUrl(u"file:///edited.jpg"_s), song.art_manual());
  EXPECT_EQ(u"[00:01.00]Edited lyrics"_s, song.synced_lyrics());

}

// A song which was deleted while it was edited is not added again.
TEST_F(SingleSong, EditedSongDeletedWhileEditedIsNotAdded) {

  AddDummySong();
  if (HasFatalFailure()) return;

  const Song song = backend_->GetSongById(1);
  ASSERT_TRUE(song.is_valid());
  backend_->DeleteSongs(SongList() << song);
  backend_->UpdateEditedSongs(SongList() << song, SongList() << song);
  EXPECT_TRUE(backend_->GetAllSongs().isEmpty());

}

// Play statistics which were reset during the scan stay reset.
TEST_F(SingleSong, ScannedSongKeepsPlayStatisticsResetDuringScan) {

  AddDummySong();
  if (HasFatalFailure()) return;

  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET playcount = 3, skipcount = 2, lastplayed = 100").arg(QLatin1String(CollectionManager::kSongsTable))));
  }
  const Song previous_song = backend_->GetSongById(1);
  ASSERT_EQ(3U, previous_song.playcount());

  backend_->ResetPlayStatistics(1);

  Song scanned_song(previous_song);
  scanned_song.set_title(u"New title"_s);
  backend_->AddOrUpdateScannedSongs(SongList() << scanned_song, SongList() << previous_song);

  const Song song = backend_->GetSongById(1);
  EXPECT_EQ(u"New title"_s, song.title());
  EXPECT_EQ(0U, song.playcount());
  EXPECT_EQ(0U, song.skipcount());
  EXPECT_LE(song.lastplayed(), 0);

}

// A skip during the scan only changes the skip count, the play count read from the file, when it's set to overwrite the play count, is kept.
TEST_F(SingleSong, ScannedSongKeepsPlayCountFromFileWhenSkippedDuringScan) {

  AddDummySong();
  if (HasFatalFailure()) return;

  {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    ASSERT_TRUE(q.exec(QStringLiteral("UPDATE %1 SET playcount = 3").arg(QLatin1String(CollectionManager::kSongsTable))));
  }
  const Song previous_song = backend_->GetSongById(1);
  ASSERT_EQ(3U, previous_song.playcount());

  backend_->IncrementSkipCount(1, 0.1F);

  Song scanned_song(previous_song);
  scanned_song.set_playcount(5);
  backend_->AddOrUpdateScannedSongs(SongList() << scanned_song, SongList() << previous_song);

  const Song song = backend_->GetSongById(1);
  EXPECT_EQ(5U, song.playcount());
  EXPECT_EQ(1U, song.skipcount());

}

// Play statistics changed during the scan end up like when they were changed before the scan read the song.
// For example, after the play statistics were reset, the play count is 0, so the scan uses the play count read from the file.
TEST_F(SingleSong, ScannedSongPlayStatisticsChangedDuringScanLikeBeforeScan) {

  AddDummySong();
  if (HasFatalFailure()) return;

  const auto set_statistics = [this]() {
    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    return q.exec(QStringLiteral("UPDATE %1 SET playcount = 0, skipcount = 2, lastplayed = 100").arg(QLatin1String(CollectionManager::kSongsTable)));
  };
  // The scan reads the play count from the file, like CollectionWatcher does when the play count in the collection is 0, or when it's set to overwrite the play count.
  const auto scanned_song = [](const Song &song_read) {
    Song song(song_read);
    song.set_title(u"New title"_s);
    song.set_playcount(5);
    return song;
  };

  const QList<std::function<void()>> changes = {
    [this]() { backend_->ResetPlayStatistics(1); },
    [this]() {
      backend_->ResetPlayStatistics(1);
      backend_->IncrementSkipCount(1, 0.1F);
    },
  };
  for (qsizetype i = 0; i < changes.count(); ++i) {
    SCOPED_TRACE(i);

    // Changed before the scan read the song.
    ASSERT_TRUE(set_statistics());
    changes[i]();
    Song previous_song = backend_->GetSongById(1);
    backend_->AddOrUpdateScannedSongs(SongList() << scanned_song(previous_song), SongList() << previous_song);
    const Song song_changed_before = backend_->GetSongById(1);
    EXPECT_EQ(5U, song_changed_before.playcount());
    EXPECT_LE(song_changed_before.lastplayed(), 0);

    // Changed while the scan was running.
    ASSERT_TRUE(set_statistics());
    previous_song = backend_->GetSongById(1);
    changes[i]();
    backend_->AddOrUpdateScannedSongs(SongList() << scanned_song(previous_song), SongList() << previous_song);
    const Song song_changed_during = backend_->GetSongById(1);
    EXPECT_EQ(song_changed_before.playcount(), song_changed_during.playcount());
    EXPECT_EQ(song_changed_before.skipcount(), song_changed_during.skipcount());
    EXPECT_EQ(song_changed_before.lastplayed(), song_changed_during.lastplayed());
  }

}

// The user set data which the scan read from the file, when it's set to overwrite the play count and rating, is stored when it wasn't changed during the scan.
TEST_F(SingleSong, ScannedSongUserSetDataFromFile) {

  AddDummySong();
  if (HasFatalFailure()) return;

  const Song previous_song = backend_->GetSongById(1);
  ASSERT_TRUE(previous_song.is_valid());

  Song scanned_song(previous_song);
  scanned_song.set_playcount(5);
  scanned_song.set_rating(0.6F);
  backend_->AddOrUpdateScannedSongs(SongList() << scanned_song, SongList() << previous_song);

  const Song song = backend_->GetSongById(1);
  EXPECT_EQ(5U, song.playcount());
  EXPECT_FLOAT_EQ(0.6F, song.rating());

}

// Synchronized lyrics saved to an LRC file during the scan are kept with the LRC file's mtime, so the next scan doesn't see the LRC file as changed.
TEST_F(SingleSong, ScannedSongKeepsSyncedLyricsSavedDuringScan) {

  AddDummySong();
  if (HasFatalFailure()) return;

  const Song previous_song = backend_->GetSongById(1);
  ASSERT_TRUE(previous_song.is_valid());

  // Saved to the LRC file while the scan was running.
  Song lyrics_song(previous_song);
  lyrics_song.set_synced_lyrics(u"[00:01.00]Lyrics"_s);
  lyrics_song.set_synced_lyrics_storage_type(Song::StorageType::File);
  lyrics_song.set_lrc_mtime(1234);
  backend_->UpdateSongsLyrics(SongList(), SongList() << lyrics_song);
  ASSERT_EQ(1234, backend_->GetSongById(1).lrc_mtime());

  Song scanned_song(previous_song);
  scanned_song.set_title(u"New title"_s);
  backend_->AddOrUpdateScannedSongs(SongList() << scanned_song, SongList() << previous_song);

  const Song song = backend_->GetSongById(1);
  EXPECT_EQ(u"New title"_s, song.title());
  EXPECT_EQ(u"[00:01.00]Lyrics"_s, song.synced_lyrics());
  EXPECT_EQ(Song::StorageType::File, song.synced_lyrics_storage_type());
  EXPECT_EQ(1234, song.lrc_mtime());

}

// Regression tests for duplicate-URL insertion: AddOrUpdateSongs() must not create a second row when a song with id == -1 arrives for a URL that is already in the database.

TEST_F(SingleSong, ReAddSameUrlDoesNotDuplicate) {

  AddDummySong();
  if (HasFatalFailure()) return;

  // The collection watcher would normally set the id, but a missed match hands us a fresh song
  // (id == -1) for a URL that already exists.
  Song readd(song_);
  readd.set_id(-1);
  readd.set_title(u"Title changed"_s);

  QSignalSpy added_spy(&*backend_, &CollectionBackend::SongsAdded);
  QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);

  backend_->AddOrUpdateSongs(SongList() << readd);

  EXPECT_EQ(0, added_spy.count());
  EXPECT_EQ(1, changed_spy.count());

  const SongList all = backend_->GetAllSongs();
  ASSERT_EQ(1, all.count());
  EXPECT_EQ(1, all[0].id());
  EXPECT_EQ(u"Title changed"_s, all[0].title());

}

TEST_F(SingleSong, ReAddSameUrlUnderDifferentDirectoryDoesNotDuplicate) {

  AddDummySong();
  if (HasFatalFailure()) return;

  backend_->AddDirectory(u"/tmp/sub"_s);  // ID 2

  // Same URL discovered under a different directory_id (the watcher's match snapshot is dir-scoped).
  Song readd(song_);
  readd.set_id(-1);
  readd.set_directory_id(2);

  backend_->AddOrUpdateSongs(SongList() << readd);

  const SongList all = backend_->GetAllSongs();
  ASSERT_EQ(1, all.count());           // not duplicated across directories
  EXPECT_EQ(2, all[0].directory_id());  // and the existing row is healed to the new directory

}

TEST_F(SingleSong, ReAddSameUrlPreservesPlaycountAndRating) {

  song_.set_playcount(7);
  song_.set_rating(0.8F);
  AddDummySong();
  if (HasFatalFailure()) return;

  // A re-scan hands us freshly-read (zeroed) statistics.
  Song readd(song_);
  readd.set_id(-1);
  readd.set_playcount(0);
  readd.set_rating(0.0F);

  backend_->AddOrUpdateSongs(SongList() << readd);

  const SongList all = backend_->GetAllSongs();
  ASSERT_EQ(1, all.count());
  EXPECT_EQ(7U, all[0].playcount());
  EXPECT_FLOAT_EQ(0.8F, all[0].rating());

}

TEST_F(SingleSong, ReAddRestoresUnavailableSongWithoutDuplicating) {

  AddDummySong();
  if (HasFatalFailure()) return;

  Song unavailable(song_);
  unavailable.set_id(1);
  backend_->MarkSongsUnavailable(SongList() << unavailable);
  ASSERT_TRUE(backend_->GetSongById(1).unavailable());

  // The file reappears and the watcher misses the (unavailable) row: it must be restored, not duplicated.
  Song readd(song_);
  readd.set_id(-1);

  backend_->AddOrUpdateSongs(SongList() << readd);

  const SongList all = backend_->GetAllSongs();
  ASSERT_EQ(1, all.count());
  EXPECT_EQ(1, all[0].id());
  EXPECT_FALSE(all[0].unavailable());

}

TEST_F(CollectionBackendTest, SameUrlDifferentBeginningKeptSeparate) {

  backend_->AddDirectory(u"/tmp"_s);

  // Two CUE tracks share one media file (same URL) but have different beginnings: they must stay distinct.
  Song track1 = MakeDummySong(1);
  track1.set_title(u"Track 1"_s);
  track1.set_artist(u"Artist"_s);
  track1.set_album(u"Album"_s);
  track1.set_beginning_nanosec(0);

  Song track2 = MakeDummySong(1);
  track2.set_title(u"Track 2"_s);
  track2.set_artist(u"Artist"_s);
  track2.set_album(u"Album"_s);
  track2.set_beginning_nanosec(180000000000LL);

  backend_->AddOrUpdateSongs(SongList() << track1 << track2);

  EXPECT_EQ(2, backend_->GetAllSongs().count());

}

// Two songs with the same artist and title in different files, both matched by the play statistics updates.
class PlayStatistics : public CollectionBackendTest {
 protected:
  void SetUp() override {
    CollectionBackendTest::SetUp();
    backend_->AddDirectory(u"/tmp"_s);

    Song song1 = MakeDummySong(1);
    song1.set_artist(u"Artist"_s);
    song1.set_album(u"Album"_s);
    song1.set_title(u"Title"_s);
    song1.set_url(QUrl::fromLocalFile(u"/tmp/song1.flac"_s));
    song1.set_playcount(3);
    song1.set_lastplayed(100);

    Song song2 = MakeDummySong(1);
    song2.set_artist(u"Artist"_s);
    song2.set_album(u"Album"_s);
    song2.set_title(u"Title"_s);
    song2.set_url(QUrl::fromLocalFile(u"/tmp/song2.flac"_s));
    song2.set_playcount(5);
    song2.set_lastplayed(300);

    backend_->AddOrUpdateSongs(SongList() << song1 << song2);
    ASSERT_EQ(2, backend_->GetAllSongs().count());
  }
};

TEST_F(PlayStatistics, UpdatePlayCount) {

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsStatisticsChanged);

  backend_->UpdatePlayCount(u"Artist"_s, u"Title"_s, 10, true);

  const SongList songs = backend_->GetAllSongs();
  ASSERT_EQ(2, songs.count());
  for (const Song &song : songs) {
    EXPECT_EQ(10U, song.playcount());
  }

  // The emitted songs must have the new playcount, since it is what gets saved to the tags.
  ASSERT_EQ(1, spy.count());
  const SongList emitted_songs = spy[0][0].value<SongList>();
  ASSERT_EQ(2, emitted_songs.count());
  for (const Song &song : emitted_songs) {
    EXPECT_EQ(10U, song.playcount());
  }
  EXPECT_TRUE(spy[0][1].toBool());

}

TEST_F(PlayStatistics, UpdatePlayCountUnchanged) {

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsStatisticsChanged);

  backend_->UpdatePlayCount(u"Artist"_s, u"Title"_s, 5, true);

  const Song song1 = backend_->GetSongByUrl(QUrl::fromLocalFile(u"/tmp/song1.flac"_s));
  const Song song2 = backend_->GetSongByUrl(QUrl::fromLocalFile(u"/tmp/song2.flac"_s));
  EXPECT_EQ(5U, song1.playcount());
  EXPECT_EQ(5U, song2.playcount());

  // The song that already had the playcount is not emitted, so its tags are not saved again.
  ASSERT_EQ(1, spy.count());
  const SongList emitted_songs = spy[0][0].value<SongList>();
  ASSERT_EQ(1, emitted_songs.count());
  EXPECT_EQ(song1.id(), emitted_songs[0].id());

  // Nothing is emitted when all the songs already have the playcount.
  backend_->UpdatePlayCount(u"Artist"_s, u"Title"_s, 5, true);
  EXPECT_EQ(1, spy.count());

}

TEST_F(PlayStatistics, UpdateLastPlayed) {

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsStatisticsChanged);

  backend_->UpdateLastPlayed(u"Artist"_s, u"Album"_s, u"Title"_s, 200);

  // Only the song played before is updated, the newer last played time is kept.
  const Song song1 = backend_->GetSongByUrl(QUrl::fromLocalFile(u"/tmp/song1.flac"_s));
  const Song song2 = backend_->GetSongByUrl(QUrl::fromLocalFile(u"/tmp/song2.flac"_s));
  EXPECT_EQ(200, song1.lastplayed());
  EXPECT_EQ(300, song2.lastplayed());

  // Only the updated song is emitted, with the new last played time.
  ASSERT_EQ(1, spy.count());
  const SongList emitted_songs = spy[0][0].value<SongList>();
  ASSERT_EQ(1, emitted_songs.count());
  EXPECT_EQ(song1.id(), emitted_songs[0].id());
  EXPECT_EQ(200, emitted_songs[0].lastplayed());

}

TEST_F(PlayStatistics, UpdateLastPlayedNotNewer) {

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsStatisticsChanged);

  backend_->UpdateLastPlayed(u"Artist"_s, u"Album"_s, u"Title"_s, 50);

  EXPECT_EQ(100, backend_->GetSongByUrl(QUrl::fromLocalFile(u"/tmp/song1.flac"_s)).lastplayed());
  EXPECT_EQ(300, backend_->GetSongByUrl(QUrl::fromLocalFile(u"/tmp/song2.flac"_s)).lastplayed());
  EXPECT_EQ(0, spy.count());

}

class TestUrls : public CollectionBackendTest {
 protected:
  void SetUp() override {
    CollectionBackendTest::SetUp();
    backend_->AddDirectory(u"/mnt/music"_s);
  }
};

TEST_F(TestUrls, TestUrls) {

  QStringList strings = QStringList() << u"file:///mnt/music/01 - Pink Floyd - Echoes.flac"_s
                                      << u"file:///mnt/music/02 - Björn Afzelius - Det räcker nu.flac"_s
                                      << u"file:///mnt/music/03 - Vazelina Bilopphøggers - Bomull i øra.flac"_s
                                      << u"file:///mnt/music/Test !#$%&'()-@^_`{}~..flac"_s;

  const QList<QUrl> urls = QUrl::fromStringList(strings);
  SongList songs;
  songs.reserve(urls.count());
  for (const QUrl &url : urls) {

    EXPECT_EQ(url, QUrl::fromEncoded(url.toString(QUrl::FullyEncoded).toUtf8()));
    EXPECT_EQ(url.toString(QUrl::FullyEncoded), QString::fromLatin1(url.toEncoded()));

    Song song(Song::Source::Collection);
    song.set_directory_id(1);
    song.set_title(u"Test Title"_s);
    song.set_album(u"Test Album"_s);
    song.set_artist(u"Test Artist"_s);
    song.set_url(url);
    song.set_length_nanosec(kNsecPerSec);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    song.set_valid(true);

    songs << song;

  }

  QSignalSpy spy(&*backend_, &CollectionBackend::SongsAdded);

  backend_->AddOrUpdateSongs(songs);
  if (HasFatalFailure()) return;

  ASSERT_EQ(1, spy.count());
  SongList new_songs = spy[0][0].value<SongList>();
  EXPECT_EQ(new_songs.count(), strings.count());

  for (const QUrl &url : urls) {

    songs = backend_->GetSongsByUrl(url);
    EXPECT_EQ(1, songs.count());
    if (songs.count() < 1) continue;

    Song new_song = songs.first();
    EXPECT_TRUE(new_song.is_valid());
    EXPECT_EQ(new_song.url(), url);

    new_song = backend_->GetSongByUrl(url);
    EXPECT_EQ(1, songs.count());
    if (songs.count() < 1) continue;

    EXPECT_TRUE(new_song.is_valid());
    EXPECT_EQ(new_song.url(), url);

    QSqlDatabase db(database_->Connect());
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT url FROM %1 WHERE url = :url").arg(QLatin1String(CollectionManager::kSongsTable)));

    q.bindValue(u":url"_s, url.toString(QUrl::FullyEncoded));
    EXPECT_TRUE(q.exec());

    while (q.next()) {
      EXPECT_EQ(url, q.value(0).toUrl());
      EXPECT_EQ(url, QUrl::fromEncoded(q.value(0).toByteArray()));
    }

  }

}

class UpdateSongsBySongID : public CollectionBackendTest {
 protected:
  void SetUp() override {
    CollectionBackendTest::SetUp();
    backend_->AddDirectory(u"/mnt/music"_s);
  }
};

TEST_F(UpdateSongsBySongID, UpdateSongsBySongID) {

  const QStringList song_ids = QStringList()   << u"song1"_s
                                               << u"song2"_s
                                               << u"song3"_s
                                               << u"song4"_s
                                               << u"song5"_s
                                               << u"song6"_s;

  { // Add songs
    SongMap songs;

    for (const QString &song_id : song_ids) {

      QUrl url;
      url.setScheme(u"file"_s);
      url.setPath(u"/music/"_s + song_id);

      Song song(Song::Source::Collection);
      song.set_song_id(song_id);
      song.set_directory_id(1);
      song.set_title(u"Test Title "_s + song_id);
      song.set_album(u"Test Album"_s);
      song.set_artist(u"Test Artist"_s);
      song.set_url(url);
      song.set_length_nanosec(kNsecPerSec);
      song.set_mtime(1);
      song.set_ctime(1);
      song.set_filesize(1);
      song.set_valid(true);

      songs.insert(song_id, song);

    }

    QSignalSpy spy(&*backend_, &CollectionBackend::SongsAdded);

    backend_->UpdateSongsBySongID(songs);

    ASSERT_EQ(1, spy.count());
    SongList new_songs = spy[0][0].value<SongList>();
    EXPECT_EQ(new_songs.count(), song_ids.count());
    EXPECT_EQ(song_ids[0], new_songs[0].song_id());
    EXPECT_EQ(song_ids[1], new_songs[1].song_id());
    EXPECT_EQ(song_ids[2], new_songs[2].song_id());
    EXPECT_EQ(song_ids[3], new_songs[3].song_id());
    EXPECT_EQ(song_ids[4], new_songs[4].song_id());
    EXPECT_EQ(song_ids[5], new_songs[5].song_id());

  }

  {  // Check that all songs are added.

    SongMap songs;
    {
      QSqlDatabase db(database_->Connect());
      CollectionQuery query(db, QLatin1String(CollectionManager::kSongsTable));
      EXPECT_TRUE(backend_->ExecCollectionQuery(&query, songs));
    }

    EXPECT_EQ(songs.count(), song_ids.count());

    for (SongMap::const_iterator it = songs.constBegin() ; it != songs.constEnd() ; ++it) {
      EXPECT_EQ(it.key(), it.value().song_id());
    }

    for (const QString &song_id : song_ids) {
      EXPECT_TRUE(songs.contains(song_id));
    }

  }

  {  // Remove some songs
    QSignalSpy spy1(&*backend_, &CollectionBackend::SongsAdded);
    QSignalSpy spy2(&*backend_, &CollectionBackend::SongsDeleted);

    SongMap songs;

    const QStringList song_ids2 = QStringList() << u"song1"_s
                                                << u"song4"_s
                                                << u"song5"_s
                                                << u"song6"_s;

    for (const QString &song_id : song_ids2) {

      QUrl url;
      url.setScheme(u"file"_s);
      url.setPath(u"/music/"_s + song_id);

      Song song(Song::Source::Collection);
      song.set_song_id(song_id);
      song.set_directory_id(1);
      song.set_title(u"Test Title "_s + song_id);
      song.set_album(u"Test Album"_s);
      song.set_artist(u"Test Artist"_s);
      song.set_url(url);
      song.set_length_nanosec(kNsecPerSec);
      song.set_mtime(1);
      song.set_ctime(1);
      song.set_filesize(1);
      song.set_valid(true);

      songs.insert(song_id, song);

    }

    backend_->UpdateSongsBySongID(songs);

    ASSERT_EQ(0, spy1.count());
    ASSERT_EQ(1, spy2.count());
    SongList deleted_songs = spy2[0][0].value<SongList>();
    EXPECT_EQ(deleted_songs.count(), 2);
    EXPECT_EQ(deleted_songs[0].song_id(), u"song2"_s);
    EXPECT_EQ(deleted_songs[1].song_id(), u"song3"_s);

  }

  {  // Update some songs
    QSignalSpy spy1(&*backend_, &CollectionBackend::SongsDeleted);
    QSignalSpy spy2(&*backend_, &CollectionBackend::SongsAdded);
    QSignalSpy spy3(&*backend_, &CollectionBackend::SongsChanged);

    SongMap songs;

    const QStringList song_ids2 = QStringList() << u"song1"_s
                                                << u"song4"_s
                                                << u"song5"_s
                                                << u"song6"_s;

    for (const QString &song_id : song_ids2) {

      QUrl url;
      url.setScheme(u"file"_s);
      url.setPath(u"/music/"_s + song_id);

      Song song(Song::Source::Collection);
      song.set_song_id(song_id);
      song.set_directory_id(1);
      song.set_title(u"Test Title "_s + song_id);
      song.set_album(u"Test Album"_s);
      song.set_artist(u"Test Artist"_s);
      song.set_url(url);
      song.set_length_nanosec(kNsecPerSec);
      song.set_mtime(1);
      song.set_ctime(1);
      song.set_filesize(1);
      song.set_valid(true);

      songs.insert(song_id, song);

    }

    songs[u"song1"_s].set_artist(u"New artist"_s);
    songs[u"song6"_s].set_artist(u"New artist"_s);

    backend_->UpdateSongsBySongID(songs);

    ASSERT_EQ(0, spy1.count());
    ASSERT_EQ(0, spy2.count());
    ASSERT_EQ(1, spy3.count());

    SongList changed_songs = spy3[0][0].value<SongList>();
    EXPECT_EQ(changed_songs.count(), 2);
    EXPECT_EQ(changed_songs[0].song_id(), u"song1"_s);
    EXPECT_EQ(changed_songs[1].song_id(), u"song6"_s);

  }

}

class ChangeDirPath : public CollectionBackendTest {
 protected:
  void SetUp() override {
    CollectionBackendTest::SetUp();
    backend_->AddDirectory(u"/mnt/music"_s);  // Gets directory ID 1.
  }
};

TEST_F(ChangeDirPath, RewritesSongPaths) {

  Song song(Song::Source::Collection);
  song.set_directory_id(1);
  song.set_title(u"Title"_s);
  song.set_album(u"Album"_s);
  song.set_artist(u"Artist"_s);
  song.set_url(QUrl::fromLocalFile(u"/mnt/music/album/song.flac"_s));
  song.set_length_nanosec(kNsecPerSec);
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  song.set_valid(true);
  backend_->AddOrUpdateSongs(SongList() << song);

  {
    SongList songs = backend_->FindSongsInDirectory(1);
    ASSERT_EQ(1, songs.count());
    EXPECT_EQ(QUrl::fromLocalFile(u"/mnt/music/album/song.flac"_s), songs[0].url());
  }

  // Move the directory to a new mount point.
  EXPECT_TRUE(backend_->ChangeDirPath(1, u"/mnt/music"_s, u"/mnt/newmusic"_s));

  // The song's url must be rewritten to the new path. If ChangeDirPath's UPDATE fails the transaction rolls back and the url stays unchanged - which is what this test guards against.
  {
    SongList songs = backend_->FindSongsInDirectory(1);
    ASSERT_EQ(1, songs.count());
    EXPECT_EQ(QUrl::fromLocalFile(u"/mnt/newmusic/album/song.flac"_s), songs[0].url());
  }

}

TEST_F(ChangeDirPath, RewritesSubdirectoryPaths) {

  // Subdirectory paths are stored as plain filesystem paths (not file:// URLs).
  CollectionSubdirectory subdir;
  subdir.directory_id = 1;
  subdir.path = u"/mnt/music/album"_s;
  subdir.mtime = 1;
  backend_->AddOrUpdateSubdirs(CollectionSubdirectoryList() << subdir);

  {
    CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(1);
    ASSERT_EQ(1, subdirs.count());
    EXPECT_EQ(u"/mnt/music/album"_s, subdirs[0].path);
  }

  backend_->ChangeDirPath(1, u"/mnt/music"_s, u"/mnt/newmusic"_s);

  {
    CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(1);
    ASSERT_EQ(1, subdirs.count());
    EXPECT_EQ(u"/mnt/newmusic/album"_s, subdirs[0].path);
  }

}

// Regression test: when a device was mounted at another path, the CUE sheet path and the cover URLs of the songs still had the old path, so the CUE songs were loaded again from the CUE sheet, and the covers were missing.
TEST_F(ChangeDirPath, RewritesCueSheetAndCoverPaths) {

  Song song = MakeDummySong(1);
  song.set_url(QUrl::fromLocalFile(u"/mnt/music/album/album.flac"_s));
  song.set_cue_path(u"/mnt/music/album/album.cue"_s);
  song.set_art_manual(QUrl::fromLocalFile(u"/mnt/music/album/manual.jpg"_s));
  song.set_art_automatic(QUrl::fromLocalFile(u"/mnt/music/album/cover.jpg"_s));
  backend_->AddOrUpdateSongs(SongList() << song);

  backend_->ChangeDirPath(1, u"/mnt/music"_s, u"/mnt/newmusic"_s);

  const SongList songs = backend_->FindSongsInDirectory(1);
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(QUrl::fromLocalFile(u"/mnt/newmusic/album/album.flac"_s), songs[0].url());
  EXPECT_EQ(u"/mnt/newmusic/album/album.cue"_s, songs[0].cue_path());
  EXPECT_EQ(QUrl::fromLocalFile(u"/mnt/newmusic/album/manual.jpg"_s), songs[0].art_manual());
  EXPECT_EQ(QUrl::fromLocalFile(u"/mnt/newmusic/album/cover.jpg"_s), songs[0].art_automatic());

}

// Regression test: a failed commit was not reported, so the device was scanned with the old path.
TEST_F(ChangeDirPath, ReturnsFalseWhenCommitFails) {

  Song song = MakeDummySong(1);
  song.set_url(QUrl::fromLocalFile(u"/mnt/music/album/song.flac"_s));
  backend_->AddOrUpdateSongs(SongList() << song);
  ASSERT_NO_FATAL_FAILURE(FailCommitOnChangedSong(database_));

  EXPECT_FALSE(backend_->ChangeDirPath(1, u"/mnt/music"_s, u"/mnt/newmusic"_s));

  // Nothing is changed.
  const CollectionDirectoryList dirs = backend_->GetAllDirectories();
  ASSERT_EQ(1, dirs.count());
  EXPECT_EQ(u"/mnt/music"_s, dirs.constFirst().path);
  const SongList songs = backend_->FindSongsInDirectory(1);
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(song.url(), songs.constFirst().url());

}

// The root of a drive on Windows already ends with a separator, like E:/, the paths in it were not changed when the drive letter changed.
TEST_F(CollectionBackendTest, ChangeDirPathOfDriveRootRewritesCueSheetAndCoverPaths) {

  backend_->AddDirectory(u"/E:/"_s);  // Gets directory ID 1.

  Song song = MakeDummySong(1);
  song.set_url(QUrl::fromLocalFile(u"/E:/album/album.flac"_s));
  song.set_cue_path(u"/E:/album/album.cue"_s);
  song.set_art_manual(QUrl::fromLocalFile(u"/E:/album/manual.jpg"_s));
  song.set_art_automatic(QUrl::fromLocalFile(u"/E:/album/cover.jpg"_s));
  backend_->AddOrUpdateSongs(SongList() << song);

  backend_->ChangeDirPath(1, u"/E:/"_s, u"/F:/"_s);

  const SongList songs = backend_->FindSongsInDirectory(1);
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(QUrl::fromLocalFile(u"/F:/album/album.flac"_s), songs[0].url());
  EXPECT_EQ(u"/F:/album/album.cue"_s, songs[0].cue_path());
  EXPECT_EQ(QUrl::fromLocalFile(u"/F:/album/manual.jpg"_s), songs[0].art_manual());
  EXPECT_EQ(QUrl::fromLocalFile(u"/F:/album/cover.jpg"_s), songs[0].art_automatic());

}

// Paths outside the directory, like a cover in the image cache, or in a directory which only starts with the same name, are kept.
TEST_F(ChangeDirPath, KeepsPathsOutsideDirectory) {

  Song song = MakeDummySong(1);
  song.set_url(QUrl::fromLocalFile(u"/mnt/music/album/album.flac"_s));
  song.set_cue_path(u"/mnt/music2/album/album.cue"_s);
  song.set_art_manual(QUrl::fromLocalFile(u"/home/user/.cache/strawberry/albumcovers/cover.jpg"_s));
  song.set_art_automatic(QUrl::fromLocalFile(u"/mnt/music2/album/cover.jpg"_s));
  backend_->AddOrUpdateSongs(SongList() << song);

  backend_->ChangeDirPath(1, u"/mnt/music"_s, u"/mnt/newmusic"_s);

  const SongList songs = backend_->FindSongsInDirectory(1);
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(QUrl::fromLocalFile(u"/mnt/newmusic/album/album.flac"_s), songs[0].url());
  EXPECT_EQ(u"/mnt/music2/album/album.cue"_s, songs[0].cue_path());
  EXPECT_EQ(QUrl::fromLocalFile(u"/home/user/.cache/strawberry/albumcovers/cover.jpg"_s), songs[0].art_manual());
  EXPECT_EQ(QUrl::fromLocalFile(u"/mnt/music2/album/cover.jpg"_s), songs[0].art_automatic());

}

// Regression test: renaming a directory whose path has characters outside the Basic Multilingual Plane must not cut characters off the subdirectory paths.
// SQLite counts these as one character, while QString counts two UTF-16 code units.
TEST_F(CollectionBackendTest, ChangeDirPathWithNonBmpCharacters) {

  const QString old_path = u"/mnt/\U0001F3B5music"_s;
  backend_->AddDirectory(old_path);  // Gets directory ID 1.

  CollectionSubdirectory subdir;
  subdir.directory_id = 1;
  subdir.path = old_path + u"/album"_s;
  subdir.mtime = 1;
  backend_->AddOrUpdateSubdirs(CollectionSubdirectoryList() << subdir);

  Song song = MakeDummySong(1);
  song.set_url(QUrl::fromLocalFile(old_path + u"/album/song.flac"_s));
  backend_->AddOrUpdateSongs(SongList() << song);

  backend_->ChangeDirPath(1, old_path, u"/mnt/newmusic"_s);

  const CollectionSubdirectoryList subdirs = backend_->SubdirsInDirectory(1);
  ASSERT_EQ(1, subdirs.count());
  EXPECT_EQ(u"/mnt/newmusic/album"_s, subdirs[0].path);

  const SongList songs = backend_->FindSongsInDirectory(1);
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(QUrl::fromLocalFile(u"/mnt/newmusic/album/song.flac"_s), songs[0].url());

}

// Regression test: a song which was moved during a scan got the modification time of the file the scan found at its old path.
TEST_F(CollectionBackendTest, UpdateMTimesOnlyKeepsMTimeOfMovedSong) {

  backend_->AddDirectory(u"/tmp"_s);
  Song moved_song = MakeDummySong(1);
  moved_song.set_url(QUrl::fromLocalFile(u"/tmp/old/song.flac"_s));
  // The URL is stored percent-encoded.
  Song other_song = MakeDummySong(1);
  other_song.set_url(QUrl::fromLocalFile(u"/tmp/\u00C6 & # 100%/song.flac"_s));
  backend_->AddOrUpdateSongs(SongList() << moved_song << other_song);

  // The songs as the scan found them.
  SongList scanned_songs = backend_->GetAllSongs();
  ASSERT_EQ(2, scanned_songs.count());
  for (Song &song : scanned_songs) {
    ASSERT_EQ(1, song.mtime());
    song.set_mtime(2);
  }

  const int moved_song_index = scanned_songs.at(0).url() == moved_song.url() ? 0 : 1;
  const int moved_song_id = scanned_songs.at(moved_song_index).id();
  const int other_song_id = scanned_songs.at(1 - moved_song_index).id();
  const QUrl new_url = QUrl::fromLocalFile(u"/tmp/new/song.flac"_s);
  backend_->SongPathChanged(backend_->GetSongById(moved_song_id), QFileInfo(new_url.toLocalFile()), 1);

  backend_->UpdateMTimesOnly(scanned_songs);

  EXPECT_EQ(new_url, backend_->GetSongById(moved_song_id).url());
  EXPECT_EQ(1, backend_->GetSongById(moved_song_id).mtime());
  EXPECT_EQ(2, backend_->GetSongById(other_song_id).mtime());

}

// Songs in several directories are added and updated in one call, songs in a directory that doesn't exist and songs with an ID that doesn't exist are skipped.
TEST_F(CollectionBackendTest, AddOrUpdateSongsInSeveralDirectories) {

  backend_->AddDirectory(u"/tmp/a"_s);
  backend_->AddDirectory(u"/tmp/b"_s);

  Song song_a1 = MakeDummySong(1);
  song_a1.set_url(QUrl::fromLocalFile(u"/tmp/a/1.flac"_s));
  song_a1.set_title(u"A1"_s);
  Song song_a2 = MakeDummySong(1);
  song_a2.set_url(QUrl::fromLocalFile(u"/tmp/a/2.flac"_s));
  song_a2.set_title(u"A2"_s);
  Song song_b1 = MakeDummySong(2);
  song_b1.set_url(QUrl::fromLocalFile(u"/tmp/b/1.flac"_s));
  song_b1.set_title(u"B1"_s);
  Song song_missing_directory = MakeDummySong(99);
  song_missing_directory.set_url(QUrl::fromLocalFile(u"/tmp/c/1.flac"_s));
  song_missing_directory.set_title(u"C1"_s);

  QSignalSpy added_spy(&*backend_, &CollectionBackend::SongsAdded);
  backend_->AddOrUpdateSongs(SongList() << song_a1 << song_missing_directory << song_a2 << song_b1);

  ASSERT_EQ(1, added_spy.size());
  SongList added_songs = *(reinterpret_cast<SongList*>(added_spy[0][0].data()));
  ASSERT_EQ(3, added_songs.size());
  EXPECT_EQ(u"A1"_s, added_songs[0].title());
  EXPECT_EQ(u"A2"_s, added_songs[1].title());
  EXPECT_EQ(u"B1"_s, added_songs[2].title());
  EXPECT_EQ(3, backend_->GetAllSongs().count());

  // Update the added songs, and a song with an ID that doesn't exist.
  SongList updated_songs;
  for (Song song : added_songs) {
    song.set_title(song.title() + u" updated"_s);
    updated_songs << song;
  }
  Song song_missing_id = MakeDummySong(1);
  song_missing_id.set_id(999);
  song_missing_id.set_url(QUrl::fromLocalFile(u"/tmp/a/999.flac"_s));
  updated_songs.insert(1, song_missing_id);

  QSignalSpy added_spy2(&*backend_, &CollectionBackend::SongsAdded);
  QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
  backend_->AddOrUpdateSongs(updated_songs);

  EXPECT_EQ(0, added_spy2.size());
  ASSERT_EQ(1, changed_spy.size());
  const SongList changed_songs = *(reinterpret_cast<SongList*>(changed_spy[0][0].data()));
  ASSERT_EQ(3, changed_songs.size());
  EXPECT_EQ(u"A1 updated"_s, changed_songs[0].title());
  EXPECT_EQ(u"A2 updated"_s, changed_songs[1].title());
  EXPECT_EQ(u"B1 updated"_s, changed_songs[2].title());
  EXPECT_EQ(3, backend_->GetAllSongs().count());
  EXPECT_EQ(u"B1 updated"_s, backend_->GetSongById(added_songs[2].id()).title());

}

// Regression test: CUE sheet songs share the URL of the file, each of them must be marked as a compilation and reported changed once only.
// Regression test: the cover manager lists compilation albums and albums without an artist without an album artist, and saving their covers updated the songs with an empty album artist, so no songs were updated.
TEST_F(CollectionBackendTest, AlbumArtOfAlbumsWithoutAlbumArtist) {

  backend_->AddDirectory(u"/tmp"_s);

  SongList songs;
  const QList<std::pair<QString, bool>> artists = { { u"Artist 1"_s, true }, { u"Artist 2"_s, true }, { u"Artist 3"_s, false }, { QString(), false } };
  for (qsizetype i = 0; i < artists.count(); ++i) {
    Song song = MakeDummySong(1);
    song.set_title(QStringLiteral("Title %1").arg(i));
    song.set_artist(artists[i].first);
    song.set_album(artists[i].first.isEmpty() ? u"No Artist"_s : u"Album"_s);
    song.set_compilation(artists[i].second);
    song.set_url(QUrl::fromLocalFile(QStringLiteral("/tmp/%1.flac").arg(i)));
    songs << song;
  }
  backend_->AddOrUpdateSongs(songs);

  // The albums are updated with the album artist they are listed with in the cover manager.
  const CollectionBackend::AlbumList compilation_albums = backend_->GetCompilationAlbums();
  ASSERT_EQ(1, compilation_albums.count());
  ASSERT_TRUE(compilation_albums.first().album_artist.isEmpty());
  ASSERT_EQ(u"Album"_s, compilation_albums.first().album);

  const QUrl cover_url = QUrl::fromLocalFile(u"/tmp/cover.jpg"_s);
  QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
  backend_->UpdateManualAlbumArt(QString(), u"Album"_s, -1, cover_url);
  ASSERT_EQ(1, changed_spy.count());
  EXPECT_EQ(2, changed_spy.first().first().value<SongList>().count());

  // The songs of the compilation are updated, the album with the same name by another artist is not.
  EXPECT_EQ(cover_url, backend_->GetSongById(1).art_manual());
  EXPECT_EQ(cover_url, backend_->GetSongById(2).art_manual());
  EXPECT_TRUE(backend_->GetSongById(3).art_manual().isEmpty());

  backend_->UpdateEmbeddedAlbumArt(QString(), u"Album"_s, -1, true);
  EXPECT_TRUE(backend_->GetSongById(1).art_embedded());
  EXPECT_TRUE(backend_->GetSongById(2).art_embedded());
  EXPECT_FALSE(backend_->GetSongById(3).art_embedded());

  backend_->UnsetAlbumArt(QString(), u"Album"_s, -1);
  EXPECT_TRUE(backend_->GetSongById(1).art_unset());
  EXPECT_TRUE(backend_->GetSongById(2).art_unset());
  EXPECT_FALSE(backend_->GetSongById(3).art_unset());

  backend_->ClearAlbumArt(QString(), u"Album"_s, -1, false);
  EXPECT_FALSE(backend_->GetSongById(1).art_unset());
  EXPECT_FALSE(backend_->GetSongById(2).art_unset());

  // An album without an artist is listed without an album artist too.
  backend_->UpdateManualAlbumArt(QString(), u"No Artist"_s, -1, cover_url);
  EXPECT_EQ(cover_url, backend_->GetSongById(4).art_manual());
  EXPECT_TRUE(backend_->GetSongById(3).art_manual().isEmpty());

}

// Regression test: changing the cover of an album also changed it for the song of a compilation with the same name by the same artist.
TEST_F(CollectionBackendTest, AlbumArtOfAlbumIsNotUpdatedForCompilation) {

  backend_->AddDirectory(u"/tmp"_s);

  SongList songs;
  for (int i = 1; i <= 2; ++i) {
    Song song = MakeDummySong(1);
    song.set_artist(u"Artist"_s);
    song.set_album(u"Album"_s);
    song.set_compilation(i == 2);
    song.set_url(QUrl::fromLocalFile(QStringLiteral("/tmp/%1.flac").arg(i)));
    songs << song;
  }
  backend_->AddOrUpdateSongs(songs);
  EXPECT_EQ(1, backend_->GetAlbumSongs(u"Artist"_s, u"Album"_s).count());
  EXPECT_EQ(1, backend_->GetAlbumDiscSongs(u"Artist"_s, u"Album"_s, -1).count());

  const QUrl cover_url = QUrl::fromLocalFile(u"/tmp/cover.jpg"_s);
  backend_->UpdateManualAlbumArt(u"Artist"_s, u"Album"_s, -1, cover_url);
  EXPECT_EQ(cover_url, backend_->GetSongById(1).art_manual());
  EXPECT_TRUE(backend_->GetSongById(2).art_manual().isEmpty());

  backend_->UnsetAlbumArt(u"Artist"_s, u"Album"_s, -1);
  EXPECT_TRUE(backend_->GetSongById(1).art_unset());
  EXPECT_FALSE(backend_->GetSongById(2).art_unset());

}

// The discs of an album are listed separately in the cover manager, and the cover is only updated for the disc, songs without a disc number have their own cover.
TEST_F(CollectionBackendTest, AlbumArtIsUpdatedForDisc) {

  backend_->AddDirectory(u"/tmp"_s);

  const QList<int> discs = QList<int>() << -1 << 1 << 2 << 10;
  SongList songs;
  for (const int disc : discs) {
    Song song = MakeDummySong(1);
    song.set_title(QStringLiteral("Title %1").arg(disc));
    song.set_artist(u"Artist"_s);
    song.set_album(u"Album"_s);
    song.set_disc(disc);
    song.set_url(QUrl::fromLocalFile(QStringLiteral("/tmp/%1.flac").arg(disc)));
    songs << song;
  }
  backend_->AddOrUpdateSongs(songs);

  const CollectionBackend::AlbumList albums = backend_->GetAllAlbums();
  ASSERT_EQ(discs.count(), albums.count());
  for (qsizetype i = 0; i < discs.count(); ++i) {
    EXPECT_EQ(discs.at(i), albums.at(i).disc);
    EXPECT_EQ(1, albums.at(i).urls.count());
    const SongList disc_songs = backend_->GetAlbumDiscSongs(u"Artist"_s, u"Album"_s, discs.at(i));
    ASSERT_EQ(1, disc_songs.count());
    EXPECT_EQ(discs.at(i), disc_songs.first().disc());
  }
  EXPECT_EQ(discs.count(), backend_->GetAlbumSongs(u"Artist"_s, u"Album"_s).count());

  const QUrl cover_url = QUrl::fromLocalFile(u"/tmp/cover.jpg"_s);
  for (int i = 0; i < discs.count(); ++i) {
    // The disc number 0 is the same as no disc number.
    const int disc = std::max(0, discs.at(i));
    QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
    // A new embedded cover replaces the manual cover, so the manual cover is set last.
    backend_->UpdateEmbeddedAlbumArt(u"Artist"_s, u"Album"_s, disc, true);
    backend_->UpdateManualAlbumArt(u"Artist"_s, u"Album"_s, disc, cover_url);
    for (int j = 0; j < discs.count(); ++j) {
      const Song song = backend_->GetSongById(j + 1);
      EXPECT_EQ(i == j, song.art_manual() == cover_url) << i << " " << j;
      EXPECT_EQ(i == j, song.art_embedded()) << i << " " << j;
    }
    backend_->UnsetAlbumArt(u"Artist"_s, u"Album"_s, disc);
    for (int j = 0; j < discs.count(); ++j) {
      EXPECT_EQ(i == j, backend_->GetSongById(j + 1).art_unset()) << i << " " << j;
    }
    backend_->ClearAlbumArt(u"Artist"_s, u"Album"_s, disc, false);
    EXPECT_FALSE(backend_->GetSongById(i + 1).art_unset());
    ASSERT_EQ(4, changed_spy.count());
    for (const QList<QVariant> &arguments : std::as_const(changed_spy)) {
      EXPECT_EQ(1, arguments.first().value<SongList>().count());
    }
  }

}

// Regression test: embedding a cover in one copy of an album in the cover manager also marked the songs of the copy in another file type as having an embedded cover.
TEST_F(CollectionBackendTest, UpdateEmbeddedAlbumArtByUrlsOnlyUpdatesThoseSongs) {

  backend_->AddDirectory(u"/tmp"_s);

  SongList songs;
  int i = 0;
  for (const QString &extension : {u"flac"_s, u"mp3"_s}) {
    for (const QString &artist : {u"Artist 1"_s, u"Artist 2"_s}) {
      Song song = MakeDummySong(1);
      song.set_title(QStringLiteral("Title %1").arg(++i));
      song.set_artist(artist);
      song.set_album(u"Album"_s);
      song.set_compilation(true);
      song.set_art_unset(true);
      song.set_url(QUrl::fromLocalFile(QStringLiteral("/tmp/%1.%2").arg(i).arg(extension)));
      songs << song;
    }
  }
  backend_->AddOrUpdateSongs(songs);

  QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
  backend_->UpdateEmbeddedAlbumArtByUrls(QList<QUrl>() << QUrl::fromLocalFile(u"/tmp/1.flac"_s) << QUrl::fromLocalFile(u"/tmp/2.flac"_s), true);
  ASSERT_EQ(1, changed_spy.count());
  const SongList changed_songs = changed_spy.first().first().value<SongList>();
  ASSERT_EQ(2, changed_songs.count());
  for (const Song &song : changed_songs) {
    EXPECT_TRUE(song.art_embedded());
    EXPECT_FALSE(song.art_unset());
  }

  // The FLAC songs have the embedded cover, the MP3 songs of the same album are not changed.
  EXPECT_TRUE(backend_->GetSongById(1).art_embedded());
  EXPECT_TRUE(backend_->GetSongById(2).art_embedded());
  EXPECT_FALSE(backend_->GetSongById(1).art_unset());
  for (const int id : {3, 4}) {
    EXPECT_FALSE(backend_->GetSongById(id).art_embedded());
    EXPECT_TRUE(backend_->GetSongById(id).art_unset());
  }

  // Removing the embedded cover only changes the songs in that file.
  backend_->UpdateEmbeddedAlbumArtByUrls(QList<QUrl>() << QUrl::fromLocalFile(u"/tmp/2.flac"_s), false);
  EXPECT_TRUE(backend_->GetSongById(1).art_embedded());
  EXPECT_FALSE(backend_->GetSongById(2).art_embedded());
  EXPECT_FALSE(backend_->GetSongById(1).art_unset());
  EXPECT_FALSE(backend_->GetSongById(2).art_unset());

  // Removing the embedded cover keeps art_unset.
  backend_->UnsetAlbumArt(QString(), u"Album"_s, -1);
  backend_->UpdateEmbeddedAlbumArtByUrls(QList<QUrl>() << QUrl::fromLocalFile(u"/tmp/1.flac"_s), false);
  EXPECT_FALSE(backend_->GetSongById(1).art_embedded());
  EXPECT_TRUE(backend_->GetSongById(1).art_unset());

}

// Regression test: the manual cover was kept when another cover was embedded, so it was still shown instead of the new cover.
TEST_F(CollectionBackendTest, NewEmbeddedCoverReplacesManualCover) {

  backend_->AddDirectory(u"/tmp"_s);

  const QUrl cover_url = QUrl::fromLocalFile(u"/covers/cover.jpg"_s);
  SongList songs;
  for (int i = 1; i <= 2; ++i) {
    Song song = MakeDummySong(1);
    song.set_title(QStringLiteral("Title %1").arg(i));
    song.set_artist(u"Artist"_s);
    song.set_album(u"Album"_s);
    song.set_art_manual(cover_url);
    song.set_url(QUrl::fromLocalFile(QStringLiteral("/tmp/%1.mp3").arg(i)));
    songs << song;
  }
  backend_->AddOrUpdateSongs(songs);

  // Removing an embedded cover keeps the manual cover.
  const QList<QUrl> urls = QList<QUrl>() << songs.first().url();
  backend_->UpdateEmbeddedAlbumArtByUrls(urls, false);
  backend_->UpdateEmbeddedAlbumArt(u"Artist"_s, u"Album"_s, -1, false);
  EXPECT_EQ(cover_url, backend_->GetSongById(1).art_manual());
  EXPECT_EQ(cover_url, backend_->GetSongById(2).art_manual());

  // Only the songs in the files the cover was saved to are changed.
  QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
  backend_->UpdateEmbeddedAlbumArtByUrls(urls, true);
  ASSERT_EQ(1, changed_spy.count());
  const SongList changed_songs = changed_spy.first().first().value<SongList>();
  ASSERT_EQ(1, changed_songs.count());
  EXPECT_TRUE(changed_songs.first().art_manual().isEmpty());
  EXPECT_TRUE(backend_->GetSongById(1).art_manual().isEmpty());
  EXPECT_EQ(cover_url, backend_->GetSongById(2).art_manual());

  backend_->UpdateEmbeddedAlbumArt(u"Artist"_s, u"Album"_s, -1, true);
  EXPECT_TRUE(backend_->GetSongById(2).art_manual().isEmpty());

}

// The songs of a CUE sheet share the URL of the file, only the song with the beginning is updated.
TEST_F(CollectionBackendTest, UpdateManualSongArtOnlyUpdatesThatSong) {

  backend_->AddDirectory(u"/tmp"_s);

  const QUrl url = QUrl::fromLocalFile(u"/tmp/file.flac"_s);
  SongList songs;
  for (int i = 1; i <= 3; ++i) {
    Song song = MakeDummySong(1);
    song.set_title(QStringLiteral("Title %1").arg(i));
    song.set_artist(u"Artist"_s);
    song.set_album(QString());
    song.set_art_unset(true);
    song.set_url(i == 3 ? QUrl::fromLocalFile(u"/tmp/other.flac"_s) : url);
    song.set_beginning_nanosec(i == 2 ? 60 * kNsecPerSec : 0);
    songs << song;
  }
  backend_->AddOrUpdateSongs(songs);
  ASSERT_EQ(3, backend_->GetAllSongs().count());

  const QUrl cover_url = QUrl::fromLocalFile(u"/tmp/cover file.jpg"_s);
  QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
  backend_->UpdateManualSongArt(url, 60 * kNsecPerSec, cover_url);
  ASSERT_EQ(1, changed_spy.count());
  ASSERT_EQ(1, changed_spy.first().first().value<SongList>().count());

  const SongList stored_songs = backend_->GetAllSongs();
  for (const Song &song : stored_songs) {
    const bool changed = song.title() == "Title 2"_L1;
    EXPECT_EQ(changed ? cover_url : QUrl(), song.art_manual()) << song.title().toStdString();
    EXPECT_EQ(!changed, song.art_unset()) << song.title().toStdString();
  }

  // Nothing is changed for a song which is not in the collection.
  backend_->UpdateManualSongArt(QUrl::fromLocalFile(u"/tmp/missing.flac"_s), 0, cover_url);
  EXPECT_EQ(1, changed_spy.count());

}

// Regression test: songs from a CUE sheet and songs in their own files with the same tags and file type were listed as one album, with the CUE sheet of the first song, so the cover manager embedded the cover in the CUE sheet file, or not in the other files.
TEST_F(CollectionBackendTest, CueSheetSongsAreListedAsSeparateAlbum) {

  backend_->AddDirectory(u"/tmp"_s);

  SongList songs;
  for (int i = 1; i <= 4; ++i) {
    Song song = MakeDummySong(1);
    song.set_title(QStringLiteral("Title %1").arg(i));
    song.set_artist(u"Artist"_s);
    song.set_album(u"Album"_s);
    song.set_filetype(Song::FileType::FLAC);
    // The first two songs are in their own files, the last two are from a CUE sheet sharing one file.
    if (i <= 2) {
      song.set_url(QUrl::fromLocalFile(QStringLiteral("/tmp/%1.flac").arg(i)));
    }
    else {
      song.set_url(QUrl::fromLocalFile(u"/tmp/cue.flac"_s));
      song.set_cue_path(u"/tmp/cue.cue"_s);
      song.set_beginning_nanosec((i - 3) * 60 * kNsecPerSec);
      song.set_end_nanosec((i - 2) * 60 * kNsecPerSec);
    }
    songs << song;
  }
  backend_->AddOrUpdateSongs(songs);

  const CollectionBackend::AlbumList albums = backend_->GetAllAlbums();
  ASSERT_EQ(2, albums.count());
  for (const CollectionBackend::Album &album : albums) {
    EXPECT_EQ(u"Artist"_s, album.album_artist);
    EXPECT_EQ(u"Album"_s, album.album);
    if (album.cue_path.isEmpty()) {
      EXPECT_EQ(QList<QUrl>() << QUrl::fromLocalFile(u"/tmp/1.flac"_s) << QUrl::fromLocalFile(u"/tmp/2.flac"_s), album.urls);
    }
    else {
      EXPECT_EQ(QList<QUrl>() << QUrl::fromLocalFile(u"/tmp/cue.flac"_s) << QUrl::fromLocalFile(u"/tmp/cue.flac"_s), album.urls);
    }
  }

}

// Regression test: the artist and album were joined with a dash, so different albums could be listed as one album with the files of both, and an embedded cover was saved to all of them.
TEST_F(CollectionBackendTest, DifferentAlbumsAreNotListedAsOneAlbum) {

  backend_->AddDirectory(u"/music"_s);

  SongList songs;
  const auto add_song = [&songs](const QString &filename, const QString &artist, const QString &album, const bool compilation) {
    Song song = MakeDummySong(1);
    song.set_title(filename);
    song.set_artist(artist);
    song.set_album(album);
    song.set_compilation(compilation);
    song.set_filetype(Song::FileType::FLAC);
    song.set_url(QUrl::fromLocalFile(u"/music/"_s + filename));
    songs << song;
  };
  add_song(u"1.flac"_s, u"A-B"_s, u"C"_s, false);
  add_song(u"2.flac"_s, u"A"_s, u"B-C"_s, false);
  // A compilation with the name of an artist who has songs without an album.
  add_song(u"3.flac"_s, u"Artist"_s, ""_L1, false);
  add_song(u"4.flac"_s, u"Other artist"_s, u"Artist"_s, true);
  // Songs of the same album are still one album.
  add_song(u"5.flac"_s, u"A"_s, u"B-C"_s, false);
  backend_->AddOrUpdateSongs(songs);

  const CollectionBackend::AlbumList albums = backend_->GetAllAlbums();
  EXPECT_EQ(4, albums.count());

  const auto album_urls = [&albums](const QString &album_artist, const QString &album) {
    QList<QUrl> urls;
    for (const CollectionBackend::Album &album_info : albums) {
      if (album_info.album_artist == album_artist && album_info.album == album) urls << album_info.urls;
    }
    return urls;
  };
  EXPECT_EQ(QList<QUrl>() << QUrl::fromLocalFile(u"/music/1.flac"_s), album_urls(u"A-B"_s, u"C"_s));
  EXPECT_EQ(QList<QUrl>() << QUrl::fromLocalFile(u"/music/2.flac"_s) << QUrl::fromLocalFile(u"/music/5.flac"_s), album_urls(u"A"_s, u"B-C"_s));
  EXPECT_EQ(QList<QUrl>() << QUrl::fromLocalFile(u"/music/3.flac"_s), album_urls(u"Artist"_s, QString()));
  EXPECT_EQ(QList<QUrl>() << QUrl::fromLocalFile(u"/music/4.flac"_s), album_urls(QString(), u"Artist"_s));

}

// Regression test: the songs of a CUE sheet were updated once for every song, the album has the URL of the shared file once for every song, and each URL returns all the songs of the file.
TEST_F(CollectionBackendTest, UpdateEmbeddedAlbumArtByUrlsUpdatesEachSongOnce) {

  backend_->AddDirectory(u"/tmp"_s);

  SongList songs;
  for (int i = 1; i <= 3; ++i) {
    Song song = MakeDummySong(1);
    song.set_title(QStringLiteral("Title %1").arg(i));
    song.set_artist(u"Artist"_s);
    song.set_album(u"Album"_s);
    song.set_url(QUrl::fromLocalFile(u"/tmp/cue.flac"_s));
    song.set_cue_path(u"/tmp/cue.cue"_s);
    song.set_beginning_nanosec((i - 1) * 60 * kNsecPerSec);
    song.set_end_nanosec(i * 60 * kNsecPerSec);
    song.set_art_embedded(true);
    songs << song;
  }
  backend_->AddOrUpdateSongs(songs);
  const QUrl url = QUrl::fromLocalFile(u"/tmp/cue.flac"_s);
  ASSERT_EQ(3, backend_->GetSongsByUrl(url).count());

  QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
  backend_->UpdateEmbeddedAlbumArtByUrls(QList<QUrl>() << url << url << url, false);
  ASSERT_EQ(1, changed_spy.count());
  const SongList changed_songs = changed_spy.first().first().value<SongList>();
  EXPECT_EQ(3, changed_songs.count());
  for (const Song &song : changed_songs) {
    EXPECT_FALSE(song.art_embedded());
  }

}

// Regression test: the directory and the album were joined without a separator, so an album with a slash in the name was the same as an album in a subdirectory, and both were detected as a compilation when the artists were different.
TEST_F(CollectionBackendTest, CompilationsNeedUpdatingSeparatesDirectoryAndAlbum) {

  backend_->AddDirectory(u"/tmp"_s);

  const auto make_song = [](const QString &filename, const QString &artist, const QString &album) {
    Song song = MakeDummySong(1);
    song.set_title(filename);
    song.set_artist(artist);
    song.set_album(album);
    song.set_url(QUrl::fromLocalFile(filename));
    return song;
  };

  SongList songs;
  songs << make_song(u"/tmp/slash.flac"_s, u"First"_s, u"AC/DC"_s);
  songs << make_song(u"/tmp/AC/subdirectory.flac"_s, u"Second"_s, u"DC"_s);
  // Songs of different artists in the same directory with the same album are still a compilation.
  songs << make_song(u"/tmp/compilation/1.flac"_s, u"First"_s, u"A/B"_s);
  songs << make_song(u"/tmp/compilation/2.flac"_s, u"Second"_s, u"A/B"_s);
  backend_->AddOrUpdateSongs(songs);
  backend_->CompilationsNeedUpdating();

  QStringList compilation_titles;
  const SongList all_songs = backend_->GetAllSongs();
  ASSERT_EQ(4, all_songs.count());
  for (const Song &song : all_songs) {
    if (song.compilation_detected()) compilation_titles << song.title();
  }
  compilation_titles.sort();
  EXPECT_EQ(QStringList() << u"/tmp/compilation/1.flac"_s << u"/tmp/compilation/2.flac"_s, compilation_titles);

}

TEST_F(CollectionBackendTest, CompilationsNeedUpdatingSharedUrl) {

  backend_->AddDirectory(u"/tmp"_s);

  SongList songs;
  for (int i = 0; i < 3; ++i) {
    Song song = MakeDummySong(1);
    song.set_url(QUrl::fromLocalFile(u"/tmp/album/image.flac"_s));
    song.set_cue_path(u"/tmp/album/image.cue"_s);
    song.set_beginning_nanosec(i * 60 * kNsecPerSec);
    song.set_title(u"Track %1"_s.arg(i + 1));
    song.set_artist(u"Artist %1"_s.arg(i + 1));
    song.set_album(u"Album"_s);
    songs << song;
  }
  backend_->AddOrUpdateSongs(songs);
  ASSERT_EQ(3, backend_->GetAllSongs().count());

  QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
  backend_->CompilationsNeedUpdating();

  ASSERT_EQ(1, changed_spy.size());
  const SongList changed_songs = *(reinterpret_cast<SongList*>(changed_spy[0][0].data()));
  ASSERT_EQ(3, changed_songs.size());
  QSet<int> ids;
  for (const Song &song : changed_songs) {
    EXPECT_TRUE(song.compilation_detected());
    ids << song.id();
  }
  EXPECT_EQ(3, ids.size());

  // The songs are marked already, so nothing changes the next time.
  QSignalSpy changed_spy2(&*backend_, &CollectionBackend::SongsChanged);
  backend_->CompilationsNeedUpdating();
  EXPECT_EQ(0, changed_spy2.size());

}

// Regression test: forcing the songs without an artist to be shown in various artists changed the songs of all artists with the album name, also of other albums with the same name.
TEST_F(CollectionBackendTest, ForceCompilationWithoutArtistOnlyChangesSongsWithoutArtist) {

  backend_->AddDirectory(u"/tmp"_s);

  SongList songs;
  const QStringList artists = QStringList() << QString() << u"Artist 1"_s << u"Artist 2"_s;
  for (int i = 0; i < artists.count(); ++i) {
    Song song = MakeDummySong(1);
    song.set_url(QUrl::fromLocalFile(u"/tmp/album%1/song.flac"_s.arg(i)));
    song.set_title(u"Title %1"_s.arg(i));
    song.set_artist(artists.at(i));
    song.set_album(u"Greatest Hits"_s);
    songs << song;
  }
  backend_->AddOrUpdateSongs(songs);
  ASSERT_EQ(3, backend_->GetAllSongs().count());

  for (const bool on : {true, false}) {
    SCOPED_TRACE(on ? "Show in various artists" : "Don't show in various artists");

    QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
    backend_->ForceCompilation(u"Greatest Hits"_s, QStringList() << QString(), QStringList() << u"/tmp/album0/"_s << u"/tmp/album1/"_s << u"/tmp/album2/"_s, on);

    ASSERT_EQ(1, changed_spy.size());
    const SongList changed_songs = *(reinterpret_cast<SongList*>(changed_spy[0][0].data()));
    ASSERT_EQ(1, changed_songs.size());
    EXPECT_TRUE(changed_songs.first().artist().isEmpty());

    const SongList collection_songs = backend_->GetAllSongs();
    ASSERT_EQ(3, collection_songs.count());
    for (const Song &song : collection_songs) {
      if (song.artist().isEmpty()) {
        EXPECT_EQ(on, song.compilation_on());
        EXPECT_EQ(!on, song.compilation_off());
        EXPECT_EQ(on, song.is_compilation());
      }
      else {
        EXPECT_FALSE(song.compilation_on()) << song.artist().toStdString();
        EXPECT_FALSE(song.compilation_off()) << song.artist().toStdString();
        EXPECT_FALSE(song.is_compilation()) << song.artist().toStdString();
      }
    }
  }

}

// Regression test: deleting all songs, like for a streaming service, didn't update the total counts, so the collection was shown as having songs.
TEST_F(CollectionBackendTest, DeleteAllUpdatesTotalCounts) {

  backend_->AddDirectory(u"/tmp"_s);
  Song song = MakeDummySong(1);
  song.set_url(QUrl::fromLocalFile(u"/tmp/song.flac"_s));
  song.set_title(u"Title"_s);
  song.set_artist(u"Artist"_s);
  song.set_album(u"Album"_s);
  backend_->AddOrUpdateSongs(SongList() << song);
  ASSERT_EQ(1, backend_->GetAllSongs().count());
  // The total counts updated for the added song are not mistaken for the ones updated for deleting all songs.
  QCoreApplication::processEvents();

  QSignalSpy song_count_spy(&*backend_, &CollectionBackend::TotalSongCountUpdated);
  QSignalSpy artist_count_spy(&*backend_, &CollectionBackend::TotalArtistCountUpdated);
  QSignalSpy album_count_spy(&*backend_, &CollectionBackend::TotalAlbumCountUpdated);
  backend_->DeleteAll();
  for (QSignalSpy *spy : {&song_count_spy, &artist_count_spy, &album_count_spy}) {
    if (spy->isEmpty()) spy->wait(1000);
  }

  EXPECT_TRUE(backend_->GetAllSongs().isEmpty());
  ASSERT_FALSE(song_count_spy.isEmpty());
  ASSERT_FALSE(artist_count_spy.isEmpty());
  ASSERT_FALSE(album_count_spy.isEmpty());
  EXPECT_EQ(0, song_count_spy.last().at(0).toInt());
  EXPECT_EQ(0, artist_count_spy.last().at(0).toInt());
  EXPECT_EQ(0, album_count_spy.last().at(0).toInt());

}

// Regression test: a song added without an album has a null album until it's read from the database, where the album is an empty string, so it was not found.
TEST_F(CollectionBackendTest, SongsAddedWithoutAlbumAreChanged) {

  backend_->AddDirectory(u"/tmp"_s);

  Song song = MakeDummySong(1);
  song.set_url(QUrl::fromLocalFile(u"/tmp/album/song.flac"_s));
  song.set_title(u"Title"_s);
  song.set_artist(u"Artist"_s);
  song.set_album(QString());
  Song other_song = song;
  other_song.set_url(QUrl::fromLocalFile(u"/tmp/album/other.flac"_s));
  other_song.set_album(u"Album"_s);

  QSignalSpy added_spy(&*backend_, &CollectionBackend::SongsAdded);
  backend_->AddOrUpdateSongs(SongList() << song << other_song);
  ASSERT_EQ(1, added_spy.count());
  const SongList added_songs = *(reinterpret_cast<SongList*>(added_spy[0][0].data()));
  ASSERT_EQ(2, added_songs.count());
  const Song added_song = added_songs.first();
  ASSERT_TRUE(added_song.album().isNull());
  const int song_id = added_song.id();
  const int other_song_id = added_songs.last().id();

  for (const bool on : {true, false}) {
    backend_->ForceCompilation(added_song.album(), QStringList() << added_song.artist(), QStringList() << u"/tmp/album/"_s, on);
    EXPECT_EQ(on, backend_->GetSongById(song_id).compilation_on());
    EXPECT_EQ(!on, backend_->GetSongById(song_id).compilation_off());
  }

  const QUrl cover_url = QUrl::fromLocalFile(u"/tmp/cover.png"_s);
  backend_->UpdateManualAlbumArt(added_song.effective_albumartist(), added_song.album(), added_song.disc(), cover_url);
  EXPECT_EQ(cover_url, backend_->GetSongById(song_id).art_manual());
  backend_->UpdateEmbeddedAlbumArt(added_song.effective_albumartist(), added_song.album(), added_song.disc(), true);
  EXPECT_TRUE(backend_->GetSongById(song_id).art_embedded());
  backend_->ClearAlbumArt(added_song.effective_albumartist(), added_song.album(), added_song.disc(), false);
  EXPECT_TRUE(backend_->GetSongById(song_id).art_manual().isEmpty());
  EXPECT_FALSE(backend_->GetSongById(song_id).art_embedded());
  backend_->UnsetAlbumArt(added_song.effective_albumartist(), added_song.album(), added_song.disc());
  EXPECT_TRUE(backend_->GetSongById(song_id).art_unset());

  // The song with an album is not changed.
  const Song unchanged_song = backend_->GetSongById(other_song_id);
  EXPECT_FALSE(unchanged_song.compilation_on());
  EXPECT_FALSE(unchanged_song.compilation_off());
  EXPECT_TRUE(unchanged_song.art_manual().isEmpty());
  EXPECT_FALSE(unchanged_song.art_unset());

}

// Regression test: the songs of the artists with the album name were changed in all directories, so showing an album in various artists also changed the albums of the artists with the same name in other directories.
TEST_F(CollectionBackendTest, ForceCompilationOnlyChangesSongsInTheDirectories) {

  backend_->AddDirectory(u"/tmp"_s);

  SongList songs;
  const QList<QPair<QString, QString>> artists_and_filenames = QList<QPair<QString, QString>>()
    << qMakePair(u"Queen"_s, u"/tmp/Greatest Hits/01.flac"_s)
    << qMakePair(u"David Bowie"_s, u"/tmp/Greatest Hits/02.flac"_s)
    << qMakePair(u"Queen"_s, u"/tmp/Queen/Greatest Hits/01.flac"_s)
    << qMakePair(u"David Bowie"_s, u"/tmp/David Bowie/Greatest Hits/01.flac"_s);
  for (const QPair<QString, QString> &artist_and_filename : artists_and_filenames) {
    Song song = MakeDummySong(1);
    song.set_url(QUrl::fromLocalFile(artist_and_filename.second));
    song.set_title(artist_and_filename.second);
    song.set_artist(artist_and_filename.first);
    song.set_album(u"Greatest Hits"_s);
    songs << song;
  }
  backend_->AddOrUpdateSongs(songs);
  ASSERT_EQ(4, backend_->GetAllSongs().count());

  for (const bool on : {true, false}) {
    SCOPED_TRACE(on ? "Show in various artists" : "Don't show in various artists");

    QSignalSpy changed_spy(&*backend_, &CollectionBackend::SongsChanged);
    backend_->ForceCompilation(u"Greatest Hits"_s, QStringList() << u"Queen"_s << u"David Bowie"_s, QStringList() << u"/tmp/Greatest Hits/"_s, on);

    ASSERT_EQ(1, changed_spy.size());
    const SongList changed_songs = *(reinterpret_cast<SongList*>(changed_spy[0][0].data()));
    EXPECT_EQ(2, changed_songs.size());

    const SongList collection_songs = backend_->GetAllSongs();
    ASSERT_EQ(4, collection_songs.count());
    for (const Song &song : collection_songs) {
      const std::string filename = song.url().toLocalFile().toStdString();
      if (song.url().toLocalFile().startsWith(u"/tmp/Greatest Hits/"_s)) {
        EXPECT_EQ(on, song.compilation_on()) << filename;
        EXPECT_EQ(!on, song.compilation_off()) << filename;
        EXPECT_EQ(on, song.is_compilation()) << filename;
      }
      else {
        EXPECT_FALSE(song.compilation_on()) << filename;
        EXPECT_FALSE(song.compilation_off()) << filename;
        EXPECT_FALSE(song.is_compilation()) << filename;
      }
    }
  }

}

// Regression test: the internal name of a streaming service was shown while its songs were updated, which is in lower case.
TEST_F(CollectionBackendTest, TaskHasDisplayNameOfService) {

  for (const Song::Source source : {Song::Source::Collection, Song::Source::Tidal}) {
    const SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
    QStringList names;
    QObject::connect(&*task_manager, &TaskManager::TasksChanged, &*task_manager, [&task_manager, &names]() {
      const QList<TaskManager::Task> tasks = task_manager->GetTasks();
      for (const TaskManager::Task &task : tasks) {
        if (!names.contains(task.name)) names << task.name;
      }
    });
    CollectionBackend backend;
    backend.Init(database_, task_manager, source, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    backend.AddOrUpdateSongs(SongList() << MakeDummySong(1));
    backend.UpdateSongsBySongID(SongMap(), false);
    EXPECT_EQ(QStringList() << (source == Song::Source::Tidal ? u"Updating Tidal database."_s : u"Updating collection database."_s), names);
  }

}

// Regression test: a cover in the cache was only used for the songs, the album was listed without a cover, so fetching the missing covers in the cover manager replaced the cover in the cache.
TEST_F(CollectionBackendTest, AlbumsAreListedWithCoverInCache) {

  enum class Album {
    Artist,
    Disc,
    Compilation,
    CoverInDatabase,
    Embedded,
    NoCover
  };

  backend_->AddDirectory(u"/tmp"_s);
  const QString image_cache_dir = Song::ImageCacheDir(Song::Source::Collection);
  ASSERT_TRUE(QDir().mkpath(image_cache_dir));
  const QUrl database_cover_url = QUrl::fromLocalFile(u"/covers/cover.jpg"_s);

  for (const Album album : {Album::Artist, Album::Disc, Album::Compilation, Album::CoverInDatabase, Album::Embedded, Album::NoCover}) {
    SCOPED_TRACE(static_cast<int>(album));

    const QString name = QStringLiteral("Cached cover test %1").arg(static_cast<int>(album));
    const int disc = album == Album::Disc ? 2 : -1;
    Song song = MakeDummySong(1);
    song.set_source(Song::Source::Collection);
    song.set_title(u"Title"_s);
    song.set_artist(u"Artist"_s);
    song.set_album(name);
    song.set_disc(disc);
    song.set_compilation(album == Album::Compilation);
    song.set_art_embedded(album == Album::Embedded);
    song.set_url(QUrl::fromLocalFile(QStringLiteral("/tmp/%1-2.flac").arg(name)));

    const QString cover_filename = image_cache_dir + u'/' + QString::fromLatin1(CoverUtils::Sha1CoverHash(song.cover_albumartist(), name, disc).toHex()) + u".jpg"_s;
    const QScopeGuard remove_cover([&cover_filename]() { QFile::remove(cover_filename); });
    if (album != Album::NoCover) {
      QFile file(cover_filename);
      ASSERT_TRUE(file.open(QIODevice::WriteOnly));
      file.close();
    }

    // The album is listed with the cover of its first song, the song added later is the first one, and is added without the cover.
    Song first_song = song;
    first_song.set_url(QUrl::fromLocalFile(QStringLiteral("/tmp/%1-1.flac").arg(name)));
    if (album == Album::CoverInDatabase) {
      first_song.set_art_manual(database_cover_url);
    }
    else if (album != Album::NoCover && album != Album::Embedded) {
      song.set_art_manual(QUrl::fromLocalFile(cover_filename));
    }
    backend_->AddOrUpdateSongs(SongList() << song);
    backend_->AddOrUpdateSongs(SongList() << first_song);

    QUrl expected_cover_url;
    if (album == Album::CoverInDatabase) {
      expected_cover_url = database_cover_url;
    }
    else if (album != Album::NoCover && album != Album::Embedded) {
      expected_cover_url = QUrl::fromLocalFile(cover_filename);
    }

    const CollectionBackend::AlbumList albums = album == Album::Compilation ? backend_->GetCompilationAlbums() : backend_->GetAllAlbums();
    const CollectionBackend::AlbumList::const_iterator it = std::find_if(albums.begin(), albums.end(), [&name](const CollectionBackend::Album &listed_album) { return listed_album.album == name; });
    ASSERT_NE(albums.end(), it);
    EXPECT_EQ(2, it->urls.count());
    EXPECT_EQ(expected_cover_url, it->art_manual);
    EXPECT_EQ(backend_->GetSongByUrl(first_song.url()).art_manual(), it->art_manual);
  }

}

} // namespace
