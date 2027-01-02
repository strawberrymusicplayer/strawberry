/*
 * Strawberry Music Player
 * Copyright 2024, Octavio Calleya Garcia <ogarcia.extern@autofleetcontrol.de>
 * Copyright 2024-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <algorithm>
#include <utility>

#include "gtest_include.h"
#include "gmock_include.h"
#include "test_utils.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QString>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>

#include "core/song.h"
#include "constants/timeconstants.h"
#include "includes/shared_ptr.h"
#include "playlistparsers/m3uparser.h"
#include "playlistparsers/parserbase.h"
#include "playlistparsers/playlistparser.h"
#include "tagger/taggerclient.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static

namespace {

// Writes text content to a file.
bool WriteFile(const QString &path, const QString &content) {
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
  f.write(content.toUtf8());
  return true;
}

class M3UParserTest : public ::testing::Test {
 protected:
  ~M3UParserTest() override {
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
  M3UParser MakeParser() const {
    return M3UParser(SharedPtr<TaggerClient>(tagger_client_, [](TaggerClient *) {}), nullptr);
  }

  // Loads a parent playlist file via M3UParser::Load, mirroring the real SongLoader call site.
  static ParserBase::LoadResult Load(M3UParser &parser, const QString &playlist_path) {
    QFile file(playlist_path);
    if (!file.open(QIODevice::ReadOnly)) return ParserBase::LoadResult();
    return parser.Load(&file, playlist_path, QFileInfo(playlist_path).dir(), /*collection_lookup=*/false);
  }

  QThread *tagger_client_thread_ = nullptr;
  TaggerClient *tagger_client_ = nullptr;
};

// M3UParser returns all resolved audio tracks from every referenced child playlist.
TEST_F(M3UParserTest, NestedExpansionLoadsAllChildTracks) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  // Two real leaf audio files.
  TemporaryResource leaf1(u":/audio/strawberry.mp3"_s);
  TemporaryResource leaf2(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf1.fileName()));
  ASSERT_TRUE(QFile::exists(leaf2.fileName()));

  // child_a.m3u -> leaf1
  const QString child_a = tmp.filePath(u"child_a.m3u"_s);
  ASSERT_TRUE(WriteFile(child_a, leaf1.fileName() + u'\n'));

  // child_b.m3u -> leaf2
  const QString child_b = tmp.filePath(u"child_b.m3u"_s);
  ASSERT_TRUE(WriteFile(child_b, leaf2.fileName() + u'\n'));

  // parent.m3u -> child_a, child_b
  const QString parent = tmp.filePath(u"parent.m3u"_s);
  ASSERT_TRUE(WriteFile(parent, u"child_a.m3u\nchild_b.m3u\n"_s));

  M3UParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, parent);
  EXPECT_EQ(result.songs.size(), 2);
}

// M3UParser preserves top-to-bottom source order when mixing direct audio entries with nested playlist references.
TEST_F(M3UParserTest, MixedAudioAndReferencesPreservesOrder) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  TemporaryResource leaf_direct(u":/audio/strawberry.mp3"_s);
  TemporaryResource leaf_nested(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf_direct.fileName()));
  ASSERT_TRUE(QFile::exists(leaf_nested.fileName()));

  // child.m3u -> leaf_nested
  const QString child = tmp.filePath(u"child.m3u"_s);
  ASSERT_TRUE(WriteFile(child, leaf_nested.fileName() + u'\n'));

  // parent.m3u: direct track first, then nested reference
  const QString parent = tmp.filePath(u"parent.m3u"_s);
  ASSERT_TRUE(WriteFile(parent, leaf_direct.fileName() + u"\nchild.m3u\n"_s));

  M3UParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, parent);
  ASSERT_EQ(result.songs.size(), 2);
  // The direct track comes first; the nested track comes second.
  EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(leaf_direct.fileName()));
  EXPECT_EQ(result.songs[1].url(), QUrl::fromLocalFile(leaf_nested.fileName()));
}

// M3UParser resolves a child playlist's relative entries against the child's own directory, not the parent's.
TEST_F(M3UParserTest, PerFileResolutionUsesChildDirectory) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  // Layout:
  //   tmp/parent/parent.m3u  -> ../child/child.m3u
  //   tmp/child/child.m3u    -> leaf.mp3  (relative, same dir as child.m3u)
  //   tmp/child/leaf.mp3     (real audio)

  const QString parent_dir_path = tmp.filePath(u"parent"_s);
  const QString child_dir_path = tmp.filePath(u"child"_s);
  ASSERT_TRUE(QDir().mkpath(parent_dir_path));
  ASSERT_TRUE(QDir().mkpath(child_dir_path));

  // Copy the real audio resource to child/leaf.mp3.
  const QString leaf_path = child_dir_path + u"/leaf.mp3"_s;
  {
    QFile resource(u":/audio/strawberry.mp3"_s);
    ASSERT_TRUE(resource.open(QIODevice::ReadOnly));
    QFile dest(leaf_path);
    ASSERT_TRUE(dest.open(QIODevice::WriteOnly));
    dest.write(resource.readAll());
  }

  // child/child.m3u references leaf.mp3 by relative path (same directory).
  const QString child_m3u = child_dir_path + u"/child.m3u"_s;
  ASSERT_TRUE(WriteFile(child_m3u, u"leaf.mp3\n"_s));

  // parent/parent.m3u references child via a relative path that crosses directories.
  const QString parent_m3u = parent_dir_path + u"/parent.m3u"_s;
  ASSERT_TRUE(WriteFile(parent_m3u, u"../child/child.m3u\n"_s));

  M3UParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, parent_m3u);
  ASSERT_EQ(result.songs.size(), 1);
  // The resolved URL must point at child/leaf.mp3, not parent/leaf.mp3.
  EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(QFileInfo(leaf_path).absoluteFilePath()));
}

// M3UParser terminates cleanly on a cyclic reference (A -> B -> A) and returns whatever tracks resolved before the cycle guard tripped.
TEST_F(M3UParserTest, CycleDetectionTerminates) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  TemporaryResource leaf(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf.fileName()));

  // a.m3u -> leaf + b.m3u
  const QString a_path = tmp.filePath(u"a.m3u"_s);
  const QString b_path = tmp.filePath(u"b.m3u"_s);

  ASSERT_TRUE(WriteFile(a_path, leaf.fileName() + u"\nb.m3u\n"_s));
  // b.m3u -> a.m3u (cycle back to parent)
  ASSERT_TRUE(WriteFile(b_path, u"a.m3u\n"_s));

  M3UParser parser = MakeParser();
  // Must not hang; the cycle guard skips the back-reference.
  const ParserBase::LoadResult result = Load(parser, a_path);
  // Exactly the leaf track is returned; the cyclic back-reference to a.m3u is skipped.
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(leaf.fileName()));
}

// M3UParser stops descending exactly once kMaxNestingDepth is reached.
// A leaf reachable at the last allowed depth still loads while one just beyond the cap does not, which pins the guard's boundary and catches an off-by-one in either direction.
TEST_F(M3UParserTest, DepthCapStopsRecursion) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  TemporaryResource reachable_leaf(u":/audio/strawberry.mp3"_s);
  TemporaryResource unreachable_leaf(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(reachable_leaf.fileName()));
  ASSERT_TRUE(QFile::exists(unreachable_leaf.fileName()));

  // Build a chain root.m3u -> level0.m3u -> ... -> level(cap-1).m3u, entered at depths 0..cap-1.
  // level(cap-1) is the deepest playlist LoadNested is allowed to open, so a direct track it lists still loads.
  // level(cap-1) also references level(cap).m3u, whose LoadNested is entered at depth=cap and trips the guard, so that deeper leaf is never loaded.

  const int cap = M3UParser::kMaxNestingDepth;

  // level(cap).m3u -> unreachable leaf (the depth guard fires before this file is opened).
  const QString deepest = tmp.filePath(QStringLiteral("level%1.m3u").arg(cap));
  ASSERT_TRUE(WriteFile(deepest, unreachable_leaf.fileName() + u'\n'));

  // level(cap-1).m3u lists both the over-cap reference and a directly-reachable leaf.
  const QString last_allowed = tmp.filePath(QStringLiteral("level%1.m3u").arg(cap - 1));
  ASSERT_TRUE(WriteFile(last_allowed, QStringLiteral("level%1.m3u\n").arg(cap) + reachable_leaf.fileName() + u'\n'));

  // Build the rest of the chain from cap-2 down to 0, each pointing at the next level.
  for (int i = cap - 2; i >= 0; --i) {
    const QString cur = tmp.filePath(QStringLiteral("level%1.m3u").arg(i));
    ASSERT_TRUE(WriteFile(cur, QStringLiteral("level%1.m3u\n").arg(i + 1)));
  }

  // root.m3u -> level0.m3u
  const QString root = tmp.filePath(u"root.m3u"_s);
  ASSERT_TRUE(WriteFile(root, u"level0.m3u\n"_s));

  M3UParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, root);
  // Only the leaf reachable at the last allowed depth loads; the one beyond the cap does not.
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(reachable_leaf.fileName()));
}

// M3UParser skips a missing nested .m3u reference with a warning; sibling entries in the same parent still load.
TEST_F(M3UParserTest, MissingNestedReferenceIsSkipped) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  TemporaryResource leaf(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf.fileName()));

  // parent.m3u: a bad reference followed by a real track.
  const QString parent = tmp.filePath(u"parent.m3u"_s);
  ASSERT_TRUE(WriteFile(parent, u"nonexistent.m3u\n"_s + leaf.fileName() + u'\n'));

  M3UParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, parent);
  // The bad reference is skipped; the sibling leaf is still loaded.
  EXPECT_EQ(result.songs.size(), 1);
  EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(leaf.fileName()));
}

// A remote .m3u8 stream URL carries a URL scheme, so nested-playlist detection must leave it for the track path (LoadSong) rather than treating it as a local playlist to expand — otherwise HLS/remote stream references are silently dropped.
TEST_F(M3UParserTest, RemoteStreamReferenceLoadsAsTrack) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  TemporaryResource leaf(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf.fileName()));

  // parent.m3u: a real local track followed by a remote .m3u8 stream URL.
  const QString stream_url = u"http://example.com/stream.m3u8"_s;
  const QString parent = tmp.filePath(u"parent.m3u"_s);
  ASSERT_TRUE(WriteFile(parent, leaf.fileName() + u'\n' + stream_url + u'\n'));

  M3UParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, parent);
  // Both entries survive: the local leaf and the remote stream.
  ASSERT_EQ(result.songs.size(), 2);
  EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(leaf.fileName()));
  EXPECT_TRUE(result.songs[1].is_stream());
  EXPECT_EQ(result.songs[1].url(), QUrl(stream_url));
}

// The same nested playlist referenced more than once (a repeated or diamond reference, not a cycle) must expand at every occurrence — only a reference back to a file on the active recursion path is a cycle.
TEST_F(M3UParserTest, RepeatedNonCyclicReferenceExpandsEachTime) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  TemporaryResource leaf(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf.fileName()));

  // child.m3u -> one real leaf track.
  const QString child = tmp.filePath(u"child.m3u"_s);
  ASSERT_TRUE(WriteFile(child, leaf.fileName() + u'\n'));

  // parent.m3u references child.m3u twice, e.g. a compilation that opens and closes with the same sub-playlist.
  // Both occurrences must load, not be dropped as a false cycle.
  const QString parent = tmp.filePath(u"parent.m3u"_s);
  ASSERT_TRUE(WriteFile(parent, u"child.m3u\nchild.m3u\n"_s));

  M3UParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, parent);
  ASSERT_EQ(result.songs.size(), 2);
  EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(leaf.fileName()));
  EXPECT_EQ(result.songs[1].url(), QUrl::fromLocalFile(leaf.fileName()));
}

// A file whose expansion was truncated by the depth cap deep in the tree must not have that truncated result reused at a shallower reference that still has depth budget to expand fully.
// The cache is keyed by remaining depth budget, so the shallow reference re-expands instead of reusing the deep, truncated entry.
TEST_F(M3UParserTest, DepthAwareCacheReexpandsShallowReference) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  TemporaryResource leaf(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf.fileName()));

  const int cap = M3UParser::kMaxNestingDepth;

  // shared.m3u -> deep.m3u, and deep.m3u -> leaf. Reached shallow, shared expands two levels down to the leaf.
  const QString deep = tmp.filePath(u"deep.m3u"_s);
  ASSERT_TRUE(WriteFile(deep, leaf.fileName() + u'\n'));
  const QString shared = tmp.filePath(u"shared.m3u"_s);
  ASSERT_TRUE(WriteFile(shared, u"deep.m3u\n"_s));

  // A pass-through chain chain0 -> chain1 -> ... that reaches shared.m3u at depth cap-1.
  // shared is opened there (allowed), but its own reference to deep.m3u lands at the cap and is skipped, so the deep expansion of shared is truncated to zero tracks under this tight budget.
  for (int i = cap - 2; i >= 0; --i) {
    const QString cur = tmp.filePath(QStringLiteral("chain%1.m3u").arg(i));
    const QString next = (i == cap - 2) ? u"shared.m3u\n"_s : QStringLiteral("chain%1.m3u\n").arg(i + 1);
    ASSERT_TRUE(WriteFile(cur, next));
  }

  // root.m3u references the deep chain first (caching shared's truncated expansion) and then shared.m3u directly with full budget.
  const QString root = tmp.filePath(u"root.m3u"_s);
  ASSERT_TRUE(WriteFile(root, u"chain0.m3u\nshared.m3u\n"_s));

  M3UParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, root);
  // The deep path contributes nothing (truncated), but the shallow reference to shared must still resolve the leaf through deep.m3u.
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(leaf.fileName()));
}

// Extended M3U playlists that are not in UTF-8 are decoded with the detected encoding, here Cyrillic text in windows-1251.
TEST_F(M3UParserTest, Windows1251MetadataIsDecoded) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  TemporaryResource leaf(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf.fileName()));

  // #EXTINF:180,Гражданская Оборона - Зачем снятся сны
  const QString parent = tmp.filePath(u"parent.m3u"_s);
  QFile file(parent);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.write(QByteArray("#EXTM3U\r\n#EXTINF:180,\xc3\xf0\xe0\xe6\xe4\xe0\xed\xf1\xea\xe0\xff \xce\xe1\xee\xf0\xee\xed\xe0 - \xc7\xe0\xf7\xe5\xec \xf1\xed\xff\xf2\xf1\xff \xf1\xed\xfb\r\n") + leaf.fileName().toUtf8() + QByteArray("\r\n"));
  file.close();

  M3UParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, parent);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(result.songs[0].artist(), u"Гражданская Оборона"_s);
  EXPECT_EQ(result.songs[0].title(), u"Зачем снятся сны"_s);
}

// Regression test: a title containing " - " must be loaded completely, it used to be cut off at the second " - ".
TEST_F(M3UParserTest, TitleWithSeparatorIsNotCutOff) {
  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  TemporaryResource leaf(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf.fileName()));

  const QString parent = tmp.filePath(u"parent.m3u8"_s);
  ASSERT_TRUE(WriteFile(parent, u"#EXTM3U\n#EXTINF:200,Artist - Song - Remastered 2011\n"_s + leaf.fileName() + u"\n"_s));

  M3UParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, parent);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(result.songs[0].artist(), u"Artist"_s);
  EXPECT_EQ(result.songs[0].title(), u"Song - Remastered 2011"_s);
}

// Saves a playlist with one local file to the given path, and returns the bytes written.
QByteArray SaveSingleFile(const M3UParser &parser, const QString &playlist_path, const QString &song_path, const PlaylistSettings::PathType path_type = PlaylistSettings::PathType::Absolute) {

  Song song(Song::Source::LocalFile);
  song.set_url(QUrl::fromLocalFile(song_path));

  QFile file(playlist_path);
  if (!file.open(QIODevice::WriteOnly)) return QByteArray();
  parser.Save(u"Test"_s, SongList() << song, &file, QFileInfo(playlist_path).dir(), path_type);
  file.close();

  if (!file.open(QIODevice::ReadOnly)) return QByteArray();
  return file.readAll();

}

#ifdef Q_OS_UNIX
TEST(M3UPlaylistSaveTest, RelativePathFromSymlinkedMusicDirectory) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const QDir dir(tmp.path());
  ASSERT_TRUE(dir.mkpath(u"Music/Songs"_s));
  ASSERT_TRUE(dir.mkpath(u"Music/playlists"_s));
  ASSERT_TRUE(QFile::link(dir.filePath(u"Music"_s), dir.filePath(u"Library"_s)));

  Song song(Song::Source::LocalFile);
  const QString filename = dir.filePath(u"Library/Songs/Track.flac"_s);
  ASSERT_TRUE(WriteFile(filename, QString()));
  song.set_url(QUrl::fromLocalFile(filename));
  const QString playlist_path = dir.filePath(u"Music/playlists/Test.m3u8"_s);
  const PlaylistParser parser(nullptr);

  parser.Save(u"Test"_s, SongList() << song, playlist_path, PlaylistSettings::PathType::Relative);
  QFile playlist(playlist_path);
  ASSERT_TRUE(playlist.open(QIODevice::ReadOnly));
  EXPECT_TRUE(playlist.readAll().endsWith("../Songs/Track.flac\n"));
  playlist.close();

  parser.Save(u"Test"_s, SongList() << song, playlist_path, PlaylistSettings::PathType::Absolute);
  ASSERT_TRUE(playlist.open(QIODevice::ReadOnly));
  const QByteArray absolute_entry = filename.toUtf8() + '\n';
  EXPECT_TRUE(playlist.readAll().endsWith(absolute_entry));

}
#endif

// An .m3u8 playlist is saved as UTF-8.
TEST_F(M3UParserTest, SaveM3U8IsUtf8) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const M3UParser parser = MakeParser();

  const QString song_path = tmp.filePath(u"Björk - Ελληνικά.mp3"_s);
  const QByteArray data = SaveSingleFile(parser, tmp.filePath(u"playlist.m3u8"_s), song_path);

  EXPECT_TRUE(data.startsWith("#EXTM3U\n"));
  EXPECT_TRUE(data.contains(song_path.toUtf8()));

}

// An .m3u playlist is saved as Latin-1.
TEST_F(M3UParserTest, SaveM3UIsLatin1) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const M3UParser parser = MakeParser();

  const QString song_path = tmp.filePath(u"Björk.mp3"_s);
  const QByteArray data = SaveSingleFile(parser, tmp.filePath(u"playlist.m3u"_s), song_path);

  EXPECT_TRUE(data.startsWith("#EXTM3U\n"));
  EXPECT_TRUE(data.contains(song_path.toLatin1()));
  EXPECT_FALSE(data.contains(song_path.toUtf8()));

}

// An .m3u playlist saves a location that Latin-1 can't represent as a percent encoded URL, so it can still be found.
TEST_F(M3UParserTest, SaveM3UNonLatin1PathIsPercentEncodedUrl) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const M3UParser parser = MakeParser();

  const QString song_path = tmp.filePath(u"Ελληνικά.mp3"_s);
  const QByteArray data = SaveSingleFile(parser, tmp.filePath(u"playlist.m3u"_s), song_path);

  const QByteArray encoded_url = QUrl::fromLocalFile(song_path).toEncoded();
  const QByteArray encoded_url_line = encoded_url + '\n';
  EXPECT_TRUE(data.contains(encoded_url_line));
  EXPECT_TRUE(std::all_of(data.cbegin(), data.cend(), [](const char c) { return static_cast<unsigned char>(c) < 0x80; }));
  EXPECT_EQ(QUrl::fromEncoded(encoded_url).toLocalFile(), song_path);

}

// An .m3u playlist keeps a relative location that Latin-1 can't represent relative, percent encoded like a relative URL.
TEST_F(M3UParserTest, SaveM3UNonLatin1RelativePathStaysRelative) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const M3UParser parser = MakeParser();

  const QString song_path = tmp.filePath(u"Ελληνικά/track.mp3"_s);
  const QByteArray data = SaveSingleFile(parser, tmp.filePath(u"playlist.m3u"_s), song_path, PlaylistSettings::PathType::Relative);

  const QByteArray encoded_relative_line = QUrl::toPercentEncoding(u"Ελληνικά/track.mp3"_s, "/") + '\n';
  EXPECT_TRUE(data.contains(encoded_relative_line));
  EXPECT_FALSE(data.contains("file:"));

}

// A percent encoded relative location saved in an .m3u playlist is loaded as the file it points to.
TEST_F(M3UParserTest, LoadM3UPercentEncodedRelativePath) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  TemporaryResource audio(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(audio.fileName()));

  ASSERT_TRUE(QDir(tmp.path()).mkdir(u"Ελληνικά"_s));
  const QString song_path = tmp.filePath(u"Ελληνικά/track.mp3"_s);
  ASSERT_TRUE(QFile::copy(audio.fileName(), song_path));

  M3UParser parser = MakeParser();
  const QString playlist_path = tmp.filePath(u"playlist.m3u"_s);
  SaveSingleFile(parser, playlist_path, song_path, PlaylistSettings::PathType::Relative);

  const ParserBase::LoadResult result = Load(parser, playlist_path);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(QFileInfo(result.songs[0].url().toLocalFile()).canonicalFilePath(), QFileInfo(song_path).canonicalFilePath());

}

// A file name containing a percent sign is loaded as it is, when the file exists with that name.
TEST_F(M3UParserTest, LoadM3UPercentInFileNameIsNotDecoded) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  TemporaryResource audio(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(audio.fileName()));

  // %41 would decode to "A".
  const QString song_path = tmp.filePath(u"100%41.mp3"_s);
  ASSERT_TRUE(QFile::copy(audio.fileName(), song_path));

  const QString playlist_path = tmp.filePath(u"playlist.m3u"_s);
  ASSERT_TRUE(WriteFile(playlist_path, u"100%41.mp3\n"_s));

  M3UParser parser = MakeParser();
  const ParserBase::LoadResult result = Load(parser, playlist_path);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(QFileInfo(result.songs[0].url().toLocalFile()).canonicalFilePath(), QFileInfo(song_path).canonicalFilePath());

}

// An .m3u playlist percent encodes a location whose Latin-1 bytes are also valid UTF-8, since it would otherwise be read back as UTF-8.
TEST_F(M3UParserTest, SaveM3UAmbiguousLatin1PathIsPercentEncoded) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const M3UParser parser = MakeParser();

  // "Ã©" in Latin-1 is C3 A9, which is "é" in UTF-8.
  const QString song_path = tmp.filePath(u"Ã©.mp3"_s);
  const QByteArray data = SaveSingleFile(parser, tmp.filePath(u"playlist.m3u"_s), song_path, PlaylistSettings::PathType::Relative);

  const QByteArray encoded_relative_line = QUrl::toPercentEncoding(u"Ã©.mp3"_s, "/") + '\n';
  EXPECT_TRUE(data.contains(encoded_relative_line));
  EXPECT_FALSE(data.contains(u"Ã©.mp3"_s.toLatin1()));

}

// A location whose Latin-1 bytes are also valid UTF-8 is loaded as the file it was saved for.
TEST_F(M3UParserTest, LoadM3UAmbiguousLatin1Path) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  TemporaryResource audio(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(audio.fileName()));

  const QString song_path = tmp.filePath(u"Ã©.mp3"_s);
  ASSERT_TRUE(QFile::copy(audio.fileName(), song_path));

  M3UParser parser = MakeParser();
  const QString playlist_path = tmp.filePath(u"playlist.m3u"_s);
  SaveSingleFile(parser, playlist_path, song_path, PlaylistSettings::PathType::Relative);

  const ParserBase::LoadResult result = Load(parser, playlist_path);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(QFileInfo(result.songs[0].url().toLocalFile()).canonicalFilePath(), QFileInfo(song_path).canonicalFilePath());

}

// An .m3u playlist keeps a Latin-1 location that is not valid UTF-8 as Latin-1, for players that read it as Latin-1.
TEST_F(M3UParserTest, SaveM3UUnambiguousLatin1PathIsNotEncoded) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const M3UParser parser = MakeParser();

  const QString song_path = tmp.filePath(u"Björk.mp3"_s);
  const QByteArray data = SaveSingleFile(parser, tmp.filePath(u"playlist.m3u"_s), song_path, PlaylistSettings::PathType::Relative);

  EXPECT_TRUE(data.contains(u"Björk.mp3\n"_s.toLatin1()));

}

// Saves a stream song, which always has its metadata written, to the given path, and returns the bytes written.
QByteArray SaveStreamSong(const M3UParser &parser, const QString &playlist_path, const QString &artist, const QString &title) {

  Song song(Song::Source::Subsonic);
  song.set_url(QUrl(u"https://example.com/stream/1"_s));
  song.set_artist(artist);
  song.set_title(title);

  QFile file(playlist_path);
  if (!file.open(QIODevice::WriteOnly)) return QByteArray();
  parser.Save(u"Test"_s, SongList() << song, &file, QFileInfo(playlist_path).dir(), PlaylistSettings::PathType::Absolute);
  file.close();

  if (!file.open(QIODevice::ReadOnly)) return QByteArray();
  return file.readAll();

}

// Regression test: a song without a title or an artist was saved as "Artist - " or " - ", and loaded back with the title "Artist -" or " -".
TEST_F(M3UParserTest, SavedMetadataIsLoadedUnchanged) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  M3UParser parser = MakeParser();

  const QList<std::pair<QString, QString>> artists_and_titles = {
    { u"Artist"_s, u"Title"_s },
    { QString(), QString() },
    { u"Artist"_s, QString() },
    { QString(), u"Title"_s },
    { QString(), u"Title - Remastered"_s },
    { QString(), u"Title -"_s },
    { u"Artist"_s, u"Title -"_s },
  };

  for (const std::pair<QString, QString> &artist_and_title : artists_and_titles) {
    const QString playlist_path = tmp.filePath(u"playlist.m3u8"_s);
    SaveStreamSong(parser, playlist_path, artist_and_title.first, artist_and_title.second);
    const ParserBase::LoadResult result = Load(parser, playlist_path);
    ASSERT_EQ(result.songs.size(), 1);
    EXPECT_EQ(result.songs[0].artist(), artist_and_title.first) << artist_and_title.first.toStdString() << " / " << artist_and_title.second.toStdString();
    EXPECT_EQ(result.songs[0].title(), artist_and_title.second) << artist_and_title.first.toStdString() << " / " << artist_and_title.second.toStdString();
  }

}

// Without an artist, only the title is saved, so other players don't show a " - " either.
TEST_F(M3UParserTest, SaveWithoutArtistSavesOnlyTitle) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const M3UParser parser = MakeParser();

  EXPECT_TRUE(SaveStreamSong(parser, tmp.filePath(u"empty.m3u8"_s), QString(), QString()).contains("#EXTINF:0,\n"));
  EXPECT_TRUE(SaveStreamSong(parser, tmp.filePath(u"title.m3u8"_s), QString(), u"Title"_s).contains("#EXTINF:0,Title\n"));
  EXPECT_TRUE(SaveStreamSong(parser, tmp.filePath(u"separator.m3u8"_s), QString(), u"Title - Remastered"_s).contains("#EXTINF:0, - Title - Remastered\n"));

}

// Playlists saved before without a title or an artist are loaded without them.
TEST_F(M3UParserTest, EmptyMetadataSavedBeforeIsLoadedEmpty) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  M3UParser parser = MakeParser();

  const QString playlist_path = tmp.filePath(u"playlist.m3u8"_s);
  ASSERT_TRUE(WriteFile(playlist_path, u"#EXTM3U\n#EXTINF:0, - \nhttps://example.com/stream/1\n#EXTINF:0,Artist - \nhttps://example.com/stream/2\n"_s));
  const ParserBase::LoadResult result = Load(parser, playlist_path);
  ASSERT_EQ(result.songs.size(), 2);
  EXPECT_EQ(result.songs[0].artist(), QString());
  EXPECT_EQ(result.songs[0].title(), QString());
  EXPECT_EQ(result.songs[1].artist(), u"Artist"_s);
  EXPECT_EQ(result.songs[1].title(), QString());

}

// An .m3u playlist skips metadata Latin-1 can't represent, since it would replace the song's metadata with an altered one when loading.
TEST_F(M3UParserTest, SaveM3USkipsNonLatin1Metadata) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const M3UParser parser = MakeParser();

  EXPECT_FALSE(SaveStreamSong(parser, tmp.filePath(u"greek.m3u"_s), u"Ελληνικά"_s, u"Τραγούδι"_s).contains("#EXTINF"));
  EXPECT_FALSE(SaveStreamSong(parser, tmp.filePath(u"ambiguous.m3u"_s), u"Ã©"_s, u"Title"_s).contains("#EXTINF"));

  const QByteArray latin1_data = SaveStreamSong(parser, tmp.filePath(u"latin1.m3u"_s), u"Björk"_s, u"Jóga"_s);
  EXPECT_TRUE(latin1_data.contains(u"#EXTINF:0,Björk - Jóga\n"_s.toLatin1()));

  const QByteArray utf8_data = SaveStreamSong(parser, tmp.filePath(u"greek.m3u8"_s), u"Ελληνικά"_s, u"Τραγούδι"_s);
  EXPECT_TRUE(utf8_data.contains(u"#EXTINF:0,Ελληνικά - Τραγούδι\n"_s.toUtf8()));

}

// When a file is named like the percent encoded relative location, the URL of the file is saved instead, so the right file is loaded.
TEST_F(M3UParserTest, SaveM3UEncodedRelativePathCollision) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  TemporaryResource audio(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(audio.fileName()));

  const QString song_path = tmp.filePath(u"猫.mp3"_s);
  ASSERT_TRUE(QFile::copy(audio.fileName(), song_path));
  const QString colliding_path = tmp.filePath(QString::fromLatin1(QUrl::toPercentEncoding(u"猫.mp3"_s, "/")));
  ASSERT_TRUE(QFile::copy(audio.fileName(), colliding_path));

  M3UParser parser = MakeParser();
  const QString playlist_path = tmp.filePath(u"playlist.m3u"_s);
  const QByteArray data = SaveSingleFile(parser, playlist_path, song_path, PlaylistSettings::PathType::Relative);
  EXPECT_TRUE(data.contains(QUrl::fromLocalFile(song_path).toEncoded()));

  const ParserBase::LoadResult result = Load(parser, playlist_path);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(QFileInfo(result.songs[0].url().toLocalFile()).canonicalFilePath(), QFileInfo(song_path).canonicalFilePath());

}

// Regression test: a relative file name starting with # was written as it is, and read back as a comment.
TEST_F(M3UParserTest, FileNameStartingWithHashIsLoaded) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  TemporaryResource audio(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(audio.fileName()));

  const QString song_path = tmp.filePath(u"#1 track.mp3"_s);
  ASSERT_TRUE(QFile::copy(audio.fileName(), song_path));

  M3UParser parser = MakeParser();
  const QString playlist_path = tmp.filePath(u"playlist.m3u8"_s);
  const QByteArray data = SaveSingleFile(parser, playlist_path, song_path, PlaylistSettings::PathType::Relative);
  EXPECT_TRUE(data.contains("\n./#1 track.mp3\n"));

  const ParserBase::LoadResult result = Load(parser, playlist_path);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(QFileInfo(result.songs[0].url().toLocalFile()).canonicalFilePath(), QFileInfo(song_path).canonicalFilePath());

}

// In an .m3u playlist, the # of a percent encoded location is encoded too.
TEST_F(M3UParserTest, EncodedFileNameStartingWithHashIsLoaded) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  TemporaryResource audio(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(audio.fileName()));

  const QString song_path = tmp.filePath(u"#Ελληνικά.mp3"_s);
  ASSERT_TRUE(QFile::copy(audio.fileName(), song_path));

  M3UParser parser = MakeParser();
  const QString playlist_path = tmp.filePath(u"playlist.m3u"_s);
  SaveSingleFile(parser, playlist_path, song_path, PlaylistSettings::PathType::Relative);

  const ParserBase::LoadResult result = Load(parser, playlist_path);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(QFileInfo(result.songs[0].url().toLocalFile()).canonicalFilePath(), QFileInfo(song_path).canonicalFilePath());

}

// Other relative file names are written as they are.
TEST_F(M3UParserTest, FileNameWithHashInsideIsNotChanged) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const M3UParser parser = MakeParser();

  const QByteArray data = SaveSingleFile(parser, tmp.filePath(u"playlist.m3u8"_s), tmp.filePath(u"track #1.mp3"_s), PlaylistSettings::PathType::Relative);

  EXPECT_TRUE(data.contains("\ntrack #1.mp3\n"));

}

// Regression test: a line break in the artist or the title ended the #EXTINF line, so the rest was read as the location of a song, and the song was saved with a wrong title.
TEST_F(M3UParserTest, LineBreakInMetadataIsSavedOnOneLine) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  M3UParser parser = MakeParser();

  const QString playlist_path = tmp.filePath(u"playlist.m3u8"_s);
  SaveStreamSong(parser, playlist_path, u"First\nArtist"_s, u"First\r\nSecond\rThird"_s);
  const ParserBase::LoadResult result = Load(parser, playlist_path);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(result.songs[0].url(), QUrl(u"https://example.com/stream/1"_s));
  EXPECT_EQ(result.songs[0].artist(), u"First Artist"_s);
  EXPECT_EQ(result.songs[0].title(), u"First Second Third"_s);

}

#ifndef Q_OS_WIN32
// Regression test: a file name with a line break was saved on two lines, so the song couldn't be found, the URL is percent encoded instead.
TEST_F(M3UParserTest, FileNameWithLineBreakIsSavedOnOneLine) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  const QString song_path = tmp.filePath(u"First\nSecond.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, song_path));
  ASSERT_TRUE(QFile::setPermissions(song_path, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  M3UParser parser = MakeParser();

  for (const PlaylistSettings::PathType path_type : {PlaylistSettings::PathType::Absolute, PlaylistSettings::PathType::Relative}) {
    const QString playlist_path = tmp.filePath(u"playlist.m3u8"_s);
    SaveSingleFile(parser, playlist_path, song_path, path_type);
    const ParserBase::LoadResult result = Load(parser, playlist_path);
    ASSERT_EQ(result.songs.size(), 1);
    EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(song_path));
  }

}

// A relative file name with a line break is kept relative, so the playlist still works when the directory is moved.
TEST_F(M3UParserTest, RelativeFileNameWithLineBreakIsKeptRelative) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  ASSERT_TRUE(QDir(tmp.path()).mkdir(u"before"_s));
  const QString song_path = tmp.filePath(u"before/First\nSecond.mp3"_s);
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, song_path));
  ASSERT_TRUE(QFile::setPermissions(song_path, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser));
  M3UParser parser = MakeParser();

  for (const QString &playlist_name : {u"playlist.m3u"_s, u"playlist.m3u8"_s}) {
    SaveSingleFile(parser, tmp.filePath(u"before/"_s + playlist_name), song_path, PlaylistSettings::PathType::Relative);
  }
  ASSERT_TRUE(QDir(tmp.path()).rename(u"before"_s, u"after"_s));

  for (const QString &playlist_name : {u"playlist.m3u"_s, u"playlist.m3u8"_s}) {
    const ParserBase::LoadResult result = Load(parser, tmp.filePath(u"after/"_s + playlist_name));
    ASSERT_EQ(result.songs.size(), 1);
    EXPECT_EQ(result.songs[0].url(), QUrl::fromLocalFile(tmp.filePath(u"after/First\nSecond.mp3"_s)));
  }

}
#endif

// Regression test: the length of #EXTINF was read as a whole number, so a length with decimals, like in HLS playlists, lost the artist, the title and the length.
TEST_F(M3UParserTest, ExtInfWithDecimalLengthIsLoaded) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  M3UParser parser = MakeParser();

  const QString playlist_path = tmp.filePath(u"playlist.m3u8"_s);
  ASSERT_TRUE(WriteFile(playlist_path, u"#EXTM3U\n#EXTINF:215.5,Artist - Title\nhttps://example.com/stream/1\n"_s));
  const ParserBase::LoadResult result = Load(parser, playlist_path);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(result.songs[0].artist(), u"Artist"_s);
  EXPECT_EQ(result.songs[0].title(), u"Title"_s);
  EXPECT_EQ(result.songs[0].length_nanosec(), 215500000000LL);

}

// Regression test: attributes after the length of #EXTINF, like in IPTV playlists, made the length invalid, so the station lost its name, and a comma in the value of an attribute would have split the line there.
TEST_F(M3UParserTest, ExtInfWithAttributesIsLoaded) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  M3UParser parser = MakeParser();

  const QString playlist_path = tmp.filePath(u"playlist.m3u8"_s);
  ASSERT_TRUE(WriteFile(playlist_path, u"#EXTM3U\n#EXTINF:-1 tvg-logo=\"https://example.com/logo.png\" group-title=\"Pop, Rock\",Station Name\nhttps://example.com/stream/1\n"_s));
  const ParserBase::LoadResult result = Load(parser, playlist_path);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(result.songs[0].artist(), QString());
  EXPECT_EQ(result.songs[0].title(), u"Station Name"_s);
  EXPECT_LE(result.songs[0].length_nanosec(), 0);

}

// Regression test: the other #EXT tags were read like #EXTINF, so the size of the file in #EXTBYT replaced the length of the song.
TEST_F(M3UParserTest, OtherExtTagIsNotLength) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());
  M3UParser parser = MakeParser();

  const QString playlist_path = tmp.filePath(u"playlist.m3u8"_s);
  ASSERT_TRUE(WriteFile(playlist_path, u"#EXTM3U\n#EXTINF:200,Artist - Title\n#EXTBYT:12345\nhttps://example.com/stream/1\n"_s));
  const ParserBase::LoadResult result = Load(parser, playlist_path);
  ASSERT_EQ(result.songs.size(), 1);
  EXPECT_EQ(result.songs[0].artist(), u"Artist"_s);
  EXPECT_EQ(result.songs[0].title(), u"Title"_s);
  EXPECT_EQ(result.songs[0].length_nanosec(), 200000000000LL);

}

// Regression test: a file which doesn't exist was returned as a song without a URL, so it could never be played, also not when the file was back.
TEST_F(M3UParserTest, MissingFilesKeepTheirPath) {

  QTemporaryDir tmp;
  ASSERT_TRUE(tmp.isValid());

  TemporaryResource leaf(u":/audio/strawberry.mp3"_s);
  ASSERT_TRUE(QFile::exists(leaf.fileName()));

  const QString missing = tmp.filePath(u"missing.flac"_s);
  const QUrl missing_url = QUrl::fromLocalFile(tmp.filePath(u"missing url.flac"_s));
  const QString playlist = tmp.filePath(u"playlist.m3u"_s);
  ASSERT_TRUE(WriteFile(playlist, u"#EXTM3U\n#EXTINF:180,Artist - First\n%1\nrelative.flac\nunknownscheme:something\n%2\n%3\n"_s.arg(missing, QString::fromLatin1(missing_url.toEncoded()), leaf.fileName())));

  M3UParser parser = MakeParser();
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
