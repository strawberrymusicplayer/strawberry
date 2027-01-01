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

#include "gtest_include.h"

#include <gst/gst.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QString>
#include <QTemporaryDir>
#include <QThread>
#include <QTranslator>
#include <QTimer>
#include <QUrl>
#include <QScopeGuard>

#include "includes/shared_ptr.h"
#include "core/database.h"
#include "core/player.h"
#include "core/song.h"
#include "core/taskmanager.h"
#include "core/urlhandlers.h"
#include "engine/enginebase.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "covermanager/albumcoverloader.h"
#include "covermanager/currentalbumcoverloader.h"
#include "playlist/playlist.h"
#include "playlist/playlistbackend.h"
#include "playlist/playlistitem.h"
#include "playlist/playlistcontainer.h"
#include "playlist/playlistmanager.h"
#include "playlist/playlistsequence.h"
#include "tagger/taggerclient.h"
#include "discord/discordrichpresence.h"
#include "discord/discordrpc.h"
#include "discord/discordpresence.h"
#include "settings/settings.h"
#include "constants/notificationssettings.h"
#include "mock_settingsprovider.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

constexpr qint64 kNsecPerSec = 1'000'000'000LL;

// Plays, the position can be set.
class TestEngine : public EngineBase {
 public:
  bool Init() override { return true; }
  State state() const override { return State::Playing; }
  bool Play(const bool pause, const quint64 offset_nanosec) override {
    Q_UNUSED(pause)
    Q_UNUSED(offset_nanosec)
    return true;
  }
  void Stop(const bool stop_after = false) override { Q_UNUSED(stop_after) }
  void Pause() override {}
  void Unpause() override {}
  void Seek(const quint64 offset_nanosec) override { Q_UNUSED(offset_nanosec) }
  void SetVolumeSW(const uint percent) override { Q_UNUSED(percent) }
  void SetMuteSW(const bool mute) override { Q_UNUSED(mute) }
  qint64 position_nanosec() const override { return position_nanosec_; }
  qint64 length_nanosec() const override { return length_nanosec_; }
  OutputDetailsList GetOutputsList() const override { return OutputDetailsList(); }
  bool ValidOutput(const QString &output) override {
    Q_UNUSED(output)
    return true;
  }
  QString DefaultOutput() const override { return QString(); }
  bool CustomDeviceSupport(const QString &output) const override {
    Q_UNUSED(output)
    return false;
  }
  bool ALSADeviceSupport(const QString &output) const override {
    Q_UNUSED(output)
    return false;
  }
  bool ExclusiveModeSupport(const QString &output) const override {
    Q_UNUSED(output)
    return false;
  }
  bool FadingSupport(const QString &output) const override {
    Q_UNUSED(output)
    return false;
  }

  using EngineBase::media_url_;

  qint64 position_nanosec_ = 0;
  qint64 length_nanosec_ = 300 * kNsecPerSec;
};

// Not connected to Discord, the presences which are sent are kept.
class TestDiscordRPC : public DiscordRPC {
 public:
  using DiscordRPC::DiscordRPC;
  void UpdatePresence(const DiscordPresence &presence) override { presences << presence; }
  QList<DiscordPresence> presences;
};

// A language where the album is in front of the other text.
class AlbumFirstTranslator : public QTranslator {
 public:
  QString translate(const char *context, const char *source_text, const char *disambiguation, const int n) const override {
    Q_UNUSED(context)
    Q_UNUSED(disambiguation)
    Q_UNUSED(n)
    return qstrcmp(source_text, "on %1") == 0 ? u"%1 album"_s : QString();
  }
  bool isEmpty() const override { return false; }
};

Song MakeSong(const QString &title, const QString &url) {

  Song song(Song::Source::LocalFile);
  song.Init(title, u"Artist"_s, u"Album"_s, 300 * kNsecPerSec);
  song.set_url(QUrl(url));
  return song;

}

}  // namespace

// At file scope, since it's a friend of Player and DiscordRichPresence.
class DiscordRichPresenceTest : public ::testing::Test {
 protected:
  DiscordRichPresenceTest()
      : tagger_client_(new TaggerClient()),
        tagger_client_thread_(new QThread()),
        sequence_(nullptr, new DummySettingsProvider) {
    tagger_client_->moveToThread(tagger_client_thread_);
    tagger_client_thread_->start();
  }

  ~DiscordRichPresenceTest() override {
    tagger_client_thread_->exit();
    tagger_client_thread_->wait(5000);
    delete tagger_client_thread_;
  }

  void SetUp() override {

    gst_init(nullptr, nullptr);
    ASSERT_TRUE(temp_dir_.isValid());

    task_manager_ = make_shared<TaskManager>();
    url_handlers_ = make_shared<UrlHandlers>();
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    collection_backend_ = make_shared<CollectionBackend>();
    collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    playlist_backend_ = make_shared<PlaylistBackend>(database_, tagger_client_, collection_backend_);
    current_albumcover_loader_ = make_shared<CurrentAlbumCoverLoader>(make_shared<AlbumCoverLoader>(tagger_client_));

    playlist_manager_ = make_shared<PlaylistManager>(task_manager_, tagger_client_, url_handlers_, playlist_backend_, collection_backend_, current_albumcover_loader_);
    playlist_manager_->Init(&sequence_, &playlist_container_);
    player_ = make_shared<Player>(task_manager_, url_handlers_, playlist_manager_);
    engine_ = make_shared<TestEngine>();
    player_->engine_ = engine_;

    // Discord is disabled in the settings, so it's not connected to Discord, the presence is not sent without a connection.
    rich_presence_ = std::make_unique<DiscordRichPresence>(player_, playlist_manager_);
    discord_rpc_ = new TestDiscordRPC(u"1"_s, &*rich_presence_);
    rich_presence_->discord_rpc_ = discord_rpc_;

  }

  void TearDown() override {
    rich_presence_.reset();
    player_.reset();
    playlist_manager_.reset();
    QCoreApplication::processEvents();
    database_->Close();
  }

  // The song is loaded by the engine right away.
  void CurrentSongChanged(const Song &song) {
    engine_->media_url_ = song.url();
    rich_presence_->CurrentSongChanged(song);
  }
  // The engine still has the previous song.
  void CurrentSongChangedBeforeLoading(const Song &song) { rich_presence_->CurrentSongChanged(song); }
  void EngineStateChanged(const EngineBase::State state) { rich_presence_->EngineStateChanged(state); }
  void SetEnabled(const bool enabled) { rich_presence_->discord_rpc_ = enabled ? discord_rpc_ : nullptr; }
  void DiscordReady() { rich_presence_->DiscordReady(); }
  void Seeked(const qint64 seconds) { rich_presence_->Seeked(seconds * 1'000'000LL); }

  // The song plays for the seconds.
  void Play(const qint64 seconds) {
    Elapse(seconds);
    engine_->position_nanosec_ += seconds * kNsecPerSec;
  }

  // The seconds elapsed for the presence.
  void Elapse(const qint64 seconds) { rich_presence_->activity_.start_timestamp -= seconds; }

  // The position is taken from the engine, after the delay.
  bool ResyncPosition() {
    if (!rich_presence_->timer_resync_position_->isActive()) return false;
    rich_presence_->timer_resync_position_->stop();
    rich_presence_->ResyncPosition();
    return true;
  }

  // The position is compared with the time elapsed, at an interval while playing.
  bool CheckPosition() {
    if (!rich_presence_->timer_check_position_->isActive()) return false;
    rich_presence_->CheckPosition();
    return true;
  }

  // The time elapsed shown in Discord, it can be a second more when the clock passed to the next second meanwhile.
  qint64 ElapsedSeconds() const {
    return QDateTime::currentSecsSinceEpoch() - (rich_presence_->activity_.start_timestamp - rich_presence_->activity_.seek_secs);
  }

  QString Title() const { return rich_presence_->activity_.title; }

  QTemporaryDir temp_dir_;
  SharedPtr<TaggerClient> tagger_client_;
  QThread *tagger_client_thread_;
  PlaylistSequence sequence_;
  PlaylistContainer playlist_container_;
  SharedPtr<TaskManager> task_manager_;
  SharedPtr<UrlHandlers> url_handlers_;
  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> collection_backend_;
  SharedPtr<PlaylistBackend> playlist_backend_;
  SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader_;
  SharedPtr<PlaylistManager> playlist_manager_;
  SharedPtr<Player> player_;
  SharedPtr<TestEngine> engine_;
  std::unique_ptr<DiscordRichPresence> rich_presence_;
  TestDiscordRPC *discord_rpc_ = nullptr;
};

// Regression test: when the metadata of the playing song changed, like when its tags were edited, the time elapsed was shown as 0:00 again.
TEST_F(DiscordRichPresenceTest, TagsEditedKeepsTimeElapsed) {

  CurrentSongChanged(MakeSong(u"Title"_s, u"file:///music/song.flac"_s));
  Play(60);
  ASSERT_NEAR(60, ElapsedSeconds(), 1);

  CurrentSongChanged(MakeSong(u"New title"_s, u"file:///music/song.flac"_s));

  EXPECT_EQ(u"New title"_s, Title());
  EXPECT_NEAR(60, ElapsedSeconds(), 1);
  ASSERT_TRUE(ResyncPosition());
  EXPECT_NEAR(60, ElapsedSeconds(), 1);

}

// The same song is restarted or repeated, the position is taken from the engine when it plays the song again.
TEST_F(DiscordRichPresenceTest, SameSongRestartedTakesPositionFromEngine) {

  CurrentSongChanged(MakeSong(u"Title"_s, u"file:///music/song.flac"_s));
  Play(60);

  CurrentSongChanged(MakeSong(u"Title"_s, u"file:///music/song.flac"_s));
  engine_->position_nanosec_ = 2 * kNsecPerSec;
  ASSERT_TRUE(ResyncPosition());

  EXPECT_NEAR(2, ElapsedSeconds(), 1);

}

// Another song starts at 0:00.
TEST_F(DiscordRichPresenceTest, AnotherSongStartsAtZero) {

  CurrentSongChanged(MakeSong(u"Title"_s, u"file:///music/song.flac"_s));
  Play(60);

  CurrentSongChanged(MakeSong(u"Other"_s, u"file:///music/other.flac"_s));

  EXPECT_NEAR(0, ElapsedSeconds(), 1);
  EXPECT_FALSE(ResyncPosition());

}

// A stream is a new song when its title changed.
TEST_F(DiscordRichPresenceTest, StreamTitleChangedStartsAtZero) {

  Song stream = MakeSong(u"Title"_s, u"http://radio.example/stream"_s);
  stream.set_source(Song::Source::Stream);
  engine_->length_nanosec_ = 0;
  CurrentSongChanged(stream);
  Play(60);

  stream.set_title(u"Next title"_s);
  CurrentSongChanged(stream);

  EXPECT_NEAR(0, ElapsedSeconds(), 1);
  EXPECT_FALSE(ResyncPosition());

}

// Regression test: a song from a streaming service is played per song like a local file, it was taken as a radio stream, so the time elapsed was shown as 0:00 again when its metadata changed.
TEST_F(DiscordRichPresenceTest, StreamingServiceSongMetadataChangedKeepsTimeElapsed) {

  Song song = MakeSong(u"Title"_s, u"subsonic://song/1"_s);
  song.set_source(Song::Source::Subsonic);
  CurrentSongChanged(song);
  Play(60);

  song.set_album(u"Other album"_s);
  CurrentSongChanged(song);

  EXPECT_NEAR(60, ElapsedSeconds(), 1);
  ASSERT_TRUE(ResyncPosition());
  EXPECT_NEAR(60, ElapsedSeconds(), 1);

}

// When the metadata of a radio stream changed, but not its title, it's the same song, the position is not taken from the engine, which has the position in the whole stream.
TEST_F(DiscordRichPresenceTest, RadioMetadataChangedWithSameTitleKeepsTimeElapsed) {

  Song stream = MakeSong(u"Title"_s, u"http://radio.example/stream"_s);
  stream.set_source(Song::Source::Stream);
  engine_->length_nanosec_ = 0;
  engine_->position_nanosec_ = 3600 * kNsecPerSec;
  CurrentSongChanged(stream);
  Elapse(60);

  stream.set_album(u"Other album"_s);
  CurrentSongChanged(stream);

  EXPECT_NEAR(60, ElapsedSeconds(), 1);
  EXPECT_FALSE(ResyncPosition());

}

// Regression test: when seeking after the metadata of the song changed, the position was taken from the engine afterwards, which can still have the position before seeking.
TEST_F(DiscordRichPresenceTest, SeekingCancelsTakingPositionFromEngine) {

  CurrentSongChanged(MakeSong(u"Title"_s, u"file:///music/song.flac"_s));
  Play(60);
  CurrentSongChanged(MakeSong(u"New title"_s, u"file:///music/song.flac"_s));

  Seeked(120);

  EXPECT_NEAR(120, ElapsedSeconds(), 1);
  EXPECT_FALSE(ResyncPosition());

}

// Regression test: seeking to the beginning also changes the song, the position was taken from the engine after that, which can still have the position before seeking.
TEST_F(DiscordRichPresenceTest, SeekingToBeginningDoesNotTakePositionFromEngine) {

  // The song is the current song in the playlist, so seeking to the beginning changes it.
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(MakeSong(u"Title"_s, u"file:///music/song.flac"_s)));
  playlist->set_current_row(0);
  ASSERT_EQ(u"Title"_s, Title());
  Play(60);

  // The engine still has the position before seeking.
  player_->SeekTo(0);

  EXPECT_NEAR(0, ElapsedSeconds(), 1);
  EXPECT_FALSE(ResyncPosition());

}

// Regression test: the song was not taken as restarted for a second after seeking, so when it was repeated right after seeking to the end, the time elapsed from before was kept, and the song was shown as finished.
TEST_F(DiscordRichPresenceTest, SongRepeatedAfterSeekingTakesPositionFromEngine) {

  CurrentSongChanged(MakeSong(u"Title"_s, u"file:///music/song.flac"_s));
  Seeked(299);

  // The song is repeated.
  CurrentSongChanged(MakeSong(u"Title"_s, u"file:///music/song.flac"_s));
  engine_->position_nanosec_ = 0;
  ASSERT_TRUE(ResyncPosition());

  EXPECT_NEAR(0, ElapsedSeconds(), 1);

}

// Seeking to the beginning only skips taking the position from the engine for the song changed by seeking, not for a song repeated later.
TEST_F(DiscordRichPresenceTest, SongRepeatedAfterSeekingToBeginningTakesPositionFromEngine) {

  CurrentSongChanged(MakeSong(u"Title"_s, u"file:///music/song.flac"_s));
  Seeked(0);
  QCoreApplication::processEvents();

  CurrentSongChanged(MakeSong(u"Title"_s, u"file:///music/song.flac"_s));

  EXPECT_TRUE(ResyncPosition());

}

// Regression test: changing the status display type in the settings didn't change the presence shown until the next song, pause or seek.
TEST_F(DiscordRichPresenceTest, StatusDisplayTypeChangedSendsPresence) {

  CurrentSongChanged(MakeSong(u"Title"_s, u"file:///music/song.flac"_s));
  Play(60);

  // Discord is enabled, so the connection is kept, it's disabled again for the other tests, which would connect to Discord otherwise.
  const auto disable_discord = qScopeGuard([]() { Settings().remove(QLatin1String(DiscordRPCSettings::kSettingsGroup)); });
  Settings s;
  s.beginGroup(DiscordRPCSettings::kSettingsGroup);
  s.setValue(DiscordRPCSettings::kEnabled, true);
  s.setValue(DiscordRPCSettings::kStatusDisplayType, static_cast<int>(DiscordRPCSettings::StatusDisplayType::Song));
  s.endGroup();
  discord_rpc_->presences.clear();
  rich_presence_->ReloadSettings();

  ASSERT_EQ(1, discord_rpc_->presences.count());
  EXPECT_EQ(static_cast<int>(DiscordRPCSettings::StatusDisplayType::Song), discord_rpc_->presences.first().status_display_type);
  EXPECT_NEAR(60, QDateTime::currentSecsSinceEpoch() - discord_rpc_->presences.first().start_timestamp, 1);

  // Reloading the settings without changes doesn't send it again.
  rich_presence_->ReloadSettings();
  EXPECT_EQ(1, discord_rpc_->presences.count());

}

// Regression test: when Discord was started while a radio stream was playing, or the stream was paused and resumed, the time elapsed was the position in the whole stream, not in the song.
TEST_F(DiscordRichPresenceTest, RadioKeepsTimeElapsedWhenDiscordIsReadyOrResumed) {

  Song stream = MakeSong(u"Title"_s, u"http://radio.example/stream"_s);
  stream.set_source(Song::Source::Stream);
  engine_->length_nanosec_ = 0;
  CurrentSongChanged(stream);
  EngineStateChanged(EngineBase::State::Playing);

  // The title changes after an hour.
  engine_->position_nanosec_ = 3600 * kNsecPerSec;
  stream.set_title(u"Next title"_s);
  CurrentSongChanged(stream);
  Play(60);

  discord_rpc_->presences.clear();
  DiscordReady();
  EXPECT_NEAR(60, ElapsedSeconds(), 1);
  EXPECT_EQ(1, discord_rpc_->presences.count());

  EngineStateChanged(EngineBase::State::Paused);
  EngineStateChanged(EngineBase::State::Playing);
  EXPECT_NEAR(60, ElapsedSeconds(), 1);
  EXPECT_EQ(2, discord_rpc_->presences.count());

}

// A radio stream which was stopped starts at 0:00 when it's played again, also when it has the same title.
TEST_F(DiscordRichPresenceTest, RadioStartsAtZeroAfterStopping) {

  Song stream = MakeSong(u"Title"_s, u"http://radio.example/stream"_s);
  stream.set_source(Song::Source::Stream);
  engine_->length_nanosec_ = 0;
  CurrentSongChanged(stream);
  EngineStateChanged(EngineBase::State::Playing);
  Play(60);

  EngineStateChanged(EngineBase::State::Empty);
  CurrentSongChanged(stream);
  engine_->position_nanosec_ = 0;
  EngineStateChanged(EngineBase::State::Playing);

  EXPECT_NEAR(0, ElapsedSeconds(), 1);

}

// The position of a song which is not a radio stream is taken from the engine when it's resumed.
TEST_F(DiscordRichPresenceTest, ResumedSongTakesPositionFromEngine) {

  CurrentSongChanged(MakeSong(u"Title"_s, u"file:///music/song.flac"_s));
  EngineStateChanged(EngineBase::State::Playing);
  Play(60);
  EngineStateChanged(EngineBase::State::Paused);
  Elapse(30);
  EngineStateChanged(EngineBase::State::Playing);

  EXPECT_NEAR(60, ElapsedSeconds(), 1);

}

// Regression test: an audio file on a web server was handled as a radio stream, so the time it was paused was counted, and the position was wrong when it was seeked while disabled.
TEST_F(DiscordRichPresenceTest, FileOnWebServerTakesPositionFromEngine) {

  Song song = MakeSong(u"Title"_s, u"https://example.com/song.mp3"_s);
  song.set_source(Song::SourceFromURL(song.url()));
  ASSERT_TRUE(song.is_radio());
  CurrentSongChanged(song);
  EngineStateChanged(EngineBase::State::Playing);
  Play(60);

  EngineStateChanged(EngineBase::State::Paused);
  Elapse(30);
  EngineStateChanged(EngineBase::State::Playing);
  EXPECT_NEAR(60, ElapsedSeconds(), 1);

  // It's seeked while disabled, then enabled.
  SetEnabled(false);
  Seeked(200);
  engine_->position_nanosec_ = 200 * kNsecPerSec;
  SetEnabled(true);
  DiscordReady();
  EXPECT_NEAR(200, ElapsedSeconds(), 1);

}

// The title can change when the tags of the file are read, it's still the same song.
TEST_F(DiscordRichPresenceTest, FileOnWebServerTitleChangedKeepsTimeElapsed) {

  Song song = MakeSong(u"https://example.com/song.mp3"_s, u"https://example.com/song.mp3"_s);
  song.set_source(Song::SourceFromURL(song.url()));
  CurrentSongChanged(song);
  EngineStateChanged(EngineBase::State::Playing);
  Play(60);

  song.set_title(u"Title"_s);
  CurrentSongChanged(song);
  EXPECT_NEAR(60, ElapsedSeconds(), 1);

}

// The album is a placeholder in the text, so it can be placed anywhere in the translation.
TEST_F(DiscordRichPresenceTest, AlbumTextCanBeReorderedInTranslation) {

  const Song song = MakeSong(u"Title"_s, u"file:///music/song.flac"_s);
  CurrentSongChanged(song);
  ASSERT_FALSE(discord_rpc_->presences.isEmpty());
  EXPECT_EQ(u"on Album"_s, discord_rpc_->presences.last().large_image_text);

  AlbumFirstTranslator translator;
  ASSERT_TRUE(QCoreApplication::installTranslator(&translator));
  CurrentSongChanged(song);
  QCoreApplication::removeTranslator(&translator);
  EXPECT_EQ(u"Album album"_s, discord_rpc_->presences.last().large_image_text);

}

// Regression test: an audio file on a web server has no length in its metadata, so Discord only got the start time.
TEST_F(DiscordRichPresenceTest, LengthIsTakenFromEngine) {

  CurrentSongChanged(MakeSong(u"Title"_s, u"file:///music/song.flac"_s));
  EngineStateChanged(EngineBase::State::Playing);

  Song song = MakeSong(u"Title"_s, u"https://example.com/song.mp3"_s);
  song.set_source(Song::SourceFromURL(song.url()));
  song.set_length_nanosec(0);

  // The length of the previous song isn't used.
  CurrentSongChangedBeforeLoading(song);
  EXPECT_EQ(0, discord_rpc_->presences.last().end_timestamp);
  discord_rpc_->presences.clear();
  ASSERT_TRUE(ResyncPosition());
  EXPECT_TRUE(discord_rpc_->presences.isEmpty());

  // It's loaded, but the length is not known yet.
  engine_->media_url_ = song.url();
  engine_->length_nanosec_ = 0;
  EngineStateChanged(EngineBase::State::Playing);
  ASSERT_EQ(1, discord_rpc_->presences.count());
  EXPECT_EQ(0, discord_rpc_->presences.last().end_timestamp);

  engine_->length_nanosec_ = 200 * kNsecPerSec;
  engine_->position_nanosec_ = 1 * kNsecPerSec;
  ASSERT_TRUE(ResyncPosition());
  ASSERT_EQ(2, discord_rpc_->presences.count());
  EXPECT_EQ(200, discord_rpc_->presences.last().end_timestamp - discord_rpc_->presences.last().start_timestamp);
  EXPECT_NEAR(1, ElapsedSeconds(), 1);

  // The length is known, so it's not checked again.
  EXPECT_FALSE(ResyncPosition());

}

// Regression test: when only the length of the playing song changed, like when its stream URL was loaded, the length was not sent.
TEST_F(DiscordRichPresenceTest, LengthChangedKeepsTimeElapsedAndSendsPresence) {

  engine_->length_nanosec_ = 0;
  Song song = MakeSong(u"Title"_s, u"tidal:1"_s);
  song.set_source(Song::Source::Tidal);
  song.set_length_nanosec(0);
  CurrentSongChanged(song);
  EngineStateChanged(EngineBase::State::Playing);
  Play(60);
  discord_rpc_->presences.clear();

  song.set_length_nanosec(200 * kNsecPerSec);
  Q_EMIT playlist_manager_->CurrentSongMetadataChanged(song);
  ASSERT_EQ(1, discord_rpc_->presences.count());
  EXPECT_EQ(200, discord_rpc_->presences.last().end_timestamp - discord_rpc_->presences.last().start_timestamp);
  EXPECT_NEAR(60, ElapsedSeconds(), 1);

  // Other minor changes, like the play count, don't send it again.
  song.set_playcount(1);
  Q_EMIT playlist_manager_->CurrentSongMetadataChanged(song);
  EXPECT_EQ(1, discord_rpc_->presences.count());

}

// A radio stream has no length, so the time the title started is kept when the length is checked later.
TEST_F(DiscordRichPresenceTest, RadioKeepsTimeElapsedWhenLengthIsChecked) {

  engine_->length_nanosec_ = 0;
  Song stream = MakeSong(u"Title"_s, u"http://radio.example/stream"_s);
  stream.set_source(Song::Source::Stream);
  stream.set_length_nanosec(0);
  CurrentSongChanged(stream);
  EngineStateChanged(EngineBase::State::Playing);
  engine_->position_nanosec_ = 3600 * kNsecPerSec;
  Elapse(60);
  discord_rpc_->presences.clear();

  ASSERT_TRUE(ResyncPosition());
  EXPECT_TRUE(discord_rpc_->presences.isEmpty());
  EXPECT_NEAR(60, ElapsedSeconds(), 1);

}

// Regression test: when a radio stream was played again while disabled, the time elapsed was from before it was played again when it was enabled.
TEST_F(DiscordRichPresenceTest, RadioPlayedAgainWhileDisabledStartsAtZero) {

  engine_->length_nanosec_ = 0;
  Song stream = MakeSong(u"Title"_s, u"http://radio.example/stream"_s);
  stream.set_source(Song::Source::Stream);
  stream.set_length_nanosec(0);
  CurrentSongChanged(stream);
  EngineStateChanged(EngineBase::State::Playing);
  Play(60);

  // The player reports it as seeked to the beginning when the same item is played again.
  SetEnabled(false);
  Seeked(0);
  CurrentSongChanged(stream);
  engine_->position_nanosec_ = 0;
  EngineStateChanged(EngineBase::State::Playing);

  Play(10);
  SetEnabled(true);
  DiscordReady();
  EXPECT_NEAR(10, ElapsedSeconds(), 1);

}

// Regression test: when the computer was suspended while playing, the time it was suspended was counted until the next song, pause or seek.
TEST_F(DiscordRichPresenceTest, TimeElapsedIsCorrectedAfterSuspend) {

  const Song song = MakeSong(u"Title"_s, u"file:///music/song.flac"_s);
  CurrentSongChanged(song);
  EngineStateChanged(EngineBase::State::Playing);
  Play(60);
  discord_rpc_->presences.clear();

  // The time is right, or differs by less than a few seconds, so nothing is sent.
  ASSERT_TRUE(CheckPosition());
  Elapse(1);
  ASSERT_TRUE(CheckPosition());
  EXPECT_TRUE(discord_rpc_->presences.isEmpty());

  Elapse(3600);
  ASSERT_TRUE(CheckPosition());
  ASSERT_EQ(1, discord_rpc_->presences.count());
  EXPECT_NEAR(60, ElapsedSeconds(), 1);
  EXPECT_NEAR(60, QDateTime::currentSecsSinceEpoch() - discord_rpc_->presences.last().start_timestamp, 1);

  // It's only checked while playing.
  EngineStateChanged(EngineBase::State::Paused);
  EXPECT_FALSE(CheckPosition());

}

// The position of a radio stream is not the position in the song, and the position of the previous song is not used while the next song is loading.
TEST_F(DiscordRichPresenceTest, TimeElapsedIsNotCorrectedForRadioOrWhileLoading) {

  CurrentSongChanged(MakeSong(u"Title"_s, u"file:///music/song.flac"_s));
  EngineStateChanged(EngineBase::State::Playing);
  Play(60);
  CurrentSongChangedBeforeLoading(MakeSong(u"Title"_s, u"tidal:1"_s));
  discord_rpc_->presences.clear();
  ASSERT_TRUE(CheckPosition());
  EXPECT_TRUE(discord_rpc_->presences.isEmpty());
  EXPECT_NEAR(0, ElapsedSeconds(), 1);

  engine_->length_nanosec_ = 0;
  Song stream = MakeSong(u"Title"_s, u"http://radio.example/stream"_s);
  stream.set_source(Song::Source::Stream);
  stream.set_length_nanosec(0);
  CurrentSongChanged(stream);
  engine_->position_nanosec_ = 3600 * kNsecPerSec;
  discord_rpc_->presences.clear();
  ASSERT_TRUE(CheckPosition());
  EXPECT_TRUE(discord_rpc_->presences.isEmpty());
  EXPECT_NEAR(0, ElapsedSeconds(), 1);

}
