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

#include <initializer_list>
#include <memory>
#include <utility>
#include <vector>

#include <QtGlobal>
#include <QBuffer>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QList>
#include <QString>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>

#include "constants/playlistsettings.h"
#include "core/song.h"
#include "includes/shared_ptr.h"
#include "playlistparsers/asxiniparser.h"
#include "playlistparsers/m3uparser.h"
#include "playlistparsers/parserbase.h"
#include "playlistparsers/plsparser.h"
#include "playlistparsers/wplparser.h"
#include "playlistparsers/xspfparser.h"
#include "tagger/taggerclient.h"

using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static

namespace {

// Gives access to the protected functions.
class TestParser : public M3UParser {
 public:
  using M3UParser::M3UParser;
  using ParserBase::AbsoluteFilename;
  using ParserBase::ResolveLocation;
};

class ParserBaseTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(tmp_.isValid());

    tagger_client_ = new TaggerClient();
    tagger_client_thread_ = new QThread();
    tagger_client_->moveToThread(tagger_client_thread_);
    // The client has to be deleted by its own thread, which only happens as the thread finishes.
    QObject::connect(tagger_client_thread_, &QThread::finished, tagger_client_, &QObject::deleteLater);
    tagger_client_thread_->start();

    const SharedPtr<TaggerClient> tagger_client(tagger_client_, [](TaggerClient *client) { Q_UNUSED(client) });
    parsers_.push_back(std::make_unique<M3UParser>(tagger_client, nullptr));
    parsers_.push_back(std::make_unique<PLSParser>(tagger_client, nullptr));
    parsers_.push_back(std::make_unique<WplParser>(tagger_client, nullptr));
    parsers_.push_back(std::make_unique<AsxIniParser>(tagger_client, nullptr));
    parsers_.push_back(std::make_unique<XSPFParser>(tagger_client, nullptr));
  }

  void TearDown() override {
    parsers_.clear();
    if (!tagger_client_thread_) return;
    tagger_client_thread_->exit();
    EXPECT_TRUE(tagger_client_thread_->wait(5000));
    delete tagger_client_thread_;
  }

  // Adds a song in a folder of the playlist directory, and returns its path.
  QString AddSong(const QString &folder, const QString &filename) const {
    TemporaryResource audio(u":/audio/strawberry.mp3"_s);
    const QString path = tmp_.filePath(folder + u'/' + filename);
    if (!QDir(tmp_.path()).mkpath(folder) || !QFile::copy(audio.fileName(), path)) return QString();
    return path;
  }

  QByteArray Save(const ParserBase *parser, const QUrl &url) const {
    Song song(Song::Source::LocalFile);
    song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
    song.set_url(url);
    QByteArray data;
    QBuffer buffer(&data);
    if (!buffer.open(QIODevice::WriteOnly)) return QByteArray();
    parser->Save(u"Playlist"_s, SongList() << song, &buffer, QDir(tmp_.path()), PlaylistSettings::PathType::Relative);
    return data;
  }

  SongList Load(const ParserBase *parser, QByteArray data) const {
    QBuffer buffer(&data);
    if (!buffer.open(QIODevice::ReadOnly)) return SongList();
    return parser->Load(&buffer, QString(), QDir(tmp_.path()), false).songs;
  }

  QTemporaryDir tmp_;
  QThread *tagger_client_thread_ = nullptr;
  TaggerClient *tagger_client_ = nullptr;
  // All parsers which can save relative paths.
  std::vector<std::unique_ptr<ParserBase>> parsers_;
};

#ifndef Q_OS_WIN

// Regression test: a relative path starting like a URL, because of a colon in the name of the folder, was saved as it is, and loaded as a URL.
TEST_F(ParserBaseTest, RelativePathWithColonIsLoadedBack) {

  const QString path = AddSong(u"Tron: Legacy"_s, u"01.mp3"_s);
  ASSERT_FALSE(path.isEmpty());

  for (const std::unique_ptr<ParserBase> &parser : parsers_) {
    SCOPED_TRACE(parser->name().toStdString());
    const QByteArray data = Save(parser.get(), QUrl::fromLocalFile(path));
    EXPECT_TRUE(data.contains("./Tron")) << data.constData();
    const SongList songs = Load(parser.get(), data);
    ASSERT_EQ(1, songs.size());
    EXPECT_EQ(QUrl::fromLocalFile(path), songs[0].url());
  }

}

// The path in front is also used when the file is missing, so the path is kept.
TEST_F(ParserBaseTest, RelativePathWithColonOfMissingFileIsKept) {

  const QUrl url = QUrl::fromLocalFile(tmp_.filePath(u"Tron: Legacy/01.mp3"_s));

  const M3UParser m3u_parser(nullptr, nullptr);
  const PLSParser pls_parser(nullptr, nullptr);
  for (const ParserBase *parser : std::initializer_list<const ParserBase*>{&m3u_parser, &pls_parser}) {
    SCOPED_TRACE(parser->name().toStdString());
    const SongList songs = Load(parser, Save(parser, url));
    ASSERT_EQ(1, songs.size());
    EXPECT_EQ(url, songs[0].url());
  }

}

// Playlists saved before, or by other programs, don't have a path in front.
TEST_F(ParserBaseTest, RelativePathWithColonWithoutPathInFrontIsLoaded) {

  const QString path = AddSong(u"Tron: Legacy"_s, u"01.mp3"_s);
  ASSERT_FALSE(path.isEmpty());

  for (const std::unique_ptr<ParserBase> &parser : parsers_) {
    SCOPED_TRACE(parser->name().toStdString());
    QByteArray data = Save(parser.get(), QUrl::fromLocalFile(path));
    data.replace("./Tron", "Tron").replace("%3A", ":").replace("%20", " ");
    ASSERT_TRUE(data.contains("Tron: Legacy/01.mp3")) << data.constData();
    ASSERT_FALSE(data.contains("./Tron")) << data.constData();
    const SongList songs = Load(parser.get(), data);
    ASSERT_EQ(1, songs.size());
    EXPECT_EQ(QUrl::fromLocalFile(path), songs[0].url());
  }

}

TEST_F(ParserBaseTest, NestedPlaylistWithColonIsExpanded) {

  const QString path = AddSong(u"Tron: Legacy"_s, u"01.mp3"_s);
  ASSERT_FALSE(path.isEmpty());
  QFile nested(tmp_.filePath(u"Tron: Legacy/all.m3u"_s));
  ASSERT_TRUE(nested.open(QIODevice::WriteOnly));
  nested.write("01.mp3\n");
  nested.close();

  const SongList songs = Load(parsers_.front().get(), "#EXTM3U\nTron: Legacy/all.m3u\n");
  ASSERT_EQ(1, songs.size());
  EXPECT_EQ(QUrl::fromLocalFile(path), songs[0].url());

}

#endif  // Q_OS_WIN

TEST_F(ParserBaseTest, AbsoluteFilename) {

#ifdef Q_OS_WIN
  const QDir dir(u"X:/Playlists"_s);
  EXPECT_EQ(u"X:/Playlists/Album/01.mp3"_s, TestParser::AbsoluteFilename(u"Album/01.mp3"_s, dir));
  EXPECT_EQ(u"Y:/Music/01.mp3"_s, TestParser::AbsoluteFilename(u"Y:/Music/01.mp3"_s, dir));
  EXPECT_EQ(u"//server/share/01.mp3"_s, TestParser::AbsoluteFilename(u"//server/share/01.mp3"_s, dir));
  // Regression test: a path without a drive was used on the current drive of the application, instead of the drive of the playlist.
  EXPECT_EQ(u"X:/Music/01.mp3"_s, TestParser::AbsoluteFilename(u"/Music/01.mp3"_s, dir));
  EXPECT_EQ(u"X:/Music/01.mp3"_s, TestParser::AbsoluteFilename(u"\\Music\\01.mp3"_s, dir));
  EXPECT_EQ(u"//server/share/Music/01.mp3"_s, TestParser::AbsoluteFilename(u"\\Music\\01.mp3"_s, QDir(u"//server/share/Playlists/Rock"_s)));
  // Regression test: the path was empty when the directory had no drive either.
  EXPECT_EQ(u"/Music/01.mp3"_s, TestParser::AbsoluteFilename(u"/Music/01.mp3"_s, QDir(u"/Playlists"_s)));
#else
  const QDir dir(u"/playlists"_s);
  EXPECT_EQ(u"/playlists/Album/01.mp3"_s, TestParser::AbsoluteFilename(u"Album/01.mp3"_s, dir));
  EXPECT_EQ(u"/music/01.mp3"_s, TestParser::AbsoluteFilename(u"/music/01.mp3"_s, dir));
  // A backslash is an ordinary character in a file name.
  EXPECT_EQ(u"/playlists/\\01.mp3"_s, TestParser::AbsoluteFilename(u"\\01.mp3"_s, dir));
#endif

}

#ifdef Q_OS_WIN
// Regression test: the song was not found when the playlist was on another drive than the current drive.
TEST_F(ParserBaseTest, PathWithoutDriveIsLoadedFromDriveOfPlaylist) {

  const QString path = AddSong(u"Album"_s, u"01.mp3"_s);
  ASSERT_FALSE(path.isEmpty());
  const QString absolute_path = QFileInfo(path).absoluteFilePath();
  ASSERT_EQ(u':', absolute_path.at(1));
  const QString path_without_drive = QDir::toNativeSeparators(absolute_path.mid(2));

  for (const std::unique_ptr<ParserBase> &parser : parsers_) {
    SCOPED_TRACE(parser->name().toStdString());
    QByteArray data = Save(parser.get(), QUrl::fromLocalFile(path));
    ASSERT_TRUE(data.contains("Album/01.mp3")) << data.constData();
    data.replace("Album/01.mp3", path_without_drive.toUtf8());
    const SongList songs = Load(parser.get(), data);
    ASSERT_EQ(1, songs.size());
    EXPECT_EQ(QUrl::fromLocalFile(absolute_path), songs[0].url());
  }

}
#endif

TEST_F(ParserBaseTest, ResolveLocation) {

  TestParser parser(nullptr, nullptr);
  EXPECT_EQ(u"Album/01.mp3"_s, parser.ResolveLocation(u"Album/01.mp3"_s));

  parser.set_base_url(QUrl(u"https://user:pass@example.com/lists/rock.m3u?id=1"_s));
  const QList<std::pair<QString, QString>> locations = {
      {u"Album/01.mp3"_s, u"https://user:pass@example.com/lists/Album/01.mp3"_s},
      {u"../01.mp3"_s, u"https://user:pass@example.com/01.mp3"_s},
      {u"/01.mp3"_s, u"https://user:pass@example.com/01.mp3"_s},
      {u"//cdn.example.com/01.mp3"_s, u"https://cdn.example.com/01.mp3"_s},
      {u"?id=2"_s, u"https://user:pass@example.com/lists/rock.m3u?id=2"_s},
      {u"01.mp3?id=2"_s, u"https://user:pass@example.com/lists/01.mp3?id=2"_s},
      {u"01: Song.mp3"_s, u"https://user:pass@example.com/lists/01:%20Song.mp3"_s},
      {u"100%25 %231.mp3"_s, u"https://user:pass@example.com/lists/100%25%20%231.mp3"_s},
      {u"100% #1.mp3"_s, u"https://user:pass@example.com/lists/100%25%20%231.mp3"_s},
      // These are not relative.
      {u"http://example.com/01.mp3"_s, u"http://example.com/01.mp3"_s},
      {u"file:///music/01.mp3"_s, u"file:///music/01.mp3"_s},
      {u"C:\\Music\\01.mp3"_s, u"C:\\Music\\01.mp3"_s},
      {u"\\\\server\\share\\01.mp3"_s, u"\\\\server\\share\\01.mp3"_s},
      {QString(), QString()},
  };
  for (const std::pair<QString, QString> &location : locations) {
    EXPECT_EQ(location.second, parser.ResolveLocation(location.first));
  }

}

TEST_F(ParserBaseTest, RelativePathsAreRelativeToBaseUrl) {

  const QUrl local_url = QUrl::fromLocalFile(tmp_.filePath(u"Album/100% #1.mp3"_s));
  for (const std::unique_ptr<ParserBase> &parser : parsers_) {
    SCOPED_TRACE(parser->name().toStdString());
    const QByteArray data = Save(parser.get(), local_url);
    parser->set_base_url(QUrl(u"https://example.com/lists/rock"_s));
    const SongList songs = Load(parser.get(), data);
    ASSERT_EQ(1, songs.size());
    EXPECT_EQ(QUrl(u"https://example.com/lists/Album/100%25%20%231.mp3"_s), songs[0].url());
    EXPECT_EQ(Song::Source::Stream, songs[0].source());
  }

}

TEST_F(ParserBaseTest, RelativeXspfImageIsRelativeToBaseUrl) {

  XSPFParser parser(nullptr, nullptr);
  parser.set_base_url(QUrl(u"https://example.com/lists/rock.xspf"_s));
  const SongList songs = Load(&parser, "<playlist version=\"1\" xmlns=\"http://xspf.org/ns/0/\"><trackList><track><location>01.mp3</location><image>My%20Cover.jpg</image></track></trackList></playlist>");
  ASSERT_EQ(1, songs.size());
  EXPECT_EQ(QUrl(u"https://example.com/lists/01.mp3"_s), songs[0].url());
  EXPECT_EQ(QUrl(u"https://example.com/lists/My%20Cover.jpg"_s), songs[0].art_manual());

}

TEST_F(ParserBaseTest, UrlsAndOtherRelativePathsAreNotChanged) {

  const QString path = AddSong(u"Album"_s, u"01.mp3"_s);
  ASSERT_FALSE(path.isEmpty());

  for (const std::unique_ptr<ParserBase> &parser : parsers_) {
    SCOPED_TRACE(parser->name().toStdString());

    const QByteArray data = Save(parser.get(), QUrl::fromLocalFile(path));
    EXPECT_TRUE(data.contains("Album/01.mp3")) << data.constData();
    EXPECT_FALSE(data.contains("./Album")) << data.constData();

    for (const QUrl &url : {QUrl(u"https://example.com/stream.mp3"_s), QUrl(u"spotify:track:4uLU6hMCjMI75M1A2tKUQC"_s)}) {
      const SongList songs = Load(parser.get(), Save(parser.get(), url));
      ASSERT_EQ(1, songs.size());
      EXPECT_EQ(url, songs[0].url());
    }
  }

}

// Regression test: a URL of a streaming service with a song ID which is a number was loaded as a web address, like "http://subsonic:1234/", since the ID was read as a port.
TEST_F(ParserBaseTest, StreamingServiceUrlWithNumberIdIsNotChanged) {

  for (const std::unique_ptr<ParserBase> &parser : parsers_) {
    SCOPED_TRACE(parser->name().toStdString());
    for (const QUrl &url : {QUrl(u"subsonic:1234"_s), QUrl(u"tidal:1234"_s), QUrl(u"qobuz:1234"_s), QUrl(u"https://open.spotify.com/track/4uLU6hMCjMI75M1A2tKUQC"_s)}) {
      SCOPED_TRACE(url.toString().toStdString());
      const SongList songs = Load(parser.get(), Save(parser.get(), url));
      ASSERT_EQ(1, songs.size());
      if (url.scheme() == "https"_L1) {
        // A Spotify web address is still turned into a Spotify URL.
        EXPECT_EQ(QUrl(u"spotify:track:4uLU6hMCjMI75M1A2tKUQC"_s), songs[0].url());
      }
      else {
        EXPECT_EQ(url, songs[0].url());
      }
    }
  }

}

}  // namespace
