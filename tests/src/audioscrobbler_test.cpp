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

#include <QByteArray>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "core/settings.h"
#include "core/song.h"
#include "constants/scrobblersettings.h"
#include "scrobbler/audioscrobbler.h"
#include "scrobbler/scrobblerservice.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

// Records the songs now playing, like the services do to know which song to send love for.
class TestScrobblerService : public ScrobblerService {
 public:
  explicit TestScrobblerService(const SharedPtr<ScrobblerSettingsService> settings) : ScrobblerService(u"Test"_s, nullptr, settings, nullptr) {}

  void ReloadSettings() override {}
  bool authentication_required() const override { return false; }
  bool use_authorization_header() const override { return false; }
  QByteArray authorization_header() const override { return QByteArray(); }
  bool enabled() const override { return true; }
  void UpdateNowPlaying(const Song &song) override {
    song_playing = song;
    ++now_playing_updates;
  }
  void ClearPlaying() override { song_playing = Song(); }
  void Scrobble(const Song &song) override { Q_UNUSED(song) }
  void Start(const bool initial) override { Q_UNUSED(initial) }
  void Stop() override {}
  void WriteCache() override {}

  Song song_playing;
  int now_playing_updates = 0;
};

Song MakeSong(const QString &artist, const QString &title) {
  Song song(Song::Source::Collection);
  song.Init(title, artist, u"Album"_s, 123);
  song.set_url(QUrl(u"file:///"_s + title));
  return song;
}

class AudioScrobblerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings s;
    s.remove(QLatin1String(ScrobblerSettings::kSettingsGroup));
    s.beginGroup(ScrobblerSettings::kSettingsGroup);
    s.setValue(ScrobblerSettings::kEnabled, true);
    s.endGroup();
    scrobbler_.ReloadSettings();
    service_ = make_shared<TestScrobblerService>(scrobbler_.settings());
    scrobbler_.AddService(service_);
  }

  AudioScrobbler scrobbler_;
  SharedPtr<TestScrobblerService> service_;
};

TEST_F(AudioScrobblerTest, UpdatesNowPlayingForSongWithGoodMetadata) {

  scrobbler_.UpdateNowPlaying(MakeSong(u"Artist"_s, u"First"_s));

  EXPECT_EQ(u"First"_s, service_->song_playing.title());

}

// Regression test: a song without good metadata left the previous song as now playing, so love was sent for the previous song.
TEST_F(AudioScrobblerTest, SongWithoutGoodMetadataClearsPreviousSong) {

  scrobbler_.UpdateNowPlaying(MakeSong(u"Artist"_s, u"First"_s));
  ASSERT_TRUE(service_->song_playing.is_valid());

  scrobbler_.UpdateNowPlaying(MakeSong(QString(), u"Second"_s));

  EXPECT_FALSE(service_->song_playing.is_valid());

}

// Regression test: a song played while scrobbling was switched off left the previous song as now playing, so love was sent for the previous song.
TEST_F(AudioScrobblerTest, SongWhileSwitchedOffClearsPreviousSong) {

  scrobbler_.UpdateNowPlaying(MakeSong(u"Artist"_s, u"First"_s));
  scrobbler_.ToggleScrobbling();
  ASSERT_FALSE(scrobbler_.enabled());

  scrobbler_.UpdateNowPlaying(MakeSong(u"Artist"_s, u"Second"_s));
  EXPECT_FALSE(service_->song_playing.is_valid());

  scrobbler_.ToggleScrobbling();
  ASSERT_TRUE(scrobbler_.enabled());
  scrobbler_.UpdateNowPlaying(MakeSong(u"Artist"_s, u"Third"_s));
  EXPECT_EQ(u"Third"_s, service_->song_playing.title());

}

// The song can still be scrobbled when scrobbling is switched on again while it's playing.
TEST_F(AudioScrobblerTest, SwitchingOffAndOnKeepsCurrentSong) {

  QSignalSpy spy(&scrobbler_, &AudioScrobbler::SwitchedOnWhilePlaying);

  scrobbler_.UpdateNowPlaying(MakeSong(u"Artist"_s, u"First"_s));
  scrobbler_.ToggleScrobbling();
  scrobbler_.ToggleScrobbling();
  ASSERT_TRUE(scrobbler_.enabled());

  EXPECT_EQ(u"First"_s, service_->song_playing.title());
  // Updating it again would restart the time of the song.
  EXPECT_EQ(1, service_->now_playing_updates);
  EXPECT_EQ(0, spy.count());

}

// Regression test: a song which was playing when scrobbling was switched on wasn't sent as now playing, and it couldn't be loved or scrobbled.
TEST_F(AudioScrobblerTest, SwitchingOnUpdatesNowPlaying) {

  QSignalSpy spy(&scrobbler_, &AudioScrobbler::SwitchedOnWhilePlaying);

  scrobbler_.ToggleScrobbling();
  ASSERT_FALSE(scrobbler_.enabled());
  scrobbler_.UpdateNowPlaying(MakeSong(u"Artist"_s, u"First"_s));
  scrobbler_.UpdateNowPlaying(MakeSong(u"Artist"_s, u"Second"_s));
  EXPECT_EQ(0, service_->now_playing_updates);

  scrobbler_.ToggleScrobbling();
  ASSERT_TRUE(scrobbler_.enabled());
  EXPECT_EQ(u"Second"_s, service_->song_playing.title());
  EXPECT_EQ(1, service_->now_playing_updates);
  ASSERT_EQ(1, spy.count());
  EXPECT_EQ(u"Second"_s, spy.first().value(0).value<Song>().title());

}

TEST_F(AudioScrobblerTest, SwitchingOnInSettingsUpdatesNowPlaying) {

  scrobbler_.ToggleScrobbling();
  ASSERT_FALSE(scrobbler_.enabled());
  scrobbler_.UpdateNowPlaying(MakeSong(u"Artist"_s, u"First"_s));

  Settings s;
  s.beginGroup(ScrobblerSettings::kSettingsGroup);
  s.setValue(ScrobblerSettings::kEnabled, true);
  s.endGroup();
  scrobbler_.ReloadSettings();
  EXPECT_EQ(u"First"_s, service_->song_playing.title());

  // Saving other settings doesn't update it again.
  scrobbler_.ReloadSettings();
  EXPECT_EQ(1, service_->now_playing_updates);

}

TEST_F(AudioScrobblerTest, SwitchingOnAfterStoppingDoesNotUpdateNowPlaying) {

  scrobbler_.ToggleScrobbling();
  scrobbler_.UpdateNowPlaying(MakeSong(u"Artist"_s, u"First"_s));
  scrobbler_.ClearPlaying();
  scrobbler_.ToggleScrobbling();
  ASSERT_TRUE(scrobbler_.enabled());

  EXPECT_FALSE(service_->song_playing.is_valid());
  EXPECT_EQ(0, service_->now_playing_updates);

}

// Regression test: love was enabled for songs from sources which are not scrobbled, but the services don't know these songs, so nothing was sent.
TEST_F(AudioScrobblerTest, CanOnlyScrobbleSongsKnownByServices) {

  Settings s;
  s.beginGroup(ScrobblerSettings::kSettingsGroup);
  s.setValue(ScrobblerSettings::kSources, QStringList() << Song::TextForSource(Song::Source::LocalFile));
  s.endGroup();
  scrobbler_.ReloadSettings();

  Song song = MakeSong(u"Artist"_s, u"First"_s);
  song.set_source(Song::Source::LocalFile);
  EXPECT_TRUE(scrobbler_.CanScrobble(song));
  scrobbler_.UpdateNowPlaying(song);
  EXPECT_TRUE(service_->song_playing.is_valid());

  // The source is not scrobbled.
  const Song collection_song = MakeSong(u"Artist"_s, u"Second"_s);
  EXPECT_FALSE(scrobbler_.CanScrobble(collection_song));
  scrobbler_.UpdateNowPlaying(collection_song);
  EXPECT_FALSE(service_->song_playing.is_valid());

  EXPECT_FALSE(scrobbler_.CanScrobble(Song()));
  scrobbler_.ToggleScrobbling();
  EXPECT_FALSE(scrobbler_.CanScrobble(song));

}

}  // namespace
