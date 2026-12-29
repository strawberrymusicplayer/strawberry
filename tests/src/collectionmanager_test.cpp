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

#include "gtest_include.h"

#include <functional>

#include <QCoreApplication>
#include <QObject>
#include <QEvent>
#include <QThread>
#include <QEventLoop>
#include <QTimer>
#include <QUrl>
#include <QString>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QFileInfo>
#include <QDateTime>
#include <QThreadPool>
#include <QTest>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "core/database.h"
#include "core/taskmanager.h"
#include "tagger/taggerclient.h"
#include "tagger/taggertaglib.h"
#include "covermanager/albumcoverloader.h"
#include "collection/collectionmanager.h"
#include "collection/collectionbackend.h"
#include "collection/collectionwatcher.h"

#include "test_utils.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static,returning-void-expression

namespace {

class CollectionManagerTest : public ::testing::Test {
 protected:
  void SetUp() override {

    // A database file, not an in-memory database, since the lyrics are checked against the collection in another thread, which has its own connection.
    ASSERT_TRUE(temp_dir_.isValid());
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    task_manager_ = make_shared<TaskManager>();

    // The tagger runs in its own thread like in the application, and is deleted after the thread is stopped.
    tagger_client_thread_ = new QThread();
    TaggerClient *tagger_client = new TaggerClient();
    tagger_client->moveToThread(tagger_client_thread_);
    tagger_client_thread_->start();
    tagger_client_ = SharedPtr<TaggerClient>(tagger_client, [](TaggerClient *client) { Q_UNUSED(client) });
    tagger_client_raw_ = tagger_client;

    albumcover_loader_ = make_shared<AlbumCoverLoader>(tagger_client_);
    collection_manager_ = new CollectionManager(database_, task_manager_, tagger_client_, albumcover_loader_);
    collection_manager_->Init();

  }

  void TearDown() override {

    delete collection_manager_;
    // The collection model loads the songs in the global thread pool, the load keeps the backend and the database, and could otherwise still run after the QCoreApplication was destroyed when the process exits.
    QThreadPool::globalInstance()->waitForDone();
    // The collection watcher is deleted later, and keeps the backend and the database, so delete it before the database is closed.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    albumcover_loader_.reset();
    tagger_client_thread_->exit();
    tagger_client_thread_->wait(5000);
    delete tagger_client_raw_;
    delete tagger_client_thread_;
    tagger_client_.reset();
    database_->Close();
    database_.reset();

  }

  // Exits the collection and then the tagger, in the same order as the application.
  bool Exit() {

    if (!WaitForSignal([this]() { collection_manager_->Exit(); }, collection_manager_, &CollectionManager::ExitFinished)) return false;
    return WaitForSignal([this]() { tagger_client_->ExitAsync(); }, tagger_client_raw_, &TaggerClient::ExitFinished);

  }

  template<typename Sender, typename Signal>
  static bool WaitForSignal(const std::function<void()> &start, Sender *sender, Signal signal) {

    QEventLoop loop;
    bool received = false;
    QObject::connect(sender, signal, &loop, [&loop, &received]() {
      received = true;
      loop.quit();
    });
    QTimer::singleShot(10000, &loop, &QEventLoop::quit);
    start();
    if (!received) loop.exec();
    return received;

  }

  QTemporaryDir temp_dir_;
  SharedPtr<Database> database_;
  SharedPtr<TaskManager> task_manager_;
  QThread *tagger_client_thread_ = nullptr;
  TaggerClient *tagger_client_raw_ = nullptr;
  SharedPtr<TaggerClient> tagger_client_;
  SharedPtr<AlbumCoverLoader> albumcover_loader_;
  CollectionManager *collection_manager_ = nullptr;

  // Returns if the collection watcher's rescan is paused, after the calls queued to the collection watcher's thread before it.
  bool WatcherRescanPaused() const {

    CollectionWatcher *watcher = collection_manager_->watcher();
    bool paused = false;
    QMetaObject::invokeMethod(watcher, [watcher, &paused]() { paused = watcher->rescan_paused(); }, Qt::BlockingQueuedConnection);
    return paused;

  }
};

TEST_F(CollectionManagerTest, ExitSavesDeferredPlaycountAndRating) {

  TemporaryResource r(u":/audio/strawberry.mp3"_s);

  Song song(Song::Source::Collection);
  song.set_url(QUrl::fromLocalFile(r.fileName()));
  song.set_filetype(Song::FileType::MPEG);
  song.set_playcount(7);
  song.set_rating(0.8F);

  // Saving the playcount and rating of the playing MP3 file is deferred until the song is no longer playing, playback is not stopped when exiting.
  collection_manager_->CurrentSongChanged(song);
  ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsPlaycountChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));
  ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsRatingChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));

  ASSERT_TRUE(Exit());

  Song saved_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(r.fileName(), saved_song).success());
  EXPECT_EQ(7U, saved_song.playcount());
  EXPECT_FLOAT_EQ(0.8F, saved_song.rating());

}

TEST_F(CollectionManagerTest, ExitSavesDeferredLyrics) {

  // The song is added to the collection directly, its directory is an empty collection directory, so the collection watcher doesn't find any songs when it scans it.
  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  const QString filename = temp_dir_.filePath(u"01.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner));

  Song song(Song::Source::Collection);
  song.set_url(QUrl::fromLocalFile(filename));
  song.set_filetype(Song::FileType::MPEG);
  song.set_directory_id(1);
  song.set_title(u"Title"_s);
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  backend->AddOrUpdateSongs(SongList() << song);
  const SongList songs = backend->GetSongsByUrl(song.url());
  ASSERT_EQ(1, songs.count());
  song = songs.first();

  // Saving the lyrics of the playing MP3 file is deferred until the song is no longer playing, playback is not stopped when exiting.
  collection_manager_->CurrentSongChanged(song);
  ASSERT_TRUE(QMetaObject::invokeMethod(&*backend, "UpdateSongLyrics", Qt::DirectConnection, Q_ARG(int, song.id()), Q_ARG(bool, false), Q_ARG(QString, u"Deferred lyrics"_s), Q_ARG(int, static_cast<int>(Song::StorageType::Database)), Q_ARG(bool, false), Q_ARG(bool, true)));

  ASSERT_TRUE(Exit());

  Song saved_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(filename, saved_song).success());
  EXPECT_EQ(u"Deferred lyrics"_s, saved_song.lyrics());

}

// Regression test: lyrics changed in the backend just before exiting were saved after the backend exited, so their storage type was only updated after the collection finished exiting, when the database could be closed.
TEST_F(CollectionManagerTest, LyricsSavedWhileExitingAreStoredInTags) {

  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  const QString filename = temp_dir_.filePath(u"01.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner));

  Song song(Song::Source::Collection);
  song.set_url(QUrl::fromLocalFile(filename));
  song.set_filetype(Song::FileType::MPEG);
  song.set_directory_id(1);
  song.set_title(u"Title"_s);
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  backend->AddOrUpdateSongs(SongList() << song);
  const SongList songs = backend->GetSongsByUrl(song.url());
  ASSERT_EQ(1, songs.count());
  song = songs.first();

  // The lyrics are changed in the backend's thread right before exiting, the collection waits for the backend's signal for them, and saves them before the backend exits.
  ASSERT_TRUE(QMetaObject::invokeMethod(&*backend, "UpdateSongLyrics", Qt::QueuedConnection, Q_ARG(int, song.id()), Q_ARG(bool, false), Q_ARG(QString, u"Lyrics"_s), Q_ARG(int, static_cast<int>(Song::StorageType::Database)), Q_ARG(bool, false), Q_ARG(bool, true)));
  ASSERT_TRUE(WaitForSignal([this]() { collection_manager_->Exit(); }, collection_manager_, &CollectionManager::ExitFinished));

  // Checked before anything else runs, the database is closed when the collection finished exiting.
  const Song saved_song = backend->GetSongById(song.id());
  EXPECT_EQ(u"Lyrics"_s, saved_song.lyrics());
  EXPECT_EQ(Song::StorageType::Tag, saved_song.lyrics_storage_type());

  ASSERT_TRUE(WaitForSignal([this]() { tagger_client_->ExitAsync(); }, tagger_client_raw_, &TaggerClient::ExitFinished));
  Song song_in_file;
  ASSERT_TRUE(TaggerTagLib().ReadFile(filename, song_in_file).success());
  EXPECT_EQ(u"Lyrics"_s, song_in_file.lyrics());

}

// Regression test: playback continues when exiting without fadeout, lyrics of a song played while the collection was exiting were deferred, and saved after the backend exited when the song stopped, and the backend was told to exit again.
TEST_F(CollectionManagerTest, LyricsOfSongPlayedWhileExitingAreNotSavedAfterExit) {

  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  SongList songs;
  for (const QString &name : {u"01.mp3"_s, u"02.mp3"_s}) {
    const QString filename = temp_dir_.filePath(name);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner));
    Song song(Song::Source::Collection);
    song.set_url(QUrl::fromLocalFile(filename));
    song.set_filetype(Song::FileType::MPEG);
    song.set_directory_id(1);
    song.set_title(name);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    backend->AddOrUpdateSongs(SongList() << song);
    const SongList collection_songs = backend->GetSongsByUrl(song.url());
    ASSERT_EQ(1, collection_songs.count());
    songs << collection_songs.first();
  }

  int exit_finished_count = 0;
  QObject::connect(collection_manager_, &CollectionManager::ExitFinished, collection_manager_, [&exit_finished_count]() { ++exit_finished_count; });

  // The lyrics of the first song are being saved when the collection exits, the second song starts playing, and its lyrics are changed after the collection received the changes of the backend.
  ASSERT_TRUE(QMetaObject::invokeMethod(&*backend, "UpdateSongLyrics", Qt::QueuedConnection, Q_ARG(int, songs[0].id()), Q_ARG(bool, false), Q_ARG(QString, u"Lyrics 1"_s), Q_ARG(int, static_cast<int>(Song::StorageType::Database)), Q_ARG(bool, false), Q_ARG(bool, true)));
  ASSERT_TRUE(WaitForSignal([this, backend, &songs]() {
    collection_manager_->Exit();
    collection_manager_->CurrentSongChanged(songs[1]);
    QMetaObject::invokeMethod(&*backend, "UpdateSongLyrics", Qt::QueuedConnection, Q_ARG(int, songs[1].id()), Q_ARG(bool, false), Q_ARG(QString, u"Lyrics 2"_s), Q_ARG(int, static_cast<int>(Song::StorageType::Database)), Q_ARG(bool, false), Q_ARG(bool, true));
  }, collection_manager_, &CollectionManager::ExitFinished));
  const Song song_at_exit = backend->GetSongById(songs[1].id());

  // The song stops after the collection exited, the tagger exits after that, when the saves started by stopping are sent to it.
  collection_manager_->Stopped();
  QThreadPool::globalInstance()->waitForDone();
  QCoreApplication::processEvents();
  QCoreApplication::processEvents();
  ASSERT_TRUE(WaitForSignal([this]() { tagger_client_->ExitAsync(); }, tagger_client_raw_, &TaggerClient::ExitFinished));
  QCoreApplication::processEvents();

  EXPECT_EQ(1, exit_finished_count);

  // The lyrics are in the tags only if they were saved before the collection exited.
  Song song_in_file;
  ASSERT_TRUE(TaggerTagLib().ReadFile(songs[1].url().toLocalFile(), song_in_file).success());
  EXPECT_EQ(u"Lyrics 2"_s, song_at_exit.lyrics());
  if (song_at_exit.lyrics_storage_type() == Song::StorageType::Tag) {
    EXPECT_EQ(u"Lyrics 2"_s, song_in_file.lyrics());
  }
  else {
    EXPECT_TRUE(song_in_file.lyrics().isEmpty());
  }

}

// Returns a CUE track of the file, CUE tracks share one media file.
Song CueTrack(const QString &filename, const int track) {

  Song song(Song::Source::Collection);
  song.set_url(QUrl::fromLocalFile(filename));
  song.set_filetype(Song::FileType::MPEG);
  song.set_cue_path(QFileInfo(filename).absolutePath() + u"/album.cue"_s);
  song.set_track(track);
  song.set_beginning_nanosec((track - 1) * 1000000000LL);
  song.set_playcount(7);
  song.set_rating(0.8F);
  return song;

}

// Regression test: the playcount and rating of a CUE track were saved to the media file, which is shared by all the tracks of the CUE sheet.
TEST_F(CollectionManagerTest, PlaycountAndRatingOfCueTrackAreNotSavedToFile) {

  TemporaryResource r(u":/audio/strawberry.mp3"_s);
  const Song song = CueTrack(r.fileName(), 2);

  ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsPlaycountChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));
  ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsRatingChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));

  ASSERT_TRUE(Exit());

  Song saved_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(r.fileName(), saved_song).success());
  EXPECT_EQ(0U, saved_song.playcount());
  EXPECT_FLOAT_EQ(-1.0F, saved_song.rating());

}

// The save of the playing CUE track is not deferred either, it's not saved.
TEST_F(CollectionManagerTest, DeferredPlaycountAndRatingOfCueTrackAreNotSavedToFile) {

  TemporaryResource r(u":/audio/strawberry.mp3"_s);
  const Song song = CueTrack(r.fileName(), 2);

  collection_manager_->CurrentSongChanged(song);
  ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsPlaycountChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));
  ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsRatingChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));

  ASSERT_TRUE(Exit());

  Song saved_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(r.fileName(), saved_song).success());
  EXPECT_EQ(0U, saved_song.playcount());
  EXPECT_FLOAT_EQ(-1.0F, saved_song.rating());

}

// Regression test: saving the playcounts and ratings of all songs to the files saved them for the CUE tracks to the shared media file, the last track in the collection overwrote the others.
TEST_F(CollectionManagerTest, SyncDoesNotSaveCueTracksToFile) {

  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  const QString cue_filename = temp_dir_.filePath(u"album.mp3"_s);
  const QString filename = temp_dir_.filePath(u"song.mp3"_s);
  for (const QString &file : {cue_filename, filename}) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, file));
    ASSERT_TRUE(QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner));
  }

  SongList songs;
  for (int track = 1; track <= 2; ++track) {
    Song song = CueTrack(cue_filename, track);
    song.set_title(u"Track %1"_s.arg(track));
    songs << song;
  }
  Song song(Song::Source::Collection);
  song.set_url(QUrl::fromLocalFile(filename));
  song.set_filetype(Song::FileType::MPEG);
  song.set_title(u"Song"_s);
  song.set_playcount(5);
  song.set_rating(0.6F);
  songs << song;
  for (Song &collection_song : songs) {
    collection_song.set_directory_id(1);
    collection_song.set_mtime(1);
    collection_song.set_ctime(1);
    collection_song.set_filesize(1);
  }
  backend->AddOrUpdateSongs(songs);
  ASSERT_EQ(3, backend->GetAllSongs().count());

  collection_manager_->SyncPlaycountAndRatingToFilesAsync();
  QThreadPool::globalInstance()->waitForDone();

  Song saved_cue_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(cue_filename, saved_cue_song).success());
  EXPECT_EQ(0U, saved_cue_song.playcount());
  EXPECT_FLOAT_EQ(-1.0F, saved_cue_song.rating());

  // The other songs are still saved.
  Song saved_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(filename, saved_song).success());
  EXPECT_EQ(5U, saved_song.playcount());
  EXPECT_FLOAT_EQ(0.6F, saved_song.rating());

}

// Regression test: the play count and the rating were saved to every file separately, so every file was written twice each time, also when the file already had them, and a play count of 0 added frames to files which were never played.
TEST_F(CollectionManagerTest, SyncOnlyWritesFilesWithChangedPlaycountAndRating) {

  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  const QString unplayed_filename = temp_dir_.filePath(u"unplayed.mp3"_s);
  const QString played_filename = temp_dir_.filePath(u"played.mp3"_s);
  for (const QString &file : {unplayed_filename, played_filename}) {
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, file));
    ASSERT_TRUE(QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner));
  }

  SongList songs;
  Song unplayed_song(Song::Source::Collection);
  unplayed_song.set_url(QUrl::fromLocalFile(unplayed_filename));
  unplayed_song.set_title(u"Unplayed"_s);
  songs << unplayed_song;
  Song played_song(Song::Source::Collection);
  played_song.set_url(QUrl::fromLocalFile(played_filename));
  played_song.set_title(u"Played"_s);
  played_song.set_playcount(5);
  played_song.set_rating(0.6F);
  songs << played_song;
  for (Song &collection_song : songs) {
    collection_song.set_filetype(Song::FileType::MPEG);
    collection_song.set_directory_id(1);
    collection_song.set_mtime(1);
    collection_song.set_ctime(1);
    collection_song.set_filesize(1);
  }
  backend->AddOrUpdateSongs(songs);
  ASSERT_EQ(2, backend->GetAllSongs().count());

  // The modification time is set back, so a write is seen even within the same second.
  const QDateTime old_time = QDateTime::currentDateTime().addDays(-1);
  const auto set_old_time = [&old_time](const QString &filename) {
    QFile file(filename);
    return file.open(QIODevice::ReadWrite) && file.setFileTime(old_time, QFileDevice::FileModificationTime);
  };
  const auto modified = [&old_time](const QString &filename) {
    return QFileInfo(filename).lastModified() != old_time;
  };
  ASSERT_TRUE(set_old_time(unplayed_filename));
  ASSERT_TRUE(set_old_time(played_filename));
  ASSERT_FALSE(modified(unplayed_filename));

  collection_manager_->SyncPlaycountAndRatingToFilesAsync();
  QThreadPool::globalInstance()->waitForDone();

  // The file without a play count and rating is not written, the other file is.
  EXPECT_FALSE(modified(unplayed_filename));
  EXPECT_TRUE(modified(played_filename));
  Song saved_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(played_filename, saved_song).success());
  EXPECT_EQ(5U, saved_song.playcount());
  EXPECT_FLOAT_EQ(0.6F, saved_song.rating());

  // Saving them again doesn't write the files, they already have them.
  ASSERT_TRUE(set_old_time(played_filename));
  collection_manager_->SyncPlaycountAndRatingToFilesAsync();
  QThreadPool::globalInstance()->waitForDone();
  EXPECT_FALSE(modified(unplayed_filename));
  EXPECT_FALSE(modified(played_filename));

}

// Saving the play counts and ratings of all songs doesn't write to the playing MP3 file, which can interrupt playback, it's saved when it's no longer playing, or when exiting.
TEST_F(CollectionManagerTest, SyncDefersPlayingSong) {

  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  SongList songs;
  for (const QString &name : {u"playing.mp3"_s, u"other.mp3"_s}) {
    const QString filename = temp_dir_.filePath(name);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner));
    Song song(Song::Source::Collection);
    song.set_url(QUrl::fromLocalFile(filename));
    song.set_title(name);
    song.set_filetype(Song::FileType::MPEG);
    song.set_directory_id(1);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    song.set_playcount(5);
    song.set_rating(0.6F);
    songs << song;
  }
  backend->AddOrUpdateSongs(songs);
  ASSERT_EQ(2, backend->GetAllSongs().count());
  const QString playing_filename = songs[0].url().toLocalFile();
  const QString other_filename = songs[1].url().toLocalFile();
  // Read with the tagger client, which waits until the file is written, on Windows a file can't be opened while it's written.
  const auto file_song = [this](const QString &filename) {
    Song song;
    EXPECT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
    return song;
  };

  collection_manager_->CurrentSongChanged(songs[0]);
  collection_manager_->SyncPlaycountAndRatingToFilesAsync();
  QThreadPool::globalInstance()->waitForDone();
  QCoreApplication::processEvents();
  EXPECT_EQ(5U, file_song(other_filename).playcount());
  EXPECT_FLOAT_EQ(0.6F, file_song(other_filename).rating());
  EXPECT_EQ(0U, file_song(playing_filename).playcount());
  EXPECT_FLOAT_EQ(-1.0F, file_song(playing_filename).rating());

  // Saved when the next song is playing.
  collection_manager_->CurrentSongChanged(songs[1]);
  EXPECT_TRUE(QTest::qWaitFor([&file_song, &playing_filename]() { return file_song(playing_filename).playcount() == 5U; }, 10000));
  EXPECT_FLOAT_EQ(0.6F, file_song(playing_filename).rating());

  // The deferred song is also saved when exiting before the collection received it.
  songs = backend->GetAllSongs();
  for (Song &song : songs) {
    song.set_playcount(8);
  }
  backend->AddOrUpdateSongs(songs);
  collection_manager_->SyncPlaycountAndRatingToFilesAsync();
  QThreadPool::globalInstance()->waitForDone();
  EXPECT_EQ(5U, file_song(other_filename).playcount());
  ASSERT_TRUE(Exit());
  EXPECT_EQ(8U, file_song(playing_filename).playcount());
  EXPECT_EQ(8U, file_song(other_filename).playcount());

}

// Regression test: when the playing song was moved, the deferred saves were lost, since they were saved to the old path, and new saves were not deferred.
TEST_F(CollectionManagerTest, SavesOfPlayingSongAreDeferredWhenItsMoved) {

  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  // Read with the tagger client, which waits until the file is written, on Windows a file can't be opened while it's written.
  const auto file_song = [this](const QString &filename) {
    Song song;
    EXPECT_TRUE(tagger_client_->ReadFileBlocking(filename, song).success());
    return song;
  };

  // Moved by organizing, or by another application, then the collection watcher finds the file at the new path.
  for (const bool organized : {true, false}) {
    SCOPED_TRACE(organized);
    const QString name = organized ? u"organized"_s : u"scanned"_s;
    const QString old_filename = temp_dir_.filePath(name + u"-old.mp3"_s);
    const QString new_filename = temp_dir_.filePath(name + u"-new.mp3"_s);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, old_filename));
    ASSERT_TRUE(QFile::setPermissions(old_filename, QFile::ReadOwner | QFile::WriteOwner));
    Song song(Song::Source::Collection);
    song.set_url(QUrl::fromLocalFile(old_filename));
    song.set_title(name);
    song.set_filetype(Song::FileType::MPEG);
    song.set_directory_id(1);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    backend->AddOrUpdateSongs(SongList() << song);
    const SongList collection_songs = backend->GetSongsByUrl(song.url());
    ASSERT_EQ(1, collection_songs.count());
    song = collection_songs.first();

    collection_manager_->CurrentSongChanged(song);
    backend->UpdateSongRating(song.id(), 0.8F, true);
    ASSERT_TRUE(QMetaObject::invokeMethod(&*backend, "UpdateSongLyrics", Qt::DirectConnection, Q_ARG(int, song.id()), Q_ARG(bool, false), Q_ARG(QString, u"Lyrics"_s), Q_ARG(int, static_cast<int>(Song::StorageType::Database)), Q_ARG(bool, false), Q_ARG(bool, true)));

    ASSERT_TRUE(QFile::rename(old_filename, new_filename));
    if (organized) {
      backend->SongPathChanged(song, QFileInfo(new_filename), 1);
    }
    else {
      Song scanned_song = song;
      scanned_song.set_url(QUrl::fromLocalFile(new_filename));
      backend->AddOrUpdateScannedSongs(SongList() << scanned_song, SongList() << song);
    }
    ASSERT_EQ(QUrl::fromLocalFile(new_filename), backend->GetSongById(song.id()).url());

    // The song is still playing, so this is deferred too.
    song = backend->GetSongById(song.id());
    song.set_playcount(7);
    ASSERT_TRUE(QMetaObject::invokeMethod(collection_manager_, "SongsPlaycountChanged", Qt::DirectConnection, Q_ARG(SongList, SongList() << song), Q_ARG(bool, true)));
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();
    const Song playing_song = file_song(new_filename);
    EXPECT_EQ(0U, playing_song.playcount());
    EXPECT_FLOAT_EQ(-1.0F, playing_song.rating());
    EXPECT_NE(u"Lyrics"_s, playing_song.lyrics());

    collection_manager_->Stopped();
    EXPECT_TRUE(QTest::qWaitFor([&file_song, &new_filename]() { return file_song(new_filename).lyrics() == u"Lyrics"_s; }, 10000));
    const Song stopped_song = file_song(new_filename);
    EXPECT_EQ(7U, stopped_song.playcount());
    EXPECT_FLOAT_EQ(0.8F, stopped_song.rating());
    EXPECT_FALSE(QFile::exists(old_filename));
  }

  ASSERT_TRUE(Exit());

}

// The lyrics of a CUE track are only saved to the database, not to the media file, which is shared by all the tracks of the CUE sheet.
TEST_F(CollectionManagerTest, LyricsOfCueTrackAreNotSavedToFile) {

  SharedPtr<CollectionBackend> backend = collection_manager_->backend();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"collection"_s)));
  backend->AddDirectory(temp_dir_.filePath(u"collection"_s));
  const QString filename = temp_dir_.filePath(u"album.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
  ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner));
  Song original_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(filename, original_song).success());

  Song song = CueTrack(filename, 2);
  song.set_directory_id(1);
  song.set_title(u"Track 2"_s);
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  backend->AddOrUpdateSongs(SongList() << song);
  const SongList songs = backend->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  song = songs.first();

  // Like lyrics found automatically, with saving the lyrics to the files enabled.
  ASSERT_TRUE(QMetaObject::invokeMethod(&*backend, "UpdateSongLyrics", Qt::DirectConnection, Q_ARG(int, song.id()), Q_ARG(bool, false), Q_ARG(QString, u"Lyrics"_s), Q_ARG(int, static_cast<int>(Song::StorageType::Database)), Q_ARG(bool, false), Q_ARG(bool, true)));

  ASSERT_TRUE(Exit());

  Song saved_song;
  ASSERT_TRUE(TaggerTagLib().ReadFile(filename, saved_song).success());
  EXPECT_EQ(original_song.lyrics(), saved_song.lyrics());
  // The lyrics are still saved to the database.
  EXPECT_EQ(u"Lyrics"_s, backend->GetSongById(song.id()).lyrics());

}

// The pause and resume signals from the task manager can be received in another order than the tasks were started and finished when they are emitted from different threads.
// The collection watcher is only resumed when no task which blocks collection scans is running anymore.
TEST_F(CollectionManagerTest, WatcherPausedWhileBlockingTaskRuns) {

  const int delete_task_id = task_manager_->StartTask(u"Deleting files"_s);
  task_manager_->SetTaskBlocksCollectionScans(delete_task_id);
  EXPECT_TRUE(WatcherRescanPaused());

  const int organize_task_id = task_manager_->StartTask(u"Organizing files"_s);
  task_manager_->SetTaskBlocksCollectionScans(organize_task_id);
  task_manager_->SetTaskFinished(delete_task_id);
  EXPECT_TRUE(WatcherRescanPaused());

  // The resume signal for the finished delete is received after the pause signal for the organize, which is still running.
  Q_EMIT task_manager_->ResumeCollectionWatchers();
  EXPECT_TRUE(WatcherRescanPaused());

  task_manager_->SetTaskFinished(organize_task_id);
  EXPECT_FALSE(WatcherRescanPaused());

  // A pause signal received after the task finished doesn't pause the collection watcher again.
  Q_EMIT task_manager_->PauseCollectionWatchers();
  EXPECT_FALSE(WatcherRescanPaused());

  ASSERT_TRUE(Exit());

}

}  // namespace
