/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2019-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <algorithm>
#include <functional>
#include <memory>
#include <utility>

#include "gtest_include.h"

#include "test_utils.h"

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "core/database.h"
#include "core/taskmanager.h"
#include "collection/collectionplaylistitem.h"
#include "covermanager/albumcoverloader.h"
#include "covermanager/albumcoverloaderresult.h"
#include "covermanager/currentalbumcoverloader.h"
#include "playlist/playlist.h"
#include "playlist/playlistfilter.h"
#include "playlist/playlistbackend.h"
#include "playlist/playlistitemsavedata.h"
#include "playlist/songplaylistitem.h"
#include "queue/queue.h"
#include "smartplaylists/playlistgenerator.h"
#include "smartplaylists/playlistgeneratormimedata.h"
#include "tagger/taggerclient.h"
#include "tagger/taggerreply.h"
#include "tagger/taggerresult.h"
#include "mock_settingsprovider.h"
#include "mock_playlistitem.h"

#include <QtDebug>
#include <QMimeData>
#include <QItemSelectionModel>
#include <QUrl>
#include <QByteArray>
#include <QDataStream>
#include <QIODevice>
#include <QSet>
#include <QFuture>
#include <QUuid>
#include <QFile>
#include <QFont>
#include <QImage>
#include <QSignalSpy>
#include <QTest>
#include <QStringList>
#include <QPersistentModelIndex>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QUndoStack>
#include <QMutexLocker>
#include <QSqlQuery>
#include <QThread>
#include <QEventLoop>
#include <QTimer>
#include <QEvent>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QMap>
#include <QSemaphore>
#include <QThreadPool>
#include <QScopeGuard>
#include <QAtomicInt>

using ::testing::Return;

using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static,returning-void-expression

// A dynamic playlist generator which blocks generating more items until it is released, so a test can advance the playlist while items are being generated.
class BlockingDynamicGenerator : public PlaylistGenerator {
 public:
  explicit BlockingDynamicGenerator(const int future, const bool block_generate = false, const bool generate_more_empty = false, QObject *parent = nullptr) : PlaylistGenerator(parent), future_(future), block_generate_(block_generate), generate_more_empty_(generate_more_empty) {}

  Type type() const override { return Type::Query; }
  void Load(const QByteArray &data) override { Q_UNUSED(data); }
  QByteArray Save() const override { return QByteArray(); }
  bool is_dynamic() const override { return true; }
  int GetDynamicFuture() override { return future_; }

  PlaylistItemPtrList Generate() override {
    if (block_generate_) Acquire();
    return MakeItems(future_ + 1);
  }

  PlaylistItemPtrList GenerateMore(const int count) override {
    requested_.fetchAndAddRelaxed(count);
    const int active = active_.fetchAndAddRelaxed(1) + 1;
    int max_active = max_active_.loadRelaxed();
    while (active > max_active && !max_active_.testAndSetRelaxed(max_active, active, max_active)) {}
    Acquire();
    const PlaylistItemPtrList items = generate_more_empty_ ? PlaylistItemPtrList() : MakeItems(count);
    active_.fetchAndSubRelaxed(1);
    return items;
  }

  void Release(const int count) { release_.release(count); }

  // Releases the requests still blocked, and doesn't block later ones, so no request is left blocked in a thread of the thread pool when a test returns early.
  void ReleaseAll() {
    released_all_.storeRelease(1);
    const int waiting = waiting_.loadAcquire();
    if (waiting > 0) release_.release(waiting);
  }
  int requested() const { return requested_.loadRelaxed(); }
  int max_active() const { return max_active_.loadRelaxed(); }

 private:
  void Acquire() {
    // Counted as waiting before checking whether all are released, so ReleaseAll() either sees it waiting or it sees ReleaseAll().
    waiting_.fetchAndAddOrdered(1);
    if (released_all_.loadAcquire() == 0) {
      release_.acquire();
    }
    waiting_.fetchAndSubOrdered(1);
  }

  PlaylistItemPtrList MakeItems(const int count) {
    PlaylistItemPtrList items;
    for (int i = 0; i < count; ++i) {
      Song song(Song::Source::Stream);
      const QString title = u"Song %1"_s.arg(next_.fetchAndAddRelaxed(1));
      song.Init(title, u"Artist"_s, u"Album"_s, 123);
      song.set_url(QUrl(u"http://example.com/"_s + title));
      items << PlaylistItem::NewFromSong(song);
    }
    return items;
  }

  const int future_;
  const bool block_generate_;
  const bool generate_more_empty_;
  QSemaphore release_;
  QAtomicInt requested_;
  QAtomicInt active_;
  QAtomicInt max_active_;
  QAtomicInt next_;
  QAtomicInt waiting_;
  QAtomicInt released_all_;
};

// Releases all the requests of the generator when the test returns, also when an assertion fails before the test releases them.
class GeneratorReleaser {
 public:
  explicit GeneratorReleaser(SharedPtr<BlockingDynamicGenerator> generator) : generator_(generator) {}
  ~GeneratorReleaser() { generator_->ReleaseAll(); }

 private:
  Q_DISABLE_COPY_MOVE(GeneratorReleaser)
  SharedPtr<BlockingDynamicGenerator> generator_;
};

// Declared at file scope (rather than inside the anonymous namespace below, where the TEST_F-generated fixture subclasses live) so that Playlist's "friend class PlaylistTest;" resolves to this exact class.
// C++ friendship isn't inherited, so tests that need access to Playlist's private members go through the CallXxx() helpers below rather than calling them directly from a TEST_F body.
class PlaylistTest : public ::testing::Test {
 protected:
  // tagger_client_/tagger_client_thread_ are declared (and so, per C++ member initialization order, constructed) before playlist_ below: Playlist::tagger_client_ is a const member set once at construction time, from the SharedPtr this fixture passes in here - so the real TaggerClient must already exist by then.
  // ReloadItem()'s background task takes that same SharedPtr through Playlist rather than reaching for a process-wide singleton, so constructing and tearing this down per test (like tagger_test.cpp does) is safe - there is no shared global state left for one test's teardown to leave dangling for another.
  PlaylistTest()
      : tagger_client_(new TaggerClient()),
        tagger_client_thread_(new QThread()),
        playlist_(nullptr, nullptr, nullptr, nullptr, tagger_client_, 1),
        sequence_(nullptr, new DummySettingsProvider) {
    tagger_client_->moveToThread(tagger_client_thread_);
    tagger_client_thread_->start();
  }

  ~PlaylistTest() override {
    tagger_client_thread_->exit();
    tagger_client_thread_->wait(5000);
    delete tagger_client_thread_;
  }

  void SetUp() override {
    playlist_.set_sequence(&sequence_);
  }

  MockPlaylistItem *MakeMockItem(const QString &title, const QString &artist = QString(), const QString &album = QString(), int length = 123) const {
    Song metadata;
    metadata.Init(title, artist, album, length);

    MockPlaylistItem *ret = new MockPlaylistItem;
    EXPECT_CALL(*ret, OriginalMetadata()).WillRepeatedly(Return(metadata));
    EXPECT_CALL(*ret, OriginalUrl()).WillRepeatedly(Return(metadata.url()));

    return ret;
  }

  PlaylistItemPtr MakeMockItemP(const QString &title, const QString &artist = QString(), const QString &album = QString(), int length = 123) const {
    return PlaylistItemPtr(MakeMockItem(title, artist, album, length));
  }

  PlaylistItemPtr MakeMockItemWithGroupingP(const QString &title, const QString &grouping) const {
    Song metadata;
    metadata.Init(title, u"Artist"_s, u"Album"_s, 123);
    metadata.set_grouping(grouping);

    MockPlaylistItem *ret = new MockPlaylistItem;
    EXPECT_CALL(*ret, OriginalMetadata()).WillRepeatedly(Return(metadata));
    EXPECT_CALL(*ret, OriginalUrl()).WillRepeatedly(Return(metadata.url()));

    return PlaylistItemPtr(ret);
  }

  // Forwards to the private Playlist::ReloadItemComplete(), to let tests exercise the save-generation staleness check directly instead of via a real asynchronous write-then-reread round trip.
  void CallReloadItemComplete(const QPersistentModelIndex &idx, const PlaylistItemPtr &item, const Song &new_metadata, const quint64 save_generation, const Song &fallback_metadata = Song()) {
    playlist_.ReloadItemComplete(idx, item, new_metadata, save_generation, fallback_metadata, true);
  }

  // Forwards to the private Playlist::InvalidateDeletedSongs().
  void InvalidateDeletedSongs() { playlist_.InvalidateDeletedSongs(); }

  // Forwards to the private Playlist::CheckLocalFiles().
  static QFuture<QSet<QString>> CheckLocalFiles(Playlist *playlist, const std::function<void(const QSet<QString> &filenames, const QSet<QString> &missing_filenames)> &finished) { return playlist->CheckLocalFiles(finished); }

  // Forwards to the private Playlist::SaveItemComplete(), to let tests exercise the write-failure path directly instead of via a real asynchronous tag write. On failure this now triggers a real (asynchronous) ReloadItem(), so callers must pump the event loop (see WaitFor()) for the result to apply.
  void CallSaveItemComplete(TaggerReplyPtr reply, const QPersistentModelIndex &idx, const PlaylistItemPtr &item, const quint64 save_generation, const Song &pre_edit_metadata) {
    playlist_.SaveItemComplete(reply, idx, item, save_generation, pre_edit_metadata);
  }

  // Expose the private sort-state fields, to let tests check that undo/redo of a sort restores them (not just the item order).
  bool IsSorted() const { return playlist_.is_sorted_; }
  Playlist::Column SortColumn() const { return playlist_.sort_column_; }
  Qt::SortOrder SortOrder() const { return playlist_.sort_order_; }

  // Replaces the shuffled play order with a known one, so tests of shuffle behavior are deterministic.
  void SetVirtualOrder(const QList<int> &virtual_items, const int current_virtual_index) {
    playlist_.virtual_items_ = virtual_items;
    playlist_.current_virtual_index_ = current_virtual_index;
  }

  // Returns the shuffled play order, to let tests check that it still refers to the same items after the rows changed.
  QList<int> VirtualOrder() const { return playlist_.virtual_items_; }

  // Plays the next rows like the player does, until there is no next row or count rows were played, and returns the played rows.
  // Each next row is asked for twice, like Player::TrackAboutToEnd() does, so a next_row() that changes the result between calls fails the test.
  QList<int> PlayNextRows(const int count) {
    QList<int> rows;
    for (int i = 0; i < count; ++i) {
      const int row = playlist_.next_row();
      if (row == -1) break;
      EXPECT_EQ(row, playlist_.next_row());
      rows << row;
      playlist_.set_current_row(row);
    }
    return rows;
  }

  // Adds songs with the titles, plays the song at the row, and removes it.
  void InsertAndRemoveCurrent(const QStringList &titles, const int row) {
    PlaylistItemPtrList items;
    for (const QString &title : titles) items << MakeMockItemP(title);
    playlist_.InsertItems(items);
    playlist_.set_current_row(row);
    ASSERT_TRUE(playlist_.removeRow(row));
    ASSERT_EQ(-1, playlist_.current_row());
  }

  // Moves the rows like when they are dragged in the playlist.
  void MoveRows(const QList<int> &rows, const int row) {
    QModelIndexList indexes;
    for (const int source_row : rows) indexes << playlist_.index(source_row, 0);
    const ScopedPtr<QMimeData> mimedata(playlist_.mimeData(indexes));
    ASSERT_TRUE(playlist_.dropMimeData(&*mimedata, Qt::MoveAction, row, 0, QModelIndex()));
  }

  QString NextTitle() {
    const int row = playlist_.next_row();
    return row == -1 ? QString() : TitleAt(playlist_, row);
  }

  static QList<int> Sorted(QList<int> list) {
    std::sort(list.begin(), list.end());
    return list;
  }

  // Exposes the private count of dynamic playlist items which are being generated.
  static int DynamicItemsPending(const Playlist &playlist) { return playlist.dynamic_items_pending_; }

  // Processes events, including deferred deletes, until the condition is true, bounded by timeout_ms.
  static bool WaitFor(const std::function<bool()> &condition, const int timeout_ms = 5000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
      if (timer.elapsed() > timeout_ms) return false;
      QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
      QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    return true;
  }

  // Starts a dynamic playlist, and advances it, so one more item is being generated, blocked in the generator.
  static void StartDynamicPlaylistGeneratingMore(Playlist *playlist, SharedPtr<BlockingDynamicGenerator> generator, const int future) {
    playlist->InsertSmartPlaylist(generator);
    ASSERT_TRUE(WaitFor([playlist, future]() { return playlist->rowCount() == future + 1; }));
    playlist->set_current_row(0);
    playlist->set_current_row(1);
    ASSERT_TRUE(WaitFor([&generator]() { return generator->requested() == 1; }));
  }

  // Forwards to the private Playlist::RemoveItemsNotInQueue(), which is otherwise only reachable through repopulating a dynamic playlist.
  void CallRemoveItemsNotInQueue() {
    playlist_.RemoveItemsNotInQueue();
  }

  // Forwards to the private Playlist::removeRows(QList<int>&), which removes scattered rows as one undo step.
  bool CallRemoveRows(QList<int> &rows) {
    return playlist_.removeRows(rows);
  }

  // Blocks until the given playlist emits RestoreFinished, bounded by timeout_ms, so a restore that never finishes fails the test instead of hanging the whole run.
  static void WaitForRestoreFinished(Playlist *playlist, const int timeout_ms = 5000) {
    QEventLoop loop;
    QObject::connect(playlist, &Playlist::RestoreFinished, &loop, &QEventLoop::quit);
    bool timed_out = false;
    QTimer::singleShot(timeout_ms, &loop, [&loop, &timed_out]() {
      timed_out = true;
      loop.quit();
    });
    loop.exec();
    if (timed_out) {
      FAIL() << "Timed out after " << timeout_ms << " ms waiting for Playlist::RestoreFinished";
    }
  }

  // Saves a playlist with a collection song which was deleted from the collection, followed by the items, and restores it.
  // The deleted song is the first item in the saved playlist, and the last played item is the item in last_played.
  static int SavePlaylistWithDeletedCollectionSong(PlaylistBackend *playlist_backend, const QStringList &titles, const int last_played) {
    const int playlist_id = playlist_backend->CreatePlaylist(u"Deleted"_s, QString());
    if (playlist_id == -1) return -1;
    PlaylistItemSaveData deleted_item_save_data;
    deleted_item_save_data.source = Song::Source::Collection;
    deleted_item_save_data.uuid = QUuid::createUuid();
    // There is no song with this ID in the collection.
    deleted_item_save_data.collection_id = 999;
    deleted_item_save_data.song = Song(Song::Source::Collection);
    PlaylistItemSaveDataList items_save_data;
    items_save_data << deleted_item_save_data;
    for (const QString &title : titles) {
      items_save_data << MakeStreamItem(title)->CreateSaveData();
    }
    playlist_backend->SavePlaylist(playlist_id, items_save_data, last_played, nullptr);
    return playlist_id;
  }

  // The items which are saved by themselves when the save timer fires.
  static QSet<QUuid> PendingSaveItemUuids(const Playlist &playlist) {
    return playlist.save_item_uuids_;
  }

  // The save timer doesn't fire during the test, so the items waiting to be saved can be checked.
  static void DelaySaves(Playlist *playlist) {
    playlist->timer_save_->setInterval(60000);
  }

  static PlaylistItemPtr MakeStreamItem(const QString &title) {
    Song song(Song::Source::Stream);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"http://example.com/"_s + title));
    return PlaylistItem::NewFromSong(song);
  }

  static QString TitleAt(const Playlist &playlist, const int row) {
    return playlist.data(playlist.index(row, static_cast<int>(Playlist::Column::Title))).toString();
  }

  // Declaration order matters here: these must precede playlist_ so they are constructed first - see the comment above the constructor.
  SharedPtr<TaggerClient> tagger_client_;
  QThread *tagger_client_thread_;

  Playlist playlist_;
  PlaylistSequence sequence_;

};

namespace {

TEST_F(PlaylistTest, Basic) {
  EXPECT_EQ(0, playlist_.rowCount(QModelIndex()));
}

TEST_F(PlaylistTest, InsertItems) {

  MockPlaylistItem *item = MakeMockItem(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  PlaylistItemPtr item_ptr(item);

  // Insert the item
  EXPECT_EQ(0, playlist_.rowCount(QModelIndex()));
  playlist_.InsertItems(PlaylistItemPtrList() << item_ptr, -1);
  ASSERT_EQ(1, playlist_.rowCount(QModelIndex()));

  // Get the metadata
  EXPECT_EQ(u"Title"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"Artist"_s, playlist_.data(playlist_.index(0, static_cast<int>(static_cast<int>(Playlist::Column::Artist)))));
  EXPECT_EQ(u"Album"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Album))));
  EXPECT_EQ(123, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Length))));

}

TEST_F(PlaylistTest, Indexes) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  // Start "playing" track 1
  playlist_.set_current_row(0);
  EXPECT_EQ(0, playlist_.current_row());
  EXPECT_EQ(u"One"_s, playlist_.current_item()->EffectiveMetadata().title());
  EXPECT_EQ(-1, playlist_.previous_row());
  EXPECT_EQ(1, playlist_.next_row());

  // Stop playing
  EXPECT_EQ(0, playlist_.last_played_row());
  playlist_.set_current_row(-1);
  EXPECT_EQ(0, playlist_.last_played_row());
  EXPECT_EQ(-1, playlist_.current_row());

  // Play track 2
  playlist_.set_current_row(1);
  EXPECT_EQ(1, playlist_.current_row());
  EXPECT_EQ(u"Two"_s, playlist_.current_item()->EffectiveMetadata().title());
  EXPECT_EQ(0, playlist_.previous_row());
  EXPECT_EQ(2, playlist_.next_row());

  // Play track 3
  playlist_.set_current_row(2);
  EXPECT_EQ(2, playlist_.current_row());
  EXPECT_EQ(u"Three"_s, playlist_.current_item()->EffectiveMetadata().title());
  EXPECT_EQ(1, playlist_.previous_row());
  EXPECT_EQ(-1, playlist_.next_row());

}

TEST_F(PlaylistTest, RepeatPlaylist) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  playlist_.sequence()->SetRepeatMode(PlaylistSequence::RepeatMode::Playlist);

  playlist_.set_current_row(0);
  EXPECT_EQ(1, playlist_.next_row());

  playlist_.set_current_row(1);
  EXPECT_EQ(2, playlist_.next_row());

  playlist_.set_current_row(2);
  EXPECT_EQ(0, playlist_.next_row());

}

TEST_F(PlaylistTest, RepeatTrack) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  playlist_.sequence()->SetRepeatMode(PlaylistSequence::RepeatMode::Track);

  playlist_.set_current_row(0);
  EXPECT_EQ(0, playlist_.next_row());

}

TEST_F(PlaylistTest, RepeatAlbum) {

  playlist_.InsertItems(PlaylistItemPtrList()
      << MakeMockItemP(u"One"_s, u"Album one"_s)
      << MakeMockItemP(u"Two"_s, u"Album two"_s)
      << MakeMockItemP(u"Three"_s, u"Album one"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  playlist_.sequence()->SetRepeatMode(PlaylistSequence::RepeatMode::Album);

  playlist_.set_current_row(0);
  EXPECT_EQ(2, playlist_.next_row());

  playlist_.set_current_row(2);
  EXPECT_EQ(0, playlist_.next_row());

}

// Regression test: when nothing was played, the previous song was searched for on the album of an empty song when repeating or shuffling albums, so there was none, or it was a song without tags.
TEST_F(PlaylistTest, PreviousWhenNothingWasPlayed) {

  using RepeatMode = PlaylistSequence::RepeatMode;
  using ShuffleMode = PlaylistSequence::ShuffleMode;

  playlist_.InsertItems(PlaylistItemPtrList()
      << MakeMockItemP(u"One"_s, u"Artist"_s, u"Album one"_s)
      << MakeMockItemP(u"Untagged"_s)
      << MakeMockItemP(u"Two"_s, u"Artist"_s, u"Album two"_s)
      << MakeMockItemP(u"Three"_s, u"Artist"_s, u"Album one"_s));
  ASSERT_EQ(4, playlist_.rowCount(QModelIndex()));
  ASSERT_EQ(-1, playlist_.current_row());
  ASSERT_EQ(-1, playlist_.last_played_row());

  playlist_.sequence()->SetRepeatMode(RepeatMode::Off);
  EXPECT_EQ(-1, playlist_.previous_row());

  playlist_.sequence()->SetRepeatMode(RepeatMode::Playlist);
  EXPECT_EQ(3, playlist_.previous_row());

  playlist_.sequence()->SetRepeatMode(RepeatMode::Album);
  EXPECT_EQ(0, playlist_.next_row());
  EXPECT_EQ(3, playlist_.previous_row());

  // The previous song is the last song in the shuffle order, which is the only one left when the others are skipped.
  playlist_.sequence()->SetShuffleMode(ShuffleMode::InsideAlbum);
  playlist_.sequence()->SetRepeatMode(RepeatMode::Off);
  EXPECT_EQ(-1, playlist_.previous_row());
  playlist_.sequence()->SetRepeatMode(RepeatMode::Playlist);
  EXPECT_NE(-1, playlist_.previous_row());
  playlist_.SkipTracks(QModelIndexList() << playlist_.index(0, 0) << playlist_.index(1, 0) << playlist_.index(3, 0));
  EXPECT_EQ(2, playlist_.previous_row());
  playlist_.SkipTracks(QModelIndexList() << playlist_.index(0, 0) << playlist_.index(1, 0) << playlist_.index(3, 0));

  // The previous song is still on the same album when a song was played.
  playlist_.sequence()->SetShuffleMode(ShuffleMode::Off);
  playlist_.sequence()->SetRepeatMode(RepeatMode::Album);
  playlist_.set_current_row(0);
  EXPECT_EQ(3, playlist_.previous_row());
  playlist_.set_current_row(-1);
  EXPECT_EQ(0, playlist_.last_played_row());
  playlist_.reset_played_indexes();
  EXPECT_EQ(3, playlist_.previous_row());
  playlist_.set_current_row(2);
  playlist_.reset_played_indexes();
  EXPECT_EQ(2, playlist_.previous_row());

}

TEST_F(PlaylistTest, RemoveBeforeCurrent) {

  playlist_.InsertItems(PlaylistItemPtrList()
      << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  // Remove a row before the currently playing track
  playlist_.set_current_row(2);
  EXPECT_EQ(2, playlist_.current_row());
  playlist_.removeRow(1, QModelIndex());
  EXPECT_EQ(1, playlist_.current_row());
  EXPECT_EQ(1, playlist_.last_played_row());
  EXPECT_EQ(0, playlist_.previous_row());
  EXPECT_EQ(-1, playlist_.next_row());

}

TEST_F(PlaylistTest, RemoveAfterCurrent) {

  playlist_.InsertItems(PlaylistItemPtrList()
      << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  // Remove a row after the currently playing track
  playlist_.set_current_row(0);
  EXPECT_EQ(0, playlist_.current_row());
  playlist_.removeRow(1, QModelIndex());
  EXPECT_EQ(0, playlist_.current_row());
  EXPECT_EQ(0, playlist_.last_played_row());
  EXPECT_EQ(-1, playlist_.previous_row());
  EXPECT_EQ(1, playlist_.next_row());

  playlist_.set_current_row(1);
  EXPECT_EQ(-1, playlist_.next_row());

}

TEST_F(PlaylistTest, RemoveCurrent) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  // Remove the currently playing track's row
  playlist_.set_current_row(1);
  EXPECT_EQ(1, playlist_.current_row());
  playlist_.removeRow(1, QModelIndex());
  EXPECT_EQ(-1, playlist_.current_row());
  EXPECT_EQ(-1, playlist_.last_played_row());
  // The previous track is the one before the removed track, and the next track is the one after it.
  EXPECT_EQ(0, playlist_.previous_row());
  EXPECT_EQ(u"One"_s, TitleAt(playlist_, playlist_.previous_row()));
  EXPECT_EQ(1, playlist_.next_row());
  EXPECT_EQ(u"Three"_s, TitleAt(playlist_, playlist_.next_row()));

}

TEST_F(PlaylistTest, RemoveCurrentAtFirstRow) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));

  playlist_.set_current_row(0);
  playlist_.removeRow(0, QModelIndex());
  EXPECT_EQ(-1, playlist_.current_row());
  EXPECT_EQ(0, playlist_.next_row());
  EXPECT_EQ(u"Two"_s, TitleAt(playlist_, playlist_.next_row()));

}

TEST_F(PlaylistTest, RemoveRowsAfterRemovedCurrentKeepsPosition) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s) << MakeMockItemP(u"Four"_s) << MakeMockItemP(u"Five"_s));

  playlist_.set_current_row(1);
  playlist_.removeRow(1, QModelIndex());
  ASSERT_EQ(u"Three"_s, TitleAt(playlist_, playlist_.next_row()));

  // Removing a row after the next track does not move the position.
  playlist_.removeRow(3, QModelIndex());
  EXPECT_EQ(u"Three"_s, TitleAt(playlist_, playlist_.next_row()));

  // Removing a row before the position moves it with the rows.
  playlist_.removeRow(0, QModelIndex());
  EXPECT_EQ(u"Three"_s, TitleAt(playlist_, playlist_.next_row()));

}

TEST_F(PlaylistTest, InsertBeforeCurrent) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  playlist_.set_current_row(1);
  EXPECT_EQ(1, playlist_.current_row());
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Four"_s), 0);
  ASSERT_EQ(4, playlist_.rowCount(QModelIndex()));

  EXPECT_EQ(2, playlist_.current_row());
  EXPECT_EQ(2, playlist_.last_played_row());
  EXPECT_EQ(1, playlist_.previous_row());
  EXPECT_EQ(3, playlist_.next_row());

  EXPECT_EQ(u"Four"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"One"_s, playlist_.data(playlist_.index(1, static_cast<int>(Playlist::Column::Title))));

}

TEST_F(PlaylistTest, InsertAfterCurrent) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  playlist_.set_current_row(1);
  EXPECT_EQ(1, playlist_.current_row());
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Four"_s), 2);
  ASSERT_EQ(4, playlist_.rowCount(QModelIndex()));

  EXPECT_EQ(1, playlist_.current_row());
  EXPECT_EQ(1, playlist_.last_played_row());
  EXPECT_EQ(0, playlist_.previous_row());
  EXPECT_EQ(2, playlist_.next_row());

  EXPECT_EQ(u"Two"_s, playlist_.data(playlist_.index(1, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"Four"_s, playlist_.data(playlist_.index(2, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"Three"_s, playlist_.data(playlist_.index(3, static_cast<int>(Playlist::Column::Title))));

}

TEST_F(PlaylistTest, InsertAtRowPastEnd) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  // A row which was valid when loading started, but rows were removed in the meantime.
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Four"_s), 10);
  ASSERT_EQ(4, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"Four"_s, playlist_.data(playlist_.index(3, static_cast<int>(Playlist::Column::Title))));

  playlist_.undo_stack()->undo();
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"Three"_s, playlist_.data(playlist_.index(2, static_cast<int>(Playlist::Column::Title))));

  playlist_.undo_stack()->redo();
  ASSERT_EQ(4, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"Four"_s, playlist_.data(playlist_.index(3, static_cast<int>(Playlist::Column::Title))));

}

TEST_F(PlaylistTest, DynamicPlaylistAdvancingWhileGeneratingDoesNotGenerateTooMany) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
  playlist.set_sequence(&sequence_);

  constexpr int kFuture = 3;
  SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
  const GeneratorReleaser generator_releaser(generator);
  playlist.InsertSmartPlaylist(generator);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == kFuture + 1; }));
  ASSERT_TRUE(playlist.is_dynamic());

  // Advancing generates one more item, which blocks in the generator.
  playlist.set_current_row(0);
  playlist.set_current_row(1);
  EXPECT_EQ(1, DynamicItemsPending(playlist));

  // Advancing again before that item is inserted should only generate one more item, not the pending one again.
  // It is generated after the first one is inserted, so the items are inserted in the order they were requested.
  playlist.set_current_row(2);
  EXPECT_EQ(2, DynamicItemsPending(playlist));
  // GenerateMore() runs in a concurrent thread, so wait until it started.
  EXPECT_TRUE(WaitFor([&generator]() { return generator->requested() > 0; }));
  EXPECT_EQ(1, generator->requested());

  // The items are no longer pending when they are inserted, otherwise advancing while inserting counts them twice.
  QList<int> pending_when_inserted;
  QObject::connect(&playlist, &Playlist::rowsInserted, &playlist, [&playlist, &pending_when_inserted]() { pending_when_inserted << DynamicItemsPending(playlist); });

  generator->Release(2);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 2 + 1 + kFuture; }));
  EXPECT_EQ(0, DynamicItemsPending(playlist));
  EXPECT_EQ(QList<int>() << 1 << 0, pending_when_inserted);

  EXPECT_EQ(2, generator->requested());
  EXPECT_EQ(1, generator->max_active());
  // The history, the current item and the future, the generated items in the order they were generated.
  ASSERT_EQ(2 + 1 + kFuture, playlist.rowCount());
  EXPECT_EQ(u"Song 4"_s, TitleAt(playlist, 4));
  EXPECT_EQ(u"Song 5"_s, TitleAt(playlist, 5));

}

TEST_F(PlaylistTest, DynamicPlaylistAdvancingWhileInitialGenerationDoesNotGenerateMore) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
  playlist.set_sequence(&sequence_);

  // A playlist which is already playing.
  playlist.InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"One"_s) << MakeStreamItem(u"Two"_s));
  playlist.set_current_row(0);

  // Inserting a dynamic playlist generates its future, which blocks in the generator.
  constexpr int kFuture = 3;
  SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture, true);
  const GeneratorReleaser generator_releaser(generator);
  playlist.InsertSmartPlaylist(generator);
  ASSERT_TRUE(playlist.is_dynamic());
  EXPECT_EQ(kFuture, DynamicItemsPending(playlist));

  // Advancing before the future is generated should not generate it again.
  playlist.set_current_row(1);
  EXPECT_EQ(0, generator->requested());

  // Release one more than needed, so generating more by mistake fails the test instead of blocking forever.
  generator->Release(2);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 2 + kFuture + 1; }));
  EXPECT_EQ(0, DynamicItemsPending(playlist));
  EXPECT_EQ(0, generator->requested());

}

TEST_F(PlaylistTest, DynamicPlaylistReplacedWhileGeneratingDoesNotCountOldItems) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
  playlist.set_sequence(&sequence_);

  constexpr int kFuture = 3;
  SharedPtr<BlockingDynamicGenerator> old_generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
  const GeneratorReleaser old_generator_releaser(old_generator);
  playlist.InsertSmartPlaylist(old_generator);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == kFuture + 1; }));

  // Advancing generates one more item for the old dynamic playlist, which blocks in the generator.
  playlist.set_current_row(0);
  playlist.set_current_row(1);
  EXPECT_EQ(1, DynamicItemsPending(playlist));

  // Replacing the dynamic playlist does not count the item still being generated for the old one.
  SharedPtr<BlockingDynamicGenerator> new_generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
  const GeneratorReleaser new_generator_releaser(new_generator);
  playlist.InsertSmartPlaylist(new_generator);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 2 * (kFuture + 1); }));
  EXPECT_EQ(0, DynamicItemsPending(playlist));

  playlist.ExpandDynamicPlaylist();
  EXPECT_EQ(5, DynamicItemsPending(playlist));

  // Finishing the old request does not change the count for the new dynamic playlist, and its item is not inserted.
  old_generator->Release(1);
  ASSERT_TRUE(WaitFor([&task_manager]() { return task_manager->GetTasks().count() == 1; }));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  EXPECT_EQ(5, DynamicItemsPending(playlist));
  EXPECT_EQ(2 * (kFuture + 1), playlist.rowCount());

  new_generator->Release(1);
  ASSERT_TRUE(WaitFor([&playlist]() { return DynamicItemsPending(playlist) == 0; }));
  EXPECT_EQ(2 * (kFuture + 1) + 5, playlist.rowCount());

}

TEST_F(PlaylistTest, DynamicPlaylistReplacedWhileGeneratingIsNotTurnedOffByOldEmptyResult) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
  playlist.set_sequence(&sequence_);

  // The old dynamic playlist has no more items.
  constexpr int kFuture = 3;
  SharedPtr<BlockingDynamicGenerator> old_generator = std::make_shared<BlockingDynamicGenerator>(kFuture, false, true);
  const GeneratorReleaser old_generator_releaser(old_generator);
  playlist.InsertSmartPlaylist(old_generator);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == kFuture + 1; }));

  playlist.set_current_row(0);
  playlist.set_current_row(1);
  // GenerateMore() runs in a concurrent thread, so wait until it started.
  EXPECT_TRUE(WaitFor([&old_generator]() { return old_generator->requested() == 1; }));

  SharedPtr<BlockingDynamicGenerator> new_generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
  const GeneratorReleaser new_generator_releaser(new_generator);
  playlist.InsertSmartPlaylist(new_generator);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 2 * (kFuture + 1); }));

  // The old request finishes without items, which turns off the old dynamic playlist, but not the new one.
  old_generator->Release(1);
  ASSERT_TRUE(WaitFor([&task_manager]() { return task_manager->GetTasks().isEmpty(); }));
  EXPECT_TRUE(playlist.is_dynamic());
  EXPECT_EQ(2 * (kFuture + 1), playlist.rowCount());

}

// Regression test: items still being generated when the playlist was cleared were inserted in the cleared playlist.
TEST_F(PlaylistTest, DynamicPlaylistClearedWhileGeneratingDoesNotInsertOldItems) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
  playlist.set_sequence(&sequence_);

  constexpr int kFuture = 3;
  SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
  const GeneratorReleaser generator_releaser(generator);
  StartDynamicPlaylistGeneratingMore(&playlist, generator, kFuture);
  if (HasFatalFailure()) return;

  playlist.Clear();
  ASSERT_EQ(0, playlist.rowCount());

  generator->Release(1);
  ASSERT_TRUE(WaitFor([&task_manager]() { return task_manager->GetTasks().isEmpty(); }));
  EXPECT_EQ(0, playlist.rowCount());
  EXPECT_FALSE(playlist.is_dynamic());

}

// Regression test: items still being generated when the dynamic playlist was turned off were inserted in the playlist which was no longer dynamic.
TEST_F(PlaylistTest, DynamicPlaylistTurnedOffWhileGeneratingDoesNotInsertOldItems) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
  playlist.set_sequence(&sequence_);

  constexpr int kFuture = 3;
  SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
  const GeneratorReleaser generator_releaser(generator);
  StartDynamicPlaylistGeneratingMore(&playlist, generator, kFuture);
  if (HasFatalFailure()) return;

  playlist.TurnOffDynamicPlaylist();

  generator->Release(1);
  ASSERT_TRUE(WaitFor([&task_manager]() { return task_manager->GetTasks().isEmpty(); }));
  EXPECT_EQ(kFuture + 1, playlist.rowCount());

}

// Regression test: items still being generated when the dynamic playlist was repopulated were inserted after the new items, so the future had more items than set.
TEST_F(PlaylistTest, DynamicPlaylistRepopulatedWhileGeneratingDoesNotInsertOldItems) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
  playlist.set_sequence(&sequence_);

  constexpr int kFuture = 3;
  SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
  const GeneratorReleaser generator_releaser(generator);
  StartDynamicPlaylistGeneratingMore(&playlist, generator, kFuture);
  if (HasFatalFailure()) return;

  // The current item is kept, the new items are added after it.
  playlist.RepopulateDynamicPlaylist();
  constexpr int rows_after_repopulate = 1 + kFuture + 1;
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == rows_after_repopulate; }));

  generator->Release(1);
  ASSERT_TRUE(WaitFor([&task_manager]() { return task_manager->GetTasks().isEmpty(); }));
  EXPECT_EQ(rows_after_repopulate, playlist.rowCount());
  EXPECT_TRUE(playlist.is_dynamic());

}

// Regression test: the task for loading the smart playlist was not finished when the playlist was deleted while the items were generated, like when closing the playlist, so it stayed in the status bar.
TEST_F(PlaylistTest, DeletingPlaylistWhileGeneratingFinishesTask) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  std::unique_ptr<Playlist> playlist = std::make_unique<Playlist>(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
  playlist->set_sequence(&sequence_);

  constexpr int kFuture = 3;
  SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture, true);
  const GeneratorReleaser generator_releaser(generator);
  playlist->InsertSmartPlaylist(generator);
  ASSERT_EQ(1, task_manager->GetTasks().count());

  playlist.reset();
  EXPECT_TRUE(task_manager->GetTasks().isEmpty());

}

TEST_F(PlaylistTest, Clear) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  playlist_.set_current_row(1);
  EXPECT_EQ(1, playlist_.current_row());
  playlist_.Clear();

  EXPECT_EQ(0, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(-1, playlist_.current_row());
  EXPECT_EQ(-1, playlist_.last_played_row());
  EXPECT_EQ(-1, playlist_.previous_row());
  EXPECT_EQ(-1, playlist_.next_row());

}

TEST_F(PlaylistTest, UndoAdd) {

  EXPECT_FALSE(playlist_.undo_stack()->canUndo());
  EXPECT_FALSE(playlist_.undo_stack()->canRedo());

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Title"_s));
  EXPECT_EQ(1, playlist_.rowCount(QModelIndex()));
  EXPECT_FALSE(playlist_.undo_stack()->canRedo());
  ASSERT_TRUE(playlist_.undo_stack()->canUndo());

  playlist_.undo_stack()->undo();
  EXPECT_EQ(0, playlist_.rowCount(QModelIndex()));
  EXPECT_FALSE(playlist_.undo_stack()->canUndo());
  ASSERT_TRUE(playlist_.undo_stack()->canRedo());

  playlist_.undo_stack()->redo();
  EXPECT_EQ(1, playlist_.rowCount(QModelIndex()));
  EXPECT_FALSE(playlist_.undo_stack()->canRedo());
  EXPECT_TRUE(playlist_.undo_stack()->canUndo());

  EXPECT_EQ(u"Title"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));

}

TEST_F(PlaylistTest, UndoMultiAdd) {

  // Add 1 item
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s));

  // Add 2 items
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));

  // Undo adding 2 items
  ASSERT_TRUE(playlist_.undo_stack()->canUndo());
  EXPECT_EQ(u"add 2 songs"_s, playlist_.undo_stack()->undoText());
  playlist_.undo_stack()->undo();

  // Undo adding 1 item
  ASSERT_TRUE(playlist_.undo_stack()->canUndo());
  EXPECT_EQ(u"add 1 songs"_s, playlist_.undo_stack()->undoText());
  playlist_.undo_stack()->undo();

  EXPECT_FALSE(playlist_.undo_stack()->canUndo());

}

TEST_F(PlaylistTest, UndoRemove) {

  EXPECT_FALSE(playlist_.undo_stack()->canUndo());
  EXPECT_FALSE(playlist_.undo_stack()->canRedo());

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Title"_s));

  EXPECT_TRUE(playlist_.undo_stack()->canUndo());
  EXPECT_FALSE(playlist_.undo_stack()->canRedo());

  playlist_.removeRow(0);

  EXPECT_EQ(0, playlist_.rowCount(QModelIndex()));
  EXPECT_FALSE(playlist_.undo_stack()->canRedo());
  ASSERT_TRUE(playlist_.undo_stack()->canUndo());

  playlist_.undo_stack()->undo();
  EXPECT_EQ(1, playlist_.rowCount(QModelIndex()));
  ASSERT_TRUE(playlist_.undo_stack()->canRedo());

  EXPECT_EQ(u"Title"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));

  playlist_.undo_stack()->redo();
  EXPECT_EQ(0, playlist_.rowCount(QModelIndex()));
  EXPECT_FALSE(playlist_.undo_stack()->canRedo());
  EXPECT_TRUE(playlist_.undo_stack()->canUndo());

}

TEST_F(PlaylistTest, UndoMultiRemove) {

  // Add 3 items
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  // Remove 1 item
  playlist_.removeRow(1); // Item "Two"

  // Remove 2 items
  playlist_.removeRows(0, 2); // "One" and "Three"

  ASSERT_EQ(0, playlist_.rowCount(QModelIndex()));

  // Separate removals are undone separately, first removing the 2 items.
  ASSERT_TRUE(playlist_.undo_stack()->canUndo());
  EXPECT_EQ(u"remove 2 songs"_s, playlist_.undo_stack()->undoText());
  playlist_.undo_stack()->undo();
  ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"One"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"Three"_s, TitleAt(playlist_, 1));

  // Then removing the 1 item.
  ASSERT_TRUE(playlist_.undo_stack()->canUndo());
  EXPECT_EQ(u"remove 1 songs"_s, playlist_.undo_stack()->undoText());
  playlist_.undo_stack()->undo();
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"One"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"Two"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(u"Three"_s, TitleAt(playlist_, 2));

  // Undoing again would undo adding the items.
  ASSERT_TRUE(playlist_.undo_stack()->canUndo());
  EXPECT_EQ(u"add 3 songs"_s, playlist_.undo_stack()->undoText());

}

TEST_F(PlaylistTest, UndoClear) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  playlist_.Clear();
  ASSERT_EQ(0, playlist_.rowCount(QModelIndex()));
  ASSERT_TRUE(playlist_.undo_stack()->canUndo());
  EXPECT_EQ(u"remove 3 songs"_s, playlist_.undo_stack()->undoText());
  playlist_.undo_stack()->undo();

  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

}

TEST_F(PlaylistTest, UndoRemoveCurrent) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Title"_s));
  playlist_.set_current_row(0);
  EXPECT_EQ(0, playlist_.current_row());
  EXPECT_EQ(0, playlist_.last_played_row());

  playlist_.removeRow(0);
  EXPECT_EQ(-1, playlist_.current_row());
  EXPECT_EQ(-1, playlist_.last_played_row());

  playlist_.undo_stack()->undo();
  EXPECT_EQ(-1, playlist_.current_row());
  EXPECT_EQ(0, playlist_.last_played_row());

}

TEST_F(PlaylistTest, UndoRemoveOldCurrent) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Title"_s));
  playlist_.set_current_row(0);
  EXPECT_EQ(0, playlist_.current_row());
  EXPECT_EQ(0, playlist_.last_played_row());

  playlist_.removeRow(0);
  EXPECT_EQ(-1, playlist_.current_row());
  EXPECT_EQ(-1, playlist_.last_played_row());

  playlist_.set_current_row(-1);

  playlist_.undo_stack()->undo();
  EXPECT_EQ(-1, playlist_.current_row());
  EXPECT_EQ(0, playlist_.last_played_row());

}

TEST_F(PlaylistTest, ShuffleKeepsAllItemsWithTheCurrentItemFirst) {

  PlaylistItemPtrList items;
  QStringList titles;
  for (int i = 0; i < 20; ++i) {
    titles << u"Item "_s + QString::number(i);
    items << MakeMockItemP(titles.last());
  }
  playlist_.InsertItems(items);
  playlist_.set_current_row(5);

  // The chance of 19 items keeping their order 5 times is 1 in (19!)^5.
  bool order_changed = false;
  for (int shuffle = 0; shuffle < 5; ++shuffle) {
    playlist_.Shuffle();
    ASSERT_EQ(0, playlist_.current_row());
    EXPECT_EQ(u"Item 5"_s, playlist_.current_item()->EffectiveMetadata().title());
    QStringList shuffled_titles;
    for (int row = 0; row < playlist_.rowCount(); ++row) {
      shuffled_titles << playlist_.item_at(row)->EffectiveMetadata().title();
    }
    QStringList unshuffled_order = titles;
    unshuffled_order.swapItemsAt(0, 5);
    if (shuffled_titles != unshuffled_order) order_changed = true;
    shuffled_titles.sort();
    QStringList sorted_titles = titles;
    sorted_titles.sort();
    EXPECT_EQ(sorted_titles, shuffled_titles);
  }
  EXPECT_TRUE(order_changed);

}

// Regression test: when stopped, the last played song was shuffled to a random row, playback continued from it, so the songs shuffled before it were not played.
TEST_F(PlaylistTest, ShuffleWhileStoppedKeepsLastPlayedSongFirst) {

  PlaylistItemPtrList items;
  for (int i = 0; i < 20; ++i) {
    items << MakeMockItemP(u"Item "_s + QString::number(i));
  }
  playlist_.InsertItems(items);
  playlist_.set_current_row(5);
  playlist_.set_current_row(-1);
  ASSERT_EQ(-1, playlist_.current_row());
  ASSERT_EQ(5, playlist_.last_played_row());

  for (int shuffle = 0; shuffle < 5; ++shuffle) {
    playlist_.Shuffle();
    ASSERT_EQ(0, playlist_.last_played_row());
    EXPECT_EQ(u"Item 5"_s, playlist_.item_at(0)->EffectiveMetadata().title());
    EXPECT_EQ(1, playlist_.next_row());
  }

}

// Regression test: after the playing song was removed, the song played next was shuffled to a random row, so the songs shuffled before it were not played.
TEST_F(PlaylistTest, ShuffleAfterRemovingPlayingSongKeepsNextSongFirst) {

  PlaylistItemPtrList items;
  for (int i = 0; i < 20; ++i) {
    items << MakeMockItemP(u"Item "_s + QString::number(i));
  }
  playlist_.InsertItems(items);
  playlist_.set_current_row(5);
  playlist_.removeRow(5);
  ASSERT_EQ(-1, playlist_.current_row());
  ASSERT_EQ(u"Item 6"_s, playlist_.item_at(playlist_.next_row())->EffectiveMetadata().title());

  for (int shuffle = 0; shuffle < 5; ++shuffle) {
    playlist_.Shuffle();
    ASSERT_EQ(0, playlist_.next_row());
    EXPECT_EQ(u"Item 6"_s, playlist_.item_at(0)->EffectiveMetadata().title());
  }

}

// After the last song was removed while it was playing, there is still no next song after shuffling.
TEST_F(PlaylistTest, ShuffleAfterRemovingLastPlayingSongHasNoNextSong) {

  PlaylistItemPtrList items;
  for (int i = 0; i < 20; ++i) {
    items << MakeMockItemP(u"Item "_s + QString::number(i));
  }
  playlist_.InsertItems(items);
  playlist_.set_current_row(19);
  playlist_.removeRow(19);
  ASSERT_EQ(-1, playlist_.current_row());
  ASSERT_EQ(-1, playlist_.next_row());

  for (int shuffle = 0; shuffle < 5; ++shuffle) {
    playlist_.Shuffle();
    EXPECT_EQ(-1, playlist_.next_row());
    EXPECT_EQ(u"Item 18"_s, playlist_.item_at(18)->EffectiveMetadata().title());
  }

}

TEST_F(PlaylistTest, ShuffleThenNext) {

  // Add 100 items
  PlaylistItemPtrList items;
  items.reserve(100);
  for (int i = 0; i < 100; ++i)
    items << MakeMockItemP(u"Item "_s + QString::number(i));
  playlist_.InsertItems(items);

  playlist_.set_current_row(0);

  // Shuffle until the current index is not at the end
  Q_FOREVER {
    playlist_.Shuffle();
    if (playlist_.current_row() != items.count() - 1)
      break;
  }

  int index = playlist_.current_row();
  EXPECT_EQ(u"Item 0"_s, playlist_.current_item()->EffectiveMetadata().title());
  EXPECT_EQ(u"Item 0"_s, playlist_.data(playlist_.index(index, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(index, playlist_.last_played_row());
  // EXPECT_EQ(index + 1, playlist_.next_row());

  // Shuffle until the current index *is* at the end
  // forever {
  // playlist_.Shuffle();
  // if (playlist_.current_row() == items.count()-1)
  // break;
  // }

  index = playlist_.current_row();
  EXPECT_EQ(u"Item 0"_s, playlist_.current_item()->EffectiveMetadata().title());
  EXPECT_EQ(u"Item 0"_s, playlist_.data(playlist_.index(index, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(index, playlist_.last_played_row());
  // EXPECT_EQ(-1, playlist_.next_row());
  // EXPECT_EQ(index-1, playlist_.previous_row());

}

TEST_F(PlaylistTest, CollectionIdMapSingle) {

  Song song(Song::Source::Collection);
  song.Init(u"title"_s, u"artist"_s, u"album"_s, 123);
  song.set_id(1);

  PlaylistItemPtr item(std::make_shared<CollectionPlaylistItem>(song));
  playlist_.InsertItems(PlaylistItemPtrList() << item);

  EXPECT_EQ(0, playlist_.collection_items(Song::Source::Collection, -1).count());
  EXPECT_EQ(0, playlist_.collection_items(Song::Source::Collection, 0).count());
  EXPECT_EQ(0, playlist_.collection_items(Song::Source::Collection, 2).count());
  ASSERT_EQ(1, playlist_.collection_items(Song::Source::Collection, 1).count());
  EXPECT_EQ(song.title(), playlist_.collection_items(Song::Source::Collection, 1)[0]->EffectiveMetadata().title());  // clazy:exclude=detaching-temporary

  playlist_.Clear();

  EXPECT_EQ(0, playlist_.collection_items(Song::Source::Collection, 1).count());

}

TEST_F(PlaylistTest, CollectionIdMapInvalid) {

  Song invalid;
  invalid.Init(u"title"_s, u"artist"_s, u"album"_s, 123);
  ASSERT_EQ(-1, invalid.id());

  PlaylistItemPtr item(std::make_shared<CollectionPlaylistItem>(invalid));
  playlist_.InsertItems(PlaylistItemPtrList() << item);

  EXPECT_EQ(0, playlist_.collection_items(Song::Source::Collection, -1).count());
  EXPECT_EQ(0, playlist_.collection_items(Song::Source::Collection, 0).count());
  EXPECT_EQ(0, playlist_.collection_items(Song::Source::Collection, 1).count());
  EXPECT_EQ(0, playlist_.collection_items(Song::Source::Collection, 2).count());

}

TEST_F(PlaylistTest, CollectionIdMapMulti) {

  Song one(Song::Source::Collection);
  one.Init(u"title"_s, u"artist"_s, u"album"_s, 123);
  one.set_id(1);

  Song two(Song::Source::Collection);
  two.Init(u"title 2"_s, u"artist 2"_s, u"album 2"_s, 123);
  two.set_id(2);

  PlaylistItemPtr item_one(std::make_shared<CollectionPlaylistItem>(one));
  PlaylistItemPtr item_two(std::make_shared<CollectionPlaylistItem>(two));
  PlaylistItemPtr item_three(std::make_shared<CollectionPlaylistItem>(one));
  playlist_.InsertItems(PlaylistItemPtrList() << item_one << item_two << item_three);

  EXPECT_EQ(2, playlist_.collection_items(Song::Source::Collection, 1).count());
  EXPECT_EQ(1, playlist_.collection_items(Song::Source::Collection, 2).count());

  playlist_.removeRow(1); // item_two
  EXPECT_EQ(2, playlist_.collection_items(Song::Source::Collection, 1).count());
  EXPECT_EQ(0, playlist_.collection_items(Song::Source::Collection, 2).count());

  playlist_.removeRow(1); // item_three
  EXPECT_EQ(1, playlist_.collection_items(Song::Source::Collection, 1).count());
  EXPECT_EQ(0, playlist_.collection_items(Song::Source::Collection, 2).count());

  playlist_.removeRow(0); // item_one
  EXPECT_EQ(0, playlist_.collection_items(Song::Source::Collection, 1).count());
  EXPECT_EQ(0, playlist_.collection_items(Song::Source::Collection, 2).count());

}


TEST_F(PlaylistTest, PreviousRowIsNonMutating) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  playlist_.set_current_row(0);
  playlist_.set_current_row(1);
  playlist_.set_current_row(2);

  // previous_row() should return the same row each time without consuming history
  EXPECT_EQ(1, playlist_.previous_row());
  EXPECT_EQ(1, playlist_.previous_row());
  EXPECT_EQ(1, playlist_.previous_row());

}

TEST_F(PlaylistTest, TakePreviousRowConsumesHistory) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  playlist_.set_current_row(0);
  playlist_.set_current_row(1);
  playlist_.set_current_row(2);

  // take_previous_row() should return the same row as previous_row() before consuming
  const int previous_row = playlist_.previous_row();
  const int take_previous_row = playlist_.take_previous_row(false);
  EXPECT_EQ(previous_row, take_previous_row);

  // After consuming row 1, previous_row() and take_previous_row() should now see row 0 as the previous
  EXPECT_EQ(0, playlist_.previous_row());
  EXPECT_EQ(0, playlist_.take_previous_row(false));

  // History is now empty; should fall back to sequence-based previous (row 1, the item before row 2)
  EXPECT_EQ(1, playlist_.take_previous_row(false));

  // Verify fallback is stable: repeated calls without new history still return the sequence-based previous
  EXPECT_EQ(1, playlist_.take_previous_row(false));

}

// Regression test for a race between two consecutive inline edits to the same playlist item: if the first edit's write-then-reread round trip completes after the second edit's, it must not clobber the second (newer) edit with its own stale result.
TEST_F(PlaylistTest, StaleReloadCompletionDoesNotClobberNewerEdit) {

  Song song;
  song.Init(u"Title"_s, u"OriginalArtist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(u"/tmp/does-not-need-to-exist.mp3"_s));

  PlaylistItemPtr item = std::make_shared<SongPlaylistItem>(song, false);
  playlist_.InsertItems(PlaylistItemPtrList() << item, -1);
  const QPersistentModelIndex idx(playlist_.index(0, static_cast<int>(Playlist::Column::Artist)));

  ASSERT_EQ(u"OriginalArtist"_s, item->OriginalMetadata().artist());

  // Simulate the user making two consecutive edits to the same cell before the first edit's async write-then-reread round trip (see Playlist::setData()) has completed: each edit bumps the item's save generation, exactly as setData() does.
  const quint64 generation_edit_one = item->BumpSaveGeneration();
  const quint64 generation_edit_two = item->BumpSaveGeneration();
  ASSERT_NE(generation_edit_one, generation_edit_two);

  Song metadata_edit_one = item->OriginalMetadata();
  metadata_edit_one.set_artist(u"EditOneArtist"_s);

  Song metadata_edit_two = item->OriginalMetadata();
  metadata_edit_two.set_artist(u"EditTwoArtist"_s);

  // The second (newer) edit's reload completes first.
  CallReloadItemComplete(idx, item, metadata_edit_two, generation_edit_two);
  EXPECT_EQ(u"EditTwoArtist"_s, item->OriginalMetadata().artist());

  // The first edit's reload, started earlier but slower, completes afterwards. Its captured generation no longer matches the item's current generation, so this stale completion must be discarded rather than clobbering the newer edit.
  CallReloadItemComplete(idx, item, metadata_edit_one, generation_edit_one);
  EXPECT_EQ(u"EditTwoArtist"_s, item->OriginalMetadata().artist());

}

TEST_F(PlaylistTest, StalePlainReloadCompletionDoesNotClobberInFlightEdit) {

  Song song;
  song.Init(u"Title"_s, u"OriginalArtist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(u"/tmp/does-not-need-to-exist.mp3"_s));

  PlaylistItemPtr item = std::make_shared<SongPlaylistItem>(song, false);
  playlist_.InsertItems(PlaylistItemPtrList() << item, -1);
  const QPersistentModelIndex idx(playlist_.index(0, static_cast<int>(Playlist::Column::Artist)));

  ASSERT_EQ(u"OriginalArtist"_s, item->OriginalMetadata().artist());

  // Simulate a plain reload (e.g. ReloadItems()/RescanSongs()) starting - it snapshots the item's generation at kick-off, exactly as Playlist::ReloadItem() does for a non-save-triggered reload.
  const quint64 generation_at_reload_start = item->save_generation();

  // Before that reload completes, the user edits the same cell, which bumps the item's save generation, exactly as setData() does.
  item->BumpSaveGeneration();
  Song edited_metadata = item->OriginalMetadata();
  edited_metadata.set_artist(u"EditedArtist"_s);
  playlist_.UpdateItemMetadata(0, item, edited_metadata, false);
  ASSERT_EQ(u"EditedArtist"_s, item->OriginalMetadata().artist());

  // The plain reload, started before the edit, now completes with its stale, pre-edit generation. It must not clobber the newer edit just because it wasn't itself a save-triggered reload.
  Song stale_reloaded_metadata = song;
  stale_reloaded_metadata.set_artist(u"ReloadedOriginalArtist"_s);
  CallReloadItemComplete(idx, item, stale_reloaded_metadata, generation_at_reload_start);
  EXPECT_EQ(u"EditedArtist"_s, item->OriginalMetadata().artist());

}

// Regression test: if the tag write itself fails and the subsequent reload also can't read the file (here because it doesn't exist), the optimistic value shown by setData() must fall back to the pre-edit value instead of being left displayed (and later persisted) despite never having been written.
TEST_F(PlaylistTest, FailedSaveAndFailedReloadFallsBackToPreEditMetadata) {

  Song song;
  song.Init(u"Title"_s, u"OriginalArtist"_s, u"Album"_s, 123);
  QTemporaryFile missing_file;
  ASSERT_TRUE(missing_file.open());
  const QString missing_path = missing_file.fileName();
  missing_file.close();
  ASSERT_TRUE(missing_file.remove());
  song.set_url(QUrl::fromLocalFile(missing_path));
  PlaylistItemPtr item = std::make_shared<SongPlaylistItem>(song, false);
  playlist_.InsertItems(PlaylistItemPtrList() << item, -1);
  const QPersistentModelIndex idx(playlist_.index(0, static_cast<int>(Playlist::Column::Artist)));

  const Song pre_edit_metadata = item->OriginalMetadata();

  // Simulate setData()'s optimistic update: bump the save generation and apply the edited value immediately, exactly as setData() does before the async write starts.
  const quint64 save_generation = item->BumpSaveGeneration();
  Song edited_metadata = pre_edit_metadata;
  edited_metadata.set_artist(u"EditedArtist"_s);
  playlist_.UpdateItemMetadata(0, item, edited_metadata, false);
  ASSERT_EQ(u"EditedArtist"_s, item->OriginalMetadata().artist());

  // The write fails, and since the file doesn't exist, the reload SaveItemComplete() triggers to resync with disk will fail too.
  TaggerReplyPtr reply(new TaggerReply(song.url().toLocalFile()));
  reply->set_result(TaggerResult(TaggerResult::ErrorCode::FileSaveError));

  CallSaveItemComplete(reply, idx, item, save_generation, pre_edit_metadata);
  ASSERT_TRUE(WaitFor([&item]() { return item->OriginalMetadata().artist() != u"EditedArtist"_s; }));

  // With no genuine disk state to fall back on, the pre-edit value is the best available: the optimistic edit must not be left displayed (and persisted) despite never having been written to disk.
  EXPECT_EQ(u"OriginalArtist"_s, item->OriginalMetadata().artist());

}

// Regression test: for consecutive edits to the same item, the metadata restored after a failed write must reflect the actual on-disk state, not just whatever the previous (possibly also-unwritten) optimistic edit happened to leave in place.
TEST_F(PlaylistTest, FailedSaveReloadsActualDiskStateRatherThanStalePreEditChain) {

  TemporaryResource resource(u":/audio/strawberry.mp3"_s);

  // Establish a known baseline actually on disk.
  Song baseline;
  baseline.Init(u"Title"_s, u"RealDiskArtist"_s, u"Album"_s, 123);
  baseline.set_url(QUrl::fromLocalFile(resource.fileName()));
  {
    TaggerReplyPtr write_reply = tagger_client_->WriteFileAsync(resource.fileName(), baseline);
    QEventLoop loop;
    QObject::connect(&*write_reply, &TaggerReply::Finished, &loop, &QEventLoop::quit);
    loop.exec();
    ASSERT_TRUE(write_reply->success());
  }

  PlaylistItemPtr item = std::make_shared<SongPlaylistItem>(baseline, false);
  playlist_.InsertItems(PlaylistItemPtrList() << item, -1);
  const QPersistentModelIndex idx(playlist_.index(0, static_cast<int>(Playlist::Column::Artist)));

  // Edit 1: optimistically applied, its write is still (conceptually) in flight. Its generation isn't needed here since edit 1's own (still in-flight) completion is never delivered in this test.
  item->BumpSaveGeneration();
  Song metadata_edit_one = item->OriginalMetadata();
  metadata_edit_one.set_artist(u"EditOneArtist"_s);
  playlist_.UpdateItemMetadata(0, item, metadata_edit_one, false);

  // Edit 2 follows before edit 1's write completes: its pre-edit value is edit 1's optimistic (unconfirmed) artist, not what is genuinely on disk.
  const Song pre_edit_metadata_two = item->OriginalMetadata();
  ASSERT_EQ(u"EditOneArtist"_s, pre_edit_metadata_two.artist());
  const quint64 generation_edit_two = item->BumpSaveGeneration();
  Song metadata_edit_two = pre_edit_metadata_two;
  metadata_edit_two.set_artist(u"EditTwoArtist"_s);
  playlist_.UpdateItemMetadata(0, item, metadata_edit_two, false);

  // Edit 2's write fails.
  TaggerReplyPtr reply(new TaggerReply(resource.fileName()));
  reply->set_result(TaggerResult(TaggerResult::ErrorCode::FileSaveError));

  CallSaveItemComplete(reply, idx, item, generation_edit_two, pre_edit_metadata_two);
  ASSERT_TRUE(WaitFor([&item]() { return item->OriginalMetadata().artist() != u"EditTwoArtist"_s; }));

  // The item must reflect what is genuinely on disk ("RealDiskArtist"), not edit 1's stale, never-confirmed optimistic value ("EditOneArtist") that pre_edit_metadata_two happened to carry.
  EXPECT_EQ(u"RealDiskArtist"_s, item->OriginalMetadata().artist());

}

// Regression test: the reply was captured by the lambda connected to its finished signal, and the reply owns the connection, so when the read was dropped because the reads were aborted when exiting, the reply, the item and the song were never deleted.
TEST_F(PlaylistTest, ReloadItemWithAbortedReadDoesNotKeepItem) {

  TemporaryResource resource(u":/audio/strawberry.mp3"_s);

  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(resource.fileName()));
  PlaylistItemPtr item = std::make_shared<SongPlaylistItem>(song, false);
  playlist_.InsertItems(PlaylistItemPtrList() << item, -1);
  const long use_count = item.use_count();

  tagger_client_->AbortReads();
  playlist_.ReloadItems(QList<int>() << 0);

  // The dropped read's reply is deleted with deleteLater().
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QCoreApplication::processEvents();
  EXPECT_EQ(use_count, item.use_count());

}

// Regression test: clearing the sort indicator (column -1, e.g. from resetting columns to their defaults) stops the playlist from tracking itself as sorted, but must not reorder it - there's no "restore the pre-sort order" behavior.
TEST_F(PlaylistTest, ClearingSortIndicatorStopsTrackingAsSortedWithoutReordering) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"B"_s) << MakeMockItemP(u"A"_s), -1);
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  ASSERT_TRUE(IsSorted());
  ASSERT_EQ(u"A"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));
  ASSERT_EQ(u"B"_s, playlist_.data(playlist_.index(1, static_cast<int>(Playlist::Column::Title))));

  playlist_.sort(-1, Qt::AscendingOrder);
  EXPECT_FALSE(IsSorted());
  // Order is left exactly as it was (A, B), not reverted to the pre-sort B, A order.
  EXPECT_EQ(u"A"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"B"_s, playlist_.data(playlist_.index(1, static_cast<int>(Playlist::Column::Title))));

}

// Regression test for #1690: "Automatically sort playlist when inserting songs" must not act as if the playlist were sorted by the (arbitrary) default column until the user has actually chosen a sort column by clicking a header.
TEST_F(PlaylistTest, AutoSortDoesNothingUntilAColumnHasBeenSorted) {

  playlist_.set_auto_sort(true);

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"B"_s) << MakeMockItemP(u"A"_s), -1);
  // No column has been sorted yet, so auto-sort must leave the insertion order alone.
  EXPECT_EQ(u"B"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"A"_s, playlist_.data(playlist_.index(1, static_cast<int>(Playlist::Column::Title))));

  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  ASSERT_EQ(u"A"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));
  ASSERT_EQ(u"B"_s, playlist_.data(playlist_.index(1, static_cast<int>(Playlist::Column::Title))));

  // Now that the playlist has an active sort column, auto-sort should kick in and place new insertions in order.
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"AB"_s), -1);
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"A"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"AB"_s, playlist_.data(playlist_.index(1, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"B"_s, playlist_.data(playlist_.index(2, static_cast<int>(Playlist::Column::Title))));

}

// Regression test: with auto-sort, undoing an insert must remove the inserted items rather than whatever ended up at the insert rows after sorting, and redo must insert and sort them again.
// The auto-sort used to push its sort command from inside the insert command, which put the commands on the undo stack in the wrong order.
TEST_F(PlaylistTest, UndoRedoAutoSortedInsert) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"D"_s) << MakeMockItemP(u"B"_s), -1);
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  playlist_.set_auto_sort(true);

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"C"_s) << MakeMockItemP(u"A"_s), -1);
  ASSERT_EQ(4, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"A"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"B"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(u"C"_s, TitleAt(playlist_, 2));
  EXPECT_EQ(u"D"_s, TitleAt(playlist_, 3));

  // One undo step reverts both the insert and its auto-sort.
  ASSERT_TRUE(playlist_.undo_stack()->canUndo());
  playlist_.undo_stack()->undo();
  ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"B"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"D"_s, TitleAt(playlist_, 1));
  EXPECT_TRUE(IsSorted());

  ASSERT_TRUE(playlist_.undo_stack()->canRedo());
  playlist_.undo_stack()->redo();
  EXPECT_FALSE(playlist_.undo_stack()->canRedo());
  ASSERT_EQ(4, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"A"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"B"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(u"C"_s, TitleAt(playlist_, 2));
  EXPECT_EQ(u"D"_s, TitleAt(playlist_, 3));

  // Undo the insert again, then the original sort.
  playlist_.undo_stack()->undo();
  playlist_.undo_stack()->undo();
  ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"D"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"B"_s, TitleAt(playlist_, 1));
  EXPECT_FALSE(IsSorted());

}

// Regression test: when a collection item was replaced by an item of another source, the old item was looked up with the ID and source of the new song, so it was not removed from the collection items.
TEST_F(PlaylistTest, ReplacedCollectionItemIsRemovedFromCollectionItems) {

  Song song(Song::Source::Collection);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_id(1);
  song.set_url(QUrl::fromLocalFile(u"/music/song.flac"_s));
  playlist_.InsertItems(PlaylistItemPtrList() << std::make_shared<CollectionPlaylistItem>(song));
  ASSERT_EQ(1, playlist_.collection_items(Song::Source::Collection, 1).count());

  // The file is loaded again, but it's no longer in the collection.
  Song loaded_song(Song::Source::LocalFile);
  loaded_song.Init(u"Title loaded"_s, u"Artist"_s, u"Album"_s, 123);
  loaded_song.set_url(song.url());
  playlist_.UpdateItems(SongList() << loaded_song);
  ASSERT_EQ(u"Title loaded"_s, TitleAt(playlist_, 0));
  ASSERT_EQ(Song::Source::LocalFile, playlist_.item_at(0)->source());

  EXPECT_EQ(0, playlist_.collection_items(Song::Source::Collection, 1).count());

}

// Regression test: MPRIS clients were not notified when the tags of added songs were loaded, so they kept showing the filenames.
TEST_F(PlaylistTest, LoadedSongsNotifyMetadataChanged) {

  const auto make_song = [](const Song::Source source, const QString &filename, const QString &title) {
    Song song(source);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl::fromLocalFile(u"/music/"_s + filename));
    return song;
  };
  playlist_.InsertSongs(SongList() << make_song(Song::Source::LocalFile, u"1.flac"_s, u"1.flac"_s) << make_song(Song::Source::LocalFile, u"2.flac"_s, u"2.flac"_s) << make_song(Song::Source::LocalFile, u"3.flac"_s, u"3.flac"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));
  const QUuid uuid1 = playlist_.item_at(0)->uuid();
  const QUuid uuid2 = playlist_.item_at(1)->uuid();

  // The loaded metadata must be in the playlist when the signal is sent.
  QList<QUuid> uuids;
  QStringList titles;
  QObject::connect(&playlist_, &Playlist::PlaylistItemMetadataChanged, &playlist_, [this, &uuids, &titles](const int playlist_id, const QUuid &uuid) {
    Q_UNUSED(playlist_id)
    uuids << uuid;
    const PlaylistItemPtr item = playlist_.ItemByUuId(uuid);
    titles << (item ? item->EffectiveMetadata().title() : QString());
  });

  // The second song is in the collection, so its item is replaced, the third song is not loaded.
  Song collection_song = make_song(Song::Source::Collection, u"2.flac"_s, u"Title 2"_s);
  collection_song.set_id(1);
  playlist_.UpdateItems(SongList() << make_song(Song::Source::LocalFile, u"1.flac"_s, u"Title 1"_s) << collection_song);

  EXPECT_EQ(QList<QUuid>() << uuid1 << uuid2, uuids);
  EXPECT_EQ(QStringList() << u"Title 1"_s << u"Title 2"_s, titles);

}

// Regression test: when an auto-sorted insert's item is replaced after loading, redo must bring back the loaded item rather than the one stored by the sort command.
TEST_F(PlaylistTest, RedoAutoSortedInsertKeepsLoadedItem) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"D"_s) << MakeMockItemP(u"B"_s), -1);
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  playlist_.set_auto_sort(true);

  Song song;
  song.Init(u"C"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(u"/tmp/does-not-need-to-exist.mp3"_s));
  playlist_.InsertItems(PlaylistItemPtrList() << std::make_shared<SongPlaylistItem>(song), -1);
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));
  ASSERT_EQ(u"C"_s, TitleAt(playlist_, 1));

  // Replace the item, like SongLoaderInserter does when the songs have finished loading.
  Song loaded_song = song;
  loaded_song.set_title(u"C loaded"_s);
  playlist_.UpdateItems(SongList() << loaded_song);
  ASSERT_EQ(u"C loaded"_s, TitleAt(playlist_, 1));
  const PlaylistItemPtr loaded_item = playlist_.item_at(1);

  playlist_.undo_stack()->undo();
  ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));

  playlist_.undo_stack()->redo();
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"B"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"C loaded"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(u"D"_s, TitleAt(playlist_, 2));
  EXPECT_EQ(loaded_item, playlist_.item_at(1));
  EXPECT_EQ(1, playlist_.IndexByUuId(loaded_item->uuid()));

}

// Regression test: updating items must give the songs with the same URL, like the tracks of a CUE sheet, to the items with that URL in order, leave items without a song alone, and replace the items in the sort commands.
TEST_F(PlaylistTest, UpdateItemsMatchesSongsByUrlInOrder) {

  const auto make_song = [](const QString &title, const QString &filename) {
    Song song;
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl::fromLocalFile(u"/tmp/"_s + filename));
    return song;
  };

  playlist_.InsertItems(PlaylistItemPtrList()
                        << std::make_shared<SongPlaylistItem>(make_song(u"A"_s, u"image.flac"_s))
                        << std::make_shared<SongPlaylistItem>(make_song(u"B"_s, u"other.flac"_s))
                        << std::make_shared<SongPlaylistItem>(make_song(u"C"_s, u"image.flac"_s)), -1);
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::DescendingOrder);
  ASSERT_EQ(u"C"_s, TitleAt(playlist_, 0));
  ASSERT_EQ(u"B"_s, TitleAt(playlist_, 1));
  ASSERT_EQ(u"A"_s, TitleAt(playlist_, 2));

  // The two loaded tracks of image.flac are used for the items with that URL in playlist order, other.flac has no song.
  playlist_.UpdateItems(SongList() << make_song(u"Track 1"_s, u"image.flac"_s) << make_song(u"Track 2"_s, u"image.flac"_s));
  EXPECT_EQ(u"Track 1"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"B"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(u"Track 2"_s, TitleAt(playlist_, 2));

  // Undoing and redoing the sort keeps the loaded items.
  playlist_.undo_stack()->undo();
  EXPECT_EQ(u"Track 2"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"B"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(u"Track 1"_s, TitleAt(playlist_, 2));
  playlist_.undo_stack()->redo();
  EXPECT_EQ(u"Track 1"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"Track 2"_s, TitleAt(playlist_, 2));

  // Undoing and redoing the insert keeps each loaded item too, also for the items sharing a URL.
  playlist_.undo_stack()->undo();
  playlist_.undo_stack()->undo();
  ASSERT_EQ(0, playlist_.rowCount(QModelIndex()));
  playlist_.undo_stack()->redo();
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"Track 2"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"B"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(u"Track 1"_s, TitleAt(playlist_, 2));

}

// Regression test: when adding songs was undone while they were loading, redoing it added them without the loaded metadata.
TEST_F(PlaylistTest, RedoInsertUndoneWhileLoadingAddsLoadedItems) {

  // With auto sort the insert is a child of the undo step.
  for (const bool auto_sort : {false, true}) {
    SCOPED_TRACE(auto_sort);
    playlist_.Clear();
    playlist_.undo_stack()->clear();
    playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s), -1);
    playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
    playlist_.set_auto_sort(auto_sort);

    Song song;
    song.Init(u"B"_s, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl::fromLocalFile(u"/tmp/does-not-need-to-exist.mp3"_s));
    playlist_.InsertItems(PlaylistItemPtrList() << std::make_shared<SongPlaylistItem>(song), -1);
    ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));
    playlist_.undo_stack()->undo();
    ASSERT_EQ(1, playlist_.rowCount(QModelIndex()));

    // The song has finished loading, the playlist is not changed.
    Song loaded_song = song;
    loaded_song.set_title(u"B loaded"_s);
    playlist_.UpdateItems(SongList() << loaded_song);
    ASSERT_EQ(1, playlist_.rowCount(QModelIndex()));
    EXPECT_EQ(u"A"_s, TitleAt(playlist_, 0));

    playlist_.undo_stack()->redo();
    ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));
    EXPECT_EQ(u"B loaded"_s, TitleAt(playlist_, 1));
    EXPECT_EQ(1, playlist_.IndexByUuId(playlist_.item_at(1)->uuid()));
  }

}

// Regression test: when a song was removed while it was loading, undoing the removal added it without the loaded metadata.
TEST_F(PlaylistTest, UndoRemovalWhileLoadingAddsLoadedItem) {

  const auto make_song = [](const QString &title) {
    Song song;
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl::fromLocalFile(u"/tmp/"_s + title.left(1) + u".mp3"_s));
    return song;
  };

  playlist_.InsertItems(PlaylistItemPtrList() << std::make_shared<SongPlaylistItem>(make_song(u"A"_s)) << std::make_shared<SongPlaylistItem>(make_song(u"B"_s)) << std::make_shared<SongPlaylistItem>(make_song(u"C"_s)), -1);
  ASSERT_TRUE(playlist_.removeRows(1, 1));
  ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));

  playlist_.UpdateItems(SongList() << make_song(u"A loaded"_s) << make_song(u"B loaded"_s) << make_song(u"C loaded"_s));
  ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"A loaded"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"C loaded"_s, TitleAt(playlist_, 1));

  playlist_.undo_stack()->undo();
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"A loaded"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"B loaded"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(u"C loaded"_s, TitleAt(playlist_, 2));
  const PlaylistItemPtr loaded_item = playlist_.item_at(1);

  // Undoing and redoing the insert adds the same loaded item.
  playlist_.undo_stack()->undo();
  ASSERT_EQ(0, playlist_.rowCount(QModelIndex()));
  playlist_.undo_stack()->redo();
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(loaded_item, playlist_.item_at(1));

}

// Regression test: songs without a title are shown with their filename, but were sorted as if the title was empty, before all the other songs and not in order.
TEST_F(PlaylistTest, SortByTitleUsesShownTitle) {

  const auto make_item = [](const QString &title, const QString &titlesort, const QString &filename) {
    Song song;
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_titlesort(titlesort);
    song.set_url(QUrl::fromLocalFile(u"/tmp/"_s + filename));
    song.set_basefilename(filename);
    return std::make_shared<SongPlaylistItem>(song);
  };

  // The title sort tag is still used before the title.
  const PlaylistItemPtr item_a = make_item(u"A"_s, QString(), u"z.mp3"_s);
  const PlaylistItemPtr item_b = make_item(QString(), QString(), u"b.mp3"_s);
  const PlaylistItemPtr item_c = make_item(u"The C"_s, u"C, The"_s, u"y.mp3"_s);
  const PlaylistItemPtr item_d = make_item(QString(), QString(), u"d.mp3"_s);
  const PlaylistItemPtr item_e = make_item(u"E"_s, QString(), u"x.mp3"_s);
  playlist_.InsertItems(PlaylistItemPtrList() << item_e << item_d << item_c << item_b << item_a, -1);

  const auto items = [this]() {
    PlaylistItemPtrList ret;
    for (int row = 0; row < playlist_.rowCount(QModelIndex()); ++row) ret << playlist_.item_at(row);
    return ret;
  };

  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  EXPECT_EQ(PlaylistItemPtrList() << item_a << item_b << item_c << item_d << item_e, items());
  EXPECT_TRUE(TitleAt(playlist_, 1).startsWith(u"b"_s));

  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::DescendingOrder);
  EXPECT_EQ(PlaylistItemPtrList() << item_e << item_d << item_c << item_b << item_a, items());

}

// Returns the titles of the playlist, to compare the order.
QStringList PlaylistTitles(const Playlist &playlist) {
  QStringList titles;
  for (int row = 0; row < playlist.rowCount(QModelIndex()); ++row) {
    titles << playlist.data(playlist.index(row, static_cast<int>(Playlist::Column::Title))).toString();
  }
  return titles;
}

// Regression test: the filename was sorted case-sensitively, unlike the other text columns, so "b.mp3" was sorted after "C.mp3".
TEST_F(PlaylistTest, SortByFilenameIgnoresCase) {

  PlaylistItemPtrList items;
  for (const QString &filename : {u"C.mp3"_s, u"b.mp3"_s, u"A.mp3"_s}) {
    Song song(Song::Source::LocalFile);
    song.Init(filename, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl::fromLocalFile(u"/music/"_s + filename));
    song.set_basefilename(filename);
    items << PlaylistItem::NewFromSong(song);
  }
  playlist_.InsertItems(items);

  playlist_.sort(static_cast<int>(Playlist::Column::BaseFilename), Qt::AscendingOrder);
  EXPECT_EQ(QStringList() << u"A.mp3"_s << u"b.mp3"_s << u"C.mp3"_s, PlaylistTitles(playlist_));

  playlist_.sort(static_cast<int>(Playlist::Column::BaseFilename), Qt::DescendingOrder);
  EXPECT_EQ(QStringList() << u"C.mp3"_s << u"b.mp3"_s << u"A.mp3"_s, PlaylistTitles(playlist_));

}

// Regression test: the file type was sorted by the value of the enum, not by the name shown.
TEST_F(PlaylistTest, SortByFiletypeUsesShownName) {

  PlaylistItemPtrList items;
  for (const Song::FileType filetype : {Song::FileType::WAV, Song::FileType::FLAC, Song::FileType::MPEG, Song::FileType::AIFF}) {
    Song song(Song::Source::LocalFile);
    song.Init(Song::TextForFiletype(filetype), u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"file:///music/song"_s));
    song.set_filetype(filetype);
    items << PlaylistItem::NewFromSong(song);
  }
  playlist_.InsertItems(items);

  playlist_.sort(static_cast<int>(Playlist::Column::Filetype), Qt::AscendingOrder);
  EXPECT_EQ(QStringList() << u"AIFF"_s << u"FLAC"_s << u"MPEG"_s << u"Wav"_s, PlaylistTitles(playlist_));

}

// Regression test: the source was sorted by the value of the enum, not by its name.
TEST_F(PlaylistTest, SortBySourceUsesName) {

  PlaylistItemPtrList items;
  for (const Song::Source source : {Song::Source::LocalFile, Song::Source::Stream, Song::Source::SomaFM, Song::Source::RadioParadise}) {
    Song song(source);
    song.Init(Song::DescriptionForSource(source), u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"http://example.com/song"_s));
    items << PlaylistItem::NewFromSong(song);
  }
  playlist_.InsertItems(items);

  playlist_.sort(static_cast<int>(Playlist::Column::Source), Qt::AscendingOrder);
  EXPECT_EQ(QStringList() << u"File"_s << u"Radio Paradise"_s << u"SomaFM"_s << u"Stream"_s, PlaylistTitles(playlist_));

}

// Regression test: an auto-sorted insert too large for the undo stack must still be sorted, and must leave the undo stack empty.
TEST_F(PlaylistTest, LargeAutoSortedInsertIsSortedAndClearsUndoStack) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"B"_s) << MakeMockItemP(u"A"_s), -1);
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  playlist_.set_auto_sort(true);

  // Insert in descending order, so the result is only in order if it was sorted.
  PlaylistItemPtrList items;
  const int count = Playlist::kUndoItemLimit + 1;
  for (int i = count - 1; i >= 0; --i) {
    items << MakeMockItemP(u"T%1"_s.arg(i, 4, 10, QLatin1Char('0')));
  }
  playlist_.InsertItems(items, -1);

  ASSERT_EQ(count + 2, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"A"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"B"_s, TitleAt(playlist_, 1));
  for (int i = 0; i < count; ++i) {
    EXPECT_EQ(u"T%1"_s.arg(i, 4, 10, QLatin1Char('0')), TitleAt(playlist_, i + 2));
  }
  EXPECT_EQ(0, playlist_.undo_stack()->count());

}

// Regression test: with auto-sort, undoing a removal must put the item back at its row without pushing a sort command onto the undo stack, and redo must remove the same item again.
TEST_F(PlaylistTest, UndoRedoRemoveWithAutoSort) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"C"_s) << MakeMockItemP(u"A"_s) << MakeMockItemP(u"B"_s), -1);
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  playlist_.set_auto_sort(true);
  const int undo_count = playlist_.undo_stack()->count();

  ASSERT_TRUE(playlist_.removeRows(1, 1, QModelIndex()));
  ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"A"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"C"_s, TitleAt(playlist_, 1));

  playlist_.undo_stack()->undo();
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"A"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"B"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(u"C"_s, TitleAt(playlist_, 2));
  EXPECT_EQ(undo_count + 1, playlist_.undo_stack()->count());

  playlist_.undo_stack()->redo();
  EXPECT_FALSE(playlist_.undo_stack()->canRedo());
  ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"A"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"C"_s, TitleAt(playlist_, 1));

}

// Regression test: undoing a column sort must also revert the playlist's own idea of what's sorted (is_sorted_/sort_column_/sort_order_), and announce it via SortStateChanged, so the header's sort indicator can be kept in sync rather than being left showing a sort that's since been undone.
TEST_F(PlaylistTest, UndoingASortAlsoRevertsSortState) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"B"_s) << MakeMockItemP(u"A"_s), -1);

  bool signal_emitted = false;
  bool signal_is_sorted = true;
  Playlist::Column signal_column = Playlist::Column::Artist;
  Qt::SortOrder signal_sort_order = Qt::DescendingOrder;
  QObject::connect(&playlist_, &Playlist::SortStateChanged, [&](const bool is_sorted, const Playlist::Column column, const Qt::SortOrder sort_order) {
    signal_emitted = true;
    signal_is_sorted = is_sorted;
    signal_column = column;
    signal_sort_order = sort_order;
  });

  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  ASSERT_TRUE(IsSorted());
  ASSERT_EQ(Playlist::Column::Title, SortColumn());
  ASSERT_EQ(Qt::AscendingOrder, SortOrder());
  ASSERT_EQ(u"A"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));
  ASSERT_EQ(u"B"_s, playlist_.data(playlist_.index(1, static_cast<int>(Playlist::Column::Title))));

  // Undo: back to unsorted, with the pre-sort B, A order restored.
  playlist_.undo_stack()->undo();

  EXPECT_TRUE(signal_emitted);
  EXPECT_FALSE(signal_is_sorted);
  EXPECT_FALSE(IsSorted());
  EXPECT_EQ(u"B"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"A"_s, playlist_.data(playlist_.index(1, static_cast<int>(Playlist::Column::Title))));

  // Redo: sorted state (and order) comes back too, not just the item order.
  signal_emitted = false;
  playlist_.undo_stack()->redo();

  EXPECT_TRUE(signal_emitted);
  EXPECT_TRUE(signal_is_sorted);
  EXPECT_EQ(Playlist::Column::Title, signal_column);
  EXPECT_EQ(Qt::AscendingOrder, signal_sort_order);
  EXPECT_TRUE(IsSorted());
  EXPECT_EQ(Playlist::Column::Title, SortColumn());
  EXPECT_EQ(Qt::AscendingOrder, SortOrder());
  EXPECT_EQ(u"A"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"B"_s, playlist_.data(playlist_.index(1, static_cast<int>(Playlist::Column::Title))));

}

// Regression test: the playlist was still marked as sorted after it was shuffled, so sorting by the same column did nothing in the header menu, and auto-sort undid the shuffle when songs were added.
TEST_F(PlaylistTest, ShuffleClearsSortState) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"B"_s) << MakeMockItemP(u"D"_s) << MakeMockItemP(u"C"_s));
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::DescendingOrder);
  playlist_.set_auto_sort(true);
  const QStringList sorted_titles = QStringList() << u"D"_s << u"C"_s << u"B"_s;
  ASSERT_EQ(sorted_titles, PlaylistTitles(playlist_));

  // The header shows the sort state from the signal.
  QList<bool> sort_states;
  QObject::connect(&playlist_, &Playlist::SortStateChanged, &playlist_, [&sort_states](const bool is_sorted, const Playlist::Column column, const Qt::SortOrder sort_order) {
    EXPECT_EQ(Playlist::Column::Title, column);
    EXPECT_EQ(Qt::DescendingOrder, sort_order);
    sort_states << is_sorted;
  });

  playlist_.Shuffle();
  const QStringList shuffled_titles = PlaylistTitles(playlist_);
  EXPECT_FALSE(IsSorted());

  playlist_.undo_stack()->undo();
  EXPECT_TRUE(IsSorted());
  EXPECT_EQ(sorted_titles, PlaylistTitles(playlist_));

  playlist_.undo_stack()->redo();
  EXPECT_FALSE(IsSorted());
  EXPECT_EQ(shuffled_titles, PlaylistTitles(playlist_));
  EXPECT_EQ(QList<bool>() << false << true << false, sort_states);

  // The added song is not sorted.
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"E"_s));
  EXPECT_EQ(QStringList(shuffled_titles) << u"E"_s, PlaylistTitles(playlist_));

}

// Regression test: the playlist was still marked as sorted after songs were moved, so auto-sort moved them back when songs were added.
TEST_F(PlaylistTest, MovingRowsClearsSortState) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"B"_s) << MakeMockItemP(u"D"_s) << MakeMockItemP(u"C"_s));
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  playlist_.set_auto_sort(true);
  const QStringList sorted_titles = QStringList() << u"B"_s << u"C"_s << u"D"_s;
  ASSERT_EQ(sorted_titles, PlaylistTitles(playlist_));

  // It's still sorted when the songs are dropped where they already are.
  MoveRows(QList<int>() << 1, 1);
  MoveRows(QList<int>() << 0 << 1, 2);
  MoveRows(QList<int>() << 2, -1);
  EXPECT_EQ(sorted_titles, PlaylistTitles(playlist_));
  EXPECT_TRUE(IsSorted());

  MoveRows(QList<int>() << 2, 0);
  const QStringList moved_titles = QStringList() << u"D"_s << u"B"_s << u"C"_s;
  EXPECT_EQ(moved_titles, PlaylistTitles(playlist_));
  EXPECT_FALSE(IsSorted());

  playlist_.undo_stack()->undo();
  EXPECT_EQ(sorted_titles, PlaylistTitles(playlist_));
  EXPECT_TRUE(IsSorted());
  EXPECT_EQ(Playlist::Column::Title, SortColumn());
  EXPECT_EQ(Qt::AscendingOrder, SortOrder());

  playlist_.undo_stack()->redo();
  EXPECT_EQ(moved_titles, PlaylistTitles(playlist_));
  EXPECT_FALSE(IsSorted());

  // The added song is not sorted.
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s));
  EXPECT_EQ(QStringList(moved_titles) << u"A"_s, PlaylistTitles(playlist_));

  // Songs which are not next to each other are moved together.
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  ASSERT_TRUE(IsSorted());
  MoveRows(QList<int>() << 0 << 2, 1);
  EXPECT_EQ(QStringList() << u"A"_s << u"C"_s << u"B"_s << u"D"_s, PlaylistTitles(playlist_));
  EXPECT_FALSE(IsSorted());

}

// Regression test: moving non-contiguous rows to another playlist must remove exactly those rows from the source playlist.
// The rows used to be removed in ascending order, so every removal shifted the rows after it and the wrong items were removed.
TEST_F(PlaylistTest, MoveNonContiguousRowsToAnotherPlaylist) {

  Playlist source_playlist(nullptr, nullptr, nullptr, nullptr, tagger_client_, 2);
  source_playlist.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s) << MakeMockItemP(u"Four"_s) << MakeMockItemP(u"Five"_s));
  ASSERT_EQ(5, source_playlist.rowCount(QModelIndex()));

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Destination"_s));
  ASSERT_EQ(1, playlist_.rowCount(QModelIndex()));

  // Move "One", "Three" and "Five", including the last row, to the end of the destination playlist.
  const QModelIndexList source_indexes = QModelIndexList() << source_playlist.index(0, 0) << source_playlist.index(2, 0) << source_playlist.index(4, 0);
  ScopedPtr<QMimeData> mimedata(source_playlist.mimeData(source_indexes));
  ASSERT_TRUE(mimedata);
  ASSERT_TRUE(playlist_.dropMimeData(mimedata.get(), Qt::MoveAction, -1, 0, QModelIndex()));

  ASSERT_EQ(4, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"Destination"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"One"_s, playlist_.data(playlist_.index(1, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"Three"_s, playlist_.data(playlist_.index(2, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"Five"_s, playlist_.data(playlist_.index(3, static_cast<int>(Playlist::Column::Title))));

  ASSERT_EQ(2, source_playlist.rowCount(QModelIndex()));
  EXPECT_EQ(u"Two"_s, source_playlist.data(source_playlist.index(0, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"Four"_s, source_playlist.data(source_playlist.index(1, static_cast<int>(Playlist::Column::Title))));

  // Undoing the removal in the source playlist puts the items back at their original rows.
  source_playlist.undo_stack()->undo();
  ASSERT_EQ(5, source_playlist.rowCount(QModelIndex()));
  EXPECT_EQ(u"One"_s, source_playlist.data(source_playlist.index(0, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"Two"_s, source_playlist.data(source_playlist.index(1, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"Three"_s, source_playlist.data(source_playlist.index(2, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"Four"_s, source_playlist.data(source_playlist.index(3, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"Five"_s, source_playlist.data(source_playlist.index(4, static_cast<int>(Playlist::Column::Title))));

}

// Moving rows to another playlist removes them from the source playlist at once, instead of one row at a time, and the removal can be undone also when there are more rows than the undo limit.
TEST_F(PlaylistTest, MoveManyRowsToAnotherPlaylistRemovesThemAtOnce) {

  const int moved_count = Playlist::kUndoItemLimit + 10;
  Playlist source_playlist(nullptr, nullptr, nullptr, nullptr, tagger_client_, 2);
  PlaylistItemPtrList items;
  for (int i = 0; i < moved_count * 2; ++i) {
    items << MakeMockItemP(QString::number(i));
  }
  source_playlist.InsertItems(items);
  source_playlist.undo_stack()->clear();

  // Move every other row.
  QModelIndexList source_indexes;
  for (int row = 0; row < items.count(); row += 2) source_indexes << source_playlist.index(row, 0);
  ScopedPtr<QMimeData> mimedata(source_playlist.mimeData(source_indexes));
  ASSERT_TRUE(mimedata);

  QSignalSpy playlist_changed_spy(&source_playlist, &Playlist::PlaylistChanged);
  ASSERT_TRUE(playlist_.dropMimeData(mimedata.get(), Qt::MoveAction, -1, 0, QModelIndex()));
  EXPECT_EQ(1, playlist_changed_spy.count());
  ASSERT_EQ(moved_count, playlist_.rowCount(QModelIndex()));
  ASSERT_EQ(moved_count, source_playlist.rowCount(QModelIndex()));
  for (int row = 0; row < moved_count; ++row) {
    EXPECT_EQ(QString::number(row * 2), TitleAt(playlist_, row));
    EXPECT_EQ(items[row * 2 + 1], source_playlist.item_at(row));
  }

  EXPECT_EQ(1, source_playlist.undo_stack()->count());
  ASSERT_TRUE(source_playlist.undo_stack()->canUndo());
  source_playlist.undo_stack()->undo();
  EXPECT_EQ(2, playlist_changed_spy.count());
  ASSERT_EQ(items.count(), source_playlist.rowCount(QModelIndex()));
  for (int row = 0; row < items.count(); ++row) {
    EXPECT_EQ(items[row], source_playlist.item_at(row));
  }

}

// Regression test: the cells of the original year and the album artist were not updated when they showed another value, because the year or the compilation state changed.
TEST_F(PlaylistTest, MetadataChangeUpdatesCellsOfDerivedValues) {

  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl(u"test:song"_s));
  song.set_year(2000);
  playlist_.InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(song));
  const PlaylistItemPtr item = playlist_.item_at(0);

  QSignalSpy spy(&playlist_, &Playlist::dataChanged);
  const auto is_updated = [this, &spy](const Playlist::Column column) {
    const QModelIndex idx = playlist_.index(0, static_cast<int>(column));
    for (const QList<QVariant> &arguments : std::as_const(spy)) {
      const QModelIndex top_left = arguments[0].toModelIndex();
      const QModelIndex bottom_right = arguments[1].toModelIndex();
      if (top_left.row() <= 0 && bottom_right.row() >= 0 && top_left.column() <= idx.column() && bottom_right.column() >= idx.column()) return true;
    }
    return false;
  };

  // The year is shown as the original year when there is none.
  song.set_year(2001);
  ASSERT_TRUE(playlist_.UpdateItemMetadata(0, item, song, false));
  EXPECT_EQ(2001, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::OriginalYear))).toInt());
  EXPECT_TRUE(is_updated(Playlist::Column::Year));
  EXPECT_TRUE(is_updated(Playlist::Column::OriginalYear));

  // The album artist is not shown for a compilation without one, and a compilation filter changes.
  spy.clear();
  song.set_compilation_on(true);
  ASSERT_TRUE(playlist_.UpdateItemMetadata(0, item, song, false));
  EXPECT_TRUE(playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::AlbumArtist))).toString().isEmpty());
  EXPECT_TRUE(is_updated(Playlist::Column::AlbumArtist));

  // A compilation with an album artist shows it either way, the compilation state still changes.
  song.set_albumartist(u"Album artist"_s);
  ASSERT_TRUE(playlist_.UpdateItemMetadata(0, item, song, false));
  spy.clear();
  song.set_compilation_on(false);
  ASSERT_TRUE(playlist_.UpdateItemMetadata(0, item, song, false));
  EXPECT_TRUE(is_updated(Playlist::Column::AlbumArtist));

}

// Regression test: toggling the skip status only updated the cell of the index, but skipped tracks are struck out in all columns.
TEST_F(PlaylistTest, SkipTracksUpdatesWholeRows) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  const QModelIndex last_column_index = playlist_.index(2, Playlist::ColumnCount - 1);

  QSignalSpy spy(&playlist_, &Playlist::dataChanged);
  const QModelIndexList indexes = QModelIndexList() << playlist_.index(0, 0) << playlist_.index(2, 0);

  // Skip the tracks, then don't skip them anymore.
  for (const bool skip : {true, false}) {
    spy.clear();
    playlist_.SkipTracks(indexes);
    ASSERT_EQ(indexes.count(), spy.count());
    for (int i = 0; i < indexes.count(); ++i) {
      const int row = indexes[i].row();
      EXPECT_EQ(skip, playlist_.item_at(row)->GetShouldSkip());
      EXPECT_EQ(playlist_.index(row, 0), spy[i][0].toModelIndex());
      EXPECT_EQ(playlist_.index(row, Playlist::ColumnCount - 1), spy[i][1].toModelIndex());
    }
    EXPECT_FALSE(playlist_.item_at(1)->GetShouldSkip());
    EXPECT_EQ(skip, last_column_index.data(Qt::FontRole).value<QFont>().strikeOut());
  }

}

// Regression test: moving songs within a playlist didn't send PlaylistChanged, so MPRIS didn't update whether there is a next or previous song.
TEST_F(PlaylistTest, MoveSendsPlaylistChanged) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));

  // The last song is playing, so there is no next song.
  playlist_.set_current_row(2);
  ASSERT_EQ(-1, playlist_.next_row());

  // Drag the playing song to the top, now there is a next song.
  QSignalSpy spy(&playlist_, &Playlist::PlaylistChanged);
  ScopedPtr<QMimeData> mimedata(playlist_.mimeData(QModelIndexList() << playlist_.index(2, 0)));
  ASSERT_TRUE(mimedata);
  ASSERT_TRUE(playlist_.dropMimeData(mimedata.get(), Qt::MoveAction, 0, 0, QModelIndex()));
  ASSERT_EQ(u"Three"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));
  EXPECT_NE(-1, playlist_.next_row());
  EXPECT_GE(spy.count(), 1);

  // Undoing the move puts the playing song last again.
  spy.clear();
  playlist_.undo_stack()->undo();
  ASSERT_EQ(u"Three"_s, playlist_.data(playlist_.index(2, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(-1, playlist_.next_row());
  EXPECT_GE(spy.count(), 1);

}

// Regression test: undoing a move within a playlist must keep persistent indexes on the same items, including unmoved items that end up at one of the restored rows.
TEST_F(PlaylistTest, UndoMoveKeepsPersistentIndexesOnSameItems) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s) << MakeMockItemP(u"Four"_s) << MakeMockItemP(u"Five"_s));
  ASSERT_EQ(5, playlist_.rowCount(QModelIndex()));

  // Drag "One" and "Three" within the playlist to before "Five".
  const QModelIndexList source_indexes = QModelIndexList() << playlist_.index(0, 0) << playlist_.index(2, 0);
  ScopedPtr<QMimeData> mimedata(playlist_.mimeData(source_indexes));
  ASSERT_TRUE(mimedata);
  ASSERT_TRUE(playlist_.dropMimeData(mimedata.get(), Qt::MoveAction, 4, 0, QModelIndex()));

  const QStringList moved_titles = QStringList() << u"Two"_s << u"Four"_s << u"One"_s << u"Three"_s << u"Five"_s;
  ASSERT_EQ(5, playlist_.rowCount(QModelIndex()));
  for (int row = 0; row < moved_titles.count(); ++row) {
    EXPECT_EQ(moved_titles[row], playlist_.data(playlist_.index(row, static_cast<int>(Playlist::Column::Title))));
  }

  QList<QPersistentModelIndex> persistent_indexes;
  for (int row = 0; row < playlist_.rowCount(QModelIndex()); ++row) {
    persistent_indexes << QPersistentModelIndex(playlist_.index(row, static_cast<int>(Playlist::Column::Title)));
  }
  playlist_.set_current_row(0);

  ASSERT_TRUE(playlist_.undo_stack()->canUndo());
  playlist_.undo_stack()->undo();

  const QStringList original_titles = QStringList() << u"One"_s << u"Two"_s << u"Three"_s << u"Four"_s << u"Five"_s;
  ASSERT_EQ(5, playlist_.rowCount(QModelIndex()));
  for (int row = 0; row < original_titles.count(); ++row) {
    EXPECT_EQ(original_titles[row], playlist_.data(playlist_.index(row, static_cast<int>(Playlist::Column::Title))));
  }

  // Each persistent index still points at the item it pointed at before the undo.
  for (int i = 0; i < persistent_indexes.count(); ++i) {
    ASSERT_TRUE(persistent_indexes[i].isValid());
    EXPECT_EQ(moved_titles[i], persistent_indexes[i].data());
  }
  EXPECT_EQ(1, playlist_.current_row());
  EXPECT_EQ(u"Two"_s, playlist_.current_item()->EffectiveMetadata().title());

}

// Regression test: copying rows to another playlist must insert new items with new UUIDs, not share the source playlist's items, even when the same rows are copied twice.
TEST_F(PlaylistTest, CopyRowsToAnotherPlaylistInsertsNewItems) {

  Playlist source_playlist(nullptr, nullptr, nullptr, nullptr, tagger_client_, 2);
  source_playlist.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  ASSERT_EQ(3, source_playlist.rowCount(QModelIndex()));

  const QModelIndexList source_indexes = QModelIndexList() << source_playlist.index(0, 0) << source_playlist.index(2, 0);
  for (int i = 0; i < 2; ++i) {
    ScopedPtr<QMimeData> mimedata(source_playlist.mimeData(source_indexes));
    ASSERT_TRUE(mimedata);
    ASSERT_TRUE(playlist_.dropMimeData(mimedata.get(), Qt::CopyAction, -1, 0, QModelIndex()));
  }

  // The source playlist is left alone.
  ASSERT_EQ(3, source_playlist.rowCount(QModelIndex()));

  ASSERT_EQ(4, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"One"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"Three"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(u"One"_s, TitleAt(playlist_, 2));
  EXPECT_EQ(u"Three"_s, TitleAt(playlist_, 3));

  // Every row is its own item with its own UUID, not shared with the source playlist or with another row.
  QSet<QUuid> uuids;
  for (int row = 0; row < source_playlist.rowCount(QModelIndex()); ++row) {
    uuids << source_playlist.item_at(row)->uuid();
  }
  for (int row = 0; row < playlist_.rowCount(QModelIndex()); ++row) {
    const PlaylistItemPtr item = playlist_.item_at(row);
    for (int source_row = 0; source_row < source_playlist.rowCount(QModelIndex()); ++source_row) {
      EXPECT_NE(source_playlist.item_at(source_row), item);
    }
    EXPECT_FALSE(uuids.contains(item->uuid()));
    uuids << item->uuid();
    EXPECT_EQ(row, playlist_.IndexByUuId(item->uuid()));
  }

  // Removing one copy must not affect looking up the other copy of the same row by UUID.
  const QUuid remaining_uuid = playlist_.item_at(2)->uuid();
  playlist_.removeRow(0);
  EXPECT_EQ(1, playlist_.IndexByUuId(remaining_uuid));

}

// Regression test: with auto-sort, "play now" must request the first inserted item, not whatever item was sorted into the insert position.
TEST_F(PlaylistTest, PlayNowWithAutoSortRequestsFirstInsertedItem) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"D"_s) << MakeMockItemP(u"B"_s));
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  playlist_.set_auto_sort(true);
  ASSERT_EQ(u"B"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));
  ASSERT_EQ(u"D"_s, playlist_.data(playlist_.index(1, static_cast<int>(Playlist::Column::Title))));

  int play_requested_count = 0;
  QModelIndex play_requested_index;
  QObject::connect(&playlist_, &Playlist::PlayRequested, &playlist_, [&play_requested_count, &play_requested_index](const QModelIndex idx, const Playlist::AutoScroll autoscroll) {
    Q_UNUSED(autoscroll)
    ++play_requested_count;
    play_requested_index = idx;
  });

  // "E" is appended at row 2, but auto-sort moves it to row 3 and puts "D" at row 2.
  const PlaylistItemPtr item_e = MakeMockItemP(u"E"_s);
  playlist_.InsertItems(PlaylistItemPtrList() << item_e << MakeMockItemP(u"A"_s), -1, true);

  ASSERT_EQ(4, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"A"_s, playlist_.data(playlist_.index(0, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"B"_s, playlist_.data(playlist_.index(1, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"D"_s, playlist_.data(playlist_.index(2, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(u"E"_s, playlist_.data(playlist_.index(3, static_cast<int>(Playlist::Column::Title))));

  ASSERT_EQ(1, play_requested_count);
  ASSERT_TRUE(play_requested_index.isValid());
  EXPECT_EQ(3, play_requested_index.row());
  EXPECT_EQ(item_e, playlist_.item_at(play_requested_index.row()));

}

// Regression test: with album repeat, removing the current track must still advance to the next track on the same album, using the metadata of the removed track.
TEST_F(PlaylistTest, RemoveCurrentWithRepeatAlbumAdvancesOnSameAlbum) {

  const PlaylistItemPtr item_x1 = MakeMockItemP(u"X1"_s, u"Artist"_s, u"Album X"_s);
  const PlaylistItemPtr item_y1 = MakeMockItemP(u"Y1"_s, u"Artist"_s, u"Album Y"_s);
  const PlaylistItemPtr item_x2 = MakeMockItemP(u"X2"_s, u"Artist"_s, u"Album X"_s);
  playlist_.InsertItems(PlaylistItemPtrList() << item_x1 << item_y1 << item_x2);

  playlist_.sequence()->SetRepeatMode(PlaylistSequence::RepeatMode::Album);

  playlist_.set_current_row(0);
  playlist_.removeRow(0);
  ASSERT_EQ(-1, playlist_.current_row());

  const int next_row = playlist_.next_row();
  ASSERT_NE(-1, next_row);
  EXPECT_EQ(item_x2, playlist_.item_at(next_row));

}

// Regression test: with album repeat, removing the current track must still go back to the previous track on the same album.
TEST_F(PlaylistTest, RemoveCurrentWithRepeatAlbumGoesBackOnSameAlbum) {

  const PlaylistItemPtr item_x1 = MakeMockItemP(u"X1"_s, u"Artist"_s, u"Album X"_s);
  const PlaylistItemPtr item_y1 = MakeMockItemP(u"Y1"_s, u"Artist"_s, u"Album Y"_s);
  const PlaylistItemPtr item_x2 = MakeMockItemP(u"X2"_s, u"Artist"_s, u"Album X"_s);
  const PlaylistItemPtr item_y2 = MakeMockItemP(u"Y2"_s, u"Artist"_s, u"Album Y"_s);
  const PlaylistItemPtr item_x3 = MakeMockItemP(u"X3"_s, u"Artist"_s, u"Album X"_s);
  playlist_.InsertItems(PlaylistItemPtrList() << item_x1 << item_y1 << item_x2 << item_y2 << item_x3);

  playlist_.sequence()->SetRepeatMode(PlaylistSequence::RepeatMode::Album);

  playlist_.set_current_row(4);
  playlist_.removeRow(4);
  ASSERT_EQ(-1, playlist_.current_row());

  const int previous_row = playlist_.previous_row();
  ASSERT_NE(-1, previous_row);
  EXPECT_EQ(item_x2, playlist_.item_at(previous_row));

}

// Regression test: with inside album shuffle, removing the current track must still advance to the next track on the same album in the shuffle order.
TEST_F(PlaylistTest, RemoveCurrentWithInsideAlbumShuffleAdvancesOnSameAlbum) {

  const PlaylistItemPtr item_x1 = MakeMockItemP(u"X1"_s, u"Artist"_s, u"Album X"_s);
  const PlaylistItemPtr item_y1 = MakeMockItemP(u"Y1"_s, u"Artist"_s, u"Album Y"_s);
  const PlaylistItemPtr item_x2 = MakeMockItemP(u"X2"_s, u"Artist"_s, u"Album X"_s);
  const PlaylistItemPtr item_y2 = MakeMockItemP(u"Y2"_s, u"Artist"_s, u"Album Y"_s);
  const PlaylistItemPtr item_x3 = MakeMockItemP(u"X3"_s, u"Artist"_s, u"Album X"_s);
  playlist_.InsertItems(PlaylistItemPtrList() << item_x1 << item_y1 << item_x2 << item_y2 << item_x3);

  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::InsideAlbum);
  playlist_.set_current_row(0);

  // Shuffle order Y1, X1 (current), Y2, X3, X2: after X1, the next track on album X is X3.
  SetVirtualOrder(QList<int>() << 1 << 0 << 3 << 4 << 2, 1);

  playlist_.removeRow(0);
  ASSERT_EQ(-1, playlist_.current_row());

  const int next_row = playlist_.next_row();
  ASSERT_NE(-1, next_row);
  EXPECT_EQ(item_x3, playlist_.item_at(next_row));

}

// Regression test: the metadata of a removed current track must only be used until the current row changes, not after selecting or clearing a new current row.
TEST_F(PlaylistTest, RemovedCurrentMetadataIsResetWhenCurrentRowChanges) {

  const PlaylistItemPtr item_x1 = MakeMockItemP(u"X1"_s, u"Artist"_s, u"Album X"_s);
  const PlaylistItemPtr item_y1 = MakeMockItemP(u"Y1"_s, u"Artist"_s, u"Album Y"_s);
  const PlaylistItemPtr item_x2 = MakeMockItemP(u"X2"_s, u"Artist"_s, u"Album X"_s);
  const PlaylistItemPtr item_y2 = MakeMockItemP(u"Y2"_s, u"Artist"_s, u"Album Y"_s);
  playlist_.InsertItems(PlaylistItemPtrList() << item_x1 << item_y1 << item_x2 << item_y2);

  playlist_.sequence()->SetRepeatMode(PlaylistSequence::RepeatMode::Album);

  playlist_.set_current_row(0);
  playlist_.removeRow(0);
  ASSERT_EQ(-1, playlist_.current_row());
  ASSERT_NE(-1, playlist_.next_row());
  ASSERT_EQ(item_x2, playlist_.item_at(playlist_.next_row()));

  // Selecting a new current row uses the album of that row.
  playlist_.set_current_row(playlist_.row_of(item_y1));
  const int next_row = playlist_.next_row();
  ASSERT_NE(-1, next_row);
  EXPECT_EQ(item_y2, playlist_.item_at(next_row));

  // Clearing the current row must not fall back to the album of the removed track, it continues after the last played track.
  playlist_.set_current_row(-1);
  ASSERT_NE(-1, playlist_.next_row());
  EXPECT_EQ(item_y2, playlist_.item_at(playlist_.next_row()));

}

// Regression test: with shuffle, removing the current track must keep the position in the shuffle order, so the next track is the one after the removed track.
TEST_F(PlaylistTest, RemoveCurrentWithShuffleKeepsShufflePosition) {

  PlaylistItemPtrList items;
  for (int i = 0; i < 6; ++i) {
    items << MakeMockItemP(QString::number(i));
  }
  playlist_.InsertItems(items);

  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);
  playlist_.set_current_row(5);

  // Shuffle order 3, 0, 5 (current), 1, 4, 2.
  SetVirtualOrder(QList<int>() << 3 << 0 << 5 << 1 << 4 << 2, 2);

  playlist_.removeRow(5);
  ASSERT_EQ(-1, playlist_.current_row());

  const int next_row = playlist_.next_row();
  ASSERT_NE(-1, next_row);
  EXPECT_EQ(items[1], playlist_.item_at(next_row));

}

// Regression test: with shuffle, inserting several items in the middle of the playlist must keep the played part of the shuffle order, keep the order of the rest, and add each new item once after the current track.
// The new items get random positions, so only these properties are checked, not the exact order.
TEST_F(PlaylistTest, InsertSeveralWithShuffleKeepsShuffleOrder) {

  PlaylistItemPtrList items;
  for (int i = 0; i < 6; ++i) {
    items << MakeMockItemP(QString::number(i));
  }
  playlist_.InsertItems(items);

  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);
  playlist_.set_current_row(5);

  // Shuffle order 3, 0, 5 (current), 1, 4, 2.
  SetVirtualOrder(QList<int>() << 3 << 0 << 5 << 1 << 4 << 2, 2);

  // Insert 4 items at row 2, the rows from 2 on move down by 4.
  PlaylistItemPtrList new_items;
  for (int i = 0; i < 4; ++i) {
    new_items << MakeMockItemP(u"New "_s + QString::number(i));
  }
  playlist_.InsertItems(new_items, 2);
  ASSERT_EQ(10, playlist_.rowCount(QModelIndex()));

  const QList<int> virtual_order = VirtualOrder();
  ASSERT_EQ(10, virtual_order.count());

  // The played part and the current track are kept, with the moved rows: 3, 0, 5 became 7, 0, 9.
  EXPECT_EQ((QList<int>() << 7 << 0 << 9), virtual_order.first(3));
  EXPECT_EQ(9, playlist_.current_row());
  EXPECT_EQ(items[5], playlist_.current_item());

  // After the current track, the remaining old rows 1, 4, 2 (now 1, 8, 6) keep their order, and each new row 2 to 5 appears once.
  const QList<int> rest = virtual_order.sliced(3);
  QList<int> old_rows_in_rest;
  QList<int> new_rows_in_rest;
  for (const int row : rest) {
    if (row >= 2 && row <= 5) {
      new_rows_in_rest << row;
    }
    else {
      old_rows_in_rest << row;
    }
  }
  EXPECT_EQ((QList<int>() << 1 << 8 << 6), old_rows_in_rest);
  std::sort(new_rows_in_rest.begin(), new_rows_in_rest.end());
  EXPECT_EQ((QList<int>() << 2 << 3 << 4 << 5), new_rows_in_rest);

}

// Regression test: with shuffle, removing several rows including the current track, with removed items both before and after it in the shuffle order, must keep the position in the shuffle order.
TEST_F(PlaylistTest, RemoveRowsAroundCurrentWithShuffleKeepsShufflePosition) {

  PlaylistItemPtrList items;
  for (int i = 0; i < 6; ++i) {
    items << MakeMockItemP(QString::number(i));
  }
  playlist_.InsertItems(items);

  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);
  playlist_.set_current_row(5);

  // Shuffle order 3, 0, 5 (current), 1, 4, 2.
  SetVirtualOrder(QList<int>() << 3 << 0 << 5 << 1 << 4 << 2, 2);

  // Remove rows 3, 4 and 5: row 3 is before the current track in the shuffle order, row 4 is after it.
  playlist_.removeRows(3, 3);
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));
  ASSERT_EQ(-1, playlist_.current_row());

  // The remaining shuffle order is 0, 1, 2, and the track after the removed current track is 1.
  const int next_row = playlist_.next_row();
  ASSERT_NE(-1, next_row);
  EXPECT_EQ(items[1], playlist_.item_at(next_row));

}

// Regression test: with shuffle, after removing the current track, the previous track is the one before it in the shuffle order, which the retained virtual index points at.
TEST_F(PlaylistTest, RemoveCurrentWithShufflePreviousIsPredecessor) {

  const PlaylistItemPtr item_one = MakeMockItemP(u"One"_s);
  const PlaylistItemPtr item_two = MakeMockItemP(u"Two"_s);
  playlist_.InsertItems(PlaylistItemPtrList() << item_one << item_two);

  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);
  playlist_.set_current_row(1);

  // Shuffle order One, Two (current).
  SetVirtualOrder(QList<int>() << 0 << 1, 1);

  playlist_.removeRow(1);
  ASSERT_EQ(-1, playlist_.current_row());

  const int previous_row = playlist_.previous_row();
  ASSERT_NE(-1, previous_row);
  EXPECT_EQ(item_one, playlist_.item_at(previous_row));

}

// Regression test: with album repeat, going back from the start of the list after removing the current track wraps around to the last track on the same album, without reading past the end of the list.
TEST_F(PlaylistTest, RemoveCurrentWithRepeatAlbumPreviousWrapsAround) {

  const PlaylistItemPtr item_x1 = MakeMockItemP(u"X1"_s, u"Artist"_s, u"Album X"_s);
  const PlaylistItemPtr item_y1 = MakeMockItemP(u"Y1"_s, u"Artist"_s, u"Album Y"_s);
  const PlaylistItemPtr item_x2 = MakeMockItemP(u"X2"_s, u"Artist"_s, u"Album X"_s);
  playlist_.InsertItems(PlaylistItemPtrList() << item_x1 << item_y1 << item_x2);

  playlist_.sequence()->SetRepeatMode(PlaylistSequence::RepeatMode::Album);

  playlist_.set_current_row(0);
  playlist_.removeRow(0);
  ASSERT_EQ(-1, playlist_.current_row());

  const int previous_row = playlist_.previous_row();
  ASSERT_NE(-1, previous_row);
  EXPECT_EQ(item_x2, playlist_.item_at(previous_row));

}

// Regression test: with shuffle and track repeat, removing the current track must advance to the next track in the shuffle order, not repeat the one before it.
TEST_F(PlaylistTest, RemoveCurrentWithShuffleAndRepeatTrackAdvances) {

  const PlaylistItemPtr item_a = MakeMockItemP(u"A"_s);
  const PlaylistItemPtr item_b = MakeMockItemP(u"B"_s);
  const PlaylistItemPtr item_c = MakeMockItemP(u"C"_s);
  playlist_.InsertItems(PlaylistItemPtrList() << item_a << item_b << item_c);

  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);
  playlist_.sequence()->SetRepeatMode(PlaylistSequence::RepeatMode::Track);
  playlist_.set_current_row(1);

  // Shuffle order A, B (current), C.
  SetVirtualOrder(QList<int>() << 0 << 1 << 2, 1);

  playlist_.removeRow(1);
  ASSERT_EQ(-1, playlist_.current_row());

  const int next_row = playlist_.next_row();
  ASSERT_NE(-1, next_row);
  EXPECT_EQ(item_c, playlist_.item_at(next_row));

  const int previous_row = playlist_.previous_row();
  ASSERT_NE(-1, previous_row);
  EXPECT_EQ(item_a, playlist_.item_at(previous_row));

}

// Regression test: with shuffle and track repeat, removing the current track at the end of the shuffle order must stop, not repeat the track before it.
TEST_F(PlaylistTest, RemoveLastCurrentWithShuffleAndRepeatTrackStops) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s) << MakeMockItemP(u"B"_s));

  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);
  playlist_.sequence()->SetRepeatMode(PlaylistSequence::RepeatMode::Track);
  playlist_.set_current_row(1);

  // Shuffle order A, B (current).
  SetVirtualOrder(QList<int>() << 0 << 1, 1);

  playlist_.removeRow(1);
  ASSERT_EQ(-1, playlist_.current_row());

  EXPECT_EQ(-1, playlist_.next_row());

}

// Regression test: with shuffle and playlist repeat, the next shuffle order must start after the current track, so every other track is played before any track is repeated.
// The next row used to be asked for twice when preloading, and the second call continued from the current track's random position in the new order, skipping the tracks before it.
TEST_F(PlaylistTest, ShuffleRepeatPlaylistPlaysAllTracksAfterWrapping) {

  PlaylistItemPtrList items;
  for (int i = 0; i < 5; ++i) {
    items << MakeMockItemP(QString::number(i));
  }
  playlist_.InsertItems(items);

  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);
  playlist_.sequence()->SetRepeatMode(PlaylistSequence::RepeatMode::Playlist);
  playlist_.set_current_row(0);

  // Row 0 is the last track in the shuffle order, so the next track starts a new shuffle order.
  SetVirtualOrder(QList<int>() << 1 << 2 << 3 << 4 << 0, 4);

  EXPECT_EQ(QList<int>() << 1 << 2 << 3 << 4, Sorted(PlayNextRows(4)));

}

// Regression test: with shuffle, choosing a track that has not been played yet must not skip the tracks before it in the shuffle order, or replay the tracks after it.
TEST_F(PlaylistTest, ShuffleChoosingUnplayedTrackKeepsTheRest) {

  PlaylistItemPtrList items;
  for (int i = 0; i < 5; ++i) {
    items << MakeMockItemP(QString::number(i));
  }
  playlist_.InsertItems(items);

  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);
  playlist_.set_current_row(0);
  SetVirtualOrder(QList<int>() << 0 << 1 << 2 << 3 << 4, 0);

  playlist_.set_current_row(3);

  EXPECT_EQ(QList<int>() << 1 << 2 << 4, PlayNextRows(5));

}

// Regression test: with shuffle, going back to the previous track must keep the shuffle order, so the next track is the one that was backed out of.
TEST_F(PlaylistTest, ShufflePreviousThenNextKeepsShuffleOrder) {

  PlaylistItemPtrList items;
  for (int i = 0; i < 4; ++i) {
    items << MakeMockItemP(QString::number(i));
  }
  playlist_.InsertItems(items);

  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);
  playlist_.set_current_row(2);
  SetVirtualOrder(QList<int>() << 0 << 1 << 2 << 3, 2);

  // Like Player::PreviousItem().
  const int previous_row = playlist_.take_previous_row();
  ASSERT_EQ(1, previous_row);
  playlist_.set_current_row(previous_row);

  EXPECT_EQ(QList<int>() << 2 << 3, PlayNextRows(4));

}

// Regression test: when the player reshuffles before playing a chosen track, which it does when a track is double-clicked, every other track must still be played once.
TEST_F(PlaylistTest, ShuffleReshuffleThenChoosingTrackPlaysAllTracks) {

  PlaylistItemPtrList items;
  for (int i = 0; i < 6; ++i) {
    items << MakeMockItemP(QString::number(i));
  }
  playlist_.InsertItems(items);

  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);
  playlist_.set_current_row(0);

  playlist_.ReshuffleIndices();
  playlist_.set_current_row(3);

  EXPECT_EQ(QList<int>() << 1 << 2 << 4 << 5, Sorted(PlayNextRows(6)));

}

// Regression test: with album shuffle, when the player reshuffles before playing a chosen track, the rest of the chosen album and every other album must still be played, keeping the albums together.
TEST_F(PlaylistTest, AlbumShuffleReshuffleThenChoosingTrackPlaysAllAlbums) {

  playlist_.InsertItems(PlaylistItemPtrList()
      << MakeMockItemP(u"A1"_s, u"Artist"_s, u"Album A"_s)
      << MakeMockItemP(u"A2"_s, u"Artist"_s, u"Album A"_s)
      << MakeMockItemP(u"B1"_s, u"Artist"_s, u"Album B"_s)
      << MakeMockItemP(u"B2"_s, u"Artist"_s, u"Album B"_s)
      << MakeMockItemP(u"C1"_s, u"Artist"_s, u"Album C"_s)
      << MakeMockItemP(u"C2"_s, u"Artist"_s, u"Album C"_s));

  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::Albums);
  playlist_.set_current_row(0);

  playlist_.ReshuffleIndices();
  playlist_.set_current_row(4);

  // C2 finishes album C, then the rest of album A, then album B.
  EXPECT_EQ(QList<int>() << 5 << 1 << 2 << 3, PlayNextRows(6));

}

// Regression test: with grouping shuffle, when the player reshuffles before playing a chosen track, the rest of the chosen grouping and every other grouping must still be played, keeping the groupings together.
TEST_F(PlaylistTest, GroupingShuffleReshuffleThenChoosingTrackPlaysAllGroupings) {

  playlist_.InsertItems(PlaylistItemPtrList()
      << MakeMockItemWithGroupingP(u"A1"_s, u"Grouping A"_s)
      << MakeMockItemWithGroupingP(u"A2"_s, u"Grouping A"_s)
      << MakeMockItemWithGroupingP(u"B1"_s, u"Grouping B"_s)
      << MakeMockItemWithGroupingP(u"B2"_s, u"Grouping B"_s)
      << MakeMockItemWithGroupingP(u"C1"_s, u"Grouping C"_s)
      << MakeMockItemWithGroupingP(u"C2"_s, u"Grouping C"_s));

  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::Grouping);
  playlist_.set_current_row(0);

  playlist_.ReshuffleIndices();
  playlist_.set_current_row(4);

  // C2 finishes grouping C, then the rest of grouping A, then grouping B.
  EXPECT_EQ(QList<int>() << 5 << 1 << 2 << 3, PlayNextRows(6));

}

// Regression test: turning on shuffle while a track is playing must play every other track once, not only the tracks after the current track's random position.
TEST_F(PlaylistTest, ShuffleTurnedOnWhilePlayingPlaysAllTracks) {

  PlaylistItemPtrList items;
  for (int i = 0; i < 5; ++i) {
    items << MakeMockItemP(QString::number(i));
  }
  playlist_.InsertItems(items);

  playlist_.set_current_row(2);
  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);

  EXPECT_EQ(QList<int>() << 0 << 1 << 3 << 4, Sorted(PlayNextRows(5)));

}

// Regression test: the files were checked in the GUI thread, so the window froze while files on a slow network share were checked.
TEST_F(PlaylistTest, RemoveUnavailableSongsChecksFilesInAnotherThread) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString existing_filename = temp_dir.filePath(u"existing.flac"_s);
  {
    QFile file(existing_filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }
  const auto make_song = [](const QString &title, const QUrl &url) {
    Song song;
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(url);
    return song;
  };
  const QUrl missing_url = QUrl::fromLocalFile(temp_dir.filePath(u"missing.flac"_s));
  // Two tracks of the same missing file, like the tracks of a CUE sheet.
  playlist_.InsertSongs(SongList() << make_song(u"Existing"_s, QUrl::fromLocalFile(existing_filename)) << make_song(u"Missing1"_s, missing_url) << make_song(u"Stream"_s, QUrl(u"https://example.com/stream"_s)) << make_song(u"Missing2"_s, missing_url));
  ASSERT_EQ(4, playlist_.rowCount());

  playlist_.RemoveUnavailableSongs();
  EXPECT_EQ(4, playlist_.rowCount());

  // The rows are found again when the files were checked.
  playlist_.InsertSongs(SongList() << make_song(u"Added"_s, QUrl(u"https://example.com/added"_s)), 0);
  ASSERT_TRUE(QTest::qWaitFor([this]() { return playlist_.rowCount() == 3; }, 10000));
  QStringList titles;
  for (int row = 0; row < playlist_.rowCount(); ++row) {
    titles << playlist_.item_at(row)->EffectiveMetadata().title();
  }
  EXPECT_EQ(QStringList({u"Added"_s, u"Existing"_s, u"Stream"_s}), titles);

}

// Regression test: graying out missing songs when the playlist was restored checked the files in the GUI thread, so the window froze while files on a slow network share were checked.
TEST_F(PlaylistTest, InvalidateDeletedSongsChecksFilesInAnotherThread) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString existing_filename = temp_dir.filePath(u"existing.flac"_s);
  {
    QFile file(existing_filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }
  const auto make_song = [](const QString &title, const QUrl &url) {
    Song song;
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(url);
    return song;
  };
  const QUrl missing_url = QUrl::fromLocalFile(temp_dir.filePath(u"missing.flac"_s));
  playlist_.InsertSongs(SongList() << make_song(u"Existing"_s, QUrl::fromLocalFile(existing_filename)) << make_song(u"Missing"_s, missing_url) << make_song(u"Stream"_s, QUrl(u"https://example.com/stream"_s)));
  ASSERT_EQ(3, playlist_.rowCount());
  const auto greyed_out = [this](const QString &title) {
    for (int row = 0; row < playlist_.rowCount(); ++row) {
      if (TitleAt(playlist_, row) == title) return playlist_.data(playlist_.index(row, 0), Qt::ForegroundRole).isValid();
    }
    return false;
  };

  InvalidateDeletedSongs();
  EXPECT_FALSE(greyed_out(u"Missing"_s));

  // The rows are found again when the files were checked, the file of a song added in the meantime is checked the next time.
  playlist_.InsertSongs(SongList() << make_song(u"Added"_s, QUrl::fromLocalFile(temp_dir.filePath(u"added.flac"_s))), 0);
  ASSERT_TRUE(QTest::qWaitFor([&greyed_out]() { return greyed_out(u"Missing"_s); }, 10000));
  EXPECT_FALSE(greyed_out(u"Added"_s));
  EXPECT_FALSE(greyed_out(u"Existing"_s));
  EXPECT_FALSE(greyed_out(u"Stream"_s));

}

// Regression test: the files were checked in the global thread pool, so with several playlists on an unreachable network share, its threads were all waiting for the files, and restoring or loading playlists waited too.
TEST_F(PlaylistTest, FilesAreCheckedWhileGlobalThreadPoolIsBusy) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song song;
  song.Init(u"Missing"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"missing.flac"_s)));
  Song other_song;
  other_song.Init(u"Other"_s, u"Artist"_s, u"Album"_s, 123);
  other_song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"other.flac"_s)));
  playlist_.InsertSongs(SongList() << song << other_song);

  // Keep the threads of the global thread pool busy, like checks of files on an unreachable share.
  QThreadPool *thread_pool = QThreadPool::globalInstance();
  const SharedPtr<QSemaphore> semaphore = std::make_shared<QSemaphore>();
  const int thread_count = thread_pool->maxThreadCount();
  for (int i = 0; i < thread_count; ++i) thread_pool->start([semaphore]() { semaphore->acquire(); });
  const QScopeGuard release_threads([semaphore, thread_count]() { semaphore->release(thread_count); });

  InvalidateDeletedSongs();
  EXPECT_TRUE(QTest::qWaitFor([this]() { return playlist_.data(playlist_.index(0, 0), Qt::ForegroundRole).isValid(); }, 5000));

  playlist_.RemoveUnavailableSongs();
  EXPECT_TRUE(QTest::qWaitFor([this]() { return playlist_.rowCount() == 0; }, 5000));

}

// Regression test: the check of a deleted playlist still ran, so the checks of the other playlists and exiting waited for it.
TEST_F(PlaylistTest, FileCheckOfDeletedPlaylistIsCancelled) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  Song song;
  song.Init(u"Missing"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"missing.flac"_s)));

  // Keep the file threads busy, like checks of files on an unreachable share.
  QThreadPool *thread_pool = Playlist::FileThreadPool();
  const SharedPtr<QSemaphore> semaphore = std::make_shared<QSemaphore>();
  const SharedPtr<QSemaphore> started = std::make_shared<QSemaphore>();
  const int thread_count = thread_pool->maxThreadCount();
  for (int i = 0; i < thread_count; ++i) {
    thread_pool->start([semaphore, started]() {
      started->release();
      semaphore->acquire();
    });
  }
  QScopeGuard release_threads([semaphore, thread_count]() { semaphore->release(thread_count); });
  ASSERT_TRUE(started->tryAcquire(thread_count, 5000));

  std::unique_ptr<Playlist> playlist = std::make_unique<Playlist>(nullptr, nullptr, nullptr, nullptr, nullptr, 2);
  playlist->InsertSongs(SongList() << song);
  bool checked = false;
  QFuture<QSet<QString>> future = CheckLocalFiles(&*playlist, [&checked](const QSet<QString> &filenames, const QSet<QString> &missing_filenames) {
    Q_UNUSED(filenames)
    Q_UNUSED(missing_filenames)
    checked = true;
  });
  ASSERT_TRUE(future.isValid());

  playlist.reset();
  EXPECT_TRUE(future.isCanceled());

  // The check of the deleted playlist is skipped, and the check of another playlist is done.
  release_threads.dismiss();
  semaphore->release(thread_count);
  QSet<QString> other_missing_filenames;
  bool other_checked = false;
  playlist_.InsertSongs(SongList() << song);
  CheckLocalFiles(&playlist_, [&other_checked, &other_missing_filenames](const QSet<QString> &filenames, const QSet<QString> &missing_filenames) {
    Q_UNUSED(filenames)
    other_missing_filenames = missing_filenames;
    other_checked = true;
  });
  EXPECT_TRUE(QTest::qWaitFor([&other_checked]() { return other_checked; }, 5000));
  EXPECT_EQ(1, other_missing_filenames.count());
  EXPECT_TRUE(thread_pool->waitForDone(5000));
  QCoreApplication::processEvents();
  EXPECT_FALSE(checked);

}

// Regression test: since the files are checked in another thread, the rows were already shown, and changing their color didn't paint them again.
TEST_F(PlaylistTest, InvalidateDeletedSongsPaintsChangedRowsAgain) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString filename = temp_dir.filePath(u"missing.flac"_s);
  Song song;
  song.Init(u"Missing"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(filename));
  Song stream_song;
  stream_song.Init(u"Stream"_s, u"Artist"_s, u"Album"_s, 123);
  stream_song.set_url(QUrl(u"https://example.com/stream"_s));
  playlist_.InsertSongs(SongList() << stream_song << song);
  ASSERT_EQ(2, playlist_.rowCount());

  QSignalSpy spy(&playlist_, &Playlist::dataChanged);
  const auto row_painted_again = [&spy]() {
    for (const QList<QVariant> &arguments : std::as_const(spy)) {
      const QModelIndex top_left = arguments.value(0).toModelIndex();
      const QModelIndex bottom_right = arguments.value(1).toModelIndex();
      const QList<int> roles = arguments.value(2).value<QList<int>>();
      if (top_left.row() <= 1 && bottom_right.row() >= 1 && top_left.column() == 0 && bottom_right.column() == Playlist::ColumnCount - 1 && (roles.isEmpty() || roles.contains(Qt::ForegroundRole))) {
        return true;
      }
    }
    return false;
  };
  const auto greyed_out = [this]() { return playlist_.data(playlist_.index(1, 0), Qt::ForegroundRole).isValid(); };

  InvalidateDeletedSongs();
  ASSERT_TRUE(QTest::qWaitFor(greyed_out, 10000));
  EXPECT_TRUE(row_painted_again());

  // The file is back.
  {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  }
  spy.clear();
  InvalidateDeletedSongs();
  ASSERT_TRUE(QTest::qWaitFor([&greyed_out]() { return !greyed_out(); }, 10000));
  EXPECT_TRUE(row_painted_again());

}

// Regression test: restoring a playlist must not be undoable, and must clear undo commands added while the restore was in progress, since their rows are no longer valid.
TEST_F(PlaylistTest, RestoreClearsUndoStack) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  // A file database rather than a MemoryDatabase, since the playlist is restored from another thread, and each thread gets its own connection.
  SharedPtr<Database> database = std::make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<PlaylistBackend> playlist_backend = std::make_shared<PlaylistBackend>(database, tagger_client_, nullptr);

  const int playlist_id = playlist_backend->CreatePlaylist(u"Restored"_s, QString());
  ASSERT_NE(-1, playlist_id);
  PlaylistItemSaveDataList items_save_data;
  items_save_data << MakeStreamItem(u"Restored1"_s)->CreateSaveData() << MakeStreamItem(u"Restored2"_s)->CreateSaveData();
  playlist_backend->SavePlaylist(playlist_id, items_save_data, -1, nullptr);

  {
    // The restore starts in the constructor, but the restored items are only inserted from the event loop.
    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    ASSERT_EQ(0, playlist.rowCount(QModelIndex()));

    playlist.InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added1"_s));
    playlist.InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added2"_s));
    playlist.undo_stack()->undo();
    ASSERT_EQ(1, playlist.rowCount(QModelIndex()));
    ASSERT_TRUE(playlist.undo_stack()->canUndo());
    ASSERT_TRUE(playlist.undo_stack()->canRedo());

    WaitForRestoreFinished(&playlist);

    ASSERT_EQ(3, playlist.rowCount(QModelIndex()));
    EXPECT_EQ(u"Restored1"_s, TitleAt(playlist, 0));
    EXPECT_EQ(u"Restored2"_s, TitleAt(playlist, 1));
    EXPECT_EQ(u"Added1"_s, TitleAt(playlist, 2));

    EXPECT_FALSE(playlist.undo_stack()->canUndo());
    EXPECT_FALSE(playlist.undo_stack()->canRedo());
  }

  database->Close();

}

// Regression test: the CUE sheets were read in the global thread pool while restoring, so when its threads were waiting for files on an unreachable share, other playlists were not restored.
// The CUE sheets are read in the file threads, and a playlist without CUE tracks is restored while they are busy.
TEST_F(PlaylistTest, CueSheetsAreReadInFileThreadsWhenRestoring) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  SharedPtr<Database> database = std::make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<PlaylistBackend> playlist_backend = std::make_shared<PlaylistBackend>(database, tagger_client_, nullptr);

  const QString cue_path = temp_dir.filePath(u"album.cue"_s);
  {
    QFile cue_file(cue_path);
    ASSERT_TRUE(cue_file.open(QIODevice::WriteOnly));
    cue_file.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n");
  }
  // The tracks of a CUE sheet without its audio file are skipped.
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir.filePath(u"album.flac"_s)));
  Song cue_song(Song::Source::LocalFile);
  cue_song.Init(u"Saved title"_s, u"Artist"_s, u"Album"_s, 0, 180'000'000'000LL);
  cue_song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"album.flac"_s)));
  cue_song.set_cue_path(cue_path);
  cue_song.set_filetype(Song::FileType::FLAC);
  cue_song.set_valid(true);
  const int cue_playlist_id = playlist_backend->CreatePlaylist(u"CUE"_s, QString());
  ASSERT_NE(-1, cue_playlist_id);
  playlist_backend->SavePlaylist(cue_playlist_id, PlaylistItemSaveDataList() << std::make_shared<SongPlaylistItem>(cue_song)->CreateSaveData(), -1, nullptr);
  const int stream_playlist_id = playlist_backend->CreatePlaylist(u"Streams"_s, QString());
  ASSERT_NE(-1, stream_playlist_id);
  playlist_backend->SavePlaylist(stream_playlist_id, PlaylistItemSaveDataList() << MakeStreamItem(u"Stream"_s)->CreateSaveData(), -1, nullptr);

  {
    // Keep the file threads busy, like reading files on an unreachable share.
    QThreadPool *thread_pool = Playlist::FileThreadPool();
    const SharedPtr<QSemaphore> semaphore = std::make_shared<QSemaphore>();
    const SharedPtr<QSemaphore> started = std::make_shared<QSemaphore>();
    const int thread_count = thread_pool->maxThreadCount();
    for (int i = 0; i < thread_count; ++i) {
      thread_pool->start([semaphore, started]() {
        started->release();
        semaphore->acquire();
      });
    }
    QScopeGuard release_threads([semaphore, thread_count]() { semaphore->release(thread_count); });
    ASSERT_TRUE(started->tryAcquire(thread_count, 5000));

    Playlist cue_playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, cue_playlist_id);
    Playlist stream_playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, stream_playlist_id);
    WaitForRestoreFinished(&stream_playlist);
    ASSERT_EQ(1, stream_playlist.rowCount(QModelIndex()));

    // The items are read from the database, the CUE sheet waits for the file threads.
    ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(5000));
    QCoreApplication::processEvents();
    EXPECT_TRUE(cue_playlist.is_restoring());
    EXPECT_EQ(0, cue_playlist.rowCount(QModelIndex()));

    release_threads.dismiss();
    semaphore->release(thread_count);
    if (cue_playlist.is_restoring()) {
      WaitForRestoreFinished(&cue_playlist);
    }
    ASSERT_EQ(1, cue_playlist.rowCount(QModelIndex()));
    EXPECT_EQ(u"CUE title"_s, cue_playlist.item_at(0)->EffectiveMetadata().title());
    ASSERT_TRUE(thread_pool->waitForDone(5000));
  }

  database->Close();

}

// Regression test: a playlist cleared while its CUE sheets were waiting for a file thread kept restoring until a file thread was free, and exiting waited for it.
TEST_F(PlaylistTest, ClearedPlaylistDoesNotWaitForCueSheets) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  SharedPtr<Database> database = std::make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<PlaylistBackend> playlist_backend = std::make_shared<PlaylistBackend>(database, tagger_client_, nullptr);

  const QString cue_path = temp_dir.filePath(u"album.cue"_s);
  {
    QFile cue_file(cue_path);
    ASSERT_TRUE(cue_file.open(QIODevice::WriteOnly));
    cue_file.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n");
  }
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir.filePath(u"album.flac"_s)));
  Song cue_song(Song::Source::LocalFile);
  cue_song.Init(u"Saved title"_s, u"Artist"_s, u"Album"_s, 0, 180'000'000'000LL);
  cue_song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"album.flac"_s)));
  cue_song.set_cue_path(cue_path);
  cue_song.set_filetype(Song::FileType::FLAC);
  cue_song.set_valid(true);
  const int cue_playlist_id = playlist_backend->CreatePlaylist(u"CUE"_s, QString());
  ASSERT_NE(-1, cue_playlist_id);
  playlist_backend->SavePlaylist(cue_playlist_id, PlaylistItemSaveDataList() << std::make_shared<SongPlaylistItem>(cue_song)->CreateSaveData(), -1, nullptr);

  {
    // Keep the file threads busy, like checks of files on an unreachable share.
    QThreadPool *thread_pool = Playlist::FileThreadPool();
    const SharedPtr<QSemaphore> semaphore = std::make_shared<QSemaphore>();
    const SharedPtr<QSemaphore> started = std::make_shared<QSemaphore>();
    const int thread_count = thread_pool->maxThreadCount();
    for (int i = 0; i < thread_count; ++i) {
      thread_pool->start([semaphore, started]() {
        started->release();
        semaphore->acquire();
      });
    }
    QScopeGuard release_threads([semaphore, thread_count]() { semaphore->release(thread_count); });
    ASSERT_TRUE(started->tryAcquire(thread_count, 5000));

    Playlist cue_playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, cue_playlist_id);
    ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(5000));
    QCoreApplication::processEvents();
    ASSERT_TRUE(cue_playlist.is_restoring());

    // The restore is done while the file threads are still busy.
    QSignalSpy spy(&cue_playlist, &Playlist::RestoreDone);
    cue_playlist.Clear();
    EXPECT_TRUE(QTest::qWaitFor([&cue_playlist]() { return !cue_playlist.is_restoring(); }, 5000));
    EXPECT_EQ(1, spy.count());
    EXPECT_EQ(0, cue_playlist.rowCount(QModelIndex()));

    // The CUE sheet is not inserted when the file threads are free.
    release_threads.dismiss();
    semaphore->release(thread_count);
    ASSERT_TRUE(thread_pool->waitForDone(5000));
    QCoreApplication::processEvents();
    EXPECT_EQ(1, spy.count());
    EXPECT_EQ(0, cue_playlist.rowCount(QModelIndex()));
  }

  database->Close();

}

// Regression test: changes waiting for the save timer must be saved by SavePending() when exiting, since the timer would fire after the playlist backend exited.
TEST_F(PlaylistTest, SavePendingSavesScheduledChanges) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  SharedPtr<Database> database = std::make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<PlaylistBackend> playlist_backend = std::make_shared<PlaylistBackend>(database, tagger_client_, nullptr);

  const int playlist_id = playlist_backend->CreatePlaylist(u"Pending"_s, QString());
  ASSERT_NE(-1, playlist_id);

  {
    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    WaitForRestoreFinished(&playlist);

    // Adding the item only starts the save timer.
    playlist.InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
    ASSERT_TRUE(playlist_backend->GetPlaylistItems(playlist_id).isEmpty());

    // The save is queued to the playlist backend, process the events once, long before the save timer fires.
    playlist.SavePending();
    QCoreApplication::processEvents();

    const PlaylistItemPtrList items = playlist_backend->GetPlaylistItems(playlist_id);
    ASSERT_EQ(1, items.count());
    EXPECT_EQ(u"Added"_s, items.first()->OriginalMetadata().title());
  }

  database->Close();

}

// The last played item is the same item after collection songs which were deleted from the collection are removed from the restored playlist, and the removed songs are removed from the saved playlist.
TEST_F(PlaylistTest, RestoredLastPlayedItemIsKeptWhenDeletedCollectionSongsAreRemoved) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  SharedPtr<Database> database = std::make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<PlaylistBackend> playlist_backend = std::make_shared<PlaylistBackend>(database, tagger_client_, nullptr);

  // "Second" was last played, it's the third item in the saved playlist.
  const int playlist_id = SavePlaylistWithDeletedCollectionSong(&*playlist_backend, QStringList() << u"First"_s << u"Second"_s << u"Third"_s, 2);
  ASSERT_NE(-1, playlist_id);

  {
    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    WaitForRestoreFinished(&playlist);
    ASSERT_EQ(3, playlist.rowCount(QModelIndex()));
    ASSERT_EQ(1, playlist.last_played_row());
    EXPECT_EQ(u"Second"_s, TitleAt(playlist, playlist.last_played_row()));

    // The playlist is saved without the deleted song.
    EXPECT_TRUE(playlist.has_pending_save());
    playlist.SavePending();
    QCoreApplication::processEvents();
  }

  const PlaylistItemPtrList items = playlist_backend->GetPlaylistItems(playlist_id);
  ASSERT_EQ(3, items.count());
  EXPECT_EQ(u"First"_s, items.at(0)->OriginalMetadata().title());
  EXPECT_EQ(1, playlist_backend->GetPlaylist(playlist_id).last_played);

  database->Close();

}

// When the last played item was a collection song which was deleted from the collection, there is no last played item in the restored playlist.
TEST_F(PlaylistTest, RestoredLastPlayedItemIsClearedWhenItWasDeleted) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  SharedPtr<Database> database = std::make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<PlaylistBackend> playlist_backend = std::make_shared<PlaylistBackend>(database, tagger_client_, nullptr);

  const int playlist_id = SavePlaylistWithDeletedCollectionSong(&*playlist_backend, QStringList() << u"First"_s << u"Second"_s, 0);
  ASSERT_NE(-1, playlist_id);

  {
    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    WaitForRestoreFinished(&playlist);
    ASSERT_EQ(2, playlist.rowCount(QModelIndex()));
    EXPECT_EQ(-1, playlist.last_played_row());
  }

  database->Close();

}

// The sort state of a playlist is saved, so it's sorted the same way when it's restored.
TEST_F(PlaylistTest, SortStateIsRestored) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  SharedPtr<Database> database = std::make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<PlaylistBackend> playlist_backend = std::make_shared<PlaylistBackend>(database, tagger_client_, nullptr);

  const int playlist_id = playlist_backend->CreatePlaylist(u"Sorted"_s, QString());
  ASSERT_NE(-1, playlist_id);

  {
    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    WaitForRestoreFinished(&playlist);
    playlist.InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"A"_s) << MakeStreamItem(u"B"_s));
    playlist.sort(static_cast<int>(Playlist::Column::Title), Qt::DescendingOrder);
    ASSERT_TRUE(playlist.is_sorted());
    // The sort state is saved by the playlist backend from the event loop.
    QCoreApplication::processEvents();
  }

  {
    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    // Sorting by the sort indicator of another playlist while the view is set to the playlist doesn't change it.
    playlist.IgnoreSorting(true);
    playlist.sort(static_cast<int>(Playlist::Column::Artist), Qt::AscendingOrder);
    playlist.IgnoreSorting(false);
    WaitForRestoreFinished(&playlist);
    EXPECT_TRUE(playlist.is_sorted());
    EXPECT_EQ(Playlist::Column::Title, playlist.sort_column());
    EXPECT_EQ(Qt::DescendingOrder, playlist.sort_order());
  }

  database->Close();

}

// Regression test: clearing a playlist before it was restored kept its saved sort state, so it was sorted again the next time it was restored.
TEST_F(PlaylistTest, ClearingUnrestoredPlaylistClearsSavedSortState) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  SharedPtr<Database> database = std::make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<PlaylistBackend> playlist_backend = std::make_shared<PlaylistBackend>(database, tagger_client_, nullptr);

  // Renames the table with the playlist items, so reading them fails until it's renamed back.
  const auto rename_table = [&database](const QString &old_name, const QString &new_name) {
    QMutexLocker l(database->Mutex());
    QSqlQuery q(database->Connect());
    return q.exec(u"ALTER TABLE %1 RENAME TO %2"_s.arg(old_name, new_name));
  };

  enum class State { Restoring, RestoreFailed, Restored };
  for (const State state : {State::Restoring, State::RestoreFailed, State::Restored}) {
    SCOPED_TRACE(static_cast<int>(state));

    const int playlist_id = playlist_backend->CreatePlaylist(u"Sorted"_s, QString());
    ASSERT_NE(-1, playlist_id);
    playlist_backend->SavePlaylist(playlist_id, PlaylistItemSaveDataList() << MakeStreamItem(u"B"_s)->CreateSaveData(), -1, nullptr);
    playlist_backend->SavePlaylistSort(playlist_id, static_cast<int>(Playlist::Column::Title), Qt::DescendingOrder);
    ASSERT_EQ(static_cast<int>(Playlist::Column::Title), playlist_backend->GetPlaylist(playlist_id).sort_column);

    {
      if (state == State::RestoreFailed) {
        ASSERT_TRUE(rename_table(u"playlist_items"_s, u"hidden_playlist_items"_s));
      }
      Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
      ASSERT_TRUE(playlist.is_restoring());
      if (state != State::Restoring) {
        ASSERT_TRUE(WaitFor([&playlist]() { return !playlist.is_restoring(); }));
      }
      if (state == State::RestoreFailed) {
        ASSERT_TRUE(rename_table(u"hidden_playlist_items"_s, u"playlist_items"_s));
      }
      ASSERT_EQ(state != State::Restored, playlist.has_unrestored_items());
      // The header shows the sort state of a restored playlist, and it's kept when the playlist is cleared.
      EXPECT_EQ(state == State::Restored, playlist.is_sorted());
      playlist.Clear();
      EXPECT_EQ(state == State::Restored, playlist.is_sorted());
      ASSERT_TRUE(WaitFor([&playlist]() { return !playlist.is_restoring(); }));
      playlist.SavePending();
      QCoreApplication::processEvents();
    }

    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    WaitForRestoreFinished(&playlist);
    EXPECT_EQ(0, playlist.rowCount());
    EXPECT_EQ(state == State::Restored, playlist.is_sorted());
  }

  database->Close();

}

// Regression test: sorting while the saved songs were being restored only marked the playlist as sorted, the songs were still in the saved order.
TEST_F(PlaylistTest, SortWhileRestoringSortsRestoredSongs) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  SharedPtr<Database> database = std::make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<PlaylistBackend> playlist_backend = std::make_shared<PlaylistBackend>(database, tagger_client_, nullptr);

  const int playlist_id = playlist_backend->CreatePlaylist(u"Restored"_s, QString());
  ASSERT_NE(-1, playlist_id);
  PlaylistItemSaveDataList items_save_data;
  items_save_data << MakeStreamItem(u"C"_s)->CreateSaveData() << MakeStreamItem(u"A"_s)->CreateSaveData() << MakeStreamItem(u"B"_s)->CreateSaveData();
  playlist_backend->SavePlaylist(playlist_id, items_save_data, 0, nullptr);

  const auto titles = [](const Playlist &playlist) {
    QStringList ret;
    for (int row = 0; row < playlist.rowCount(QModelIndex()); ++row) ret << TitleAt(playlist, row);
    return ret;
  };

  {
    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    ASSERT_TRUE(playlist.is_restoring());
    playlist.InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"D"_s));
    // The last sort is used.
    playlist.sort(static_cast<int>(Playlist::Column::Artist), Qt::DescendingOrder);
    playlist.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
    EXPECT_FALSE(playlist.is_sorted());

    // The songs are sorted when the view jumps to the last played song.
    QStringList finished_titles;
    QObject::connect(&playlist, &Playlist::RestoreFinished, &playlist, [&playlist, &finished_titles, titles]() { finished_titles = titles(playlist); });
    WaitForRestoreFinished(&playlist);
    EXPECT_EQ(QStringList() << u"A"_s << u"B"_s << u"C"_s << u"D"_s, finished_titles);
    EXPECT_TRUE(playlist.is_sorted());
    EXPECT_EQ(Playlist::Column::Title, playlist.sort_column());
    EXPECT_EQ(Qt::AscendingOrder, playlist.sort_order());
    EXPECT_EQ(2, playlist.last_played_row());

    playlist.undo_stack()->undo();
    EXPECT_EQ(QStringList() << u"C"_s << u"A"_s << u"B"_s << u"D"_s, titles(playlist));
    EXPECT_FALSE(playlist.is_sorted());
    EXPECT_FALSE(playlist.undo_stack()->canUndo());
    playlist.undo_stack()->redo();

    playlist.SavePending();
    QCoreApplication::processEvents();
  }

  // The order and the sort state are saved, and the sort can be cleared while restoring.
  {
    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    playlist.sort(-1, Qt::AscendingOrder);
    QList<bool> sorted;
    QObject::connect(&playlist, &Playlist::SortStateChanged, &playlist, [&sorted](const bool is_sorted, const Playlist::Column column, const Qt::SortOrder sort_order) {
      Q_UNUSED(column);
      Q_UNUSED(sort_order);
      sorted << is_sorted;
    });
    WaitForRestoreFinished(&playlist);
    EXPECT_EQ(QStringList() << u"A"_s << u"B"_s << u"C"_s << u"D"_s, titles(playlist));
    EXPECT_EQ(QList<bool>() << true << false, sorted);
    EXPECT_FALSE(playlist.is_sorted());
    QCoreApplication::processEvents();
    EXPECT_EQ(-1, playlist_backend->GetPlaylist(playlist_id).sort_column);
  }

  // When the playlist is cleared there are no songs to wait for.
  {
    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    playlist.sort(static_cast<int>(Playlist::Column::Title), Qt::DescendingOrder);
    QSignalSpy sort_state_spy(&playlist, &Playlist::SortStateChanged);
    playlist.Clear();
    EXPECT_EQ(1, sort_state_spy.count());
    EXPECT_FALSE(playlist.is_sorted());
    playlist.InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"F"_s) << MakeStreamItem(u"E"_s));
    ASSERT_TRUE(playlist.is_restoring());
    playlist.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
    EXPECT_TRUE(playlist.is_sorted());
    EXPECT_EQ(QStringList() << u"E"_s << u"F"_s, titles(playlist));
    ASSERT_TRUE(WaitFor([&playlist]() { return !playlist.is_restoring(); }));
    EXPECT_TRUE(playlist.is_sorted());
    EXPECT_EQ(QStringList() << u"E"_s << u"F"_s, titles(playlist));
  }

  database->Close();

}

// Reloading an item which didn't change, like an item of a missing file when deleted songs are greyed out, doesn't save it, the items are saved one by one, which is slow for a large playlist.
TEST_F(PlaylistTest, ReloadSavesOnlyChangedItems) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  TemporaryResource resource(u":/audio/strawberry.mp3"_s);

  SharedPtr<Database> database = std::make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<PlaylistBackend> playlist_backend = std::make_shared<PlaylistBackend>(database, tagger_client_, nullptr);

  const int playlist_id = playlist_backend->CreatePlaylist(u"Reloaded"_s, QString());
  ASSERT_NE(-1, playlist_id);

  Song missing_song(Song::Source::LocalFile);
  missing_song.Init(u"Missing"_s, u"Artist"_s, u"Album"_s, 123);
  missing_song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"missing.mp3"_s)));
  // The title of the playlist differs from the title of the file, so it's changed by the reload.
  Song changed_song(Song::Source::LocalFile);
  changed_song.Init(u"Not the title of the file"_s, u"Artist"_s, u"Album"_s, 123);
  changed_song.set_url(QUrl::fromLocalFile(resource.fileName()));
  PlaylistItemSaveDataList items_save_data;
  items_save_data << PlaylistItem::NewFromSong(missing_song)->CreateSaveData() << PlaylistItem::NewFromSong(changed_song)->CreateSaveData();
  playlist_backend->SavePlaylist(playlist_id, items_save_data, -1, nullptr);

  {
    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    WaitForRestoreFinished(&playlist);
    ASSERT_EQ(2, playlist.rowCount(QModelIndex()));
    ASSERT_FALSE(playlist.has_pending_save());
    DelaySaves(&playlist);
    const QUuid missing_uuid = playlist.item_at(0)->uuid();
    const QUuid changed_uuid = playlist.item_at(1)->uuid();

    // The files are read in order, so the missing file was read when the changed item is waiting to be saved.
    playlist.ReloadItems(QList<int>() << 0 << 1);
    QElapsedTimer timer;
    timer.start();
    while (!PendingSaveItemUuids(playlist).contains(changed_uuid) && timer.elapsed() < 5000) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }
    EXPECT_TRUE(PendingSaveItemUuids(playlist).contains(changed_uuid));
    EXPECT_FALSE(PendingSaveItemUuids(playlist).contains(missing_uuid));
  }

  database->Close();

}

// Regression test: changes made while the playlist is restored must not be saved before the restored items are inserted, saving the playlist replaces the saved items.
TEST_F(PlaylistTest, SavePendingWhileRestoringKeepsRestoredItems) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  SharedPtr<Database> database = std::make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<PlaylistBackend> playlist_backend = std::make_shared<PlaylistBackend>(database, tagger_client_, nullptr);

  const int playlist_id = playlist_backend->CreatePlaylist(u"Restored"_s, QString());
  ASSERT_NE(-1, playlist_id);
  PlaylistItemSaveDataList items_save_data;
  items_save_data << MakeStreamItem(u"Restored1"_s)->CreateSaveData() << MakeStreamItem(u"Restored2"_s)->CreateSaveData();
  playlist_backend->SavePlaylist(playlist_id, items_save_data, -1, nullptr);

  {
    // The restore starts in the constructor, but the restored items are only inserted from the event loop.
    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    ASSERT_TRUE(playlist.is_restoring());

    playlist.InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
    playlist.SavePending();

    WaitForRestoreFinished(&playlist);
    ASSERT_FALSE(playlist.is_restoring());
    ASSERT_EQ(3, playlist.rowCount(QModelIndex()));

    // The change is saved with the restored items, the save is queued to the playlist backend.
    playlist.SavePending();
    QCoreApplication::processEvents();

    const PlaylistItemPtrList items = playlist_backend->GetPlaylistItems(playlist_id);
    ASSERT_EQ(3, items.count());
    EXPECT_EQ(u"Restored1"_s, items.at(0)->OriginalMetadata().title());
    EXPECT_EQ(u"Restored2"_s, items.at(1)->OriginalMetadata().title());
    EXPECT_EQ(u"Added"_s, items.at(2)->OriginalMetadata().title());
  }

  database->Close();

}

// Regression test: removing the items that are not queued (used when repopulating a dynamic playlist) must clear the undo stack when every item is removed, since the items are removed without undo.
TEST_F(PlaylistTest, RemoveItemsNotInQueueClearsUndoStackWhenRemovingAll) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s));
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Three"_s));
  playlist_.undo_stack()->undo();
  ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));
  ASSERT_TRUE(playlist_.undo_stack()->canUndo());
  ASSERT_TRUE(playlist_.undo_stack()->canRedo());

  // Nothing is queued or playing, so every item is removed.
  CallRemoveItemsNotInQueue();

  EXPECT_EQ(0, playlist_.rowCount(QModelIndex()));
  EXPECT_FALSE(playlist_.undo_stack()->canUndo());
  EXPECT_FALSE(playlist_.undo_stack()->canRedo());

}

// Regression test: the queue must only accept rows dragged from its own playlist, and skip rows that don't exist anymore.
TEST_F(PlaylistTest, QueueDropOnlyAcceptsExistingRowsOfOwnPlaylist) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));

  // Rows dragged from another playlist are other songs, so they are not queued.
  Playlist other_playlist(nullptr, nullptr, nullptr, nullptr, tagger_client_, 2);
  other_playlist.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s) << MakeMockItemP(u"B"_s) << MakeMockItemP(u"C"_s) << MakeMockItemP(u"D"_s) << MakeMockItemP(u"E"_s));
  {
    ScopedPtr<QMimeData> mimedata(other_playlist.mimeData(QModelIndexList() << other_playlist.index(4, 0)));
    ASSERT_TRUE(mimedata);
    EXPECT_FALSE(playlist_.queue()->dropMimeData(mimedata.get(), Qt::CopyAction, -1, 0, QModelIndex()));
    EXPECT_EQ(0, playlist_.queue()->rowCount(QModelIndex()));
  }

  // Data without the process ID is not accepted, even with the pointer of this playlist, it could come from another instance.
  {
    QByteArray rows_data;
    QDataStream stream(&rows_data, QIODevice::WriteOnly);
    const Playlist *playlist = &playlist_;
    stream.writeRawData(reinterpret_cast<const char*>(&playlist), sizeof(&playlist));
    stream << (QList<int>() << 0);
    QMimeData mimedata;
    mimedata.setData(QLatin1String(Playlist::kRowsMimetype), rows_data);
    EXPECT_FALSE(playlist_.queue()->dropMimeData(&mimedata, Qt::CopyAction, -1, 0, QModelIndex()));
    EXPECT_EQ(0, playlist_.queue()->rowCount(QModelIndex()));
  }

  // Rows of its own playlist that were removed during the drag are skipped, the others are queued.
  {
    ScopedPtr<QMimeData> mimedata(playlist_.mimeData(QModelIndexList() << playlist_.index(0, 0) << playlist_.index(2, 0)));
    ASSERT_TRUE(mimedata);
    ASSERT_TRUE(playlist_.removeRows(1, 2, QModelIndex()));
    ASSERT_EQ(1, playlist_.rowCount(QModelIndex()));
    EXPECT_TRUE(playlist_.queue()->dropMimeData(mimedata.get(), Qt::CopyAction, -1, 0, QModelIndex()));
    EXPECT_EQ(1, playlist_.queue()->rowCount(QModelIndex()));
    EXPECT_TRUE(playlist_.queue()->ContainsSourceRow(0));
  }

}

// Regression test: moving queued rows must put them before the row they are dropped on, counting from before they are taken out.
TEST_F(PlaylistTest, QueueMove) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"0"_s) << MakeMockItemP(u"1"_s) << MakeMockItemP(u"2"_s) << MakeMockItemP(u"3"_s) << MakeMockItemP(u"4"_s));

  Queue *queue = playlist_.queue();
  const auto queued_source_rows = [queue]() {
    QList<int> rows;
    for (int i = 0; i < queue->rowCount(QModelIndex()); ++i) {
      rows << queue->mapToSource(queue->index(i, 0)).row();
    }
    return rows;
  };
  const auto reset_queue = [this, queue]() {
    queue->Clear();
    QModelIndexList source_indexes;
    for (int i = 0; i < playlist_.rowCount(QModelIndex()); ++i) {
      source_indexes << playlist_.index(i, 0);
    }
    queue->ToggleTracks(source_indexes);
  };

  reset_queue();
  ASSERT_EQ(QList<int>() << 0 << 1 << 2 << 3 << 4, queued_source_rows());

  // Dropping rows right before the row after them changes nothing.
  queue->Move(QList<int>() << 0 << 1 << 2, 3);
  EXPECT_EQ(QList<int>() << 0 << 1 << 2 << 3 << 4, queued_source_rows());

  // Dropping a row on itself changes nothing.
  queue->Move(QList<int>() << 2, 2);
  EXPECT_EQ(QList<int>() << 0 << 1 << 2 << 3 << 4, queued_source_rows());

  queue->Move(QList<int>() << 0 << 2, 4);
  EXPECT_EQ(QList<int>() << 1 << 3 << 0 << 2 << 4, queued_source_rows());

  reset_queue();
  queue->Move(QList<int>() << 3 << 4, 1);
  EXPECT_EQ(QList<int>() << 0 << 3 << 4 << 1 << 2, queued_source_rows());

  reset_queue();
  queue->Move(QList<int>() << 1, -1);
  EXPECT_EQ(QList<int>() << 0 << 2 << 3 << 4 << 1, queued_source_rows());

  reset_queue();
  queue->MoveUp(QList<int>() << 2);
  EXPECT_EQ(QList<int>() << 0 << 2 << 1 << 3 << 4, queued_source_rows());

  reset_queue();
  queue->MoveDown(QList<int>() << 2);
  EXPECT_EQ(QList<int>() << 0 << 1 << 3 << 2 << 4, queued_source_rows());

}

// Regression test: a queued track which was played while it wasn't the first in the queue stayed in the queue, so it was played again when it was next in the queue.
TEST_F(PlaylistTest, PlayedTrackIsRemovedFromQueue) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Zero"_s) << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  playlist_.queue()->ToggleTracks(QModelIndexList() << playlist_.index(3, 0) << playlist_.index(1, 0));
  ASSERT_EQ(2, playlist_.queue()->rowCount(QModelIndex()));
  ASSERT_EQ(3, playlist_.next_row());

  // The second queued track is played, like when it's double-clicked.
  playlist_.set_current_row(1);
  EXPECT_EQ(1, playlist_.queue()->rowCount(QModelIndex()));
  EXPECT_FALSE(playlist_.queue()->ContainsSourceRow(1));
  EXPECT_EQ(-1, playlist_.data(playlist_.index(1, 0), Playlist::Role_QueuePosition).toInt());
  EXPECT_EQ(0, playlist_.data(playlist_.index(3, 0), Playlist::Role_QueuePosition).toInt());
  EXPECT_EQ(3, playlist_.next_row());

  // The first queued track is played next, then the queue is empty, and the track after it is played.
  playlist_.set_current_row(playlist_.next_row());
  EXPECT_TRUE(playlist_.queue()->is_empty());
  EXPECT_EQ(-1, playlist_.next_row());

}

// Regression test: restarting the playing track removed it from the queue, when it was queued to be played again later.
TEST_F(PlaylistTest, RestartedTrackStaysInQueue) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Zero"_s) << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s));
  playlist_.set_current_row(0);
  playlist_.queue()->ToggleTracks(QModelIndexList() << playlist_.index(2, 0) << playlist_.index(0, 0));
  ASSERT_EQ(2, playlist_.queue()->rowCount(QModelIndex()));

  // The playing track is restarted, like with Previous, or when it's double-clicked.
  playlist_.set_current_row(0);
  EXPECT_EQ(2, playlist_.queue()->rowCount(QModelIndex()));
  EXPECT_EQ(1, playlist_.data(playlist_.index(0, 0), Playlist::Role_QueuePosition).toInt());
  EXPECT_EQ(2, playlist_.next_row());

  // It's played again after the track before it in the queue.
  playlist_.set_current_row(playlist_.next_row());
  ASSERT_EQ(0, playlist_.next_row());
  playlist_.set_current_row(playlist_.next_row());
  EXPECT_EQ(0, playlist_.current_row());
  EXPECT_TRUE(playlist_.queue()->is_empty());

  // When it's first in the queue, playing it again is its turn in the queue.
  playlist_.queue()->ToggleTracks(QModelIndexList() << playlist_.index(0, 0));
  ASSERT_EQ(0, playlist_.next_row());
  playlist_.set_current_row(playlist_.next_row());
  EXPECT_TRUE(playlist_.queue()->is_empty());

}

// Regression test: the queue markers of each queued track must be updated, the queued tracks are not in order in the playlist, so one range from the first to the last could be reversed, and was ignored.
// The tracks after added or removed ones get a new queue position, so they must be updated too.
TEST_F(PlaylistTest, QueueMarkersUpdatedForEachQueuedTrack) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Zero"_s) << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s) << MakeMockItemP(u"Four"_s) << MakeMockItemP(u"Five"_s));
  playlist_.queue()->ToggleTracks(QModelIndexList() << playlist_.index(4, 0) << playlist_.index(1, 0) << playlist_.index(5, 0));
  ASSERT_EQ(3, playlist_.queue()->rowCount(QModelIndex()));

  // Returns the rows updated by the spied dataChanged signals, and fails for reversed ranges.
  const auto updated_rows = [](const QSignalSpy &spy) {
    QSet<int> rows;
    for (const QList<QVariant> &arguments : spy) {
      const QModelIndex top_left = arguments.at(0).toModelIndex();
      const QModelIndex bottom_right = arguments.at(1).toModelIndex();
      EXPECT_LE(top_left.row(), bottom_right.row());
      for (int row = top_left.row(); row <= bottom_right.row(); ++row) {
        rows << row;
      }
    }
    return rows;
  };

  QSignalSpy spy(&playlist_, &Playlist::dataChanged);

  // Add two tracks to the front of the queue, in reverse order of the playlist, all queued tracks get a new position.
  playlist_.queue()->InsertFirst(QModelIndexList() << playlist_.index(3, 0) << playlist_.index(0, 0));
  ASSERT_EQ(5, playlist_.queue()->rowCount(QModelIndex()));
  EXPECT_EQ(QSet<int>() << 3 << 0 << 4 << 1 << 5, updated_rows(spy));

  // Remove a track from the middle of the queue, the removed track and the tracks after it are updated.
  spy.clear();
  playlist_.queue()->ToggleTracks(QModelIndexList() << playlist_.index(4, 0));
  ASSERT_EQ(4, playlist_.queue()->rowCount(QModelIndex()));
  EXPECT_EQ(QSet<int>() << 4 << 1 << 5, updated_rows(spy));

}

// Regression test: removing the items that are not queued must keep the current and queued items, and clear the undo stack.
TEST_F(PlaylistTest, RemoveItemsNotInQueueKeepsCurrentAndQueuedAndClearsUndoStack) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s) << MakeMockItemP(u"Four"_s) << MakeMockItemP(u"Five"_s));
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Six"_s));
  playlist_.undo_stack()->undo();
  ASSERT_EQ(5, playlist_.rowCount(QModelIndex()));
  ASSERT_TRUE(playlist_.undo_stack()->canUndo());
  ASSERT_TRUE(playlist_.undo_stack()->canRedo());

  playlist_.set_current_row(1);
  playlist_.queue()->ToggleTracks(QModelIndexList() << playlist_.index(3, 0));
  ASSERT_TRUE(playlist_.queue()->ContainsSourceRow(3));

  CallRemoveItemsNotInQueue();

  ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"Two"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"Four"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(0, playlist_.current_row());
  EXPECT_TRUE(playlist_.queue()->ContainsSourceRow(1));

  EXPECT_FALSE(playlist_.undo_stack()->canUndo());
  EXPECT_FALSE(playlist_.undo_stack()->canRedo());

}

// Regression test: when every item is either current or queued, nothing is removed, so the undo stack must be kept.
TEST_F(PlaylistTest, RemoveItemsNotInQueueKeepsUndoStackWhenNothingRemoved) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s));
  ASSERT_TRUE(playlist_.undo_stack()->canUndo());

  playlist_.set_current_row(0);
  playlist_.queue()->ToggleTracks(QModelIndexList() << playlist_.index(1, 0));
  ASSERT_TRUE(playlist_.queue()->ContainsSourceRow(1));

  CallRemoveItemsNotInQueue();

  ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));
  EXPECT_TRUE(playlist_.undo_stack()->canUndo());

}

// Removing scattered rows is one undo step, the consecutive rows are removed separately, but in one undo step.
TEST_F(PlaylistTest, ScatteredRemovalIsOneUndoStep) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s) << MakeMockItemP(u"Four"_s) << MakeMockItemP(u"Five"_s));
  const QPersistentModelIndex two_p(playlist_.index(1, 0));
  const int undo_count = playlist_.undo_stack()->count();

  QList<int> rows = QList<int>() << 0 << 2 << 4;
  ASSERT_TRUE(CallRemoveRows(rows));
  ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(undo_count + 1, playlist_.undo_stack()->count());
  EXPECT_EQ(u"remove 3 songs"_s, playlist_.undo_stack()->undoText());
  EXPECT_EQ(0, two_p.row());

  playlist_.undo_stack()->undo();
  ASSERT_EQ(5, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"One"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"Two"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(u"Three"_s, TitleAt(playlist_, 2));
  EXPECT_EQ(u"Four"_s, TitleAt(playlist_, 3));
  EXPECT_EQ(u"Five"_s, TitleAt(playlist_, 4));
  EXPECT_EQ(1, two_p.row());

}

// When one of the parts of a scattered removal is too big to undo, the whole removal can't be undone, also not the parts removed after it.
TEST_F(PlaylistTest, ScatteredRemovalTooBigToUndoClearsUndoStack) {

  PlaylistItemPtrList items;
  const int count = Playlist::kUndoItemLimit + 10;
  for (int i = 0; i < count; ++i) {
    items << MakeMockItemP(QString::number(i));
  }
  playlist_.InsertItems(items);

  // The rows at the end are removed first, then the first row.
  QList<int> rows = QList<int>() << 0;
  for (int row = 2; row < Playlist::kUndoItemLimit + 3; ++row) rows << row;
  ASSERT_TRUE(CallRemoveRows(rows));
  ASSERT_EQ(count - Playlist::kUndoItemLimit - 2, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"1"_s, TitleAt(playlist_, 0));

  EXPECT_FALSE(playlist_.undo_stack()->canUndo());
  EXPECT_FALSE(playlist_.undo_stack()->canRedo());
  EXPECT_EQ(0, playlist_.undo_stack()->count());

}

// Rows which are not consecutive are removed and undone in one layout change, instead of a removal for each part, which moved all the rows after it and updated the views each time.
TEST_F(PlaylistTest, ScatteredRemovalIsOneLayoutChange) {

  PlaylistItemPtrList items;
  for (const QString &title : {u"A"_s, u"B"_s, u"C"_s, u"D"_s, u"E"_s, u"F"_s}) {
    items << MakeMockItemP(title);
  }
  playlist_.InsertItems(items);
  playlist_.set_current_row(3);
  playlist_.queue()->ToggleTracks(QModelIndexList() << playlist_.index(0, 0) << playlist_.index(1, 0));
  const QPersistentModelIndex e_index(playlist_.index(4, 0));
  const QPersistentModelIndex f_index(playlist_.index(5, 0));
  const int undo_count = playlist_.undo_stack()->count();

  QSignalSpy rows_removed_spy(&playlist_, &Playlist::rowsRemoved);
  QSignalSpy rows_inserted_spy(&playlist_, &Playlist::rowsInserted);
  QSignalSpy layout_changed_spy(&playlist_, &Playlist::layoutChanged);
  QSignalSpy playlist_changed_spy(&playlist_, &Playlist::PlaylistChanged);

  ASSERT_TRUE(playlist_.removeRows(QList<int>() << 4 << 0 << 2));
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"B"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"D"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(u"F"_s, TitleAt(playlist_, 2));
  EXPECT_EQ(0, rows_removed_spy.count());
  EXPECT_EQ(1, layout_changed_spy.count());
  EXPECT_EQ(1, playlist_changed_spy.count());
  EXPECT_EQ(undo_count + 1, playlist_.undo_stack()->count());
  EXPECT_EQ(u"remove 3 songs"_s, playlist_.undo_stack()->undoText());
  EXPECT_EQ(1, playlist_.current_row());
  EXPECT_FALSE(e_index.isValid());
  EXPECT_EQ(2, f_index.row());
  EXPECT_EQ(QList<int>() << 0 << 1 << 2, VirtualOrder());
  // The removed row is removed from the queue.
  EXPECT_EQ(1, playlist_.queue()->rowCount());
  EXPECT_TRUE(playlist_.queue()->ContainsSourceRow(0));

  playlist_.undo_stack()->undo();
  ASSERT_EQ(6, playlist_.rowCount(QModelIndex()));
  for (int row = 0; row < items.count(); ++row) {
    EXPECT_EQ(items[row], playlist_.item_at(row));
  }
  EXPECT_EQ(0, rows_inserted_spy.count());
  EXPECT_EQ(2, layout_changed_spy.count());
  EXPECT_EQ(2, playlist_changed_spy.count());
  EXPECT_EQ(3, playlist_.current_row());
  EXPECT_EQ(5, f_index.row());
  EXPECT_EQ(QList<int>() << 0 << 1 << 2 << 3 << 4 << 5, VirtualOrder());

  playlist_.undo_stack()->redo();
  ASSERT_EQ(3, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"B"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"D"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(u"F"_s, TitleAt(playlist_, 2));
  EXPECT_EQ(0, rows_removed_spy.count());

}

// With shuffle, removing and undoing rows which are not consecutive keeps the shuffle order of the other rows.
TEST_F(PlaylistTest, ScatteredRemovalWithShuffleKeepsOrder) {

  PlaylistItemPtrList items;
  for (int i = 0; i < 6; ++i) {
    items << MakeMockItemP(QString::number(i));
  }
  playlist_.InsertItems(items);

  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);
  playlist_.set_current_row(2);

  // Shuffle order 4, 0, 2 (current), 5, 1, 3.
  SetVirtualOrder(QList<int>() << 4 << 0 << 2 << 5 << 1 << 3, 2);

  // Row 4 is before the current track in the shuffle order, row 1 is after it.
  ASSERT_TRUE(playlist_.removeRows(QList<int>() << 1 << 4));
  ASSERT_EQ(4, playlist_.rowCount(QModelIndex()));
  ASSERT_EQ(1, playlist_.current_row());

  // The rows of the items 0, 2, 3 and 5 are now 0, 1, 2 and 3.
  EXPECT_EQ(QList<int>() << 0 << 1 << 3 << 2, VirtualOrder());
  EXPECT_EQ(items[5], playlist_.item_at(playlist_.next_row()));

  // The items are inserted again after the current track in the shuffle order.
  playlist_.undo_stack()->undo();
  ASSERT_EQ(6, playlist_.rowCount(QModelIndex()));
  ASSERT_EQ(2, playlist_.current_row());
  const QList<int> virtual_order = VirtualOrder();
  EXPECT_EQ(QList<int>() << 0 << 1 << 2 << 3 << 4 << 5, Sorted(virtual_order));
  EXPECT_EQ(QList<int>() << 0 << 2, virtual_order.first(2));
  EXPECT_LT(virtual_order.indexOf(5), virtual_order.indexOf(3));

}

// Removing many rows at once, with and without undo, keeps the current row on the same item.
TEST_F(PlaylistTest, RemoveManyRowsKeepsCurrentItem) {

  PlaylistItemPtrList items;
  const int count = Playlist::kUndoItemLimit + 100;
  for (int i = 0; i < count; ++i) {
    items << MakeMockItemP(QString::number(i));
  }
  playlist_.InsertItems(items);
  playlist_.set_current_row(count - 10);

  // Too many rows to keep in the undo stack.
  ASSERT_TRUE(playlist_.removeRows(10, Playlist::kUndoItemLimit + 50));
  ASSERT_EQ(count - Playlist::kUndoItemLimit - 50, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"9"_s, TitleAt(playlist_, 9));
  EXPECT_EQ(QString::number(Playlist::kUndoItemLimit + 60), TitleAt(playlist_, 10));
  EXPECT_EQ(items[count - 10], playlist_.current_item());

  // Few enough rows to keep in the undo stack.
  const int rows_before = playlist_.rowCount(QModelIndex());
  ASSERT_TRUE(playlist_.removeRows(2, 5));
  ASSERT_EQ(rows_before - 5, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(items[count - 10], playlist_.current_item());
  playlist_.undo_stack()->undo();
  ASSERT_EQ(rows_before, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"2"_s, TitleAt(playlist_, 2));
  EXPECT_EQ(items[count - 10], playlist_.current_item());

}

// With shuffle, sorting and moving rows must keep the shuffled play order on the same items.
TEST_F(PlaylistTest, ReorderWithShuffleKeepsShuffleOrder) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"4"_s) << MakeMockItemP(u"3"_s) << MakeMockItemP(u"2"_s) << MakeMockItemP(u"1"_s) << MakeMockItemP(u"0"_s));
  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);
  SetVirtualOrder(QList<int>() << 3 << 0 << 4 << 1 << 2, -1);

  const auto shuffle_order_titles = [this]() {
    QStringList titles;
    const QList<int> virtual_order = VirtualOrder();
    for (const int row : virtual_order) titles << TitleAt(playlist_, row);
    return titles;
  };
  const QStringList expected_titles = QStringList() << u"1"_s << u"4"_s << u"0"_s << u"3"_s << u"2"_s;
  ASSERT_EQ(expected_titles, shuffle_order_titles());

  // Sort, which reorders all rows.
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  ASSERT_EQ(u"0"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(expected_titles, shuffle_order_titles());

  // Move rows within the playlist, and undo the move.
  const QModelIndexList source_indexes = QModelIndexList() << playlist_.index(0, 0) << playlist_.index(2, 0);
  ScopedPtr<QMimeData> mimedata(playlist_.mimeData(source_indexes));
  ASSERT_TRUE(mimedata);
  ASSERT_TRUE(playlist_.dropMimeData(mimedata.get(), Qt::MoveAction, 5, 0, QModelIndex()));
  ASSERT_EQ(u"1"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(expected_titles, shuffle_order_titles());
  playlist_.undo_stack()->undo();
  ASSERT_EQ(u"0"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(expected_titles, shuffle_order_titles());

}

// Updating the metadata of an item must update the row the item is at after rows were inserted, removed or reordered.
TEST_F(PlaylistTest, UpdateItemMetadataAfterRowsChanged) {

  const auto make_item = [](const QString &title) {
    Song song;
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl::fromLocalFile(u"/music/"_s + title + u".mp3"_s));
    return PlaylistItemPtr(std::make_shared<SongPlaylistItem>(song));
  };
  const auto changed_metadata = [](const PlaylistItemPtr &item, const QString &title) {
    Song song = item->OriginalMetadata();
    song.set_title(title);
    return song;
  };

  const PlaylistItemPtr item_a = make_item(u"A"_s);
  playlist_.InsertItems(PlaylistItemPtrList() << item_a << make_item(u"B"_s) << make_item(u"C"_s));

  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::DescendingOrder);
  ASSERT_EQ(item_a, playlist_.item_at(2));
  EXPECT_TRUE(playlist_.UpdateItemMetadata(item_a, changed_metadata(item_a, u"A2"_s), false));
  EXPECT_EQ(u"A2"_s, TitleAt(playlist_, 2));

  playlist_.InsertItems(PlaylistItemPtrList() << make_item(u"D"_s), 0);
  ASSERT_EQ(item_a, playlist_.item_at(3));
  EXPECT_TRUE(playlist_.UpdateItemMetadata(item_a, changed_metadata(item_a, u"A3"_s), false));
  EXPECT_EQ(u"A3"_s, TitleAt(playlist_, 3));
  EXPECT_EQ(u"D"_s, TitleAt(playlist_, 0));

  ASSERT_TRUE(playlist_.removeRows(0, 2));
  ASSERT_EQ(item_a, playlist_.item_at(1));
  EXPECT_TRUE(playlist_.UpdateItemMetadata(item_a, changed_metadata(item_a, u"A4"_s), false));
  EXPECT_EQ(u"A4"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(u"B"_s, TitleAt(playlist_, 0));

  // An item that is not in the playlist is not updated.
  const PlaylistItemPtr item_e = make_item(u"E"_s);
  EXPECT_FALSE(playlist_.UpdateItemMetadata(item_e, changed_metadata(item_e, u"E2"_s), false));
  // Neither is a null item.
  EXPECT_FALSE(playlist_.UpdateItemMetadata(PlaylistItemPtr(), changed_metadata(item_e, u"E3"_s), false));

}

// Regression test: clearing an empty playlist added an undo step which did nothing, and removed the steps which could be redone.
TEST_F(PlaylistTest, ClearingEmptyPlaylistKeepsUndoStack) {

  playlist_.Clear();
  EXPECT_EQ(0, playlist_.undo_stack()->count());

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s));
  playlist_.undo_stack()->undo();
  ASSERT_EQ(0, playlist_.rowCount());

  playlist_.Clear();
  ASSERT_TRUE(playlist_.undo_stack()->canRedo());
  playlist_.undo_stack()->redo();
  EXPECT_EQ(2, playlist_.rowCount());

  // Clearing a playlist with songs can still be undone.
  playlist_.Clear();
  EXPECT_EQ(0, playlist_.rowCount());
  EXPECT_EQ(2, playlist_.undo_stack()->count());
  playlist_.undo_stack()->undo();
  EXPECT_EQ(2, playlist_.rowCount());

}

// Regression test: dropping songs where they already are added an undo step which did nothing, and removed the steps which could be redone.
TEST_F(PlaylistTest, DroppingRowsInPlaceKeepsUndoStack) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s) << MakeMockItemP(u"Four"_s));
  playlist_.removeRows(3, 1);
  playlist_.undo_stack()->undo();
  const QStringList titles = QStringList() << u"One"_s << u"Two"_s << u"Three"_s << u"Four"_s;
  ASSERT_EQ(titles, PlaylistTitles(playlist_));
  ASSERT_EQ(2, playlist_.undo_stack()->count());

  // Above and below the song, in the middle of several songs, and the last song at the end.
  MoveRows(QList<int>() << 1, 1);
  MoveRows(QList<int>() << 1, 2);
  MoveRows(QList<int>() << 0 << 1 << 2, 1);
  MoveRows(QList<int>() << 3, -1);
  EXPECT_EQ(titles, PlaylistTitles(playlist_));
  EXPECT_EQ(2, playlist_.undo_stack()->count());

  ASSERT_TRUE(playlist_.undo_stack()->canRedo());
  playlist_.undo_stack()->redo();
  EXPECT_EQ(QStringList() << u"One"_s << u"Two"_s << u"Three"_s, PlaylistTitles(playlist_));

}

// Regression test: shuffling an empty playlist added an undo step which did nothing, and removed the steps which could be redone.
TEST_F(PlaylistTest, ShufflingEmptyPlaylistKeepsUndoStack) {

  playlist_.Shuffle();
  EXPECT_EQ(0, playlist_.undo_stack()->count());

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s));
  playlist_.undo_stack()->undo();
  ASSERT_EQ(0, playlist_.rowCount());

  playlist_.Shuffle();
  ASSERT_TRUE(playlist_.undo_stack()->canRedo());
  playlist_.undo_stack()->redo();
  EXPECT_EQ(2, playlist_.rowCount());

}

// Regression test: the URLs of dragged songs were in the order the songs were selected, so other programs got them in another order than the playlist.
TEST_F(PlaylistTest, DraggedUrlsAreInPlaylistOrder) {

  const QStringList titles = QStringList() << u"One"_s << u"Two"_s << u"Three"_s << u"Four"_s;
  PlaylistItemPtrList items;
  for (const QString &title : titles) items << MakeStreamItem(title);
  playlist_.InsertItems(items);

  // Select the rows in another order, like when clicking them with Ctrl.
  QItemSelectionModel selection_model(playlist_.filter());
  for (const int row : {3, 0, 2}) {
    selection_model.select(playlist_.filter()->index(row, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
  }

  const ScopedPtr<QMimeData> mimedata(playlist_.filter()->mimeData(selection_model.selectedIndexes()));
  ASSERT_TRUE(mimedata);
  EXPECT_EQ(QList<QUrl>() << items[0]->OriginalUrl() << items[2]->OriginalUrl() << items[3]->OriginalUrl(), mimedata->urls());

}

// The Playlists panel uses this to not drop rows on the playlist they were dragged from, it compared with the playing playlist before, so nothing could be dropped on it.
TEST_F(PlaylistTest, IsDraggedFromThisPlaylist) {

  Playlist other_playlist(nullptr, nullptr, nullptr, nullptr, tagger_client_, 2);
  other_playlist.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Other"_s));
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s));

  ScopedPtr<QMimeData> own_mimedata(playlist_.mimeData(QModelIndexList() << playlist_.index(0, 0)));
  ASSERT_TRUE(own_mimedata);
  EXPECT_TRUE(playlist_.IsDraggedFromThisPlaylist(own_mimedata.get()));
  EXPECT_FALSE(other_playlist.IsDraggedFromThisPlaylist(own_mimedata.get()));

  ScopedPtr<QMimeData> other_mimedata(other_playlist.mimeData(QModelIndexList() << other_playlist.index(0, 0)));
  ASSERT_TRUE(other_mimedata);
  EXPECT_FALSE(playlist_.IsDraggedFromThisPlaylist(other_mimedata.get()));

  // Songs or files dragged from elsewhere are not playlist rows.
  QMimeData url_mimedata;
  url_mimedata.setUrls(QList<QUrl>() << QUrl::fromLocalFile(u"/tmp/song.flac"_s));
  EXPECT_FALSE(playlist_.IsDraggedFromThisPlaylist(&url_mimedata));

}

// Reading the dragged rows is shared with checking the source playlist, rows dragged from another playlist are still copied.
TEST_F(PlaylistTest, CopyRowsFromAnotherPlaylistAfterReadingSource) {

  Playlist other_playlist(nullptr, nullptr, nullptr, nullptr, tagger_client_, 2);
  other_playlist.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s));
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Destination"_s));

  ScopedPtr<QMimeData> mimedata(other_playlist.mimeData(QModelIndexList() << other_playlist.index(1, 0)));
  ASSERT_TRUE(mimedata);
  ASSERT_FALSE(playlist_.IsDraggedFromThisPlaylist(mimedata.get()));
  ASSERT_TRUE(playlist_.dropMimeData(mimedata.get(), Qt::CopyAction, -1, 0, QModelIndex()));

  ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"Two"_s, playlist_.data(playlist_.index(1, static_cast<int>(Playlist::Column::Title))));
  EXPECT_EQ(2, other_playlist.rowCount(QModelIndex()));

}

// Regression test: smart playlists have no URLs, so the view rejected them before the playlist got the drop, since the playlist didn't accept their format.
TEST_F(PlaylistTest, SmartPlaylistDropIsAccepted) {

  // The smart playlists model only sets the smart playlist format.
  PlaylistGeneratorMimeData mimedata{PlaylistGeneratorPtr()};
  mimedata.setData(QLatin1String(PlaylistGeneratorMimeData::kMimeType), QByteArray("0"));
  ASSERT_FALSE(mimedata.hasUrls());

  EXPECT_TRUE(playlist_.canDropMimeData(&mimedata, Qt::CopyAction, -1, 0, QModelIndex()));

}

// Regression test: playlist rows without the process ID were taken as dragged in this process, the pointer to the source playlist could be from another instance, and was used.
TEST_F(PlaylistTest, DropOfRowsWithoutProcessIdIsRejected) {

  Playlist other_playlist(nullptr, nullptr, nullptr, nullptr, tagger_client_, 2);
  other_playlist.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s));
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s));

  // The pointers are valid here, so the test doesn't crash if the data is used.
  const auto rows_data_without_pid = [](const Playlist *source_playlist) {
    QByteArray rows_data;
    QDataStream stream(&rows_data, QIODevice::WriteOnly);
    stream.writeRawData(reinterpret_cast<const char*>(&source_playlist), sizeof(&source_playlist));
    stream << (QList<int>() << 0);
    return rows_data;
  };

  QMimeData other_mimedata;
  other_mimedata.setData(QLatin1String(Playlist::kRowsMimetype), rows_data_without_pid(&other_playlist));
  EXPECT_FALSE(playlist_.dropMimeData(&other_mimedata, Qt::CopyAction, -1, 0, QModelIndex()));
  EXPECT_EQ(1, playlist_.rowCount(QModelIndex()));

  QMimeData own_mimedata;
  own_mimedata.setData(QLatin1String(Playlist::kRowsMimetype), rows_data_without_pid(&playlist_));
  EXPECT_FALSE(playlist_.IsDraggedFromThisPlaylist(&own_mimedata));

  // Data which ends in the pointer is rejected too.
  QMimeData truncated_mimedata;
  truncated_mimedata.setData(QLatin1String(Playlist::kRowsMimetype), rows_data_without_pid(&other_playlist).left(2));
  EXPECT_FALSE(playlist_.dropMimeData(&truncated_mimedata, Qt::CopyAction, -1, 0, QModelIndex()));
  EXPECT_EQ(1, playlist_.rowCount(QModelIndex()));

}

// Regression test: when the process ID was the same, like for an instance in another sandbox, the pointer in the data was used, although the data wasn't from this instance.
TEST_F(PlaylistTest, DropOfRowsWithSameProcessIdFromOtherInstanceIsRejected) {

  Playlist other_playlist(nullptr, nullptr, nullptr, nullptr, tagger_client_, 2);
  other_playlist.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s));
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s));

  // The pointers are valid here, so the test doesn't crash if the data is used.
  for (const Playlist *source_playlist : {&other_playlist, &playlist_}) {
    const qint64 pid = QCoreApplication::applicationPid();
    QByteArray rows_data;
    QDataStream stream(&rows_data, QIODevice::WriteOnly);
    stream.writeRawData(reinterpret_cast<const char*>(&source_playlist), sizeof(&source_playlist));
    stream << (QList<int>() << 0);
    stream.writeRawData(reinterpret_cast<const char*>(&pid), sizeof(pid));
    QMimeData mimedata;
    mimedata.setData(QLatin1String(Playlist::kRowsMimetype), rows_data);

    EXPECT_FALSE(playlist_.IsDraggedFromThisPlaylist(&mimedata));
    EXPECT_FALSE(playlist_.dropMimeData(&mimedata, Qt::CopyAction, -1, 0, QModelIndex()));
    EXPECT_FALSE(playlist_.queue()->dropMimeData(&mimedata, Qt::CopyAction, -1, 0, QModelIndex()));
  }

  ASSERT_EQ(2, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(u"One"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"Two"_s, TitleAt(playlist_, 1));
  EXPECT_EQ(0, playlist_.queue()->rowCount(QModelIndex()));

}

// Regression test: the dragged rows were the rows from when the drag started, a dynamic playlist removes the oldest history row when the track changes, so the song after the dragged song was copied.
TEST_F(PlaylistTest, DropAfterRowsChangedCopiesDraggedSong) {

  Playlist other_playlist(nullptr, nullptr, nullptr, nullptr, tagger_client_, 2);
  other_playlist.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s) << MakeMockItemP(u"B"_s) << MakeMockItemP(u"C"_s));

  ScopedPtr<QMimeData> mimedata(other_playlist.mimeData(QModelIndexList() << other_playlist.index(1, 0)));
  ASSERT_TRUE(mimedata);
  ASSERT_TRUE(other_playlist.removeRows(0, 1, QModelIndex()));

  ASSERT_TRUE(playlist_.dropMimeData(mimedata.get(), Qt::CopyAction, -1, 0, QModelIndex()));
  EXPECT_EQ(QStringList() << u"B"_s, PlaylistTitles(playlist_));

}

// Moving to another playlist after the rows changed moves the dragged song, and removes it from the source playlist, not the song after it.
TEST_F(PlaylistTest, MoveToAnotherPlaylistAfterRowsChanged) {

  Playlist other_playlist(nullptr, nullptr, nullptr, nullptr, tagger_client_, 2);
  other_playlist.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s) << MakeMockItemP(u"B"_s) << MakeMockItemP(u"C"_s) << MakeMockItemP(u"D"_s));

  ScopedPtr<QMimeData> mimedata(other_playlist.mimeData(QModelIndexList() << other_playlist.index(1, 0)));
  ASSERT_TRUE(mimedata);
  ASSERT_TRUE(other_playlist.removeRows(0, 1, QModelIndex()));

  ASSERT_TRUE(playlist_.dropMimeData(mimedata.get(), Qt::MoveAction, -1, 0, QModelIndex()));
  EXPECT_EQ(QStringList() << u"B"_s, PlaylistTitles(playlist_));
  EXPECT_EQ(QStringList() << u"C"_s << u"D"_s, PlaylistTitles(other_playlist));

}

// Moving rows within the playlist after the rows changed moves the dragged song.
TEST_F(PlaylistTest, MoveWithinPlaylistAfterRowsChanged) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s) << MakeMockItemP(u"B"_s) << MakeMockItemP(u"C"_s) << MakeMockItemP(u"D"_s) << MakeMockItemP(u"E"_s));

  ScopedPtr<QMimeData> mimedata(playlist_.mimeData(QModelIndexList() << playlist_.index(3, 0)));
  ASSERT_TRUE(mimedata);
  ASSERT_TRUE(playlist_.removeRows(0, 1, QModelIndex()));

  ASSERT_TRUE(playlist_.dropMimeData(mimedata.get(), Qt::MoveAction, 0, 0, QModelIndex()));
  EXPECT_EQ(QStringList() << u"D"_s << u"B"_s << u"C"_s << u"E"_s, PlaylistTitles(playlist_));

}

// Regression test: a dragged row which was removed during the drag was still used, which accessed a row past the end of the playlist.
TEST_F(PlaylistTest, DropOfRowRemovedDuringDragIsSkipped) {

  Playlist other_playlist(nullptr, nullptr, nullptr, nullptr, tagger_client_, 2);
  other_playlist.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s) << MakeMockItemP(u"B"_s) << MakeMockItemP(u"C"_s));

  ScopedPtr<QMimeData> mimedata(other_playlist.mimeData(QModelIndexList() << other_playlist.index(0, 0) << other_playlist.index(2, 0)));
  ASSERT_TRUE(mimedata);
  ASSERT_TRUE(other_playlist.removeRows(2, 1, QModelIndex()));

  ASSERT_TRUE(playlist_.dropMimeData(mimedata.get(), Qt::CopyAction, -1, 0, QModelIndex()));
  EXPECT_EQ(QStringList() << u"A"_s, PlaylistTitles(playlist_));

  // When all the dragged rows were removed, nothing is dropped.
  ASSERT_TRUE(other_playlist.removeRows(0, 1, QModelIndex()));
  EXPECT_FALSE(playlist_.dropMimeData(mimedata.get(), Qt::CopyAction, -1, 0, QModelIndex()));
  EXPECT_EQ(QStringList() << u"A"_s, PlaylistTitles(playlist_));

}

// Rows dragged from a playlist which was closed during the drag are not dropped.
TEST_F(PlaylistTest, DropAfterSourcePlaylistClosed) {

  ScopedPtr<Playlist> other_playlist(new Playlist(nullptr, nullptr, nullptr, nullptr, tagger_client_, 2));
  other_playlist->InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s));

  ScopedPtr<QMimeData> mimedata(other_playlist->mimeData(QModelIndexList() << other_playlist->index(0, 0)));
  ASSERT_TRUE(mimedata);
  other_playlist.reset();

  EXPECT_FALSE(playlist_.IsDraggedFromThisPlaylist(mimedata.get()));
  playlist_.dropMimeData(mimedata.get(), Qt::CopyAction, -1, 0, QModelIndex());
  EXPECT_EQ(0, playlist_.rowCount(QModelIndex()));

}

// The queue also queues the dragged song after the rows changed, not the song which is in its row now.
TEST_F(PlaylistTest, QueueDropAfterRowsChangedQueuesDraggedSong) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s) << MakeMockItemP(u"B"_s) << MakeMockItemP(u"C"_s) << MakeMockItemP(u"D"_s));

  ScopedPtr<QMimeData> mimedata(playlist_.mimeData(QModelIndexList() << playlist_.index(2, 0)));
  ASSERT_TRUE(mimedata);
  ASSERT_TRUE(playlist_.removeRows(0, 1, QModelIndex()));

  EXPECT_TRUE(playlist_.queue()->dropMimeData(mimedata.get(), Qt::CopyAction, -1, 0, QModelIndex()));
  ASSERT_EQ(1, playlist_.queue()->rowCount(QModelIndex()));
  EXPECT_TRUE(playlist_.queue()->ContainsSourceRow(1));
  EXPECT_FALSE(playlist_.queue()->ContainsSourceRow(2));

}

// Regression test: only removing tracks from the queue was notified, so adding or moving them didn't update the next and previous track for MPRIS.
TEST_F(PlaylistTest, QueueChangesAreNotified) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s) << MakeMockItemP(u"B"_s));
  QSignalSpy spy(&playlist_, &Playlist::QueueChanged);

  playlist_.queue()->ToggleTracks(QModelIndexList() << playlist_.index(0, 0) << playlist_.index(1, 0));
  EXPECT_GE(spy.count(), 1);

  spy.clear();
  playlist_.queue()->MoveUp(QList<int>() << 1);
  EXPECT_GE(spy.count(), 1);

  spy.clear();
  playlist_.queue()->Clear();
  EXPECT_GE(spy.count(), 1);

}

// The source rows of the queue, in the order of the queue.
QList<int> QueueSourceRows(const Queue *queue) {
  QList<int> rows;
  for (int row = 0; row < queue->rowCount(); ++row) {
    rows << queue->mapToSource(queue->index(row, 0)).row();
  }
  return rows;
}

// Regression test: each queued track was added on its own and updated all the tracks in the queue, and each update searched the whole queue and updated the total length, which was slow for large queues.
TEST_F(PlaylistTest, QueueChangesUpdateTracksTogether) {

  const int count = 100;
  PlaylistItemPtrList items;
  for (int i = 0; i < count; ++i) items << MakeMockItemP(QString::number(i), u"Artist"_s, u"Album"_s, 1000);
  playlist_.InsertItems(items);

  Queue *queue = playlist_.queue();
  QSignalSpy spy_data_changed(&playlist_, &Playlist::dataChanged);
  QSignalSpy spy_rows_inserted(queue, &Queue::rowsInserted);
  QSignalSpy spy_rows_removed(queue, &Queue::rowsRemoved);
  QSignalSpy spy_total_length(queue, &Queue::TotalLengthChanged);
  const auto clear_spies = [&]() {
    spy_data_changed.clear();
    spy_rows_inserted.clear();
    spy_rows_removed.clear();
    spy_total_length.clear();
  };

  QModelIndexList source_indexes;
  for (int i = 0; i < count; ++i) source_indexes << playlist_.index(i, 0);
  queue->ToggleTracks(source_indexes);
  EXPECT_EQ(count, queue->ItemCount());
  EXPECT_EQ(static_cast<quint64>(count) * 1000, queue->GetTotalLength());
  EXPECT_EQ(1, spy_rows_inserted.count());
  EXPECT_EQ(1, spy_data_changed.count());
  EXPECT_EQ(1, spy_total_length.count());

  // All the tracks get a new queue position.
  clear_spies();
  EXPECT_EQ(0, queue->TakeNext());
  EXPECT_EQ(static_cast<quint64>(count - 1) * 1000, queue->GetTotalLength());
  EXPECT_EQ(1, spy_data_changed.count());
  EXPECT_EQ(1, spy_total_length.count());

  // Removing queued tracks from the playlist.
  clear_spies();
  playlist_.removeRows(10, 20, QModelIndex());
  EXPECT_EQ(count - 21, queue->ItemCount());
  EXPECT_EQ(static_cast<quint64>(count - 21) * 1000, queue->GetTotalLength());
  EXPECT_EQ(1, spy_rows_removed.count());
  EXPECT_EQ(1, spy_total_length.count());

  // Removing tracks from the queue.
  clear_spies();
  queue->ToggleTracks(QModelIndexList() << playlist_.index(20, 0) << playlist_.index(21, 0) << playlist_.index(22, 0));
  EXPECT_EQ(count - 24, queue->ItemCount());
  EXPECT_EQ(static_cast<quint64>(count - 24) * 1000, queue->GetTotalLength());
  EXPECT_EQ(1, spy_rows_removed.count());
  EXPECT_EQ(1, spy_total_length.count());

  // Removing tracks which are not next to each other, the playlist is updated once.
  clear_spies();
  QList<int> scattered_rows;
  for (int row = 0; row < queue->ItemCount(); row += 2) scattered_rows << row;
  const int remaining = queue->ItemCount() - static_cast<int>(scattered_rows.count());
  QSignalSpy spy_queue_changed(&playlist_, &Playlist::QueueChanged);
  queue->Remove(scattered_rows);
  EXPECT_EQ(remaining, queue->ItemCount());
  EXPECT_EQ(static_cast<quint64>(remaining) * 1000, queue->GetTotalLength());
  EXPECT_EQ(1, spy_queue_changed.count());
  EXPECT_EQ(1, spy_total_length.count());

  clear_spies();
  queue->Clear();
  EXPECT_EQ(0U, queue->GetTotalLength());
  EXPECT_EQ(1, spy_total_length.count());

}

// Regression test: the total length was calculated from the whole queue for each updated track, which was slow when updating many tracks in a large queue.
TEST_F(PlaylistTest, QueueTotalLengthIsUpdatedOnceForUpdatedTracks) {

  const auto make_song = [](const int i, const qint64 length_nanosec) {
    Song song(Song::Source::LocalFile);
    song.Init(QString::number(i), u"Artist"_s, u"Album"_s, length_nanosec);
    song.set_url(QUrl::fromLocalFile(u"/music/%1.flac"_s.arg(i)));
    return song;
  };

  const int count = 50;
  SongList songs;
  SongList loaded_songs;
  for (int i = 0; i < count; ++i) {
    songs << make_song(i, 1000);
    loaded_songs << make_song(i, 3000);
  }
  playlist_.InsertSongs(songs);

  Queue *queue = playlist_.queue();
  QModelIndexList source_indexes;
  for (int i = 0; i < count; ++i) source_indexes << playlist_.index(i, 0);
  queue->ToggleTracks(source_indexes);
  ASSERT_EQ(static_cast<quint64>(count) * 1000, queue->GetTotalLength());

  QSignalSpy spy_data_changed(queue, &Queue::dataChanged);
  QSignalSpy spy_total_length(queue, &Queue::TotalLengthChanged);
  playlist_.UpdateItems(loaded_songs);
  EXPECT_EQ(count, spy_data_changed.count());
  EXPECT_EQ(0, spy_total_length.count());
  EXPECT_TRUE(QTest::qWaitFor([&spy_total_length]() { return !spy_total_length.isEmpty(); }));
  EXPECT_EQ(1, spy_total_length.count());
  EXPECT_EQ(static_cast<quint64>(count) * 3000, queue->GetTotalLength());

  // The total length is right at once when the queue changes too, and not updated again after that.
  spy_total_length.clear();
  Q_EMIT playlist_.dataChanged(playlist_.index(0, 0), playlist_.index(0, 0));
  EXPECT_EQ(0, queue->TakeNext());
  EXPECT_EQ(1, spy_total_length.count());
  EXPECT_EQ(static_cast<quint64>(count - 1) * 3000, queue->GetTotalLength());
  QTest::qWait(300);
  EXPECT_EQ(1, spy_total_length.count());

}

// Regression test: a queued track was only found by an index in the first column, so toggling it in another column, like when double-clicking it, added it to the queue again instead of removing it.
TEST_F(PlaylistTest, ToggleQueuedTrackInAnotherColumn) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s) << MakeMockItemP(u"B"_s));
  const int column = static_cast<int>(Playlist::Column::Artist);
  ASSERT_NE(0, column);

  playlist_.queue()->ToggleTracks(QModelIndexList() << playlist_.index(1, column));
  EXPECT_EQ(1, playlist_.queue()->ItemCount());
  EXPECT_TRUE(playlist_.queue()->ContainsSourceRow(1));

  playlist_.queue()->ToggleTracks(QModelIndexList() << playlist_.index(1, column));
  EXPECT_EQ(0, playlist_.queue()->ItemCount());

}

// The queue positions follow the queued tracks when the playlist and the queue change.
TEST_F(PlaylistTest, QueuePositionsAfterChanges) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"C"_s) << MakeMockItemP(u"A"_s) << MakeMockItemP(u"D"_s) << MakeMockItemP(u"B"_s));
  Queue *queue = playlist_.queue();

  const auto positions = [this]() {
    QMap<QString, int> ret;
    for (int row = 0; row < playlist_.rowCount(QModelIndex()); ++row) {
      const int position = playlist_.index(row, 0).data(Playlist::Role_QueuePosition).toInt();
      EXPECT_EQ(position != -1, playlist_.queue()->ContainsSourceRow(row));
      ret.insert(TitleAt(playlist_, row), position);
    }
    return ret;
  };
  using Positions = QMap<QString, int>;

  queue->ToggleTracks(QModelIndexList() << playlist_.index(2, 0) << playlist_.index(0, 0) << playlist_.index(3, 0));
  EXPECT_EQ((Positions{{u"A"_s, -1}, {u"B"_s, 2}, {u"C"_s, 1}, {u"D"_s, 0}}), positions());

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"E"_s), 0);
  EXPECT_EQ((Positions{{u"A"_s, -1}, {u"B"_s, 2}, {u"C"_s, 1}, {u"D"_s, 0}, {u"E"_s, -1}}), positions());

  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  EXPECT_EQ((Positions{{u"A"_s, -1}, {u"B"_s, 2}, {u"C"_s, 1}, {u"D"_s, 0}, {u"E"_s, -1}}), positions());

  queue->MoveUp(QList<int>() << 2);
  EXPECT_EQ((Positions{{u"A"_s, -1}, {u"B"_s, 1}, {u"C"_s, 2}, {u"D"_s, 0}, {u"E"_s, -1}}), positions());

  // B is in the queue already, so it's moved to the front, and E is added.
  queue->InsertFirst(QModelIndexList() << playlist_.index(4, 0) << playlist_.index(1, 0));
  EXPECT_EQ((Positions{{u"A"_s, -1}, {u"B"_s, 1}, {u"C"_s, 3}, {u"D"_s, 2}, {u"E"_s, 0}}), positions());

  // A is added and D is removed.
  queue->ToggleTracks(QModelIndexList() << playlist_.index(0, 0) << playlist_.index(3, 0));
  EXPECT_EQ((Positions{{u"A"_s, 3}, {u"B"_s, 1}, {u"C"_s, 2}, {u"D"_s, -1}, {u"E"_s, 0}}), positions());

  playlist_.removeRows(1, 1, QModelIndex());
  EXPECT_EQ((Positions{{u"A"_s, 2}, {u"C"_s, 1}, {u"D"_s, -1}, {u"E"_s, 0}}), positions());

}

// Regression test: rows dragged in the queue were the rows when the drag started, so another song was moved when the queue had changed during the drag.
TEST_F(PlaylistTest, QueueDragMovesDraggedItemWhenQueueChanged) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  Queue *queue = playlist_.queue();
  queue->ToggleTracks(QModelIndexList() << playlist_.index(0, 0) << playlist_.index(1, 0) << playlist_.index(2, 0));
  ASSERT_EQ(QList<int>() << 0 << 1 << 2, QueueSourceRows(queue));

  const std::unique_ptr<QMimeData> mimedata(queue->mimeData(QModelIndexList() << queue->index(0, 0)));
  queue->Move(QList<int>() << 2, 0);
  ASSERT_EQ(QList<int>() << 2 << 0 << 1, QueueSourceRows(queue));

  EXPECT_TRUE(queue->dropMimeData(mimedata.get(), Qt::MoveAction, -1, 0, QModelIndex()));

  EXPECT_EQ(QList<int>() << 2 << 1 << 0, QueueSourceRows(queue));

}

TEST_F(PlaylistTest, QueueDragOfRemovedItemDoesNothing) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  Queue *queue = playlist_.queue();
  queue->ToggleTracks(QModelIndexList() << playlist_.index(0, 0) << playlist_.index(1, 0) << playlist_.index(2, 0));

  const std::unique_ptr<QMimeData> mimedata(queue->mimeData(QModelIndexList() << queue->index(0, 0)));
  QList<int> removed_rows = QList<int>() << 0;
  queue->Remove(removed_rows);
  ASSERT_EQ(QList<int>() << 1 << 2, QueueSourceRows(queue));

  EXPECT_FALSE(queue->dropMimeData(mimedata.get(), Qt::MoveAction, -1, 0, QModelIndex()));

  EXPECT_EQ(QList<int>() << 1 << 2, QueueSourceRows(queue));

}

TEST_F(PlaylistTest, QueueDropOfRowsFromAnotherQueueIsIgnored) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s));
  Queue *queue = playlist_.queue();
  queue->ToggleTracks(QModelIndexList() << playlist_.index(0, 0) << playlist_.index(1, 0));

  Queue other_queue(&playlist_);
  other_queue.setSourceModel(&playlist_);
  other_queue.ToggleTracks(QModelIndexList() << playlist_.index(0, 0) << playlist_.index(1, 0));
  const std::unique_ptr<QMimeData> mimedata(other_queue.mimeData(QModelIndexList() << other_queue.index(1, 0)));

  EXPECT_FALSE(queue->dropMimeData(mimedata.get(), Qt::MoveAction, 0, 0, QModelIndex()));

  EXPECT_EQ(QList<int>() << 0 << 1, QueueSourceRows(queue));

}

// Regression test: rows from another instance were used without checking them, which crashed when they didn't exist here.
TEST_F(PlaylistTest, QueueDropOfRowsFromAnotherInstanceIsIgnored) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s));
  Queue *queue = playlist_.queue();
  queue->ToggleTracks(QModelIndexList() << playlist_.index(0, 0));

  const std::unique_ptr<QMimeData> own_mimedata(queue->mimeData(QModelIndexList() << queue->index(0, 0)));
  QMimeData other_instance_mimedata;
  const QString format = queue->mimeTypes().constFirst();
  ASSERT_TRUE(own_mimedata->hasFormat(format));
  QByteArray data;
  {
    QDataStream stream(&data, QIODevice::WriteOnly);
    stream << (QList<int>() << 99);
  }
  other_instance_mimedata.setData(format, data);

  EXPECT_FALSE(queue->dropMimeData(&other_instance_mimedata, Qt::MoveAction, 0, 0, QModelIndex()));

  EXPECT_EQ(QList<int>() << 0, QueueSourceRows(queue));

}

// Regression test: rows were removed one by one inside a layout change, rows which don't exist made the rows next to them be skipped, and duplicate rows removed another row.
TEST_F(PlaylistTest, QueueRemove) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"0"_s) << MakeMockItemP(u"1"_s) << MakeMockItemP(u"2"_s) << MakeMockItemP(u"3"_s) << MakeMockItemP(u"4"_s));

  Queue *queue = playlist_.queue();
  const auto queued_source_rows = [queue]() {
    QList<int> rows;
    for (int i = 0; i < queue->rowCount(QModelIndex()); ++i) {
      rows << queue->mapToSource(queue->index(i, 0)).row();
    }
    return rows;
  };
  const auto reset_queue = [this, queue]() {
    queue->Clear();
    QModelIndexList source_indexes;
    for (int i = 0; i < playlist_.rowCount(QModelIndex()); ++i) {
      source_indexes << playlist_.index(i, 0);
    }
    queue->ToggleTracks(source_indexes);
  };

  struct Removal {
    const char *description;
    QList<int> rows;
    QList<int> remaining_rows;
    // Rows next to each other are removed together.
    qsizetype removals;
  };
  const QList<Removal> removals = {
    {"Rows not in order", {3, 0, 1}, {2, 4}, 2},
    {"Duplicate rows", {1, 1, 3}, {0, 2, 4}, 2},
    {"A row after the last row", {5, 4}, {0, 1, 2, 3}, 1},
    {"A row before the first row", {0, -1}, {1, 2, 3, 4}, 1},
    {"Only rows which don't exist", {-1, 5}, {0, 1, 2, 3, 4}, 0},
  };
  for (const Removal &removal : removals) {
    SCOPED_TRACE(removal.description);
    reset_queue();
    ASSERT_EQ(QList<int>() << 0 << 1 << 2 << 3 << 4, queued_source_rows());
    QSignalSpy spy_layout_changed(queue, &Queue::layoutChanged);
    QSignalSpy spy_rows_removed(queue, &Queue::rowsRemoved);
    QList<int> rows = removal.rows;
    queue->Remove(rows);
    EXPECT_EQ(removal.remaining_rows, queued_source_rows());
    EXPECT_EQ(0, spy_layout_changed.count());
    EXPECT_EQ(removal.removals, spy_rows_removed.count());
    // Each removal signal is for rows which were removed.
    qsizetype removed_rows = 0;
    for (const QList<QVariant> &arguments : std::as_const(spy_rows_removed)) {
      EXPECT_LE(arguments.at(1).toInt(), arguments.at(2).toInt());
      removed_rows += arguments.at(2).toInt() - arguments.at(1).toInt() + 1;
    }
    EXPECT_EQ(5 - removal.remaining_rows.count(), removed_rows);
  }

}

// Writes the tags to the file, and returns the song read from the file.
Song WriteAndReadFile(const SharedPtr<TaggerClient> &tagger_client, const QString &filename, const Song &song) {
  if (!tagger_client->WriteFileBlocking(filename, song).success()) return Song();
  Song file_song;
  if (!tagger_client->ReadFileBlocking(filename, file_song).success()) return Song();
  return file_song;
}

// Regression test: editing a value in the playlist wrote all tags of the song in the playlist to the file, so tags changed in the file since the song was added, like in the tag editor, were written back with the old values.
// The file is read first now, and only the edited value is written.
TEST_F(PlaylistTest, EditWritesOnlyEditedValue) {

  TemporaryResource resource(u":/audio/strawberry.mp3"_s);
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(resource.fileName()));
  const Song playlist_song = WriteAndReadFile(tagger_client_, resource.fileName(), song);
  ASSERT_EQ(u"Album"_s, playlist_song.album());

  PlaylistItemPtr item = std::make_shared<SongPlaylistItem>(playlist_song, false);
  playlist_.InsertItems(PlaylistItemPtrList() << item, -1);

  // The album is changed in the file after the song was added to the playlist.
  Song changed_song = playlist_song;
  changed_song.set_album(u"Changed album"_s);
  ASSERT_EQ(u"Changed album"_s, WriteAndReadFile(tagger_client_, resource.fileName(), changed_song).album());

  ASSERT_TRUE(playlist_.setData(playlist_.index(0, static_cast<int>(Playlist::Column::Artist)), u"Edited artist"_s, Qt::EditRole));
  // The song is read from the file when the edit was written.
  ASSERT_TRUE(WaitFor([&item]() { return item->OriginalMetadata().album() == u"Changed album"_s; }));

  Song file_song;
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(resource.fileName(), file_song).success());
  EXPECT_EQ(u"Edited artist"_s, file_song.artist());
  EXPECT_EQ(u"Changed album"_s, file_song.album());
  EXPECT_EQ(u"Edited artist"_s, item->OriginalMetadata().artist());

  // The artist is changed in the file again, a later edit doesn't write the written edit again.
  Song changed_again_song = file_song;
  changed_again_song.set_artist(u"Changed artist"_s);
  ASSERT_EQ(u"Changed artist"_s, WriteAndReadFile(tagger_client_, resource.fileName(), changed_again_song).artist());
  ASSERT_TRUE(playlist_.setData(playlist_.index(0, static_cast<int>(Playlist::Column::Title)), u"Edited title"_s, Qt::EditRole));
  ASSERT_TRUE(WaitFor([&item]() { return item->OriginalMetadata().artist() == u"Changed artist"_s; }));
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(resource.fileName(), file_song).success());
  EXPECT_EQ(u"Changed artist"_s, file_song.artist());
  EXPECT_EQ(u"Edited title"_s, file_song.title());

}

// The same when setting a value from elsewhere, like when renumbering the tracks, without finishing an edit in the playlist.
TEST_F(PlaylistTest, SaveColumnValueWritesOnlyValue) {

  TemporaryResource resource(u":/audio/strawberry.mp3"_s);
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(resource.fileName()));
  song.set_track(1);
  const Song playlist_song = WriteAndReadFile(tagger_client_, resource.fileName(), song);
  ASSERT_EQ(1, playlist_song.track());

  PlaylistItemPtr item = std::make_shared<SongPlaylistItem>(playlist_song, false);
  playlist_.InsertItems(PlaylistItemPtrList() << item, -1);

  Song changed_song = playlist_song;
  changed_song.set_title(u"Changed title"_s);
  ASSERT_EQ(u"Changed title"_s, WriteAndReadFile(tagger_client_, resource.fileName(), changed_song).title());

  QSignalSpy spy_editing_finished(&playlist_, &Playlist::EditingFinished);
  ASSERT_TRUE(playlist_.SaveColumnValue(playlist_.index(0, 0), Playlist::Column::Track, 7));
  EXPECT_EQ(7, item->OriginalMetadata().track());
  ASSERT_TRUE(WaitFor([&item]() { return item->OriginalMetadata().title() == u"Changed title"_s; }));

  Song file_song;
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(resource.fileName(), file_song).success());
  EXPECT_EQ(7, file_song.track());
  EXPECT_EQ(u"Changed title"_s, file_song.title());
  // Setting all selected songs to the edited value is done when an edit is finished, so it's not finished for these.
  EXPECT_EQ(0, spy_editing_finished.count());

}

// Regression test: an edit was also finished after the song was read from the file again, then the selected songs were set to the value shown for the edited song, which is the artist when the album artist was removed.
// The edit is finished once now, with the value which was entered.
TEST_F(PlaylistTest, EditFinishedOnceWithEnteredValue) {

  TemporaryResource resource(u":/audio/strawberry.mp3"_s);
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(resource.fileName()));
  song.set_albumartist(u"Album artist"_s);
  const Song playlist_song = WriteAndReadFile(tagger_client_, resource.fileName(), song);
  ASSERT_EQ(u"Album artist"_s, playlist_song.albumartist());

  PlaylistItemPtr item = std::make_shared<SongPlaylistItem>(playlist_song, false);
  playlist_.InsertItems(PlaylistItemPtrList() << item, -1);

  // The title is changed in the file, so it's known when the song was read from the file again.
  Song changed_song = playlist_song;
  changed_song.set_title(u"Changed title"_s);
  ASSERT_EQ(u"Changed title"_s, WriteAndReadFile(tagger_client_, resource.fileName(), changed_song).title());

  const QModelIndex idx = playlist_.index(0, static_cast<int>(Playlist::Column::AlbumArtist));
  QSignalSpy spy_editing_finished(&playlist_, &Playlist::EditingFinished);
  ASSERT_TRUE(playlist_.setData(idx, QString(), Qt::EditRole));
  ASSERT_TRUE(WaitFor([&item]() { return item->OriginalMetadata().title() == u"Changed title"_s; }));

  // The artist is shown, but it's not the value of the edit.
  EXPECT_EQ(u"Artist"_s, idx.data().toString());
  ASSERT_EQ(1, spy_editing_finished.count());
  EXPECT_EQ(idx, spy_editing_finished.at(0).at(1).toModelIndex());
  EXPECT_EQ(QString(), spy_editing_finished.at(0).at(2).toString());

  Song file_song;
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(resource.fileName(), file_song).success());
  EXPECT_EQ(QString(), file_song.albumartist());

}

// A comment is shown on one line, but the value of the editor has the line breaks, so an unchanged comment is not an edit, and replacing the line breaks is.
TEST_F(PlaylistTest, EditCommentWithLineBreaks) {

  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl(u"http://example.com/stream"_s));
  song.set_comment(u"First line\nSecond line"_s);
  PlaylistItemPtr item = PlaylistItem::NewFromSong(song);
  playlist_.InsertItems(PlaylistItemPtrList() << item, -1);

  const QModelIndex idx = playlist_.index(0, static_cast<int>(Playlist::Column::Comment));
  ASSERT_EQ(u"First line Second line"_s, idx.data().toString());
  ASSERT_EQ(u"First line\nSecond line"_s, idx.data(Qt::EditRole).toString());

  QSignalSpy spy_editing_finished(&playlist_, &Playlist::EditingFinished);
  EXPECT_FALSE(playlist_.setData(idx, idx.data(Qt::EditRole), Qt::EditRole));
  EXPECT_EQ(0, spy_editing_finished.count());
  EXPECT_TRUE(playlist_.setData(idx, idx.data(), Qt::EditRole));
  EXPECT_EQ(1, spy_editing_finished.count());
  EXPECT_EQ(u"First line Second line"_s, item->OriginalMetadata().comment());

}

// Two edits right after each other, the file is read for the second edit before the first edit is written, the second write includes the first edit too.
TEST_F(PlaylistTest, EditsRightAfterEachOtherAreBothWritten) {

  TemporaryResource resource(u":/audio/strawberry.mp3"_s);
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(resource.fileName()));
  const Song playlist_song = WriteAndReadFile(tagger_client_, resource.fileName(), song);
  ASSERT_TRUE(playlist_song.is_valid());

  PlaylistItemPtr item = std::make_shared<SongPlaylistItem>(playlist_song, false);
  playlist_.InsertItems(PlaylistItemPtrList() << item, -1);

  ASSERT_TRUE(playlist_.setData(playlist_.index(0, static_cast<int>(Playlist::Column::Artist)), u"Edited artist"_s, Qt::EditRole));
  ASSERT_TRUE(playlist_.setData(playlist_.index(0, static_cast<int>(Playlist::Column::Title)), u"Edited title"_s, Qt::EditRole));

  // The edits are written, and the song is read from the file again.
  ASSERT_TRUE(WaitFor([this, &resource]() {
    Song file_song;
    return tagger_client_->ReadFileBlocking(resource.fileName(), file_song).success() && file_song.title() == u"Edited title"_s;
  }));
  QTest::qWait(200);

  Song file_song;
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(resource.fileName(), file_song).success());
  EXPECT_EQ(u"Edited artist"_s, file_song.artist());
  EXPECT_EQ(u"Edited title"_s, file_song.title());
  EXPECT_EQ(u"Edited artist"_s, item->OriginalMetadata().artist());
  EXPECT_EQ(u"Edited title"_s, item->OriginalMetadata().title());

}

// Regression test: the file was read with the song of the playlist as the starting point, and the tag reader only sets the optional values which have a tag, so a tag removed from the file since was written back.
TEST_F(PlaylistTest, EditKeepsTagRemovedFromFile) {

  TemporaryResource resource(u":/audio/strawberry.mp3"_s);
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(resource.fileName()));
  song.set_composer(u"Composer"_s);
  const Song playlist_song = WriteAndReadFile(tagger_client_, resource.fileName(), song);
  ASSERT_EQ(u"Composer"_s, playlist_song.composer());

  PlaylistItemPtr item = std::make_shared<SongPlaylistItem>(playlist_song, false);
  playlist_.InsertItems(PlaylistItemPtrList() << item, -1);

  // The composer is removed from the file after the song was added to the playlist.
  Song changed_song = playlist_song;
  changed_song.set_composer(QString());
  ASSERT_TRUE(WriteAndReadFile(tagger_client_, resource.fileName(), changed_song).composer().isEmpty());

  ASSERT_TRUE(playlist_.setData(playlist_.index(0, static_cast<int>(Playlist::Column::Artist)), u"Edited artist"_s, Qt::EditRole));
  ASSERT_TRUE(WaitFor([this, &resource]() {
    Song file_song;
    return tagger_client_->ReadFileBlocking(resource.fileName(), file_song).success() && file_song.artist() == u"Edited artist"_s;
  }));

  Song file_song;
  ASSERT_TRUE(tagger_client_->ReadFileBlocking(resource.fileName(), file_song).success());
  EXPECT_EQ(u"Edited artist"_s, file_song.artist());
  EXPECT_TRUE(file_song.composer().isEmpty());

}

// Regression test: when exiting, the tag reader stops reading files, and the file was read before the edited value was written, so an edit made then was not written.
TEST_F(PlaylistTest, EditWrittenWhenExiting) {

  TemporaryResource resource(u":/audio/strawberry.mp3"_s);
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(resource.fileName()));
  const Song playlist_song = WriteAndReadFile(tagger_client_, resource.fileName(), song);
  ASSERT_TRUE(playlist_song.is_valid());

  PlaylistItemPtr item = std::make_shared<SongPlaylistItem>(playlist_song, false);
  playlist_.InsertItems(PlaylistItemPtrList() << item, -1);

  tagger_client_->AbortReads();
  ASSERT_TRUE(playlist_.setData(playlist_.index(0, static_cast<int>(Playlist::Column::Artist)), u"Edited artist"_s, Qt::EditRole));

  EXPECT_TRUE(WaitFor([this, &resource]() {
    Song file_song;
    return tagger_client_->ReadFileBlocking(resource.fileName(), file_song).success() && file_song.artist() == u"Edited artist"_s;
  }));

}

// Regression test: a failed write was not reported when a newer edit was made before it completed, each write only has the value of its own edit now, so the failed edit was lost without an error.
TEST_F(PlaylistTest, FailedSaveReportedWhenNewerEditWasMade) {

  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(u"/tmp/does-not-need-to-exist.mp3"_s));
  PlaylistItemPtr item = std::make_shared<SongPlaylistItem>(song, false);
  playlist_.InsertItems(PlaylistItemPtrList() << item, -1);
  const QPersistentModelIndex idx(playlist_.index(0, static_cast<int>(Playlist::Column::Artist)));

  const quint64 generation_edit_one = item->BumpSaveGeneration();
  Song metadata_edit_two = item->OriginalMetadata();
  metadata_edit_two.set_title(u"Edited title"_s);
  item->BumpSaveGeneration();
  playlist_.UpdateItemMetadata(0, item, metadata_edit_two, false);

  QSignalSpy spy_error(&playlist_, &Playlist::Error);
  TaggerReplyPtr reply(new TaggerReply(song.url().toLocalFile()));
  reply->set_result(TaggerResult(TaggerResult::ErrorCode::FileSaveError));
  CallSaveItemComplete(reply, idx, item, generation_edit_one, song);

  EXPECT_EQ(1, spy_error.count());
  // The newer edit reconciles the song.
  EXPECT_EQ(u"Edited title"_s, item->OriginalMetadata().title());

}

// Regression test: when the playing song was removed, moving other songs lost the position, so the first song was played next.
TEST_F(PlaylistTest, MoveAfterRemovingCurrentKeepsPosition) {

  InsertAndRemoveCurrent(QStringList() << u"A"_s << u"B"_s << u"C"_s << u"D"_s << u"E"_s << u"F"_s, 2);
  if (HasFatalFailure()) return;
  // A, B, position, D, E, F.
  ASSERT_EQ(u"D"_s, NextTitle());

  // From after the position to the end: A, B, position, E, F, D.
  MoveRows(QList<int>() << 2, 5);
  EXPECT_EQ(u"E"_s, NextTitle());
  playlist_.undo_stack()->undo();
  EXPECT_EQ(u"D"_s, NextTitle());
  playlist_.undo_stack()->redo();
  EXPECT_EQ(u"E"_s, NextTitle());
  playlist_.undo_stack()->undo();

  // From before the position to after it: B, position, D, A, E, F.
  MoveRows(QList<int>() << 0, 3);
  EXPECT_EQ(u"D"_s, NextTitle());
  playlist_.undo_stack()->undo();
  EXPECT_EQ(u"D"_s, NextTitle());

  // From after the position to before it: F, A, B, position, D, E.
  MoveRows(QList<int>() << 4, 0);
  EXPECT_EQ(u"D"_s, NextTitle());
  playlist_.undo_stack()->undo();
  EXPECT_EQ(u"D"_s, NextTitle());

  // Rows from both sides to the end: B, position, E, F, A, D.
  MoveRows(QList<int>() << 0 << 2, 5);
  EXPECT_EQ(u"E"_s, NextTitle());
  playlist_.undo_stack()->undo();
  EXPECT_EQ(u"D"_s, NextTitle());

  // To the position, the moved song is played next: A, B, position, F, D, E.
  MoveRows(QList<int>() << 4, 2);
  EXPECT_EQ(u"F"_s, NextTitle());

}

// Regression test: when the playing song was removed, sorting the playlist lost the position, so the first song was played next.
TEST_F(PlaylistTest, SortAfterRemovingCurrentKeepsNextItem) {

  InsertAndRemoveCurrent(QStringList() << u"E"_s << u"B"_s << u"X"_s << u"C"_s << u"A"_s << u"D"_s, 2);
  if (HasFatalFailure()) return;
  ASSERT_EQ(u"C"_s, NextTitle());

  // A, B, position, C, D, E.
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  ASSERT_EQ(u"A"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"C"_s, NextTitle());
  playlist_.undo_stack()->undo();
  ASSERT_EQ(u"E"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"C"_s, NextTitle());

}

// Regression test: when the playing song was removed from the first row, the position was the same as when nothing was played, so sorting the playlist played the new first song next.
TEST_F(PlaylistTest, SortAfterRemovingCurrentAtFirstRowKeepsNextItem) {

  InsertAndRemoveCurrent(QStringList() << u"X"_s << u"C"_s << u"A"_s << u"B"_s, 0);
  if (HasFatalFailure()) return;
  ASSERT_EQ(u"C"_s, NextTitle());

  // A, B, position, C.
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  ASSERT_EQ(u"A"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"C"_s, NextTitle());
  playlist_.undo_stack()->undo();
  ASSERT_EQ(u"C"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"C"_s, NextTitle());

  // Undoing a shuffle.
  playlist_.Shuffle();
  playlist_.undo_stack()->undo();
  ASSERT_EQ(u"C"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"C"_s, NextTitle());

}

// After the playing song is removed, songs inserted or moved to where it was are played next, also when it was the first song, then that's the top of the playlist.
TEST_F(PlaylistTest, SongsPutWhereRemovedCurrentWasArePlayedNext) {

  InsertAndRemoveCurrent(QStringList() << u"X"_s << u"C"_s << u"A"_s << u"B"_s, 0);
  if (HasFatalFailure()) return;
  ASSERT_EQ(u"C"_s, NextTitle());

  // B, C, A.
  MoveRows(QList<int>() << 2, 0);
  if (HasFatalFailure()) return;
  ASSERT_EQ(u"B"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"B"_s, NextTitle());
  playlist_.undo_stack()->undo();
  ASSERT_EQ(u"C"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"C"_s, NextTitle());

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Y"_s), 0);
  ASSERT_EQ(u"Y"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"Y"_s, NextTitle());
  playlist_.undo_stack()->undo();
  ASSERT_EQ(u"C"_s, TitleAt(playlist_, 0));
  EXPECT_EQ(u"C"_s, NextTitle());

  // The same as when the removed song was not the first song.
  playlist_.Clear();
  InsertAndRemoveCurrent(QStringList() << u"P"_s << u"X"_s << u"C"_s, 1);
  if (HasFatalFailure()) return;
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Y"_s), 1);
  EXPECT_EQ(u"Y"_s, NextTitle());

}

// When the last song was removed while playing, there is no next song, so playing continues after the previous song.
TEST_F(PlaylistTest, SortAfterRemovingLastCurrentContinuesAfterPreviousItem) {

  InsertAndRemoveCurrent(QStringList() << u"C"_s << u"D"_s << u"A"_s << u"B"_s << u"X"_s, 4);
  if (HasFatalFailure()) return;
  ASSERT_EQ(QString(), NextTitle());

  // A, B, position, C, D.
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  EXPECT_EQ(u"C"_s, NextTitle());

}

// When nothing was played, the first song is still played first after sorting and moving.
TEST_F(PlaylistTest, SortAndMoveWhileStoppedStartsWithFirstItem) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"C"_s) << MakeMockItemP(u"A"_s) << MakeMockItemP(u"B"_s));
  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  EXPECT_EQ(u"A"_s, NextTitle());
  MoveRows(QList<int>() << 0, 3);
  EXPECT_EQ(u"B"_s, NextTitle());
  MoveRows(QList<int>() << 2, 0);
  EXPECT_EQ(u"A"_s, NextTitle());

}

// Regression test: with shuffle, sorting and moving after the playing song was removed started the shuffle order over, so songs were played again.
TEST_F(PlaylistTest, SortAndMoveAfterRemovingCurrentKeepsShufflePosition) {

  PlaylistItemPtrList items;
  for (const QString &title : {u"F"_s, u"E"_s, u"D"_s, u"C"_s, u"B"_s, u"A"_s}) items << MakeMockItemP(title);
  playlist_.InsertItems(items);
  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);
  playlist_.set_current_row(5);

  // Shuffle order C, F, A (current), E, B, D.
  SetVirtualOrder(QList<int>() << 3 << 0 << 5 << 1 << 4 << 2, 2);
  playlist_.removeRow(5);
  ASSERT_EQ(u"E"_s, NextTitle());

  playlist_.sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  EXPECT_EQ(u"E"_s, NextTitle());
  MoveRows(QList<int>() << 0, 4);
  EXPECT_EQ(u"E"_s, NextTitle());
  playlist_.undo_stack()->undo();
  EXPECT_EQ(u"E"_s, NextTitle());

  QStringList titles;
  const QList<int> rows = PlayNextRows(10);
  for (const int row : rows) titles << TitleAt(playlist_, row);
  EXPECT_EQ(QStringList() << u"E"_s << u"B"_s << u"D"_s, titles);

}

// Regression test: with album shuffle, adding songs after the playing song was removed started the shuffle order over, so songs were played again.
TEST_F(PlaylistTest, InsertAfterRemovingCurrentWithAlbumShuffleKeepsPlayedItems) {

  // The order of the albums is random.
  for (int round = 0; round < 20; ++round) {
    playlist_.Clear();
    playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::Albums);
    PlaylistItemPtrList items;
    for (const QString &album : {u"V"_s, u"W"_s, u"X"_s, u"Y"_s}) {
      for (int i = 1; i <= 3; ++i) items << MakeMockItemP(album + QString::number(i), u"Artist"_s, album);
    }
    playlist_.InsertItems(items);

    // The album V was played, and X1, X2 is playing.
    playlist_.set_current_row(7);
    SetVirtualOrder(QList<int>() << 0 << 1 << 2 << 6 << 7 << 8 << 3 << 4 << 5 << 9 << 10 << 11, 4);
    playlist_.removeRow(7);
    ASSERT_EQ(u"X3"_s, NextTitle());

    // Songs of a new album, and of the album of the removed song, at the start and between other songs.
    playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"Z1"_s, u"Artist"_s, u"Z"_s) << MakeMockItemP(u"Z2"_s, u"Artist"_s, u"Z"_s), 0);
    playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"X4"_s, u"Artist"_s, u"X"_s), -1);

    QStringList titles;
    const QList<int> rows = PlayNextRows(20);
    for (const int row : rows) titles << TitleAt(playlist_, row);
    ASSERT_EQ(10, titles.count()) << titles.join(u' ').toStdString();
    EXPECT_EQ(u"X3"_s, titles.at(0)) << titles.join(u' ').toStdString();
    EXPECT_EQ(u"X4"_s, titles.at(1)) << titles.join(u' ').toStdString();
    std::sort(titles.begin(), titles.end());
    EXPECT_EQ(QStringList() << u"W1"_s << u"W2"_s << u"W3"_s << u"X3"_s << u"X4"_s << u"Y1"_s << u"Y2"_s << u"Y3"_s << u"Z1"_s << u"Z2"_s, titles);
  }

}

// Regression test: when a dynamic playlist was started from stopped, no songs were added, so when the last song was started, there was no next song.
TEST_F(PlaylistTest, DynamicPlaylistStartedAfterStopGeneratesMore) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
  playlist.set_sequence(&sequence_);

  constexpr int kFuture = 3;
  SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
  const GeneratorReleaser generator_releaser(generator);
  generator->Release(100);
  playlist.InsertSmartPlaylist(generator);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == kFuture + 1; }));

  // Song 0 was played, then playback was stopped.
  playlist.set_current_row(0);
  playlist.set_current_row(-1);

  // Starting the same song again doesn't add songs.
  playlist.set_current_row(0);
  playlist.set_current_row(-1);
  EXPECT_EQ(0, DynamicItemsPending(playlist));
  EXPECT_EQ(kFuture + 1, playlist.rowCount());

  // The last song is started, it's moved after the history, and the other songs are still played.
  playlist.set_current_row(kFuture);
  EXPECT_EQ(1, playlist.current_row());
  EXPECT_EQ(u"Song 3"_s, TitleAt(playlist, 1));
  EXPECT_EQ(u"Song 1"_s, TitleAt(playlist, 2));
  EXPECT_EQ(2, playlist.next_row());
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 1 + 1 + kFuture; }));
  EXPECT_EQ(1, generator->requested());

}

// Regression test: playing a song in the history of a dynamic playlist made the history shorter, so the songs played after it were played again as the future.
TEST_F(PlaylistTest, DynamicPlaylistPlayingHistorySongContinuesWithFuture) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
  playlist.set_sequence(&sequence_);

  constexpr int kFuture = 3;
  SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
  const GeneratorReleaser generator_releaser(generator);
  generator->Release(100);
  playlist.InsertSmartPlaylist(generator);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == kFuture + 1; }));
  for (int row = 0; row < 3; ++row) {
    playlist.set_current_row(row);
  }
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 2 + 1 + kFuture; }));
  ASSERT_EQ(2, playlist.current_row());
  const int requested = generator->requested();

  // Song 0 is played again, it's moved after the history, and the songs after it are not played again.
  playlist.set_current_row(0);
  EXPECT_EQ(2, playlist.current_row());
  EXPECT_EQ(u"Song 1"_s, TitleAt(playlist, 0));
  EXPECT_EQ(u"Song 2"_s, TitleAt(playlist, 1));
  EXPECT_EQ(u"Song 0"_s, TitleAt(playlist, 2));
  EXPECT_EQ(3, playlist.next_row());
  EXPECT_EQ(u"Song 3"_s, TitleAt(playlist, playlist.next_row()));
  // The history is up to the playing song.
  EXPECT_EQ(3, playlist.dynamic_history_length());

  // The future is still full, so no songs are added.
  QTest::qWait(100);
  EXPECT_EQ(2 + 1 + kFuture, playlist.rowCount());
  EXPECT_EQ(requested, generator->requested());

}

// Regression test: since a song in the history of a dynamic playlist is moved after the history when it's played, Previous played the song it went back from again, after the songs played since the playlist was stopped.
TEST_F(PlaylistTest, DynamicPlaylistPreviousGoesBackInHistory) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
  playlist.set_sequence(&sequence_);

  constexpr int kFuture = 3;
  SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
  const GeneratorReleaser generator_releaser(generator);
  generator->Release(100);
  playlist.InsertSmartPlaylist(generator);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == kFuture + 1; }));
  for (int row = 0; row < 4; ++row) {
    playlist.set_current_row(row);
  }
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 3 + 1 + kFuture; }));

  // Stopped and played again, like Player::Stop(), then only the playing song was played since.
  playlist.set_current_row(-1);
  playlist.reset_played_indexes();
  playlist.set_current_row(3);
  ASSERT_EQ(u"Song 3"_s, TitleAt(playlist, playlist.current_row()));

  // Previous goes back in the history, one song at a time.
  for (const QString &title : {u"Song 2"_s, u"Song 1"_s, u"Song 0"_s}) {
    SCOPED_TRACE(title.toStdString());
    const int row = playlist.take_previous_row();
    ASSERT_NE(-1, row);
    playlist.set_current_row(row);
    EXPECT_EQ(title, TitleAt(playlist, playlist.current_row()));
  }

  // The songs after it are played again with Next.
  EXPECT_EQ(u"Song 1"_s, TitleAt(playlist, playlist.next_row()));

}

// Regression test: after Previous in a dynamic playlist, Next played a new song instead of the song it went back from.
TEST_F(PlaylistTest, DynamicPlaylistNextAfterPreviousPlaysSongWentBackFrom) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
  playlist.set_sequence(&sequence_);

  constexpr int kFuture = 3;
  SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
  const GeneratorReleaser generator_releaser(generator);
  generator->Release(100);
  playlist.InsertSmartPlaylist(generator);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == kFuture + 1; }));
  for (int row = 0; row < 4; ++row) {
    playlist.set_current_row(row);
  }
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 3 + 1 + kFuture; }));
  ASSERT_EQ(u"Song 3"_s, TitleAt(playlist, playlist.current_row()));

  const int previous_row = playlist.take_previous_row();
  ASSERT_NE(-1, previous_row);
  playlist.set_current_row(previous_row);
  ASSERT_EQ(u"Song 2"_s, TitleAt(playlist, playlist.current_row()));

  // Next plays the songs after it again, then the songs which were not played yet.
  for (const QString &title : {u"Song 3"_s, u"Song 4"_s}) {
    SCOPED_TRACE(title.toStdString());
    const int next_row = playlist.next_row();
    ASSERT_NE(-1, next_row);
    playlist.set_current_row(next_row);
    EXPECT_EQ(title, TitleAt(playlist, playlist.current_row()));
  }

}

// Regression test: when a dynamic playlist was stopped, sorting and shuffling also moved the history, so songs which were not played became part of the history, and were removed.
TEST_F(PlaylistTest, DynamicPlaylistStoppedKeepsHistoryWhenSortingAndShuffling) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
  playlist.set_sequence(&sequence_);

  constexpr int kFuture = 6;
  SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
  const GeneratorReleaser generator_releaser(generator);
  generator->Release(100);
  playlist.InsertSmartPlaylist(generator);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == kFuture + 1; }));
  playlist.set_current_row(0);
  playlist.set_current_row(1);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 1 + 1 + kFuture; }));
  playlist.set_current_row(-1);

  const auto titles = [&playlist]() {
    QStringList ret;
    for (int row = 0; row < playlist.rowCount(); ++row) ret << TitleAt(playlist, row);
    return ret;
  };

  playlist.sort(static_cast<int>(Playlist::Column::Title), Qt::DescendingOrder);
  EXPECT_EQ(QStringList() << u"Song 0"_s << u"Song 1"_s << u"Song 7"_s << u"Song 6"_s << u"Song 5"_s << u"Song 4"_s << u"Song 3"_s << u"Song 2"_s, titles());

  // The order is random.
  for (int i = 0; i < 20; ++i) {
    playlist.Shuffle();
    ASSERT_EQ(u"Song 0"_s, TitleAt(playlist, 0));
    ASSERT_EQ(u"Song 1"_s, TitleAt(playlist, 1));
  }
  EXPECT_EQ(1, playlist.last_played_row());

}

// Regression test: when the last played song of a dynamic playlist was removed, the songs played before it were no longer in the history, so no songs were added for the next song.
TEST_F(PlaylistTest, DynamicPlaylistKeepsHistoryWhenLastPlayedIsRemoved) {

  for (const bool stopped : {false, true}) {
    for (const bool consecutive : {false, true}) {
      SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
      Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
      playlist.set_sequence(&sequence_);

      constexpr int kFuture = 4;
      SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
      const GeneratorReleaser generator_releaser(generator);
      generator->Release(100);
      playlist.InsertSmartPlaylist(generator);
      ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == kFuture + 1; }));
      for (int row = 0; row < 4; ++row) playlist.set_current_row(row);
      ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 3 + 1 + kFuture; }));
      if (stopped) playlist.set_current_row(-1);

      // Song 2 and 3 are removed, or song 1 and 3.
      ASSERT_TRUE(playlist.removeRows(QList<int>() << (consecutive ? 2 : 1) << 3));
      ASSERT_EQ(1, playlist.last_played_row());
      EXPECT_EQ(2, playlist.dynamic_history_length());

      // Song 5 is started, it's moved after the history.
      ASSERT_EQ(u"Song 5"_s, TitleAt(playlist, 3));
      playlist.set_current_row(3);
      EXPECT_EQ(2, playlist.current_row());
      EXPECT_EQ(u"Song 5"_s, TitleAt(playlist, 2));
      EXPECT_EQ(u"Song 4"_s, TitleAt(playlist, 3));
      EXPECT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 2 + 1 + kFuture; }));

      // All songs are removed, so there is no history.
      playlist.Clear();
      EXPECT_EQ(-1, playlist.last_played_row());
    }
  }

}

// Regression test: when the filter hid the rest of a dynamic playlist, the end was reached, and the history was lost, so the played songs were moved after the next song played, and no songs were added.
TEST_F(PlaylistTest, DynamicPlaylistKeepsHistoryWhenEndIsReached) {

  SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
  Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
  playlist.set_sequence(&sequence_);

  constexpr int kFuture = 4;
  SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
  const GeneratorReleaser generator_releaser(generator);
  generator->Release(100);
  playlist.InsertSmartPlaylist(generator);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == kFuture + 1; }));
  for (int row = 0; row < 3; ++row) playlist.set_current_row(row);
  ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 2 + 1 + kFuture; }));

  // Only the playing song is shown, so there is no next song.
  playlist.filter()->SetFilterString(u"\"Song 2\""_s);
  ASSERT_EQ(1, playlist.filter()->rowCount());
  ASSERT_EQ(-1, playlist.next_row());

  // Like the player does at the end of the playlist.
  playlist.set_current_row(-1);
  playlist.reset_last_played();
  EXPECT_EQ(2, playlist.last_played_row());
  EXPECT_EQ(3, playlist.dynamic_history_length());

  // Song 5 is started, it's moved after the history, and a song is added.
  playlist.filter()->SetFilterString(QString());
  ASSERT_EQ(u"Song 5"_s, TitleAt(playlist, 5));
  playlist.set_current_row(5);
  EXPECT_EQ(3, playlist.current_row());
  EXPECT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 3 + 1 + kFuture; }));
  QStringList titles;
  for (int row = 0; row < playlist.rowCount(); ++row) titles << TitleAt(playlist, row);
  EXPECT_EQ(QStringList() << u"Song 0"_s << u"Song 1"_s << u"Song 2"_s << u"Song 5"_s << u"Song 3"_s << u"Song 4"_s << u"Song 6"_s << u"Song 7"_s, titles);

}

// Regression test: when several songs before the last played song were deleted from the collection, another song was the last played song in the restored playlist.
TEST_F(PlaylistTest, RestoredLastPlayedItemIsKeptWhenSeveralCollectionSongsWereDeleted) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  SharedPtr<Database> database = std::make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<PlaylistBackend> playlist_backend = std::make_shared<PlaylistBackend>(database, tagger_client_, nullptr);

  // Two songs before "Second" are deleted, "Second" was last played.
  const int playlist_id = SavePlaylistWithDeletedCollectionSong(&*playlist_backend, QStringList(), -1);
  ASSERT_NE(-1, playlist_id);
  PlaylistItemSaveData deleted_item_save_data;
  deleted_item_save_data.source = Song::Source::Collection;
  deleted_item_save_data.collection_id = 999;
  deleted_item_save_data.song = Song(Song::Source::Collection);
  PlaylistItemSaveDataList items_save_data;
  for (const QString &title : {QString(), u"First"_s, QString(), u"Second"_s, u"Third"_s}) {
    if (title.isEmpty()) {
      deleted_item_save_data.uuid = QUuid::createUuid();
      items_save_data << deleted_item_save_data;
    }
    else {
      items_save_data << MakeStreamItem(title)->CreateSaveData();
    }
  }
  playlist_backend->SavePlaylist(playlist_id, items_save_data, 3, nullptr);

  {
    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    WaitForRestoreFinished(&playlist);
    ASSERT_EQ(3, playlist.rowCount(QModelIndex()));
    ASSERT_EQ(1, playlist.last_played_row());
    EXPECT_EQ(u"Second"_s, TitleAt(playlist, playlist.last_played_row()));
  }

  database->Close();

}

// When the playing song finished loading, the bitrate received from the engine is kept, and the scrobble point is updated to the length.
TEST_F(PlaylistTest, UpdateItemsKeepsEngineMetadataOfCurrentItem) {

  const auto make_song = [](const QString &title, const qint64 length_nanosec) {
    Song song(Song::Source::CDDA);
    song.Init(title, u"Artist"_s, u"Album"_s, length_nanosec);
    song.set_url(QUrl(u"cdda://1"_s));
    song.set_filetype(Song::FileType::CDDA);
    return song;
  };
  constexpr qint64 kSecond = 1'000'000'000LL;

  playlist_.InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(make_song(u"Track 1"_s, 0)), -1);
  playlist_.set_current_row(0);
  Song stream_song = playlist_.current_item()->EffectiveMetadata();
  stream_song.set_bitrate(1411);
  playlist_.UpdateItemMetadata(0, playlist_.current_item(), stream_song, true);
  const QUuid uuid = playlist_.current_item()->uuid();
  const qint64 scrobble_point = playlist_.scrobble_point_nanosec();

  QSignalSpy spy_song_changed(&playlist_, &Playlist::CurrentSongChanged);
  playlist_.UpdateItems(SongList() << make_song(u"Title"_s, 100 * kSecond));

  EXPECT_EQ(1, spy_song_changed.count());
  EXPECT_EQ(u"Title"_s, playlist_.current_item_metadata().title());
  EXPECT_EQ(1411, playlist_.current_item_metadata().bitrate());
  EXPECT_NE(scrobble_point, playlist_.scrobble_point_nanosec());
  EXPECT_EQ(50 * kSecond, playlist_.scrobble_point_nanosec());
  EXPECT_EQ(uuid, playlist_.current_item()->uuid());
  EXPECT_EQ(0, playlist_.IndexByUuId(uuid));

}

// Regression test: when the end of the playlist was reached, the last played item was reset, but this was not saved, so after a restart the last item was the last played item again.
TEST_F(PlaylistTest, ResetLastPlayedIsSaved) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  SharedPtr<Database> database = std::make_shared<Database>(nullptr, nullptr, temp_dir.filePath(u"strawberry.db"_s));
  SharedPtr<PlaylistBackend> playlist_backend = std::make_shared<PlaylistBackend>(database, tagger_client_, nullptr);
  const int playlist_id = playlist_backend->CreatePlaylist(u"Playlist"_s, QString());
  ASSERT_NE(-1, playlist_id);

  {
    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    WaitForRestoreFinished(&playlist);
    playlist.InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"First"_s) << MakeStreamItem(u"Second"_s));
    playlist.set_current_row(1);
    playlist.SavePending();
    QCoreApplication::processEvents();
    ASSERT_EQ(1, playlist_backend->GetPlaylist(playlist_id).last_played);

    // Like the player does at the end of the playlist.
    playlist.set_current_row(-1);
    playlist.reset_last_played();
    EXPECT_EQ(-1, playlist.last_played_row());
    EXPECT_TRUE(playlist.has_pending_save());
    playlist.SavePending();
    QCoreApplication::processEvents();
    EXPECT_EQ(-1, playlist_backend->GetPlaylist(playlist_id).last_played);
    EXPECT_EQ(2, playlist_backend->GetPlaylistItems(playlist_id).count());

    // There is nothing to save when it's already reset.
    playlist.reset_last_played();
    EXPECT_FALSE(playlist.has_pending_save());
  }

  {
    Playlist playlist(nullptr, nullptr, playlist_backend, nullptr, tagger_client_, playlist_id);
    WaitForRestoreFinished(&playlist);
    ASSERT_EQ(2, playlist.rowCount(QModelIndex()));
    EXPECT_EQ(-1, playlist.last_played_row());
  }

  database->Close();

}

// Regression test: when the playing song was removed and the removal was undone, the song was played again after it finished.
TEST_F(PlaylistTest, UndoRemoveCurrentContinuesAfterIt) {

  PlaylistItemPtrList items;
  for (const QString &title : {u"One"_s, u"Two"_s, u"Three"_s, u"Four"_s, u"Five"_s}) items << MakeMockItemP(title);
  playlist_.InsertItems(items);

  // The only removed song, the first of several, between others, with separate parts, and the first and last song in the playlist.
  const QList<std::pair<int, QList<int>>> removals = {{1, {1}}, {1, {1, 2}}, {2, {1, 2, 3}}, {2, {0, 2, 4}}, {0, {0}}, {4, {4}}};
  for (const std::pair<int, QList<int>> &removal : removals) {
    const int current_row = removal.first;
    SCOPED_TRACE(current_row);
    playlist_.set_current_row(-1);
    playlist_.set_current_row(current_row);

    // Also when it's redone and undone again.
    playlist_.removeRows(removal.second);
    for (int i = 0; i < 2; ++i) {
      playlist_.undo_stack()->undo();
      ASSERT_EQ(5, playlist_.rowCount());
      EXPECT_EQ(current_row == 4 ? -1 : current_row + 1, playlist_.next_row());
      EXPECT_EQ(current_row - 1, playlist_.previous_row());
      playlist_.undo_stack()->redo();
      ASSERT_EQ(5 - removal.second.count(), playlist_.rowCount());
    }
    playlist_.undo_stack()->undo();
  }

}

// Regression test: with shuffle, the restored song got a random position after the removed song, so it was played again.
TEST_F(PlaylistTest, UndoRemoveCurrentWithShuffleContinuesAfterIt) {

  PlaylistItemPtrList items;
  for (int i = 0; i < 6; ++i) items << MakeMockItemP(QString::number(i));
  playlist_.InsertItems(items);
  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::All);

  // The new position was random.
  for (int round = 0; round < 20; ++round) {
    playlist_.set_current_row(-1);
    playlist_.set_current_row(5);
    SetVirtualOrder(QList<int>() << 3 << 0 << 5 << 1 << 4 << 2, 2);
    playlist_.removeRow(5);
    playlist_.undo_stack()->undo();
    ASSERT_EQ(QList<int>() << 3 << 0 << 5 << 1 << 4 << 2, VirtualOrder());
    ASSERT_EQ(QList<int>() << 1 << 4 << 2, PlayNextRows(10));

    // The first song in the shuffle order, removed with a song that is not next to it.
    playlist_.set_current_row(-1);
    playlist_.set_current_row(3);
    SetVirtualOrder(QList<int>() << 3 << 0 << 5 << 1 << 4 << 2, 0);
    playlist_.removeRows(QList<int>() << 1 << 3);
    playlist_.undo_stack()->undo();
    ASSERT_EQ(3, VirtualOrder().first());
    ASSERT_EQ(QList<int>() << 0 << 1 << 2 << 4 << 5, Sorted(PlayNextRows(10)));
  }

}

// Regression test: with album shuffle, the restored song was played again with the rest of the album.
TEST_F(PlaylistTest, UndoRemoveCurrentWithAlbumShuffleContinuesAfterIt) {

  PlaylistItemPtrList items;
  for (const QString &album : {u"X"_s, u"Y"_s, u"Z"_s}) {
    for (int i = 1; i <= 3; ++i) items << MakeMockItemP(album + QString::number(i), u"Artist"_s, album);
  }
  playlist_.InsertItems(items);
  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::Albums);

  // The order of the albums is random.
  for (int round = 0; round < 20; ++round) {
    // The album Z and the song X1 were played, and X2 is playing.
    playlist_.set_current_row(-1);
    playlist_.set_current_row(1);
    SetVirtualOrder(QList<int>() << 6 << 7 << 8 << 0 << 1 << 2 << 3 << 4 << 5, 4);
    playlist_.removeRow(1);
    playlist_.undo_stack()->undo();
    ASSERT_EQ(QList<int>() << 2 << 3 << 4 << 5, PlayNextRows(20));
  }

}

#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
// Regression test: the filter was changed before the proxy model knew which rows were shown, so without a row mapping, like after it was invalidated, no signals were sent for the changed rows.
TEST_F(PlaylistTest, FilterChangeSendsRowSignals) {

  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"One"_s) << MakeMockItemP(u"Two"_s) << MakeMockItemP(u"Three"_s));
  PlaylistFilter *filter = playlist_.filter();
  QSignalSpy removed_spy(filter, &QAbstractItemModel::rowsRemoved);
  QSignalSpy inserted_spy(filter, &QAbstractItemModel::rowsInserted);

  // The rows before and after the shown row are removed.
  filter->invalidate();
  filter->SetFilterString(u"Two"_s);
  EXPECT_EQ(2, removed_spy.count());
  EXPECT_EQ(0, inserted_spy.count());
  EXPECT_EQ(1, filter->rowCount());

  removed_spy.clear();
  filter->invalidate();
  filter->SetFilterString(QString());
  EXPECT_EQ(0, removed_spy.count());
  EXPECT_EQ(2, inserted_spy.count());
  EXPECT_EQ(3, filter->rowCount());

}
#endif

// Regression test: undoing the removal of the playing song of a dynamic playlist didn't make it part of the history again, so it was played again after the next song.
TEST_F(PlaylistTest, UndoRemoveLastPlayedRestoresDynamicHistory) {

  for (const bool stopped : {false, true}) {
    for (const bool consecutive : {false, true}) {
      SCOPED_TRACE(stopped);
      SCOPED_TRACE(consecutive);
      SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
      Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
      playlist.set_sequence(&sequence_);

      constexpr int kFuture = 4;
      SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
      const GeneratorReleaser generator_releaser(generator);
      generator->Release(100);
      playlist.InsertSmartPlaylist(generator);
      ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == kFuture + 1; }));
      for (int row = 0; row < 4; ++row) playlist.set_current_row(row);
      ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 3 + 1 + kFuture; }));
      if (stopped) playlist.set_current_row(-1);

      // Song 3 is removed with song 2 or 1, then the song which is the last in the history after that.
      ASSERT_TRUE(playlist.removeRows(QList<int>() << (consecutive ? 2 : 1) << 3));
      ASSERT_EQ(1, playlist.last_played_row());
      ASSERT_TRUE(playlist.removeRow(1));
      ASSERT_EQ(0, playlist.last_played_row());

      playlist.undo_stack()->undo();
      EXPECT_EQ(1, playlist.last_played_row());
      playlist.undo_stack()->undo();
      EXPECT_EQ(3, playlist.last_played_row());
      playlist.undo_stack()->redo();
      EXPECT_EQ(1, playlist.last_played_row());
      playlist.undo_stack()->undo();
      EXPECT_EQ(3, playlist.last_played_row());
      EXPECT_EQ(4, playlist.dynamic_history_length());

      // The next song is played after the restored song, which is not played again.
      if (!stopped) {
        EXPECT_EQ(4, playlist.next_row());
      }
      playlist.set_current_row(4);
      EXPECT_EQ(4, playlist.current_row());
      EXPECT_EQ(u"Song 3"_s, TitleAt(playlist, 3));
      EXPECT_EQ(u"Song 4"_s, TitleAt(playlist, 4));
      EXPECT_EQ(u"Song 5"_s, TitleAt(playlist, playlist.next_row()));
      EXPECT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 4 + 1 + kFuture; }));
    }
  }

}

// Regression test: undoing the removal of the last played song didn't make it the last played song again, so after stopping, playing started with the first song.
TEST_F(PlaylistTest, UndoRemoveLastPlayedRestoresLastPlayed) {

  PlaylistItemPtrList items;
  for (const QString &title : {u"One"_s, u"Two"_s, u"Three"_s, u"Four"_s, u"Five"_s}) items << MakeMockItemP(title);
  playlist_.InsertItems(items);

  for (const QList<int> &rows : {QList<int>() << 2, QList<int>() << 1 << 2 << 3, QList<int>() << 0 << 2 << 4}) {
    SCOPED_TRACE(rows.count());
    playlist_.set_current_row(2);
    ASSERT_EQ(2, playlist_.last_played_row());
    playlist_.removeRows(rows);
    ASSERT_EQ(-1, playlist_.last_played_row());
    playlist_.set_current_row(-1);
    playlist_.undo_stack()->undo();
    EXPECT_EQ(2, playlist_.last_played_row());
  }

  // Another song was played after the song was removed.
  playlist_.set_current_row(2);
  playlist_.removeRow(2);
  playlist_.set_current_row(0);
  playlist_.undo_stack()->undo();
  ASSERT_EQ(5, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(0, playlist_.last_played_row());

  // The end of the playlist was reached after the song was removed.
  playlist_.set_current_row(4);
  playlist_.removeRow(4);
  playlist_.set_current_row(-1);
  playlist_.reset_last_played();
  playlist_.undo_stack()->undo();
  ASSERT_EQ(5, playlist_.rowCount(QModelIndex()));
  EXPECT_EQ(-1, playlist_.last_played_row());

}

// Regression test: with album and grouping shuffle, adding songs while a song was playing started the shuffle order over, so albums which were already played were played again.
TEST_F(PlaylistTest, InsertWithAlbumShuffleKeepsPlayedItems) {

  for (const PlaylistSequence::ShuffleMode shuffle_mode : {PlaylistSequence::ShuffleMode::Albums, PlaylistSequence::ShuffleMode::Grouping}) {
    SCOPED_TRACE(static_cast<int>(shuffle_mode));
    const auto make_item = [this, shuffle_mode](const QString &title) {
      const QString key = title.left(1);
      return shuffle_mode == PlaylistSequence::ShuffleMode::Albums ? MakeMockItemP(title, u"Artist"_s, key) : MakeMockItemWithGroupingP(title, key);
    };

    // The order of the albums is random.
    for (int round = 0; round < 20; ++round) {
      playlist_.Clear();
      playlist_.sequence()->SetShuffleMode(shuffle_mode);
      PlaylistItemPtrList items;
      for (const QString &key : {u"V"_s, u"W"_s, u"X"_s, u"Y"_s}) {
        for (int i = 1; i <= 3; ++i) items << make_item(key + QString::number(i));
      }
      playlist_.InsertItems(items);

      // V and X1 were played, and X2 is playing.
      playlist_.set_current_row(7);
      SetVirtualOrder(QList<int>() << 0 << 1 << 2 << 6 << 7 << 8 << 3 << 4 << 5 << 9 << 10 << 11, 4);

      // New songs at the start, a song of the playing album at the end, and undoing the removal of songs which are not next to each other.
      playlist_.InsertItems(PlaylistItemPtrList() << make_item(u"Z1"_s) << make_item(u"Z2"_s), 0);
      playlist_.InsertItems(PlaylistItemPtrList() << make_item(u"X4"_s), -1);
      ASSERT_EQ(u"W1"_s, TitleAt(playlist_, 5));
      ASSERT_EQ(u"Y1"_s, TitleAt(playlist_, 11));
      ASSERT_TRUE(playlist_.removeRows(QList<int>() << 5 << 11));
      playlist_.undo_stack()->undo();

      ASSERT_EQ(u"X2"_s, TitleAt(playlist_, playlist_.current_row()));
      EXPECT_EQ(u"X1"_s, TitleAt(playlist_, playlist_.previous_row()));

      QStringList titles;
      const QList<int> rows = PlayNextRows(20);
      for (const int row : rows) titles << TitleAt(playlist_, row);
      ASSERT_EQ(10, titles.count()) << titles.join(u' ').toStdString();
      EXPECT_EQ(u"X3"_s, titles.at(0)) << titles.join(u' ').toStdString();
      EXPECT_EQ(u"X4"_s, titles.at(1)) << titles.join(u' ').toStdString();
      // The albums are played one at a time, with the songs in order.
      for (const QString &first_title : {u"W1"_s, u"Y1"_s, u"Z1"_s}) {
        const qsizetype i = titles.indexOf(first_title);
        ASSERT_NE(-1, i) << titles.join(u' ').toStdString();
        EXPECT_EQ(first_title.left(1) + u'2', titles.value(i + 1)) << titles.join(u' ').toStdString();
      }
      std::sort(titles.begin(), titles.end());
      ASSERT_EQ(QStringList() << u"W1"_s << u"W2"_s << u"W3"_s << u"X3"_s << u"X4"_s << u"Y1"_s << u"Y2"_s << u"Y3"_s << u"Z1"_s << u"Z2"_s, titles);
    }
  }

}

// Regression test: editing a playing stream in the playlist only changed its saved metadata, the playlist and the current song kept the old value until another song was played.
TEST_F(PlaylistTest, EditingPlayingStreamIsShown) {

  Song song(Song::Source::Stream);
  song.Init(u"Station"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl(u"https://example.com/radio"_s));
  playlist_.InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(song));
  playlist_.set_current_row(0);
  const PlaylistItemPtr item = playlist_.current_item();
  const QModelIndex title_index = playlist_.index(0, static_cast<int>(Playlist::Column::Title));
  const QModelIndex genre_index = playlist_.index(0, static_cast<int>(Playlist::Column::Genre));

  QSignalSpy spy_song_changed(&playlist_, &Playlist::CurrentSongChanged);
  QSignalSpy spy_metadata_changed(&playlist_, &Playlist::CurrentSongMetadataChanged);
  QSignalSpy spy_editing_finished(&playlist_, &Playlist::EditingFinished);

  // The stream didn't send any metadata yet.
  ASSERT_FALSE(item->HasStreamMetadata());
  EXPECT_TRUE(playlist_.setData(title_index, u"My station"_s, Qt::EditRole));
  EXPECT_EQ(u"My station"_s, title_index.data(Qt::DisplayRole).toString());
  EXPECT_FALSE(item->HasStreamMetadata());
  EXPECT_EQ(1, spy_song_changed.count());

  Song stream_song = item->OriginalMetadata();
  stream_song.set_title(u"Playing now"_s);
  stream_song.set_stream_url(QUrl(u"https://example.com/resolved"_s));
  stream_song.set_bitrate(128);
  playlist_.UpdateItemMetadata(0, item, stream_song, true);
  spy_song_changed.clear();
  spy_metadata_changed.clear();

  // Only the edited value is changed, what is playing on the stream now is kept.
  EXPECT_TRUE(playlist_.setData(genre_index, u"Jazz"_s, Qt::EditRole));
  EXPECT_EQ(u"Jazz"_s, genre_index.data(Qt::DisplayRole).toString());
  EXPECT_EQ(1, spy_metadata_changed.count());
  EXPECT_EQ(u"Jazz"_s, playlist_.current_item_metadata().genre());
  EXPECT_EQ(u"Playing now"_s, playlist_.current_item_metadata().title());
  EXPECT_EQ(QUrl(u"https://example.com/resolved"_s), playlist_.current_item_metadata().stream_url());
  EXPECT_EQ(128, playlist_.current_item_metadata().bitrate());
  EXPECT_EQ(u"Jazz"_s, item->OriginalMetadata().genre());
  EXPECT_EQ(u"My station"_s, item->OriginalMetadata().title());

  // The title the station already has is shown too, instead of what is playing on the stream now.
  EXPECT_TRUE(playlist_.setData(title_index, u"My station"_s, Qt::EditRole));
  EXPECT_EQ(u"My station"_s, title_index.data(Qt::DisplayRole).toString());
  EXPECT_EQ(1, spy_song_changed.count());
  EXPECT_EQ(3, spy_editing_finished.count());

}

// Moving any rows to any position, and undoing and redoing it, moves the persistent indexes, the playing song and the shuffle order with the items.
TEST_F(PlaylistTest, MoveRowsToAllPositions) {

  constexpr int kCount = 6;
  PlaylistItemPtrList items;
  for (int i = 0; i < kCount; ++i) items << MakeMockItemP(QString::number(i));

  for (const PlaylistSequence::ShuffleMode shuffle_mode : {PlaylistSequence::ShuffleMode::Off, PlaylistSequence::ShuffleMode::All}) {
    playlist_.sequence()->SetShuffleMode(shuffle_mode);
    playlist_.Clear();
    playlist_.InsertItems(items);
    playlist_.set_current_row(2);
    const PlaylistItemPtr current_item = playlist_.current_item();

    QList<QPersistentModelIndex> indexes;
    for (int row = 0; row < kCount; ++row) indexes << QPersistentModelIndex(playlist_.index(row, row % 2));

    const auto shuffle_order = [this]() {
      PlaylistItemPtrList order;
      const QList<int> virtual_order = VirtualOrder();
      for (const int row : virtual_order) order << playlist_.item_at(row);
      return order;
    };
    const PlaylistItemPtrList original_shuffle_order = shuffle_order();

    const auto check = [&](const PlaylistItemPtrList &expected_items) {
      for (int row = 0; row < kCount; ++row) {
        ASSERT_EQ(expected_items[row], playlist_.item_at(row)) << row;
        ASSERT_EQ(items[row], playlist_.item_at(indexes[row].row())) << row;
        ASSERT_EQ(row % 2, indexes[row].column());
      }
      ASSERT_EQ(current_item, playlist_.current_item());
      if (shuffle_mode == PlaylistSequence::ShuffleMode::Off) {
        ASSERT_EQ(expected_items, shuffle_order());
      }
      else {
        ASSERT_EQ(original_shuffle_order, shuffle_order());
      }
    };

    // Each bit is a moved row.
    for (int moved = 1; moved < (1 << kCount); ++moved) {
      for (int pos = -1; pos <= kCount; ++pos) {
        SCOPED_TRACE(testing::Message() << "shuffle " << static_cast<int>(shuffle_mode) << " moved " << moved << " pos " << pos);
        QList<int> rows;
        PlaylistItemPtrList items_before;
        PlaylistItemPtrList items_moved;
        PlaylistItemPtrList items_after;
        for (int row = 0; row < kCount; ++row) {
          if (moved & (1 << row)) {
            rows << row;
            items_moved << items[row];
          }
          else if (pos == -1 || row < pos) {
            items_before << items[row];
          }
          else {
            items_after << items[row];
          }
        }
        const PlaylistItemPtrList expected_items = items_before + items_moved + items_after;

        const int undo_count = playlist_.undo_stack()->count();
        const int undo_index = playlist_.undo_stack()->index();
        MoveRows(rows, pos);
        check(expected_items);
        // Without a change, there is nothing to undo.
        if (expected_items == items) {
          ASSERT_EQ(undo_count, playlist_.undo_stack()->count());
          ASSERT_EQ(undo_index, playlist_.undo_stack()->index());
          continue;
        }
        ASSERT_EQ(undo_index + 1, playlist_.undo_stack()->index());
        playlist_.undo_stack()->undo();
        check(items);
        playlist_.undo_stack()->redo();
        check(expected_items);
        playlist_.undo_stack()->undo();
        check(items);
        if (HasFatalFailure()) return;
      }
    }
  }

}

// Moving any rows in the queue to any position moves the persistent indexes with the tracks.
TEST_F(PlaylistTest, QueueMoveRowsToAllPositions) {

  constexpr int kCount = 6;
  PlaylistItemPtrList items;
  for (int i = 0; i < kCount; ++i) items << MakeMockItemP(QString::number(i));
  playlist_.InsertItems(items);
  QModelIndexList source_indexes;
  for (int row = 0; row < kCount; ++row) source_indexes << playlist_.index(row, 0);
  Queue *queue = playlist_.queue();

  // Each bit is a moved row.
  for (int moved = 1; moved < (1 << kCount); ++moved) {
    for (int pos = -1; pos <= kCount; ++pos) {
      SCOPED_TRACE(testing::Message() << "moved " << moved << " pos " << pos);
      queue->Clear();
      queue->ToggleTracks(source_indexes);
      QList<QPersistentModelIndex> indexes;
      for (int row = 0; row < kCount; ++row) indexes << QPersistentModelIndex(queue->index(row, 0));

      QList<int> rows_before;
      QList<int> rows_moved;
      QList<int> rows_after;
      for (int row = 0; row < kCount; ++row) {
        if (moved & (1 << row)) {
          rows_moved << row;
        }
        else if (pos == -1 || row < pos) {
          rows_before << row;
        }
        else {
          rows_after << row;
        }
      }
      queue->Move(rows_moved, pos);

      const QList<int> expected_rows = rows_before + rows_moved + rows_after;
      ASSERT_EQ(expected_rows, QueueSourceRows(queue));
      for (int row = 0; row < kCount; ++row) {
        ASSERT_EQ(expected_rows.indexOf(row), indexes[row].row());
        ASSERT_EQ(expected_rows.indexOf(row), queue->PositionOf(playlist_.index(row, 0)));
      }
    }
  }

}

// Regression test: when songs finished loading, a song which was edited, but not written to the file and read again yet, got the tags from before the edit.
TEST_F(PlaylistTest, EditWhileLoadingIsKept) {

  TemporaryResource resource(u":/audio/strawberry.mp3"_s);
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl::fromLocalFile(resource.fileName()));
  // The song is loaded before the edit.
  const Song loaded_song = WriteAndReadFile(tagger_client_, resource.fileName(), song);
  ASSERT_EQ(u"Title"_s, loaded_song.title());

  Song unloaded_song(Song::Source::LocalFile);
  unloaded_song.InitFromFilePartial(resource.fileName(), QFileInfo(resource.fileName()));
  playlist_.InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(unloaded_song));
  const QModelIndex title_index = playlist_.index(0, static_cast<int>(Playlist::Column::Title));
  ASSERT_TRUE(playlist_.setData(title_index, u"Edited"_s, Qt::EditRole));
  playlist_.UpdateItems(SongList() << loaded_song);
  EXPECT_EQ(u"Edited"_s, title_index.data(Qt::DisplayRole).toString());

  // The file is read after the edit is written, which also loads the other tags.
  ASSERT_TRUE(WaitFor([this]() { return playlist_.item_at(0)->OriginalMetadata().album() == u"Album"_s; }));
  EXPECT_EQ(u"Edited"_s, title_index.data(Qt::DisplayRole).toString());
  EXPECT_TRUE(playlist_.item_at(0)->OriginalMetadata().init_from_file());

}

// Regression test: when songs finished loading, their items were replaced, so songs which were open in the tag editor were not updated when they were saved, and songs to skip were no longer skipped.
TEST_F(PlaylistTest, LoadedItemsCanStillBeUsed) {

  Song song(Song::Source::LocalFile);
  song.Init(u"song.mp3"_s, QString(), QString(), 0);
  song.set_url(QUrl::fromLocalFile(u"/tmp/does-not-need-to-exist.mp3"_s));

  // The song can have been added to the collection while it was loading, that needs another type of item.
  for (const Song::Source source : {Song::Source::LocalFile, Song::Source::Collection}) {
    SCOPED_TRACE(static_cast<int>(source));
    playlist_.Clear();
    playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"A"_s) << PlaylistItem::NewFromSong(song));
    const PlaylistItemPtr item = playlist_.item_at(1);
    playlist_.SkipTracks(QModelIndexList() << playlist_.index(1, 0));
    ASSERT_TRUE(item->GetShouldSkip());

    Song loaded_song = song;
    loaded_song.set_source(source);
    loaded_song.set_id(1);
    loaded_song.set_title(u"Loaded"_s);
    QSignalSpy spy_data_changed(&playlist_, &Playlist::dataChanged);
    playlist_.UpdateItems(SongList() << loaded_song);
    EXPECT_EQ(1, spy_data_changed.count());
    EXPECT_EQ(u"Loaded"_s, TitleAt(playlist_, 1));
    EXPECT_EQ(source == Song::Source::LocalFile, playlist_.item_at(1) == item);
    EXPECT_EQ(source, playlist_.item_at(1)->source());
    EXPECT_TRUE(playlist_.item_at(1)->GetShouldSkip());
    EXPECT_EQ(1, playlist_.row_of(item));
    EXPECT_EQ(source == Song::Source::Collection ? 1 : 0, playlist_.collection_items(Song::Source::Collection, 1).count());
  }

  const PlaylistItemPtr removed_item = playlist_.item_at(1);
  playlist_.removeRows(1, 1);
  EXPECT_EQ(-1, playlist_.row_of(removed_item));

}

// Regression test: when other songs added with a stream finished loading, the stream got the metadata it was added with, so edits, and what was playing on the stream, were lost.
TEST_F(PlaylistTest, UpdateItemsKeepsStreams) {

  Song song(Song::Source::Stream);
  song.Init(u"Station"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl(u"https://example.com/radio"_s));
  song.set_filetype(Song::FileType::Stream);
  playlist_.InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(song));
  playlist_.set_current_row(0);
  ASSERT_TRUE(playlist_.setData(playlist_.index(0, static_cast<int>(Playlist::Column::Title)), u"My station"_s, Qt::EditRole));
  Song stream_song = playlist_.current_item()->OriginalMetadata();
  stream_song.set_title(u"Playing now"_s);
  stream_song.set_stream_url(QUrl(u"https://example.com/resolved"_s));
  playlist_.UpdateItemMetadata(0, playlist_.current_item(), stream_song, true);

  QSignalSpy spy_song_changed(&playlist_, &Playlist::CurrentSongChanged);
  playlist_.UpdateItems(SongList() << song);
  EXPECT_EQ(u"Playing now"_s, playlist_.current_item_metadata().title());
  EXPECT_EQ(QUrl(u"https://example.com/resolved"_s), playlist_.current_item_metadata().stream_url());
  EXPECT_EQ(u"My station"_s, playlist_.current_item()->OriginalMetadata().title());
  EXPECT_EQ(0, spy_song_changed.count());

}

// Regression test: different songs without tags, or with only the filename while they were loading, were removed as duplicates of each other.
TEST_F(PlaylistTest, RemoveDuplicatesKeepsDifferentSongsWithoutTags) {

  const auto make_song = [](const QString &filename, const QString &title = QString(), const QString &artist = QString(), const qint64 beginning = 0) {
    Song song(Song::Source::LocalFile);
    song.Init(title, artist, QString(), beginning, beginning + 100);
    song.set_url(QUrl::fromLocalFile(filename));
    song.set_basefilename(QFileInfo(filename).fileName());
    return song;
  };
  Song fingerprint_song1 = make_song(u"/tmp/fingerprint1.flac"_s);
  fingerprint_song1.set_fingerprint(u"fingerprint"_s);
  Song fingerprint_song2 = make_song(u"/tmp/fingerprint2.flac"_s);
  fingerprint_song2.set_fingerprint(u"fingerprint"_s);

  // The songs, and whether they are kept.
  const QList<std::pair<Song, bool>> songs = {
    {make_song(u"/tmp/a.wav"_s), true},
    {make_song(u"/tmp/b.wav"_s), true},
    {make_song(u"/tmp/a.wav"_s), false},
    // Loading
    {make_song(u"/tmp/CD1/01.flac"_s, u"01.flac"_s), true},
    {make_song(u"/tmp/CD2/01.flac"_s, u"01.flac"_s), true},
    {make_song(u"/tmp/CD2/01.flac"_s, u"01.flac"_s), false},
    // The tracks of a CUE sheet
    {make_song(u"/tmp/image.flac"_s, QString(), QString(), 1000), true},
    {make_song(u"/tmp/image.flac"_s, QString(), QString(), 2000), true},
    {make_song(u"/tmp/image.flac"_s, QString(), QString(), 2000), false},
    // Songs with tags or fingerprints are compared with them, also when they are different files.
    {make_song(u"/tmp/c.mp3"_s, u"Title"_s, u"Artist"_s), true},
    {make_song(u"/tmp/d.mp3"_s, u"title"_s, u"Artist"_s), false},
    {make_song(u"/tmp/e.mp3"_s, u"Title"_s), true},
    {make_song(u"/tmp/f.mp3"_s, u"Title"_s), false},
    {fingerprint_song1, true},
    {fingerprint_song2, false},
  };
  PlaylistItemPtrList items;
  PlaylistItemPtrList expected_items;
  for (const std::pair<Song, bool> &song : songs) {
    items << PlaylistItem::NewFromSong(song.first);
    if (song.second) expected_items << items.last();
  }
  playlist_.InsertItems(items);

  playlist_.RemoveDuplicateSongs();
  EXPECT_EQ(expected_items, playlist_.GetAllItems());

  playlist_.undo_stack()->undo();
  EXPECT_EQ(items, playlist_.GetAllItems());

}

// Regression test: when stopped, the next and previous songs were not found with repeat album and shuffle inside album, and the next song was the first one otherwise.
TEST_F(PlaylistTest, NextAndPreviousContinueFromLastPlayedWhenStopped) {

  PlaylistItemPtrList items;
  for (const QString &album : {u"X"_s, u"Y"_s}) {
    for (int i = 1; i <= 3; ++i) items << MakeMockItemP(album + QString::number(i), u"Artist"_s, album);
  }
  playlist_.InsertItems(items);

  const auto play_and_stop = [this](const int row) {
    playlist_.set_current_row(row);
    playlist_.set_current_row(-1);
    playlist_.reset_played_indexes();
  };

  // Nothing was played yet.
  EXPECT_EQ(0, playlist_.next_row());
  EXPECT_EQ(-1, playlist_.previous_row());

  struct Expected {
    PlaylistSequence::RepeatMode repeat_mode;
    int row;
    int next_row;
    int previous_row;
  };
  const QList<Expected> expected_rows = {
    {PlaylistSequence::RepeatMode::Off, 0, 1, -1},
    {PlaylistSequence::RepeatMode::Off, 2, 3, 1},
    {PlaylistSequence::RepeatMode::Off, 5, -1, 4},
    {PlaylistSequence::RepeatMode::Track, 2, 3, 1},
    {PlaylistSequence::RepeatMode::Album, 1, 2, 0},
    {PlaylistSequence::RepeatMode::Album, 5, 3, 4},
    {PlaylistSequence::RepeatMode::Album, 3, 4, 5},
    {PlaylistSequence::RepeatMode::Playlist, 2, 3, 1},
    {PlaylistSequence::RepeatMode::Playlist, 5, 0, 4},
    {PlaylistSequence::RepeatMode::Playlist, 0, 1, 5},
    {PlaylistSequence::RepeatMode::OneByOne, 2, 3, 1},
  };
  for (const Expected &expected : expected_rows) {
    SCOPED_TRACE(static_cast<int>(expected.repeat_mode) * 10 + expected.row);
    playlist_.sequence()->SetRepeatMode(expected.repeat_mode);
    play_and_stop(expected.row);
    EXPECT_EQ(expected.next_row, playlist_.next_row(true));
    EXPECT_EQ(expected.previous_row, playlist_.previous_row(true));
    EXPECT_EQ(expected.row, playlist_.last_played_row());
  }

  // With shuffle it's another song, also when the last played song is the last one in the shuffle order.
  for (const PlaylistSequence::RepeatMode repeat_mode : {PlaylistSequence::RepeatMode::Off, PlaylistSequence::RepeatMode::Playlist}) {
    playlist_.sequence()->SetRepeatMode(repeat_mode);
    for (const PlaylistSequence::ShuffleMode shuffle_mode : {PlaylistSequence::ShuffleMode::All, PlaylistSequence::ShuffleMode::InsideAlbum, PlaylistSequence::ShuffleMode::Albums}) {
      playlist_.sequence()->SetShuffleMode(shuffle_mode);
      for (int row = 0; row < 6; ++row) {
        SCOPED_TRACE(static_cast<int>(shuffle_mode) * 10 + row);
        playlist_.set_current_row(row);
        SetVirtualOrder(QList<int>() << 3 << 0 << 5 << 1 << 4 << 2, static_cast<int>((QList<int>() << 3 << 0 << 5 << 1 << 4 << 2).indexOf(row)));
        playlist_.set_current_row(-1);
        const int next_row = playlist_.next_row(true);
        ASSERT_NE(-1, next_row);
        EXPECT_NE(row, next_row);
        EXPECT_EQ(next_row, playlist_.next_row(true));
        if (shuffle_mode == PlaylistSequence::ShuffleMode::InsideAlbum) {
          EXPECT_EQ(row / 3, next_row / 3);
        }
      }
    }
  }

}

// Regression test: with repeat album or shuffle inside albums, there was no next song when nothing was played yet, or after the album was played to its end, since no song is on the same album as no song.
TEST_F(PlaylistTest, NextStartsWithFirstSongWhenNothingWasPlayed) {

  PlaylistItemPtrList items;
  for (const QString &album : {u"X"_s, u"Y"_s}) {
    for (int i = 1; i <= 3; ++i) items << MakeMockItemP(album + QString::number(i), u"Artist"_s, album);
  }
  playlist_.InsertItems(items);

  playlist_.sequence()->SetRepeatMode(PlaylistSequence::RepeatMode::Album);
  EXPECT_EQ(0, playlist_.next_row(true));
  EXPECT_EQ(0, playlist_.next_row());

  // The first song which is in the filter and not skipped.
  playlist_.filter()->SetFilterString(u"album:Y"_s);
  ASSERT_EQ(3, playlist_.filter()->rowCount());
  EXPECT_EQ(3, playlist_.next_row(true));
  items.at(3)->SetShouldSkip(true);
  EXPECT_EQ(4, playlist_.next_row(true));
  items.at(3)->SetShouldSkip(false);
  playlist_.filter()->SetFilterString(u"album:Z"_s);
  ASSERT_EQ(0, playlist_.filter()->rowCount());
  EXPECT_EQ(-1, playlist_.next_row(true));
  playlist_.filter()->SetFilterString(QString());

  // The album of the first song is repeated.
  EXPECT_EQ(QList<int>() << 0 << 1 << 2 << 0 << 1, PlayNextRows(5));
  playlist_.set_current_row(-1);
  playlist_.reset_last_played();

  // Only the album of the first song is played, and it can be started again after that.
  playlist_.sequence()->SetRepeatMode(PlaylistSequence::RepeatMode::Off);
  playlist_.sequence()->SetShuffleMode(PlaylistSequence::ShuffleMode::InsideAlbum);
  for (int i = 0; i < 2; ++i) {
    SCOPED_TRACE(i);
    SetVirtualOrder(QList<int>() << 4 << 0 << 5 << 1 << 3 << 2, -1);
    // The order is shuffled again when the first song is played, so only the first song is known.
    const QList<int> rows = PlayNextRows(6);
    EXPECT_EQ(4, rows.value(0, -1));
    EXPECT_EQ(QList<int>() << 3 << 4 << 5, Sorted(rows));
    // Like the player does when there is no next song.
    playlist_.set_current_row(-1);
    playlist_.reset_last_played();
  }

}

// Regression test: reloading the tracks of a CUE sheet, like when rescanning them together with other songs, or when the missing file was back, replaced their metadata with the tags of the whole file.
TEST_F(PlaylistTest, ReloadKeepsCueTracks) {

  TemporaryResource resource(u":/audio/strawberry.mp3"_s);
  Song file_song;
  file_song.Init(u"File title"_s, u"File artist"_s, u"File album"_s, 123);
  file_song.set_url(QUrl::fromLocalFile(resource.fileName()));
  ASSERT_TRUE(WriteAndReadFile(tagger_client_, resource.fileName(), file_song).is_valid());

  const auto make_song = [&resource](const QString &title, const int track, const QString &cue_path) {
    Song song(Song::Source::LocalFile);
    song.Init(title, u"Artist"_s, u"Album"_s, 1000 * track, 1000 * track + 1000);
    song.set_track(track);
    song.set_url(QUrl::fromLocalFile(resource.fileName()));
    song.set_cue_path(cue_path);
    return song;
  };
  const Song cue_song1 = make_song(u"Track 1"_s, 1, u"/tmp/image.cue"_s);
  const Song cue_song2 = make_song(u"Track 2"_s, 2, u"/tmp/image.cue"_s);
  // The song without a CUE sheet is last, and its file is read last, so the reloads of the others are finished too when it's updated.
  playlist_.InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(cue_song1) << PlaylistItem::NewFromSong(cue_song2) << PlaylistItem::NewFromSong(make_song(u"Old title"_s, 3, QString())));

  const auto expect_cue_tracks_kept = [this, &cue_song1, &cue_song2]() {
    const QList<Song> cue_songs = QList<Song>() << cue_song1 << cue_song2;
    for (int row = 0; row < cue_songs.count(); ++row) {
      SCOPED_TRACE(row);
      const Song song = playlist_.item_at(row)->OriginalMetadata();
      EXPECT_EQ(cue_songs[row].title(), song.title());
      EXPECT_EQ(cue_songs[row].artist(), song.artist());
      EXPECT_EQ(cue_songs[row].track(), song.track());
      EXPECT_EQ(cue_songs[row].beginning_nanosec(), song.beginning_nanosec());
      EXPECT_EQ(cue_songs[row].end_nanosec(), song.end_nanosec());
      EXPECT_EQ(cue_songs[row].cue_path(), song.cue_path());
    }
  };

  playlist_.ReloadItems(QList<int>() << 0 << 1 << 2);
  EXPECT_TRUE(WaitFor([this]() { return TitleAt(playlist_, 2) == u"File title"_s; }));
  expect_cue_tracks_kept();

  // The file is missing, and is back.
  const QString moved_filename = resource.fileName() + u".moved"_s;
  ASSERT_TRUE(QFile::rename(resource.fileName(), moved_filename));
  InvalidateDeletedSongs();
  // The files are checked in another thread.
  const auto greyed_out = [this]() { return playlist_.data(playlist_.index(2, 0), Qt::ForegroundRole).isValid(); };
  ASSERT_TRUE(WaitFor(greyed_out));
  ASSERT_TRUE(QFile::rename(moved_filename, resource.fileName()));
  Song new_file_song = file_song;
  new_file_song.set_title(u"New file title"_s);
  ASSERT_TRUE(WriteAndReadFile(tagger_client_, resource.fileName(), new_file_song).is_valid());
  InvalidateDeletedSongs();
  EXPECT_TRUE(WaitFor([this]() { return TitleAt(playlist_, 2) == u"New file title"_s; }));
  EXPECT_FALSE(greyed_out());
  expect_cue_tracks_kept();

}

// Regression test: when a dynamic playlist was turned off after the playing song was removed, the position was lost, so the next song was the first one in the history.
TEST_F(PlaylistTest, DynamicPlaylistTurnedOffKeepsPositionOfRemovedCurrentItem) {

  for (const bool shuffle : {false, true}) {
    for (const bool undo : {false, true}) {
      SCOPED_TRACE(QStringLiteral("shuffle: %1 undo: %2").arg(shuffle).arg(undo).toStdString());
      sequence_.SetShuffleMode(shuffle ? PlaylistSequence::ShuffleMode::All : PlaylistSequence::ShuffleMode::Off);
      SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
      Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
      playlist.set_sequence(&sequence_);

      constexpr int kFuture = 4;
      SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
      const GeneratorReleaser generator_releaser(generator);
      generator->Release(100);
      playlist.InsertSmartPlaylist(generator);
      ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == kFuture + 1; }));
      for (int row = 0; row < 4; ++row) playlist.set_current_row(row);
      ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 3 + 1 + kFuture; }));

      ASSERT_TRUE(playlist.removeRow(3));
      ASSERT_EQ(-1, playlist.current_row());
      ASSERT_EQ(3, playlist.next_row());

      playlist.TurnOffDynamicPlaylist();
      ASSERT_FALSE(playlist.is_dynamic());

      if (shuffle) {
        // There is a new shuffle order, and all songs are played once.
        QSet<int> rows;
        for (int row = playlist.next_row(); row != -1 && !rows.contains(row); row = playlist.next_row()) {
          rows << row;
          playlist.set_current_row(row);
        }
        EXPECT_EQ(playlist.rowCount(), rows.count());
        continue;
      }

      if (undo) playlist.undo_stack()->undo();
      EXPECT_EQ(u"Song 4"_s, TitleAt(playlist, playlist.next_row()));
      EXPECT_EQ(u"Song 2"_s, TitleAt(playlist, playlist.take_previous_row()));
    }
  }

}

// Regression test: when the playing song at the end of a repeated playlist was removed, looking up the next song lost the position, so songs added after it were not played next.
TEST_F(PlaylistTest, RepeatKeepsPositionOfRemovedCurrentItemAtTheEnd) {

  PlaylistItemPtrList items;
  for (int i = 0; i < 4; ++i) items << MakeMockItemP(QString::number(i));
  playlist_.InsertItems(items);
  sequence_.SetRepeatMode(PlaylistSequence::RepeatMode::Playlist);
  playlist_.set_current_row(3);
  ASSERT_TRUE(playlist_.removeRow(3));

  EXPECT_EQ(0, playlist_.next_row());
  EXPECT_EQ(0, playlist_.next_row());
  // The songs added after the removed song are next.
  playlist_.InsertItems(PlaylistItemPtrList() << MakeMockItemP(u"new"_s));
  EXPECT_EQ(3, playlist_.next_row());

}

// Regression test: songs are added to a dynamic playlist when the next song is started, so when all the songs left to play were removed, no songs were added, and the playlist ended.
TEST_F(PlaylistTest, DynamicPlaylistIsFilledWhenAllUpcomingSongsAreRemoved) {

  constexpr int kFuture = 4;

  // The ways songs are removed, with the rows in order.
  using RemoveFunction = std::function<void(Playlist &playlist, const QList<int> &rows)>;
  const QList<std::pair<QString, RemoveFunction>> remove_functions = {
    {u"range"_s, [](Playlist &playlist, const QList<int> &rows) { EXPECT_TRUE(playlist.removeRows(rows.first(), static_cast<int>(rows.count()))); }},
    {u"rows"_s, [](Playlist &playlist, const QList<int> &rows) { EXPECT_TRUE(playlist.removeRows(rows)); }},
    {u"without undo"_s, [](Playlist &playlist, const QList<int> &rows) { playlist.RemoveItemsWithoutUndo(rows); }},
    {u"move"_s, [this](Playlist &playlist, const QList<int> &rows) {
      QModelIndexList indexes;
      for (const int row : rows) indexes << playlist.index(row, 0);
      const ScopedPtr<QMimeData> mimedata(playlist.mimeData(indexes));
      EXPECT_TRUE(playlist_.dropMimeData(&*mimedata, Qt::MoveAction, -1, 0, QModelIndex()));
    }},
  };

  for (const auto &[name, remove] : remove_functions) {
    SCOPED_TRACE(name.toStdString());
    SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
    Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
    playlist.set_sequence(&sequence_);

    SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
    const GeneratorReleaser generator_releaser(generator);
    generator->Release(100);
    playlist.InsertSmartPlaylist(generator);
    ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == kFuture + 1; }));
    playlist.set_current_row(0);
    playlist.set_current_row(1);
    ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 2 + kFuture; }));
    ASSERT_EQ(1, generator->requested());

    // There are still songs left to play, songs are added when the next one is started.
    remove(playlist, QList<int>() << 2 << 3);
    EXPECT_EQ(0, DynamicItemsPending(playlist));
    ASSERT_EQ(4, playlist.rowCount());

    // All the songs left to play are removed.
    remove(playlist, QList<int>() << 2 << 3);
    EXPECT_EQ(kFuture, DynamicItemsPending(playlist));
    ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 2 + kFuture; }));
    EXPECT_EQ(1 + kFuture, generator->requested());
    EXPECT_EQ(1, playlist.current_row());
    EXPECT_EQ(2, playlist.next_row());

    // The playing song is removed too, the history is kept.
    remove(playlist, QList<int>() << 1 << 2 << 3 << 4 << 5);
    ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 1 + kFuture; }));
    EXPECT_EQ(1 + 2 * kFuture, generator->requested());
    EXPECT_EQ(1, playlist.next_row());

    // All songs are removed, the playlist is left empty.
    remove(playlist, QList<int>() << 0 << 1 << 2 << 3 << 4);
    EXPECT_EQ(0, DynamicItemsPending(playlist));
    EXPECT_EQ(0, playlist.rowCount());
    EXPECT_TRUE(playlist.is_dynamic());
  }

}

// Regression test: when the playing song of a dynamic playlist was moved to the end, or all the songs left to play were moved before it, no songs were added, and the playlist ended.
TEST_F(PlaylistTest, DynamicPlaylistIsFilledWhenAllUpcomingSongsAreMoved) {

  constexpr int kFuture = 4;

  struct Move {
    QString name;
    QList<int> rows;
    int pos;
    bool stopped;
    int current_row;
    bool filled;
  };
  // The history is row 0, the current song is row 1, and the songs left to play are the rows 2 to 5.
  const QList<Move> moves = {
    {u"current song to the end"_s, {1}, -1, false, 5, true},
    {u"current song to the row after the last"_s, {1}, 6, false, 5, true},
    {u"upcoming songs before the current song"_s, {2, 3, 4, 5}, 1, false, 5, true},
    {u"last played song to the end when stopped"_s, {1}, -1, true, 5, true},
    {u"current song before the last two songs"_s, {1}, 4, false, 3, false},
    {u"some upcoming songs before the current song"_s, {2, 3}, 0, false, 3, false},
  };

  for (const Move &move : moves) {
    SCOPED_TRACE(move.name.toStdString());
    SharedPtr<TaskManager> task_manager = std::make_shared<TaskManager>();
    Playlist playlist(task_manager, nullptr, nullptr, nullptr, tagger_client_, 2);
    playlist.set_sequence(&sequence_);

    SharedPtr<BlockingDynamicGenerator> generator = std::make_shared<BlockingDynamicGenerator>(kFuture);
    const GeneratorReleaser generator_releaser(generator);
    generator->Release(100);
    playlist.InsertSmartPlaylist(generator);
    ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == kFuture + 1; }));
    playlist.set_current_row(0);
    playlist.set_current_row(1);
    ASSERT_TRUE(WaitFor([&playlist]() { return playlist.rowCount() == 2 + kFuture; }));
    ASSERT_EQ(1, generator->requested());
    if (move.stopped) playlist.set_current_row(-1);
    const PlaylistItemPtrList old_items = playlist.GetAllItems();

    QModelIndexList indexes;
    for (const int row : move.rows) indexes << playlist.index(row, 0);
    const ScopedPtr<QMimeData> mimedata(playlist.mimeData(indexes));
    EXPECT_TRUE(playlist.dropMimeData(&*mimedata, Qt::MoveAction, move.pos, 0, QModelIndex()));
    EXPECT_EQ(move.current_row, playlist.last_played_row());
    EXPECT_EQ(move.filled ? kFuture : 0, DynamicItemsPending(playlist));
    // The next song is a song left to play, also when it was just added.
    EXPECT_TRUE(WaitFor([&playlist, &move]() { return playlist.next_row() == move.current_row + 1; }));
    EXPECT_EQ(2 + kFuture + (move.filled ? kFuture : 0), playlist.rowCount());
    EXPECT_EQ(1 + (move.filled ? kFuture : 0), generator->requested());

    // The added songs are undone first, then the move.
    if (move.filled) playlist.undo_stack()->undo();
    playlist.undo_stack()->undo();
    EXPECT_EQ(old_items, playlist.GetAllItems());
    EXPECT_EQ(1, playlist.last_played_row());
    EXPECT_EQ(2, playlist.next_row());
    EXPECT_EQ(0, DynamicItemsPending(playlist));
  }

}

// Regression test: the cover chosen for a song which is not in the collection was not saved in the playlist, so it was gone when the song was played again.
TEST_F(PlaylistTest, CoverOfSongOutsideCollectionIsSaved) {

  for (const Song::Source source : {Song::Source::LocalFile, Song::Source::CDDA, Song::Source::Device}) {
    SCOPED_TRACE(Song::TextForSource(source).toStdString());

    QTemporaryDir temp_dir;
    ASSERT_TRUE(temp_dir.isValid());
    QImage image(16, 16, QImage::Format_RGB32);
    image.fill(Qt::red);
    // The first cover, and another cover chosen later.
    QList<QUrl> cover_urls;
    for (const QString &filename : {u"first.png"_s, u"second.png"_s}) {
      ASSERT_TRUE(image.save(temp_dir.filePath(filename), "PNG"));
      cover_urls << QUrl::fromLocalFile(temp_dir.filePath(filename));
    }

    Song song(source);
    song.Init(u"Title"_s, u"Cover artist"_s, u"Cover album"_s, 123);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"music/song.flac"_s)));
    PlaylistItemPtr item = std::make_shared<SongPlaylistItem>(song, false);

    Playlist playlist(nullptr, nullptr, nullptr, nullptr, tagger_client_, 2);
    playlist.set_sequence(&sequence_);
    playlist.InsertItems(PlaylistItemPtrList() << item);
    playlist.set_current_row(0);

    CurrentAlbumCoverLoader current_albumcover_loader(std::make_shared<AlbumCoverLoader>(tagger_client_));
    current_albumcover_loader.ReloadSettings();
    QObject::connect(&current_albumcover_loader, &CurrentAlbumCoverLoader::AlbumCoverLoaded, &playlist, &Playlist::AlbumCoverLoaded);
    QSignalSpy spy_loaded(&current_albumcover_loader, &CurrentAlbumCoverLoader::AlbumCoverLoaded);

    current_albumcover_loader.LoadAlbumCover(item->EffectiveMetadata());
    ASSERT_TRUE(WaitFor([&spy_loaded]() { return spy_loaded.count() == 1; }));
    EXPECT_TRUE(item->EffectiveMetadata().art_manual().isEmpty());

    for (const QUrl &cover_url : std::as_const(cover_urls)) {
      spy_loaded.clear();
      Song changed_song = current_albumcover_loader.last_song();
      changed_song.set_art_manual(cover_url);
      current_albumcover_loader.LoadAlbumCover(changed_song);
      ASSERT_TRUE(WaitFor([&spy_loaded]() { return spy_loaded.count() == 1; }));
      EXPECT_EQ(cover_url, item->EffectiveMetadata().art_manual());
    }

    // The song is played again.
    spy_loaded.clear();
    current_albumcover_loader.LoadAlbumCover(item->EffectiveMetadata());
    ASSERT_TRUE(WaitFor([&spy_loaded]() { return spy_loaded.count() == 1; }));
    EXPECT_EQ(AlbumCoverLoaderResult::Type::Manual, spy_loaded.first().value(1).value<AlbumCoverLoaderResult>().type);
  }

}

// The cover of another song is not saved for the current song, and the cover of collection songs is saved in the collection.
TEST_F(PlaylistTest, CoverOfOtherOrCollectionSongIsNotSaved) {

  const AlbumCoverLoaderResult result(true, AlbumCoverLoaderResult::Type::Manual);

  for (const Song::Source source : {Song::Source::LocalFile, Song::Source::Collection}) {
    Song song(source);
    song.Init(u"Title"_s, u"Cover artist"_s, u"Cover album"_s, 123);
    song.set_url(QUrl::fromLocalFile(u"/music/song.flac"_s));
    PlaylistItemPtr item = std::make_shared<SongPlaylistItem>(song, false);
    Playlist playlist(nullptr, nullptr, nullptr, nullptr, tagger_client_, 2);
    playlist.set_sequence(&sequence_);
    playlist.InsertItems(PlaylistItemPtrList() << item);
    playlist.set_current_row(0);

    Song loaded_song = song;
    if (source == Song::Source::LocalFile) loaded_song.set_url(QUrl::fromLocalFile(u"/music/other.flac"_s));
    loaded_song.set_art_manual(QUrl::fromLocalFile(u"/music/cover.jpg"_s));
    playlist.AlbumCoverLoaded(loaded_song, result);
    EXPECT_TRUE(item->EffectiveMetadata().art_manual().isEmpty());
  }

}

}  // namespace
