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

#include <algorithm>
#include <atomic>
#include <limits>
#include <optional>
#include <memory>

#include "gtest_include.h"

#include <gst/gst.h>

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QAtomicInt>
#include <QByteArray>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QEvent>
#include <QFont>
#include <QHeaderView>
#include <QImage>
#include <QInputDevice>
#include <QItemSelection>
#include <QItemSelectionModel>
#include <QList>
#include <QMetaObject>
#include <QModelIndex>
#include <QObject>
#include <QPixmap>
#include <QPoint>
#include <QRegion>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextFragment>
#include <QThread>
#include <QUndoStack>
#include <QUrl>
#include <QUuid>
#include <QWidget>
#include <QWindow>
#include <QDateTime>
#include <QtEvents>

#include "includes/shared_ptr.h"
#include "constants/timeconstants.h"
#include "core/database.h"
#include "engine/enginemetadata.h"
#include "core/player.h"
#include "core/song.h"
#include "core/taskmanager.h"
#include "core/urlhandler.h"
#include "core/urlhandlers.h"
#include "settings/settings.h"
#include "engine/enginebase.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "collection/collectionview.h"
#include "constants/backendsettings.h"
#include "constants/behavioursettings.h"
#include "constants/playlistsettings.h"
#include "context/contextview.h"
#include "covermanager/albumcoverchoicecontroller.h"
#include "covermanager/albumcoverloader.h"
#include "covermanager/currentalbumcoverloader.h"
#include "lyrics/lyricsproviders.h"
#include "playlist/playlist.h"
#include "playlist/playlistbackend.h"
#include "playlist/playlistcontainer.h"
#include "playlist/playlistfilter.h"
#include "playlist/playlistitem.h"
#include "playlist/playlistmanager.h"
#include "playlist/playlistsequence.h"
#include "playlist/playlistview.h"
#include "queue/queue.h"
#include "smartplaylists/playlistgenerator.h"
#include "tagger/taggerclient.h"
#include "mock_settingsprovider.h"

#ifdef HAVE_MOODBAR
#  include "moodbar/moodbarloader.h"
#endif

using std::make_shared;
using std::make_unique;
using namespace Qt::Literals::StringLiterals;

namespace {

// Records the URLs the player loads, which is the first thing it does when preloading the next track.
class TestUrlHandler : public UrlHandler {
 public:
  QString scheme() const override { return u"test"_s; }
  LoadResult StartLoading(const QUrl &url) override {
    started_urls << url;
    if (load_error) return LoadResult(url, LoadResult::Type::Error, u"Load error"_s);
    return LoadResult(url, load_asynchronously ? LoadResult::Type::WillLoadAsynchronously : LoadResult::Type::NoMoreTracks);
  }

  QList<QUrl> started_urls;
  bool load_asynchronously = false;
  bool load_error = false;
};

// Is in the middle of a track, an engine which doesn't play anything has the position at the end of the track.
class TestEngine : public EngineBase {
 public:
  bool Init() override { return true; }
  State state() const override { return current_state; }
  void StartPreloading(const QUrl &media_url, const QUrl &stream_url, const bool force_stop_at_end, const qint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const std::optional<double> ebur128_integrated_loudness_lufs) override {
    Q_UNUSED(media_url)
    Q_UNUSED(force_stop_at_end)
    Q_UNUSED(beginning_offset_nanosec)
    Q_UNUSED(end_offset_nanosec)
    Q_UNUSED(ebur128_integrated_loudness_lufs)
    preloaded_urls << stream_url;
  }
  bool Load(const QUrl &media_url, const QUrl &stream_url, const TrackChangeFlags track_change_flags, const bool force_stop_at_end, const quint64 beginning_offset_nanosec, const qint64 end_offset_nanosec, const std::optional<double> ebur128_integrated_loudness_lufs) override {
    played_urls << stream_url;
    return EngineBase::Load(media_url, stream_url, track_change_flags, force_stop_at_end, beginning_offset_nanosec, end_offset_nanosec, ebur128_integrated_loudness_lufs);
  }
  bool Play(const bool pause, const quint64 offset_nanosec) override {
    played_paused = pause;
    played_offset_nanosec = offset_nanosec;
    current_state = pause ? State::Paused : State::Playing;
    return true;
  }
  void Stop(const bool stop_after = false) override { Q_UNUSED(stop_after) }
  void Pause() override {
    if (current_state == State::Playing) current_state = State::Paused;
  }
  void Unpause() override {
    if (current_state == State::Paused) current_state = State::Playing;
  }
  void Seek(const quint64 offset_nanosec) override { seeked_offsets_nanosec << offset_nanosec; }
  void SetVolumeSW(const uint percent) override { Q_UNUSED(percent) }
  void SetMuteSW(const bool mute) override { Q_UNUSED(mute) }
  qint64 position_nanosec() const override { return current_position_nanosec; }
  qint64 length_nanosec() const override { return current_length_nanosec; }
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

  State current_state = State::Playing;
  qint64 current_position_nanosec = 1'000'000'000LL;
  qint64 current_length_nanosec = 10'000'000'000LL;
  QList<quint64> seeked_offsets_nanosec;
  bool played_paused = false;
  quint64 played_offset_nanosec = 0;
  QList<QUrl> played_urls;
  QList<QUrl> preloaded_urls;
};

// Generates songs with increasing numbers for a dynamic playlist.
class TestDynamicGenerator : public PlaylistGenerator {
 public:
  Type type() const override { return Type::Query; }
  void Load(const QByteArray &data) override { Q_UNUSED(data) }
  QByteArray Save() const override { return QByteArray(); }
  bool is_dynamic() const override { return true; }
  int GetDynamicFuture() override { return 4; }
  PlaylistItemPtrList Generate() override { return GenerateMore(GetDynamicFuture()); }
  PlaylistItemPtrList GenerateMore(const int count) override {
    PlaylistItemPtrList items;
    if (no_more_items) return items;
    for (int i = 0; i < count; ++i) {
      const QString title = u"generated"_s + QString::number(next_number_.fetchAndAddRelaxed(1));
      Song song(Song::Source::Stream);
      song.Init(title, u"Artist"_s, u"Album"_s, 123);
      song.set_url(QUrl(u"test:"_s + title));
      items << PlaylistItem::NewFromSong(song);
    }
    return items;
  }

  std::atomic<bool> no_more_items = false;

 private:
  QAtomicInt next_number_;
};

}  // namespace

// At file scope, since it's a friend of Player.
class PlayerTest : public ::testing::Test {
 protected:
  PlayerTest()
      : tagger_client_(new TaggerClient()),
        tagger_client_thread_(new QThread()),
        sequence_(nullptr, new DummySettingsProvider) {
    tagger_client_->moveToThread(tagger_client_thread_);
    tagger_client_thread_->start();
  }

  ~PlayerTest() override {
    tagger_client_thread_->exit();
    tagger_client_thread_->wait(5000);
    delete tagger_client_thread_;
  }

  void SetUp() override {

    gst_init(nullptr, nullptr);
    ASSERT_TRUE(temp_dir_.isValid());

    task_manager_ = make_shared<TaskManager>();
    url_handlers_ = make_shared<UrlHandlers>();
    url_handlers_->Register(&url_handler_);
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    collection_backend_ = make_shared<CollectionBackend>();
    collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    playlist_backend_ = make_shared<PlaylistBackend>(database_, tagger_client_, collection_backend_);
    current_albumcover_loader_ = make_shared<CurrentAlbumCoverLoader>(make_shared<AlbumCoverLoader>(tagger_client_));

    playlist_manager_ = make_shared<PlaylistManager>(task_manager_, tagger_client_, url_handlers_, playlist_backend_, collection_backend_, current_albumcover_loader_);
    playlist_manager_->Init(&sequence_, &playlist_container_);
    player_ = make_shared<Player>(task_manager_, url_handlers_, playlist_manager_);

    Playlist *playlist = playlist_manager_->active();
    playlist->InsertItems(PlaylistItemPtrList() << MakeItem(u"first"_s) << MakeItem(u"second"_s));
    playlist->set_current_row(0);

  }

  void TearDown() override {
    player_.reset();
    playlist_manager_.reset();
    QCoreApplication::processEvents();
    database_->Close();
  }

  static PlaylistItemPtr MakeItem(const QString &title) {
    Song song(Song::Source::Stream);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"test:"_s + title));
    return PlaylistItem::NewFromSong(song);
  }

  void TrackAboutToEnd() {
    ASSERT_TRUE(QMetaObject::invokeMethod(&*player_, "TrackAboutToEnd", Qt::DirectConnection));
  }

  void AutoCrossfadeDue() {
    ASSERT_TRUE(QMetaObject::invokeMethod(&*player_, "AutoCrossfadeDue", Qt::DirectConnection));
  }

  void TrackEnded() {
    ASSERT_TRUE(QMetaObject::invokeMethod(&*player_, "TrackEnded", Qt::DirectConnection));
  }

  // The player isn't initialized, so it's not connected to the engine.
  void EngineStateChanged(const EngineBase::State state) {
    player_->EngineStateChanged(state);
  }

  void EngineMetadataReceived(const EngineMetadata &engine_metadata) {
    player_->EngineMetadataReceived(engine_metadata);
  }

  // Enables auto crossfade, also between tracks of the same album, and starts playing the first track, which is treated as loaded without starting it in the engine.
  void PlayFirstTrackWithAutoCrossfade() {
    Settings s;
    s.beginGroup(BackendSettings::kSettingsGroup);
    s.setValue(BackendSettings::kAutoCrossfadeEnabled, true);
    s.setValue(BackendSettings::kNoCrossfadeSameAlbum, false);
    s.endGroup();
    player_->engine()->ReloadSettings();
    ASSERT_TRUE(player_->engine()->is_autocrossfade_enabled());

    url_handler_.load_asynchronously = true;
    player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, true);
    ASSERT_TRUE(player_->GetCurrentItem());
    player_->current_track_loading_url_.clear();
    url_handler_.started_urls.clear();
  }

  void PlayTrackLoadingAsynchronously(const int row) {
    url_handler_.load_asynchronously = true;
    player_->PlayAt(row, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, true);
    ASSERT_TRUE(player_->GetCurrentItem());
  }

  void LoadFailed(const QUrl &url) {
    player_->HandleLoadResult(UrlHandler::LoadResult(url, UrlHandler::LoadResult::Type::Error));
  }

  void LoadSucceeded(const QUrl &url, const QUrl &stream_url) {
    player_->HandleLoadResult(UrlHandler::LoadResult(url, UrlHandler::LoadResult::Type::TrackAvailable, stream_url));
  }

  // Replaces the playlist with a track which is in it twice after each other, and starts playing the first one.
  SharedPtr<TestEngine> PlayTrackFollowedBySameTrack() {
    const SharedPtr<TestEngine> engine = make_shared<TestEngine>();
    player_->engine_ = engine;
    Playlist *playlist = playlist_manager_->active();
    playlist->Clear();
    PlaylistItemPtrList items;
    for (int i = 0; i < 2; ++i) {
      Song song(Song::Source::Tidal);
      song.Init(u"same"_s, u"Artist"_s, u"Album"_s, 123);
      song.set_url(QUrl(u"test:same"_s));
      items << PlaylistItem::NewFromSong(song);
    }
    playlist->InsertItems(items);
    PlayTrackLoadingAsynchronously(0);
    LoadSucceeded(QUrl(u"test:same"_s), QUrl(u"https://example.com/1"_s));
    return engine;
  }

  // Plays the first track, then changes to the second track with an offset, which is still loading.
  SharedPtr<TestEngine> PlayFirstTrackAndLoadSecondTrack() {
    const SharedPtr<TestEngine> engine = make_shared<TestEngine>();
    player_->engine_ = engine;
    PlayTrackLoadingAsynchronously(0);
    LoadSucceeded(QUrl(u"test:first"_s), QUrl(u"https://example.com/first"_s));
    EngineStateChanged(EngineBase::State::Playing);
    player_->PlayAt(1, false, kSecondTrackOffset, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
    return engine;
  }

  SharedPtr<TestEngine> UseTestEngine() {
    const SharedPtr<TestEngine> engine = make_shared<TestEngine>();
    player_->engine_ = engine;
    return engine;
  }

  void SecondTrackLoaded() { LoadSucceeded(QUrl(u"test:second"_s), QUrl(u"https://example.com/second"_s)); }

  static constexpr quint64 kSecondTrackOffset = 5'000'000'000ULL;

  // Continues playing after it was paused for so long that the stream URL can be expired.
  void UnPauseWithExpiredStreamUrl() {
    SetPausedWithExpiredStreamUrl();
    player_->UnPause();
  }

  void SetPausedWithExpiredStreamUrl() { player_->pause_time_ = QDateTime::currentDateTime().addSecs(-60); }

  bool PlaysPaused() const { return player_->pause_; }

  bool IsLoading(const QUrl &url) const { return player_->loading_async_.contains(url); }
  QUrl CurrentTrackLoadingUrl() const { return player_->current_track_loading_url_; }

  // Previous restarts the current track when the last press is older than two seconds.
  void UseRestartBehaviourWithLastPressed(const QDateTime &last_pressed) {
    player_->engine_ = make_shared<TestEngine>();
    player_->menu_previousmode_ = BehaviourSettings::PreviousBehaviour::Restart;
    player_->last_pressed_previous_ = last_pressed;
    url_handler_.load_asynchronously = true;
  }

  // Saves that the playlist was playing when exiting, and enables resuming playback.
  static void SavePlaybackStatus(const int playlist_id, const EngineBase::State state = EngineBase::State::Playing, const quint64 position_sec = 0) {
    Settings s;
    s.beginGroup(BehaviourSettings::kSettingsGroup);
    s.setValue(BehaviourSettings::kResumePlayback, true);
    s.endGroup();
    s.beginGroup("Player");
    s.setValue("playback_state", static_cast<int>(state));
    s.setValue("playback_playlist", playlist_id);
    s.setValue("playback_position", position_sec);
    s.endGroup();
  }

  static constexpr quint64 kResumedPositionSec = 180;

  // Expects the playback status which is saved when exiting now.
  void ExpectSavedPlaybackStatus(const EngineBase::State state, const int playlist_id, const quint64 position_sec) {
    player_->SavePlaybackStatus();
    Settings s;
    s.beginGroup("Player");
    EXPECT_EQ(state, static_cast<EngineBase::State>(s.value("playback_state").toInt()));
    EXPECT_EQ(playlist_id, s.value("playback_playlist").toInt());
    EXPECT_EQ(position_sec, s.value("playback_position").toULongLong());
    s.endGroup();
    RemoveResumeSettings();
  }

  // Resumes the playback saved when exiting, the track is still loading.
  SharedPtr<TestEngine> ResumePlaybackLoadingAsynchronously(const EngineBase::State state) {
    // Nothing is played at startup.
    const SharedPtr<TestEngine> engine = UseTestEngine();
    engine->current_state = EngineBase::State::Empty;
    EngineStateChanged(EngineBase::State::Empty);
    url_handler_.load_asynchronously = true;
    SavePlaybackStatus(playlist_manager_->current_id(), state, kResumedPositionSec);
    player_->PlaylistsLoaded();
    RemoveResumeSettings();
    EXPECT_FALSE(CurrentTrackLoadingUrl().isEmpty());
    return engine;
  }

  static void RemoveResumeSettings() {
    Settings s;
    s.beginGroup(BehaviourSettings::kSettingsGroup);
    s.remove(BehaviourSettings::kResumePlayback);
    s.endGroup();
    s.beginGroup("Player");
    s.remove("playback_state");
    s.remove("playback_playlist");
    s.remove("playback_position");
    s.endGroup();
  }

  // Playback stops at the first track which fails to load by default.
  void SetContinueOnError(const bool enabled) {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    if (enabled) {
      s.setValue(PlaylistSettings::kContinueOnError, true);
    }
    else {
      s.remove(PlaylistSettings::kContinueOnError);
    }
    s.endGroup();
    player_->ReloadSettings();
  }

  static void RemoveCrossfadeSettings() {
    Settings s;
    s.beginGroup(BackendSettings::kSettingsGroup);
    s.remove(BackendSettings::kAutoCrossfadeEnabled);
    s.remove(BackendSettings::kNoCrossfadeSameAlbum);
    s.endGroup();
  }

  QTemporaryDir temp_dir_;
  TestUrlHandler url_handler_;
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
};

namespace {

// The views only stop showing the song when the player is stopped, so playback stopped by an error has to be followed by Stopped().
TEST_F(PlayerTest, PlaybackErrorIsFollowedByStopped) {

  QSignalSpy error_spy(&*player_, &Player::Error);
  QSignalSpy stopped_spy(&*player_, &Player::Stopped);

  EngineStateChanged(EngineBase::State::Error);

  EXPECT_EQ(1, error_spy.count());
  EXPECT_EQ(1, stopped_spy.count());

}

// Errors loading the next track are shown, but the current track keeps playing, so the views keep showing it.
TEST_F(PlayerTest, NextTrackLoadErrorIsNotFollowedByStopped) {

  QSignalSpy error_spy(&*player_, &Player::Error);
  QSignalSpy stopped_spy(&*player_, &Player::Stopped);
  url_handler_.load_error = true;

  TrackAboutToEnd();

  EXPECT_EQ(QList<QUrl>() << QUrl(u"test:second"_s), url_handler_.started_urls);
  EXPECT_EQ(1, error_spy.count());
  EXPECT_EQ(0, stopped_spy.count());

}

// The next track is preloaded when the current track is about to end.
TEST_F(PlayerTest, PreloadsNextTrack) {

  TrackAboutToEnd();

  EXPECT_EQ(QList<QUrl>() << QUrl(u"test:second"_s), url_handler_.started_urls);

}

// Regression test: the end of the previous track, which the engine plays until the track is loaded, was taken for the end of the track being loaded, which was skipped.
TEST_F(PlayerTest, EndOfPreviousTrackDoesNotSkipLoadingTrack) {

  PlayTrackLoadingAsynchronously(1);
  url_handler_.started_urls.clear();

  TrackEnded();

  EXPECT_EQ(1, playlist_manager_->active()->current_row());
  EXPECT_TRUE(player_->GetCurrentItem());
  EXPECT_TRUE(url_handler_.started_urls.isEmpty());

}

// The main window doesn't use the position of the engine while the current track is loading, since it's the position of the previous track, otherwise the current track is scrobbled before it's played.
TEST_F(PlayerTest, CurrentTrackIsLoadingUntilEnginePlaysIt) {

  EXPECT_FALSE(player_->is_current_track_loading());

  const SharedPtr<TestEngine> engine = PlayFirstTrackAndLoadSecondTrack();
  EXPECT_EQ(QUrl(u"test:second"_s), player_->GetCurrentItem()->OriginalUrl());
  EXPECT_EQ(QUrl(u"test:first"_s), engine->media_url());
  EXPECT_TRUE(player_->is_current_track_loading());

  SecondTrackLoaded();
  EXPECT_EQ(QUrl(u"test:second"_s), engine->media_url());
  EXPECT_FALSE(player_->is_current_track_loading());

}

// Regression test: the engine reports ALAC for an MP4 file with ALAC, which was not a type with tags, so the song couldn't be edited while it was playing.
TEST_F(PlayerTest, SongIsEditableWhilePlayingALAC) {

  UseTestEngine();
  Song song(Song::Source::LocalFile);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(temp_dir_.filePath(u"alac.m4a"_s)));
  song.set_filetype(Song::FileType::MP4);
  Playlist *playlist = playlist_manager_->active();
  playlist->Clear();
  playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(song));
  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, true);
  ASSERT_TRUE(player_->GetCurrentItem());
  const QModelIndex title_index = playlist->index(0, static_cast<int>(Playlist::Column::Title));
  EXPECT_TRUE(playlist->flags(title_index).testFlag(Qt::ItemIsEditable));

  EngineMetadata engine_metadata;
  engine_metadata.type = EngineMetadata::Type::Current;
  engine_metadata.media_url = song.url();
  engine_metadata.filetype = Song::FileType::ALAC;
  EngineMetadataReceived(engine_metadata);
  // The type of what is playing is still shown.
  ASSERT_EQ(Song::FileType::ALAC, player_->GetCurrentItem()->EffectiveMetadata().filetype());
  EXPECT_TRUE(playlist->flags(title_index).testFlag(Qt::ItemIsEditable));

  // The lyrics can be edited from the menu of the context and the menu of the lyrics.
  CollectionView collection_view;
  AlbumCoverChoiceController album_cover_choice_controller;
  ContextView context_view;
  context_view.Init(&collection_view, &album_cover_choice_controller, player_, make_shared<LyricsProviders>());
  context_view.SongChanged(player_->GetCurrentItem()->EffectiveMetadata());
  const auto popup_has_edit_lyrics = []() {
    QWidget *popup = QApplication::activePopupWidget();
    if (!popup) return false;
    const QList<QAction*> actions = popup->actions();
    const bool has_edit_lyrics = std::any_of(actions.constBegin(), actions.constEnd(), [](const QAction *action) { return action->text().startsWith(u"Edit lyrics"_s); });
    popup->close();
    return has_edit_lyrics;
  };

#if QT_VERSION >= QT_VERSION_CHECK(6, 13, 0)
  QContextMenuEvent context_menu_event(QPoint(1, 1), QPoint(1, 1), Qt::NoModifier, QInputDevice::primaryKeyboard());
#else
  QContextMenuEvent context_menu_event(QContextMenuEvent::Keyboard, QPoint(1, 1), QPoint(1, 1));
#endif
  QCoreApplication::sendEvent(&context_view, &context_menu_event);
  EXPECT_TRUE(popup_has_edit_lyrics());

  int lyrics_menus = 0;
  const QList<QTextEdit*> textedits = context_view.findChildren<QTextEdit*>();
  for (QTextEdit *textedit : textedits) {
    if (textedit->contextMenuPolicy() != Qt::CustomContextMenu) continue;
    ++lyrics_menus;
    Q_EMIT textedit->customContextMenuRequested(QPoint(1, 1));
    EXPECT_TRUE(popup_has_edit_lyrics());
  }
  EXPECT_EQ(1, lyrics_menus);

}

// Shows two songs with synchronized lyrics in the context, the engine is connected to the player by the tests.
class PlayerSyncedLyricsTest : public PlayerTest {
 protected:
  // The first song is playing at 1:40, in its third line.
  void PlayFirstSong(const QString &scheme) {

    context_view_ = make_unique<ContextView>();
    context_view_->Init(&collection_view_, &album_cover_choice_controller_, player_, make_shared<LyricsProviders>());
    QObject::connect(&*playlist_manager_, &PlaylistManager::CurrentSongChanged, &*context_view_, &ContextView::SongChanged);
    QObject::connect(&*player_, &Player::Playing, &*context_view_, &ContextView::Playing);
    QObject::connect(&*player_, &Player::Paused, &*context_view_, &ContextView::Paused);
    context_view_->resize(300, 500);
    context_view_->show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&*context_view_));

    PlaylistItemPtrList items;
    for (int i = 1; i <= 2; ++i) {
      Song song(Song::Source::Stream);
      song.Init(u"Title %1"_s.arg(i), u"Artist"_s, u"Album"_s, 200 * kNsecPerSec);
      song.set_url(QUrl(u"%1:song%2"_s.arg(scheme).arg(i)));
      song.set_synced_lyrics(u"[00:05.00]Song %1 line 1\n[00:50.00]Song %1 line 2\n[01:30.00]Song %1 line 3\n[03:00.00]Song %1 line 4"_s.arg(i));
      items << PlaylistItem::NewFromSong(song);
    }
    Playlist *playlist = playlist_manager_->active();
    playlist->Clear();
    playlist->InsertItems(items);

    engine_ = UseTestEngine();
    engine_->current_position_nanosec = 100 * kNsecPerSec;
    engine_->current_length_nanosec = 200 * kNsecPerSec;
    url_handler_.load_asynchronously = true;
    player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::First, Playlist::AutoScroll::Never, false);
    if (player_->is_current_track_loading()) LoadSucceeded(QUrl(u"test:song1"_s), QUrl(u"https://example.com/1"_s));
    EngineStateChanged(EngineBase::State::Playing);
    ASSERT_TRUE(WaitForActiveLine(u"Song 1 line 3"_s));

  }

  QStringList ActiveLines() const {

    QStringList lines;
    const QList<QTextEdit*> textedits = context_view_->findChildren<QTextEdit*>();
    for (const QTextEdit *textedit : textedits) {
      if (!textedit->toPlainText().contains("line 1"_L1)) continue;
      for (QTextBlock block = textedit->document()->begin(); block.isValid(); block = block.next()) {
        if (block.begin().fragment().charFormat().fontWeight() == QFont::Bold) lines << block.text();
      }
    }

    return lines;

  }

  bool WaitForActiveLine(const QString &line) const {
    return QTest::qWaitFor([this, &line]() { return ActiveLines() == QStringList(line); }, 2000);
  }

  // Checks that no line is active, longer than the interval for updating the line.
  void ExpectNoActiveLine() const {

    EXPECT_EQ(QStringList(), ActiveLines());
    for (int i = 0; i < 40; ++i) {
      QTest::qWait(10);
      ASSERT_EQ(QStringList(), ActiveLines());
    }

  }

  CollectionView collection_view_;
  AlbumCoverChoiceController album_cover_choice_controller_;
  std::unique_ptr<ContextView> context_view_;
  SharedPtr<TestEngine> engine_;
};

// Regression test: the context gets the next song before the engine plays it, so a line of the next song was active for the position in the previous song.
TEST_F(PlayerSyncedLyricsTest, NextSongHasNoActiveLineForPreviousSong) {

  PlayFirstSong(u"file"_s);
  if (HasFatalFailure()) return;

  player_->PlayAt(1, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  engine_->current_position_nanosec = 0;
  ExpectNoActiveLine();

  engine_->current_position_nanosec = 60 * kNsecPerSec;
  EXPECT_TRUE(WaitForActiveLine(u"Song 2 line 2"_s));

}

// Regression test: the engine has the previous song while the next song is loading, so the lines of the next song followed the previous song.
TEST_F(PlayerSyncedLyricsTest, LoadingSongHasNoActiveLineForPreviousSong) {

  PlayFirstSong(u"test"_s);
  if (HasFatalFailure()) return;

  player_->PlayAt(1, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  ASSERT_TRUE(player_->is_current_track_loading());
  ExpectNoActiveLine();

  LoadSucceeded(QUrl(u"test:song2"_s), QUrl(u"https://example.com/2"_s));
  engine_->current_position_nanosec = 60 * kNsecPerSec;
  EngineStateChanged(EngineBase::State::Playing);
  EXPECT_TRUE(WaitForActiveLine(u"Song 2 line 2"_s));

}

// The engine can report that it's paused before the active line is updated for the next song.
TEST_F(PlayerSyncedLyricsTest, SongStartedPausedHasActiveLine) {

  PlayFirstSong(u"file"_s);
  if (HasFatalFailure()) return;

  player_->PlayAt(1, true, 60 * kNsecPerSec, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  engine_->current_position_nanosec = 60 * kNsecPerSec;
  EngineStateChanged(EngineBase::State::Paused);
  EXPECT_TRUE(WaitForActiveLine(u"Song 2 line 2"_s));

}

TEST_F(PlayerTest, CurrentTrackIsNotLoadingAfterStop) {

  PlayFirstTrackAndLoadSecondTrack();
  ASSERT_TRUE(player_->is_current_track_loading());

  player_->Stop();
  EXPECT_FALSE(player_->is_current_track_loading());

}

// Regression test: the position of the previous track was returned to MPRIS clients for the current track while it was loading.
TEST_F(PlayerTest, PositionIsOffsetOfTrackWhichIsLoading) {

  const SharedPtr<TestEngine> engine = PlayFirstTrackAndLoadSecondTrack();
  if (HasFatalFailure()) return;
  engine->current_position_nanosec = 9'000'000'000LL;
  EXPECT_EQ(static_cast<qint64>(kSecondTrackOffset), player_->PositionNanosec());

  // The track doesn't progress while it's paused before it's loaded.
  player_->Pause();
  EngineStateChanged(EngineBase::State::Paused);
  EXPECT_EQ(static_cast<qint64>(kSecondTrackOffset), player_->PositionNanosec());

  // The engine has the track when it's loaded.
  SecondTrackLoaded();
  engine->current_position_nanosec = 6'000'000'000LL;
  EXPECT_EQ(6'000'000'000LL, player_->PositionNanosec());

}

TEST_F(PlayerTest, PositionIsKeptWhileLoadingExpiredStreamUrl) {

  const SharedPtr<TestEngine> engine = PlayTrackFollowedBySameTrack();
  if (HasFatalFailure()) return;
  engine->current_position_nanosec = 9'000'000'000LL;
  engine->current_state = EngineBase::State::Paused;
  EngineStateChanged(EngineBase::State::Paused);

  UnPauseWithExpiredStreamUrl();
  ASSERT_TRUE(player_->is_current_track_loading());
  EXPECT_EQ(9'000'000'000LL, player_->PositionNanosec());

}

// Regression test: seeking while the next track was loading seeked the previous track, and changed the scrobble point of the next track.
TEST_F(PlayerTest, SeekingWhileLoadingDoesNotSeekPreviousTrack) {

  const SharedPtr<TestEngine> engine = PlayFirstTrackAndLoadSecondTrack();
  const qint64 scrobble_point = playlist_manager_->active()->scrobble_point_nanosec();
  QSignalSpy spy_seeked(&*player_, &Player::Seeked);

  player_->SeekTo(8);
  player_->SeekToNanosec(8'000'000'000ULL);
  player_->SeekForward();
  player_->SeekBackward();
  EXPECT_TRUE(engine->seeked_offsets_nanosec.isEmpty());
  EXPECT_EQ(scrobble_point, playlist_manager_->active()->scrobble_point_nanosec());
  EXPECT_EQ(0, spy_seeked.count());

  // The track starts from its own offset, and can be seeked when it's loaded.
  SecondTrackLoaded();
  EXPECT_EQ(kSecondTrackOffset, engine->played_offset_nanosec);
  player_->SeekTo(8);
  EXPECT_EQ(QList<quint64>() << 8'000'000'000ULL, engine->seeked_offsets_nanosec);
  EXPECT_EQ(1, spy_seeked.count());

}

// Regression test: the position on the command line was used to seek the previous track, so the track to play was played from the start.
TEST_F(PlayerTest, TrackIsPlayedFromPosition) {

  const SharedPtr<TestEngine> engine = UseTestEngine();
  Playlist *playlist = playlist_manager_->active();
  Song song(Song::Source::Stream);
  song.Init(u"third"_s, u"Artist"_s, u"Album"_s, 200'000'000'000LL);
  song.set_url(QUrl(u"test:third"_s));
  playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(song));
  PlayTrackLoadingAsynchronously(0);
  LoadSucceeded(QUrl(u"test:first"_s), QUrl(u"https://example.com/first"_s));

  const auto play_third_track = [this](const quint64 seconds) {
    player_->PlayTrackFromPosition(2, seconds);
    LoadSucceeded(QUrl(u"test:third"_s), QUrl(u"https://example.com/third"_s));
  };

  play_third_track(60);
  EXPECT_EQ(2, playlist->current_row());
  EXPECT_EQ(QUrl(u"https://example.com/third"_s), engine->played_urls.constLast());
  EXPECT_EQ(60'000'000'000ULL, engine->played_offset_nanosec);
  EXPECT_EQ(160'000'000'000LL, playlist->scrobble_point_nanosec());

  play_third_track(0);
  EXPECT_EQ(0ULL, engine->played_offset_nanosec);
  EXPECT_EQ(100'000'000'000LL, playlist->scrobble_point_nanosec());

  // Is limited to the length.
  play_third_track(std::numeric_limits<quint64>::max());
  EXPECT_EQ(200'000'000'000ULL, engine->played_offset_nanosec);

  // A track which is not in the playlist doesn't change or seek the current track.
  const qsizetype played_count = engine->played_urls.count();
  player_->PlayTrackFromPosition(3, 60);
  EXPECT_EQ(2, playlist->current_row());
  EXPECT_EQ(played_count, engine->played_urls.count());
  EXPECT_TRUE(engine->seeked_offsets_nanosec.isEmpty());

}

TEST_F(PlayerTest, TrackWithoutLengthIsPlayedFromStart) {

  const SharedPtr<TestEngine> engine = UseTestEngine();
  Song song(Song::Source::Stream);
  song.Init(u"third"_s, u"Artist"_s, u"Album"_s, -1);
  song.set_url(QUrl(u"test:third"_s));
  playlist_manager_->active()->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(song));
  url_handler_.load_asynchronously = true;

  player_->PlayTrackFromPosition(2, 60);
  LoadSucceeded(QUrl(u"test:third"_s), QUrl(u"https://example.com/third"_s));
  EXPECT_EQ(QUrl(u"https://example.com/third"_s), engine->played_urls.constLast());
  EXPECT_EQ(0ULL, engine->played_offset_nanosec);

}

// Regression test: the position of the previous track was used to restart the track or play the previous track, so the previous track was seeked to the start when it had played for a while.
TEST_F(PlayerTest, RestartOrPreviousWhileLoadingPlaysPreviousTrack) {

  const SharedPtr<TestEngine> engine = PlayFirstTrackAndLoadSecondTrack();
  engine->current_position_nanosec = 9'000'000'000LL;

  player_->RestartOrPrevious();
  EXPECT_TRUE(engine->seeked_offsets_nanosec.isEmpty());
  EXPECT_EQ(0, playlist_manager_->active()->current_row());

}

TEST_F(PlayerTest, RestartOrPreviousRestartsTrackWithLength) {

  const SharedPtr<TestEngine> engine = PlayFirstTrackAndLoadSecondTrack();
  SecondTrackLoaded();
  engine->current_position_nanosec = 9'000'000'000LL;

  player_->RestartOrPrevious();
  EXPECT_EQ(QList<quint64>() << 0, engine->seeked_offsets_nanosec);
  EXPECT_EQ(1, playlist_manager_->active()->current_row());

}

// Regression test: nothing happened for a track without a length, like radio, after it had played for a while, since it can't be seeked.
TEST_F(PlayerTest, RestartOrPreviousPlaysPreviousTrackWithoutLength) {

  const SharedPtr<TestEngine> engine = PlayFirstTrackAndLoadSecondTrack();
  SecondTrackLoaded();
  engine->current_position_nanosec = 9'000'000'000LL;
  engine->current_length_nanosec = 0;

  player_->RestartOrPrevious();
  EXPECT_TRUE(engine->seeked_offsets_nanosec.isEmpty());
  EXPECT_EQ(0, playlist_manager_->active()->current_row());
  LoadSucceeded(QUrl(u"test:first"_s), QUrl(u"https://example.com/first"_s));
  EXPECT_EQ(QUrl(u"https://example.com/first"_s), engine->played_urls.constLast());

}

TEST_F(PlayerTest, RestartOrPreviousWhileLoadingExpiredStreamUrlRestartsTrack) {

  const SharedPtr<TestEngine> engine = PlayTrackFollowedBySameTrack();
  engine->current_position_nanosec = 9'000'000'000LL;
  engine->current_state = EngineBase::State::Paused;
  EngineStateChanged(EngineBase::State::Paused);
  UnPauseWithExpiredStreamUrl();
  ASSERT_TRUE(player_->is_current_track_loading());

  player_->RestartOrPrevious();
  EXPECT_EQ(0, playlist_manager_->active()->current_row());
  LoadSucceeded(QUrl(u"test:same"_s), QUrl(u"https://example.com/2"_s));
  EXPECT_EQ(QUrl(u"https://example.com/2"_s), engine->played_urls.constLast());
  EXPECT_EQ(0ULL, engine->played_offset_nanosec);

}

// Regression test: restarting a paused track cleared the time it was paused, so the stream URL, which can be expired, was not requested again when it was resumed.
TEST_F(PlayerTest, RestartOrPreviousWhilePausedRequestsExpiredStreamUrl) {

  const SharedPtr<TestEngine> engine = PlayTrackFollowedBySameTrack();
  engine->current_length_nanosec = 200 * kNsecPerSec;
  engine->current_position_nanosec = 60 * kNsecPerSec;
  engine->Pause();
  SetPausedWithExpiredStreamUrl();
  url_handler_.started_urls.clear();

  player_->RestartOrPrevious();
  EXPECT_EQ(EngineBase::State::Paused, engine->state());
  EXPECT_EQ(QList<quint64>() << 0, engine->seeked_offsets_nanosec);
  engine->current_position_nanosec = 0;

  player_->PlayPause(0, Playlist::AutoScroll::Never);
  EXPECT_EQ(QList<QUrl>() << QUrl(u"test:same"_s), url_handler_.started_urls);

  LoadSucceeded(QUrl(u"test:same"_s), QUrl(u"https://example.com/2"_s));
  EXPECT_EQ(QUrl(u"https://example.com/2"_s), engine->played_urls.constLast());
  EXPECT_EQ(0ULL, engine->played_offset_nanosec);
  EXPECT_FALSE(engine->played_paused);

}

// Regression test: a URL which was loading when its URL handler was unregistered, like when the streaming service was disabled, was never loaded again, since the URL handler didn't complete the load anymore.
TEST_F(PlayerTest, UnregisteredUrlHandlerDoesNotKeepUrlLoading) {

  PlayTrackLoadingAsynchronously(1);
  const QUrl url(u"test:second"_s);
  ASSERT_TRUE(IsLoading(url));

  url_handlers_->Unregister(&url_handler_);
  EXPECT_FALSE(IsLoading(url));
  EXPECT_TRUE(CurrentTrackLoadingUrl().isEmpty());

  // The URL is loaded again when the URL handler is registered again.
  url_handlers_->Register(&url_handler_);
  url_handler_.started_urls.clear();
  PlayTrackLoadingAsynchronously(1);
  EXPECT_EQ(QList<QUrl>() << url, url_handler_.started_urls);

}

// The track can already be loading when it's preloaded as the next track.
TEST_F(PlayerTest, EndOfPreviousTrackDoesNotSkipTrackAlreadyLoading) {

  PlayTrackLoadingAsynchronously(1);
  PlayTrackLoadingAsynchronously(1);
  url_handler_.started_urls.clear();

  TrackEnded();

  EXPECT_EQ(1, playlist_manager_->active()->current_row());
  EXPECT_TRUE(url_handler_.started_urls.isEmpty());

}

TEST_F(PlayerTest, PreviousTrackAboutToEndDoesNotPreloadWhileLoading) {

  PlayTrackLoadingAsynchronously(0);
  url_handler_.started_urls.clear();

  TrackAboutToEnd();

  EXPECT_TRUE(url_handler_.started_urls.isEmpty());

}

// When the track finished loading, the end of a track is the end of that track again.
TEST_F(PlayerTest, TrackEndedChangesTrackAfterLoadFinished) {

  PlayTrackLoadingAsynchronously(0);
  LoadFailed(QUrl(u"test:first"_s));

  TrackEnded();

  EXPECT_EQ(1, playlist_manager_->active()->current_row());

}

// Regression test: when the track ended while it was fading out to pause, the next track started playing, although playback was paused.
TEST_F(PlayerTest, NextTrackStartsPausedWhenTrackEndedWhilePaused) {

  const SharedPtr<TestEngine> engine = UseTestEngine();

  for (const bool paused : {true, false}) {
    SCOPED_TRACE(paused);
    PlayTrackLoadingAsynchronously(0);
    LoadSucceeded(QUrl(u"test:first"_s), QUrl(u"https://example.com/first"_s));
    EngineStateChanged(EngineBase::State::Playing);
    if (paused) {
      player_->Pause();
      EngineStateChanged(EngineBase::State::Paused);
    }

    // The pipeline is removed when the track ended.
    engine->current_state = EngineBase::State::Empty;
    TrackEnded();
    EXPECT_EQ(1, playlist_manager_->active()->current_row());
    SecondTrackLoaded();
    EXPECT_EQ(QUrl(u"https://example.com/second"_s), engine->played_urls.last());
    EXPECT_EQ(paused, engine->played_paused);
  }

}

// The next track can still be resumed while it's loading.
TEST_F(PlayerTest, NextTrackPlaysWhenResumedWhileLoadingAfterTrackEndedWhilePaused) {

  const SharedPtr<TestEngine> engine = UseTestEngine();
  PlayTrackLoadingAsynchronously(0);
  LoadSucceeded(QUrl(u"test:first"_s), QUrl(u"https://example.com/first"_s));
  EngineStateChanged(EngineBase::State::Paused);
  engine->current_state = EngineBase::State::Empty;
  TrackEnded();

  player_->PlayPause();
  SecondTrackLoaded();
  EXPECT_FALSE(engine->played_paused);

}

// Regression test: when the next track was the same track, the URL loaded for preloading it was taken as the URL for the current track, so the current track was played again from the start each time it was about to end, and the next track was never played.
TEST_F(PlayerTest, PreloadsNextTrackWithSameUrl) {

  const SharedPtr<TestEngine> engine = PlayTrackFollowedBySameTrack();
  if (HasFatalFailure()) return;
  ASSERT_EQ(QList<QUrl>() << QUrl(u"https://example.com/1"_s), engine->played_urls);

  TrackAboutToEnd();
  LoadSucceeded(QUrl(u"test:same"_s), QUrl(u"https://example.com/2"_s));
  EXPECT_EQ(QList<QUrl>() << QUrl(u"https://example.com/1"_s), engine->played_urls);
  EXPECT_EQ(QList<QUrl>() << QUrl(u"https://example.com/2"_s), engine->preloaded_urls);
  EXPECT_EQ(0, playlist_manager_->active()->current_row());

  // The next track plays the preloaded URL.
  TrackEnded();
  EXPECT_EQ(1, playlist_manager_->active()->current_row());
  EXPECT_EQ(QList<QUrl>() << QUrl(u"https://example.com/1"_s) << QUrl(u"https://example.com/2"_s), engine->played_urls);

}

// Regression test: when the current track was removed while it was loading, it was never played, and the engine kept playing the previous track.
TEST_F(PlayerTest, TrackRemovedWhileLoadingIsPlayedWhenLoaded) {

  enum class RemoveType {
    Remove,
    Clear,
    Close
  };
  for (const RemoveType remove_type : {RemoveType::Remove, RemoveType::Clear, RemoveType::Close}) {
    SCOPED_TRACE(static_cast<int>(remove_type));
    playlist_manager_->New(u"New"_s);
    playlist_manager_->SetActivePlaylist(playlist_manager_->current_id());
    Playlist *playlist = playlist_manager_->active();
    playlist->InsertItems(PlaylistItemPtrList() << MakeItem(u"first"_s) << MakeItem(u"second"_s));
    const SharedPtr<TestEngine> engine = PlayFirstTrackAndLoadSecondTrack();
    if (HasFatalFailure()) return;
    const PlaylistItemPtr item = player_->GetCurrentItem();

    switch (remove_type) {
      case RemoveType::Remove:
        ASSERT_TRUE(playlist->removeRows(1, 1));
        break;
      case RemoveType::Clear:
        playlist->Clear();
        break;
      case RemoveType::Close:
        ASSERT_TRUE(playlist_manager_->Close(playlist->id()));
        break;
    }
    ASSERT_NE(item, playlist_manager_->active()->current_item());

    SecondTrackLoaded();
    EXPECT_EQ(QList<QUrl>() << QUrl(u"https://example.com/first"_s) << QUrl(u"https://example.com/second"_s), engine->played_urls);
    EXPECT_EQ(kSecondTrackOffset, engine->played_offset_nanosec);
    EXPECT_EQ(item, player_->GetCurrentItem());
    EXPECT_EQ(QUrl(u"https://example.com/second"_s), item->EffectiveUrl());
    EXPECT_FALSE(player_->is_current_track_loading());
  }

}

// Regression test: the error was ignored when the track was removed while it was loading, so the next track was not played.
TEST_F(PlayerTest, NextTrackIsPlayedWhenRemovedTrackFailsToLoad) {

  SetContinueOnError(true);
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertItems(PlaylistItemPtrList() << MakeItem(u"third"_s));
  const SharedPtr<TestEngine> engine = PlayFirstTrackAndLoadSecondTrack();
  if (HasFatalFailure()) return;
  ASSERT_TRUE(playlist->removeRows(1, 1));
  LoadFailed(QUrl(u"test:second"_s));
  EXPECT_TRUE(QTest::qWaitFor([playlist]() { return playlist->current_row() == 1; }, 5000));
  SetContinueOnError(false);
  LoadSucceeded(QUrl(u"test:third"_s), QUrl(u"https://example.com/third"_s));
  EXPECT_EQ(QList<QUrl>() << QUrl(u"https://example.com/first"_s) << QUrl(u"https://example.com/third"_s), engine->played_urls);

}

// Regression test: new metadata from the stream, like the title of the next song on a radio station, was ignored when the playing track was not in the playlist anymore.
TEST_F(PlayerTest, StreamMetadataOfRemovedTrackIsUpdated) {

  enum class RemoveType {
    Remove,
    Clear,
    Close
  };
  for (const RemoveType remove_type : {RemoveType::Remove, RemoveType::Clear, RemoveType::Close}) {
    SCOPED_TRACE(static_cast<int>(remove_type));
    playlist_manager_->New(u"New"_s);
    playlist_manager_->SetActivePlaylist(playlist_manager_->current_id());
    Playlist *playlist = playlist_manager_->active();
    Song radio(Song::Source::Stream);
    radio.Init(u"Radio"_s, QString(), QString(), -1);
    radio.set_url(QUrl(u"https://example.com/radio"_s));
    playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(radio));
    UseTestEngine();
    player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
    const PlaylistItemPtr item = player_->GetCurrentItem();
    ASSERT_TRUE(item);

    switch (remove_type) {
      case RemoveType::Remove:
        ASSERT_TRUE(playlist->removeRows(0, 1));
        break;
      case RemoveType::Clear:
        playlist->Clear();
        break;
      case RemoveType::Close:
        ASSERT_TRUE(playlist_manager_->Close(playlist->id()));
        break;
    }
    ASSERT_NE(item, playlist_manager_->active()->current_item());

    QSignalSpy spy_song_changed(&*playlist_manager_, &PlaylistManager::CurrentSongChanged);
    QSignalSpy spy_metadata_changed(&*playlist_manager_, &PlaylistManager::CurrentSongMetadataChanged);

    EngineMetadata engine_metadata;
    engine_metadata.type = EngineMetadata::Type::Any;
    engine_metadata.media_url = radio.url();
    engine_metadata.title = u"Next song"_s;
    EngineMetadataReceived(engine_metadata);
    EXPECT_EQ(u"Next song"_s, item->EffectiveMetadata().title());
    ASSERT_EQ(1, spy_song_changed.count());
    EXPECT_EQ(u"Next song"_s, spy_song_changed.first().at(0).value<Song>().title());
    EXPECT_EQ(0, spy_metadata_changed.count());

    // Only the length is new.
    engine_metadata.length = 123;
    EngineMetadataReceived(engine_metadata);
    EXPECT_EQ(123, item->EffectiveMetadata().length_nanosec());
    EXPECT_EQ(1, spy_song_changed.count());
    EXPECT_EQ(1, spy_metadata_changed.count());

    // Nothing changed.
    EngineMetadataReceived(engine_metadata);
    EXPECT_EQ(1, spy_song_changed.count());
    EXPECT_EQ(1, spy_metadata_changed.count());
  }

}

// Regression test: each change of the bitrate while a track was playing was notified as changed metadata, which is about every second for tracks with a variable bitrate.
TEST_F(PlayerTest, VariableBitrateIsNotNotifiedAsChangedMetadata) {

  for (const bool removed : {false, true}) {
    SCOPED_TRACE(removed);
    playlist_manager_->New(u"Playlist"_s);
    playlist_manager_->SetActivePlaylist(playlist_manager_->current_id());
    Playlist *playlist = playlist_manager_->active();
    Song song(Song::Source::Stream);
    song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 1000);
    song.set_url(QUrl(u"https://example.com/song"_s));
    song.set_bitrate(900);
    playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(song));
    UseTestEngine();
    player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
    const PlaylistItemPtr item = player_->GetCurrentItem();
    ASSERT_TRUE(item);
    if (removed) {
      ASSERT_TRUE(playlist->removeRows(0, 1));
    }

    QSignalSpy spy_song_changed(&*playlist_manager_, &PlaylistManager::CurrentSongChanged);
    QSignalSpy spy_metadata_changed(&*playlist_manager_, &PlaylistManager::CurrentSongMetadataChanged);
    QSignalSpy spy_item_changed(&*playlist_manager_, &PlaylistManager::PlaylistItemMetadataChanged);
    QSignalSpy spy_variable_bitrate_changed(&*playlist_manager_, &PlaylistManager::CurrentSongVariableBitrateChanged);

    EngineMetadata engine_metadata;
    engine_metadata.type = EngineMetadata::Type::Current;
    engine_metadata.media_url = song.url();
    for (const int variable_bitrate : {1000, 1100, 1100}) {
      engine_metadata.variable_bitrate = variable_bitrate;
      EngineMetadataReceived(engine_metadata);
      EXPECT_EQ(variable_bitrate, item->EffectiveMetadata().variable_bitrate());
    }
    EXPECT_EQ(900, item->EffectiveMetadata().bitrate());
    EXPECT_EQ(0, spy_song_changed.count());
    EXPECT_EQ(0, spy_metadata_changed.count());
    EXPECT_EQ(0, spy_item_changed.count());
    ASSERT_EQ(2, spy_variable_bitrate_changed.count());
    EXPECT_EQ(1100, spy_variable_bitrate_changed.last().at(0).value<Song>().variable_bitrate());

    // It's kept when the song is updated, like when it's rated.
    if (!removed) {
      song.set_rating(0.5F);
      ASSERT_TRUE(playlist->UpdateItemMetadata(0, item, song, false));
      EXPECT_EQ(1100, item->EffectiveMetadata().variable_bitrate());
    }
  }

}

// Regression test: the length found for the playing track was lost when another playlist was made active, like when its playlist was closed.
// It's only cleared when the track is not playing anymore, so the playlist shows the original metadata again.
TEST_F(PlayerTest, StreamMetadataIsKeptUntilTrackIsNotPlaying) {

  enum class EndType {
    Play,
    Stop,
    Close
  };
  for (const EndType end_type : {EndType::Play, EndType::Stop, EndType::Close}) {
    SCOPED_TRACE(static_cast<int>(end_type));
    playlist_manager_->New(u"Other"_s);
    const int other_id = playlist_manager_->current_id();
    playlist_manager_->New(u"Radio"_s);
    const int radio_id = playlist_manager_->current_id();
    playlist_manager_->SetActivePlaylist(radio_id);
    Playlist *playlist = playlist_manager_->active();
    Song radio(Song::Source::Stream);
    radio.Init(u"Radio"_s, QString(), QString(), -1);
    radio.set_url(QUrl(u"https://example.com/radio"_s));
    playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(radio));
    UseTestEngine();
    player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
    const PlaylistItemPtr item = player_->GetCurrentItem();
    ASSERT_TRUE(item);

    EngineMetadata engine_metadata;
    engine_metadata.type = EngineMetadata::Type::Any;
    engine_metadata.media_url = radio.url();
    engine_metadata.title = u"Song"_s;
    engine_metadata.length = 123;
    EngineMetadataReceived(engine_metadata);

    if (end_type == EndType::Close) {
      ASSERT_TRUE(playlist_manager_->Close(radio_id));
    }
    else {
      playlist_manager_->SetActivePlaylist(other_id);
      EXPECT_EQ(-1, playlist->current_row());
    }
    ASSERT_NE(radio_id, playlist_manager_->active_id());
    EXPECT_EQ(item, player_->GetCurrentItem());
    EXPECT_EQ(u"Song"_s, item->EffectiveMetadata().title());
    EXPECT_EQ(123, item->EffectiveMetadata().length_nanosec());
    if (end_type == EndType::Close) continue;

    QSignalSpy spy_data_changed(playlist, &Playlist::dataChanged);
    if (end_type == EndType::Play) {
      playlist_manager_->active()->InsertItems(PlaylistItemPtrList() << MakeItem(u"other"_s));
      player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
      EXPECT_NE(item, player_->GetCurrentItem());
    }
    else {
      player_->Stop();
      EXPECT_FALSE(player_->GetCurrentItem());
    }
    EXPECT_FALSE(item->HasStreamMetadata());
    EXPECT_EQ(u"Radio"_s, playlist->index(0, static_cast<int>(Playlist::Column::Title)).data().toString());
    EXPECT_FALSE(spy_data_changed.isEmpty());
  }

}

// Regression test: the stream was never loaded again for a removed track, so it stayed paused.
TEST_F(PlayerTest, RemovedTrackWithExpiredStreamUrlIsResumed) {

  const SharedPtr<TestEngine> engine = PlayTrackFollowedBySameTrack();
  if (HasFatalFailure()) return;

  playlist_manager_->active()->Clear();
  UnPauseWithExpiredStreamUrl();
  LoadSucceeded(QUrl(u"test:same"_s), QUrl(u"https://example.com/2"_s));
  EXPECT_EQ(QList<QUrl>() << QUrl(u"https://example.com/1"_s) << QUrl(u"https://example.com/2"_s), engine->played_urls);

}

// The current track ended before the URL was loaded for the next track, so it's the URL for the current track now.
TEST_F(PlayerTest, NextTrackWithSameUrlPlaysWhenLoadedAfterTrackEnded) {

  const SharedPtr<TestEngine> engine = PlayTrackFollowedBySameTrack();
  if (HasFatalFailure()) return;

  TrackAboutToEnd();
  TrackEnded();
  ASSERT_EQ(1, playlist_manager_->active()->current_row());
  LoadSucceeded(QUrl(u"test:same"_s), QUrl(u"https://example.com/2"_s));
  EXPECT_EQ(QList<QUrl>() << QUrl(u"https://example.com/1"_s) << QUrl(u"https://example.com/2"_s), engine->played_urls);
  EXPECT_TRUE(engine->preloaded_urls.isEmpty());
  EXPECT_EQ(1, playlist_manager_->active()->current_row());

}

// The current track is still playing when preloading the next track fails, so it's not skipped.
TEST_F(PlayerTest, PreloadErrorOfSameUrlDoesNotSkipCurrentTrack) {

  const SharedPtr<TestEngine> engine = PlayTrackFollowedBySameTrack();
  if (HasFatalFailure()) return;

  TrackAboutToEnd();
  LoadFailed(QUrl(u"test:same"_s));
  QCoreApplication::processEvents();
  EXPECT_EQ(0, playlist_manager_->active()->current_row());
  EXPECT_EQ(1, engine->played_urls.count());

}

// The URL is only loaded once when playing is continued while it's loading for the next track, but it's for the current track then.
TEST_F(PlayerTest, UnPauseWhileNextTrackWithSameUrlIsLoading) {

  const SharedPtr<TestEngine> engine = PlayTrackFollowedBySameTrack();
  if (HasFatalFailure()) return;

  TrackAboutToEnd();
  url_handler_.started_urls.clear();
  UnPauseWithExpiredStreamUrl();
  EXPECT_TRUE(url_handler_.started_urls.isEmpty());
  LoadSucceeded(QUrl(u"test:same"_s), QUrl(u"https://example.com/2"_s));
  EXPECT_EQ(QList<QUrl>() << QUrl(u"https://example.com/1"_s) << QUrl(u"https://example.com/2"_s), engine->played_urls);
  EXPECT_EQ(0, playlist_manager_->active()->current_row());

}

// Regression test: the stream URL preloaded for the next track was kept when other tracks were queued in front of it, and played later, when it could have expired.
TEST_F(PlayerTest, PreloadedStreamUrlIsNotUsedForLaterTrackChange) {

  const SharedPtr<TestEngine> engine = UseTestEngine();
  Playlist *playlist = playlist_manager_->active();
  playlist->Clear();
  PlaylistItemPtrList items;
  for (const QString &title : {u"a"_s, u"b"_s, u"c"_s}) {
    Song song(Song::Source::Tidal);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"test:"_s + title));
    items << PlaylistItem::NewFromSong(song);
  }
  playlist->InsertItems(items);
  PlayTrackLoadingAsynchronously(0);
  if (HasFatalFailure()) return;
  LoadSucceeded(QUrl(u"test:a"_s), QUrl(u"https://example.com/a"_s));

  // The URL of the next track is loaded, then another track is queued in front of it, and the track itself after that.
  TrackAboutToEnd();
  LoadSucceeded(QUrl(u"test:b"_s), QUrl(u"https://example.com/b1"_s));
  ASSERT_EQ(QList<QUrl>() << QUrl(u"https://example.com/b1"_s), engine->preloaded_urls);
  playlist->queue()->ToggleTracks(QModelIndexList() << playlist->index(2, 0) << playlist->index(1, 0));
  url_handler_.started_urls.clear();
  TrackEnded();
  ASSERT_EQ(2, playlist->current_row());
  EXPECT_EQ(QList<QUrl>() << QUrl(u"test:c"_s), url_handler_.started_urls);
  LoadSucceeded(QUrl(u"test:c"_s), QUrl(u"https://example.com/c"_s));

  // The URL is loaded again for the track which was postponed.
  url_handler_.started_urls.clear();
  TrackAboutToEnd();
  EXPECT_EQ(QList<QUrl>() << QUrl(u"test:b"_s), url_handler_.started_urls);
  LoadSucceeded(QUrl(u"test:b"_s), QUrl(u"https://example.com/b2"_s));
  TrackEnded();
  EXPECT_EQ(1, playlist->current_row());
  ASSERT_FALSE(engine->played_urls.isEmpty());
  EXPECT_EQ(QUrl(u"https://example.com/b2"_s), engine->played_urls.last());

  // The next track has the URL of its earlier playback, and ends before its URL is loaded again, it's played when it's loaded.
  url_handler_.started_urls.clear();
  TrackAboutToEnd();
  EXPECT_EQ(QList<QUrl>() << QUrl(u"test:c"_s), url_handler_.started_urls);
  TrackEnded();
  ASSERT_EQ(2, playlist->current_row());
  EXPECT_EQ(QUrl(u"https://example.com/b2"_s), engine->played_urls.last());
  LoadSucceeded(QUrl(u"test:c"_s), QUrl(u"https://example.com/c2"_s));
  EXPECT_EQ(QUrl(u"https://example.com/c2"_s), engine->played_urls.last());

}

// Regression test: pausing while the URL of the current track was loading only paused the previous track, which the engine still plays, so the current track was played when it was loaded, and from the position of the previous track.
TEST_F(PlayerTest, PauseWhileLoadingStartsTrackPaused) {

  for (const bool play_pause : {true, false}) {
    SCOPED_TRACE(play_pause ? "PlayPause" : "Pause");
    const SharedPtr<TestEngine> engine = PlayFirstTrackAndLoadSecondTrack();
    if (HasFatalFailure()) return;

    if (play_pause) {
      player_->PlayPause();
    }
    else {
      player_->Pause();
    }
    EXPECT_EQ(EngineBase::State::Paused, engine->state());
    EngineStateChanged(EngineBase::State::Paused);

    SecondTrackLoaded();
    EXPECT_EQ(QUrl(u"https://example.com/second"_s), engine->played_urls.constLast());
    EXPECT_TRUE(engine->played_paused);
    EXPECT_EQ(kSecondTrackOffset, engine->played_offset_nanosec);
  }

}

TEST_F(PlayerTest, ResumeWhileLoadingStartsTrackPlaying) {

  const SharedPtr<TestEngine> engine = PlayFirstTrackAndLoadSecondTrack();
  if (HasFatalFailure()) return;

  player_->PlayPause();
  EngineStateChanged(EngineBase::State::Paused);
  player_->PlayPause();
  // The previous track is continued until the track is loaded.
  EXPECT_EQ(EngineBase::State::Playing, engine->state());
  EngineStateChanged(EngineBase::State::Playing);

  SecondTrackLoaded();
  EXPECT_EQ(QUrl(u"https://example.com/second"_s), engine->played_urls.constLast());
  EXPECT_FALSE(engine->played_paused);
  EXPECT_EQ(kSecondTrackOffset, engine->played_offset_nanosec);

}

// When the previous track ended before the URL was loaded, there's nothing the engine can pause, and the engine doesn't report another state.
TEST_F(PlayerTest, PauseWhileLoadingAfterPreviousTrackEnded) {

  const SharedPtr<TestEngine> engine = PlayFirstTrackAndLoadSecondTrack();
  if (HasFatalFailure()) return;
  engine->current_state = EngineBase::State::Idle;

  QSignalSpy spy_paused(&*player_, &Player::Paused);
  QSignalSpy spy_playing(&*player_, &Player::Playing);
  player_->PlayPause();
  EXPECT_EQ(1, spy_paused.count());
  player_->PlayPause();
  EXPECT_EQ(1, spy_playing.count());
  player_->PlayPause();
  EXPECT_EQ(2, spy_paused.count());

  SecondTrackLoaded();
  EXPECT_TRUE(engine->played_paused);
  EXPECT_EQ(kSecondTrackOffset, engine->played_offset_nanosec);

}

// Playing a track while the previous track is paused, then pressing play again while it's loading doesn't pause it.
TEST_F(PlayerTest, ResumeWhileLoadingAfterPausedTrackKeepsPlaying) {

  const SharedPtr<TestEngine> engine = PlayFirstTrackAndLoadSecondTrack();
  if (HasFatalFailure()) return;
  engine->current_state = EngineBase::State::Paused;
  EngineStateChanged(EngineBase::State::Paused);

  player_->PlayPause();
  SecondTrackLoaded();
  EXPECT_FALSE(engine->played_paused);
  EXPECT_EQ(kSecondTrackOffset, engine->played_offset_nanosec);

}

// Regression test: pressing play or pause while the track which playback was resumed with at startup was loading started it from the beginning.
TEST_F(PlayerTest, PlayWhileLoadingTrackResumedPausedKeepsPosition) {

  const SharedPtr<TestEngine> engine = ResumePlaybackLoadingAsynchronously(EngineBase::State::Paused);
  if (HasFatalFailure()) return;

  player_->PlayPause();
  LoadSucceeded(CurrentTrackLoadingUrl(), QUrl(u"https://example.com/resumed"_s));
  ASSERT_FALSE(engine->played_urls.isEmpty());
  EXPECT_FALSE(engine->played_paused);
  EXPECT_EQ(kResumedPositionSec * kNsecPerSec, engine->played_offset_nanosec);

}

TEST_F(PlayerTest, PauseWhileLoadingTrackResumedPlayingKeepsPosition) {

  const SharedPtr<TestEngine> engine = ResumePlaybackLoadingAsynchronously(EngineBase::State::Playing);
  if (HasFatalFailure()) return;

  player_->PlayPause();
  LoadSucceeded(CurrentTrackLoadingUrl(), QUrl(u"https://example.com/resumed"_s));
  ASSERT_FALSE(engine->played_urls.isEmpty());
  EXPECT_TRUE(engine->played_paused);
  EXPECT_EQ(kResumedPositionSec * kNsecPerSec, engine->played_offset_nanosec);

}

// Regression test: restarting the current track with Previous counted as skipping it.
TEST_F(PlayerTest, PreviousRestartingTrackDoesNotCountSkip) {

  UseRestartBehaviourWithLastPressed(QDateTime::currentDateTime().addSecs(-10));
  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, true);
  url_handler_.started_urls.clear();
  QSignalSpy spy_skipped(&*player_, &Player::TrackSkipped);

  player_->Previous();

  EXPECT_EQ(0, spy_skipped.count());
  EXPECT_EQ(0, playlist_manager_->active()->current_row());

}

// Regression test: when stopped, Next played nothing with repeat album and "Stop after each track", and Previous played nothing.
TEST_F(PlayerTest, NextAndPreviousPlayWhenStopped) {

  UseTestEngine();
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertItems(PlaylistItemPtrList() << MakeItem(u"third"_s) << MakeItem(u"fourth"_s));
  ASSERT_EQ(4, playlist->rowCount());

  for (const PlaylistSequence::RepeatMode repeat_mode : {PlaylistSequence::RepeatMode::Off, PlaylistSequence::RepeatMode::Album, PlaylistSequence::RepeatMode::OneByOne}) {
    SCOPED_TRACE(static_cast<int>(repeat_mode));
    sequence_.SetRepeatMode(repeat_mode);
    PlayTrackLoadingAsynchronously(1);
    if (HasFatalFailure()) return;

    player_->Stop();
    ASSERT_EQ(-1, playlist->current_row());
    player_->Next();
    EXPECT_EQ(2, playlist->current_row());
    ASSERT_TRUE(player_->GetCurrentItem());
    EXPECT_EQ(u"third"_s, player_->GetCurrentItem()->EffectiveMetadata().title());

    player_->Stop();
    player_->Previous();
    EXPECT_EQ(1, playlist->current_row());
    ASSERT_TRUE(player_->GetCurrentItem());
    EXPECT_EQ(u"second"_s, player_->GetCurrentItem()->EffectiveMetadata().title());
  }

}

// Regression test: when playback stopped after a track, Next skipped the track which was going to play next, a queued track was not played at all.
TEST_F(PlayerTest, NextPlaysTrackWhichPlaybackStoppedBefore) {

  UseTestEngine();
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertItems(PlaylistItemPtrList() << MakeItem(u"third"_s) << MakeItem(u"fourth"_s));
  ASSERT_EQ(4, playlist->rowCount());
  const auto play_first_track = [this]() {
    PlayTrackLoadingAsynchronously(0);
    LoadSucceeded(QUrl(u"test:first"_s), QUrl(u"https://example.com/first"_s));
  };

  // Stop after this track.
  play_first_track();
  if (HasFatalFailure()) return;
  player_->StopAfterCurrent();
  TrackEnded();
  ASSERT_EQ(-1, playlist->current_row());
  ASSERT_EQ(1, playlist->last_played_row());
  // Stopping again doesn't change it.
  player_->Stop();
  EXPECT_EQ(1, playlist->next_row());
  player_->Next();
  EXPECT_EQ(1, playlist->current_row());
  EXPECT_EQ(2, playlist->next_row());

  // The track was played now, so Next continues after it.
  player_->Stop();
  EXPECT_EQ(2, playlist->next_row());

  // Previous plays the track which playback stopped after.
  play_first_track();
  if (HasFatalFailure()) return;
  player_->StopAfterCurrent();
  TrackEnded();
  player_->Previous();
  EXPECT_EQ(0, playlist->current_row());

  // The track is skipped when it's selected to be skipped.
  play_first_track();
  if (HasFatalFailure()) return;
  player_->StopAfterCurrent();
  TrackEnded();
  playlist->item_at(1)->SetShouldSkip(true);
  EXPECT_EQ(2, playlist->next_row());
  playlist->item_at(1)->SetShouldSkip(false);
  EXPECT_EQ(1, playlist->next_row());

  // Stop after each track, also when Next stops the playing track.
  sequence_.SetRepeatMode(PlaylistSequence::RepeatMode::OneByOne);
  for (const bool ended : {true, false}) {
    SCOPED_TRACE(ended);
    play_first_track();
    if (HasFatalFailure()) return;
    if (ended) {
      TrackEnded();
    }
    else {
      player_->Next();
    }
    ASSERT_EQ(-1, playlist->current_row());
    player_->Next();
    EXPECT_EQ(1, playlist->current_row());
  }

  // The track from the queue is played first, then the tracks which are still queued.
  play_first_track();
  if (HasFatalFailure()) return;
  playlist->queue()->ToggleTracks(QModelIndexList() << playlist->index(3, 0) << playlist->index(2, 0));
  TrackEnded();
  ASSERT_EQ(-1, playlist->current_row());
  player_->Next();
  EXPECT_EQ(3, playlist->current_row());
  EXPECT_EQ(2, playlist->next_row());
  playlist->queue()->Clear();

  // With repeat track, the same track is next, but it was already played, and Next overrides it.
  sequence_.SetRepeatMode(PlaylistSequence::RepeatMode::Track);
  play_first_track();
  if (HasFatalFailure()) return;
  player_->StopAfterCurrent();
  TrackEnded();
  ASSERT_EQ(-1, playlist->current_row());
  ASSERT_EQ(0, playlist->last_played_row());
  player_->Next();
  EXPECT_EQ(1, playlist->current_row());

}

// Regression test: in a dynamic playlist, Previous played another track when the previous track was after the current track, since it's moved after the history when it's set as the current track.
TEST_F(PlayerTest, PreviousInDynamicPlaylistPlaysPreviousTrack) {

  Playlist *playlist = playlist_manager_->active();
  playlist->InsertSmartPlaylist(make_shared<TestDynamicGenerator>());
  ASSERT_TRUE(playlist->is_dynamic());
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return playlist->rowCount() >= 6; }));

  for (int row = 0; row < 4; ++row) {
    PlayTrackLoadingAsynchronously(row);
    if (HasFatalFailure()) return;
    ASSERT_EQ(row, playlist->current_row());
  }
  const PlaylistItemPtr previous_item = player_->GetCurrentItem();

  // A track in the history is played again, it's moved after the history, so the previous track is one row before it.
  PlayTrackLoadingAsynchronously(0);
  if (HasFatalFailure()) return;
  ASSERT_EQ(3, playlist->current_row());
  ASSERT_EQ(2, playlist->previous_row());

  // The previous track is played with Previous, so it's not moved, the history ends at it.
  player_->Previous();

  EXPECT_EQ(previous_item, player_->GetCurrentItem());
  EXPECT_EQ(previous_item, playlist->current_item());
  EXPECT_EQ(2, playlist->current_row());

}

// Regression test: when the playing track and all the upcoming tracks of a dynamic playlist were removed, like when their files are deleted, playback stopped, since the new tracks were still being generated.
TEST_F(PlayerTest, NextWaitsForTracksOfDynamicPlaylist) {

  UseTestEngine();
  Playlist *playlist = playlist_manager_->active();
  const SharedPtr<TestDynamicGenerator> generator = make_shared<TestDynamicGenerator>();
  playlist->InsertSmartPlaylist(generator);
  ASSERT_TRUE(playlist->is_dynamic());
  // Removes the playing track and all the tracks after it, the tracks before it are kept.
  const auto remove_upcoming = [this, playlist]() {
    ASSERT_TRUE(QTest::qWaitFor([playlist]() { return playlist->dynamic_future_length() >= 4; }, 5000));
    PlayTrackLoadingAsynchronously(playlist->dynamic_history_length());
    ASSERT_TRUE(QTest::qWaitFor([playlist]() { return playlist->dynamic_future_length() >= 4; }, 5000));
    const QUrl url = player_->GetCurrentItem()->OriginalUrl();
    LoadSucceeded(url, QUrl(u"https://example.com/stream"_s));
    ASSERT_GT(playlist->current_row(), 0);
    ASSERT_TRUE(playlist->removeRows(playlist->current_row(), playlist->rowCount() - playlist->current_row()));
    ASSERT_EQ(-1, playlist->current_row());
    ASSERT_EQ(-1, playlist->next_row());
  };
  PlayTrackLoadingAsynchronously(0);
  if (HasFatalFailure()) return;
  QSignalSpy spy_finished(&*player_, &Player::PlaylistFinished);

  for (const bool ended : {false, true}) {
    SCOPED_TRACE(ended);
    remove_upcoming();
    if (HasFatalFailure()) return;
    const PlaylistItemPtr removed_item = player_->GetCurrentItem();
    if (ended) {
      TrackEnded();
    }
    else {
      player_->Next();
      // Pressed again.
      player_->Next();
    }
    EXPECT_TRUE(QTest::qWaitFor([playlist]() { return playlist->current_row() != -1; }, 5000));
    ASSERT_TRUE(player_->GetCurrentItem());
    EXPECT_NE(removed_item, player_->GetCurrentItem());
    EXPECT_EQ(playlist->current_item(), player_->GetCurrentItem());
    // Only one track is started, the one after the history.
    EXPECT_TRUE(QTest::qWaitFor([playlist]() { return playlist->dynamic_future_length() >= 4; }, 5000));
    EXPECT_EQ(playlist->dynamic_history_length() - 1, playlist->current_row());
    EXPECT_EQ(4, playlist->dynamic_future_length());
  }
  EXPECT_EQ(0, spy_finished.count());

  // The next track starts paused when the track ended while paused.
  remove_upcoming();
  if (HasFatalFailure()) return;
  EngineStateChanged(EngineBase::State::Paused);
  TrackEnded();
  EXPECT_TRUE(QTest::qWaitFor([playlist]() { return playlist->current_row() != -1; }, 5000));
  EXPECT_TRUE(PlaysPaused());
  EngineStateChanged(EngineBase::State::Playing);

  // Stopping while waiting doesn't start the next track.
  remove_upcoming();
  if (HasFatalFailure()) return;
  player_->Next();
  player_->Stop();
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return playlist->dynamic_future_length() >= 4; }, 5000));
  QCoreApplication::processEvents();
  EXPECT_EQ(-1, playlist->current_row());
  EXPECT_FALSE(player_->GetCurrentItem());

  // Playback stops when there are no more tracks.
  remove_upcoming();
  if (HasFatalFailure()) return;
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return playlist->dynamic_future_length() >= 4; }, 5000));
  generator->no_more_items = true;
  ASSERT_TRUE(playlist->removeRows(playlist->dynamic_history_length(), playlist->dynamic_future_length()));
  player_->Next();
  EXPECT_EQ(0, spy_finished.count());
  EXPECT_TRUE(QTest::qWaitFor([&spy_finished]() { return spy_finished.count() > 0; }, 5000));
  EXPECT_FALSE(player_->GetCurrentItem());
  EXPECT_FALSE(playlist->is_dynamic());

}

// Regression test: when Previous restarts the current track, it did nothing when stopped, or when the current track was removed.
TEST_F(PlayerTest, PreviousWithoutCurrentTrackPlaysPreviousTrack) {

  Playlist *playlist = playlist_manager_->active();
  playlist->InsertItems(PlaylistItemPtrList() << MakeItem(u"third"_s));

  for (const bool remove : {false, true}) {
    SCOPED_TRACE(remove);
    UseRestartBehaviourWithLastPressed(QDateTime::currentDateTime().addSecs(-10));
    PlayTrackLoadingAsynchronously(2);
    if (HasFatalFailure()) return;
    playlist->reset_played_indexes();
    if (remove) {
      playlist->removeRow(2);
    }
    else {
      player_->Stop();
    }
    ASSERT_EQ(-1, playlist->current_row());
    EXPECT_FALSE(player_->PreviousWouldRestartTrack());
    player_->Previous();
    EXPECT_EQ(1, playlist->current_row());
  }

}

// Regression test: with repeat, playback stopped after the current track when the filter had no matches, so queued tracks were not played, and the track was not repeated.
TEST_F(PlayerTest, NextWithRepeatAndFilterWithoutMatches) {

  UseTestEngine();
  const auto cleanup = qScopeGuard([this]() { SetContinueOnError(false); });
  SetContinueOnError(true);
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertItems(PlaylistItemPtrList() << MakeItem(u"third"_s));
  playlist->filter()->SetFilterString(u"nomatch"_s);
  ASSERT_EQ(0, playlist->filter()->rowCount());
  const auto play_first_track = [this]() {
    PlayTrackLoadingAsynchronously(0);
    LoadSucceeded(QUrl(u"test:first"_s), QUrl(u"https://example.com/first"_s));
  };

  sequence_.SetRepeatMode(PlaylistSequence::RepeatMode::Playlist);
  play_first_track();
  if (HasFatalFailure()) return;
  playlist->queue()->ToggleTracks(QModelIndexList() << playlist->index(1, 0) << playlist->index(2, 0));
  TrackEnded();
  EXPECT_EQ(1, playlist->current_row());

  // The next queued track is also played when a queued track fails to load.
  LoadFailed(QUrl(u"test:second"_s));
  EXPECT_TRUE(QTest::qWaitFor([playlist]() { return playlist->current_row() == 2; }, 5000));
  EXPECT_TRUE(playlist->queue()->is_empty());

  // There is nothing left to play.
  LoadSucceeded(QUrl(u"test:third"_s), QUrl(u"https://example.com/third"_s));
  TrackEnded();
  EXPECT_EQ(-1, playlist->current_row());

  sequence_.SetRepeatMode(PlaylistSequence::RepeatMode::Track);
  play_first_track();
  if (HasFatalFailure()) return;
  TrackEnded();
  EXPECT_EQ(0, playlist->current_row());

}

// With repeat, playback stops when none of the tracks can be played.
TEST_F(PlayerTest, RepeatStopsWhenAllTracksFail) {

  UseTestEngine();
  const auto cleanup = qScopeGuard([this]() { SetContinueOnError(false); });
  SetContinueOnError(true);
  url_handler_.load_error = true;

  for (const PlaylistSequence::RepeatMode repeat_mode : {PlaylistSequence::RepeatMode::Playlist, PlaylistSequence::RepeatMode::Track}) {
    SCOPED_TRACE(static_cast<int>(repeat_mode));
    sequence_.SetRepeatMode(repeat_mode);
    url_handler_.started_urls.clear();
    player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, true);
    EXPECT_TRUE(QTest::qWaitFor([this]() { return playlist_manager_->active()->current_row() == -1; }, 5000));
    EXPECT_EQ(2, url_handler_.started_urls.count());
  }

}

// Regression test: playing an index which is not in the playlist, like the next track in the queue when double clicking the only track in the queue removed it, took the current track as skipped, and cleared the current track while the engine still had it.
TEST_F(PlayerTest, PlayingIndexNotInPlaylistKeepsCurrentTrack) {

  PlayTrackLoadingAsynchronously(1);
  if (HasFatalFailure()) return;
  PlaylistItemPtr current_item = player_->GetCurrentItem();
  QSignalSpy spy_skipped(&*player_, &Player::TrackSkipped);

  player_->PlayAt(-1, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, true);
  player_->PlayAt(playlist_manager_->active()->rowCount(), false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, true);

  EXPECT_EQ(0, spy_skipped.count());
  EXPECT_EQ(1, playlist_manager_->active()->current_row());
  EXPECT_EQ(current_item, player_->GetCurrentItem());

}

// Going to another track with Previous is still a skip.
TEST_F(PlayerTest, PreviousChangingTrackCountsSkip) {

  UseRestartBehaviourWithLastPressed(QDateTime::currentDateTime());
  player_->PlayAt(1, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, true);
  QSignalSpy spy_skipped(&*player_, &Player::TrackSkipped);

  player_->Previous();

  EXPECT_EQ(1, spy_skipped.count());

}

// Regression test: with "Stop after this track", the next track was preloaded, or crossfaded into, which stopped the track seconds before it ended.
TEST_F(PlayerTest, DoesNotPreloadNextTrackWhenStoppingAfterCurrent) {

  player_->StopAfterCurrent();

  TrackAboutToEnd();

  EXPECT_TRUE(url_handler_.started_urls.isEmpty());

}

// Regression test: with auto crossfade, the next track started when the current track was about to end, seconds before it had to fade out, now only its URL is loaded then.
TEST_F(PlayerTest, AutoCrossfadeStartsNextTrackWhenDue) {

  const auto cleanup = qScopeGuard([]() { RemoveCrossfadeSettings(); });
  const SharedPtr<TestEngine> engine = UseTestEngine();
  PlayFirstTrackWithAutoCrossfade();

  TrackAboutToEnd();
  EXPECT_EQ(0, playlist_manager_->active()->current_row());
  EXPECT_EQ(QList<QUrl>() << QUrl(u"test:second"_s), url_handler_.started_urls);
  SecondTrackLoaded();
  EXPECT_EQ(0, playlist_manager_->active()->current_row());
  EXPECT_TRUE(engine->preloaded_urls.isEmpty());

  AutoCrossfadeDue();
  EXPECT_EQ(1, playlist_manager_->active()->current_row());
  EXPECT_EQ(QUrl(u"https://example.com/second"_s), engine->played_urls.value(engine->played_urls.count() - 1));
  EXPECT_EQ(1, url_handler_.started_urls.count());

}

// Tracks of the same album are not crossfaded by default, so the next track is preloaded for playing without a gap.
TEST_F(PlayerTest, AutoCrossfadeKeepsPlayingWhenNextTrackIsOnSameAlbum) {

  const auto cleanup = qScopeGuard([]() { RemoveCrossfadeSettings(); });
  const SharedPtr<TestEngine> engine = UseTestEngine();
  PlayFirstTrackWithAutoCrossfade();
  Settings s;
  s.beginGroup(BackendSettings::kSettingsGroup);
  s.setValue(BackendSettings::kNoCrossfadeSameAlbum, true);
  s.endGroup();
  player_->engine()->ReloadSettings();

  TrackAboutToEnd();
  SecondTrackLoaded();
  EXPECT_EQ(QList<QUrl>() << QUrl(u"https://example.com/second"_s), engine->preloaded_urls);

  AutoCrossfadeDue();
  EXPECT_EQ(0, playlist_manager_->active()->current_row());

}

// Regression test: with auto crossfade and "Stop after this track", playback stopped when the track was about to end, seconds before it ended.
TEST_F(PlayerTest, AutoCrossfadeKeepsPlayingUntilTrackEndedWhenStoppingAfterCurrent) {

  const auto cleanup = qScopeGuard([]() { RemoveCrossfadeSettings(); });
  PlayFirstTrackWithAutoCrossfade();
  player_->StopAfterCurrent();
  Playlist *playlist = playlist_manager_->active();

  TrackAboutToEnd();
  AutoCrossfadeDue();

  EXPECT_TRUE(player_->GetCurrentItem());
  EXPECT_EQ(0, playlist->current_row());
  EXPECT_TRUE(playlist->stop_after_current());

  TrackEnded();

  EXPECT_FALSE(player_->GetCurrentItem());
  EXPECT_EQ(-1, playlist->current_row());
  EXPECT_FALSE(playlist->stop_after_current());
  EXPECT_TRUE(url_handler_.started_urls.isEmpty());

}

// Regression test: playback was only resumed when the playlist that was playing was also the playlist shown when exiting.
TEST_F(PlayerTest, ResumesPlaybackOnPlaylistWhichIsNotCurrent) {

  const auto cleanup = qScopeGuard([]() { RemoveResumeSettings(); });
  const int first_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Second"_s);
  const int second_id = playlist_manager_->current_id();
  playlist_manager_->playlist(second_id)->InsertItems(PlaylistItemPtrList() << MakeItem(u"other"_s));
  playlist_manager_->SetCurrentPlaylist(first_id);
  url_handler_.load_asynchronously = true;
  SavePlaybackStatus(second_id);

  player_->PlaylistsLoaded();

  EXPECT_EQ(second_id, playlist_manager_->current_id());
  EXPECT_EQ(second_id, playlist_manager_->active_id());
  EXPECT_EQ(QList<QUrl>() << QUrl(u"test:other"_s), url_handler_.started_urls);

}

// Regression test: the saved playback replaced a playlist requested at startup, like with --play-playlist, which is handled before resuming.
TEST_F(PlayerTest, DoesNotResumePlaybackOverRequestedPlaylist) {

  const auto cleanup = qScopeGuard([]() { RemoveResumeSettings(); });
  const int first_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Second"_s);
  const int second_id = playlist_manager_->current_id();
  playlist_manager_->playlist(second_id)->InsertItems(PlaylistItemPtrList() << MakeItem(u"other"_s));
  url_handler_.load_asynchronously = true;
  SavePlaybackStatus(first_id);

  player_->PlayPlaylist(u"Second"_s);
  player_->PlaylistsLoaded();

  EXPECT_EQ(second_id, playlist_manager_->current_id());
  EXPECT_EQ(second_id, playlist_manager_->active_id());
  EXPECT_EQ(QList<QUrl>() << QUrl(u"test:other"_s), url_handler_.started_urls);

  // The saved playback is used up, so it isn't resumed the next time either.
  Settings s;
  s.beginGroup("Player");
  EXPECT_EQ(-1, s.value("playback_playlist").toInt());
  s.endGroup();

}

// Regression test: an empty playlist requested at startup doesn't set the current item, so it was replaced by the saved playback.
TEST_F(PlayerTest, DoesNotResumePlaybackOverRequestedEmptyPlaylist) {

  const auto cleanup = qScopeGuard([]() { RemoveResumeSettings(); });
  const int first_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Empty"_s);
  const int empty_id = playlist_manager_->current_id();
  url_handler_.load_asynchronously = true;
  SavePlaybackStatus(first_id);

  player_->PlayPlaylist(u"Empty"_s);
  player_->PlaylistsLoaded();

  EXPECT_EQ(empty_id, playlist_manager_->current_id());
  EXPECT_EQ(empty_id, playlist_manager_->active_id());
  EXPECT_TRUE(url_handler_.started_urls.isEmpty());

}

// Regression test: requesting an empty playlist, like with --play-playlist, made it active, but the song of the previous playlist kept playing.
TEST_F(PlayerTest, PlayingEmptyPlaylistStops) {

  const int first_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Empty"_s);
  const int empty_id = playlist_manager_->current_id();

  for (const bool loading : {false, true}) {
    SCOPED_TRACE(loading);
    const SharedPtr<TestEngine> engine = UseTestEngine();
    playlist_manager_->SetActivePlaylist(first_id);
    PlayTrackLoadingAsynchronously(0);
    if (!loading) {
      LoadSucceeded(QUrl(u"test:first"_s), QUrl(u"https://example.com/first"_s));
      ASSERT_EQ(1, engine->played_urls.count());
    }

    player_->PlayPlaylist(u"Empty"_s);
    EXPECT_EQ(empty_id, playlist_manager_->active_id());
    EXPECT_EQ(empty_id, playlist_manager_->current_id());
    EXPECT_FALSE(player_->GetCurrentItem());

    // A track which was still loading is not played when it's loaded.
    if (loading) {
      LoadSucceeded(QUrl(u"test:first"_s), QUrl(u"https://example.com/first"_s));
      EXPECT_TRUE(engine->played_urls.isEmpty());
    }
  }

}

// A requested playlist which doesn't exist doesn't prevent resuming.
TEST_F(PlayerTest, ResumesPlaybackWhenRequestedPlaylistIsNotFound) {

  const auto cleanup = qScopeGuard([]() { RemoveResumeSettings(); });
  url_handler_.load_asynchronously = true;
  SavePlaybackStatus(playlist_manager_->current_id());

  player_->PlayPlaylist(u"Missing"_s);
  player_->PlaylistsLoaded();

  EXPECT_EQ(QList<QUrl>() << QUrl(u"test:first"_s), url_handler_.started_urls);

}

// Regression test: starting with --play while the saved playback was paused left the track paused.
TEST_F(PlayerTest, PlayRequestDoesNotResumePaused) {

  const auto cleanup = qScopeGuard([]() { RemoveResumeSettings(); });
  url_handler_.load_asynchronously = true;
  SavePlaybackStatus(playlist_manager_->current_id(), EngineBase::State::Paused);

  player_->Play();
  player_->PlaylistsLoaded();

  EXPECT_EQ(QList<QUrl>() << QUrl(u"test:first"_s), url_handler_.started_urls);
  EXPECT_FALSE(PlaysPaused());

}

TEST_F(PlayerTest, ResumesPausedPlayback) {

  const auto cleanup = qScopeGuard([]() { RemoveResumeSettings(); });
  url_handler_.load_asynchronously = true;
  SavePlaybackStatus(playlist_manager_->current_id(), EngineBase::State::Paused);

  player_->PlaylistsLoaded();

  EXPECT_EQ(QList<QUrl>() << QUrl(u"test:first"_s), url_handler_.started_urls);
  EXPECT_TRUE(PlaysPaused());

}

// Regression test: the saved playback switched away from the playlist that files passed on the command line are inserted into and played from.
TEST_F(PlayerTest, DoesNotResumePlaybackWhenFilesWillBePlayed) {

  const auto cleanup = qScopeGuard([]() { RemoveResumeSettings(); });
  const int first_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Second"_s);
  const int second_id = playlist_manager_->current_id();
  url_handler_.load_asynchronously = true;
  SavePlaybackStatus(first_id);

  player_->SkipResumePlayback();
  player_->PlaylistsLoaded();

  EXPECT_EQ(second_id, playlist_manager_->current_id());
  EXPECT_TRUE(url_handler_.started_urls.isEmpty());

  // The saved playback is used up, so it isn't resumed the next time either.
  Settings s;
  s.beginGroup("Player");
  EXPECT_EQ(-1, s.value("playback_playlist").toInt());
  s.endGroup();

}

// A playlist that isn't open anymore can't be resumed.
TEST_F(PlayerTest, DoesNotResumePlaybackOnClosedPlaylist) {

  const auto cleanup = qScopeGuard([]() { RemoveResumeSettings(); });
  const int current_id = playlist_manager_->current_id();
  SavePlaybackStatus(current_id + 1000);

  player_->PlaylistsLoaded();

  EXPECT_EQ(current_id, playlist_manager_->current_id());
  EXPECT_TRUE(url_handler_.started_urls.isEmpty());

}

// Regression test: a play request at startup was dropped when the playlist of the saved playback was closed.
TEST_F(PlayerTest, PlayRequestPlaysCurrentPlaylistWhenResumedPlaylistIsClosed) {

  const auto cleanup = qScopeGuard([]() { RemoveResumeSettings(); });
  const int current_id = playlist_manager_->current_id();
  url_handler_.load_asynchronously = true;
  SavePlaybackStatus(current_id + 1000);

  player_->Play();
  player_->PlaylistsLoaded();

  EXPECT_EQ(current_id, playlist_manager_->current_id());
  EXPECT_EQ(QList<QUrl>() << QUrl(u"test:first"_s), url_handler_.started_urls);

}

// Regression test: the track was seeked to the start when play was requested while it was already playing.
TEST_F(PlayerTest, PlayWhilePlayingDoesNotRestartTrack) {

  const SharedPtr<TestEngine> engine = PlayFirstTrackAndLoadSecondTrack();
  SecondTrackLoaded();
  player_->PlaylistsLoaded();
  engine->current_position_nanosec = 5'000'000'000LL;
  const qsizetype played_count = engine->played_urls.count();
  const qint64 scrobble_point = playlist_manager_->active()->scrobble_point_nanosec();
  ASSERT_EQ(EngineBase::State::Playing, engine->state());

  player_->Play();
  EXPECT_TRUE(engine->seeked_offsets_nanosec.isEmpty());
  EXPECT_EQ(EngineBase::State::Playing, engine->state());
  EXPECT_EQ(scrobble_point, playlist_manager_->active()->scrobble_point_nanosec());

  // A paused track continues from its position.
  engine->Pause();
  player_->Play();
  EXPECT_EQ(EngineBase::State::Playing, engine->state());
  EXPECT_TRUE(engine->seeked_offsets_nanosec.isEmpty());
  EXPECT_EQ(played_count, engine->played_urls.count());

}

// Regression test: restarting the current track didn't emit Seeked, the MPRIS track ID is the same, so the MPRIS clients kept counting from the previous position.
TEST_F(PlayerTest, RestartingTrackEmitsSeeked) {

  UseRestartBehaviourWithLastPressed(QDateTime::currentDateTime().addSecs(-10));
  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, true);
  QSignalSpy spy_seeked(&*player_, &Player::Seeked);

  player_->Previous();

  ASSERT_EQ(1, spy_seeked.count());
  EXPECT_EQ(0, spy_seeked.first().first().toLongLong());
  EXPECT_EQ(0, playlist_manager_->active()->current_row());

}

// Playing another track changes the MPRIS track ID, so it's not seeked.
TEST_F(PlayerTest, ChangingTrackDoesNotEmitSeeked) {

  PlayTrackLoadingAsynchronously(0);
  if (HasFatalFailure()) return;
  QSignalSpy spy_seeked(&*player_, &Player::Seeked);

  PlayTrackLoadingAsynchronously(1);
  if (HasFatalFailure()) return;

  EXPECT_EQ(0, spy_seeked.count());

}

// Regression test: the MPRIS clients count from 0 for another track, so they had the wrong position when it started at an offset, like when playback is resumed at startup.
TEST_F(PlayerTest, StartingTrackAtOffsetEmitsSeeked) {

  UseTestEngine();
  Playlist *playlist = playlist_manager_->active();
  playlist->Clear();
  SongList songs;
  for (int i = 0; i < 4; ++i) {
    Song song(Song::Source::Stream);
    // The last one is a stream without a length.
    song.Init(u"Title %1"_s.arg(i), u"Artist"_s, u"Album"_s, i < 3 ? 200 * kNsecPerSec : -1);
    song.set_url(QUrl(u"https://example.com/%1"_s.arg(i)));
    songs << song;
  }
  playlist->InsertSongs(songs);

  // The clients get the track before the position.
  QStringList signal_names;
  QObject::connect(playlist, &Playlist::CurrentSongChanged, &*player_, [&signal_names]() { signal_names << u"CurrentSongChanged"_s; });
  QObject::connect(&*player_, &Player::Seeked, &*player_, [&signal_names](const qint64 microseconds) { signal_names << u"Seeked %1"_s.arg(microseconds / kUsecPerSec); });

  player_->PlayAt(0, true, 60 * kNsecPerSec, EngineBase::TrackChangeType::First, Playlist::AutoScroll::Never, false);
  EXPECT_EQ(QStringList() << u"CurrentSongChanged"_s << u"Seeked 60"_s, signal_names);

  signal_names.clear();
  player_->PlayTrackFromPosition(1, 30);
  EXPECT_EQ(QStringList() << u"CurrentSongChanged"_s << u"Seeked 30"_s, signal_names);

  signal_names.clear();
  player_->PlayAt(2, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  EXPECT_EQ(QStringList() << u"CurrentSongChanged"_s, signal_names);

  // The saved position of a stream is the time it was played.
  signal_names.clear();
  player_->PlayAt(3, true, 60 * kNsecPerSec, EngineBase::TrackChangeType::First, Playlist::AutoScroll::Never, false);
  EXPECT_EQ(QStringList() << u"CurrentSongChanged"_s, signal_names);

  // Scanning plays the part around the interesting position of the track.
  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  s.setValue(PlaylistSettings::kScanHalfPlayingTimeS, 20);
  s.setValue(PlaylistSettings::kScanPercentInterestSong, 50);
  sequence_.ReloadSettings();
  s.remove(PlaylistSettings::kScanHalfPlayingTimeS);
  s.remove(PlaylistSettings::kScanPercentInterestSong);
  s.endGroup();
  sequence_.SetRepeatMode(PlaylistSequence::RepeatMode::Scan);
  signal_names.clear();
  player_->PlayAt(0, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, false);
  EXPECT_EQ(QStringList() << u"CurrentSongChanged"_s << u"Seeked 80"_s, signal_names);

}

// Regression test: when the playing track finished loading, like when the tags of an audio CD were received, the player kept the old item, so the new tags were not used for scrobbling.
TEST_F(PlayerTest, PlayingItemIsUpdatedWhenItFinishedLoading) {

  UseTestEngine();
  Playlist *playlist = playlist_manager_->active();
  const auto make_song = [](const Song::Source source, const QString &url, const QString &title) {
    Song song(source);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(url));
    return song;
  };

  // The item is updated when the loaded song has the same source, and replaced when it has another source.
  for (const Song::Source source : {Song::Source::LocalFile, Song::Source::CDDA}) {
    SCOPED_TRACE(static_cast<int>(source));
    playlist->Clear();
    playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(make_song(Song::Source::LocalFile, u"test:first"_s, u"first"_s)) << PlaylistItem::NewFromSong(make_song(Song::Source::LocalFile, u"test:second"_s, u"second"_s)));
    PlayTrackLoadingAsynchronously(0);
    if (HasFatalFailure()) return;
    LoadSucceeded(QUrl(u"test:first"_s), QUrl(u"https://example.com/first"_s));
    const PlaylistItemPtr item = player_->GetCurrentItem();
    ASSERT_EQ(playlist->current_item(), item);
    const QUuid uuid = item->uuid();

    QSignalSpy spy_song_changed(&*playlist_manager_, &PlaylistManager::CurrentSongChanged);

    // Another track finished loading.
    playlist->UpdateItems(SongList() << make_song(source, u"test:second"_s, u"Second loaded"_s));
    EXPECT_EQ(u"Second loaded"_s, playlist->item_at(1)->EffectiveMetadata().title());
    EXPECT_EQ(u"first"_s, player_->GetCurrentItem()->EffectiveMetadata().title());
    EXPECT_EQ(0, spy_song_changed.count());

    // The player already has the new item when the song change is sent.
    QString player_title;
    const QMetaObject::Connection connection = QObject::connect(&*playlist_manager_, &PlaylistManager::CurrentSongChanged, &*player_, [this, &player_title]() { player_title = player_->GetCurrentItem()->EffectiveMetadata().title(); });
    playlist->UpdateItems(SongList() << make_song(source, u"test:first"_s, u"First loaded"_s));
    QObject::disconnect(connection);
    ASSERT_TRUE(player_->GetCurrentItem());
    EXPECT_EQ(source == Song::Source::LocalFile, player_->GetCurrentItem() == item);
    EXPECT_EQ(playlist->current_item(), player_->GetCurrentItem());
    EXPECT_EQ(u"First loaded"_s, player_->GetCurrentItem()->EffectiveMetadata().title());
    EXPECT_EQ(u"First loaded"_s, player_title);
    ASSERT_EQ(1, spy_song_changed.count());
    EXPECT_EQ(u"First loaded"_s, spy_song_changed.first().first().value<Song>().title());
    // It's the same track for MPRIS.
    EXPECT_EQ(uuid, player_->GetCurrentItem()->uuid());
  }

}

// Regression test: when the playlist of the playing song was closed, or the song was removed, the position was saved with another song, which was resumed from that position at the next start.
TEST_F(PlayerTest, SavesPlaybackStatusOnlyForLastPlayedSong) {

  const auto cleanup = qScopeGuard([]() { RemoveResumeSettings(); });
  const auto saved_state = []() {
    Settings s;
    s.beginGroup("Player");
    return static_cast<EngineBase::State>(s.value("playback_state").toInt());
  };
  const auto saved_playlist = []() {
    Settings s;
    s.beginGroup("Player");
    return s.value("playback_playlist").toInt();
  };

  UseTestEngine();
  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  Playlist *playlist = playlist_manager_->playlist(id);
  playlist->InsertItems(PlaylistItemPtrList() << MakeItem(u"third"_s) << MakeItem(u"fourth"_s));
  playlist_manager_->SetActivePlaylist(id);
  PlayTrackLoadingAsynchronously(1);
  if (HasFatalFailure()) return;
  LoadSucceeded(QUrl(u"test:fourth"_s), QUrl(u"https://example.com/fourth"_s));

  for (const EngineBase::State state : {EngineBase::State::Playing, EngineBase::State::Paused}) {
    EngineStateChanged(state);
    player_->SavePlaybackStatus();
    EXPECT_EQ(state, saved_state());
    EXPECT_EQ(id, saved_playlist());
  }

  // The song is removed, then the removal is undone.
  ASSERT_TRUE(playlist->removeRow(1));
  player_->SavePlaybackStatus();
  EXPECT_EQ(EngineBase::State::Empty, saved_state());
  EXPECT_EQ(-1, saved_playlist());
  playlist->undo_stack()->undo();
  player_->SavePlaybackStatus();
  EXPECT_EQ(EngineBase::State::Paused, saved_state());
  EXPECT_EQ(id, saved_playlist());

  // The playlist is closed, another song was the last played song in the playlist which is active then.
  ASSERT_TRUE(playlist_manager_->Close(id));
  ASSERT_NE(id, playlist_manager_->active_id());
  playlist_manager_->active()->set_current_row(1);
  ASSERT_TRUE(player_->GetCurrentItem());
  player_->SavePlaybackStatus();
  EXPECT_EQ(EngineBase::State::Empty, saved_state());
  EXPECT_EQ(-1, saved_playlist());

}

// Regression test: the position of the previous track was saved for the current track when exiting while the current track was loading.
TEST_F(PlayerTest, SavesOffsetOfTrackWhichIsLoading) {

  const SharedPtr<TestEngine> engine = PlayFirstTrackAndLoadSecondTrack();
  if (HasFatalFailure()) return;
  const int id = playlist_manager_->active_id();
  constexpr quint64 kSecondTrackOffsetSec = kSecondTrackOffset / 1'000'000'000ULL;
  engine->current_position_nanosec = 150'000'000'000LL;
  ExpectSavedPlaybackStatus(EngineBase::State::Playing, id, kSecondTrackOffsetSec);

  // The position of the engine is saved when the track is loaded.
  SecondTrackLoaded();
  engine->current_position_nanosec = 20'000'000'000LL;
  ExpectSavedPlaybackStatus(EngineBase::State::Playing, id, 20);

}

// Regression test: the saved playback was lost when exiting again while the resumed track was still loading.
TEST_F(PlayerTest, SavesResumedTrackWhichIsLoading) {

  const int id = playlist_manager_->current_id();
  for (const EngineBase::State state : {EngineBase::State::Playing, EngineBase::State::Paused}) {
    ResumePlaybackLoadingAsynchronously(state);
    ExpectSavedPlaybackStatus(state, id, kResumedPositionSec);
    player_->Stop();
    ExpectSavedPlaybackStatus(EngineBase::State::Empty, -1, 0);
  }

}

// Regression test: when the playlist of the playing song was closed, the scrobble state of another playlist was used for the song, so it was scrobbled too early, or scrobbled again.
TEST_F(PlayerTest, ClosingPlaylistKeepsScrobbleStateOfPlayingSong) {

  constexpr qint64 kSecond = 1'000'000'000LL;

  UseTestEngine();
  const auto play_in_new_playlist = [this]() {
    playlist_manager_->New(u"New"_s);
    Song song(Song::Source::Stream);
    song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 100 * kSecond);
    song.set_url(QUrl(u"test:long"_s));
    playlist_manager_->current()->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(song));
    playlist_manager_->SetActivePlaylist(playlist_manager_->current_id());
    PlayTrackLoadingAsynchronously(0);
    if (HasFatalFailure()) return;
    LoadSucceeded(QUrl(u"test:long"_s), QUrl(u"https://example.com/long"_s));
  };

  for (const bool scrobbled : {false, true}) {
    SCOPED_TRACE(scrobbled);
    play_in_new_playlist();
    if (HasFatalFailure()) return;
    const int id = playlist_manager_->active_id();
    EXPECT_FALSE(playlist_manager_->active()->scrobbled());
    EXPECT_EQ(50 * kSecond, playlist_manager_->active()->scrobble_point_nanosec());
    playlist_manager_->active()->set_scrobbled(scrobbled);

    ASSERT_TRUE(playlist_manager_->Close(id));
    ASSERT_NE(id, playlist_manager_->active_id());
    ASSERT_TRUE(player_->GetCurrentItem());
    EXPECT_EQ(scrobbled, playlist_manager_->active()->scrobbled());
    EXPECT_EQ(50 * kSecond, playlist_manager_->active()->scrobble_point_nanosec());

    // The length is still the length of the playing song when seeking.
    player_->SeekToNanosec(5 * kSecond);
    EXPECT_EQ(55 * kSecond, playlist_manager_->active()->scrobble_point_nanosec());
  }

  // Another song starts with its own state.
  playlist_manager_->active()->set_scrobbled(true);
  play_in_new_playlist();
  if (HasFatalFailure()) return;
  EXPECT_FALSE(playlist_manager_->active()->scrobbled());
  EXPECT_EQ(50 * kSecond, playlist_manager_->active()->scrobble_point_nanosec());

}

// Regression test: "Stop after this track" was lost when the row of the playing song was removed, or its playlist was closed, and it could not be set again.
TEST_F(PlayerTest, StopAfterPlayingSongIsKeptWithoutItsRow) {

  UseTestEngine();
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertItems(PlaylistItemPtrList() << MakeItem(u"third"_s) << MakeItem(u"fourth"_s));
  const auto play_first_row = [this, playlist]() {
    const QUrl url = playlist->item_at(0)->OriginalUrl();
    PlayTrackLoadingAsynchronously(0);
    if (HasFatalFailure()) return;
    LoadSucceeded(url, QUrl(u"https://example.com/"_s + url.path()));
  };

  // Set before the row is removed.
  play_first_row();
  if (HasFatalFailure()) return;
  player_->StopAfterCurrent();
  ASSERT_TRUE(playlist->stop_after_current());
  playlist->removeRow(0);
  ASSERT_EQ(-1, playlist->current_row());
  EXPECT_TRUE(playlist->stop_after_current());
  TrackEnded();
  EXPECT_EQ(-1, playlist->current_row());
  EXPECT_EQ(0, playlist->last_played_row());
  EXPECT_FALSE(playlist->stop_after_current());

  // Set and unset after the row is removed.
  play_first_row();
  if (HasFatalFailure()) return;
  playlist->removeRow(0);
  ASSERT_EQ(-1, playlist->current_row());
  player_->StopAfterCurrent();
  EXPECT_TRUE(playlist->stop_after_current());
  player_->StopAfterCurrent();
  EXPECT_FALSE(playlist->stop_after_current());
  player_->StopAfterCurrent();
  EXPECT_TRUE(playlist->stop_after_current());
  TrackEnded();
  EXPECT_EQ(-1, playlist->current_row());

  // Set before the playlist of the playing song is closed.
  playlist_manager_->New(u"New"_s);
  playlist_manager_->current()->InsertItems(PlaylistItemPtrList() << MakeItem(u"fifth"_s));
  playlist_manager_->SetActivePlaylist(playlist_manager_->current_id());
  const int id = playlist_manager_->active_id();
  PlayTrackLoadingAsynchronously(0);
  if (HasFatalFailure()) return;
  LoadSucceeded(QUrl(u"test:fifth"_s), QUrl(u"https://example.com/fifth"_s));
  player_->StopAfterCurrent();
  ASSERT_TRUE(playlist_manager_->Close(id));
  ASSERT_EQ(playlist, playlist_manager_->active());
  ASSERT_EQ(-1, playlist->current_row());
  EXPECT_TRUE(playlist->stop_after_current());

  // Another song doesn't stop after it.
  play_first_row();
  if (HasFatalFailure()) return;
  EXPECT_FALSE(playlist->stop_after_current());

}

// Regression test: when playback stopped after a song without a row, or because of the one by one repeat mode, another row marked to stop after was unmarked too.
TEST_F(PlayerTest, StoppingKeepsOtherRowMarkedToStopAfter) {

  UseTestEngine();
  Playlist *playlist = playlist_manager_->active();
  playlist->InsertItems(PlaylistItemPtrList() << MakeItem(u"third"_s) << MakeItem(u"fourth"_s));
  const auto play_row = [this, playlist](const int row) {
    const QUrl url = playlist->item_at(row)->OriginalUrl();
    PlayTrackLoadingAsynchronously(row);
    if (HasFatalFailure()) return;
    LoadSucceeded(url, QUrl(u"https://example.com/"_s + url.path()));
  };

  // Stopped after the playing song, which was removed.
  play_row(0);
  if (HasFatalFailure()) return;
  playlist->StopAfter(2);
  playlist->removeRow(0);
  player_->StopAfterCurrent();
  ASSERT_TRUE(playlist->stop_after_current());
  TrackEnded();
  ASSERT_EQ(-1, playlist->current_row());
  play_row(1);
  if (HasFatalFailure()) return;
  ASSERT_EQ(u"third"_s, playlist->current_item()->EffectiveMetadata().title());
  EXPECT_TRUE(playlist->stop_after_current());
  TrackEnded();
  ASSERT_EQ(-1, playlist->current_row());
  EXPECT_FALSE(playlist->stop_after_current());

  // Stopped by the repeat mode.
  play_row(0);
  if (HasFatalFailure()) return;
  playlist->StopAfter(2);
  sequence_.SetRepeatMode(PlaylistSequence::RepeatMode::OneByOne);
  TrackEnded();
  ASSERT_EQ(-1, playlist->current_row());
  sequence_.SetRepeatMode(PlaylistSequence::RepeatMode::Off);
  play_row(2);
  if (HasFatalFailure()) return;
  EXPECT_TRUE(playlist->stop_after_current());

}

// Regression test: activating a playlist with MPRIS played the song after the last played song, so the last played song was skipped, and playback stopped when it was the last song, or with the one by one repeat mode.
TEST_F(PlayerTest, ActivatingPlaylistPlaysLastPlayedSong) {

  UseTestEngine();
  url_handler_.load_asynchronously = true;
  const int first_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Second"_s);
  const int second_id = playlist_manager_->current_id();
  Playlist *second_playlist = playlist_manager_->playlist(second_id);
  second_playlist->InsertItems(PlaylistItemPtrList() << MakeItem(u"third"_s) << MakeItem(u"fourth"_s));
  playlist_manager_->SetCurrentPlaylist(first_id);

  for (const PlaylistSequence::RepeatMode repeat_mode : {PlaylistSequence::RepeatMode::Off, PlaylistSequence::RepeatMode::OneByOne}) {
    SCOPED_TRACE(static_cast<int>(repeat_mode));
    playlist_manager_->sequence()->SetRepeatMode(repeat_mode);

    // Nothing was played in the playlist.
    playlist_manager_->SetActivePlaylist(first_id);
    second_playlist->reset_last_played();
    player_->ActivatePlaylist(second_id);
    EXPECT_EQ(second_id, playlist_manager_->active_id());
    EXPECT_EQ(0, second_playlist->current_row());
    ASSERT_TRUE(player_->GetCurrentItem());

    for (const int last_played_row : {0, 1}) {
      SCOPED_TRACE(last_played_row);
      player_->PlayAt(last_played_row, false, 0, EngineBase::TrackChangeType::Manual, Playlist::AutoScroll::Never, true);
      player_->ActivatePlaylist(first_id);
      EXPECT_EQ(first_id, playlist_manager_->active_id());
      ASSERT_TRUE(player_->GetCurrentItem());
      EXPECT_EQ(playlist_manager_->playlist(first_id)->current_item(), player_->GetCurrentItem());

      player_->ActivatePlaylist(second_id);
      EXPECT_EQ(second_id, playlist_manager_->active_id());
      EXPECT_EQ(last_played_row, second_playlist->current_row());
      ASSERT_TRUE(player_->GetCurrentItem());
      EXPECT_EQ(second_playlist->current_item(), player_->GetCurrentItem());
    }
  }

  // The playlist which is shown doesn't change.
  EXPECT_EQ(first_id, playlist_manager_->current_id());

  // There is nothing to play in an empty playlist.
  playlist_manager_->New(u"Empty"_s);
  player_->ActivatePlaylist(playlist_manager_->current_id());
  EXPECT_EQ(playlist_manager_->current_id(), playlist_manager_->active_id());
  EXPECT_FALSE(player_->GetCurrentItem());

}

class PlayerRatingHoverTest : public PlayerTest {
 protected:
  void SetUp() override {
    PlayerTest::SetUp();
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kShowBars, true);
    s.setValue(PlaylistSettings::kGlowEffect, false);
    s.endGroup();
  }

  void TearDown() override {
    Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup));
    PlayerTest::TearDown();
  }

  // Shows the rating column of a playlist with collection songs, the first one is the playing song.
  void ShowRatings(PlaylistView &view, const int song_count) {
    Playlist *playlist = playlist_manager_->active();
    playlist->Clear();
    PlaylistItemPtrList items;
    for (int id = 1; id <= song_count; ++id) {
      Song song(Song::Source::Collection);
      song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
      song.set_id(id);
      song.set_url(QUrl::fromLocalFile(u"/music/%1.flac"_s.arg(id)));
      items << PlaylistItem::NewFromSong(song);
    }
    playlist->InsertItems(items);
    playlist->set_current_row(0);

#ifdef HAVE_MOODBAR
    const SharedPtr<MoodbarLoader> moodbar_loader = make_shared<MoodbarLoader>();
    view.Init(player_, playlist_manager_, collection_backend_, moodbar_loader, current_albumcover_loader_);
#else
    view.Init(player_, playlist_manager_, collection_backend_, current_albumcover_loader_);
#endif
    view.setSelectionMode(QAbstractItemView::ExtendedSelection);
    view.setModel(playlist->filter());
    view.SetPlaylist(playlist);
    view.ReloadSettings();
    view.setHeaderHidden(true);
    for (int column = 0; column < view.header()->count(); ++column) {
      view.header()->setSectionHidden(column, column != kRatingColumn);
    }
    view.resize(300, 300);
    view.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&view));
    ASSERT_TRUE(view.model()->index(1, kRatingColumn).data(Playlist::Role_CanSetRating).toBool());
  }

  static void MoveMouse(const PlaylistView &view, const QPoint position) {
    QMouseEvent event(QEvent::MouseMove, position, view.viewport()->mapToGlobal(position), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(view.viewport(), &event);
  }

  static QImage RatingImage(const PlaylistView &view, const int row) {
    return view.viewport()->grab(view.visualRect(view.model()->index(row, kRatingColumn))).toImage();
  }

  static constexpr int kRatingColumn = static_cast<int>(Playlist::Column::Rating);
};

// Regression test: hovering the rating of a selected song shows the new rating on all selected songs, but not on the playing song, and the playing song could keep showing it afterwards.
TEST_F(PlayerRatingHoverTest, HoveredRatingIsShownOnSelectedPlayingSong) {

  PlaylistView view;
  ShowRatings(view, 2);
  if (HasFatalFailure()) return;
  view.selectAll();
  ASSERT_TRUE(view.selectionModel()->isSelected(view.model()->index(0, kRatingColumn)));
  ASSERT_TRUE(view.selectionModel()->isSelected(view.model()->index(1, kRatingColumn)));

  // Painting the whole view caches the playing row.
  view.viewport()->grab();
  const QImage not_hovered = RatingImage(view, 0);
  MoveMouse(view, view.visualRect(view.model()->index(1, kRatingColumn)).center());
  view.viewport()->grab();
  EXPECT_NE(not_hovered, RatingImage(view, 0));

  // The mouse is moved below the songs.
  MoveMouse(view, QPoint(10, 290));
  view.viewport()->grab();
  EXPECT_EQ(not_hovered, RatingImage(view, 0));

}

// Counts how many times the list of all selected cells is made.
class CountingPlaylistView : public PlaylistView {
 public:
  QModelIndexList selectedIndexes() const override {
    ++selected_indexes_count;
    return PlaylistView::selectedIndexes();
  }

  mutable int selected_indexes_count = 0;
};

// Collects the region which is painted.
class PaintRegionFilter : public QObject {
 public:
  bool eventFilter(QObject *object, QEvent *event) override {
    if (event->type() == QEvent::Paint) region += static_cast<QPaintEvent*>(event)->region();
    return QObject::eventFilter(object, event);
  }

  QRegion region;
};

// Regression test: a list of all selected cells was made twice for every mouse move over a rating, and searched for every painted rating, which was slow with many selected songs.
TEST_F(PlayerRatingHoverTest, HoveringRatingOnlyUsesVisibleRows) {

  CountingPlaylistView view;
  ShowRatings(view, 200);
  if (HasFatalFailure()) return;

  // The rows 102 to 199 are selected, and the playlist is scrolled so the first visible row is row 100.
  view.selectionModel()->select(QItemSelection(view.model()->index(102, 0), view.model()->index(199, view.model()->columnCount() - 1)), QItemSelectionModel::ClearAndSelect);
  view.scrollTo(view.model()->index(100, kRatingColumn), QAbstractItemView::PositionAtTop);
  const auto rating_rect = [&view](const int row) { return view.visualRect(view.model()->index(row, kRatingColumn)); };
  ASSERT_EQ(100, view.indexAt(QPoint(0, 0)).row());
  ASSERT_TRUE(view.viewport()->rect().contains(rating_rect(105)));
  QCoreApplication::processEvents();
  const QImage unselected = RatingImage(view, 101);
  const QImage selected = RatingImage(view, 105);

  PaintRegionFilter filter;
  view.viewport()->installEventFilter(&filter);
  const auto move_mouse = [&view, &filter](const QPoint position) {
    filter.region = QRegion();
    MoveMouse(view, position);
    QCoreApplication::processEvents();
  };
  const auto is_painted = [&filter, &rating_rect](const int row) { return filter.region.contains(rating_rect(row).center()); };
  view.selected_indexes_count = 0;

  // A selected row, the last visible row can be partly visible.
  const int last_row = view.indexAt(QPoint(0, view.viewport()->height() - 1)).row();
  ASSERT_GT(last_row, 105);
  move_mouse(rating_rect(103).center());
  EXPECT_TRUE(is_painted(103));
  EXPECT_TRUE(is_painted(105));
  EXPECT_TRUE(filter.region.intersects(rating_rect(last_row)));
  EXPECT_FALSE(is_painted(101));
  EXPECT_NE(selected, RatingImage(view, 105));
  EXPECT_EQ(unselected, RatingImage(view, 101));

  // A row which isn't selected, the selected rows are painted without the hovered rating.
  move_mouse(rating_rect(100).center());
  EXPECT_TRUE(is_painted(100));
  EXPECT_TRUE(is_painted(105));
  EXPECT_EQ(selected, RatingImage(view, 105));
  EXPECT_EQ(unselected, RatingImage(view, 101));
  EXPECT_NE(unselected, RatingImage(view, 100));

  // The mouse leaves the ratings.
  move_mouse(rating_rect(103).center());
  filter.region = QRegion();
  QEvent leave_event(QEvent::Leave);
  QCoreApplication::sendEvent(&view, &leave_event);
  QCoreApplication::processEvents();
  EXPECT_TRUE(is_painted(105));
  EXPECT_EQ(selected, RatingImage(view, 105));

  EXPECT_EQ(0, view.selected_indexes_count);

}

// Counts the skips instead of changing the song.
class SkipCountingPlayer : public Player {
 public:
  using Player::Player;
  void Next() override { ++next_count; }
  void Previous() override { ++previous_count; }

  int next_count = 0;
  int previous_count = 0;
};

// Counts the drags instead of starting them.
class DragCountingPlaylistView : public PlaylistView {
 public:
  void startDrag(const Qt::DropActions drop_actions) override {
    Q_UNUSED(drop_actions)
    ++drag_count;
  }

  int drag_count = 0;
};

// Regression test: the back and forward mouse buttons were also handled as clicks on the song under the mouse, so it was selected, and pressing a button twice quickly was a double click, which plays the song.
TEST_F(PlayerRatingHoverTest, BackAndForwardButtonsOnlySkipSongs) {

  const SharedPtr<SkipCountingPlayer> player = make_shared<SkipCountingPlayer>(task_manager_, url_handlers_, playlist_manager_);
  player_ = player;
  DragCountingPlaylistView view;
  ShowRatings(view, 4);
  if (HasFatalFailure()) return;
  view.setDragEnabled(true);
  // Clicking the rating would rate the song.
  constexpr int kTitleColumn = static_cast<int>(Playlist::Column::Title);
  view.header()->setSectionHidden(kTitleColumn, false);
  view.header()->setSectionHidden(kRatingColumn, true);

  // The events are sent to the window, so double clicks are made from the presses like for a real mouse.
  const auto position = [&view](const int row) { return view.viewport()->mapTo(&view, view.visualRect(view.model()->index(row, kTitleColumn)).center()); };
  const auto selected_rows = [&view]() {
    QList<int> rows;
    const QModelIndexList indexes = view.selectionModel()->selectedRows(kTitleColumn);
    for (const QModelIndex &idx : indexes) rows << idx.row();
    return rows;
  };
  QWindow *window = view.windowHandle();
  QSignalSpy double_clicked_spy(&view, &PlaylistView::doubleClicked);

  QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, position(0));
  ASSERT_EQ(QList<int>() << 0, selected_rows());

  QTest::mouseClick(window, Qt::ForwardButton, Qt::NoModifier, position(2));
  EXPECT_EQ(1, player->next_count);
  EXPECT_EQ(QList<int>() << 0, selected_rows());
  QTest::mouseClick(window, Qt::BackButton, Qt::NoModifier, position(2));
  EXPECT_EQ(1, player->previous_count);
  EXPECT_EQ(QList<int>() << 0, selected_rows());

  // Pressing the button twice quickly skips twice.
  QTest::mouseDClick(window, Qt::ForwardButton, Qt::NoModifier, position(2));
  EXPECT_EQ(3, player->next_count);
  QTest::mouseDClick(window, Qt::BackButton, Qt::NoModifier, position(2));
  EXPECT_EQ(3, player->previous_count);
  EXPECT_EQ(0, double_clicked_spy.count());
  EXPECT_EQ(QList<int>() << 0, selected_rows());

  // Moving the mouse with the button pressed doesn't drag the selected song.
  QTest::mousePress(window, Qt::ForwardButton, Qt::NoModifier, position(1));
  QTest::mouseMove(window, position(3));
  QTest::mouseMove(window, position(2));
  QTest::mouseRelease(window, Qt::ForwardButton, Qt::NoModifier, position(2));
  EXPECT_EQ(4, player->next_count);
  EXPECT_EQ(0, view.drag_count);
  EXPECT_EQ(QList<int>() << 0, selected_rows());

  // The left button still works.
  QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, position(1));
  EXPECT_EQ(1, double_clicked_spy.count());
  EXPECT_EQ(QList<int>() << 1, selected_rows());
  EXPECT_EQ(4, player->next_count);
  EXPECT_EQ(3, player->previous_count);

}

}  // namespace
