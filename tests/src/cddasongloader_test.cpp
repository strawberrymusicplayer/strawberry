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

#include <memory>

#include <gst/gst.h>

#include <QElapsedTimer>
#include <QMap>
#include <QSignalSpy>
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

// Regression test: the songs of a CD which was removed while loading the tags were shown again when MusicBrainz replied.
TEST_F(CDDASongLoaderTest, CancelledTagsAreNotUsed) {

  song_loader_.CancelLoadingTags();
  FinishMusicBrainz(MusicBrainzClient::ResultList());
  FinishMusicBrainz(MusicBrainzClient::ResultList(), u"offline"_s);

  EXPECT_EQ(QStringList(), events_);

}

// A CD with two tracks which is never read, like a drive which doesn't respond.
void InitSourceClass(gpointer source_class, gpointer data) {

  Q_UNUSED(data)

  GstElementClass *element_class = GST_ELEMENT_CLASS(source_class);
  gst_element_class_set_static_metadata(element_class, "Test CD source", "Source", "Test CD source", "Strawberry");
  element_class->query = [](GstElement *element, GstQuery *query) -> gboolean {
    Q_UNUSED(element)
    if (GST_QUERY_TYPE(query) != GST_QUERY_DURATION) return FALSE;
    gst_query_set_duration(query, gst_format_get_by_nick("track"), 2);
    return TRUE;
  };

}

void InitSource(GTypeInstance *instance, gpointer source_class) {
  Q_UNUSED(source_class)
  gst_element_add_pad(GST_ELEMENT(instance), gst_pad_new("src", GST_PAD_SRC));
}

// Regression test: deleting the loader waited until the whole disc was read, which blocked the GUI when the CD was removed or the application was closed.
TEST(CDDASongLoaderAbortTest, DeletingLoaderAbortsLoading) {

  gst_init(nullptr, nullptr);
  if (gst_format_get_by_nick("track") == GST_FORMAT_UNDEFINED) {
    gst_format_register("track", "CD track");
  }
  const GType source_type = g_type_register_static_simple(GST_TYPE_ELEMENT, "TestCDSource", sizeof(GstElementClass), InitSourceClass, sizeof(GstElement), InitSource, static_cast<GTypeFlags>(0));
  ASSERT_TRUE(gst_element_register(nullptr, "cdiocddasrc", GST_RANK_NONE, source_type));

  std::unique_ptr<CDDASongLoader> song_loader = std::make_unique<CDDASongLoader>(QUrl());
  QSignalSpy spy(&*song_loader, &CDDASongLoader::SongsLoaded);
  song_loader->LoadSongs();
  ASSERT_TRUE(spy.wait(10000));
  ASSERT_TRUE(song_loader->IsActive());

  QElapsedTimer timer;
  timer.start();
  song_loader.reset();
  EXPECT_LT(timer.elapsed(), 3000);

}

}  // namespace
