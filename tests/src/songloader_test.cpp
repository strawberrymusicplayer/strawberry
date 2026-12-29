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

#include <gst/gst.h>

#include "gtest_include.h"

#include <QBuffer>
#include <QByteArray>
#include <QFile>
#include <QDir>
#include <QThread>
#include <QFuture>
#include <QIODevice>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QUrl>
#include <QtConcurrentRun>
#include <QHostAddress>
#include <QList>
#include <QHash>
#include <QPointer>
#include <QTest>

#include "includes/shared_ptr.h"
#include "core/memorydatabase.h"
#include "core/song.h"
#include "core/songloader.h"
#include "core/urlhandlers.h"
#include "playlistparsers/m3uparser.h"
#include "tagger/taggerclient.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

// clazy:excludeall=non-pod-global-static

namespace {

// Playlists which are not in the collection are parsed in a concurrent thread, the errors of the parser should be returned when it's finished.
TEST(SongLoaderTest, ParserErrorsFromConcurrentThread) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"playlist.m3u"_s);
  {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    // A URL with a scheme the parser doesn't know how to handle.
    file.write(QByteArray("unknownscheme://example/song.mp3\n"));
    file.close();
  }

  SharedPtr<Database> database = make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> collection_backend = make_shared<CollectionBackend>();
  collection_backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));

  SongLoader loader(make_shared<UrlHandlers>(), collection_backend, nullptr);
  ASSERT_EQ(SongLoader::Result::BlockingLoadRequired, loader.Load(QUrl::fromLocalFile(filename)));

  // Load and read the errors in a concurrent thread, like SongLoaderInserter does.
  // Use a separate thread pool and wait for it, waiting for the future can run the task in this thread instead.
  QThreadPool threadpool;
  QFuture<QStringList> future = QtConcurrent::run(&threadpool, [&loader]() {
    loader.LoadFilenamesBlocking();
    return loader.errors();
  });
  threadpool.waitForDone();

  const QStringList errors = future.result();
  ASSERT_EQ(1, errors.count());
  EXPECT_TRUE(errors.first().contains(u"unknownscheme://example/song.mp3"_s));

}

// Regression test: a song of a streaming service which was not enabled was loaded as a remote playlist, since the URL handler is only registered while the service is enabled.
TEST(SongLoaderTest, StreamingServiceUrlWithoutUrlHandlerIsAddedAsStream) {

  const QList<QUrl> urls = QList<QUrl>() << QUrl(u"subsonic://123"_s) << QUrl(u"plex:/library/metadata/1"_s) << QUrl(u"tidal:123"_s) << QUrl(u"spotify:track:123"_s) << QUrl(u"qobuz:123"_s) << QUrl(u"jellyfin:123"_s);
  for (const QUrl &url : urls) {
    SongLoader loader(make_shared<UrlHandlers>(), nullptr, nullptr);
    ASSERT_EQ(SongLoader::Result::Success, loader.Load(url)) << url.toString().toStdString();
    const SongList songs = loader.songs();
    ASSERT_EQ(1, songs.count());
    EXPECT_EQ(url, songs.first().url());
    EXPECT_EQ(Song::SourceFromURL(url), songs.first().source());
  }

}

// Regression test: a plain M3U playlist without a header was taken as a CUE sheet when an entry started with one of the CUE words, so it was loaded without songs.
TEST(SongLoaderTest, PlainM3UWithCueWordsIsLoaded) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir(temp_dir.path()).mkpath(u"Tracks"_s));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir.filePath(u"Tracks/01.flac"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir.filePath(u"Track 02.flac"_s)));
  const QString filename = temp_dir.filePath(u"playlist.m3u"_s);
  {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write(QByteArray("Tracks/01.flac\nTrack 02.flac\n"));
    file.close();
  }

  SharedPtr<Database> database = make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> collection_backend = make_shared<CollectionBackend>();
  collection_backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));

  // The songs get their URL when the files are read.
  SharedPtr<TaggerClient> tagger_client = make_shared<TaggerClient>();
  QThread tagger_client_thread;
  tagger_client->moveToThread(&tagger_client_thread);
  tagger_client_thread.start();

  SongLoader loader(make_shared<UrlHandlers>(), collection_backend, tagger_client);
  const SongLoader::Result result = loader.Load(QUrl::fromLocalFile(filename));
  const SongLoader::Result blocking_result = result == SongLoader::Result::BlockingLoadRequired ? loader.LoadFilenamesBlocking() : result;
  // Stop the thread before the assertions, which return from the test when they fail.
  tagger_client_thread.quit();
  tagger_client_thread.wait();
  ASSERT_EQ(SongLoader::Result::BlockingLoadRequired, result);
  EXPECT_EQ(SongLoader::Result::Success, blocking_result);
  EXPECT_TRUE(loader.errors().isEmpty()) << loader.errors().join(u'\n').toStdString();

  const SongList songs = loader.songs();
  ASSERT_EQ(2, songs.count());
  EXPECT_EQ(QUrl::fromLocalFile(temp_dir.filePath(u"Tracks/01.flac"_s)), songs.at(0).url());
  EXPECT_EQ(QUrl::fromLocalFile(temp_dir.filePath(u"Track 02.flac"_s)), songs.at(1).url());

}

// Loads the URL with a tagger client, like SongLoaderInserter does, and returns the songs.
SongList LoadWithTagger(const SharedPtr<CollectionBackend> &collection_backend, const QUrl &url) {

  SharedPtr<TaggerClient> tagger_client = make_shared<TaggerClient>();
  QThread tagger_client_thread;
  tagger_client->moveToThread(&tagger_client_thread);
  tagger_client_thread.start();

  SongLoader loader(make_shared<UrlHandlers>(), collection_backend, tagger_client);
  SongLoader::Result result = loader.Load(url);
  if (result == SongLoader::Result::BlockingLoadRequired) {
    result = loader.LoadFilenamesBlocking();
  }
  if (result == SongLoader::Result::Success) {
    loader.LoadMetadataBlocking();
  }
  tagger_client_thread.quit();
  tagger_client_thread.wait();

  EXPECT_EQ(SongLoader::Result::Success, result);
  EXPECT_TRUE(loader.errors().isEmpty()) << loader.errors().join(u'\n').toStdString();

  return loader.songs();

}

Song MakeCueSong(const QString &filename, const QString &cue_filename, const int track) {

  Song song(Song::Source::Collection);
  song.Init(u"Title %1"_s.arg(track), u"Artist"_s, u"Album"_s, (track - 1) * 1'000'000'000LL, track * 1'000'000'000LL);
  song.set_directory_id(1);
  song.set_url(QUrl::fromLocalFile(filename));
  song.set_cue_path(cue_filename);
  song.set_track(track);
  song.set_filetype(Song::FileType::FLAC);
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  return song;

}

// Regression test: a file with a CUE sheet in a directory was loaded as the first track of the CUE sheet in the collection, instead of all the tracks.
TEST(SongLoaderTest, DirectoryWithCueSheetInCollectionLoadsAllTracks) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"album.flac"_s);
  const QString cue_filename = temp_dir.filePath(u"album.cue"_s);
  const QString other_filename = temp_dir.filePath(u"other.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, other_filename));
  {
    QFile file(cue_filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write(QByteArray("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    INDEX 01 00:01:00\n  TRACK 03 AUDIO\n    INDEX 01 00:02:00\n"));
    file.close();
  }

  SharedPtr<Database> database = make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> collection_backend = make_shared<CollectionBackend>();
  collection_backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  collection_backend->AddDirectory(temp_dir.path());
  // In the reverse order, the tracks are loaded in the order of the CUE sheet.
  collection_backend->AddOrUpdateSongs(SongList() << MakeCueSong(filename, cue_filename, 3) << MakeCueSong(filename, cue_filename, 2) << MakeCueSong(filename, cue_filename, 1));

  const SongList songs = LoadWithTagger(collection_backend, QUrl::fromLocalFile(temp_dir.path()));

  // The tracks are in the place of the file, before the other file.
  ASSERT_EQ(4, songs.count());
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(QUrl::fromLocalFile(filename), songs.at(i).url());
    EXPECT_EQ(u"Title %1"_s.arg(i + 1), songs.at(i).title());
    EXPECT_EQ(i * 1'000'000'000LL, songs.at(i).beginning_nanosec());
  }
  EXPECT_EQ(QUrl::fromLocalFile(other_filename), songs.at(3).url());
  EXPECT_FALSE(songs.at(3).has_cue());

}

// A file with a CUE sheet in the collection is loaded as the tracks in the collection.
TEST(SongLoaderTest, FileWithCueSheetInCollectionLoadsAllTracks) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"album.flac"_s);
  const QString cue_filename = temp_dir.filePath(u"album.cue"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  {
    QFile file(cue_filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write(QByteArray("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    INDEX 01 00:01:00\n"));
    file.close();
  }

  SharedPtr<Database> database = make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> collection_backend = make_shared<CollectionBackend>();
  collection_backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  collection_backend->AddDirectory(temp_dir.path());
  collection_backend->AddOrUpdateSongs(SongList() << MakeCueSong(filename, cue_filename, 2) << MakeCueSong(filename, cue_filename, 1));

  const SongList songs = LoadWithTagger(collection_backend, QUrl::fromLocalFile(filename));

  ASSERT_EQ(2, songs.count());
  EXPECT_EQ(u"Title 1"_s, songs.at(0).title());
  EXPECT_EQ(u"Title 2"_s, songs.at(1).title());
  EXPECT_EQ(Song::Source::Collection, songs.at(1).source());

}

// Regression test: a file with a CUE sheet in a directory which is not in the collection was loaded as one track, instead of the tracks of the CUE sheet.
TEST(SongLoaderTest, DirectoryWithCueSheetNotInCollectionLoadsAllTracks) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"album.flac"_s);
  const QString cue_filename = temp_dir.filePath(u"album.cue"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  {
    QFile file(cue_filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Artist\"\nTITLE \"Album\"\nFILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Title 1\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Title 2\"\n    INDEX 01 00:01:00\n  TRACK 03 AUDIO\n    TITLE \"Title 3\"\n    INDEX 01 00:02:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }
  // Other files with the name of the CUE sheet are not loaded as its tracks.
  {
    QFile file(temp_dir.filePath(u"album.lrc"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("[00:00.00]Lyrics\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  SharedPtr<Database> database = make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> collection_backend = make_shared<CollectionBackend>();
  collection_backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));

  const SongList songs = LoadWithTagger(collection_backend, QUrl::fromLocalFile(temp_dir.path()));

  ASSERT_EQ(3, songs.count());
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(QUrl::fromLocalFile(filename), songs.at(i).url());
    EXPECT_TRUE(songs.at(i).has_cue());
    EXPECT_EQ(u"Title %1"_s.arg(i + 1), songs.at(i).title());
    EXPECT_EQ(i * 1'000'000'000LL, songs.at(i).beginning_nanosec());
  }

}

SharedPtr<CollectionBackend> EmptyCollectionBackend() {

  SharedPtr<Database> database = make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> collection_backend = make_shared<CollectionBackend>();
  collection_backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  return collection_backend;

}

// Regression test: an ASX playlist in a directory was loaded as a song, other playlists were not.
TEST(SongLoaderTest, DirectoryWithPlaylistsLoadsOnlyMediaFiles) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"song.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  const QString asx_filename = temp_dir.filePath(u"radio.asx"_s);
  {
    QFile file(asx_filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("<asx version=\"3.0\"><entry><ref href=\"http://example.com/stream\"/></entry></asx>\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }
  {
    QFile file(temp_dir.filePath(u"radio.m3u"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("#EXTM3U\nhttp://example.com/stream\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  const SongList songs = LoadWithTagger(EmptyCollectionBackend(), QUrl::fromLocalFile(temp_dir.path()));
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(QUrl::fromLocalFile(filename), songs.first().url());

  // The playlist itself can still be opened.
  const SongList playlist_songs = LoadWithTagger(EmptyCollectionBackend(), QUrl::fromLocalFile(asx_filename));
  ASSERT_EQ(1, playlist_songs.count());
  EXPECT_EQ(QUrl(u"http://example.com/stream"_s), playlist_songs.first().url());

}

// A file with an empty CUE sheet in a directory is loaded as one track.
TEST(SongLoaderTest, DirectoryWithEmptyCueSheetLoadsFile) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"album.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  {
    QFile file(temp_dir.filePath(u"album.cue"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.close();
  }

  const SongList songs = LoadWithTagger(EmptyCollectionBackend(), QUrl::fromLocalFile(temp_dir.path()));

  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(QUrl::fromLocalFile(filename), songs.at(0).url());
  EXPECT_FALSE(songs.at(0).has_cue());

}

// Regression test: a file with a CUE sheet of a file which doesn't exist, like the CUE sheet of a ripped WAV file next to the file converted to FLAC, is loaded as one track, which showed an error that the file in the CUE sheet doesn't exist.
TEST(SongLoaderTest, DirectoryWithCueSheetOfMissingFileLoadsFileWithoutError) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"album.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  {
    QFile file(temp_dir.filePath(u"album.cue"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Artist\"\nTITLE \"Album\"\nFILE \"album.wav\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Title 1\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Title 2\"\n    INDEX 01 00:01:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  // The errors are checked by LoadWithTagger().
  const SongList songs = LoadWithTagger(EmptyCollectionBackend(), QUrl::fromLocalFile(temp_dir.path()));

  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(QUrl::fromLocalFile(filename), songs.at(0).url());
  EXPECT_FALSE(songs.at(0).has_cue());

}

// A file with a CUE sheet which is not in the collection is loaded as the tracks of the CUE sheet.
TEST(SongLoaderTest, FileWithCueSheetNotInCollectionLoadsAllTracks) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"album.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  {
    QFile file(temp_dir.filePath(u"album.cue"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Artist\"\nTITLE \"Album\"\nFILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Title 1\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Title 2\"\n    INDEX 01 00:01:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  const SongList songs = LoadWithTagger(EmptyCollectionBackend(), QUrl::fromLocalFile(filename));

  ASSERT_EQ(2, songs.count());
  EXPECT_EQ(u"Title 1"_s, songs.at(0).title());
  EXPECT_EQ(u"Title 2"_s, songs.at(1).title());
  EXPECT_TRUE(songs.at(0).has_cue());

}

// Regression test: a file with a CUE sheet of a file which doesn't exist, like the CUE sheet of a ripped WAV file next to the file converted to FLAC, added nothing, without an error.
TEST(SongLoaderTest, FileWithCueSheetOfMissingFileLoadsFileWithoutError) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"album.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  {
    QFile file(temp_dir.filePath(u"album.cue"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Artist\"\nTITLE \"Album\"\nFILE \"album.wav\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Title 1\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Title 2\"\n    INDEX 01 00:01:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  // The errors are checked by LoadWithTagger().
  const SongList songs = LoadWithTagger(EmptyCollectionBackend(), QUrl::fromLocalFile(filename));

  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(QUrl::fromLocalFile(filename), songs.at(0).url());
  EXPECT_FALSE(songs.at(0).has_cue());

}

// A file with a CUE sheet which can't be read in a directory is loaded as one track, without an error.
TEST(SongLoaderTest, DirectoryWithUnreadableCueSheetLoadsFileWithoutError) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"album.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, filename));
  const QString cue_filename = temp_dir.filePath(u"album.cue"_s);
  {
    QFile file(cue_filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Title 1\"\n    INDEX 01 00:00:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }
  ASSERT_TRUE(QFile::setPermissions(cue_filename, QFileDevice::WriteOwner));
  {
    // The file can still be read as root, and permissions don't stop reading on Windows.
    QFile file(cue_filename);
    if (file.open(QIODevice::ReadOnly)) {
      GTEST_SKIP() << "The CUE sheet can be read without read permission.";
    }
  }

  // The errors are checked by LoadWithTagger().
  const SongList songs = LoadWithTagger(EmptyCollectionBackend(), QUrl::fromLocalFile(temp_dir.path()));

  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(QUrl::fromLocalFile(filename), songs.at(0).url());
  EXPECT_FALSE(songs.at(0).has_cue());

}

// The tracks of a CUE sheet in a directory keep their order, also when the tracks have different performers, which are sorted before the track numbers.
TEST(SongLoaderTest, DirectoryWithCueSheetKeepsTrackOrder) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir.filePath(u"album.flac"_s)));
  {
    QFile file(temp_dir.filePath(u"album.cue"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Various Artists\"\nTITLE \"Album\"\nFILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Title 1\"\n    PERFORMER \"Zulu\"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE \"Title 2\"\n    PERFORMER \"Alpha\"\n    INDEX 01 00:01:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  const SongList songs = LoadWithTagger(EmptyCollectionBackend(), QUrl::fromLocalFile(temp_dir.path()));

  ASSERT_EQ(2, songs.count());
  EXPECT_EQ(u"Title 1"_s, songs.at(0).title());
  EXPECT_EQ(u"Zulu"_s, songs.at(0).artist());
  EXPECT_EQ(u"Title 2"_s, songs.at(1).title());
  EXPECT_EQ(u"Alpha"_s, songs.at(1).artist());

}

// A CUE sheet with tracks of a file with another name is loaded for that file too, the tracks are kept in the order of the CUE sheet, also with different performers.
TEST(SongLoaderTest, DirectoryWithCueSheetOfFilesWithOtherNamesKeepsTrackOrder) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString flac_filename = temp_dir.filePath(u"album.flac"_s);
  const QString mp3_filename = temp_dir.filePath(u"bonus.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, flac_filename));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, mp3_filename));
  {
    QFile file(temp_dir.filePath(u"album.cue"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Various Artists\"\nTITLE \"Album\"\nFILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Title 1\"\n    PERFORMER \"Zulu\"\n    INDEX 01 00:00:00\nFILE \"bonus.mp3\" MP3\n  TRACK 02 AUDIO\n    TITLE \"Title 2\"\n    PERFORMER \"Alpha\"\n    INDEX 01 00:00:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  const SongList songs = LoadWithTagger(EmptyCollectionBackend(), QUrl::fromLocalFile(temp_dir.path()));

  ASSERT_EQ(2, songs.count());
  EXPECT_EQ(u"Title 1"_s, songs.at(0).title());
  EXPECT_EQ(u"Zulu"_s, songs.at(0).artist());
  EXPECT_EQ(QUrl::fromLocalFile(flac_filename), songs.at(0).url());
  EXPECT_EQ(u"Title 2"_s, songs.at(1).title());
  EXPECT_EQ(u"Alpha"_s, songs.at(1).artist());
  EXPECT_EQ(QUrl::fromLocalFile(mp3_filename), songs.at(1).url());

}

// Regression test: the CUE sheet of a file in the collection was not loaded, so the tracks of another file of the CUE sheet, which is not in the collection, were not loaded.
TEST(SongLoaderTest, DirectoryWithCueSheetOfFileInCollectionLoadsTracksOfOtherFile) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString flac_filename = temp_dir.filePath(u"album.flac"_s);
  const QString mp3_filename = temp_dir.filePath(u"bonus.mp3"_s);
  const QString cue_filename = temp_dir.filePath(u"album.cue"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, flac_filename));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, mp3_filename));
  {
    QFile file(cue_filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Artist\"\nTITLE \"Album\"\nFILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Title 1\"\n    INDEX 01 00:00:00\nFILE \"bonus.mp3\" MP3\n  TRACK 02 AUDIO\n    TITLE \"Title 2\"\n    INDEX 01 00:00:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  SharedPtr<CollectionBackend> collection_backend = EmptyCollectionBackend();
  collection_backend->AddDirectory(temp_dir.path());
  collection_backend->AddOrUpdateSongs(SongList() << MakeCueSong(flac_filename, cue_filename, 1));

  const SongList songs = LoadWithTagger(collection_backend, QUrl::fromLocalFile(temp_dir.path()));

  ASSERT_EQ(2, songs.count());
  EXPECT_EQ(Song::Source::Collection, songs.at(0).source());
  EXPECT_EQ(QUrl::fromLocalFile(flac_filename), songs.at(0).url());
  EXPECT_EQ(u"Title 2"_s, songs.at(1).title());
  EXPECT_EQ(QUrl::fromLocalFile(mp3_filename), songs.at(1).url());
  EXPECT_TRUE(songs.at(1).has_cue());

}

// Regression test: the tracks of a CUE sheet with tracks of a file after the tracks of another file were grouped by file.
TEST(SongLoaderTest, DirectoryWithCueSheetReturningToFileKeepsTrackOrder) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir.filePath(u"album.flac"_s)));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, temp_dir.filePath(u"bonus.mp3"_s)));
  {
    QFile file(temp_dir.filePath(u"album.cue"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Artist\"\nTITLE \"Album\"\nFILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Title 1\"\n    INDEX 01 00:00:00\nFILE \"bonus.mp3\" MP3\n  TRACK 02 AUDIO\n    TITLE \"Title 2\"\n    INDEX 01 00:00:00\nFILE \"album.flac\" WAVE\n  TRACK 03 AUDIO\n    TITLE \"Title 3\"\n    INDEX 01 00:01:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  const SongList songs = LoadWithTagger(EmptyCollectionBackend(), QUrl::fromLocalFile(temp_dir.path()));

  ASSERT_EQ(3, songs.count());
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(u"Title %1"_s.arg(i + 1), songs.at(i).title());
  }

}

// Regression test: the songs in the collection of a file were loaded in the place of its first track, so a CUE sheet with tracks of a file in the collection after the tracks of another file lost its track order.
TEST(SongLoaderTest, DirectoryWithCueSheetReturningToFileInCollectionKeepsTrackOrder) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString flac_filename = temp_dir.filePath(u"album.flac"_s);
  const QString mp3_filename = temp_dir.filePath(u"bonus.mp3"_s);
  const QString cue_filename = temp_dir.filePath(u"album.cue"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, flac_filename));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, mp3_filename));
  {
    QFile file(cue_filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Artist\"\nTITLE \"Album\"\nFILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Title 1\"\n    INDEX 01 00:00:00\nFILE \"bonus.mp3\" MP3\n  TRACK 02 AUDIO\n    TITLE \"Title 2\"\n    INDEX 01 00:00:00\nFILE \"album.flac\" WAVE\n  TRACK 03 AUDIO\n    TITLE \"Title 3\"\n    INDEX 01 00:01:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  // Only the FLAC file is in the collection, its third track begins after one second, like the second track of MakeCueSong().
  Song third_collection_song = MakeCueSong(flac_filename, cue_filename, 2);
  third_collection_song.set_track(3);
  third_collection_song.set_title(u"Title 3"_s);
  SharedPtr<CollectionBackend> collection_backend = EmptyCollectionBackend();
  collection_backend->AddDirectory(temp_dir.path());
  collection_backend->AddOrUpdateSongs(SongList() << MakeCueSong(flac_filename, cue_filename, 1) << third_collection_song);

  const SongList songs = LoadWithTagger(collection_backend, QUrl::fromLocalFile(temp_dir.path()));

  ASSERT_EQ(3, songs.count());
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(u"Title %1"_s.arg(i + 1), songs.at(i).title());
  }
  EXPECT_EQ(Song::Source::Collection, songs.at(0).source());
  EXPECT_EQ(QUrl::fromLocalFile(mp3_filename), songs.at(1).url());
  EXPECT_EQ(Song::Source::Collection, songs.at(2).source());

}

// Regression test: the songs in the collection of a file without a loaded track with the same beginning were loaded before the first track, so a file loaded as one track, because its CUE sheet has no tracks, was loaded as the second and third track before the first.
TEST(SongLoaderTest, DirectoryWithEmptyCueSheetOfFileInCollectionKeepsTrackOrder) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString flac_filename = temp_dir.filePath(u"album.flac"_s);
  const QString cue_filename = temp_dir.filePath(u"album.cue"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, flac_filename));
  {
    QFile file(cue_filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.close();
  }

  SharedPtr<CollectionBackend> collection_backend = EmptyCollectionBackend();
  collection_backend->AddDirectory(temp_dir.path());
  collection_backend->AddOrUpdateSongs(SongList() << MakeCueSong(flac_filename, cue_filename, 1) << MakeCueSong(flac_filename, cue_filename, 2) << MakeCueSong(flac_filename, cue_filename, 3));

  const SongList songs = LoadWithTagger(collection_backend, QUrl::fromLocalFile(temp_dir.path()));

  ASSERT_EQ(3, songs.count());
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(u"Title %1"_s.arg(i + 1), songs.at(i).title());
    EXPECT_EQ(Song::Source::Collection, songs.at(i).source());
  }

}

// Regression test: the songs in the collection of a file without a loaded track with the same beginning were loaded before the first track, so a CUE sheet without the second track in the collection loaded it before the first.
TEST(SongLoaderTest, DirectoryWithCueSheetWithFewerTracksThanCollectionKeepsTrackOrder) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString flac_filename = temp_dir.filePath(u"album.flac"_s);
  const QString cue_filename = temp_dir.filePath(u"album.cue"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, flac_filename));
  {
    QFile file(cue_filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Artist\"\nTITLE \"Album\"\nFILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Title 1\"\n    INDEX 01 00:00:00\n  TRACK 03 AUDIO\n    TITLE \"Title 3\"\n    INDEX 01 00:02:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  SharedPtr<CollectionBackend> collection_backend = EmptyCollectionBackend();
  collection_backend->AddDirectory(temp_dir.path());
  collection_backend->AddOrUpdateSongs(SongList() << MakeCueSong(flac_filename, cue_filename, 1) << MakeCueSong(flac_filename, cue_filename, 2) << MakeCueSong(flac_filename, cue_filename, 3));

  const SongList songs = LoadWithTagger(collection_backend, QUrl::fromLocalFile(temp_dir.path()));

  ASSERT_EQ(3, songs.count());
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(u"Title %1"_s.arg(i + 1), songs.at(i).title());
    EXPECT_EQ(Song::Source::Collection, songs.at(i).source());
  }

}

// Regression test: the tracks of a CUE sheet were sorted by their tags, and the files without a CUE sheet only have the filename, so they were sorted before the tracks, also in a directory after the directory of the tracks.
TEST(SongLoaderTest, DirectoryWithCueSheetAndOtherFilesSortsByFilename) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"CD1"_s)));
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"CD2"_s)));
  const QString cue_media_filename = temp_dir.filePath(u"CD1/album.flac"_s);
  const QString other_filename = temp_dir.filePath(u"CD2/01.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, cue_media_filename));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, other_filename));
  {
    QFile file(temp_dir.filePath(u"CD1/album.cue"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Zulu\"\nTITLE \"Album\"\nFILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Title 1\"\n    INDEX 01 00:00:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  const SongList songs = LoadWithTagger(EmptyCollectionBackend(), QUrl::fromLocalFile(temp_dir.path()));

  ASSERT_EQ(2, songs.count());
  EXPECT_EQ(QUrl::fromLocalFile(cue_media_filename), songs.at(0).url());
  EXPECT_EQ(QUrl::fromLocalFile(other_filename), songs.at(1).url());

}

// A CUE sheet with tracks of two files in a directory, each file is loaded as its own tracks, so the tracks are loaded once.
TEST(SongLoaderTest, DirectoryWithCueSheetOfTwoFilesLoadsEachTrackOnce) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString flac_filename = temp_dir.filePath(u"album.flac"_s);
  const QString mp3_filename = temp_dir.filePath(u"album.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, flac_filename));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, mp3_filename));
  {
    QFile file(temp_dir.filePath(u"album.cue"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Artist\"\nTITLE \"Album\"\nFILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Title 1\"\n    INDEX 01 00:00:00\nFILE \"album.mp3\" MP3\n  TRACK 02 AUDIO\n    TITLE \"Title 2\"\n    INDEX 01 00:00:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  const SongList songs = LoadWithTagger(EmptyCollectionBackend(), QUrl::fromLocalFile(temp_dir.path()));

  ASSERT_EQ(2, songs.count());
  EXPECT_EQ(u"Title 1"_s, songs.at(0).title());
  EXPECT_EQ(QUrl::fromLocalFile(flac_filename), songs.at(0).url());
  EXPECT_EQ(u"Title 2"_s, songs.at(1).title());
  EXPECT_EQ(QUrl::fromLocalFile(mp3_filename), songs.at(1).url());

}

// Regression test: the CUE sheet of a file with tracks in another CUE sheet was not loaded, so the tracks of a third file of that CUE sheet, which has no CUE sheet with its name, were not loaded.
TEST(SongLoaderTest, DirectoryWithCueSheetsSharingFileLoadsTracksOfOtherFile) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString a_filename = temp_dir.filePath(u"a.flac"_s);
  const QString b_filename = temp_dir.filePath(u"b.flac"_s);
  const QString c_filename = temp_dir.filePath(u"c.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, a_filename));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, b_filename));
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, c_filename));
  {
    QFile file(temp_dir.filePath(u"a.cue"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Artist\"\nTITLE \"Album A\"\nFILE \"a.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"A 1\"\n    INDEX 01 00:00:00\nFILE \"b.flac\" WAVE\n  TRACK 02 AUDIO\n    TITLE \"A 2\"\n    INDEX 01 00:00:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }
  {
    QFile file(temp_dir.filePath(u"b.cue"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Artist\"\nTITLE \"Album B\"\nFILE \"b.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"B 1\"\n    INDEX 01 00:00:00\nFILE \"c.flac\" WAVE\n  TRACK 02 AUDIO\n    TITLE \"B 2\"\n    INDEX 01 00:00:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  const SongList songs = LoadWithTagger(EmptyCollectionBackend(), QUrl::fromLocalFile(temp_dir.path()));

  // The tracks of b.flac are loaded from the first CUE sheet only.
  ASSERT_EQ(3, songs.count());
  EXPECT_EQ(u"A 1"_s, songs.at(0).title());
  EXPECT_EQ(QUrl::fromLocalFile(a_filename), songs.at(0).url());
  EXPECT_EQ(u"A 2"_s, songs.at(1).title());
  EXPECT_EQ(QUrl::fromLocalFile(b_filename), songs.at(1).url());
  EXPECT_EQ(u"B 2"_s, songs.at(2).title());
  EXPECT_EQ(QUrl::fromLocalFile(c_filename), songs.at(2).url());
  EXPECT_TRUE(songs.at(2).has_cue());

}

// A CUE sheet with the path of a file through a link to the directory is loaded for the file in the directory, the files are compared by their canonical path.
TEST(SongLoaderTest, DirectoryWithCueSheetOfFileThroughLinkLoadsTracks) {

#ifdef Q_OS_WIN
  GTEST_SKIP() << "Links to directories need extra permissions on Windows.";
#else
  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  ASSERT_TRUE(QDir().mkpath(temp_dir.filePath(u"album"_s)));
  ASSERT_TRUE(QFile::link(temp_dir.filePath(u"album"_s), temp_dir.filePath(u"link"_s)));
  const QString flac_filename = temp_dir.filePath(u"album/album.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, flac_filename));
  {
    QFile file(temp_dir.filePath(u"album/album.cue"_s));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray data("PERFORMER \"Artist\"\nTITLE \"Album\"\nFILE \"../link/album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"Title 1\"\n    INDEX 01 00:00:00\n");
    ASSERT_EQ(data.size(), file.write(data));
    file.close();
  }

  const SongList songs = LoadWithTagger(EmptyCollectionBackend(), QUrl::fromLocalFile(temp_dir.filePath(u"album"_s)));

  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(u"Title 1"_s, songs.at(0).title());
  EXPECT_EQ(QUrl::fromLocalFile(flac_filename), songs.at(0).url());
  EXPECT_TRUE(songs.at(0).has_cue());
#endif

}

constexpr int kLargePlaylistEntries = 1500;

// Replies to the requests by the path: not found, text which isn't a playlist, an empty reply, playlists, audio, or no reply.
class FakeHttpServer : public QTcpServer {
 public:
  explicit FakeHttpServer(QObject *parent = nullptr) : QTcpServer(parent) {
    QObject::connect(this, &QTcpServer::newConnection, this, [this]() {
      while (QTcpSocket *socket = nextPendingConnection()) {
        sockets_ << socket;
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket]() { ReadyRead(socket); });
      }
    });
  }

  QUrl Url(const QString &path) const {
    return QUrl(u"http://127.0.0.1:%1%2"_s.arg(serverPort()).arg(path));
  }

 private:
  // The request can arrive in parts, so wait for the end of the headers.
  void ReadyRead(QTcpSocket *socket) {

    QByteArray &request = requests_[socket];
    request.append(socket->readAll());
    if (!request.contains("\r\n\r\n")) return;

    const QByteArray request_line = request.left(request.indexOf("\r\n"));
    request.clear();
    Reply(socket, request_line.split(' ').value(1));

  }

  static void Reply(QTcpSocket *socket, const QByteArray &path) {

    if (path.startsWith("/noreply")) return;

    QByteArray status = "200 OK";
    QByteArray headers;
    QByteArray data;
    if (path.startsWith("/notfound")) {
      status = "404 Not Found";
      data = "Not found\n";
    }
    else if (path.startsWith("/text")) {
      data = "Hello, this is some text which is not a playlist.\n";
    }
    else if (path.startsWith("/redirect")) {
      status = "302 Found";
      headers = "Location: /moved/to/relative.m3u\r\n";
    }
    else if (path.endsWith("/relative.m3u")) {
      data = "#EXTM3U\n#EXTINF:5,Artist - Title\nMy Songs/01.mp3\n/music/02.mp3\n../03.mp3\nother.m3u\nhttp://example.com/stream.mp3\n";
    }
    else if (path.startsWith("/playlist")) {
      data = "#EXTM3U\nhttp://example.com/stream.mp3\n";
    }
    else if (path.startsWith("/largepls")) {
      // Larger than the data GStreamer's typefind looks at before it gives up, with Latin-1 titles, so it isn't recognised as UTF-8 text.
      data = "[playlist]\n";
      for (int i = 1; i <= kLargePlaylistEntries; ++i) {
        data += "File" + QByteArray::number(i) + "=http://example.com/" + QByteArray(64, 'a') + QByteArray::number(i) + ".mp3\n";
        data += "Title" + QByteArray::number(i) + "=Caf\xe9 " + QByteArray::number(i) + "\n";
      }
      data += "NumberOfEntries=" + QByteArray::number(kLargePlaylistEntries) + "\n";
    }
    else if (path.startsWith("/pls")) {
      // With a Latin-1 title, so it isn't recognised as UTF-8 text.
      data = "[playlist]\nFile1=http://example.com/stream.mp3\nTitle1=Caf\xe9\nNumberOfEntries=1\n";
    }
    else if (path.startsWith("/xml/playlist.xspf")) {
      data = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<playlist version=\"1\" xmlns=\"http://xspf.org/ns/0/\">\n<trackList>\n<track><location>http://example.com/stream.mp3</location><title>Title</title></track>\n</trackList>\n</playlist>\n";
    }
    else if (path.startsWith("/xml/large.xspf")) {
      data = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<playlist version=\"1\" xmlns=\"http://xspf.org/ns/0/\">\n<trackList>\n";
      for (int i = 1; i <= kLargePlaylistEntries; ++i) {
        data += "<track><location>http://example.com/" + QByteArray(64, 'a') + QByteArray::number(i) + ".mp3</location></track>\n";
      }
      data += "</trackList>\n</playlist>\n";
    }
    else if (path.startsWith("/xml/playlist.asx")) {
      data = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<asx version=\"3.0\">\n<entry><title>Title</title><ref href=\"http://example.com/stream.mp3\"/></entry>\n</asx>\n";
    }
    else if (path.startsWith("/xml/playlist.wpl")) {
      data = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<smil>\n<body><seq><media src=\"http://example.com/stream.mp3\"/></seq></body>\n</smil>\n";
    }
    else if (path.startsWith("/xml/other")) {
      data = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<note><to>Someone</to><body>This is not a playlist.</body></note>\n";
    }
    else if (path.startsWith("/audio")) {
      QFile file(u":/audio/strawberry.flac"_s);
      if (file.open(QIODevice::ReadOnly)) data = file.readAll();
    }

    socket->write("HTTP/1.1 " + status + "\r\n" + headers + "Content-Type: text/plain\r\nContent-Length: " + QByteArray::number(data.size()) + "\r\nConnection: close\r\n\r\n" + data);
    socket->disconnectFromHost();

  }

  QList<QPointer<QTcpSocket>> sockets_;
  QHash<QTcpSocket*, QByteArray> requests_;
};

class SongLoaderRemoteTest : public ::testing::Test {
 protected:
  void SetUp() override {
    gst_init(nullptr, nullptr);
    // The remote URLs are loaded with GStreamer, which needs an element for HTTP, and the typefinders, they are in plugins which aren't always installed when building.
    if (!gst_uri_protocol_is_supported(GST_URI_SRC, "http")) {
      GTEST_SKIP() << "There is no GStreamer element for HTTP.";
    }
    GstPluginFeature *typefinder = gst_registry_lookup_feature(gst_registry_get(), "audio/x-flac");
    if (!typefinder) {
      GTEST_SKIP() << "There are no GStreamer typefinders.";
    }
    gst_object_unref(typefinder);
    ASSERT_TRUE(server_.listen(QHostAddress::LocalHost));
  }

  SongLoader::Result Load(const QUrl &url, QStringList &errors, SongList *songs = nullptr, const int timeout = 2000) {
    SongLoader loader(make_shared<UrlHandlers>(), nullptr, nullptr);
    loader.set_timeout(timeout);
    const SongLoader::Result result = loader.Load(url);
    if (result != SongLoader::Result::BlockingLoadRequired) {
      errors = loader.errors();
      return result;
    }
    const SongLoader::Result blocking_result = loader.LoadFilenamesBlocking();
    errors = loader.errors();
    if (songs) *songs = loader.songs();
    return blocking_result;
  }

  FakeHttpServer server_;
};

// Regression test: a remote URL which couldn't be loaded was loaded with success, without songs or errors, so nothing happened, and there was no error.
TEST_F(SongLoaderRemoteTest, NotFoundIsError) {

  QStringList errors;
  EXPECT_EQ(SongLoader::Result::Error, Load(server_.Url(u"/notfound/playlist.m3u?token=secret_token"_s), errors));
  ASSERT_EQ(1, errors.count()) << errors.join(u'\n').toStdString();
  EXPECT_TRUE(errors.first().contains(server_.Url(u"/notfound/playlist.m3u"_s).toString())) << errors.first().toStdString();
  // The query can have credentials.
  EXPECT_FALSE(errors.first().contains(u"secret_token"_s)) << errors.first().toStdString();

}

TEST_F(SongLoaderRemoteTest, TextWhichIsNotPlaylistIsError) {

  QStringList errors;
  EXPECT_EQ(SongLoader::Result::Error, Load(server_.Url(u"/text"_s), errors));
  ASSERT_EQ(1, errors.count()) << errors.join(u'\n').toStdString();
  EXPECT_TRUE(errors.first().contains(u"not a recognised playlist"_s)) << errors.first().toStdString();

}

TEST_F(SongLoaderRemoteTest, EmptyIsError) {

  QStringList errors;
  EXPECT_EQ(SongLoader::Result::Error, Load(server_.Url(u"/empty"_s), errors));
  EXPECT_EQ(1, errors.count()) << errors.join(u'\n').toStdString();

}

TEST_F(SongLoaderRemoteTest, TimeoutIsError) {

  QStringList errors;
  EXPECT_EQ(SongLoader::Result::Error, Load(server_.Url(u"/noreply"_s), errors, nullptr, 300));
  ASSERT_EQ(1, errors.count()) << errors.join(u'\n').toStdString();
  EXPECT_TRUE(errors.first().contains(u"Timed out"_s)) << errors.first().toStdString();

}

// Regression test: the timeout was started before the pipeline was created, so when that failed, a timeout error was added later too.
TEST(SongLoaderTest, UrlWithoutGStreamerSourceDoesNotTimeOut) {

  gst_init(nullptr, nullptr);

  SongLoader loader(make_shared<UrlHandlers>(), nullptr, nullptr);
  loader.set_timeout(50);
  ASSERT_EQ(SongLoader::Result::BlockingLoadRequired, loader.Load(QUrl(u"strawberrytest://example.com/stream"_s)));
  EXPECT_EQ(SongLoader::Result::Error, loader.LoadFilenamesBlocking());
  EXPECT_EQ(1, loader.errors().count()) << loader.errors().join(u'\n').toStdString();

  QTest::qWait(200);
  EXPECT_EQ(1, loader.errors().count()) << loader.errors().join(u'\n').toStdString();

}

TEST_F(SongLoaderRemoteTest, PlaylistIsLoaded) {

  QStringList errors;
  SongList songs;
  EXPECT_EQ(SongLoader::Result::Success, Load(server_.Url(u"/playlist.m3u"_s), errors, &songs));
  EXPECT_TRUE(errors.isEmpty()) << errors.join(u'\n').toStdString();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(QUrl(u"http://example.com/stream.mp3"_s), songs.first().url());

}

// Regression test: the relative entries of a playlist from a web address were loaded as local files in the working directory.
TEST_F(SongLoaderRemoteTest, RelativeEntriesAreRelativeToPlaylistUrl) {

  QStringList errors;
  SongList songs;
  EXPECT_EQ(SongLoader::Result::Success, Load(server_.Url(u"/some/lists/relative.m3u"_s), errors, &songs));
  EXPECT_TRUE(errors.isEmpty()) << errors.join(u'\n').toStdString();
  ASSERT_EQ(5, songs.count());
  EXPECT_EQ(server_.Url(u"/some/lists/My%20Songs/01.mp3"_s), songs[0].url());
  EXPECT_EQ(u"Title"_s, songs[0].title());
  EXPECT_EQ(Song::Source::Stream, songs[0].source());
  EXPECT_EQ(server_.Url(u"/music/02.mp3"_s), songs[1].url());
  EXPECT_EQ(server_.Url(u"/some/03.mp3"_s), songs[2].url());
  EXPECT_EQ(server_.Url(u"/some/lists/other.m3u"_s), songs[3].url());
  EXPECT_EQ(QUrl(u"http://example.com/stream.mp3"_s), songs[4].url());

}

// The entries are relative to the address the server redirected to.
TEST_F(SongLoaderRemoteTest, RelativeEntriesAreRelativeToRedirectedUrl) {

  QStringList errors;
  SongList songs;
  EXPECT_EQ(SongLoader::Result::Success, Load(server_.Url(u"/redirect/list.m3u"_s), errors, &songs));
  EXPECT_TRUE(errors.isEmpty()) << errors.join(u'\n').toStdString();
  ASSERT_EQ(5, songs.count());
  EXPECT_EQ(server_.Url(u"/moved/to/My%20Songs/01.mp3"_s), songs[0].url());

}

// Regression test: the data was captured after the typefind, which doesn't pass on the data when it can't find the type, so a playlist with a type GStreamer can't find timed out.
TEST_F(SongLoaderRemoteTest, PlaylistWithUnknownTypeIsLoaded) {

  QStringList errors;
  SongList songs;
  EXPECT_EQ(SongLoader::Result::Success, Load(server_.Url(u"/pls"_s), errors, &songs));
  EXPECT_TRUE(errors.isEmpty()) << errors.join(u'\n').toStdString();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(QUrl(u"http://example.com/stream.mp3"_s), songs.first().url());

}

// Regression test: GStreamer's typefind gives up on finding the type before the end of a large stream, and stops the stream, so the playlist was loaded with only the data received so far, without the rest of the songs.
TEST_F(SongLoaderRemoteTest, LargePlaylistWithUnknownTypeIsError) {

  QStringList errors;
  SongList songs;
  EXPECT_EQ(SongLoader::Result::Error, Load(server_.Url(u"/largepls"_s), errors, &songs));
  EXPECT_TRUE(songs.isEmpty()) << songs.count();
  ASSERT_EQ(1, errors.count()) << errors.join(u'\n').toStdString();
  EXPECT_TRUE(errors.first().contains(u"type is unknown"_s)) << errors.first().toStdString();

}

// Regression test: a playlist starting with an XML declaration was added as a stream with the URL of the playlist, since GStreamer finds it to be XML, not text.
TEST_F(SongLoaderRemoteTest, XmlPlaylistIsLoaded) {

  const QStringList paths = QStringList() << u"/xml/playlist.xspf"_s << u"/xml/playlist.asx"_s << u"/xml/playlist.wpl"_s;
  for (const QString &path : paths) {
    QStringList errors;
    SongList songs;
    EXPECT_EQ(SongLoader::Result::Success, Load(server_.Url(path), errors, &songs)) << path.toStdString();
    EXPECT_TRUE(errors.isEmpty()) << errors.join(u'\n').toStdString();
    ASSERT_EQ(1, songs.count()) << path.toStdString();
    EXPECT_EQ(QUrl(u"http://example.com/stream.mp3"_s), songs.first().url()) << path.toStdString();
  }

}

// All the data is received before the playlist is parsed.
TEST_F(SongLoaderRemoteTest, LargeXmlPlaylistIsLoaded) {

  QStringList errors;
  SongList songs;
  EXPECT_EQ(SongLoader::Result::Success, Load(server_.Url(u"/xml/large.xspf"_s), errors, &songs));
  EXPECT_TRUE(errors.isEmpty()) << errors.join(u'\n').toStdString();
  EXPECT_EQ(kLargePlaylistEntries, songs.count());

}

// Like other text which is not a playlist, it can't be played.
TEST_F(SongLoaderRemoteTest, XmlWhichIsNotPlaylistIsError) {

  QStringList errors;
  SongList songs;
  EXPECT_EQ(SongLoader::Result::Error, Load(server_.Url(u"/xml/other"_s), errors, &songs));
  EXPECT_TRUE(songs.isEmpty()) << songs.count();
  ASSERT_EQ(1, errors.count()) << errors.join(u'\n').toStdString();
  EXPECT_TRUE(errors.first().contains(u"not a recognised playlist"_s)) << errors.first().toStdString();

}

// Audio is added as a stream.
TEST_F(SongLoaderRemoteTest, AudioIsLoadedAsStream) {

  QStringList errors;
  SongList songs;
  const QUrl url = server_.Url(u"/audio.flac"_s);
  EXPECT_EQ(SongLoader::Result::Success, Load(url, errors, &songs));
  EXPECT_TRUE(errors.isEmpty()) << errors.join(u'\n').toStdString();
  ASSERT_EQ(1, songs.count());
  EXPECT_EQ(url, songs.first().url());

}

// Regression test: a remote URL was only finished, or timed out, by the event loop of the thread of the loader, so when exiting while it was loading, the thread waited forever.
TEST_F(SongLoaderRemoteTest, StopFinishesLoadingWithoutEventLoop) {

  SongLoader loader(make_shared<UrlHandlers>(), nullptr, nullptr);
  ASSERT_EQ(SongLoader::Result::BlockingLoadRequired, loader.Load(server_.Url(u"/noreply"_s)));

  QSignalSpy spy_new_connection(&server_, &QTcpServer::newConnection);
  QThreadPool threadpool;
  QFuture<SongLoader::Result> future = QtConcurrent::run(&threadpool, [&loader]() { return loader.LoadFilenamesBlocking(); });
  EXPECT_TRUE(spy_new_connection.wait(5000));

  // No events are processed in this thread while waiting.
  loader.Stop();
  EXPECT_TRUE(threadpool.waitForDone(2000));

  // Let the load time out if it wasn't stopped, since it uses the loader.
  ASSERT_TRUE(QTest::qWaitFor([&future]() { return future.isFinished(); }, 10000));
  EXPECT_EQ(SongLoader::Result::Error, future.result());
  EXPECT_TRUE(loader.errors().isEmpty()) << loader.errors().join(u'\n').toStdString();

}

// Regression test: the files were still read when the songs were not needed anymore.
TEST(SongLoaderTest, StoppedLoaderDoesNotReadFiles) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString media_filename = temp_dir.filePath(u"song.flac"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, media_filename));

  SharedPtr<Database> database = make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> collection_backend = make_shared<CollectionBackend>();
  collection_backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  const SharedPtr<TaggerClient> tagger_client = make_shared<TaggerClient>();

  // Stopped between loading the filename and the metadata.
  for (const bool stop : {false, true}) {
    SCOPED_TRACE(stop);
    SongLoader loader(make_shared<UrlHandlers>(), collection_backend, tagger_client);
    ASSERT_EQ(SongLoader::Result::BlockingLoadRequired, loader.Load(QUrl::fromLocalFile(media_filename)));
    ASSERT_EQ(SongLoader::Result::Success, loader.LoadFilenamesBlocking());
    if (stop) loader.Stop();
    loader.LoadMetadataBlocking();
    ASSERT_EQ(1, loader.songs().count());
    EXPECT_EQ(!stop, loader.songs().first().init_from_file());
  }

  // Parsers read the files while the playlist is loaded.
  for (const bool stop : {false, true}) {
    SCOPED_TRACE(stop);
    M3UParser parser(tagger_client, collection_backend);
    if (stop) parser.Stop();
    QByteArray data("#EXTM3U\nsong.flac\n");
    QBuffer buffer(&data);
    ASSERT_TRUE(buffer.open(QIODevice::ReadOnly));
    const SongList songs = parser.Load(&buffer, QString(), QDir(temp_dir.path())).songs;
    EXPECT_EQ(!stop, !songs.isEmpty() && songs.first().init_from_file());
  }

  // Nothing is loaded when it's stopped before loading.
  SongLoader loader(make_shared<UrlHandlers>(), collection_backend, tagger_client);
  ASSERT_EQ(SongLoader::Result::BlockingLoadRequired, loader.Load(QUrl::fromLocalFile(temp_dir.path())));
  loader.Stop();
  EXPECT_EQ(SongLoader::Result::Error, loader.LoadFilenamesBlocking());
  EXPECT_TRUE(loader.songs().isEmpty());

}

}  // namespace
