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

#include "gtest_include.h"
#include "test_utils.h"

#include <QtGlobal>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>

#include "core/song.h"
#include "core/memorydatabase.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "constants/playlistsettings.h"
#include "constants/timeconstants.h"
#include "includes/shared_ptr.h"
#include "playlistparsers/plsparser.h"
#include "playlistparsers/parserbase.h"
#include "tagger/taggerclient.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

// clazy:excludeall=non-pod-global-static

namespace {

// Writes raw data to a file.
bool WriteFile(const QString &path, const QByteArray &data) {
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly)) return false;
  return f.write(data) == data.length();
}

class PLSParserTest : public ::testing::Test {
 protected:
  ~PLSParserTest() override {
    tagger_client_thread_->exit();
    tagger_client_thread_->wait(5000);
    tagger_client_->deleteLater();
    tagger_client_thread_->deleteLater();
  }

  void SetUp() override {
    tagger_client_ = new TaggerClient();
    tagger_client_thread_ = new QThread();
    tagger_client_->moveToThread(tagger_client_thread_);
    tagger_client_thread_->start();
  }

  // Constructs a parser with the test TaggerClient and no collection backend.
  // The shared_ptr uses a no-op deleter because tagger_client_ lifetime is managed by the fixture (deleteLater in the destructor).
  PLSParser MakeParser() const {
    return PLSParser(SharedPtr<TaggerClient>(tagger_client_, [](TaggerClient *tagger_client) { Q_UNUSED(tagger_client) }), nullptr);
  }

  // Loads a playlist file via PLSParser::Load, mirroring the real SongLoader call site.
  static ParserBase::LoadResult Load(PLSParser &parser, const QString &playlist_path) {
    QFile file(playlist_path);
    if (!file.open(QIODevice::ReadOnly)) return ParserBase::LoadResult();
    return parser.Load(&file, playlist_path, QFileInfo(playlist_path).dir(), /*collection_lookup=*/false);
  }

  QThread *tagger_client_thread_ = nullptr;
  TaggerClient *tagger_client_ = nullptr;
};

// PLSParser loads the entries in order with their titles and lengths.
TEST_F(PLSParserTest, LoadsEntriesWithTitleAndLength) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  TemporaryResource leaf1(u":/audio/strawberry.mp3"_s);
  TemporaryResource leaf2(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf1.fileName()));
  ASSERT_TRUE(QFile::exists(leaf2.fileName()));

  const QString playlist = tmp.filePath(u"playlist.pls"_s);
  ASSERT_TRUE(WriteFile(playlist, u"[playlist]\r\nFile1=%1\r\nTitle1=First\r\nLength1=180\r\nFile2=%2\r\nTitle2=Second\r\nLength2=240\r\nNumberOfEntries=2\r\nVersion=2\r\n"_s.arg(leaf1.fileName(), leaf2.fileName()).toUtf8()));

  PLSParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, playlist);
  ASSERT_EQ(result.songs.size(), 2);
  EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(leaf1.fileName()));
  EXPECT_EQ(result.songs[0].title(), u"First"_s);
  EXPECT_EQ(result.songs[0].length_nanosec(), 180 * kNsecPerSec);
  EXPECT_EQ(result.songs[1].url(), QUrl::fromLocalFile(leaf2.fileName()));
  EXPECT_EQ(result.songs[1].title(), u"Second"_s);
  EXPECT_EQ(result.songs[1].length_nanosec(), 240 * kNsecPerSec);
}

// Regression test: the title and the length in whole seconds were also set on songs found in the collection, which moved the end of a CUE track, so the end of the track was not played, and the next track was not played gapless.
TEST_F(PLSParserTest, CollectionSongKeepsItsMetadata) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const QString filename = tmp.filePath(u"album.flac"_s);
  const QString cue_filename = tmp.filePath(u"album.cue"_s);

  SharedPtr<Database> database = make_shared<MemoryDatabase>(nullptr);
  SharedPtr<CollectionBackend> collection_backend = make_shared<CollectionBackend>();
  collection_backend->Init(database, nullptr, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
  collection_backend->AddDirectory(tmp.path());

  // The second track of a CUE sheet, the CUE sheet has the boundaries in frames of 1/75 seconds.
  constexpr qint64 beginning_nanosec = 60 * kNsecPerSec + 500 * kNsecPerMsec;
  constexpr qint64 end_nanosec = 125 * kNsecPerSec + 250 * kNsecPerMsec;
  Song collection_song(Song::Source::Collection);
  collection_song.Init(u"Title 2"_s, u"Artist"_s, u"Album"_s, beginning_nanosec, end_nanosec);
  collection_song.set_directory_id(1);
  collection_song.set_url(QUrl::fromLocalFile(filename));
  collection_song.set_cue_path(cue_filename);
  collection_song.set_track(2);
  collection_song.set_filetype(Song::FileType::FLAC);
  collection_song.set_mtime(1);
  collection_song.set_ctime(1);
  collection_backend->AddOrUpdateSongs(SongList() << collection_song);

  // The playlist saved by PLSParser::Save(), with the length in whole seconds.
  const QString playlist = tmp.filePath(u"playlist.pls"_s);
  ASSERT_TRUE(WriteFile(playlist, u"[playlist]\nVersion=2\nNumberOfEntries=1\nTrack1=2\nFile1=%1\nTitle1=Other title\nLength1=64\n"_s.arg(filename).toUtf8()));

  PLSParser parser(SharedPtr<TaggerClient>(tagger_client_, [](TaggerClient *tagger_client) { Q_UNUSED(tagger_client) }), collection_backend);
  QFile file(playlist);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  const ParserBase::LoadResult result = parser.Load(&file, playlist, QFileInfo(playlist).dir(), true);

  ASSERT_EQ(1, result.songs.size());
  const Song &song = result.songs.first();
  EXPECT_EQ(Song::Source::Collection, song.source());
  EXPECT_TRUE(song.has_cue());
  EXPECT_EQ(u"Title 2"_s, song.title());
  EXPECT_EQ(beginning_nanosec, song.beginning_nanosec());
  EXPECT_EQ(end_nanosec, song.end_nanosec());

}

// Title and length lines without a file line are not songs, they used to be returned as songs without a URL.
TEST_F(PLSParserTest, EntriesWithoutFileAreSkipped) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  TemporaryResource leaf(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf.fileName()));

  const QString playlist = tmp.filePath(u"playlist.pls"_s);
  ASSERT_TRUE(WriteFile(playlist, u"[playlist]\r\nFile1=%1\r\nTitle1=First\r\nTitle2=Second\r\nLength2=240\r\nLength3=120\r\nNumberOfEntries=3\r\nVersion=2\r\n"_s.arg(leaf.fileName()).toUtf8()));

  PLSParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, playlist);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(leaf.fileName()));
  EXPECT_EQ(result.songs[0].title(), u"First"_s);
}

// PLS playlists that are not in UTF-8 are decoded with the detected encoding, here Cyrillic text in windows-1251.
TEST_F(PLSParserTest, Windows1251TitleIsDecoded) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  TemporaryResource leaf(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf.fileName()));

  // Title1=Гражданская Оборона - Мы идём
  const QString playlist = tmp.filePath(u"playlist.pls"_s);
  ASSERT_TRUE(WriteFile(playlist, QByteArray("[playlist]\r\nFile1=") + leaf.fileName().toUtf8() + QByteArray("\r\nTitle1=\xc3\xf0\xe0\xe6\xe4\xe0\xed\xf1\xea\xe0\xff \xce\xe1\xee\xf0\xee\xed\xe0 - \xcc\xfb \xe8\xe4\xb8\xec\r\nLength1=180\r\nNumberOfEntries=1\r\n")));

  PLSParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, playlist);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(result.songs[0].title(), u"Гражданская Оборона - Мы идём"_s);
}

// Saves the songs to a PLS playlist.
bool Save(const PLSParser &parser, const QString &playlist_path, const SongList &songs, const PlaylistSettings::PathType path_type = PlaylistSettings::PathType::Absolute) {

  QFile file(playlist_path);
  if (!file.open(QIODevice::WriteOnly)) return false;
  parser.Save(u"Test"_s, songs, &file, QFileInfo(playlist_path).dir(), path_type);
  file.close();
  return true;

}

// Regression test: a line break in the title ended the line, so only the first line of the title was loaded.
TEST_F(PLSParserTest, LineBreakInTitleIsSavedOnOneLine) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  TemporaryResource leaf(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf.fileName()));

  Song song(Song::Source::LocalFile);
  song.set_url(QUrl::fromLocalFile(leaf.fileName()));
  song.set_title(u"First\r\nSecond\rThird\nFourth"_s);

  PLSParser parser = MakeParser();
  const QString playlist_path = tmp.filePath(u"playlist.pls"_s);
  ASSERT_TRUE(Save(parser, playlist_path, SongList() << song));
  const ParserBase::LoadResult result = Load(parser, playlist_path);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(leaf.fileName()));
  EXPECT_EQ(result.songs[0].title(), u"First Second Third Fourth"_s);

}

#ifndef Q_OS_WIN32
// Regression test: a file name with a line break was saved on two lines, so the song couldn't be found, the URL is percent encoded instead.
TEST_F(PLSParserTest, FileNameWithLineBreakIsSavedOnOneLine) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const QString song_path = tmp.filePath(u"First\nSecond.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, song_path));
  ASSERT_TRUE(QFile::setPermissions(song_path, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  Song song(Song::Source::LocalFile);
  song.set_url(QUrl::fromLocalFile(song_path));
  song.set_title(u"Title"_s);

  PLSParser parser = MakeParser();
  for (const PlaylistSettings::PathType path_type : {PlaylistSettings::PathType::Absolute, PlaylistSettings::PathType::Relative}) {
    const QString playlist_path = tmp.filePath(u"playlist.pls"_s);
    ASSERT_TRUE(Save(parser, playlist_path, SongList() << song, path_type));
    const ParserBase::LoadResult result = Load(parser, playlist_path);
    ASSERT_EQ(result.songs.size(), 1);
    EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(song_path));
  }

}

// A relative file name with a line break is kept relative, so the playlist still works when the directory is moved.
TEST_F(PLSParserTest, RelativeFileNameWithLineBreakIsKeptRelative) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  ASSERT_TRUE(QDir(tmp.path()).mkdir(u"before"_s));
  const QString song_path = tmp.filePath(u"before/First\nSecond.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, song_path));
  ASSERT_TRUE(QFile::setPermissions(song_path, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));

  Song song(Song::Source::LocalFile);
  song.set_url(QUrl::fromLocalFile(song_path));
  song.set_title(u"Title"_s);

  PLSParser parser = MakeParser();
  ASSERT_TRUE(Save(parser, tmp.filePath(u"before/playlist.pls"_s), SongList() << song, PlaylistSettings::PathType::Relative));
  ASSERT_TRUE(QDir(tmp.path()).rename(u"before"_s, u"after"_s));

  const ParserBase::LoadResult result = Load(parser, tmp.filePath(u"after/playlist.pls"_s));
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(tmp.filePath(u"after/First\nSecond.mp3"_s)));

}
#endif

// Regression test: a file which doesn't exist was returned as a song without a URL, so it could never be played, also not when the file was back.
TEST_F(PLSParserTest, MissingFilesKeepTheirPath) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  TemporaryResource leaf(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf.fileName()));

  const QString missing = tmp.filePath(u"missing.flac"_s);
  const QUrl missing_url = QUrl::fromLocalFile(tmp.filePath(u"missing url.flac"_s));
  const QString playlist = tmp.filePath(u"playlist.pls"_s);
  ASSERT_TRUE(WriteFile(playlist, u"[playlist]\nFile1=%1\nTitle1=First\nLength1=180\nFile2=relative.flac\nFile3=unknownscheme:something\nFile4=%2\nFile5=%3\nNumberOfEntries=5\nVersion=2\n"_s.arg(missing, QString::fromLatin1(missing_url.toEncoded()), leaf.fileName()).toUtf8()));

  PLSParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, playlist);
  // The URL with the unknown scheme is not a file, so it's skipped.
  ASSERT_EQ(result.songs.size(), 4);
  EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(missing));
  EXPECT_EQ(result.songs[0].title(), u"First"_s);
  EXPECT_EQ(result.songs[0].length_nanosec(), 180 * kNsecPerSec);
  EXPECT_EQ(result.songs[1].url(), QUrl::fromLocalFile(tmp.filePath(u"relative.flac"_s)));
  EXPECT_EQ(result.songs[1].title(), u"relative.flac"_s);
  EXPECT_EQ(result.songs[2].url(), missing_url);
  for (int i = 0; i < 3; ++i) {
    EXPECT_TRUE(result.songs[i].is_valid());
    EXPECT_EQ(result.songs[i].source(), Song::Source::LocalFile);
    // The tags are read when the file is back.
    EXPECT_FALSE(result.songs[i].init_from_file());
  }
  EXPECT_EQ(result.songs[3].url(), QUrl::fromLocalFile(leaf.fileName()));
  EXPECT_TRUE(result.songs[3].init_from_file());

}

}  // namespace
