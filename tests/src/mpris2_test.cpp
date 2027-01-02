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

#include <limits>
#include <memory>

#include "gtest_include.h"

#include <gst/gst.h>

#include <QtGlobal>
#include <QCoreApplication>
#include <QSignalSpy>
#include <QTest>
#include <QObject>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingReply>
#include <QThread>
#include <QTemporaryDir>
#include <QList>
#include <QVariantMap>
#include <QMap>
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QDateTime>
#include <QUrl>
#include <QXmlStreamReader>

#include "includes/shared_ptr.h"
#include "includes/scoped_ptr.h"
#include "constants/behavioursettings.h"
#include "constants/timeconstants.h"
#include "core/database.h"
#include "core/player.h"
#include "core/song.h"
#include "core/taskmanager.h"
#include "core/urlhandlers.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "covermanager/albumcoverloader.h"
#include "covermanager/albumcoverloaderresult.h"
#include "covermanager/currentalbumcoverloader.h"
#include "engine/enginebase.h"
#include "engine/enginemetadata.h"
#include "mpris2/mpris2.h"
#include "playlist/playlist.h"
#include "playlist/playlistfilter.h"
#include "playlist/playlistbackend.h"
#include "playlist/playlistcontainer.h"
#include "playlist/playlistitem.h"
#include "playlist/playlistmanager.h"
#include "playlist/playlistsequence.h"
#include "smartplaylists/playlistgenerator.h"
#include "tagger/taggerclient.h"

#include "mock_settingsprovider.h"
#include "privatesessionbus.h"

using std::make_shared;
using std::make_unique;
using namespace Qt::Literals::StringLiterals;

namespace {

constexpr qint64 kLengthNanosec = 180 * kNsecPerSec;

// Regression test: the position was rounded down to whole seconds, so at 10.9 seconds, seeking forward by half a second went to 10 seconds.
TEST(Mpris2Test, SeekPositionIsNotRoundedToSeconds) {

  EXPECT_EQ(10'400'000'000ULL, Mpris2::SeekPositionNanosec(10'900'000'000LL, kLengthNanosec, -500'000LL));
  EXPECT_EQ(11'400'000'000ULL, Mpris2::SeekPositionNanosec(10'900'000'000LL, kLengthNanosec, 500'000LL));
  EXPECT_EQ(10'900'001'000ULL, Mpris2::SeekPositionNanosec(10'900'000'000LL, kLengthNanosec, 1LL));

}

TEST(Mpris2Test, SeekPositionIsLimitedToTheSong) {

  // Seeking back before the start seeks to the start, and seeking forward past the end seeks to the end.
  EXPECT_EQ(0ULL, Mpris2::SeekPositionNanosec(10'900'000'000LL, kLengthNanosec, -11 * kUsecPerSec));
  EXPECT_EQ(static_cast<quint64>(kLengthNanosec), Mpris2::SeekPositionNanosec(10'900'000'000LL, kLengthNanosec, 200 * kUsecPerSec));

  // The offset comes from a D-Bus client, the largest offsets don't overflow.
  EXPECT_EQ(static_cast<quint64>(kLengthNanosec), Mpris2::SeekPositionNanosec(10'900'000'000LL, kLengthNanosec, std::numeric_limits<qint64>::max()));
  EXPECT_EQ(0ULL, Mpris2::SeekPositionNanosec(10'900'000'000LL, kLengthNanosec, std::numeric_limits<qint64>::min()));

}

// Regression test: seeking was reported as possible when playback was stopped, but the engine has no song to seek in then, and the change wasn't notified.
TEST(Mpris2Test, CanOnlySeekWhilePlayingOrPaused) {

  EXPECT_TRUE(Mpris2::CanSeek(EngineBase::State::Playing, true, kLengthNanosec));
  EXPECT_TRUE(Mpris2::CanSeek(EngineBase::State::Paused, true, kLengthNanosec));
  EXPECT_FALSE(Mpris2::CanSeek(EngineBase::State::Idle, true, kLengthNanosec));
  EXPECT_FALSE(Mpris2::CanSeek(EngineBase::State::Empty, true, kLengthNanosec));
  EXPECT_FALSE(Mpris2::CanSeek(EngineBase::State::Error, true, kLengthNanosec));

}

// Regression test: seeking was reported as not possible for the songs of streaming services, like Tidal and Qobuz, which have a length and can be seeked, like with the seek slider.
// Radio streams have no length, the player doesn't seek in them.
TEST(Mpris2Test, CanSeekInSongsWithLength) {

  EXPECT_TRUE(Mpris2::CanSeek(EngineBase::State::Playing, true, kLengthNanosec));
  EXPECT_FALSE(Mpris2::CanSeek(EngineBase::State::Playing, true, 0));
  EXPECT_FALSE(Mpris2::CanSeek(EngineBase::State::Playing, true, -1));

  // Seeking can be disabled for the playlist item.
  EXPECT_FALSE(Mpris2::CanSeek(EngineBase::State::Playing, false, kLengthNanosec));

}

// Regression test: a song which was never played was reported as last played in 1970.
TEST(Mpris2Test, UnknownDatesAreNotInMetadata) {

  const QList<int> unknown_dates = QList<int>() << -1 << 0;
  for (const int unknown_date : unknown_dates) {
    Song song(Song::Source::Tidal);
    song.set_year(unknown_date);
    song.set_lastplayed(unknown_date);
    QVariantMap metadata;
    song.ToXesam(metadata);
    EXPECT_FALSE(metadata.contains(u"xesam:contentCreated"_s));
    EXPECT_FALSE(metadata.contains(u"xesam:lastUsed"_s));
  }

}

// Regression test: the date of the file was reported as the date the song was created, so clients showed the wrong year.
TEST(Mpris2Test, CreatedDateIsYearOfSong) {

  Song song(Song::Source::Collection);
  song.set_ctime(1700000000);
  QVariantMap metadata;
  song.ToXesam(metadata);
  EXPECT_FALSE(metadata.contains(u"xesam:contentCreated"_s));

  song.set_year(1973);
  song.ToXesam(metadata);
  EXPECT_EQ(u"1973-01-01T00:00:00"_s, metadata.value(u"xesam:contentCreated"_s).toString());

  // A year which is not valid, like a full date without separators.
  song.set_year(19730301);
  metadata.clear();
  song.ToXesam(metadata);
  EXPECT_FALSE(metadata.contains(u"xesam:contentCreated"_s));

}

// Regression test: the date the song was last played was reported without the time zone.
TEST(Mpris2Test, LastPlayedDateHasTimeZone) {

  constexpr qint64 kDate = 1700000000;
  Song song(Song::Source::Collection);
  song.set_lastplayed(kDate);
  QVariantMap metadata;
  song.ToXesam(metadata);
  const QDateTime last_played = QDateTime::fromString(metadata.value(u"xesam:lastUsed"_s).toString(), Qt::ISODate);
  ASSERT_TRUE(last_played.isValid());
  EXPECT_NE(Qt::LocalTime, last_played.timeSpec());
  EXPECT_EQ(kDate, last_played.toSecsSinceEpoch());

}

// Regression test: spaces and letters like "å" in the URL of the song were not encoded, which is not a valid URL.
TEST(Mpris2Test, SongUrlIsEncoded) {

  const QUrl url = QUrl::fromLocalFile(u"/music/Pink Floyd/Blå #1 100%.flac"_s);
  Song song(Song::Source::LocalFile);
  song.set_url(url);
  QVariantMap metadata;
  song.ToXesam(metadata);
  const QString encoded_url = metadata.value(u"xesam:url"_s).toString();
  EXPECT_EQ(u"file:///music/Pink%20Floyd/Bl%C3%A5%20%231%20100%25.flac"_s, encoded_url);
  EXPECT_EQ(url, QUrl(encoded_url, QUrl::StrictMode));

  // A URL which is already encoded is not encoded again.
  song.set_url(QUrl(u"https://example.com/a%20song?id=1&name=b%26c"_s));
  metadata.clear();
  song.ToXesam(metadata);
  EXPECT_EQ(u"https://example.com/a%20song?id=1&name=b%26c"_s, metadata.value(u"xesam:url"_s).toString());

}

class TestEngine : public EngineBase {
 public:
  bool Init() override { return true; }
  State state() const override { return state_; }
  bool Play(const bool pause, const quint64 offset_nanosec) override {
    Q_UNUSED(offset_nanosec)
    SetState(pause ? State::Paused : State::Playing);
    return true;
  }
  void Stop(const bool stop_after = false) override {
    Q_UNUSED(stop_after)
    SetState(State::Empty);
  }
  void Pause() override { SetState(State::Paused); }
  void Unpause() override { SetState(State::Playing); }
  void Seek(const quint64 offset_nanosec) override { position_nanosec_ = static_cast<qint64>(offset_nanosec); }
  void SetVolumeSW(const uint percent) override { Q_UNUSED(percent) }
  void SetMuteSW(const bool mute) override { Q_UNUSED(mute) }
  qint64 position_nanosec() const override { return position_nanosec_; }
  qint64 length_nanosec() const override { return kLengthNanosec; }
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

  void SetState(const State state) {
    state_ = state;
    Q_EMIT StateChanged(state);
  }

  State state_ = State::Empty;
  qint64 position_nanosec_ = 0;
};

}  // namespace

// Receives the changed properties like a D-Bus client.
class PropertiesReceiver : public QObject {
  Q_OBJECT

 public:
  PropertiesReceiver() : connection_(QDBusConnection::connectToBus(QDBusConnection::SessionBus, u"mpris2_test_client"_s)) {
    connected_ = connection_.connect(u"org.mpris.MediaPlayer2.strawberry"_s, u"/org/mpris/MediaPlayer2"_s, u"org.freedesktop.DBus.Properties"_s, u"PropertiesChanged"_s, this, SLOT(PropertiesChanged(QString, QVariantMap, QStringList)));
  }

  ~PropertiesReceiver() override { QDBusConnection::disconnectFromBus(u"mpris2_test_client"_s); }

  QDBusConnection connection_;
  bool connected_ = false;
  QVariantMap properties_;
  QStringList invalidated_properties_;

 public Q_SLOTS:
  void PropertiesChanged(const QString &interface_name, const QVariantMap &changed_properties, const QStringList &invalidated_properties) {
    properties_.insert(changed_properties);
    for (const QString &invalidated_property : invalidated_properties) {
      invalidated_properties_ << interface_name + u'.' + invalidated_property;
    }
  }
};

// Not in the unnamed namespace, since it's a friend of Player.
class Mpris2PlayerTest : public ::testing::Test {
 protected:
  Mpris2PlayerTest() : tagger_client_(new TaggerClient()), sequence_(nullptr, new DummySettingsProvider) {
    tagger_client_->moveToThread(&tagger_client_thread_);
    tagger_client_thread_.start();
  }

  ~Mpris2PlayerTest() override {
    tagger_client_thread_.exit();
    tagger_client_thread_.wait(5000);
  }

  void SetUp() override {

    if (!OnPrivateSessionBus()) return;

    gst_init(nullptr, nullptr);
    ASSERT_TRUE(temp_dir_.isValid());

    const SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
    const SharedPtr<UrlHandlers> url_handlers = make_shared<UrlHandlers>();
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    const SharedPtr<CollectionBackend> collection_backend = make_shared<CollectionBackend>();
    collection_backend->Init(database_, task_manager, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    const SharedPtr<PlaylistBackend> playlist_backend = make_shared<PlaylistBackend>(database_, tagger_client_, collection_backend);
    current_albumcover_loader_ = make_shared<CurrentAlbumCoverLoader>(make_shared<AlbumCoverLoader>(tagger_client_));
    playlist_manager_ = make_shared<PlaylistManager>(task_manager, tagger_client_, url_handlers, playlist_backend, collection_backend, current_albumcover_loader_);
    QSignalSpy spy_loaded(&*playlist_manager_, &PlaylistManager::AllPlaylistsLoaded);
    playlist_manager_->Init(&sequence_, &playlist_container_);
    player_ = make_shared<Player>(task_manager, url_handlers, playlist_manager_);
    engine_ = make_shared<TestEngine>();
    player_->engine_ = engine_;
    QObject::connect(&*engine_, &EngineBase::StateChanged, &*player_, &Player::EngineStateChanged);
    mpris2_ = make_unique<Mpris2>(player_, playlist_manager_, current_albumcover_loader_);

    // The playlist is also sent when the playlists are loaded.
    ASSERT_TRUE(!spy_loaded.isEmpty() || spy_loaded.wait(10000));
    QCoreApplication::processEvents();

  }

  void TearDown() override {

    mpris2_.reset();
    player_.reset();
    playlist_manager_.reset();
    if (database_) database_->Close();

  }

  void SetPreviousBehaviour(const BehaviourSettings::PreviousBehaviour previous_behaviour) { player_->menu_previousmode_ = previous_behaviour; }
  void EngineMetadataReceived(const EngineMetadata &engine_metadata) { player_->EngineMetadataReceived(engine_metadata); }
  void SetSecondsSincePrevious(const int seconds) { player_->last_pressed_previous_ = QDateTime::currentDateTime().addSecs(-seconds); }

  QTemporaryDir temp_dir_;
  SharedPtr<TaggerClient> tagger_client_;
  QThread tagger_client_thread_;
  PlaylistSequence sequence_;
  PlaylistContainer playlist_container_;
  SharedPtr<Database> database_;
  SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader_;
  SharedPtr<PlaylistManager> playlist_manager_;
  SharedPtr<TestEngine> engine_;
  SharedPtr<Player> player_;
  ScopedPtr<Mpris2> mpris2_;
};

namespace {

// Regression test: only changes of the title, artist or album of the current song were sent, so the metadata still had the old rating after the song was rated.
TEST_F(Mpris2PlayerTest, MetadataIsUpdatedWhenRatingChanges) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, kLengthNanosec);
  song.set_url(QUrl(u"https://example.com/song"_s));
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertSongs(SongList() << song);
  playlist->set_current_row(0);
  ASSERT_EQ(u"Title"_s, mpris2_->Metadata().value(u"xesam:title"_s).toString());
  EXPECT_FALSE(mpris2_->Metadata().contains(u"xesam:userRating"_s));

  AlbumCoverLoaderResult result;
  result.temp_cover_url = QUrl(u"file:///tmp/cover.jpg"_s);
  Q_EMIT current_albumcover_loader_->AlbumCoverLoaded(song, result);
  ASSERT_EQ(u"file:///tmp/cover.jpg"_s, mpris2_->Metadata().value(u"mpris:artUrl"_s).toString());

  // The cover is kept, it's not loaded again.
  Song rated_song = song;
  rated_song.set_rating(0.5F);
  ASSERT_TRUE(playlist->UpdateItemMetadata(0, playlist->item_at(0), rated_song, false));
  EXPECT_EQ(0.5, mpris2_->Metadata().value(u"xesam:userRating"_s).toDouble());
  EXPECT_EQ(u"Title"_s, mpris2_->Metadata().value(u"xesam:title"_s).toString());
  EXPECT_EQ(u"file:///tmp/cover.jpg"_s, mpris2_->Metadata().value(u"mpris:artUrl"_s).toString());

  // The song was rated while the cover was loading, so the cover is for the song without the rating.
  result.temp_cover_url = QUrl(u"file:///tmp/cover2.jpg"_s);
  Q_EMIT current_albumcover_loader_->AlbumCoverLoaded(song, result);
  EXPECT_EQ(0.5, mpris2_->Metadata().value(u"xesam:userRating"_s).toDouble());
  EXPECT_EQ(u"file:///tmp/cover2.jpg"_s, mpris2_->Metadata().value(u"mpris:artUrl"_s).toString());

}

// Regression test: the user defined order compared the IDs as text, so playlist 10 was before playlist 2, and the alphabetical order had all names starting with a capital letter first.
TEST_F(Mpris2PlayerTest, PlaylistsAreSorted) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  // The first playlist was created with the playlist manager.
  const QString first_name = playlist_manager_->GetPlaylistName(playlist_manager_->active_id());
  const QStringList names = QStringList() << u"b"_s << u"C"_s << u"a"_s << u"D"_s << u"e"_s << u"F"_s << u"g"_s << u"H"_s << u"i"_s << u"J"_s;
  for (const QString &name : names) {
    playlist_manager_->New(name);
  }

  const auto get_names = [this](const quint32 index, const quint32 max_count, const QString &order, const bool reverse_order) {
    QStringList playlist_names;
    const MprisPlaylistList playlists = mpris2_->GetPlaylists(index, max_count, order, reverse_order);
    for (const MprisPlaylist &playlist : playlists) playlist_names << playlist.name;
    return playlist_names;
  };

  EXPECT_EQ(QStringList() << first_name << names, get_names(0, 100, u"UserDefined"_s, false));
  EXPECT_EQ(QStringList() << u"J"_s << u"i"_s, get_names(0, 2, u"UserDefined"_s, true));

  QStringList sorted_names = get_names(0, 100, u"Alphabetical"_s, false);
  EXPECT_EQ(1, sorted_names.removeAll(first_name));
  EXPECT_EQ(QStringList() << u"a"_s << u"b"_s << u"C"_s << u"D"_s << u"e"_s << u"F"_s << u"g"_s << u"H"_s << u"i"_s << u"J"_s, sorted_names);
  EXPECT_EQ(QStringList() << u"b"_s << u"C"_s, get_names(1, 2, u"Alphabetical"_s, false));

}

// Regression test: spaces and letters like "å" in the URL of the cover were not encoded, which is not a valid URL.
TEST_F(Mpris2PlayerTest, CoverUrlIsEncoded) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, kLengthNanosec);
  song.set_url(QUrl(u"https://example.com/song"_s));
  song.set_art_manual(QUrl::fromLocalFile(u"/music/Pink Floyd/Blå #1.jpg"_s));
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertSongs(SongList() << song);
  playlist->set_current_row(0);
  EXPECT_EQ(u"file:///music/Pink%20Floyd/Bl%C3%A5%20%231.jpg"_s, mpris2_->Metadata().value(u"mpris:artUrl"_s).toString());

  // The URL is the same after other metadata was changed.
  Song rated_song = song;
  rated_song.set_rating(0.5F);
  ASSERT_TRUE(playlist->UpdateItemMetadata(0, playlist->item_at(0), rated_song, false));
  EXPECT_EQ(u"file:///music/Pink%20Floyd/Bl%C3%A5%20%231.jpg"_s, mpris2_->Metadata().value(u"mpris:artUrl"_s).toString());

}

// Regression test: the track list was only sent when another playlist was activated, so it was outdated after adding, removing or sorting songs, or after playing songs further down in a large playlist.
TEST_F(Mpris2PlayerTest, TrackListIsSentWhenItChanges) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  SongList songs;
  for (int i = 0; i < 100; ++i) {
    Song song(Song::Source::Stream);
    song.Init(QString::number(i), u"Artist"_s, u"Album"_s, kLengthNanosec);
    song.set_url(QUrl(u"https://example.com/%1"_s.arg(i)));
    songs << song;
  }
  Playlist *playlist = playlist_manager_->active();

  QSignalSpy spy(&*mpris2_, &Mpris2::TrackListReplaced);
  // Returns whether the track list was sent once, and is the track list now.
  const auto sent_once = [this, &spy]() {
    QCoreApplication::processEvents();
    const bool sent = spy.count() == 1 && spy.first().first().value<Track_Ids>() == mpris2_->Tracks();
    spy.clear();
    return sent;
  };

  // Added in two steps.
  playlist->InsertSongs(SongList() << songs.takeFirst() << songs.takeFirst() << songs.takeFirst());
  playlist->InsertSongs(songs);
  EXPECT_TRUE(sent_once());

  playlist->removeRows(0, 1);
  EXPECT_TRUE(sent_once());

  playlist->sort(static_cast<int>(Playlist::Column::Title), Qt::DescendingOrder);
  EXPECT_TRUE(sent_once());

  playlist->set_current_row(50);
  EXPECT_TRUE(sent_once());

  // The track list is the same when only the metadata changes, or for a song which is not in it.
  Song rated_song = playlist->item_at(50)->OriginalMetadata();
  rated_song.set_rating(0.5F);
  ASSERT_TRUE(playlist->UpdateItemMetadata(50, playlist->item_at(50), rated_song, false));
  playlist->removeRows(90, 1);
  QCoreApplication::processEvents();
  EXPECT_EQ(0, spy.count());

  // The current song is reset after the engine is stopped.
  player_->Stop();
  EXPECT_TRUE(sent_once());

}

// Regression test: the position was not changed after the playing song was removed from the playlist, since the track ID was compared with the current song of the playlist.
TEST_F(Mpris2PlayerTest, PositionIsSetWhenPlayingSongIsRemoved) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  SongList songs;
  for (int i = 0; i < 3; ++i) {
    Song song(Song::Source::Stream);
    song.Init(QString::number(i), u"Artist"_s, u"Album"_s, kLengthNanosec);
    song.set_url(QUrl(u"https://example.com/%1"_s.arg(i)));
    songs << song;
  }
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertSongs(songs);

  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  const QDBusObjectPath first_track_id = mpris2_->Metadata().value(u"mpris:trackid"_s).value<QDBusObjectPath>();
  player_->PlayAt(1, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  const QDBusObjectPath track_id = mpris2_->Metadata().value(u"mpris:trackid"_s).value<QDBusObjectPath>();
  ASSERT_NE(first_track_id, track_id);

  mpris2_->SetPosition(track_id, 10 * kUsecPerSec);
  EXPECT_EQ(10 * kNsecPerSec, engine_->position_nanosec_);

  playlist->removeRows(1, 1);
  ASSERT_EQ(-1, playlist->current_row());
  ASSERT_TRUE(mpris2_->CanSeek());
  mpris2_->SetPosition(track_id, 20 * kUsecPerSec);
  EXPECT_EQ(20 * kNsecPerSec, engine_->position_nanosec_);

  playlist->Clear();
  mpris2_->SetPosition(track_id, 30 * kUsecPerSec);
  EXPECT_EQ(30 * kNsecPerSec, engine_->position_nanosec_);

  // Another song than the playing one, and after the end of the song.
  mpris2_->SetPosition(first_track_id, 40 * kUsecPerSec);
  mpris2_->SetPosition(track_id, 181 * kUsecPerSec);
  EXPECT_EQ(30 * kNsecPerSec, engine_->position_nanosec_);

  player_->Stop();
  mpris2_->SetPosition(track_id, 50 * kUsecPerSec);
  EXPECT_EQ(30 * kNsecPerSec, engine_->position_nanosec_);

}

// Regression test: a paused song could not be resumed after the playlist was cleared, since songs could only be played when the playlist was not empty.
TEST_F(Mpris2PlayerTest, PausedSongIsResumedWhenPlaylistIsCleared) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  EXPECT_FALSE(mpris2_->CanPlay());

  // Player waits with playing until the playlists are loaded.
  player_->PlaylistsLoaded();

  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, kLengthNanosec);
  song.set_url(QUrl(u"https://example.com/song"_s));
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertSongs(SongList() << song);
  EXPECT_TRUE(mpris2_->CanPlay());

  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  playlist->Clear();
  ASSERT_EQ(0, playlist->rowCount());
  EXPECT_TRUE(mpris2_->CanPlay());

  mpris2_->Pause();
  ASSERT_EQ(EngineBase::State::Paused, engine_->state_);
  EXPECT_TRUE(mpris2_->CanPlay());
  mpris2_->Play();
  EXPECT_EQ(EngineBase::State::Playing, engine_->state_);

  // There is nothing to play after it's stopped.
  mpris2_->Stop();
  EXPECT_FALSE(mpris2_->CanPlay());
  mpris2_->Play();
  EXPECT_EQ(EngineBase::State::Empty, engine_->state_);

}

// Regression test: clients were not notified that the song can be seeked when the length was found while it was playing, so seeking stayed disabled.
TEST_F(Mpris2PlayerTest, CanSeekIsSentWhenLengthIsFound) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  PropertiesReceiver receiver;
  ASSERT_TRUE(receiver.connected_);

  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 0);
  song.set_url(QUrl(u"https://example.com/song"_s));
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertSongs(SongList() << song);
  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  ASSERT_TRUE(QTest::qWaitFor([&receiver]() { return receiver.properties_.value(u"PlaybackStatus"_s).toString() == u"Playing"_s && receiver.properties_.contains(u"CanSeek"_s); }, 10000));
  QTest::qWait(100);
  EXPECT_FALSE(receiver.properties_.value(u"CanSeek"_s).toBool());

  // Like Player does for the metadata from the engine.
  Song song_with_length = song;
  song_with_length.set_length_nanosec(kLengthNanosec);
  ASSERT_TRUE(playlist->UpdateItemMetadata(0, playlist->item_at(0), song_with_length, true));
  EXPECT_TRUE(mpris2_->CanSeek());
  EXPECT_TRUE(QTest::qWaitFor([&receiver]() { return receiver.properties_.value(u"CanSeek"_s).toBool(); }, 10000));

}

// Regression test: after restarting the first song with previous, going to the previous song was reported as not possible, and clients were not notified when the song could be restarted again two seconds later.
TEST_F(Mpris2PlayerTest, CanGoPreviousAfterRestartingFirstSong) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  SetPreviousBehaviour(BehaviourSettings::PreviousBehaviour::Restart);
  EXPECT_FALSE(mpris2_->CanGoPrevious());

  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, kLengthNanosec);
  song.set_url(QUrl(u"https://example.com/song"_s));
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertSongs(SongList() << song);
  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);

  QSignalSpy spy(&*player_, &Player::Seeked);
  SetSecondsSincePrevious(10);
  mpris2_->Previous();
  EXPECT_EQ(1, spy.count());
  EXPECT_TRUE(mpris2_->CanGoPrevious());

  // Pressed again too early to restart the song, there is no previous song, so it continues playing.
  SetSecondsSincePrevious(0);
  mpris2_->Previous();
  EXPECT_EQ(1, spy.count());
  EXPECT_EQ(EngineBase::State::Playing, engine_->state_);
  EXPECT_EQ(0, playlist->current_row());

  SetSecondsSincePrevious(10);
  mpris2_->Previous();
  EXPECT_EQ(2, spy.count());

  // The first song is not restarted with the other setting.
  SetPreviousBehaviour(BehaviourSettings::PreviousBehaviour::DontRestart);
  EXPECT_FALSE(mpris2_->CanGoPrevious());

  SetPreviousBehaviour(BehaviourSettings::PreviousBehaviour::Restart);
  player_->Stop();
  EXPECT_FALSE(mpris2_->CanGoPrevious());

}

// Regression test: the tracks property was not reported as changed, so clients which store the properties had the old tracks.
TEST_F(Mpris2PlayerTest, TracksPropertyIsInvalidatedWhenItChanges) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  PropertiesReceiver receiver;
  ASSERT_TRUE(receiver.connected_);

  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, kLengthNanosec);
  song.set_url(QUrl(u"https://example.com/song"_s));
  playlist_manager_->active()->InsertSongs(SongList() << song);
  EXPECT_TRUE(QTest::qWaitFor([&receiver]() { return !receiver.invalidated_properties_.isEmpty(); }, 10000));
  QTest::qWait(100);
  EXPECT_EQ(QStringList() << u"org.mpris.MediaPlayer2.TrackList.Tracks"_s, receiver.invalidated_properties_);
  EXPECT_FALSE(receiver.properties_.contains(u"Tracks"_s));

}

// Regression test: clients were not notified that there is a next song when the playlist was finished, so next stayed disabled, although it plays the first song again.
TEST_F(Mpris2PlayerTest, CanGoNextIsSentWhenPlaylistIsFinished) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  PropertiesReceiver receiver;
  ASSERT_TRUE(receiver.connected_);

  SongList songs;
  for (int i = 0; i < 2; ++i) {
    Song song(Song::Source::Stream);
    song.Init(QString::number(i), u"Artist"_s, u"Album"_s, kLengthNanosec);
    song.set_url(QUrl(u"https://example.com/%1"_s.arg(i)));
    songs << song;
  }
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertSongs(songs);
  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  player_->Next();
  ASSERT_EQ(1, playlist->current_row());
  EXPECT_TRUE(QTest::qWaitFor([&receiver]() { return receiver.properties_.contains(u"CanGoNext"_s) && !receiver.properties_.value(u"CanGoNext"_s).toBool() && receiver.properties_.value(u"CanGoPrevious"_s).toBool(); }, 10000));
  QTest::qWait(100);

  player_->Next();
  ASSERT_EQ(EngineBase::State::Empty, engine_->state_);
  EXPECT_TRUE(mpris2_->CanGoNext());
  EXPECT_FALSE(mpris2_->CanGoPrevious());
  EXPECT_TRUE(QTest::qWaitFor([&receiver]() { return receiver.properties_.value(u"CanGoNext"_s).toBool() && !receiver.properties_.value(u"CanGoPrevious"_s).toBool(); }, 10000));

  mpris2_->Next();
  EXPECT_EQ(EngineBase::State::Playing, engine_->state_);
  EXPECT_EQ(0, playlist->current_row());

}

// Generates stream songs, so the dynamic playlist doesn't end.
class TestDynamicGenerator : public PlaylistGenerator {
 public:
  Type type() const override { return Type::Query; }
  void Load(const QByteArray &data) override { Q_UNUSED(data); }
  QByteArray Save() const override { return QByteArray(); }
  PlaylistItemPtrList Generate() override { return GenerateMore(3); }
  bool is_dynamic() const override { return true; }
  PlaylistItemPtrList GenerateMore(const int count) override {
    PlaylistItemPtrList items;
    for (int i = 0; i < count; ++i) {
      Song song(Song::Source::Stream);
      song.Init(QString::number(i), u"Artist"_s, u"Album"_s, kLengthNanosec);
      song.set_url(QUrl(u"https://example.com/dynamic/%1"_s.arg(i)));
      items << PlaylistItem::NewFromSong(song);
    }
    return items;
  }
};

// Regression test: dynamic playlists don't use shuffle and repeat, but clients were not notified when a dynamic playlist was activated, or when dynamic mode was turned on or off.
TEST_F(Mpris2PlayerTest, ShuffleAndLoopStatusAreSentForDynamicPlaylist) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  PropertiesReceiver receiver;
  ASSERT_TRUE(receiver.connected_);
  const auto received = [&receiver](const bool shuffle, const QString &loop_status) {
    return QTest::qWaitFor([&receiver, shuffle, loop_status]() {
      return receiver.properties_.contains(u"Shuffle"_s) && receiver.properties_.value(u"Shuffle"_s).toBool() == shuffle && receiver.properties_.value(u"LoopStatus"_s).toString() == loop_status;
    }, 5000);
  };

  sequence_.SetShuffleMode(PlaylistSequence::ShuffleMode::All);
  sequence_.SetRepeatMode(PlaylistSequence::RepeatMode::Playlist);
  ASSERT_TRUE(mpris2_->Shuffle());
  ASSERT_EQ(u"Playlist"_s, mpris2_->LoopStatus());

  // Dynamic mode of another playlist doesn't change anything.
  const int active_id = playlist_manager_->active_id();
  playlist_manager_->New(u"Dynamic"_s);
  Playlist *dynamic_playlist = playlist_manager_->current();
  const int dynamic_id = dynamic_playlist->id();
  ASSERT_NE(active_id, dynamic_id);
  ASSERT_EQ(active_id, playlist_manager_->active_id());
  QTest::qWait(100);
  receiver.properties_.clear();
  dynamic_playlist->InsertSmartPlaylist(make_shared<TestDynamicGenerator>());
  ASSERT_TRUE(QTest::qWaitFor([dynamic_playlist]() { return dynamic_playlist->rowCount() > 0; }, 5000));
  ASSERT_TRUE(dynamic_playlist->is_dynamic());
  QTest::qWait(100);
  EXPECT_FALSE(receiver.properties_.contains(u"Shuffle"_s));
  EXPECT_FALSE(receiver.properties_.contains(u"LoopStatus"_s));

  playlist_manager_->SetActivePlaylist(dynamic_id);
  EXPECT_TRUE(received(false, u"None"_s));

  playlist_manager_->SetActivePlaylist(active_id);
  EXPECT_TRUE(received(true, u"Playlist"_s));

  playlist_manager_->SetActivePlaylist(dynamic_id);
  EXPECT_TRUE(received(false, u"None"_s));

  dynamic_playlist->TurnOffDynamicPlaylist();
  EXPECT_TRUE(received(true, u"Playlist"_s));

  dynamic_playlist->InsertSmartPlaylist(make_shared<TestDynamicGenerator>());
  EXPECT_TRUE(received(false, u"None"_s));

}

// Regression test: clients still had the rating of the last song after playback was stopped, and there was no rating when the playing song was removed from the playlist, although the metadata still had it.
TEST_F(Mpris2PlayerTest, RatingIsSentWhenPlaybackIsStopped) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  PropertiesReceiver receiver;
  ASSERT_TRUE(receiver.connected_);
  const auto received = [&receiver](const double rating) {
    return QTest::qWaitFor([&receiver, rating]() { return receiver.properties_.contains(u"Rating"_s) && receiver.properties_.value(u"Rating"_s).toDouble() == rating; }, 5000);
  };

  SongList songs;
  for (int i = 0; i < 2; ++i) {
    Song song(Song::Source::Stream);
    song.Init(QString::number(i), u"Artist"_s, u"Album"_s, kLengthNanosec);
    song.set_url(QUrl(u"https://example.com/%1"_s.arg(i)));
    if (i == 0) song.set_rating(0.5F);
    songs << song;
  }
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertSongs(songs);

  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  EXPECT_EQ(0.5, mpris2_->Rating());
  EXPECT_TRUE(received(0.5));

  // The second song has no rating.
  player_->PlayAt(1, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  EXPECT_EQ(0.0, mpris2_->Rating());
  EXPECT_TRUE(received(0.0));

  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  EXPECT_TRUE(received(0.5));
  player_->Stop();
  EXPECT_EQ(0.0, mpris2_->Rating());
  EXPECT_TRUE(received(0.0));

  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  EXPECT_TRUE(received(0.5));
  playlist->removeRows(0, 1);
  ASSERT_EQ(-1, playlist->current_row());
  EXPECT_EQ(0.5, mpris2_->Metadata().value(u"xesam:userRating"_s).toDouble());
  EXPECT_EQ(0.5, mpris2_->Rating());

  player_->Stop();
  EXPECT_EQ(0.0, mpris2_->Rating());
  EXPECT_TRUE(received(0.0));

}

// Regression test: the track list only has the tracks around the current song, but tracks added outside it were also reported, so clients had tracks which were not in it.
TEST_F(Mpris2PlayerTest, TrackAddedIsOnlySentForTracksInTrackList) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  const auto make_songs = [](const QString &title, const int count) {
    SongList songs;
    for (int i = 0; i < count; ++i) {
      Song song(Song::Source::Stream);
      song.Init(title + QString::number(i), u"Artist"_s, u"Album"_s, kLengthNanosec);
      song.set_url(QUrl(u"https://example.com/%1/%2"_s.arg(title).arg(i)));
      songs << song;
    }
    return songs;
  };
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertSongs(make_songs(u"song"_s, 50));
  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  QTest::qWait(100);
  const Track_Ids tracks = mpris2_->Tracks();
  ASSERT_EQ(20, tracks.count());

  QSignalSpy spy_added(&*mpris2_, &Mpris2::TrackAdded);
  QSignalSpy spy_replaced(&*mpris2_, &Mpris2::TrackListReplaced);

  playlist->InsertSongs(make_songs(u"end"_s, 2), -1, false, false, false, true);
  playlist->InsertSongs(make_songs(u"middle"_s, 2), 30, false, false, false, true);
  ASSERT_EQ(54, playlist->rowCount());
  QTest::qWait(100);
  EXPECT_EQ(tracks, mpris2_->Tracks());
  EXPECT_EQ(0, spy_added.count());
  EXPECT_EQ(0, spy_replaced.count());

  // Only the first one is still in the track list.
  playlist->InsertSongs(make_songs(u"last"_s, 2), 19, false, false, false, true);
  ASSERT_EQ(1, spy_added.count());
  EXPECT_EQ(u"last0"_s, spy_added.first().at(0).toMap().value(u"xesam:title"_s).toString());
  EXPECT_EQ(tracks.at(18), spy_added.first().at(1).value<QDBusObjectPath>());
  EXPECT_TRUE(QTest::qWaitFor([&spy_replaced]() { return spy_replaced.count() == 1; }, 5000));

}

// Regression test: going to a track was taken as an automatic track change, so the playing track was not counted as skipped.
TEST_F(Mpris2PlayerTest, GoToSkipsPlayingTrack) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  SongList songs;
  for (int i = 0; i < 3; ++i) {
    Song song(Song::Source::Stream);
    song.Init(QString::number(i), u"Artist"_s, u"Album"_s, kLengthNanosec);
    song.set_url(QUrl(u"https://example.com/%1"_s.arg(i)));
    songs << song;
  }
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertSongs(songs);
  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  const PlaylistItemPtr playing_item = player_->GetCurrentItem();
  const Track_Ids tracks = mpris2_->Tracks();
  ASSERT_EQ(3, tracks.count());

  QSignalSpy spy_skipped(&*player_, &Player::TrackSkipped);
  mpris2_->GoTo(tracks.at(2));
  EXPECT_EQ(2, playlist->current_row());
  EXPECT_EQ(EngineBase::State::Playing, engine_->state_);
  ASSERT_EQ(1, spy_skipped.count());
  EXPECT_EQ(playing_item, spy_skipped.first().first().value<PlaylistItemPtr>());

}

// The position is not notified when it changes, and the tracks are only notified as changed without the new value, so clients must not keep the value they have.
TEST_F(Mpris2PlayerTest, PropertiesWithoutChangedValueAreAnnotated) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  PropertiesReceiver receiver;
  const QDBusPendingReply<QString> reply = receiver.connection_.asyncCall(QDBusMessage::createMethodCall(u"org.mpris.MediaPlayer2.strawberry"_s, u"/org/mpris/MediaPlayer2"_s, u"org.freedesktop.DBus.Introspectable"_s, u"Introspect"_s));
  ASSERT_TRUE(QTest::qWaitFor([&reply]() { return reply.isFinished(); }, 10000));
  ASSERT_TRUE(reply.isValid());

  QMap<QString, QString> annotations;
  QString property_name;
  QXmlStreamReader reader(reply.value());
  while (!reader.atEnd()) {
    if (reader.readNext() != QXmlStreamReader::StartElement) continue;
    if (reader.name() == "property"_L1) {
      property_name = reader.attributes().value("name"_L1).toString();
    }
    else if (reader.name() == "annotation"_L1 && reader.attributes().value("name"_L1) == "org.freedesktop.DBus.Property.EmitsChangedSignal"_L1) {
      annotations.insert(property_name, reader.attributes().value("value"_L1).toString());
    }
  }
  EXPECT_FALSE(reader.hasError());

  const QMap<QString, QString> expected_annotations = {{u"CanControl"_s, u"false"_s}, {u"Position"_s, u"false"_s}, {u"Tracks"_s, u"invalidates"_s}};
  EXPECT_EQ(expected_annotations, annotations);

}

// Regression test: clients were not notified that there is a next song when the search, the skipped songs or the album of a song changed, so next could stay disabled.
TEST_F(Mpris2PlayerTest, CanGoNextIsSentWhenPlayableSongsChange) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  PropertiesReceiver receiver;
  ASSERT_TRUE(receiver.connected_);
  const auto received = [&receiver](const bool can_go_next) {
    return QTest::qWaitFor([&receiver, can_go_next]() { return receiver.properties_.contains(u"CanGoNext"_s) && receiver.properties_.value(u"CanGoNext"_s).toBool() == can_go_next; }, 2000);
  };

  SongList songs;
  for (int i = 0; i < 2; ++i) {
    Song song(Song::Source::Stream);
    song.Init(u"Title%1"_s.arg(i), u"Artist"_s, u"Album"_s, kLengthNanosec);
    song.set_url(QUrl(u"https://example.com/%1"_s.arg(i)));
    songs << song;
  }
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertSongs(songs);
  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  EXPECT_TRUE(received(true));
  QTest::qWait(100);

  playlist->filter()->SetFilterString(u"Title0"_s);
  EXPECT_TRUE(received(false)) << "Search";
  playlist->filter()->SetFilterString(QString());
  EXPECT_TRUE(received(true)) << "Search cleared";

  const QModelIndexList next_song = QModelIndexList() << playlist->index(1, 0);
  playlist->SkipTracks(next_song);
  EXPECT_TRUE(received(false)) << "Skipped";
  playlist->SkipTracks(next_song);
  EXPECT_TRUE(received(true)) << "Not skipped";

  sequence_.SetShuffleMode(PlaylistSequence::ShuffleMode::InsideAlbum);
  QTest::qWait(100);
  const PlaylistItemPtr next_item = playlist->item_at(1);
  Song next_metadata = next_item->OriginalMetadata();
  next_metadata.set_album(u"Other album"_s);
  playlist->UpdateItemMetadata(next_item, next_metadata, false);
  EXPECT_TRUE(received(false)) << "Other album";
  next_metadata.set_album(u"Album"_s);
  playlist->UpdateItemMetadata(next_item, next_metadata, false);
  EXPECT_TRUE(received(true)) << "Same album";

  // The search of another playlist doesn't change anything.
  const int active_id = playlist_manager_->active_id();
  playlist_manager_->New(u"Other"_s);
  ASSERT_EQ(active_id, playlist_manager_->active_id());
  ASSERT_NE(playlist, playlist_manager_->current());
  QTest::qWait(100);
  receiver.properties_.clear();
  playlist_manager_->current()->filter()->SetFilterString(u"Title0"_s);
  QTest::qWait(100);
  EXPECT_FALSE(receiver.properties_.contains(u"CanGoNext"_s));

}

// Regression test: changed metadata was sent for all songs in the playlist, although clients only have the tracks around the current song.
TEST_F(Mpris2PlayerTest, TrackMetadataChangedIsOnlySentForTracksInTrackList) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  SongList songs;
  for (int i = 0; i < 100; ++i) {
    Song song(Song::Source::Stream);
    song.Init(QString::number(i), u"Artist"_s, u"Album"_s, kLengthNanosec);
    song.set_url(QUrl(u"https://example.com/%1"_s.arg(i)));
    songs << song;
  }
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertSongs(songs);
  player_->PlayAt(50, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  const Track_Ids tracks = mpris2_->Tracks();
  ASSERT_EQ(40, tracks.count());

  Track_Ids changed_tracks;
  QStringList changed_titles;
  QObject::connect(&*mpris2_, &Mpris2::TrackMetadataChanged, &*mpris2_, [&changed_tracks, &changed_titles](const QDBusObjectPath &track_id, const QVariantMap &metadata) {
    changed_tracks << track_id;
    changed_titles << metadata.value(u"xesam:title"_s).toString();
  });
  QStringList expected_titles;
  for (int i = 0; i < 100; ++i) {
    const PlaylistItemPtr item = playlist->item_at(i);
    Song song = item->OriginalMetadata();
    song.set_title(u"New %1"_s.arg(i));
    playlist->UpdateItemMetadata(item, song, false);
    if (i >= 30 && i < 70) expected_titles << song.title();
  }
  EXPECT_EQ(tracks, changed_tracks);
  EXPECT_EQ(expected_titles, changed_titles);

}

// Regression test: the metadata, the rating and all capabilities were sent each time the bitrate changed while a song was playing, which is about every second for songs with a variable bitrate.
TEST_F(Mpris2PlayerTest, NothingIsSentWhenVariableBitrateChanges) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  PropertiesReceiver receiver;
  ASSERT_TRUE(receiver.connected_);

  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, kLengthNanosec);
  song.set_url(QUrl(u"https://example.com/song"_s));
  song.set_bitrate(900);
  playlist_manager_->active()->InsertSongs(SongList() << song);
  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  EXPECT_TRUE(QTest::qWaitFor([&receiver]() { return receiver.properties_.contains(u"CanGoNext"_s) && receiver.properties_.contains(u"Metadata"_s); }, 2000));
  QTest::qWait(100);

  QSignalSpy spy_track_metadata(&*mpris2_, &Mpris2::TrackMetadataChanged);
  receiver.properties_.clear();
  EngineMetadata engine_metadata;
  engine_metadata.type = EngineMetadata::Type::Current;
  engine_metadata.media_url = song.url();
  for (const int variable_bitrate : {1000, 1100, 1200}) {
    engine_metadata.variable_bitrate = variable_bitrate;
    EngineMetadataReceived(engine_metadata);
    QTest::qWait(50);
  }
  ASSERT_EQ(1200, player_->GetCurrentItem()->EffectiveMetadata().variable_bitrate());
  QTest::qWait(100);
  EXPECT_TRUE(receiver.properties_.isEmpty()) << receiver.properties_.keys().join(u' ').toStdString();
  EXPECT_EQ(0, spy_track_metadata.count());
  EXPECT_EQ(900, mpris2_->Metadata().value(u"bitrate"_s).toInt());

}

// Regression test: clients were not notified of the next song on a radio station, or that it can be seeked, when it was removed from the playlist while playing.
TEST_F(Mpris2PlayerTest, MetadataOfRemovedSongIsUpdated) {

  if (!OnPrivateSessionBus()) {
    RunOnPrivateSessionBus();
    return;
  }

  Song song(Song::Source::Stream);
  song.Init(u"Radio"_s, QString(), QString(), -1);
  song.set_url(QUrl(u"https://example.com/radio"_s));
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertSongs(SongList() << song);
  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  ASSERT_EQ(u"Radio"_s, mpris2_->Metadata().value(u"xesam:title"_s).toString());
  const QDBusObjectPath track_id = mpris2_->Metadata().value(u"mpris:trackid"_s).value<QDBusObjectPath>();
  ASSERT_TRUE(playlist->removeRows(0, 1));
  EXPECT_FALSE(mpris2_->CanSeek());

  song = player_->GetCurrentItem()->EffectiveMetadata();
  song.set_title(u"Next song"_s);
  playlist_manager_->UpdateCurrentItemMetadata(player_->GetCurrentItem(), song);
  EXPECT_EQ(u"Next song"_s, mpris2_->Metadata().value(u"xesam:title"_s).toString());
  EXPECT_EQ(track_id, mpris2_->Metadata().value(u"mpris:trackid"_s).value<QDBusObjectPath>());

  song.set_length_nanosec(kLengthNanosec);
  playlist_manager_->UpdateCurrentItemMetadata(player_->GetCurrentItem(), song);
  EXPECT_EQ(kLengthNanosec / 1000, mpris2_->Metadata().value(u"mpris:length"_s).toLongLong());
  EXPECT_TRUE(mpris2_->CanSeek());

  // There is no metadata after playback is stopped, also when a cover is loaded after that.
  player_->Stop();
  EXPECT_TRUE(mpris2_->Metadata().isEmpty());
  Q_EMIT current_albumcover_loader_->AlbumCoverLoaded(song, AlbumCoverLoaderResult());
  EXPECT_TRUE(mpris2_->Metadata().isEmpty());

}

}  // namespace

#include "mpris2_test.moc"
