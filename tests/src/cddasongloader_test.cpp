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

#include <glib-object.h>
#include <gst/gst.h>
#include <gst/audio/gstaudiocdsrc.h>

#include <QElapsedTimer>
#include <QList>
#include <QMap>
#include <QSignalSpy>
#include <QString>
#include <QThread>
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

// A CD with two tracks with CD-Text, which is read without any delay.
void InitFastSourceClass(gpointer source_class, gpointer data) {

  Q_UNUSED(data)

  gst_element_class_set_static_metadata(GST_ELEMENT_CLASS(source_class), "Fast test CD source", "Source", "Fast test CD source", "Strawberry");
  GstAudioCdSrcClass *cd_source_class = GST_AUDIO_CD_SRC_CLASS(source_class);
  cd_source_class->open = [](GstAudioCdSrc *source, const gchar *device) -> gboolean {
    Q_UNUSED(device)
    for (guint number = 1; number <= 2; ++number) {
      GstAudioCdSrcTrack track = {};
      track.is_audio = TRUE;
      track.num = number;
      track.start = (number - 1) * 75 * 60;
      track.end = (number * 75 * 60) - 1;
      track.tags = gst_tag_list_new(GST_TAG_TITLE, number == 1 ? "First" : "Second", GST_TAG_ARTIST, "Artist", GST_TAG_ALBUM, "Album", nullptr);
      if (!gst_audio_cd_src_add_track(source, &track)) return FALSE;
    }
    return TRUE;
  };
  cd_source_class->close = [](GstAudioCdSrc *source) { Q_UNUSED(source) };
  cd_source_class->read_sector = [](GstAudioCdSrc *source, gint sector) -> GstBuffer* {
    Q_UNUSED(source)
    Q_UNUSED(sector)
    return gst_buffer_new_allocate(nullptr, 2352, nullptr);
  };

}

// Regression test: the source was started before it was linked, so when the drive was fast it stopped, and no lengths or tags were read.
TEST(CDDASongLoaderFastDriveTest, LengthsAndTagsAreRead) {

  gst_init(nullptr, nullptr);
  const GType source_type = g_type_register_static_simple(GST_TYPE_AUDIO_CD_SRC, "FastTestCDSource", sizeof(GstAudioCdSrcClass), InitFastSourceClass, sizeof(GstAudioCdSrc), nullptr, static_cast<GTypeFlags>(0));
  ASSERT_TRUE(gst_element_register(nullptr, "cdiocddasrc", GST_RANK_NONE, source_type));

  CDDASongLoader song_loader{QUrl()};
  SongList songs;
  QObject::connect(&song_loader, &CDDASongLoader::SongsUpdated, &song_loader, [&songs](const SongList &updated_songs) { songs = updated_songs; });
  // This is called in the thread of the loader, so the source has time to read the disc before the loader continues.
  QObject::connect(&song_loader, &CDDASongLoader::SongsLoaded, &song_loader, []() { QThread::msleep(200); }, Qt::DirectConnection);
  QSignalSpy spy(&song_loader, &CDDASongLoader::LoadingFinished);
  QElapsedTimer timer;
  timer.start();
  song_loader.LoadSongs();
  ASSERT_TRUE(spy.wait(20000));
  EXPECT_LT(timer.elapsed(), 4000);

  ASSERT_EQ(2, songs.count());
  EXPECT_EQ(u"First"_s, songs[0].title());
  EXPECT_EQ(u"Second"_s, songs[1].title());
  EXPECT_EQ(u"Album"_s, songs[1].album());
  EXPECT_EQ(60 * kNsecPerSec, songs[0].length_nanosec());
  EXPECT_EQ(60 * kNsecPerSec, songs[1].length_nanosec());

}

// A CD with a data track of ten minutes before two audio tracks.
void InitMixedSourceClass(gpointer source_class, gpointer data) {

  InitFastSourceClass(source_class, data);

  GST_AUDIO_CD_SRC_CLASS(source_class)->open = [](GstAudioCdSrc *source, const gchar *device) -> gboolean {
    Q_UNUSED(device)
    const QList<gint> track_starts = QList<gint>() << 0 << 75 * 600 << 75 * 660 << 75 * 780;
    for (int i = 0; i < 3; ++i) {
      GstAudioCdSrcTrack track = {};
      track.is_audio = i > 0;
      track.num = static_cast<guint>(i + 1);
      track.start = static_cast<guint>(track_starts.at(i));
      track.end = static_cast<guint>(track_starts.at(i + 1) - 1);
      if (!gst_audio_cd_src_add_track(source, &track)) return FALSE;
    }
    return TRUE;
  };

}

// Regression test: MusicBrainz also counts the data track, so each song got the title of the track before it.
TEST(CDDASongLoaderMixedDiscTest, TagsAreForTheRightTracks) {

  gst_init(nullptr, nullptr);
  const GType source_type = g_type_register_static_simple(GST_TYPE_AUDIO_CD_SRC, "MixedTestCDSource", sizeof(GstAudioCdSrcClass), InitMixedSourceClass, sizeof(GstAudioCdSrc), nullptr, static_cast<GTypeFlags>(0));
  ASSERT_TRUE(gst_element_register(nullptr, "cdiocddasrc", GST_RANK_NONE, source_type));

  CDDASongLoader song_loader{QUrl()};
  MusicBrainzClient *musicbrainz_client = song_loader.findChild<MusicBrainzClient*>();
  ASSERT_TRUE(musicbrainz_client);
  SongList songs;
  QObject::connect(&song_loader, &CDDASongLoader::SongsUpdated, &song_loader, [&songs](const SongList &updated_songs) { songs = updated_songs; });
  // The request is cancelled before it's sent, and answered here.
  QObject::connect(&song_loader, &CDDASongLoader::LoadTagsFromMusicBrainz, &song_loader, [musicbrainz_client](const QString &disc_id) {
    musicbrainz_client->CancelDiscIdRequest(disc_id);
    const QStringList titles = QStringList() << u"[data track]"_s << u"First"_s << u"Second"_s;
    MusicBrainzClient::ResultList results;
    for (int i = 0; i < titles.count(); ++i) {
      MusicBrainzClient::Result result;
      result.track_ = i + 1;
      result.title_ = titles.at(i);
      results << result;
    }
    Q_EMIT musicbrainz_client->DiscIdFinished(disc_id, results, QString());
  });
  QSignalSpy spy(&song_loader, &CDDASongLoader::LoadingFinished);
  song_loader.LoadSongs();
  ASSERT_TRUE(spy.wait(20000));

  ASSERT_EQ(2, songs.count());
  EXPECT_EQ(u"First"_s, songs[0].title());
  EXPECT_EQ(u"Second"_s, songs[1].title());
  EXPECT_EQ(60 * kNsecPerSec, songs[0].length_nanosec());
  EXPECT_EQ(120 * kNsecPerSec, songs[1].length_nanosec());
  // The audio tracks are numbered from 1 when playing.
  EXPECT_EQ(1, songs[0].track());
  EXPECT_EQ(QUrl(u"cdda://1a"_s), songs[0].url());
  EXPECT_EQ(2, songs[1].track());
  EXPECT_EQ(QUrl(u"cdda://2a"_s), songs[1].url());

}

}  // namespace
