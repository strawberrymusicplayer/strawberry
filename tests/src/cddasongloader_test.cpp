/*
 * Strawberry Music Player
 * Copyright 2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QMap>
#include <QString>
#include <QStringList>
#include <QUrl>

#include "constants/timeconstants.h"
#include "core/song.h"
#include "device/cddasongloader.h"
#include "tagfetcher/musicbrainzclient.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// No events are processed, so nothing is requested from MusicBrainz, the result is set by the tests.
class CDDASongLoaderTest : public ::testing::Test {
 protected:
  CDDASongLoaderTest() : song_loader_(QUrl()) {}

  void SetUp() override {

    QObject::connect(&song_loader_, &CDDASongLoader::SongsUpdated, &song_loader_, [this](const SongList &songs) { events_ << u"updated"_s; songs_ = songs; });
    QObject::connect(&song_loader_, &CDDASongLoader::LoadError, &song_loader_, [this](const QString &error) { events_ << u"error "_s + error; });
    QObject::connect(&song_loader_, &CDDASongLoader::LoadingFinished, &song_loader_, [this]() { events_ << u"finished"_s; });

    // The first song has CD-Text, but not the second.
    QMap<int, Song> songs;
    for (int track = 1; track <= 2; ++track) {
      Song song(Song::Source::CDDA);
      song.set_valid(true);
      song.set_track(track);
      song.set_title(track == 1 ? u"CD-Text title"_s : u"Track 2"_s);
      song.set_length_nanosec(track * 60 * kNsecPerSec);
      songs.insert(track, song);
    }
    Q_EMIT song_loader_.LoadTagsFromMusicBrainz(u"disc"_s, songs);

  }

  void FinishMusicBrainz(const MusicBrainzClient::ResultList &results, const QString &error = QString()) {

    MusicBrainzClient *musicbrainz_client = song_loader_.findChild<MusicBrainzClient*>();
    ASSERT_TRUE(musicbrainz_client);
    Q_EMIT musicbrainz_client->DiscIdFinished(u"disc"_s, results, error);

  }

  void ExpectSongsFromDisc() const {

    ASSERT_EQ(2, songs_.count());
    EXPECT_EQ(u"CD-Text title"_s, songs_[0].title());
    EXPECT_EQ(60 * kNsecPerSec, songs_[0].length_nanosec());
    EXPECT_EQ(u"Track 2"_s, songs_[1].title());
    EXPECT_EQ(120 * kNsecPerSec, songs_[1].length_nanosec());

  }

  CDDASongLoader song_loader_;
  QStringList events_;
  SongList songs_;
};

// Regression test: the lengths and the CD-Text read from the disc were dropped when MusicBrainz didn't know the disc.
TEST_F(CDDASongLoaderTest, SongsAreUpdatedWhenDiscIsNotFound) {

  FinishMusicBrainz(MusicBrainzClient::ResultList());

  EXPECT_EQ(QStringList() << u"updated"_s << u"finished"_s, events_);
  ExpectSongsFromDisc();

}

// Regression test: they were also dropped when MusicBrainz could not be reached.
TEST_F(CDDASongLoaderTest, SongsAreUpdatedWhenMusicBrainzFails) {

  FinishMusicBrainz(MusicBrainzClient::ResultList(), u"offline"_s);

  EXPECT_EQ(QStringList() << u"updated"_s << u"error offline"_s << u"finished"_s, events_);
  ExpectSongsFromDisc();

}

TEST_F(CDDASongLoaderTest, TagsFromMusicBrainzAreUsed) {

  MusicBrainzClient::Result result;
  result.track_ = 1;
  result.title_ = u"MusicBrainz title"_s;
  result.duration_msec_ = 1000;
  FinishMusicBrainz(MusicBrainzClient::ResultList() << result);

  EXPECT_EQ(QStringList() << u"updated"_s << u"finished"_s, events_);
  ASSERT_EQ(2, songs_.count());
  EXPECT_EQ(u"MusicBrainz title"_s, songs_[0].title());
  // The length from the disc is kept.
  EXPECT_EQ(60 * kNsecPerSec, songs_[0].length_nanosec());
  EXPECT_EQ(u"Track 2"_s, songs_[1].title());

}

}  // namespace
