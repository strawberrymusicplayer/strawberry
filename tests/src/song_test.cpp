/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUrl>

#include "constants/filefilterconstants.h"
#include "core/song.h"
#include "engine/enginemetadata.h"
#include "utilities/coverutils.h"
#include "utilities/randutils.h"

using namespace Qt::Literals::StringLiterals;

namespace {

TEST(SongTest, FiletypeByExtension) {

  const QList<QPair<QString, Song::FileType>> extensions = QList<QPair<QString, Song::FileType>>() << qMakePair(u"wav"_s, Song::FileType::WAV)
                                                                                                   << qMakePair(u"wave"_s, Song::FileType::WAV)
                                                                                                   << qMakePair(u"flac"_s, Song::FileType::FLAC)
                                                                                                   << qMakePair(u"wavpack"_s, Song::FileType::WavPack)
                                                                                                   << qMakePair(u"wv"_s, Song::FileType::WavPack)
                                                                                                   << qMakePair(u"opus"_s, Song::FileType::OggOpus)
                                                                                                   << qMakePair(u"speex"_s, Song::FileType::OggSpeex)
                                                                                                   << qMakePair(u"spx"_s, Song::FileType::OggSpeex)
                                                                                                   << qMakePair(u"mp2"_s, Song::FileType::MPEG)
                                                                                                   << qMakePair(u"mp3"_s, Song::FileType::MPEG)
                                                                                                   << qMakePair(u"mp4"_s, Song::FileType::MP4)
                                                                                                   << qMakePair(u"m4a"_s, Song::FileType::MP4)
                                                                                                   << qMakePair(u"aac"_s, Song::FileType::MP4)
                                                                                                   << qMakePair(u"asf"_s, Song::FileType::ASF)
                                                                                                   << qMakePair(u"wma"_s, Song::FileType::ASF)
                                                                                                   << qMakePair(u"aiff"_s, Song::FileType::AIFF)
                                                                                                   << qMakePair(u"aif"_s, Song::FileType::AIFF)
                                                                                                   << qMakePair(u"aifc"_s, Song::FileType::AIFF)
                                                                                                   << qMakePair(u"mpc"_s, Song::FileType::MPC)
                                                                                                   << qMakePair(u"mp+"_s, Song::FileType::MPC)
                                                                                                   << qMakePair(u"mpp"_s, Song::FileType::MPC)
                                                                                                   << qMakePair(u"dsf"_s, Song::FileType::DSF)
                                                                                                   << qMakePair(u"dsd"_s, Song::FileType::DSDIFF)
                                                                                                   << qMakePair(u"dff"_s, Song::FileType::DSDIFF)
                                                                                                   << qMakePair(u"ape"_s, Song::FileType::APE)
                                                                                                   << qMakePair(u"mod"_s, Song::FileType::MOD)
                                                                                                   << qMakePair(u"module"_s, Song::FileType::MOD)
                                                                                                   << qMakePair(u"nst"_s, Song::FileType::MOD)
                                                                                                   << qMakePair(u"wow"_s, Song::FileType::MOD)
                                                                                                   << qMakePair(u"s3m"_s, Song::FileType::S3M)
                                                                                                   << qMakePair(u"xm"_s, Song::FileType::XM)
                                                                                                   << qMakePair(u"it"_s, Song::FileType::IT)
                                                                                                   << qMakePair(u"spc"_s, Song::FileType::SPC)
                                                                                                   << qMakePair(u"vgm"_s, Song::FileType::VGM)
                                                                                                   << qMakePair(u"FLAC"_s, Song::FileType::FLAC)
                                                                                                   << qMakePair(u"Mp3"_s, Song::FileType::MPEG)
                                                                                                   << qMakePair(u"ogg"_s, Song::FileType::OggVorbis)
                                                                                                   << qMakePair(u"oga"_s, Song::FileType::OggVorbis)
                                                                                                   << qMakePair(u"tta"_s, Song::FileType::TrueAudio)
                                                                                                   << qMakePair(u"dat"_s, Song::FileType::Unknown)
                                                                                                   << qMakePair(QString(), Song::FileType::Unknown);

  for (const QPair<QString, Song::FileType> &extension : extensions) {
    EXPECT_EQ(extension.second, Song::FiletypeByExtension(extension.first)) << extension.first.toStdString();
  }

}

// Regression test: files with some of the extensions, like "dff" for DSDIFF files, were not shown in the file view, and not imported by the transcoder.
TEST(SongTest, AudioFileFilterHasAllExtensions) {

  const QStringList filters = QString::fromLatin1(kAudioFileFilter).split(u' ', Qt::SkipEmptyParts);

  for (int i = static_cast<int>(Song::FileType::Unknown); i <= static_cast<int>(Song::FileType::Stream); ++i) {
    const QStringList extensions = Song::ExtensionsForFiletype(static_cast<Song::FileType>(i));
    for (const QString &extension : extensions) {
      EXPECT_TRUE(filters.contains(u"*."_s + extension)) << extension.toStdString();
    }
  }

}

// Regression test: other domains which end with the domain of a service, like "mytidal.com", had the source of the service.
TEST(SongTest, SourceFromURL) {

  const QList<QPair<QString, Song::Source>> domains = QList<QPair<QString, Song::Source>>() << qMakePair(u"tidal.com"_s, Song::Source::Tidal)
                                                                                            << qMakePair(u"spotify.com"_s, Song::Source::Spotify)
                                                                                            << qMakePair(u"qobuz.com"_s, Song::Source::Qobuz)
                                                                                            << qMakePair(u"somafm.com"_s, Song::Source::SomaFM)
                                                                                            << qMakePair(u"radioparadise.com"_s, Song::Source::RadioParadise);

  for (const QPair<QString, Song::Source> &domain : domains) {
    EXPECT_EQ(domain.second, Song::SourceFromURL(QUrl(u"https://%1/stream"_s.arg(domain.first)))) << domain.first.toStdString();
    EXPECT_EQ(domain.second, Song::SourceFromURL(QUrl(u"http://ice1.%1:8000/stream"_s.arg(domain.first)))) << domain.first.toStdString();
    EXPECT_EQ(Song::Source::Stream, Song::SourceFromURL(QUrl(u"https://my%1/stream"_s.arg(domain.first)))) << domain.first.toStdString();
    EXPECT_EQ(Song::Source::Stream, Song::SourceFromURL(QUrl(u"https://www.my-%1/stream"_s.arg(domain.first)))) << domain.first.toStdString();
    EXPECT_EQ(Song::Source::Stream, Song::SourceFromURL(QUrl(u"https://%1.example.com/stream"_s.arg(domain.first)))) << domain.first.toStdString();
  }

  EXPECT_EQ(Song::Source::Stream, Song::SourceFromURL(QUrl(u"https://example.com/tidal.com"_s)));
  EXPECT_EQ(Song::Source::Stream, Song::SourceFromURL(QUrl(u"https://com/stream"_s)));

}

TEST(SongTest, ReplaceVariable) {

  Song song;
  song.set_title(Utilities::GetRandomStringWithChars(8));
  song.set_titlesort(Utilities::GetRandomStringWithChars(8));
  song.set_album(Utilities::GetRandomStringWithChars(8));
  song.set_albumsort(Utilities::GetRandomStringWithChars(8));
  song.set_artist(Utilities::GetRandomStringWithChars(8));
  song.set_artistsort(Utilities::GetRandomStringWithChars(8));
  song.set_albumartist(Utilities::GetRandomStringWithChars(8));
  song.set_albumartistsort(Utilities::GetRandomStringWithChars(8));
  song.set_track(5);
  song.set_disc(2);
  song.set_year(1999);
  song.set_originalyear(2000);
  song.set_genre(Utilities::GetRandomStringWithChars(8));
  song.set_composer(Utilities::GetRandomStringWithChars(8));
  song.set_composersort(Utilities::GetRandomStringWithChars(8));
  song.set_performer(Utilities::GetRandomStringWithChars(8));
  song.set_performersort(Utilities::GetRandomStringWithChars(8));
  song.set_grouping(Utilities::GetRandomStringWithChars(8));
  song.set_length_nanosec(900000000000);
  song.set_url(QUrl(u"file:///home/jonas/Music/test_song.flac"_s));
  song.set_skipcount(20);
  song.set_playcount(90);
  song.set_rating(1.0);

  ASSERT_EQ(song.ReplaceVariable(u"%title%"_s, ""_L1), song.title());
  ASSERT_EQ(song.ReplaceVariable(u"%titlesort%"_s, ""_L1), song.titlesort());
  ASSERT_EQ(song.ReplaceVariable(u"%album%"_s, ""_L1), song.album());
  ASSERT_EQ(song.ReplaceVariable(u"%albumsort%"_s, ""_L1), song.albumsort());
  ASSERT_EQ(song.ReplaceVariable(u"%artist%"_s, ""_L1), song.artist());
  ASSERT_EQ(song.ReplaceVariable(u"%artistsort%"_s, ""_L1), song.artistsort());
  ASSERT_EQ(song.ReplaceVariable(u"%albumartist%"_s, ""_L1), song.effective_albumartist());
  ASSERT_EQ(song.ReplaceVariable(u"%albumartistsort%"_s, ""_L1), song.albumartistsort());
  ASSERT_EQ(song.ReplaceVariable(u"%track%"_s, ""_L1), QString::number(song.track()));
  ASSERT_EQ(song.ReplaceVariable(u"%disc%"_s, ""_L1), QString::number(song.disc()));
  ASSERT_EQ(song.ReplaceVariable(u"%year%"_s, ""_L1), QString::number(song.year()));
  ASSERT_EQ(song.ReplaceVariable(u"%originalyear%"_s, ""_L1), QString::number(song.originalyear()));
  ASSERT_EQ(song.ReplaceVariable(u"%genre%"_s, ""_L1), song.genre());
  ASSERT_EQ(song.ReplaceVariable(u"%composer%"_s, ""_L1), song.composer());
  ASSERT_EQ(song.ReplaceVariable(u"%composersort%"_s, ""_L1), song.composersort());
  ASSERT_EQ(song.ReplaceVariable(u"%performer%"_s, ""_L1), song.performer());
  ASSERT_EQ(song.ReplaceVariable(u"%performersort%"_s, ""_L1), song.performersort());
  ASSERT_EQ(song.ReplaceVariable(u"%grouping%"_s, ""_L1), song.grouping());
  ASSERT_EQ(song.ReplaceVariable(u"%length%"_s, ""_L1), song.PrettyLength());
  ASSERT_EQ(song.ReplaceVariable(u"%filename%"_s, ""_L1), song.basefilename());
  ASSERT_EQ(song.ReplaceVariable(u"%url%"_s, ""_L1), song.url().toString());
  ASSERT_EQ(song.ReplaceVariable(u"%playcount%"_s, ""_L1), QString::number(song.playcount()));
  ASSERT_EQ(song.ReplaceVariable(u"%skipcount%"_s, ""_L1), QString::number(song.skipcount()));
  ASSERT_EQ(song.ReplaceVariable(u"%rating%"_s, ""_L1), song.PrettyRating());

}

// Regression test: a song without a track or disc number showed -1.
TEST(SongTest, ReplaceVariableWithoutTrackAndDisc) {

  Song song;
  EXPECT_EQ(QString(), song.ReplaceVariable(u"%track%"_s, ""_L1));
  EXPECT_EQ(QString(), song.ReplaceVariable(u"%disc%"_s, ""_L1));

  song.set_track(0);
  song.set_disc(0);
  EXPECT_EQ(QString(), song.ReplaceVariable(u"%track%"_s, ""_L1));
  EXPECT_EQ(QString(), song.ReplaceVariable(u"%disc%"_s, ""_L1));

}

TEST(SongTest, ReplaceMessage) {

  Song song;
  song.set_title(Utilities::GetRandomStringWithChars(8));
  song.set_album(Utilities::GetRandomStringWithChars(8));
  song.set_artist(Utilities::GetRandomStringWithChars(8));
  song.set_artistsort(Utilities::GetRandomStringWithChars(8));
  song.set_albumartist(Utilities::GetRandomStringWithChars(8));
  song.set_albumartistsort(Utilities::GetRandomStringWithChars(8));
  song.set_track(5);
  song.set_disc(2);
  song.set_year(1999);
  song.set_originalyear(2000);
  song.set_genre(Utilities::GetRandomStringWithChars(8));
  song.set_composer(Utilities::GetRandomStringWithChars(8));
  song.set_performer(Utilities::GetRandomStringWithChars(8));
  song.set_grouping(Utilities::GetRandomStringWithChars(8));
  song.set_length_nanosec(900000000000);
  song.set_url(QUrl(u"file:///home/jonas/Music/test_song.flac"_s));
  song.set_skipcount(20);
  song.set_playcount(90);
  song.set_rating(1.0);

  ASSERT_EQ(song.ReplaceMessage(u"%title% - %artist%"_s, ""_L1), song.title() + u" - "_s + song.artist());
  ASSERT_EQ(song.ReplaceMessage(u"%artistsort% - %albumartistsort%"_s, ""_L1), song.artistsort() + u" - "_s + song.albumartistsort());

  // Variables in the values themselves are not replaced.
  Song song_with_variable;
  song_with_variable.set_title(u"Title %album%"_s);
  song_with_variable.set_album(u"Album"_s);
  ASSERT_EQ(song_with_variable.ReplaceMessage(u"%title% / %album%"_s, ""_L1), u"Title %album% / Album"_s);

  // The values are only escaped for HTML when asked, the message itself and the newline are not escaped.
  Song song_with_html;
  song_with_html.set_title(u"<Title> & More"_s);
  ASSERT_EQ(song_with_html.ReplaceMessage(u"<b>%title%</b>%newline%"_s, u"<br />"_s, Song::HtmlEscape::No), u"<b><Title> & More</b><br />"_s);
  ASSERT_EQ(song_with_html.ReplaceMessage(u"<b>%title%</b>%newline%"_s, u"<br />"_s, Song::HtmlEscape::Yes), u"<b>&lt;Title&gt; &amp; More</b><br />"_s);

}

// The cover in the cache is found for the disc it was saved for.
TEST(SongTest, InitArtManualFindsCoverOfDisc) {

  const QString image_cache_dir = Song::ImageCacheDir(Song::Source::LocalFile);
  ASSERT_TRUE(QDir().mkpath(image_cache_dir));

  const auto cover_path = [&image_cache_dir](const int disc) -> QString {
    return image_cache_dir + u"/"_s + QString::fromLatin1(CoverUtils::Sha1CoverHash(u"Artist"_s, u"Album"_s, disc).toHex()) + u".jpg"_s;
  };

  const auto art_manual = [](const int disc) {
    Song song;
    song.set_albumartist(u"Artist"_s);
    song.set_album(u"Album"_s);
    song.set_disc(disc);
    song.InitFromFilePartial(u"/music/song.mp3"_s, QFileInfo(u"/music/song.mp3"_s));
    return song.art_manual();
  };

  for (const int disc : {-1, 1, 2}) {
    EXPECT_TRUE(art_manual(disc).isEmpty()) << disc;
  }

  for (const int disc : {-1, 1}) {
    QFile file(cover_path(disc));
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }
  EXPECT_EQ(QUrl::fromLocalFile(cover_path(-1)), art_manual(-1));
  EXPECT_EQ(QUrl::fromLocalFile(cover_path(1)), art_manual(1));
  EXPECT_TRUE(art_manual(2).isEmpty());

  for (const int disc : {-1, 1}) {
    QFile::remove(cover_path(disc));
  }

}

// The cover of a compilation is saved without the artist of the song, a cover saved with it before is still found.
TEST(SongTest, InitArtManualFindsCoverOfCompilation) {

  const QString image_cache_dir = Song::ImageCacheDir(Song::Source::LocalFile);
  ASSERT_TRUE(QDir().mkpath(image_cache_dir));

  const auto cover_path = [&image_cache_dir](const QString &artist) -> QString {
    return image_cache_dir + u"/"_s + QString::fromLatin1(CoverUtils::Sha1CoverHash(artist, u"Compilation Album"_s, -1).toHex()) + u".jpg"_s;
  };

  const auto art_manual = [](const bool compilation) {
    Song song;
    song.set_artist(u"Artist"_s);
    song.set_album(u"Compilation Album"_s);
    song.set_compilation(compilation);
    song.InitFromFilePartial(u"/music/song.mp3"_s, QFileInfo(u"/music/song.mp3"_s));
    return song.art_manual();
  };

  EXPECT_TRUE(art_manual(true).isEmpty());

  QFile artist_file(cover_path(u"Artist"_s));
  ASSERT_TRUE(artist_file.open(QIODevice::WriteOnly));
  artist_file.close();
  EXPECT_EQ(QUrl::fromLocalFile(cover_path(u"Artist"_s)), art_manual(true));

  QFile compilation_file(cover_path(QString()));
  ASSERT_TRUE(compilation_file.open(QIODevice::WriteOnly));
  compilation_file.close();
  EXPECT_EQ(QUrl::fromLocalFile(cover_path(QString())), art_manual(true));
  EXPECT_EQ(QUrl::fromLocalFile(cover_path(u"Artist"_s)), art_manual(false));

  EXPECT_TRUE(artist_file.remove());
  EXPECT_TRUE(compilation_file.remove());

}

// The album cover manager saved the covers of compilations without the album artist before, such a cover is still found, but the cover saved with the album artist is preferred.
TEST(SongTest, InitArtManualFindsCoverOfCompilationSavedWithoutAlbumArtist) {

  const QString image_cache_dir = Song::ImageCacheDir(Song::Source::Collection);
  ASSERT_TRUE(QDir().mkpath(image_cache_dir));

  const auto cover_path = [&image_cache_dir](const QString &artist) -> QString {
    return image_cache_dir + u"/"_s + QString::fromLatin1(CoverUtils::Sha1CoverHash(artist, u"Old Compilation Album"_s, -1).toHex()) + u".jpg"_s;
  };

  const auto art_manual = [](const bool compilation) {
    Song song(Song::Source::Collection);
    song.set_artist(u"Artist"_s);
    song.set_albumartist(u"Various Artists"_s);
    song.set_album(u"Old Compilation Album"_s);
    song.set_compilation(compilation);
    song.InitArtManual();
    return song.art_manual();
  };

  QFile old_file(cover_path(QString()));
  ASSERT_TRUE(old_file.open(QIODevice::WriteOnly));
  old_file.close();
  EXPECT_EQ(QUrl::fromLocalFile(cover_path(QString())), art_manual(true));
  EXPECT_TRUE(art_manual(false).isEmpty());

  QFile new_file(cover_path(u"Various Artists"_s));
  ASSERT_TRUE(new_file.open(QIODevice::WriteOnly));
  new_file.close();
  EXPECT_EQ(QUrl::fromLocalFile(cover_path(u"Various Artists"_s)), art_manual(true));

  EXPECT_TRUE(old_file.remove());
  EXPECT_TRUE(new_file.remove());

}

// The cover in the cache can have been replaced by the embedded cover.
TEST(SongTest, InitArtManualKeepsEmbeddedCover) {

  const QString image_cache_dir = Song::ImageCacheDir(Song::Source::LocalFile);
  ASSERT_TRUE(QDir().mkpath(image_cache_dir));
  QFile file(image_cache_dir + u"/"_s + QString::fromLatin1(CoverUtils::Sha1CoverHash(u"Artist"_s, u"Embedded Album"_s, -1).toHex()) + u".jpg"_s);
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.close();

  for (const bool art_embedded : {false, true}) {
    Song song(Song::Source::LocalFile);
    song.set_artist(u"Artist"_s);
    song.set_album(u"Embedded Album"_s);
    song.set_art_embedded(art_embedded);
    song.InitArtManual();
    EXPECT_EQ(art_embedded ? QUrl() : QUrl::fromLocalFile(file.fileName()), song.art_manual());
  }

  EXPECT_TRUE(file.remove());

}

TEST(SongTest, ColumnIndexIsTheIndexInTheColumnList) {

  for (qsizetype i = 0; i < Song::kRowIdColumns.count(); ++i) {
    EXPECT_EQ(i, Song::ColumnIndex(Song::kRowIdColumns.at(i))) << Song::kRowIdColumns.at(i).toStdString();
  }
  EXPECT_EQ(0, Song::ColumnIndex(u"ROWID"_s));
  EXPECT_EQ(-1, Song::ColumnIndex(u"no_such_column"_s));

}

// Regression test: the hash used the lowercase strings, which can be different for strings which are equal in the case insensitive compare of IsSimilar, so removing the duplicates of a playlist didn't remove them.
TEST(SongTest, HashSimilarIsEqualForSimilarSongs) {

  Song song1;
  song1.set_title(u"ΟΔΥΣΣΕΥΣ"_s);
  song1.set_artist(u"\u00B5-Ziq"_s);
  song1.set_album(u"Lo\u017Ft"_s);

  Song song2;
  song2.set_title(u"Οδυσσευς"_s);
  song2.set_artist(u"\u03BC-ziq"_s);
  song2.set_album(u"lost"_s);

  ASSERT_TRUE(song1.IsSimilar(song2));
  EXPECT_EQ(HashSimilar(song1), HashSimilar(song2));

}

// Regression test: metadata without a title, like the discovered stream information or only a bitrate, cleared the title, artist and album of a radio stream.
TEST(SongTest, EngineMetadataWithoutTitleKeepsRadioSong) {

  Song song(Song::Source::Stream);
  song.set_url(QUrl(u"https://example.com/stream"_s));
  song.set_title(u"Title"_s);
  song.set_artist(u"Artist"_s);
  song.set_album(u"Album"_s);

  EngineMetadata stream_information;
  stream_information.filetype = Song::FileType::MPEG;
  stream_information.samplerate = 44100;
  stream_information.bitrate = 192;
  EXPECT_TRUE(song.MergeFromEngineMetadata(stream_information));

  EXPECT_EQ(u"Title"_s, song.title());
  EXPECT_EQ(u"Artist"_s, song.artist());
  EXPECT_EQ(u"Album"_s, song.album());
  EXPECT_EQ(Song::FileType::MPEG, song.filetype());
  EXPECT_EQ(44100, song.samplerate());
  EXPECT_EQ(192, song.bitrate());

  // An artist without a title only changes the artist.
  EngineMetadata artist_metadata;
  artist_metadata.artist = u"New artist"_s;
  EXPECT_FALSE(song.MergeFromEngineMetadata(artist_metadata));
  EXPECT_EQ(u"Title"_s, song.title());
  EXPECT_EQ(u"New artist"_s, song.artist());
  EXPECT_EQ(u"Album"_s, song.album());

}

// The variable bitrate reported while playing is kept apart from the bitrate of the song.
TEST(SongTest, VariableBitrateFromEngineDoesNotChangeBitrate) {

  Song song(Song::Source::LocalFile);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 1000);
  song.set_bitrate(900);
  EXPECT_EQ(-1, song.variable_bitrate());

  Song playing_song = song;
  EngineMetadata engine_metadata;
  engine_metadata.variable_bitrate = 1100;
  EXPECT_TRUE(playing_song.MergeFromEngineMetadata(engine_metadata));
  EXPECT_EQ(900, playing_song.bitrate());
  EXPECT_EQ(1100, playing_song.variable_bitrate());
  EXPECT_TRUE(playing_song.IsEqual(song));

}

// The artist and album of the previous song on a radio stream are not kept for a new title without them.
TEST(SongTest, EngineMetadataWithTitleClearsPreviousRadioSong) {

  Song song(Song::Source::Stream);
  song.set_url(QUrl(u"https://example.com/stream"_s));
  song.set_title(u"Title"_s);
  song.set_artist(u"Artist"_s);
  song.set_album(u"Album"_s);

  EngineMetadata title_metadata;
  title_metadata.title = u"New title"_s;
  EXPECT_FALSE(song.MergeFromEngineMetadata(title_metadata));
  EXPECT_EQ(u"New title"_s, song.title());
  EXPECT_TRUE(song.artist().isEmpty());
  EXPECT_TRUE(song.album().isEmpty());

}

// Regression test: the share URL of a stream contained its credentials, and it's sent to ListenBrainz.
TEST(SongTest, ShareURLIsWithoutCredentials) {

  const QList<Song::Source> sources = QList<Song::Source>() << Song::Source::Stream << Song::Source::SomaFM << Song::Source::RadioParadise << Song::Source::RadioBrowser;
  for (const Song::Source source : sources) {
    Song song(source);
    song.set_url(QUrl(u"http://user:secret@radio.example.com:8000/stream.mp3?token=abc#fragment"_s));
    EXPECT_EQ(u"http://radio.example.com:8000/stream.mp3"_s, song.ShareURL());
  }

  Song song(Song::Source::Tidal);
  song.set_song_id(u"123"_s);
  EXPECT_EQ(u"https://tidal.com/track/123"_s, song.ShareURL());

}

}  // namespace
