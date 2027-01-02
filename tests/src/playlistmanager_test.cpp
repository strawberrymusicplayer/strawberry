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

#include <algorithm>
#include <atomic>
#include <memory>

#include "gtest_include.h"

#include <gst/gst.h>

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QClipboard>
#include <QColor>
#include <QCoreApplication>
#include <QDataStream>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFileDialog>
#include <QHeaderView>
#include <QHostAddress>
#include <QIODevice>
#include <QItemSelection>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QLabel>
#include <QList>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QModelIndex>
#include <QMouseEvent>
#include <QMutexLocker>
#include <QPalette>
#include <QPushButton>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QScopeGuard>
#include <QScrollBar>
#include <QMessageBox>
#include <QSemaphore>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QStandardItem>
#include <QString>
#include <QStringList>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QToolButton>
#include <QThreadPool>
#include <QTimer>
#include <QUndoStack>
#include <QUrl>
#include <QUuid>
#include <QWidget>
#include <QtEvents>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "constants/timeconstants.h"
#include "core/database.h"
#include "core/mimedata.h"
#include "core/song.h"
#include "core/stylesheetloader.h"
#include "core/taskmanager.h"
#include "core/urlhandlers.h"
#include "settings/settings.h"
#include "constants/playlistsettings.h"
#include "collection/collectionbackend.h"
#include "collection/collectiondirectory.h"
#include "collection/collectionmanager.h"
#include "covermanager/albumcoverloader.h"
#include "covermanager/currentalbumcoverloader.h"
#include "dialogs/saveplaylistsdialog.h"
#ifndef Q_OS_WIN32
#  include "device/devicemanager.h"
#  include "organize/organizedialog.h"
#endif
#include "playlist/dynamicplaylistcontrols.h"
#include "playlist/playlist.h"
#include "playlist/playlistbackend.h"
#include "playlist/playlistcontainer.h"
#include "playlist/playlistheader.h"
#include "playlist/playlistitem.h"
#include "playlist/playlistlistcontainer.h"
#include "playlist/playlistlistmodel.h"
#include "playlist/playlistlistview.h"
#include "playlist/playlistmanager.h"
#include "smartplaylists/playlistgenerator.h"
#include "smartplaylists/playlistgeneratormimedata.h"
#include "smartplaylists/playlistquerygenerator.h"
#include "playlist/playlistsequence.h"
#include "playlist/playlistfilter.h"
#include "playlist/playlisttabbar.h"
#include "playlist/playlistview.h"
#include "playlist/songloaderinserter.h"
#include "tagger/taggerclient.h"
#include "widgets/renametablineedit.h"
#include "widgets/searchfield.h"
#include "mock_settingsprovider.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

class PlaylistManagerTest : public ::testing::Test {
 protected:
  PlaylistManagerTest()
      : tagger_client_(new TaggerClient()),
        tagger_client_thread_(new QThread()),
        sequence_(nullptr, new DummySettingsProvider) {
    tagger_client_->moveToThread(tagger_client_thread_);
    tagger_client_thread_->start();
  }

  ~PlaylistManagerTest() override {
    tagger_client_thread_->exit();
    tagger_client_thread_->wait(5000);
    delete tagger_client_thread_;
  }

  void SetUp() override {

    ASSERT_TRUE(temp_dir_.isValid());

    // A file database rather than a MemoryDatabase, since the playlists are restored from another thread, and each thread gets its own connection.
    task_manager_ = make_shared<TaskManager>();
    database_ = make_shared<Database>(nullptr, nullptr, temp_dir_.filePath(u"strawberry.db"_s));
    collection_backend_ = make_shared<CollectionBackend>();
    collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    playlist_backend_ = make_shared<PlaylistBackend>(database_, tagger_client_, collection_backend_);
    current_albumcover_loader_ = make_shared<CurrentAlbumCoverLoader>(make_shared<AlbumCoverLoader>(tagger_client_));

    playlist_manager_ = std::make_unique<PlaylistManager>(task_manager_, tagger_client_, make_shared<UrlHandlers>(), playlist_backend_, collection_backend_, current_albumcover_loader_);
    playlist_manager_->Init(&sequence_, &playlist_container_);

  }

  void TearDown() override {
    playlist_manager_.reset();
    QCoreApplication::processEvents();
    database_->Close();
  }

  // Creates the playlist manager again, which restores the open playlists from the database like when starting.
  void RestartPlaylistManager() {
    playlist_manager_.reset();
    playlist_manager_ = std::make_unique<PlaylistManager>(task_manager_, tagger_client_, make_shared<UrlHandlers>(), playlist_backend_, collection_backend_, current_albumcover_loader_);
    playlist_manager_->Init(&sequence_, &playlist_container_);
  }

  static void WaitForRestoreFinished(Playlist *playlist, const int timeout_ms = 5000) {
    if (!playlist->is_restoring()) return;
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

  // Waits for the open playlists to be restored, so saving the pending changes when exiting only waits for the playlists of the test.
  void WaitForOpenPlaylistsRestored() const {
    const QList<Playlist*> open_playlists = playlist_manager_->GetAllPlaylists();
    for (Playlist *open_playlist : open_playlists) {
      WaitForRestoreFinished(open_playlist);
    }
  }

  // Adds a favorite playlist which is still restoring, with an item added while restoring.
  int AddRestoringFavoritePlaylistWithItem() {
    playlist_manager_->New(u"Second"_s);
    const int id = playlist_manager_->current_id();
    Playlist *playlist = playlist_manager_->playlist(id);
    EXPECT_TRUE(playlist->is_restoring());
    playlist_manager_->Favorite(id, true);
    playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
    return id;
  }

  // Creates a local file outside the collection, which is loaded asynchronously when it's added to a playlist.
  QUrl CreateLocalFile(const QString &filename) const {
    const QString path = temp_dir_.filePath(filename);
    QFile file(path);
    EXPECT_TRUE(file.open(QIODevice::WriteOnly));
    file.write("data");
    return QUrl::fromLocalFile(path);
  }

  static void DropUrl(Playlist *playlist, const QUrl &url, const bool clear_first) {
    MimeData mimedata(clear_first);
    mimedata.setUrls(QList<QUrl>() << url);
    playlist->dropMimeData(&mimedata, Qt::CopyAction, -1, 0, QModelIndex());
  }

  // Waits for the asynchronous loads to be done and for at least the given number of rows.
  void WaitForLoadedUrls(Playlist *playlist, const int rows) const {
    ASSERT_TRUE(QTest::qWaitFor([this, playlist, rows]() { return playlist->rowCount(QModelIndex()) >= rows && task_manager_->GetTasks().isEmpty(); }, 10000));
    QTest::qWait(200);
  }

  // Loads a stream which is already in the playlist, with the load cancelled before it's finished if requested, returning the resulting titles.
  QStringList TitlesAfterLoadFinished(const bool cancel) {
    WaitForOpenPlaylistsRestored();
    Playlist *playlist = playlist_manager_->current();
    // UDP streams are inserted at once, without connecting to them.
    const QUrl url(u"udp://127.0.0.1:1234"_s);
    Song song(Song::Source::Stream);
    song.Init(u"Stream"_s, u"Artist"_s, u"Album"_s, 123);
    song.set_url(url);
    playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(song));
    SongLoaderInserter *inserter = new SongLoaderInserter(task_manager_, tagger_client_, make_shared<UrlHandlers>(), collection_backend_);
    inserter->Load(playlist, -1, false, false, false, QList<QUrl>() << url);
    if (cancel) Q_EMIT playlist->PendingInsertsCancelled();
    song.set_title(u"Loaded"_s);
    Q_EMIT inserter->EffectiveLoadFinished(SongList() << song);
    QStringList titles;
    for (int row = 0; row < playlist->rowCount(QModelIndex()); ++row) {
      titles << playlist->item_at(row)->EffectiveMetadata().title();
    }
    return titles;
  }

  static PlaylistItemPtr MakeStreamItem(const QString &title) {
    Song song(Song::Source::Stream);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"http://example.com/"_s + title));
    return PlaylistItem::NewFromSong(song);
  }

  // Adds a second playlist, so it can be closed, and adds an item to it, which only starts the save timer.
  int AddPlaylistWithPendingItem(const bool favorite) {

    playlist_manager_->New(u"Second"_s);
    const int id = playlist_manager_->current_id();
    Playlist *playlist = playlist_manager_->playlist(id);
    WaitForRestoreFinished(playlist);
    if (favorite) playlist_manager_->Favorite(id, true);
    // Let the save of the new playlist, if any, finish, so only the added item is pending.
    playlist->SavePending();
    QCoreApplication::processEvents();

    playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
    return id;

  }

  // Processes events until the playlist has items in the database, or the timeout.
  PlaylistItemPtrList WaitForSavedItems(const int id, const int timeout_ms = 5000) const {
    QElapsedTimer timer;
    timer.start();
    PlaylistItemPtrList items = playlist_backend_->GetPlaylistItems(id);
    while (items.isEmpty() && timer.elapsed() < timeout_ms) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
      items = playlist_backend_->GetPlaylistItems(id);
    }
    return items;
  }

  // Renames the table with the playlist items, so reading them fails until it's renamed back.
  void SetPlaylistItemsReadable(const bool readable) const {
    QMutexLocker l(database_->Mutex());
    QSqlDatabase db(database_->Connect());
    QSqlQuery query(db);
    ASSERT_TRUE(query.exec(readable ? u"ALTER TABLE hidden_playlist_items RENAME TO playlist_items"_s : u"ALTER TABLE playlist_items RENAME TO hidden_playlist_items"_s));
  }

  // Restarts with the playlists failing to restore.
  void RestartWithFailedRestore() {
    SetPlaylistItemsReadable(false);
    RestartPlaylistManager();
    ASSERT_TRUE(QTest::qWaitFor([this]() {
      const QList<Playlist*> open_playlists = playlist_manager_->GetAllPlaylists();
      return std::none_of(open_playlists.begin(), open_playlists.end(), [](const Playlist *open_playlist) { return open_playlist->is_restoring(); });
    }, 5000));
  }

  // Adds a favorite playlist with a saved item, which failed to restore, the items can't be read until SetPlaylistItemsReadable() is called.
  void AddPlaylistWithFailedRestore(int &id) {
    WaitForOpenPlaylistsRestored();
    playlist_manager_->New(u"Second"_s);
    id = playlist_manager_->current_id();
    WaitForOpenPlaylistsRestored();
    playlist_manager_->Favorite(id, true);
    playlist_manager_->current()->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Saved"_s));
    playlist_manager_->current()->SavePending();
    ASSERT_EQ(1, WaitForSavedItems(id).count());
    RestartWithFailedRestore();
    ASSERT_NE(nullptr, playlist_manager_->playlist(id));
    ASSERT_EQ(0, playlist_manager_->playlist(id)->rowCount());
  }

  QStringList SavedTitles(const int id) const {
    QStringList titles;
    const PlaylistItemPtrList items = playlist_backend_->GetPlaylistItems(id);
    for (const PlaylistItemPtr &item : items) {
      titles << item->OriginalMetadata().title();
    }
    return titles;
  }

  QTemporaryDir temp_dir_;
  SharedPtr<TaggerClient> tagger_client_;
  QThread *tagger_client_thread_;
  PlaylistSequence sequence_;
  PlaylistContainer playlist_container_;
  SharedPtr<TaskManager> task_manager_;
  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> collection_backend_;
  SharedPtr<PlaylistBackend> playlist_backend_;
  SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader_;
  std::unique_ptr<PlaylistManager> playlist_manager_;
};

// Regression test: closing a favorite playlist within the save delay deleted the playlist with its save timer, so the last changes were lost.
TEST_F(PlaylistManagerTest, CloseFavoritePlaylistSavesPendingChanges) {

  const int id = AddPlaylistWithPendingItem(true);
  if (HasFatalFailure()) return;
  ASSERT_TRUE(playlist_backend_->GetPlaylistItems(id).isEmpty());

  ASSERT_TRUE(playlist_manager_->Close(id));
  // The save is queued to the playlist backend, long before the save timer would have fired.
  QCoreApplication::processEvents();

  EXPECT_EQ(id, playlist_backend_->GetPlaylist(id).id);
  const PlaylistItemPtrList items = playlist_backend_->GetPlaylistItems(id);
  ASSERT_EQ(1, items.count());
  EXPECT_EQ(u"Added"_s, items.first()->OriginalMetadata().title());

}

// Deleting a favorite playlist doesn't save its pending changes after the playlist is removed.
TEST_F(PlaylistManagerTest, DeleteFavoritePlaylistDoesNotSavePendingChanges) {

  const int id = AddPlaylistWithPendingItem(true);
  if (HasFatalFailure()) return;

  playlist_manager_->Delete(id);
  QCoreApplication::processEvents();

  EXPECT_EQ(-1, playlist_backend_->GetPlaylist(id).id);
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(id).isEmpty());

}

// Closing a playlist which is not a favorite removes it, its pending changes are not saved.
TEST_F(PlaylistManagerTest, CloseOtherPlaylistDoesNotSavePendingChanges) {

  const int id = AddPlaylistWithPendingItem(false);
  if (HasFatalFailure()) return;

  ASSERT_TRUE(playlist_manager_->Close(id));
  QCoreApplication::processEvents();

  EXPECT_EQ(-1, playlist_backend_->GetPlaylist(id).id);
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(id).isEmpty());

}

// Regression test: changes made while a favorite playlist is restored are only saved when it's restored, closing it before that deleted them.
TEST_F(PlaylistManagerTest, CloseFavoritePlaylistWhileRestoringSavesPendingChanges) {

  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  Playlist *playlist = playlist_manager_->playlist(id);
  // The restore started in the constructor only finishes from the event loop.
  ASSERT_TRUE(playlist->is_restoring());
  playlist_manager_->Favorite(id, true);
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));

  ASSERT_TRUE(playlist_manager_->Close(id));

  const PlaylistItemPtrList items = WaitForSavedItems(id);
  ASSERT_EQ(1, items.count());
  EXPECT_EQ(u"Added"_s, items.first()->OriginalMetadata().title());
  EXPECT_EQ(id, playlist_backend_->GetPlaylist(id).id);

}

// Regression test: when a closed favorite playlist was removed from the favorites before its pending changes were saved, the save added its items again, for a playlist which doesn't exist.
TEST_F(PlaylistManagerTest, ClosedFavoritePlaylistRemovedBeforeSaveDoesNotSaveItems) {

  const int id = AddPlaylistWithPendingItem(true);
  if (HasFatalFailure()) return;

  // The save is queued to the playlist backend, the removal is not.
  ASSERT_TRUE(playlist_manager_->Close(id));
  playlist_manager_->Favorite(id, false);
  QCoreApplication::processEvents();

  EXPECT_EQ(-1, playlist_backend_->GetPlaylist(id).id);
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(id).isEmpty());

}

// Regression test: deleting a playlist which is not a favorite removed it twice, and emitted PlaylistDeleted() twice.
TEST_F(PlaylistManagerTest, DeletePlaylistEmitsPlaylistDeletedOnce) {

  for (const bool favorite : {false, true}) {
    SCOPED_TRACE(favorite);
    const int id = AddPlaylistWithPendingItem(favorite);
    if (HasFatalFailure()) return;

    QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PlaylistDeleted);
    playlist_manager_->Delete(id);
    QCoreApplication::processEvents();

    EXPECT_EQ(1, spy.count());
    EXPECT_EQ(-1, playlist_backend_->GetPlaylist(id).id);
    EXPECT_TRUE(playlist_backend_->GetPlaylistItems(id).isEmpty());
  }

}

// Regression test: opening a closed favorite playlist before its pending changes were saved restored it from the database without them.
TEST_F(PlaylistManagerTest, ReopenClosedFavoritePlaylistBeforeSaveKeepsChanges) {

  const int id = AddPlaylistWithPendingItem(true);
  if (HasFatalFailure()) return;
  const QPointer<Playlist> playlist = playlist_manager_->playlist(id);

  ASSERT_TRUE(playlist_manager_->Close(id));
  playlist_manager_->Open(id);

  // The closed playlist is used again, and isn't deleted when its save is done.
  EXPECT_EQ(playlist.data(), playlist_manager_->playlist(id));
  QCoreApplication::processEvents();
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  ASSERT_FALSE(playlist.isNull());
  EXPECT_EQ(1, playlist->rowCount(QModelIndex()));
  EXPECT_EQ(1, WaitForSavedItems(id).count());

}

// Regression test: opening a closed favorite playlist which was still restoring created another playlist, without the changes made while restoring.
TEST_F(PlaylistManagerTest, ReopenClosedFavoritePlaylistWhileRestoringKeepsChanges) {

  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  const QPointer<Playlist> playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist->is_restoring());
  playlist_manager_->Favorite(id, true);
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));

  ASSERT_TRUE(playlist_manager_->Close(id));
  playlist_manager_->Open(id);
  EXPECT_EQ(playlist.data(), playlist_manager_->playlist(id));

  WaitForRestoreFinished(playlist);
  ASSERT_FALSE(playlist.isNull());
  EXPECT_EQ(1, playlist->rowCount(QModelIndex()));
  const PlaylistItemPtrList items = WaitForSavedItems(id);
  ASSERT_EQ(1, items.count());
  EXPECT_EQ(u"Added"_s, items.first()->OriginalMetadata().title());

}

// Regression test: when a closed favorite playlist was removed before its queued save ran, a new playlist could get the same id, and the save replaced its items.
TEST_F(PlaylistManagerTest, NewPlaylistAfterRemovingClosedFavoritePlaylistKeepsItsItems) {

  const int id = AddPlaylistWithPendingItem(true);
  if (HasFatalFailure()) return;

  ASSERT_TRUE(playlist_manager_->Close(id));
  playlist_manager_->Favorite(id, false);
  playlist_manager_->New(u"Third"_s);
  const int new_id = playlist_manager_->current_id();
  QCoreApplication::processEvents();

  EXPECT_EQ(-1, playlist_backend_->GetPlaylist(id).id);
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(id).isEmpty());
  EXPECT_EQ(new_id, playlist_backend_->GetPlaylist(new_id).id);
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(new_id).isEmpty());

}

// Regression test: saving the pending changes when exiting didn't wait for a closed favorite playlist which was still restoring.
TEST_F(PlaylistManagerTest, SavePendingPlaylistsWaitsForClosedRestoringPlaylist) {

  // The open playlists are restored, so only the closed playlist is waited for.
  const QList<Playlist*> open_playlists = playlist_manager_->GetAllPlaylists();
  for (Playlist *open_playlist : open_playlists) {
    WaitForRestoreFinished(open_playlist);
  }

  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist->is_restoring());
  playlist_manager_->Favorite(id, true);
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
  ASSERT_TRUE(playlist_manager_->Close(id));

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  EXPECT_EQ(0, spy.count());

  ASSERT_TRUE(spy.wait(5000));
  // The save is queued before the playlist backend exits.
  QCoreApplication::processEvents();
  const PlaylistItemPtrList items = playlist_backend_->GetPlaylistItems(id);
  ASSERT_EQ(1, items.count());
  EXPECT_EQ(u"Added"_s, items.first()->OriginalMetadata().title());

}

// Regression test: closing a restoring favorite playlist after saving the pending changes when exiting started disconnected the exit handling, so it never finished.
TEST_F(PlaylistManagerTest, CloseRestoringFavoritePlaylistWhileExitingSavesIt) {

  WaitForOpenPlaylistsRestored();
  const int id = AddRestoringFavoritePlaylistWithItem();

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  EXPECT_EQ(0, spy.count());
  ASSERT_TRUE(playlist_manager_->Close(id));

  ASSERT_TRUE(spy.wait(5000));
  QCoreApplication::processEvents();
  EXPECT_EQ(1, playlist_backend_->GetPlaylistItems(id).count());

}

// Regression test: changes made while exiting waited for a playlist to be restored were lost when the wait ended before the save timer ran out.
TEST_F(PlaylistManagerTest, ChangesMadeWhileExitingAreSaved) {

  WaitForOpenPlaylistsRestored();
  Playlist *restored_playlist = playlist_manager_->current();
  const int restored_id = restored_playlist->id();
  const int restoring_id = AddRestoringFavoritePlaylistWithItem();

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  ASSERT_EQ(0, spy.count());

  // A restored playlist, and a new playlist which is restored after the one waited for.
  restored_playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Restored"_s));
  ASSERT_TRUE(restored_playlist->has_pending_save());
  ASSERT_TRUE(playlist_manager_->New(u"New"_s));
  const int new_id = playlist_manager_->current_id();
  playlist_manager_->current()->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"New"_s));

  ASSERT_TRUE(spy.wait(5000));
  // The saves are queued before the playlist backend exits.
  QCoreApplication::processEvents();
  EXPECT_EQ(1, spy.count());
  EXPECT_EQ(QStringList() << u"Restored"_s, SavedTitles(restored_id));
  EXPECT_EQ(QStringList() << u"Added"_s, SavedTitles(restoring_id));
  EXPECT_EQ(QStringList() << u"New"_s, SavedTitles(new_id));

}

// The playlists are not used anymore when the playlist manager is deleted while exiting waits for a playlist.
TEST_F(PlaylistManagerTest, DeletingPlaylistManagerWhileExitingDoesNotSavePlaylists) {

  WaitForOpenPlaylistsRestored();
  AddRestoringFavoritePlaylistWithItem();

  int saved_count = 0;
  QObject::connect(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved, &playlist_container_, [&saved_count]() { ++saved_count; });
  playlist_manager_->SavePendingPlaylistsAsync();
  playlist_manager_.reset();
  EXPECT_EQ(0, saved_count);

}

// Regression test: opening a closed restoring playlist again while exiting disconnected the exit handling, and it wasn't saved.
TEST_F(PlaylistManagerTest, ReopenClosedRestoringPlaylistWhileExitingSavesIt) {

  WaitForOpenPlaylistsRestored();
  const int id = AddRestoringFavoritePlaylistWithItem();
  ASSERT_TRUE(playlist_manager_->Close(id));

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  playlist_manager_->Open(id);

  ASSERT_TRUE(spy.wait(5000));
  QCoreApplication::processEvents();
  EXPECT_EQ(1, playlist_backend_->GetPlaylistItems(id).count());

}

// Regression test: removing a closed restoring playlist while exiting disconnected the exit handling, so it never finished.
TEST_F(PlaylistManagerTest, RemoveClosedRestoringPlaylistWhileExitingFinishes) {

  WaitForOpenPlaylistsRestored();
  const int id = AddRestoringFavoritePlaylistWithItem();
  // The pointer is taken before closing, playlist() only returns the open playlists.
  const QPointer<Playlist> playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist_manager_->Close(id));
  ASSERT_FALSE(playlist.isNull());

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  playlist_manager_->Favorite(id, false);

  // The playlist is deleted right away, so its restore can't save it after it was removed.
  EXPECT_TRUE(playlist.isNull());
  EXPECT_EQ(1, spy.count());
  // The removal is queued before the exit is reported.
  QCoreApplication::processEvents();
  EXPECT_EQ(-1, playlist_backend_->GetPlaylist(id).id);
  EXPECT_TRUE(playlist_backend_->GetPlaylistItems(id).isEmpty());

}

// Regression test: the view didn't disconnect RestoreFinished of the previous playlist, so a closed playlist being restored made the view jump to the last played song of the playlist shown.
TEST_F(PlaylistManagerTest, ViewIgnoresRestoreFinishedOfPreviousPlaylist) {

  WaitForOpenPlaylistsRestored();
  Playlist *first_playlist = playlist_manager_->current();
  first_playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"First"_s) << MakeStreamItem(u"Second"_s));
  first_playlist->set_current_row(0);
  ASSERT_EQ(0, first_playlist->last_played_row());

  playlist_manager_->New(u"Second"_s);
  Playlist *second_playlist = playlist_manager_->current();
  ASSERT_NE(first_playlist, second_playlist);

  // Like PlaylistContainer::SetViewModel() does when the current playlist changes.
  PlaylistView *view = playlist_container_.view();
  view->setModel(second_playlist->filter());
  view->SetPlaylist(second_playlist);
  view->setModel(first_playlist->filter());
  view->SetPlaylist(first_playlist);

  // The user selects another song.
  const QModelIndex selected_index = first_playlist->filter()->mapFromSource(first_playlist->index(1, 0));
  view->setCurrentIndex(selected_index);

  Q_EMIT second_playlist->RestoreFinished();
  EXPECT_EQ(selected_index, view->currentIndex());

}

// Regression test: a closed playlist moved to another folder before it was saved kept the folder it was in when it was opened again.
TEST_F(PlaylistManagerTest, ReopenClosedPlaylistMovedToAnotherFolderUsesNewFolder) {

  WaitForOpenPlaylistsRestored();
  const int id = AddRestoringFavoritePlaylistWithItem();
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist_manager_->Close(id));

  // Like PlaylistListContainer::PlaylistPathChanged() does for a closed playlist.
  playlist_backend_->SetPlaylistUiPath(id, u"Folder"_s);

  playlist_manager_->Open(id);
  ASSERT_EQ(playlist, playlist_manager_->playlist(id));
  EXPECT_EQ(u"Folder"_s, playlist->ui_path());

}

// Regression test: the closed playlists which were kept until they were saved were not updated when songs changed in the collection, so they had the old metadata when they were opened again.
TEST_F(PlaylistManagerTest, ReopenClosedPlaylistHasCollectionChanges) {

  WaitForOpenPlaylistsRestored();
  const int id = AddRestoringFavoritePlaylistWithItem();
  Playlist *playlist = playlist_manager_->playlist(id);

  Song song(Song::Source::Collection);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_id(1);
  song.set_directory_id(1);
  song.set_url(QUrl::fromLocalFile(u"/music/title.flac"_s));
  playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(song));
  ASSERT_TRUE(playlist_manager_->Close(id));

  song.set_title(u"Changed title"_s);
  Q_EMIT collection_backend_->SongsChanged(SongList() << song);

  playlist_manager_->Open(id);
  ASSERT_EQ(playlist, playlist_manager_->playlist(id));
  const PlaylistItemPtrList items = playlist->collection_items(Song::Source::Collection, 1);
  ASSERT_EQ(1, items.count());
  EXPECT_EQ(u"Changed title"_s, items.first()->EffectiveMetadata().title());

}

// Regression test: changes made after the save of a closed playlist was queued were lost, since the playlist was deleted when that save was done.
TEST_F(PlaylistManagerTest, ClosedPlaylistChangedAfterCloseIsSaved) {

  const int id = AddPlaylistWithPendingItem(true);
  const QPointer<Playlist> playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist_manager_->Close(id));
  ASSERT_FALSE(playlist.isNull());

  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added later"_s));

  EXPECT_TRUE(QTest::qWaitFor([this, id]() { return playlist_backend_->GetPlaylistItems(id).count() == 2; }, 5000));
  EXPECT_TRUE(QTest::qWaitFor([&playlist]() { return playlist.isNull(); }, 5000));

}

// Regression test: changes made to a closed playlist after its save was queued were not saved when exiting.
TEST_F(PlaylistManagerTest, SavePendingPlaylistsSavesChangedClosedPlaylist) {

  WaitForOpenPlaylistsRestored();
  const int id = AddPlaylistWithPendingItem(true);
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist_manager_->Close(id));

  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added later"_s));
  ASSERT_TRUE(playlist->has_pending_save());

  playlist_manager_->SavePendingPlaylistsAsync();
  EXPECT_FALSE(playlist->has_pending_save());

}

// Regression test: songs could still be dragged from a closed favorite playlist, since it's kept until it's saved.
TEST_F(PlaylistManagerTest, DropAfterFavoritePlaylistClosedIsIgnoredUntilOpenedAgain) {

  WaitForOpenPlaylistsRestored();
  Playlist *destination_playlist = playlist_manager_->current();
  const int id = AddPlaylistWithPendingItem(true);
  Playlist *playlist = playlist_manager_->playlist(id);
  ScopedPtr<QMimeData> mimedata(playlist->mimeData(QModelIndexList() << playlist->index(0, 0)));
  ASSERT_TRUE(mimedata);

  ASSERT_TRUE(playlist_manager_->Close(id));
  destination_playlist->dropMimeData(mimedata.get(), Qt::CopyAction, -1, 0, QModelIndex());
  EXPECT_EQ(0, destination_playlist->rowCount(QModelIndex()));

  // The playlist is the same one when it's opened again, so the drag is valid again.
  playlist_manager_->Open(id);
  ASSERT_EQ(playlist, playlist_manager_->playlist(id));
  destination_playlist->dropMimeData(mimedata.get(), Qt::CopyAction, -1, 0, QModelIndex());
  EXPECT_EQ(1, destination_playlist->rowCount(QModelIndex()));

}

// Regression test: a closed playlist was deleted when a save was done, also when a newer save was queued behind it, so opening it again could read the old items from the database.
TEST_F(PlaylistManagerTest, ClosedPlaylistIsKeptUntilNewestSaveIsDone) {

  const int id = AddPlaylistWithPendingItem(true);
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist_manager_->Close(id));

  // The save timer fires before the notification of the first save is handled.
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added later"_s));
  playlist->SavePending();
  ASSERT_FALSE(playlist->has_pending_save());

  // Opened right after the playlist manager handled the notification of the first save.
  Playlist *opened_playlist = nullptr;
  QObject::connect(&*playlist_backend_, &PlaylistBackend::PlaylistSaved, &*playlist_manager_, [this, id, &opened_playlist]() {
    playlist_manager_->Open(id);
    opened_playlist = playlist_manager_->playlist(id);
  }, Qt::SingleShotConnection);

  ASSERT_TRUE(QTest::qWaitFor([&opened_playlist]() { return opened_playlist != nullptr; }, 5000));
  EXPECT_EQ(playlist, opened_playlist);

}

// Regression test: a closed favorite playlist was deleted when it was saved, also when a smart playlist was still being generated for it, so the generated songs were never added and saved.
TEST_F(PlaylistManagerTest, ClosedFavoritePlaylistIsKeptUntilSongsBeingAddedAreSaved) {

  // Generates a stream item when the test lets it.
  class WaitingGenerator : public PlaylistGenerator {
   public:
    explicit WaitingGenerator(QSemaphore *semaphore) : semaphore_(semaphore) {}
    Type type() const override { return Type::Query; }
    void Load(const QByteArray &data) override { Q_UNUSED(data) }
    QByteArray Save() const override { return QByteArray(); }
    PlaylistItemPtrList Generate() override {
      semaphore_->acquire();
      return PlaylistItemPtrList() << MakeStreamItem(u"Generated"_s);
    }

   private:
    QSemaphore *semaphore_;
  };

  const int id = AddPlaylistWithPendingItem(true);
  if (HasFatalFailure()) return;
  QPointer<Playlist> playlist = playlist_manager_->playlist(id);

  QSemaphore semaphore;
  // The generating thread uses the semaphore, so it has to be done before the semaphore is deleted.
  const auto finish_generating = qScopeGuard([&semaphore]() {
    if (semaphore.available() == 0) semaphore.release();
    QThreadPool::globalInstance()->waitForDone(10000);
  });
  playlist->InsertSmartPlaylist(make_shared<WaitingGenerator>(&semaphore));
  ASSERT_TRUE(playlist_manager_->Close(id));

  // The closed playlist is saved while the songs are being generated, it's kept after that.
  ASSERT_TRUE(QTest::qWaitFor([this, id]() { return SavedTitles(id) == QStringList(u"Added"_s); }, 5000));
  QTest::qWait(200);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  ASSERT_FALSE(playlist.isNull());

  semaphore.release();
  ASSERT_TRUE(QTest::qWaitFor([&playlist]() { return playlist.isNull(); }, 10000));
  EXPECT_EQ(QStringList({u"Added"_s, u"Generated"_s}), SavedTitles(id));

}

// Regression test: the playlist created on the first run was not counted, so it was never reported that the playlists were loaded.
TEST_F(PlaylistManagerTest, AllPlaylistsLoadedIsSentOnFirstRun) {

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::AllPlaylistsLoaded);
  ASSERT_EQ(1, playlist_manager_->GetAllPlaylists().count());
  EXPECT_EQ(0, spy.count());

  ASSERT_TRUE(spy.wait(5000));
  EXPECT_EQ(1, spy.count());

}

// Regression test: a playlist cleared while restoring never reported that it was loaded.
TEST_F(PlaylistManagerTest, AllPlaylistsLoadedIsSentWhenRestoringPlaylistIsCleared) {

  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  RestartPlaylistManager();
  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::AllPlaylistsLoaded);

  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist->is_restoring());
  playlist->Clear();

  ASSERT_TRUE(spy.wait(5000));
  EXPECT_EQ(1, spy.count());

}

// Regression test: a playlist closed while restoring was deleted without reporting that it was loaded.
TEST_F(PlaylistManagerTest, AllPlaylistsLoadedIsSentWhenRestoringPlaylistIsClosed) {

  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  RestartPlaylistManager();
  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::AllPlaylistsLoaded);

  ASSERT_TRUE(playlist_manager_->playlist(id)->is_restoring());
  ASSERT_TRUE(playlist_manager_->Close(id));

  ASSERT_TRUE(spy.wait(5000));
  EXPECT_EQ(1, spy.count());

}

// Regression test: a closed favorite playlist removed while restoring was deleted without reporting that it was loaded.
TEST_F(PlaylistManagerTest, AllPlaylistsLoadedIsSentWhenClosedRestoringPlaylistIsRemoved) {

  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  playlist_manager_->Favorite(id, true);
  RestartPlaylistManager();
  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::AllPlaylistsLoaded);

  ASSERT_TRUE(playlist_manager_->playlist(id)->is_restoring());
  ASSERT_TRUE(playlist_manager_->Close(id));
  playlist_manager_->Favorite(id, false);

  ASSERT_TRUE(spy.wait(5000));
  EXPECT_EQ(1, spy.count());

}

// Regression test: URLs still being loaded when the playlist was replaced were inserted together with the new items.
TEST_F(PlaylistManagerTest, ReplacingPlaylistCancelsUrlsBeingLoaded) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();
  const QUrl first_url = CreateLocalFile(u"first.mp3"_s);
  const QUrl second_url = CreateLocalFile(u"second.mp3"_s);

  DropUrl(playlist, first_url, true);
  DropUrl(playlist, second_url, true);

  WaitForLoadedUrls(playlist, 1);
  ASSERT_EQ(1, playlist->rowCount(QModelIndex()));
  EXPECT_EQ(second_url, playlist->item_at(0)->OriginalMetadata().url());

}

// Regression test: adding an XSPF file with a title to an existing playlist renamed the playlist, the title is only used for a playlist created for the file.
TEST_F(PlaylistManagerTest, PlaylistFileOnlyRenamesNewPlaylist) {

  WaitForOpenPlaylistsRestored();
  const QString path = temp_dir_.filePath(u"file name.xspf"_s);
  {
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write("<?xml version=\"1.0\" encoding=\"UTF-8\"?><playlist version=\"1\" xmlns=\"http://xspf.org/ns/0/\"><title>File title</title><trackList><track><location>http://127.0.0.1/one.mp3</location><title>One</title></track></trackList></playlist>");
  }
  const QUrl url = QUrl::fromLocalFile(path);

  // Added to, and replacing the songs of, an existing playlist.
  ASSERT_TRUE(playlist_manager_->New(u"My name"_s));
  const int id = playlist_manager_->current_id();
  Playlist *playlist = playlist_manager_->current();
  for (const bool clear_first : {false, true}) {
    SCOPED_TRACE(clear_first);
    playlist->Clear();
    DropUrl(playlist, url, clear_first);
    WaitForLoadedUrls(playlist, 1);
    if (HasFatalFailure()) return;
    EXPECT_EQ(u"My name"_s, playlist_manager_->playlist_name(id));
  }

  // Dropped in a playlist created for the file.
  ASSERT_TRUE(playlist_manager_->New(u"New"_s));
  const int new_id = playlist_manager_->current_id();
  ASSERT_NE(id, new_id);
  MimeData mimedata;
  mimedata.setUrls(QList<QUrl>() << url);
  ASSERT_TRUE(playlist_manager_->current()->DropMimeDataInNewPlaylist(&mimedata, Qt::CopyAction));
  WaitForLoadedUrls(playlist_manager_->current(), 1);
  if (HasFatalFailure()) return;
  EXPECT_EQ(u"File title"_s, playlist_manager_->playlist_name(new_id));
  EXPECT_EQ(u"My name"_s, playlist_manager_->playlist_name(id));

  // Renamed by the user, and the file is added again.
  playlist_manager_->Rename(new_id, u"Other name"_s);
  DropUrl(playlist_manager_->current(), url, false);
  WaitForLoadedUrls(playlist_manager_->current(), 2);
  if (HasFatalFailure()) return;
  EXPECT_EQ(u"Other name"_s, playlist_manager_->playlist_name(new_id));

  // Load playlist.
  const QList<Playlist*> old_playlists = playlist_manager_->GetAllPlaylists();
  playlist_manager_->Load(path);
  Playlist *loaded_playlist = nullptr;
  const QList<Playlist*> playlists = playlist_manager_->GetAllPlaylists();
  for (Playlist *open_playlist : playlists) {
    if (!old_playlists.contains(open_playlist)) loaded_playlist = open_playlist;
  }
  ASSERT_NE(nullptr, loaded_playlist);
  EXPECT_EQ(u"file name"_s, playlist_manager_->playlist_name(loaded_playlist->id()));
  WaitForLoadedUrls(loaded_playlist, 1);
  if (HasFatalFailure()) return;
  EXPECT_EQ(u"File title"_s, playlist_manager_->playlist_name(loaded_playlist->id()));

}

// Regression test: URLs still being loaded when the playlist was cleared were inserted in the cleared playlist.
TEST_F(PlaylistManagerTest, ClearingPlaylistCancelsUrlsBeingLoaded) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();

  DropUrl(playlist, CreateLocalFile(u"first.mp3"_s), false);
  playlist_manager_->ClearCurrent();

  // Wait for the loading thread to finish, the task is only added when it has started, then handle the signals it queued.
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  QTest::qWait(200);
  EXPECT_EQ(0, playlist->rowCount(QModelIndex()));

  // URLs added after clearing are inserted.
  DropUrl(playlist, CreateLocalFile(u"second.mp3"_s), false);
  WaitForLoadedUrls(playlist, 1);
  EXPECT_EQ(1, playlist->rowCount(QModelIndex()));

}

// Regression test: the items of a smart playlist still being generated when the playlist was cleared were inserted in the cleared playlist.
TEST_F(PlaylistManagerTest, ClearingPlaylistCancelsSmartPlaylistBeingGenerated) {

  // Generates a stream item, without a collection.
  class StreamGenerator : public PlaylistGenerator {
   public:
    Type type() const override { return Type::Query; }
    void Load(const QByteArray &data) override { Q_UNUSED(data) }
    QByteArray Save() const override { return QByteArray(); }
    PlaylistItemPtrList Generate() override { return PlaylistItemPtrList() << MakeStreamItem(u"Generated"_s); }
  };

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();

  playlist->InsertSmartPlaylist(make_shared<StreamGenerator>());
  playlist_manager_->ClearCurrent();

  // Wait for the generating thread to finish, then handle the signals it queued.
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  QTest::qWait(200);
  EXPECT_EQ(0, playlist->rowCount(QModelIndex()));

  // A smart playlist inserted after clearing is inserted.
  playlist->InsertSmartPlaylist(make_shared<StreamGenerator>());
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return playlist->rowCount(QModelIndex()) == 1; }, 10000));

}

// Adding URLs without replacing the playlist doesn't cancel the URLs being loaded.
TEST_F(PlaylistManagerTest, AppendingKeepsUrlsBeingLoaded) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();

  DropUrl(playlist, CreateLocalFile(u"first.mp3"_s), false);
  DropUrl(playlist, CreateLocalFile(u"second.mp3"_s), false);

  WaitForLoadedUrls(playlist, 2);
  EXPECT_EQ(2, playlist->rowCount(QModelIndex()));

}

// Regression test: the inserter was deleted with deleteLater() from the loading thread, so when deferred deletes were processed before its queued signals, it was deleted before the songs were inserted.
TEST_F(PlaylistManagerTest, LoadedUrlsAreInsertedWhenDeferredDeletesAreProcessedFirst) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();

  DropUrl(playlist, CreateLocalFile(u"song.mp3"_s), false);

  // Wait for the loading thread to finish, without handling the signals it queued, then process the deferred deletes before them, like QTest::qWaitFor() does.
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

  WaitForLoadedUrls(playlist, 1);
  EXPECT_EQ(1, playlist->rowCount(QModelIndex()));

}

// Regression test: a load updated the first item with the same URL, also when it was not added by that load.
TEST_F(PlaylistManagerTest, LoadOnlyUpdatesItsOwnItems) {

  EXPECT_EQ(QStringList() << u"Stream"_s << u"Loaded"_s, TitlesAfterLoadFinished(false));

}

// The items which were inserted before the load was cancelled are still updated, but not the other items with the same URL.
TEST_F(PlaylistManagerTest, CancelledLoadOnlyUpdatesItsOwnItems) {

  EXPECT_EQ(QStringList() << u"Stream"_s << u"Loaded"_s, TitlesAfterLoadFinished(true));

}

// Regression test: when files which were already in the restored playlist were added again, the restored items got the loaded metadata, and the added items only had the filename.
TEST_F(PlaylistManagerTest, AddingFilesOfRestoredItemsAgainLoadsAddedItems) {

  QList<QUrl> urls;
  for (const QString &filename : {u"first.flac"_s, u"second.flac"_s}) {
    const QString path = temp_dir_.filePath(filename);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, path));
    urls << QUrl::fromLocalFile(path);
  }
  const auto add_files = [this, &urls]() {
    MimeData mimedata(false);
    mimedata.setUrls(urls);
    playlist_manager_->current()->dropMimeData(&mimedata, Qt::CopyAction, -1, 0, QModelIndex());
  };
  // The metadata is loaded for each row, the first file is already loaded when it's inserted.
  const auto is_loaded = [this](const int row) {
    const Playlist *playlist = playlist_manager_->current();
    return playlist->has_item_at(row) && playlist->item_at(row)->EffectiveMetadata().init_from_file();
  };

  WaitForOpenPlaylistsRestored();
  const int id = playlist_manager_->current_id();
  add_files();
  ASSERT_TRUE(QTest::qWaitFor([&is_loaded]() { return is_loaded(0) && is_loaded(1); }, 10000));
  playlist_manager_->current()->SavePending();
  ASSERT_EQ(2, WaitForSavedItems(id).count());

  RestartPlaylistManager();
  WaitForOpenPlaylistsRestored();
  ASSERT_EQ(id, playlist_manager_->current_id());
  ASSERT_EQ(2, playlist_manager_->current()->rowCount(QModelIndex()));
  ASSERT_FALSE(is_loaded(1));

  add_files();
  EXPECT_TRUE(QTest::qWaitFor([&is_loaded]() { return is_loaded(2) && is_loaded(3); }, 5000));
  EXPECT_EQ(4, playlist_manager_->current()->rowCount(QModelIndex()));
  EXPECT_FALSE(is_loaded(0));
  EXPECT_FALSE(is_loaded(1));

}

// The queue of an open playlist is reported with the playlist, a closed playlist isn't used anymore.
TEST_F(PlaylistManagerTest, QueueChangedIsOnlySentForOpenPlaylists) {

  const int id = AddPlaylistWithPendingItem(true);
  Playlist *playlist = playlist_manager_->playlist(id);
  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::QueueChanged);

  Q_EMIT playlist->QueueChanged();
  ASSERT_EQ(1, spy.count());
  EXPECT_EQ(playlist, spy.first().at(0).value<Playlist*>());

  ASSERT_TRUE(playlist_manager_->Close(id));
  spy.clear();
  Q_EMIT playlist->QueueChanged();
  EXPECT_EQ(0, spy.count());

}

TEST_F(PlaylistManagerTest, PlayableItemsChangedIsOnlySentForOpenPlaylists) {

  const int id = AddPlaylistWithPendingItem(true);
  Playlist *playlist = playlist_manager_->playlist(id);
  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PlayableItemsChanged);

  Q_EMIT playlist->PlayableItemsChanged();
  ASSERT_EQ(1, spy.count());
  EXPECT_EQ(playlist, spy.first().at(0).value<Playlist*>());

  ASSERT_TRUE(playlist_manager_->Close(id));
  spy.clear();
  Q_EMIT playlist->PlayableItemsChanged();
  EXPECT_EQ(0, spy.count());

}

// The dynamic mode of an open playlist is reported with the playlist, a closed playlist isn't used anymore.
TEST_F(PlaylistManagerTest, DynamicModeChangedIsOnlySentForOpenPlaylists) {

  const int id = AddPlaylistWithPendingItem(true);
  Playlist *playlist = playlist_manager_->playlist(id);
  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::DynamicModeChanged);

  Q_EMIT playlist->DynamicModeChanged(true);
  ASSERT_EQ(1, spy.count());
  EXPECT_EQ(playlist, spy.first().at(0).value<Playlist*>());

  ASSERT_TRUE(playlist_manager_->Close(id));
  spy.clear();
  Q_EMIT playlist->DynamicModeChanged(true);
  EXPECT_EQ(0, spy.count());

}

// Saving a playlist to a file while it's restoring, like when it's saved right after starting, writes the restored items, not only the items added while restoring.
TEST_F(PlaylistManagerTest, SaveRestoringPlaylistWritesRestoredItems) {

  WaitForOpenPlaylistsRestored();
  const int id = playlist_manager_->current_id();
  Playlist *playlist = playlist_manager_->current();
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Restored1"_s) << MakeStreamItem(u"Restored2"_s));
  playlist->SavePending();
  ASSERT_EQ(2, WaitForSavedItems(id).count());

  RestartPlaylistManager();
  playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);
  ASSERT_TRUE(playlist->is_restoring());

  const QString filename = temp_dir_.filePath(u"saved.m3u"_s);
  playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);
  WaitForRestoreFinished(playlist);
  ASSERT_TRUE(QTest::qWaitFor([&filename]() { return QFile::exists(filename); }, 5000));

  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  const QString data = QString::fromUtf8(file.readAll());
  EXPECT_TRUE(data.contains("http://example.com/Restored1"_L1)) << data.toStdString();
  EXPECT_TRUE(data.contains("http://example.com/Restored2"_L1)) << data.toStdString();

}

// Regression test: a closed favorite playlist was exported from the database before its pending changes were saved, so the changes were missing in the file.
TEST_F(PlaylistManagerTest, SaveClosedFavoritePlaylistWritesPendingChanges) {

  WaitForOpenPlaylistsRestored();
  const int id = AddPlaylistWithPendingItem(true);
  ASSERT_TRUE(playlist_manager_->playlist(id)->has_pending_save());
  ASSERT_TRUE(playlist_manager_->Close(id));
  ASSERT_FALSE(playlist_manager_->IsPlaylistOpen(id));

  const QString filename = temp_dir_.filePath(u"saved.m3u"_s);
  playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);
  // The pending changes are saved to the database from the event loop, reading the playlist from the database finishes before that.
  QThreadPool::globalInstance()->waitForDone();
  ASSERT_TRUE(QTest::qWaitFor([&filename]() { return QFile::exists(filename); }, 5000));

  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  const QString data = QString::fromUtf8(file.readAll());
  EXPECT_TRUE(data.contains("http://example.com/Added"_L1)) << data.toStdString();

}

// When the favorite playlist was closed while it was restoring, the file has the restored items and the items added while restoring.
TEST_F(PlaylistManagerTest, SaveClosedRestoringFavoritePlaylistWritesAllItems) {

  WaitForOpenPlaylistsRestored();
  const int id = playlist_manager_->current_id();
  playlist_manager_->Favorite(id, true);
  playlist_manager_->current()->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Restored"_s));
  playlist_manager_->current()->SavePending();
  ASSERT_EQ(1, WaitForSavedItems(id).count());
  // The last playlist can't be closed.
  playlist_manager_->New(u"Second"_s);
  WaitForOpenPlaylistsRestored();

  RestartPlaylistManager();
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);
  ASSERT_TRUE(playlist->is_restoring());
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
  ASSERT_TRUE(playlist_manager_->Close(id));

  const QString filename = temp_dir_.filePath(u"saved.m3u"_s);
  playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);
  ASSERT_TRUE(QTest::qWaitFor([&filename]() { return QFile::exists(filename); }, 5000));

  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  const QString data = QString::fromUtf8(file.readAll());
  EXPECT_TRUE(data.contains("http://example.com/Restored"_L1)) << data.toStdString();
  EXPECT_TRUE(data.contains("http://example.com/Added"_L1)) << data.toStdString();

}

// Regression test: saving a playlist which isn't loaded to a file read its CUE sheets in the database thread, so saving the playlists and exiting waited for CUE sheets on an unreachable share.
TEST_F(PlaylistManagerTest, SavePlaylistReadsCueSheetsInFileThreads) {

  WaitForOpenPlaylistsRestored();

  const QString cue_path = temp_dir_.filePath(u"album.cue"_s);
  {
    QFile cue_file(cue_path);
    ASSERT_TRUE(cue_file.open(QIODevice::WriteOnly));
    cue_file.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n");
  }
  // The tracks of a CUE sheet without its audio file are skipped.
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir_.filePath(u"album.flac"_s)));
  Song cue_song(Song::Source::LocalFile);
  cue_song.Init(u"Saved title"_s, u"Artist"_s, u"Album"_s, 0, 180'000'000'000LL);
  cue_song.set_url(QUrl::fromLocalFile(temp_dir_.filePath(u"album.flac"_s)));
  cue_song.set_cue_path(cue_path);
  cue_song.set_filetype(Song::FileType::FLAC);
  cue_song.set_valid(true);
  const int id = playlist_backend_->CreatePlaylist(u"CUE"_s, QString());
  ASSERT_NE(-1, id);
  playlist_backend_->SavePlaylist(id, PlaylistItemSaveDataList() << PlaylistItem::NewFromSong(cue_song)->CreateSaveData(), -1, nullptr);

  // Keep the file threads busy, like reading files on an unreachable share.
  QThreadPool *thread_pool = Playlist::FileThreadPool();
  const SharedPtr<QSemaphore> semaphore = make_shared<QSemaphore>();
  const SharedPtr<QSemaphore> started = make_shared<QSemaphore>();
  const int thread_count = thread_pool->maxThreadCount();
  for (int i = 0; i < thread_count; ++i) {
    thread_pool->start([semaphore, started]() {
      started->release();
      semaphore->acquire();
    });
  }
  QScopeGuard release_threads([semaphore, thread_count]() { semaphore->release(thread_count); });
  ASSERT_TRUE(started->tryAcquire(thread_count, 5000));

  const QString filename = temp_dir_.filePath(u"saved.m3u"_s);
  playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);

  // The items are read in the database thread, the CUE sheet waits for the file threads.
  QSignalSpy spy(&*playlist_backend_, &PlaylistBackend::PlaylistSaved);
  playlist_backend_->NotifyPlaylistSavedAsync(id, 1);
  ASSERT_TRUE(spy.wait(5000));
  QCoreApplication::processEvents();
  EXPECT_FALSE(QFile::exists(filename));

  release_threads.dismiss();
  semaphore->release(thread_count);
  ASSERT_TRUE(QTest::qWaitFor([&filename]() { return QFile::exists(filename); }, 5000));

  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  const QString data = QString::fromUtf8(file.readAll());
  EXPECT_TRUE(data.contains("CUE title"_L1)) << data.toStdString();
  EXPECT_FALSE(data.contains("Saved title"_L1)) << data.toStdString();

}

// Regression test: exiting didn't wait for a playlist being saved to a file while its CUE sheets were read, so the file was never written.
TEST_F(PlaylistManagerTest, ExitingWaitsForPlaylistBeingSavedToFile) {

  WaitForOpenPlaylistsRestored();

  const QString cue_path = temp_dir_.filePath(u"album.cue"_s);
  {
    QFile cue_file(cue_path);
    ASSERT_TRUE(cue_file.open(QIODevice::WriteOnly));
    cue_file.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n");
  }
  // The tracks of a CUE sheet without its audio file are skipped.
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir_.filePath(u"album.flac"_s)));
  Song cue_song(Song::Source::LocalFile);
  cue_song.Init(u"Saved title"_s, u"Artist"_s, u"Album"_s, 0, 180'000'000'000LL);
  cue_song.set_url(QUrl::fromLocalFile(temp_dir_.filePath(u"album.flac"_s)));
  cue_song.set_cue_path(cue_path);
  cue_song.set_filetype(Song::FileType::FLAC);
  cue_song.set_valid(true);
  const int id = playlist_backend_->CreatePlaylist(u"CUE"_s, QString());
  ASSERT_NE(-1, id);
  playlist_backend_->SavePlaylist(id, PlaylistItemSaveDataList() << PlaylistItem::NewFromSong(cue_song)->CreateSaveData(), -1, nullptr);

  // Keep the file threads busy, like reading files on an unreachable share.
  QThreadPool *thread_pool = Playlist::FileThreadPool();
  const SharedPtr<QSemaphore> semaphore = make_shared<QSemaphore>();
  const SharedPtr<QSemaphore> started = make_shared<QSemaphore>();
  const int thread_count = thread_pool->maxThreadCount();
  for (int i = 0; i < thread_count; ++i) {
    thread_pool->start([semaphore, started]() {
      started->release();
      semaphore->acquire();
    });
  }
  QScopeGuard release_threads([semaphore, thread_count]() { semaphore->release(thread_count); });
  ASSERT_TRUE(started->tryAcquire(thread_count, 5000));

  const QString filename = temp_dir_.filePath(u"saved.m3u"_s);
  playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);

  // The items are read in the database thread, the CUE sheet waits for the file threads.
  QSignalSpy spy(&*playlist_backend_, &PlaylistBackend::PlaylistSaved);
  playlist_backend_->NotifyPlaylistSavedAsync(id, 1);
  ASSERT_TRUE(spy.wait(5000));
  QCoreApplication::processEvents();

  QSignalSpy pending_saved_spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  bool file_exists_when_saved = false;
  QObject::connect(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved, &*playlist_manager_, [&filename, &file_exists_when_saved]() { file_exists_when_saved = QFile::exists(filename); });
  playlist_manager_->SavePendingPlaylistsAsync();
  QCoreApplication::processEvents();
  EXPECT_EQ(0, pending_saved_spy.count());
  EXPECT_FALSE(QFile::exists(filename));

  release_threads.dismiss();
  semaphore->release(thread_count);
  ASSERT_TRUE(QTest::qWaitFor([&pending_saved_spy]() { return pending_saved_spy.count() > 0; }, 5000));
  EXPECT_EQ(1, pending_saved_spy.count());
  EXPECT_TRUE(file_exists_when_saved);

}

// Exiting waits for reading the songs from the database too, also when that fails and nothing is written, and saving a file before exiting isn't reported as exiting.
TEST_F(PlaylistManagerTest, ExitingFinishesWhenPlaylistBeingSavedToFileCannotBeRead) {

  WaitForOpenPlaylistsRestored();
  const int id = playlist_backend_->CreatePlaylist(u"Closed"_s, QString());
  ASSERT_NE(-1, id);
  playlist_backend_->SavePlaylist(id, PlaylistItemSaveDataList() << MakeStreamItem(u"Added"_s)->CreateSaveData(), -1, nullptr);

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  const QString filename = temp_dir_.filePath(u"saved.m3u"_s);
  playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);
  ASSERT_TRUE(QTest::qWaitFor([&filename]() { return QFile::exists(filename); }, 5000));
  EXPECT_EQ(0, spy.count());

  SetPlaylistItemsReadable(false);
  const QString unread_filename = temp_dir_.filePath(u"unread.m3u"_s);
  playlist_manager_->Save(id, u"Saved"_s, unread_filename, PlaylistSettings::PathType::Absolute);
  playlist_manager_->SavePendingPlaylistsAsync();
  EXPECT_EQ(0, spy.count());
  ASSERT_TRUE(QTest::qWaitFor([&spy]() { return spy.count() > 0; }, 5000));
  EXPECT_EQ(1, spy.count());
  EXPECT_FALSE(QFile::exists(unread_filename));
  SetPlaylistItemsReadable(true);

}

// Regression test: exiting waited for the CUE sheets of all the playlists being restored, also when there was nothing to save, which can take long on an unreachable share.
TEST_F(PlaylistManagerTest, ExitingOnlyWaitsForCueSheetsWhenPlaylistHasChanges) {

  WaitForOpenPlaylistsRestored();

  const QString cue_path = temp_dir_.filePath(u"album.cue"_s);
  {
    QFile cue_file(cue_path);
    ASSERT_TRUE(cue_file.open(QIODevice::WriteOnly));
    cue_file.write("FILE \"album.flac\" WAVE\n  TRACK 01 AUDIO\n    TITLE \"CUE title\"\n    INDEX 01 00:00:00\n");
  }
  ASSERT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, temp_dir_.filePath(u"album.flac"_s)));
  Song cue_song(Song::Source::LocalFile);
  cue_song.Init(u"Saved title"_s, u"Artist"_s, u"Album"_s, 0, 180'000'000'000LL);
  cue_song.set_url(QUrl::fromLocalFile(temp_dir_.filePath(u"album.flac"_s)));
  cue_song.set_cue_path(cue_path);
  cue_song.set_filetype(Song::FileType::FLAC);
  cue_song.set_valid(true);

  for (const bool cue_step_started : {false, true}) {
    for (const bool changed : {false, true}) {
      SCOPED_TRACE(testing::Message() << "CUE step started: " << cue_step_started << ", changed: " << changed);

      const int id = playlist_backend_->CreatePlaylist(u"CUE"_s, QString());
      ASSERT_NE(-1, id);
      playlist_backend_->SavePlaylist(id, PlaylistItemSaveDataList() << PlaylistItem::NewFromSong(cue_song)->CreateSaveData(), -1, nullptr);

      // Keep the file threads busy, like reading files on an unreachable share.
      QThreadPool *thread_pool = Playlist::FileThreadPool();
      const SharedPtr<QSemaphore> semaphore = make_shared<QSemaphore>();
      const SharedPtr<QSemaphore> started = make_shared<QSemaphore>();
      const int thread_count = thread_pool->maxThreadCount();
      for (int i = 0; i < thread_count; ++i) {
        thread_pool->start([semaphore, started]() {
          started->release();
          semaphore->acquire();
        });
      }
      QScopeGuard release_threads([semaphore, thread_count]() { semaphore->release(thread_count); });
      ASSERT_TRUE(started->tryAcquire(thread_count, 5000));

      playlist_manager_->Open(id);
      Playlist *playlist = playlist_manager_->playlist(id);
      ASSERT_NE(nullptr, playlist);
      if (cue_step_started) {
        // The items are read in the global thread pool, then the CUE step waits for a file thread.
        QThreadPool::globalInstance()->waitForDone();
        QCoreApplication::processEvents();
      }
      ASSERT_TRUE(playlist->is_restoring());
      if (changed) {
        playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
      }

      QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
      playlist_manager_->SavePendingPlaylistsAsync();
      if (changed) {
        QTest::qWait(200);
        EXPECT_EQ(0, spy.count());
      }
      else {
        EXPECT_TRUE(QTest::qWaitFor([&spy]() { return spy.count() > 0; }, 5000));
        // The saved items are not in the playlist, a change made now restores them before it's saved, so they are not replaced.
        EXPECT_TRUE(playlist->has_unrestored_items());
        EXPECT_EQ(0, playlist->rowCount());
      }

      release_threads.dismiss();
      semaphore->release(thread_count);
      EXPECT_TRUE(QTest::qWaitFor([&spy]() { return spy.count() > 0; }, 5000));
      EXPECT_EQ(1, spy.count());
      ASSERT_TRUE(thread_pool->waitForDone(5000));
      // The save is queued before the playlist backend exits.
      QCoreApplication::processEvents();
      EXPECT_EQ(changed ? QStringList({u"CUE title"_s, u"Added"_s}) : QStringList(u"CUE title"_s), SavedTitles(id));

      if (!changed) {
        playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added later"_s));
        playlist->SavePending();
        WaitForRestoreFinished(playlist);
        playlist->SavePending();
        QCoreApplication::processEvents();
        EXPECT_EQ(QStringList({u"CUE title"_s, u"Added later"_s}), SavedTitles(id));
      }
    }
  }

}

// Shows the playlist in the view like PlaylistContainer::SetViewModel() does when the current playlist changes.
void ShowPlaylist(PlaylistView *view, Playlist *playlist) {
  playlist->IgnoreSorting(true);
  view->setModel(playlist->filter());
  view->SetPlaylist(playlist);
  playlist->IgnoreSorting(false);
}

// Switching playlists keeps the sort state of each playlist, the playlist shown doesn't get the sort state of the playlist shown before from the header, which would sort it when items are added with auto sort.
TEST_F(PlaylistManagerTest, SwitchingPlaylistsKeepsTheirSortState) {

  WaitForOpenPlaylistsRestored();
  PlaylistView *view = playlist_container_.view();

  Playlist *first_playlist = playlist_manager_->current();
  first_playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"B"_s) << MakeStreamItem(u"A"_s));
  ShowPlaylist(view, first_playlist);
  first_playlist->sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  ASSERT_TRUE(first_playlist->is_sorted());

  playlist_manager_->New(u"Second"_s);
  Playlist *second_playlist = playlist_manager_->current();
  WaitForRestoreFinished(second_playlist);
  second_playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Z"_s) << MakeStreamItem(u"Y"_s));
  ShowPlaylist(view, second_playlist);
  EXPECT_FALSE(second_playlist->is_sorted());
  EXPECT_EQ(-1, view->header()->sortIndicatorSection());

  // The items added with auto sort are added at the end, the playlist is not sorted.
  second_playlist->set_auto_sort(true);
  second_playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"X"_s));
  EXPECT_EQ(u"Z"_s, second_playlist->item_at(0)->EffectiveMetadata().title());
  EXPECT_EQ(u"X"_s, second_playlist->item_at(2)->EffectiveMetadata().title());

  ShowPlaylist(view, first_playlist);
  EXPECT_TRUE(first_playlist->is_sorted());
  EXPECT_EQ(Playlist::Column::Title, first_playlist->sort_column());
  EXPECT_EQ(static_cast<int>(Playlist::Column::Title), view->header()->sortIndicatorSection());

}

QStringList SelectedTitles(const PlaylistView *view) {

  QStringList titles;
  const QModelIndexList indexes = view->selectionModel()->selectedRows(static_cast<int>(Playlist::Column::Title));
  for (const QModelIndex &idx : indexes) {
    titles << idx.data().toString();
  }
  titles.sort();
  return titles;

}

// Regression test: the selection was kept by its first and last row, after sorting the summary had the wrong number of selected songs, and other songs were selected when switching back to the playlist.
TEST_F(PlaylistManagerTest, SelectionIsKeptWhenRowsAreSortedOrInserted) {

  playlist_container_.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));
  WaitForOpenPlaylistsRestored();
  PlaylistView *view = playlist_container_.view();

  QString summary;
  QObject::connect(&*playlist_manager_, &PlaylistManager::SummaryTextChanged, &playlist_container_, [&summary](const QString &text) { summary = text; });

  const int first_id = playlist_manager_->current_id();
  Playlist *first_playlist = playlist_manager_->current();
  PlaylistItemPtrList items;
  for (const QString &title : {u"J"_s, u"I"_s, u"H"_s, u"G"_s, u"F"_s, u"E"_s, u"D"_s, u"C"_s, u"B"_s, u"A"_s}) {
    items << MakeStreamItem(title);
  }
  first_playlist->InsertItems(items);
  playlist_manager_->SetCurrentPlaylist(first_id);
  ASSERT_EQ(first_playlist->filter(), view->model());

  view->selectionModel()->select(QItemSelection(view->model()->index(1, 0), view->model()->index(3, view->model()->columnCount() - 1)), QItemSelectionModel::ClearAndSelect);
  ASSERT_EQ(QStringList({u"G"_s, u"H"_s, u"I"_s}), SelectedTitles(view));
  EXPECT_TRUE(summary.startsWith(u"3 selected of"_s)) << summary.toStdString();

  first_playlist->sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  ASSERT_EQ(u"A"_s, first_playlist->item_at(0)->EffectiveMetadata().title());
  EXPECT_EQ(QStringList({u"G"_s, u"H"_s, u"I"_s}), SelectedTitles(view));
  EXPECT_TRUE(summary.startsWith(u"3 selected of"_s)) << summary.toStdString();

  playlist_manager_->New(u"Second"_s);
  WaitForRestoreFinished(playlist_manager_->current());

  // A song inserted between the selected songs while the playlist isn't shown is not selected.
  first_playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"New"_s), 7);
  ASSERT_EQ(u"New"_s, first_playlist->item_at(7)->EffectiveMetadata().title());

  playlist_manager_->SetCurrentPlaylist(first_id);
  ASSERT_EQ(first_playlist->filter(), view->model());
  EXPECT_EQ(QStringList({u"G"_s, u"H"_s, u"I"_s}), SelectedTitles(view));
  EXPECT_TRUE(summary.startsWith(u"3 selected of"_s)) << summary.toStdString();

}

// Regression test: the summary was updated before the filter handled removed rows, so the length of the selected songs was taken from other rows.
TEST_F(PlaylistManagerTest, SummaryHasLengthOfSelectedSongsAfterRowsAreRemoved) {

  playlist_container_.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));
  WaitForOpenPlaylistsRestored();
  PlaylistView *view = playlist_container_.view();

  QString summary;
  QObject::connect(&*playlist_manager_, &PlaylistManager::SummaryTextChanged, &playlist_container_, [&summary](const QString &text) { summary = text; });

  const int id = playlist_manager_->current_id();
  Playlist *playlist = playlist_manager_->current();
  PlaylistItemPtrList items;
  for (int i = 1; i <= 6; ++i) {
    Song song(Song::Source::Stream);
    song.Init(u"Title"_s + QString::number(i), u"Artist"_s, u"Album"_s, i * 60 * kNsecPerSec);
    song.set_url(QUrl(u"http://example.com/"_s + QString::number(i)));
    items << PlaylistItem::NewFromSong(song);
  }
  playlist->InsertItems(items);
  playlist_manager_->SetCurrentPlaylist(id);
  ASSERT_EQ(playlist->filter(), view->model());

  view->selectionModel()->select(QItemSelection(view->model()->index(3, 0), view->model()->index(4, view->model()->columnCount() - 1)), QItemSelectionModel::ClearAndSelect);
  ASSERT_TRUE(summary.startsWith(u"2 selected of 6 track"_s)) << summary.toStdString();
  const QString expected_summary = QString(summary).replace(u"of 6 track"_s, u"of 4 track"_s);

  ASSERT_TRUE(playlist->removeRows(0, 2));
  ASSERT_EQ(4, playlist->rowCount());
  EXPECT_EQ(expected_summary, summary);

}

// Drags the data over the tab and drops it.
void DropOnTab(PlaylistTabBar *tab_bar, const int tab_index, const QMimeData *mimedata) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
  const QPointF pos = tab_bar->tabRect(tab_index).center();
#else
  const QPoint pos = tab_bar->tabRect(tab_index).center();
#endif
  QDragEnterEvent drag_enter_event(pos, Qt::CopyAction | Qt::MoveAction, mimedata, Qt::LeftButton, Qt::NoModifier);
  QCoreApplication::sendEvent(tab_bar, &drag_enter_event);
  ASSERT_TRUE(drag_enter_event.isAccepted());
  QDragMoveEvent drag_move_event(pos, Qt::CopyAction | Qt::MoveAction, mimedata, Qt::LeftButton, Qt::NoModifier);
  QCoreApplication::sendEvent(tab_bar, &drag_move_event);
  ASSERT_TRUE(drag_move_event.isAccepted());
  QDropEvent drop_event(pos, Qt::CopyAction | Qt::MoveAction, mimedata, Qt::LeftButton, Qt::NoModifier);
  QCoreApplication::sendEvent(tab_bar, &drop_event);
}

// Regression test: rows dropped on the tab of their own playlist were moved to the end of the playlist.
TEST_F(PlaylistManagerTest, RowsDroppedOnOwnTabAreNotMoved) {

  WaitForOpenPlaylistsRestored();
  Playlist *first_playlist = playlist_manager_->current();
  playlist_manager_->New(u"Second"_s);
  Playlist *second_playlist = playlist_manager_->current();
  ASSERT_NE(first_playlist, second_playlist);
  WaitForOpenPlaylistsRestored();

  const PlaylistItemPtrList items = PlaylistItemPtrList() << MakeStreamItem(u"A"_s) << MakeStreamItem(u"B"_s) << MakeStreamItem(u"C"_s);
  first_playlist->InsertItems(items);
  const int undo_count = first_playlist->undo_stack()->count();

  PlaylistTabBar tab_bar;
  // The manager is owned by the test.
  tab_bar.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));
  tab_bar.InsertTab(first_playlist->id(), 0, u"First"_s, false);
  tab_bar.InsertTab(second_playlist->id(), 1, u"Second"_s, false);
  QObject::connect(&tab_bar, &PlaylistTabBar::CurrentIdChanged, &*playlist_manager_, &PlaylistManager::SetCurrentPlaylist);
  tab_bar.resize(tab_bar.sizeHint());
  tab_bar.show();
  tab_bar.setCurrentIndex(1);
  ASSERT_EQ(second_playlist, playlist_manager_->current());

  ScopedPtr<QMimeData> mimedata(first_playlist->mimeData(QModelIndexList() << first_playlist->index(0, 0)));
  ASSERT_TRUE(mimedata);

  // The tab is selected, but the rows are not moved.
  DropOnTab(&tab_bar, 0, mimedata.get());
  if (HasFatalFailure()) return;
  EXPECT_EQ(first_playlist, playlist_manager_->current());
  ASSERT_EQ(items.count(), first_playlist->rowCount(QModelIndex()));
  for (int row = 0; row < items.count(); ++row) {
    EXPECT_EQ(items[row], first_playlist->item_at(row)) << row;
  }
  EXPECT_EQ(undo_count, first_playlist->undo_stack()->count());

  // Rows dropped on the tab of another playlist are still added to it.
  DropOnTab(&tab_bar, 1, mimedata.get());
  if (HasFatalFailure()) return;
  EXPECT_EQ(second_playlist, playlist_manager_->current());
  ASSERT_EQ(1, second_playlist->rowCount(QModelIndex()));
  EXPECT_EQ(u"A"_s, second_playlist->item_at(0)->EffectiveMetadata().title());

}

// Regression test: the timer which selects the hovered tab was still running after a drop, so when a dynamic smart playlist dropped on a tab was opened in a new playlist, the view went back to the hovered tab.
TEST_F(PlaylistManagerTest, HoveredTabIsNotSelectedAfterDrop) {

  WaitForOpenPlaylistsRestored();
  Playlist *first_playlist = playlist_manager_->current();
  playlist_manager_->New(u"Second"_s);
  Playlist *second_playlist = playlist_manager_->current();
  ASSERT_NE(first_playlist, second_playlist);
  WaitForOpenPlaylistsRestored();
  first_playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"A"_s));

  PlaylistTabBar tab_bar;
  // The manager is owned by the test.
  tab_bar.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));
  tab_bar.InsertTab(first_playlist->id(), 0, u"First"_s, false);
  tab_bar.InsertTab(second_playlist->id(), 1, u"Second"_s, false);
  QObject::connect(&tab_bar, &PlaylistTabBar::CurrentIdChanged, &*playlist_manager_, &PlaylistManager::SetCurrentPlaylist);
  tab_bar.resize(tab_bar.sizeHint());
  tab_bar.show();

  ScopedPtr<QMimeData> mimedata(first_playlist->mimeData(QModelIndexList() << first_playlist->index(0, 0)));
  ASSERT_TRUE(mimedata);
  DropOnTab(&tab_bar, 0, mimedata.get());
  if (HasFatalFailure()) return;
  ASSERT_EQ(0, tab_bar.currentIndex());

  // Another playlist is shown after the drop, the hovered tab would be selected after 500 ms.
  tab_bar.setCurrentIndex(1);
  EXPECT_FALSE(QTest::qWaitFor([&tab_bar]() { return tab_bar.currentIndex() != 1; }, 1000));
  EXPECT_EQ(second_playlist, playlist_manager_->current());

}

// Regression test: songs dragged from a playlist of another instance were not added, the rows are only valid in the other instance, but the URLs were ignored.
TEST_F(PlaylistManagerTest, RowsDroppedFromOtherInstanceAreAddedByUrl) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();
  const QUrl url = CreateLocalFile(u"song.mp3"_s);

  // The data of another instance, with a pointer which is not valid here, and another process ID.
  const quintptr other_playlist = 1;
  const qint64 other_pid = QCoreApplication::applicationPid() + 1;
  QByteArray rows_data;
  QDataStream stream(&rows_data, QIODevice::WriteOnly);
  stream.writeRawData(reinterpret_cast<const char*>(&other_playlist), sizeof(other_playlist));
  stream << (QList<int>() << 0);
  stream.writeRawData(reinterpret_cast<const char*>(&other_pid), sizeof(other_pid));
  QMimeData mimedata;
  mimedata.setData(QLatin1String(Playlist::kRowsMimetype), rows_data);
  mimedata.setUrls(QList<QUrl>() << url);

  EXPECT_TRUE(playlist->dropMimeData(&mimedata, Qt::MoveAction, -1, 0, QModelIndex()));
  WaitForLoadedUrls(playlist, 1);
  if (HasFatalFailure()) return;
  ASSERT_EQ(1, playlist->rowCount(QModelIndex()));
  EXPECT_EQ(url, playlist->item_at(0)->OriginalUrl());

}

// Regression test: when the playlist toolbar was hidden, the search field was cleared, but the playlists were still filtered, and there was no search field to clear the filter.
TEST_F(PlaylistManagerTest, HidingToolbarClearsFilters) {

  WaitForOpenPlaylistsRestored();
  playlist_container_.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));

  SongList songs;
  for (const QString &title : {u"One"_s, u"Two"_s}) {
    Song song(Song::Source::Stream);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"https://example.com/"_s + title));
    songs << song;
  }
  playlist_manager_->New(u"First"_s, songs);
  Playlist *first_playlist = playlist_manager_->current();
  playlist_manager_->New(u"Second"_s, songs);
  Playlist *second_playlist = playlist_manager_->current();
  ASSERT_NE(first_playlist, second_playlist);

  const auto show_toolbar = [this](const bool show) {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kShowToolbar, show);
    s.endGroup();
    playlist_container_.ReloadSettings();
  };

  // The header uses the rating delegate when the mouse enters, which is only created by PlaylistView::Init().
  playlist_container_.view()->setHeaderHidden(true);
  playlist_container_.view()->ReloadSettings();
  show_toolbar(true);
  playlist_container_.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&playlist_container_));

  SearchField *search_field = playlist_container_.findChild<SearchField*>();
  ASSERT_NE(nullptr, search_field);

  // Each playlist has its own filter.
  search_field->setText(u"Two"_s);
  EXPECT_EQ(1, second_playlist->filter()->rowCount());
  playlist_manager_->SetCurrentPlaylist(first_playlist->id());
  EXPECT_EQ(QString(), search_field->text());
  search_field->setText(u"Nothing"_s);
  EXPECT_EQ(0, first_playlist->filter()->rowCount());
  EXPECT_EQ(1, second_playlist->filter()->rowCount());

  // The filters are kept when other settings are changed.
  show_toolbar(true);
  EXPECT_EQ(0, first_playlist->filter()->rowCount());
  EXPECT_EQ(1, second_playlist->filter()->rowCount());

  show_toolbar(false);
  EXPECT_EQ(QString(), search_field->text());
  EXPECT_EQ(2, first_playlist->filter()->rowCount());
  EXPECT_EQ(2, second_playlist->filter()->rowCount());

  // The filters are still empty when the toolbar is shown again.
  show_toolbar(true);
  playlist_manager_->SetCurrentPlaylist(second_playlist->id());
  EXPECT_EQ(QString(), search_field->text());
  EXPECT_EQ(2, second_playlist->filter()->rowCount());

  playlist_container_.hide();
  Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup));

}

// Regression test: when a song was added to another playlist than the current one to be played now, the song in the same row of the current playlist was played.
TEST_F(PlaylistManagerTest, PlayRequestedActivatesPlaylistOfSong) {

  WaitForOpenPlaylistsRestored();
  const auto add_playlist = [this](const QString &name) {
    playlist_manager_->New(name);
    Playlist *playlist = playlist_manager_->current();
    playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(name + u'1') << MakeStreamItem(name + u'2') << MakeStreamItem(name + u'3'));
    return playlist;
  };
  Playlist *first_playlist = add_playlist(u"First"_s);
  Playlist *second_playlist = add_playlist(u"Second"_s);
  ASSERT_NE(first_playlist, second_playlist);
  WaitForOpenPlaylistsRestored();

  // Like the main window does.
  int played_row = -1;
  QObject::connect(&*playlist_manager_, &PlaylistManager::PlayRequested, &*playlist_manager_, [this, &played_row](const QModelIndex &idx) { played_row = playlist_manager_->SetActiveToPlaylistOfIndex(idx); });

  playlist_manager_->SetActivePlaylist(first_playlist->id());
  ASSERT_EQ(second_playlist, playlist_manager_->current());
  first_playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"New"_s), 1, true);
  EXPECT_EQ(1, played_row);
  EXPECT_EQ(first_playlist, playlist_manager_->active());
  EXPECT_EQ(second_playlist, playlist_manager_->current());

  // The playlist can also be neither the active nor the current playlist.
  playlist_manager_->SetActivePlaylist(second_playlist->id());
  first_playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Last"_s), -1, true);
  EXPECT_EQ(4, played_row);
  EXPECT_EQ(first_playlist, playlist_manager_->active());

  // The view uses the index of the filter.
  second_playlist->filter()->SetFilterString(u"Second3"_s);
  ASSERT_EQ(1, second_playlist->filter()->rowCount());
  EXPECT_EQ(2, playlist_manager_->SetActiveToPlaylistOfIndex(second_playlist->filter()->index(0, 0)));
  EXPECT_EQ(second_playlist, playlist_manager_->active());

  EXPECT_EQ(-1, playlist_manager_->SetActiveToPlaylistOfIndex(QModelIndex()));
  EXPECT_EQ(second_playlist, playlist_manager_->active());

}

// Regression test: the filter of a large playlist is delayed, and when return was pressed in the search field before it was applied, the current song was played, although it didn't match.
TEST_F(PlaylistManagerTest, KeysInSearchFieldApplyDelayedFilter) {

  WaitForOpenPlaylistsRestored();
  playlist_container_.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));

  constexpr int kSongs = 5000;
  SongList songs;
  songs.reserve(kSongs);
  for (int i = 0; i < kSongs; ++i) {
    Song song(Song::Source::Stream);
    song.Init(u"Title%1"_s.arg(i), u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"https://example.com/%1"_s.arg(i)));
    songs << song;
  }
  playlist_manager_->New(u"Large"_s, songs);
  Playlist *playlist = playlist_manager_->current();
  ASSERT_EQ(kSongs, playlist->rowCount());

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  s.setValue(PlaylistSettings::kShowToolbar, true);
  s.endGroup();
  playlist_container_.ReloadSettings();

  // The header uses the rating delegate when the mouse enters, which is only created by PlaylistView::Init().
  PlaylistView *view = playlist_container_.view();
  view->setHeaderHidden(true);
  view->ReloadSettings();
  playlist_container_.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&playlist_container_));

  SearchField *search_field = playlist_container_.findChild<SearchField*>();
  ASSERT_NE(nullptr, search_field);
  // There is no line edit on macOS, the native search field sends the keys to the search field itself.
  QWidget *key_receiver = search_field->findChild<QLineEdit*>();
  if (!key_receiver) key_receiver = search_field;

  QList<int> played_rows;
  QObject::connect(view, &PlaylistView::PlayItem, view, [playlist, &played_rows](const QModelIndex &idx) { played_rows << playlist->filter()->mapToSource(idx).row(); });

  view->setCurrentIndex(playlist->filter()->index(0, 0));
  search_field->setText(u"Title4321"_s);
  // Not applied yet.
  ASSERT_EQ(kSongs, playlist->filter()->rowCount());
  QTest::keyClick(key_receiver, Qt::Key_Return);
  EXPECT_EQ(1, playlist->filter()->rowCount());
  EXPECT_EQ(QList<int>() << 4321, played_rows);

  search_field->clear();
  ASSERT_EQ(kSongs, playlist->filter()->rowCount());
  view->setCurrentIndex(playlist->filter()->index(0, 0));
  search_field->setText(u"Title1234"_s);
  ASSERT_EQ(kSongs, playlist->filter()->rowCount());
  QTest::keyClick(key_receiver, Qt::Key_Down);
  EXPECT_EQ(1, playlist->filter()->rowCount());
  EXPECT_EQ(1234, playlist->filter()->mapToSource(view->currentIndex()).row());

  playlist_container_.hide();
  Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup));

}

// Regression test: the "No matches found" label and the dynamic playlist controls kept the colors of the old palette when the system theme changed.
TEST_F(PlaylistManagerTest, PlaylistColorsFollowPalette) {

  // The playlist is in a window with a style sheet like in the application, since Qt changes the palette of widgets with a style sheet in another way.
  QWidget window;
  PlaylistContainer *container = new PlaylistContainer(&window);
  StyleSheetLoader stylesheet_loader;
  stylesheet_loader.SetStyleSheet(&window, u":/style/strawberry.css"_s);
  ASSERT_FALSE(window.styleSheet().isEmpty());
  window.ensurePolished();

  const QList<QLabel*> labels = container->view()->findChildren<QLabel*>(Qt::FindDirectChildrenOnly);
  ASSERT_EQ(1, labels.count());
  const QLabel *label = labels.first();
  const DynamicPlaylistControls *controls = container->view()->findChild<DynamicPlaylistControls*>();
  ASSERT_TRUE(controls);

  const QPalette original_palette = QApplication::palette();
  const QScopeGuard restore_palette = qScopeGuard([&original_palette]() { QApplication::setPalette(original_palette); });

  // Changed twice, also when the colors were already changed once.
  for (const QColor &window_color : {QColor(30, 30, 30), QColor(240, 240, 240)}) {
    QPalette palette(window_color);
    const QColor disabled_text_color = window_color.lightness() < 128 ? QColor(110, 111, 112) : QColor(150, 151, 152);
    palette.setColor(QPalette::Disabled, QPalette::Text, disabled_text_color);
    palette.setColor(QPalette::AlternateBase, window_color);
    QApplication::setPalette(palette);
    QCoreApplication::processEvents();

    // The label is drawn with this color.
    EXPECT_EQ(disabled_text_color, label->palette().color(label->foregroundRole())) << label->palette().color(label->foregroundRole()).name().toStdString();

    const QColor background = window_color.lighter(80);
    EXPECT_TRUE(controls->styleSheet().contains(u"rgba(%1, %2, %3, 50%)"_s.arg(background.red()).arg(background.green()).arg(background.blue()))) << controls->styleSheet().toStdString();
  }

}

// Regression test: return in the search field did nothing when the filter had no matches before, since there was no current song anymore.
TEST_F(PlaylistManagerTest, ReturnInSearchFieldPlaysFirstMatchAfterNoMatches) {

  WaitForOpenPlaylistsRestored();
  playlist_container_.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));

  SongList songs;
  for (int i = 0; i < 4; ++i) {
    Song song(Song::Source::Stream);
    song.Init(i < 2 ? u"First%1"_s.arg(i) : u"Second%1"_s.arg(i), u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"https://example.com/%1"_s.arg(i)));
    songs << song;
  }
  playlist_manager_->New(u"Playlist"_s, songs);
  Playlist *playlist = playlist_manager_->current();
  ASSERT_EQ(4, playlist->rowCount());

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  s.setValue(PlaylistSettings::kShowToolbar, true);
  s.endGroup();
  playlist_container_.ReloadSettings();

  // The header uses the rating delegate when the mouse enters, which is only created by PlaylistView::Init().
  PlaylistView *view = playlist_container_.view();
  view->setHeaderHidden(true);
  view->ReloadSettings();
  playlist_container_.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&playlist_container_));

  SearchField *search_field = playlist_container_.findChild<SearchField*>();
  ASSERT_NE(nullptr, search_field);
  // There is no line edit on macOS, the native search field sends the keys to the search field itself.
  QWidget *key_receiver = search_field->findChild<QLineEdit*>();
  if (!key_receiver) key_receiver = search_field;

  QList<int> played_rows;
  QObject::connect(view, &PlaylistView::PlayItem, view, [playlist, &played_rows](const QModelIndex &idx) { played_rows << playlist->filter()->mapToSource(idx).row(); });

  // Nothing is played without a match.
  view->setCurrentIndex(playlist->filter()->index(0, 0));
  search_field->setText(u"None"_s);
  ASSERT_EQ(0, playlist->filter()->rowCount());
  QTest::keyClick(key_receiver, Qt::Key_Return);
  EXPECT_EQ(QList<int>(), played_rows);

  search_field->setText(u"Second"_s);
  ASSERT_EQ(2, playlist->filter()->rowCount());
  ASSERT_FALSE(view->currentIndex().isValid());
  QTest::keyClick(key_receiver, Qt::Key_Return);
  EXPECT_EQ(QList<int>() << 2, played_rows);

  // The current song is played when there is one.
  view->setCurrentIndex(playlist->filter()->index(1, 0));
  QTest::keyClick(key_receiver, Qt::Key_Enter);
  EXPECT_EQ(QList<int>() << 2 << 3, played_rows);

  playlist_container_.hide();
  Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup));

}

// Regression test: down in the search field skipped the first match when the selected song didn't match, and selected nothing when there was only one match.
TEST_F(PlaylistManagerTest, DownInSearchFieldSelectsFirstMatch) {


  WaitForOpenPlaylistsRestored();
  playlist_container_.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));

  SongList songs;
  for (int i = 0; i < 4; ++i) {
    Song song(Song::Source::Stream);
    song.Init(i < 2 ? u"First%1"_s.arg(i) : u"Second%1"_s.arg(i), u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl(u"https://example.com/%1"_s.arg(i)));
    songs << song;
  }
  playlist_manager_->New(u"Playlist"_s, songs);
  Playlist *playlist = playlist_manager_->current();
  ASSERT_EQ(4, playlist->rowCount());

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  s.setValue(PlaylistSettings::kShowToolbar, true);
  s.endGroup();
  playlist_container_.ReloadSettings();

  // The header uses the rating delegate when the mouse enters, which is only created by PlaylistView::Init().
  PlaylistView *view = playlist_container_.view();
  view->setHeaderHidden(true);
  view->ReloadSettings();
  playlist_container_.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&playlist_container_));

  SearchField *search_field = playlist_container_.findChild<SearchField*>();
  ASSERT_NE(nullptr, search_field);
  // There is no line edit on macOS, the native search field sends the keys to the search field itself.
  QWidget *key_receiver = search_field->findChild<QLineEdit*>();
  if (!key_receiver) key_receiver = search_field;

  const auto selected_rows = [playlist, view]() {
    QList<int> rows;
    const QModelIndexList indexes = view->selectionModel()->selectedRows();
    for (const QModelIndex &idx : indexes) rows << playlist->filter()->mapToSource(idx).row();
    return rows;
  };
  const auto current_row = [playlist, view]() { return playlist->filter()->mapToSource(view->currentIndex()).row(); };

  // The first song of the playlist is not skipped without a filter either.
  ASSERT_EQ(QList<int>(), selected_rows());
  QTest::keyClick(key_receiver, Qt::Key_Down);
  EXPECT_EQ(QList<int>() << 0, selected_rows());

  // The matches are after the selected song.
  search_field->setText(u"Second"_s);
  ASSERT_EQ(2, playlist->filter()->rowCount());
  ASSERT_EQ(QList<int>(), selected_rows());
  QTest::keyClick(key_receiver, Qt::Key_Down);
  EXPECT_EQ(QList<int>() << 2, selected_rows());
  EXPECT_EQ(2, current_row());
  // It moves on from a selected match.
  QTest::keyClick(key_receiver, Qt::Key_Down);
  EXPECT_EQ(QList<int>() << 3, selected_rows());

  // The matches are before the selected song.
  search_field->setText(u"First"_s);
  ASSERT_EQ(2, playlist->filter()->rowCount());
  ASSERT_EQ(QList<int>(), selected_rows());
  QTest::keyClick(key_receiver, Qt::Key_PageDown);
  EXPECT_EQ(QList<int>() << 0, selected_rows());

  // There is only one match.
  for (const Qt::Key key : {Qt::Key_Down, Qt::Key_PageUp, Qt::Key_PageDown}) {
    SCOPED_TRACE(key);
    search_field->clear();
    view->setCurrentIndex(playlist->filter()->index(0, 0));
    search_field->setText(u"Second3"_s);
    ASSERT_EQ(1, playlist->filter()->rowCount());
    ASSERT_EQ(QList<int>(), selected_rows());
    QTest::keyClick(key_receiver, key);
    EXPECT_EQ(QList<int>() << 3, selected_rows());
  }

  // The current song is selected when the search was cleared.
  search_field->clear();
  view->setCurrentIndex(playlist->filter()->index(0, 0));
  search_field->setText(u"Second"_s);
  search_field->clear();
  ASSERT_EQ(4, playlist->filter()->rowCount());
  ASSERT_EQ(QList<int>(), selected_rows());
  ASSERT_EQ(2, current_row());
  QTest::keyClick(key_receiver, Qt::Key_Down);
  EXPECT_EQ(QList<int>() << 2, selected_rows());

  playlist_container_.hide();
  Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup));

}

// Regression test: when some of the added URLs were in the collection, these were added before the others, instead of in the order of the URLs.
TEST_F(PlaylistManagerTest, AddedUrlsKeepOrderWhenSomeAreInCollection) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();

  QList<QUrl> urls;
  for (int i = 1; i <= 5; ++i) urls << CreateLocalFile(u"0%1.mp3"_s.arg(i));

  // The second and the fourth file are in the collection.
  collection_backend_->AddDirectory(temp_dir_.path());
  SongList collection_songs;
  for (const int i : {1, 3}) {
    Song song(Song::Source::Collection);
    song.Init(u"Collection %1"_s.arg(i), u"Artist"_s, u"Album"_s, 123);
    song.set_directory_id(1);
    song.set_url(urls.at(i));
    song.set_filetype(Song::FileType::MPEG);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(4);
    collection_songs << song;
  }
  collection_backend_->AddOrUpdateSongs(collection_songs);
  ASSERT_EQ(2, collection_backend_->GetAllSongs().count());

  const auto playlist_urls = [playlist]() {
    QList<QUrl> ret;
    for (int row = 0; row < playlist->rowCount(QModelIndex()); ++row) ret << playlist->item_at(row)->OriginalUrl();
    return ret;
  };

  playlist->InsertUrls(urls);
  WaitForLoadedUrls(playlist, 5);
  if (HasFatalFailure()) return;
  EXPECT_EQ(urls, playlist_urls());
  EXPECT_EQ(u"Collection 1"_s, playlist->item_at(1)->EffectiveMetadata().title());
  EXPECT_EQ(u"Collection 3"_s, playlist->item_at(3)->EffectiveMetadata().title());

  // Only URLs in the collection, which are added at once, in another order.
  playlist->Clear();
  const QList<QUrl> collection_urls = QList<QUrl>() << urls.at(3) << urls.at(1);
  playlist->InsertUrls(collection_urls);
  EXPECT_EQ(collection_urls, playlist_urls());

  // A file which doesn't exist is left out.
  playlist->Clear();
  const QUrl missing_url = QUrl::fromLocalFile(temp_dir_.filePath(u"missing.mp3"_s));
  playlist->InsertUrls(QList<QUrl>() << urls.at(4) << missing_url << urls.at(3) << urls.at(0));
  WaitForLoadedUrls(playlist, 3);
  if (HasFatalFailure()) return;
  EXPECT_EQ(QList<QUrl>() << urls.at(4) << urls.at(3) << urls.at(0), playlist_urls());

}

// Regression test: the text of the tab was used as the name when saving a playlist, where "&" is escaped, so "&&" was in the suggested filename and in the title of the saved playlist.
TEST_F(PlaylistManagerTest, SavingPlaylistUsesNameWithAmpersand) {

  WaitForOpenPlaylistsRestored();
  playlist_container_.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));

  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kLastSavePath, temp_dir_.path());
    s.setValue(PlaylistSettings::kLastSaveExtension, u"xspf"_s);
    s.setValue(PlaylistSettings::kPathType, static_cast<int>(PlaylistSettings::PathType::Absolute));
    s.endGroup();
  }

  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl(u"https://example.com/song"_s));
  playlist_manager_->New(u"Rock & Roll"_s, SongList() << song);
  const int first_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Drum & Bass"_s, SongList() << song);
  const int second_id = playlist_manager_->current_id();

  PlaylistTabBar *tab_bar = playlist_container_.findChild<PlaylistTabBar*>();
  ASSERT_NE(nullptr, tab_bar);

  // Accepts the file dialog with the suggested filename.
  QStringList suggested_filenames;
  QTimer timer;
  QObject::connect(&timer, &QTimer::timeout, &timer, [&suggested_filenames]() {
    QFileDialog *dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
    if (!dialog) return;
    const QStringList filenames = dialog->selectedFiles();
    if (filenames.isEmpty()) return;
    suggested_filenames << QFileInfo(filenames.first()).fileName();
    static_cast<QDialog*>(dialog)->done(QDialog::Accepted);
  });
  timer.start(10);

  const auto saved_playlist = [this](const QString &filename) {
    QFile file(temp_dir_.filePath(filename));
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
  };

  // Another playlist than the current one, and the current one.
  Q_EMIT tab_bar->Save(first_id);
  EXPECT_EQ(QStringList() << u"Rock & Roll.xspf"_s, suggested_filenames);
  EXPECT_TRUE(saved_playlist(u"Rock & Roll.xspf"_s).contains(u"<title>Rock &amp; Roll</title>"_s));

  suggested_filenames.clear();
  ASSERT_EQ(second_id, playlist_manager_->current_id());
  Q_EMIT tab_bar->Save(-1);
  EXPECT_EQ(QStringList() << u"Drum & Bass.xspf"_s, suggested_filenames);
  EXPECT_TRUE(saved_playlist(u"Drum & Bass.xspf"_s).contains(u"<title>Drum &amp; Bass</title>"_s));

  Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup));

}

// Regression test: the dialogs for saving playlists had no parent, so they could be shown on another screen, or behind the main window.
TEST_F(PlaylistManagerTest, DialogsForSavingHaveParent) {

  const QScopeGuard remove_settings = qScopeGuard([]() { Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup)); });
  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kLastSavePath, temp_dir_.path());
    s.setValue(PlaylistSettings::kLastSaveExtension, u"xspf"_s);
    s.setValue(PlaylistSettings::kLastSaveAllPath, temp_dir_.path());
    s.setValue(PlaylistSettings::kLastSaveAllExtension, u"xspf"_s);
    s.setValue(PlaylistSettings::kPathType, static_cast<int>(PlaylistSettings::PathType::Ask_User));
    s.endGroup();
  }

  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl(u"https://example.com/song"_s));
  playlist_manager_->New(u"First"_s, SongList() << song);
  WaitForOpenPlaylistsRestored();

  // Accepts the dialogs, and keeps their class names.
  QStringList dialogs;
  QTimer timer;
  QObject::connect(&timer, &QTimer::timeout, &timer, [this, &dialogs]() {
    QDialog *dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
    if (!dialog) return;
    dialogs << QLatin1String(dialog->metaObject()->className());
    EXPECT_EQ(&playlist_container_, dialog->parentWidget()) << dialogs.last().toStdString();
    if (QMessageBox *message_box = qobject_cast<QMessageBox*>(dialog)) {
      message_box->button(QMessageBox::Yes)->click();
    }
    else {
      dialog->done(QDialog::Accepted);
    }
  });
  timer.start(10);

  playlist_manager_->SaveWithUI(playlist_manager_->current_id(), u"First"_s);
  EXPECT_EQ(QStringList() << u"QFileDialog"_s << u"PlaylistSaveOptionsDialog"_s, dialogs);
  ASSERT_TRUE(QFile::exists(temp_dir_.filePath(u"First.xspf"_s)));

  // The file exists now, so it asks before replacing it.
  dialogs.clear();
  playlist_manager_->SaveAllPlaylists();
  EXPECT_EQ(QStringList() << u"SavePlaylistsDialog"_s << u"PlaylistSaveOptionsDialog"_s << u"QMessageBox"_s, dialogs);

}

// Regression test: saving all playlists replaced existing files without asking.
TEST_F(PlaylistManagerTest, SavingAllPlaylistsAsksBeforeReplacingFiles) {

  const QScopeGuard remove_settings = qScopeGuard([]() { Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup)); });
  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kLastSaveAllPath, temp_dir_.path());
    s.setValue(PlaylistSettings::kLastSaveAllExtension, u"m3u"_s);
    s.setValue(PlaylistSettings::kPathType, static_cast<int>(PlaylistSettings::PathType::Absolute));
    s.endGroup();
  }

  Song song(Song::Source::Stream);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl(u"https://example.com/song"_s));
  playlist_manager_->New(u"First"_s, SongList() << song);
  playlist_manager_->New(u"Second"_s, SongList() << song);
  WaitForOpenPlaylistsRestored();

  const auto write_file = [this](const QString &filename) {
    QFile file(temp_dir_.filePath(filename));
    return file.open(QIODevice::WriteOnly) && file.write("old") == 3;
  };
  const auto read_file = [this](const QString &filename) {
    QFile file(temp_dir_.filePath(filename));
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
  };

  // Accepts the dialog, and answers the question, if there is one.
  QMessageBox::StandardButton answer = QMessageBox::No;
  QStringList questions;
  QStringList details;
  QTimer timer;
  QObject::connect(&timer, &QTimer::timeout, &timer, [&answer, &questions, &details]() {
    QWidget *widget = QApplication::activeModalWidget();
    if (SavePlaylistsDialog *dialog = qobject_cast<SavePlaylistsDialog*>(widget)) {
      static_cast<QDialog*>(dialog)->accept();
    }
    else if (QMessageBox *message_box = qobject_cast<QMessageBox*>(widget)) {
      questions << message_box->text();
      details << message_box->detailedText();
      message_box->button(answer)->click();
    }
  });
  timer.start(10);

  // Nothing is saved when the answer is no, also not the playlist without a file.
  ASSERT_TRUE(write_file(u"First.m3u"_s));
  playlist_manager_->SaveAllPlaylists();
  ASSERT_EQ(1, questions.count());
  EXPECT_TRUE(questions.constFirst().contains("First.m3u"_L1));
  EXPECT_EQ(u"old"_s, read_file(u"First.m3u"_s));
  EXPECT_FALSE(QFile::exists(temp_dir_.filePath(u"Second.m3u"_s)));

  // It only asks once for all the files.
  ASSERT_TRUE(write_file(u"Second.m3u"_s));
  questions.clear();
  details.clear();
  answer = QMessageBox::Yes;
  playlist_manager_->SaveAllPlaylists();
  ASSERT_EQ(1, questions.count());
  EXPECT_EQ(u"First.m3u\nSecond.m3u"_s, details.constFirst());
  EXPECT_TRUE(read_file(u"First.m3u"_s).contains("https://example.com/song"_L1));
  EXPECT_TRUE(read_file(u"Second.m3u"_s).contains("https://example.com/song"_L1));

  // There is no question without existing files.
  const QStringList filenames = QDir(temp_dir_.path()).entryList(QStringList() << u"*.m3u"_s, QDir::Files);
  for (const QString &filename : filenames) {
    ASSERT_TRUE(QFile::remove(temp_dir_.filePath(filename)));
  }
  questions.clear();
  playlist_manager_->SaveAllPlaylists();
  EXPECT_TRUE(questions.isEmpty());
  EXPECT_TRUE(read_file(u"First.m3u"_s).contains("https://example.com/song"_L1));

}

class PlaylistScrollPositionTest : public PlaylistManagerTest {
 protected:
  void SetContainerManager() {
    playlist_container_.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));
  }

  void ShowContainer() {
    SetContainerManager();
    // The view needs a playlist before it's shown.
    playlist_manager_->SetCurrentPlaylist(playlist_manager_->current_id());
    playlist_container_.resize(800, 400);
    playlist_container_.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&playlist_container_));
  }

  int AddPlaylist(const QString &name) {
    playlist_manager_->New(name);
    const int id = playlist_manager_->current_id();
    WaitForOpenPlaylistsRestored();
    PlaylistItemPtrList items;
    for (int i = 0; i < 200; ++i) items << MakeStreamItem(u"Title%1"_s.arg(i));
    playlist_manager_->playlist(id)->InsertItems(items);
    QCoreApplication::processEvents();
    return id;
  }

  QScrollBar *ScrollBar() const { return playlist_container_.view()->verticalScrollBar(); }

  bool RowIsVisible(const int row) const {
    const QModelIndex idx = playlist_container_.view()->model()->index(row, 0);
    const QRect rect = playlist_container_.view()->visualRect(idx);
    return idx.isValid() && playlist_container_.view()->viewport()->rect().intersects(rect);
  }
};

// Regression test: a playlist scrolled to the top was scrolled to the last played song when switching back to it.
TEST_F(PlaylistScrollPositionTest, TopIsKeptWhenSwitchingPlaylist) {

  ShowContainer();
  if (HasFatalFailure()) return;
  const int first_id = AddPlaylist(u"First"_s);
  const int second_id = AddPlaylist(u"Second"_s);

  playlist_manager_->SetCurrentPlaylist(first_id);
  playlist_manager_->playlist(first_id)->set_current_row(150);
  QCoreApplication::processEvents();
  ScrollBar()->setValue(0);

  playlist_manager_->SetCurrentPlaylist(second_id);
  QCoreApplication::processEvents();
  playlist_manager_->SetCurrentPlaylist(first_id);
  QCoreApplication::processEvents();
  EXPECT_EQ(0, ScrollBar()->value());

}

// Regression test: restoring the scroll position when switching playlists counted as a scroll by the user, so the view didn't follow the playing song for 30 seconds.
TEST_F(PlaylistScrollPositionTest, PlayingSongIsFollowedAfterSwitchingPlaylist) {

  ShowContainer();
  if (HasFatalFailure()) return;
  const int first_id = AddPlaylist(u"First"_s);
  const int second_id = AddPlaylist(u"Second"_s);

  playlist_manager_->SetCurrentPlaylist(first_id);
  Playlist *playlist = playlist_manager_->playlist(first_id);
  playlist->set_current_row(150);
  QCoreApplication::processEvents();
  ScrollBar()->setValue(20);
  // The user scrolled more than 30 seconds ago.
  ASSERT_TRUE(QMetaObject::invokeMethod(playlist_container_.view(), "InhibitAutoscrollTimeout", Qt::DirectConnection));

  playlist_manager_->SetCurrentPlaylist(second_id);
  QCoreApplication::processEvents();
  playlist_manager_->SetCurrentPlaylist(first_id);
  QCoreApplication::processEvents();
  ASSERT_EQ(20, ScrollBar()->value());
  ASSERT_FALSE(RowIsVisible(151));
  playlist->set_current_row(151, Playlist::AutoScroll::Maybe);
  EXPECT_TRUE(RowIsVisible(151));

  // The view doesn't follow the playing song right after the user scrolled, also when switching playlists.
  ScrollBar()->setValue(20);
  playlist_manager_->SetCurrentPlaylist(second_id);
  QCoreApplication::processEvents();
  playlist_manager_->SetCurrentPlaylist(first_id);
  QCoreApplication::processEvents();
  playlist->set_current_row(152, Playlist::AutoScroll::Maybe);
  EXPECT_FALSE(RowIsVisible(152));
  EXPECT_EQ(20, ScrollBar()->value());

}

// Regression test: when the playlists had different filters, the playlist was scrolled to the playing song when switching back to it.
TEST_F(PlaylistScrollPositionTest, PositionIsKeptWithDifferentFilters) {

  ShowContainer();
  if (HasFatalFailure()) return;
  const int first_id = AddPlaylist(u"First"_s);
  const int second_id = AddPlaylist(u"Second"_s);
  SearchField *search_field = playlist_container_.findChild<SearchField*>();
  ASSERT_NE(nullptr, search_field);
  ASSERT_TRUE(search_field->isVisible());
  search_field->setText(u"Title1"_s);
  ASSERT_TRUE(QTest::qWaitFor([this, second_id]() { return playlist_manager_->playlist(second_id)->filter()->filter_string() == "Title1"_L1; }, 5000));

  playlist_manager_->SetCurrentPlaylist(first_id);
  EXPECT_EQ(QString(), search_field->text());
  playlist_manager_->playlist(first_id)->set_current_row(150);
  QCoreApplication::processEvents();
  ASSERT_GT(ScrollBar()->maximum(), 100);
  ScrollBar()->setValue(100);

  playlist_manager_->SetCurrentPlaylist(second_id);
  QCoreApplication::processEvents();
  // The filter is still shown and applied.
  EXPECT_EQ(u"Title1"_s, search_field->text());
  EXPECT_EQ(111, playlist_container_.view()->model()->rowCount());

  playlist_manager_->SetCurrentPlaylist(first_id);
  QCoreApplication::processEvents();
  EXPECT_EQ(100, ScrollBar()->value());
  EXPECT_EQ(QString(), search_field->text());
  EXPECT_EQ(200, playlist_container_.view()->model()->rowCount());

}

// The position is also kept when nothing was played, and the other playlist is too short to be scrolled.
TEST_F(PlaylistScrollPositionTest, PositionIsKeptWithoutLastPlayed) {

  ShowContainer();
  if (HasFatalFailure()) return;
  const int first_id = AddPlaylist(u"First"_s);
  ASSERT_EQ(-1, playlist_manager_->playlist(first_id)->last_played_row());
  ASSERT_GT(ScrollBar()->maximum(), 100);
  ScrollBar()->setValue(100);

  playlist_manager_->New(u"Second"_s);
  WaitForOpenPlaylistsRestored();
  QCoreApplication::processEvents();
  ASSERT_EQ(0, ScrollBar()->maximum());

  playlist_manager_->SetCurrentPlaylist(first_id);
  QCoreApplication::processEvents();
  EXPECT_EQ(100, ScrollBar()->value());

}

// A playlist which was still restoring when switching to another one is scrolled to the last played song when it's shown again.
TEST_F(PlaylistScrollPositionTest, RestoredPlaylistScrollsToLastPlayed) {

  ShowContainer();
  if (HasFatalFailure()) return;
  const int first_id = AddPlaylist(u"First"_s);
  const int second_id = AddPlaylist(u"Second"_s);
  playlist_manager_->playlist(first_id)->set_current_row(150);
  playlist_manager_->playlist(first_id)->SavePending();
  ASSERT_TRUE(QTest::qWaitFor([this, first_id]() { return playlist_backend_->GetPlaylist(first_id).last_played == 150; }, 5000));

  RestartPlaylistManager();
  SetContainerManager();
  playlist_manager_->SetCurrentPlaylist(first_id);
  ASSERT_TRUE(playlist_manager_->playlist(first_id)->is_restoring());
  playlist_manager_->SetCurrentPlaylist(second_id);
  WaitForOpenPlaylistsRestored();
  playlist_manager_->SetCurrentPlaylist(first_id);
  QCoreApplication::processEvents();
  EXPECT_EQ(150, playlist_manager_->playlist(first_id)->last_played_row());
  EXPECT_TRUE(RowIsVisible(150));

}

// Regression test: a playlist without a last played song was shown at the scroll position of the previous playlist the first time it was shown.
TEST_F(PlaylistScrollPositionTest, FirstShownPlaylistWithoutLastPlayedStartsAtTop) {

  ShowContainer();
  if (HasFatalFailure()) return;
  const int first_id = AddPlaylist(u"First"_s);
  const int second_id = AddPlaylist(u"Second"_s);
  playlist_manager_->playlist(first_id)->SavePending();
  playlist_manager_->playlist(second_id)->SavePending();
  ASSERT_TRUE(QTest::qWaitFor([this, first_id, second_id]() { return playlist_backend_->GetPlaylistItems(first_id).count() == 200 && playlist_backend_->GetPlaylistItems(second_id).count() == 200; }, 5000));

  RestartPlaylistManager();
  SetContainerManager();
  playlist_manager_->SetCurrentPlaylist(second_id);
  WaitForOpenPlaylistsRestored();
  playlist_manager_->playlist(second_id)->set_current_row(150, Playlist::AutoScroll::Always);
  QCoreApplication::processEvents();
  const int second_position = ScrollBar()->value();
  ASSERT_GT(second_position, 0);

  ASSERT_EQ(-1, playlist_manager_->playlist(first_id)->last_played_row());
  playlist_manager_->SetCurrentPlaylist(first_id);
  QCoreApplication::processEvents();
  ASSERT_EQ(200, playlist_container_.view()->model()->rowCount());
  EXPECT_EQ(0, ScrollBar()->value());
  EXPECT_TRUE(RowIsVisible(0));

  // It's not a scroll by the user, so the playlist still follows the playing song.
  playlist_manager_->playlist(first_id)->set_current_row(150, Playlist::AutoScroll::Maybe);
  QCoreApplication::processEvents();
  EXPECT_TRUE(RowIsVisible(150));

  // The position of the other playlist was saved before it was scrolled.
  playlist_manager_->SetCurrentPlaylist(second_id);
  QCoreApplication::processEvents();
  EXPECT_EQ(second_position, ScrollBar()->value());

}

#ifndef Q_OS_WIN32
// Regression test: copying a playlist to a device from the Playlists panel only copied the songs added since the start when the playlist was still restoring, or could not be restored, or told that there were no songs.
TEST_F(PlaylistManagerTest, CopyToDeviceHasSavedSongsOfUnrestoredPlaylist) {

  const auto make_local_item = [this](const QString &title) {
    Song song(Song::Source::LocalFile);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_url(CreateLocalFile(title + u".flac"_s));
    song.set_filetype(Song::FileType::FLAC);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(4);
    return PlaylistItem::NewFromSong(song);
  };

  WaitForOpenPlaylistsRestored();
  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  WaitForOpenPlaylistsRestored();
  playlist_manager_->Favorite(id, true);
  playlist_manager_->current()->InsertItems(PlaylistItemPtrList() << make_local_item(u"Saved"_s));
  playlist_manager_->current()->SavePending();
  ASSERT_EQ(1, WaitForSavedItems(id).count());

  const SharedPtr<DeviceManager> device_manager = make_shared<DeviceManager>(task_manager_, database_, tagger_client_, make_shared<AlbumCoverLoader>(tagger_client_));

  enum class State { Restored, Restoring, RestoreFailed };
  for (const State state : {State::Restored, State::Restoring, State::RestoreFailed}) {
    SCOPED_TRACE(static_cast<int>(state));

    if (state == State::RestoreFailed) {
      RestartWithFailedRestore();
      SetPlaylistItemsReadable(true);
    }
    else {
      RestartPlaylistManager();
      if (state == State::Restored) WaitForOpenPlaylistsRestored();
    }
    Playlist *playlist = playlist_manager_->playlist(id);
    ASSERT_NE(nullptr, playlist);
    ASSERT_EQ(state != State::Restored, playlist->has_unrestored_items());

    PlaylistListContainer container;
    container.Init(task_manager_, tagger_client_, SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }), playlist_backend_, device_manager, nullptr);
    playlist_manager_->SetCurrentPlaylist(id);

    // Songs added since then are after the saved songs.
    if (state == State::RestoreFailed) {
      playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
    }
    QStringList titles;
    bool finished = false;
    playlist_manager_->LoadSongs(id, [&titles, &finished](const bool success, const SongList &songs) {
      EXPECT_TRUE(success);
      for (const Song &song : songs) titles << song.title();
      finished = true;
    });
    EXPECT_EQ(state == State::Restored, finished);

    ASSERT_TRUE(QMetaObject::invokeMethod(&container, "CopyToDevice", Qt::DirectConnection));
    const auto dialog_is_shown = []() {
      const QWidgetList widgets = QApplication::topLevelWidgets();
      return std::any_of(widgets.begin(), widgets.end(), [](const QWidget *widget) { return qobject_cast<const OrganizeDialog*>(widget) && widget->isVisible(); });
    };
    EXPECT_TRUE(QTest::qWaitFor([&container, dialog_is_shown]() { return dialog_is_shown() || container.findChild<QMessageBox*>(); }, 5000));
    EXPECT_TRUE(dialog_is_shown());
    EXPECT_EQ(nullptr, container.findChild<QMessageBox*>());

    ASSERT_TRUE(QTest::qWaitFor([&finished]() { return finished; }, 5000));
    EXPECT_EQ(state == State::RestoreFailed ? QStringList() << u"Saved"_s << u"Added"_s : QStringList() << u"Saved"_s, titles);
    WaitForOpenPlaylistsRestored();
  }

}
#endif

// Regression test: saving and copying to a device were offered for a folder in the Playlists panel, but did nothing.
TEST_F(PlaylistManagerTest, PlaylistsPanelOnlySavesAndCopiesPlaylists) {

  WaitForOpenPlaylistsRestored();
  playlist_manager_->New(u"Songs"_s);
  const int id = playlist_manager_->current_id();
  playlist_manager_->Favorite(id, true);
  WaitForOpenPlaylistsRestored();

  PlaylistListContainer container;
  container.Init(task_manager_, tagger_client_, SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }), playlist_backend_, nullptr, nullptr);
  PlaylistListModel *model = container.findChild<PlaylistListModel*>();
  ASSERT_NE(nullptr, model);
  PlaylistListView *tree = container.findChild<PlaylistListView*>();
  ASSERT_NE(nullptr, tree);
  const QToolButton *button_remove = container.findChild<QToolButton*>(u"remove"_s);
  ASSERT_NE(nullptr, button_remove);
  const QToolButton *button_save = container.findChild<QToolButton*>(u"save_playlist"_s);
  ASSERT_NE(nullptr, button_save);
  model->FolderByPath(u"Folder"_s);
  const auto find_index = [tree](const QString &text) { return tree->model()->match(tree->model()->index(0, 0), Qt::DisplayRole, text, 1, Qt::MatchExactly).value(0); };
  const QModelIndex playlist_index = find_index(u"Songs"_s);
  const QModelIndex folder_index = find_index(u"Folder"_s);
  ASSERT_TRUE(playlist_index.isValid());
  ASSERT_TRUE(folder_index.isValid());

  // Opens the context menu and returns the names of the actions shown, except the separators.
  const auto menu_actions = [&container]() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 13, 0)
    QContextMenuEvent event(QPoint(5, 5), container.mapToGlobal(QPoint(5, 5)));
#else
    QContextMenuEvent event(QContextMenuEvent::Mouse, QPoint(5, 5), container.mapToGlobal(QPoint(5, 5)));
#endif
    QCoreApplication::sendEvent(&container, &event);
    QStringList texts;
    QWidget *menu = QApplication::activePopupWidget();
    if (!menu) return texts;
    const QList<QAction*> actions = menu->actions();
    for (const QAction *action : actions) {
      if (action->isVisible() && !action->isSeparator()) texts << action->text();
    }
    menu->close();
    return texts;
  };
  const auto check = [&](const bool remove, const bool save) {
    QStringList texts = QStringList() << u"New folder"_s;
    if (remove) texts << u"Delete"_s;
    if (save) {
      texts << u"Save playlist"_s;
#ifndef Q_OS_WIN32
      texts << u"Copy to device..."_s;
#endif
    }
    EXPECT_EQ(remove, button_remove->isEnabled());
    EXPECT_EQ(save, button_save->isEnabled());
    EXPECT_EQ(texts, menu_actions());
    // Opening the menu doesn't change the buttons.
    EXPECT_EQ(remove, button_remove->isEnabled());
    EXPECT_EQ(save, button_save->isEnabled());
  };

  container.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&container));

  QItemSelectionModel *selection_model = tree->selectionModel();
  {
    SCOPED_TRACE("folder");
    selection_model->setCurrentIndex(folder_index, QItemSelectionModel::ClearAndSelect);
    check(true, false);
  }
  {
    SCOPED_TRACE("playlist");
    selection_model->setCurrentIndex(playlist_index, QItemSelectionModel::ClearAndSelect);
    check(true, true);
  }
  {
    SCOPED_TRACE("nothing");
    selection_model->clearSelection();
    check(false, false);
  }
  {
    SCOPED_TRACE("playlist after nothing");
    selection_model->setCurrentIndex(playlist_index, QItemSelectionModel::ClearAndSelect);
    check(true, true);
  }
  {
    SCOPED_TRACE("folder after playlist");
    selection_model->setCurrentIndex(folder_index, QItemSelectionModel::ClearAndSelect);
    check(true, false);
  }

}

// Regression test: the play icon was replaced with the playlist icon when the Playlists panel was shown for the first time, and it was missing when the active playlist was added to the panel while playing.
TEST_F(PlaylistManagerTest, PlaylistsPanelKeepsPlayIcon) {

  WaitForOpenPlaylistsRestored();
  playlist_manager_->New(u"Active"_s);
  const int active_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Other"_s);
  const int other_id = playlist_manager_->current_id();
  WaitForOpenPlaylistsRestored();

  PlaylistListContainer container;
  container.Init(task_manager_, tagger_client_, SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }), playlist_backend_, nullptr, nullptr);
  const PlaylistListModel *model = container.findChild<PlaylistListModel*>();
  ASSERT_NE(nullptr, model);
  const auto icon_key = [model](const int id) {
    const QStandardItem *item = model->PlaylistById(id);
    return item ? item->icon().cacheKey() : -1;
  };

  // The playlists are added to the panel when they are favorited, the active one while it's already playing.
  playlist_manager_->Favorite(other_id, true);
  playlist_manager_->SetActivePlaylist(active_id);
  container.ActivePlaying();
  ASSERT_EQ(-1, icon_key(active_id));
  playlist_manager_->Favorite(active_id, true);
  ASSERT_NE(nullptr, model->PlaylistById(active_id));
  EXPECT_FALSE(model->PlaylistById(active_id)->icon().isNull());
  container.ActivePlaying();
  const qint64 play_icon_key = icon_key(active_id);
  ASSERT_FALSE(model->PlaylistById(active_id)->icon().isNull());

  // The icons are loaded when the panel is shown.
  container.show();
  EXPECT_EQ(play_icon_key, icon_key(active_id));
  EXPECT_NE(play_icon_key, icon_key(other_id));

  // The pause icon is kept when the playlist is added again.
  container.ActivePaused();
  const qint64 pause_icon_key = icon_key(active_id);
  EXPECT_NE(play_icon_key, pause_icon_key);
  playlist_manager_->Favorite(active_id, false);
  ASSERT_EQ(-1, icon_key(active_id));
  playlist_manager_->Favorite(active_id, true);
  EXPECT_EQ(pause_icon_key, icon_key(active_id));

  // No play or pause icon when stopped.
  container.ActiveStopped();
  EXPECT_EQ(model->playlist_icon().cacheKey(), icon_key(active_id));
  playlist_manager_->Favorite(active_id, false);
  playlist_manager_->Favorite(active_id, true);
  EXPECT_EQ(model->playlist_icon().cacheKey(), icon_key(active_id));

  // The icon is not moved to another playlist until it's playing.
  container.ActivePlaying();
  playlist_manager_->SetActivePlaylist(other_id);
  EXPECT_EQ(model->playlist_icon().cacheKey(), icon_key(active_id));
  EXPECT_EQ(model->playlist_icon().cacheKey(), icon_key(other_id));
  container.ActivePlaying();
  EXPECT_EQ(play_icon_key, icon_key(other_id));

}

// Regression test: the saved rating lock was only used for the check mark in the header menu, the ratings could be changed after a restart, and the lock was then saved as off.
TEST_F(PlaylistManagerTest, RatingLockIsRestored) {

  const auto settings_guard = qScopeGuard([]() { Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup)); });
  const auto set_locked = [](const bool locked) {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kRatingLocked, locked);
    s.endGroup();
  };
  const auto saved_locked = []() {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    return s.value(PlaylistSettings::kRatingLocked).toBool();
  };

  WaitForOpenPlaylistsRestored();
  collection_backend_->AddDirectory(temp_dir_.path());
  Song song(Song::Source::Collection);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_directory_id(1);
  song.set_url(QUrl::fromLocalFile(temp_dir_.filePath(u"song.mp3"_s)));
  song.set_filetype(Song::FileType::MPEG);
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  collection_backend_->AddOrUpdateSongs(SongList() << song);
  const SongList collection_songs = collection_backend_->GetAllSongs();
  ASSERT_EQ(1, collection_songs.count());
  Playlist *playlist = playlist_manager_->current();
  playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(collection_songs.first()));

  const int rating_column = static_cast<int>(Playlist::Column::Rating);
  const auto show_view = [playlist](PlaylistView *view) {
    view->setModel(playlist->filter());
    view->SetPlaylist(playlist);
    view->setHeaderHidden(true);
    for (int column = 0; column < view->header()->count(); ++column) {
      view->header()->setSectionHidden(column, column != rating_column);
    }
    view->resize(300, 300);
    view->show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(view));
    ASSERT_TRUE(view->model()->index(0, rating_column).data(Playlist::Role_CanSetRating).toBool());
  };
  const auto click_rating = [](PlaylistView *view) {
    QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, view->visualRect(view->model()->index(0, rating_column)).center());
    QCoreApplication::processEvents();
  };
  const auto rating = [this]() { return collection_backend_->GetAllSongs().value(0).rating(); };
  const float old_rating = rating();

  set_locked(true);
  {
    PlaylistView view;
    show_view(&view);
    if (HasFatalFailure()) return;
    click_rating(&view);
    EXPECT_FLOAT_EQ(old_rating, rating());
    view.SaveSettings();
    EXPECT_TRUE(saved_locked());

    // Unlocked from the header menu.
    PlaylistHeader *header = view.findChild<PlaylistHeader*>();
    ASSERT_NE(nullptr, header);
    Q_EMIT header->SectionRatingLockStatusChanged(false);
    view.SaveSettings();
    EXPECT_FALSE(saved_locked());
  }
  {
    PlaylistView view;
    show_view(&view);
    if (HasFatalFailure()) return;
    click_rating(&view);
    EXPECT_GT(rating(), 0.0F);
    EXPECT_NE(old_rating, rating());
  }

}

// Regression test: a playlist could be renamed to an empty name by double-clicking the tab, but not from the menu.
TEST_F(PlaylistManagerTest, RenamingTabToEmptyNameKeepsName) {

  WaitForOpenPlaylistsRestored();
  playlist_container_.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));
  playlist_manager_->New(u"Old name"_s);
  const int id = playlist_manager_->current_id();
  WaitForOpenPlaylistsRestored();

  PlaylistTabBar *tab_bar = playlist_container_.findChild<PlaylistTabBar*>();
  ASSERT_NE(nullptr, tab_bar);
  RenameTabLineEdit *editor = tab_bar->findChild<RenameTabLineEdit*>();
  ASSERT_NE(nullptr, editor);
  QSignalSpy spy_renamed(&*playlist_manager_, &PlaylistManager::PlaylistRenamed);

  const auto rename_tab = [tab_bar, editor, id](const QString &name) {
    QTest::mouseDClick(tab_bar, Qt::LeftButton, Qt::NoModifier, tab_bar->tabRect(tab_bar->index_of(id)).center());
    EXPECT_FALSE(editor->isHidden());
    editor->setText(name);
    QTest::keyClick(editor, Qt::Key_Return);
    EXPECT_TRUE(editor->isHidden());
  };

  for (const QString &name : {QString(), u"  "_s, u"Old name"_s}) {
    rename_tab(name);
    EXPECT_EQ(0, spy_renamed.count());
    EXPECT_EQ(u"Old name"_s, playlist_manager_->GetPlaylistName(id));
    EXPECT_EQ(u"Old name"_s, tab_bar->tabText(tab_bar->index_of(id)));
  }

  rename_tab(u"New name"_s);
  EXPECT_EQ(1, spy_renamed.count());
  EXPECT_EQ(u"New name"_s, playlist_manager_->GetPlaylistName(id));
  EXPECT_EQ(u"New name"_s, tab_bar->tabText(tab_bar->index_of(id)));

}

// Regression test: pressing the back or forward mouse button twice quickly renamed the tab, or created a new playlist when it was outside the tabs.
TEST_F(PlaylistManagerTest, OnlyLeftDoubleClickRenamesTabOrCreatesPlaylist) {

  WaitForOpenPlaylistsRestored();
  playlist_container_.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));
  playlist_manager_->New(u"One"_s);
  playlist_manager_->New(u"Two"_s);
  const int id = playlist_manager_->current_id();
  WaitForOpenPlaylistsRestored();

  PlaylistTabBar *tab_bar = playlist_container_.findChild<PlaylistTabBar*>();
  ASSERT_NE(nullptr, tab_bar);
  RenameTabLineEdit *editor = tab_bar->findChild<RenameTabLineEdit*>();
  ASSERT_NE(nullptr, editor);
  QAction action_new;
  QAction action_load;
  tab_bar->SetActions(&action_new, &action_load);
  QSignalSpy spy_new(&action_new, &QAction::triggered);

  playlist_container_.resize(1000, 400);
  playlist_container_.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&playlist_container_));
  const QPoint tab_pos = tab_bar->tabRect(tab_bar->index_of(id)).center();
  const QPoint empty_pos(tab_bar->width() - 5, tab_pos.y());
  ASSERT_EQ(-1, tab_bar->tabAt(empty_pos));

  for (const Qt::MouseButton button : {Qt::BackButton, Qt::ForwardButton, Qt::RightButton, Qt::MiddleButton}) {
    SCOPED_TRACE(static_cast<int>(button));
    // Only the double click is sent, since releasing the middle button closes the tab.
    for (const QPoint pos : {tab_pos, empty_pos}) {
      QMouseEvent event(QEvent::MouseButtonDblClick, pos, tab_bar->mapToGlobal(pos), button, button, Qt::NoModifier);
      QCoreApplication::sendEvent(tab_bar, &event);
    }
    EXPECT_TRUE(editor->isHidden());
    EXPECT_EQ(0, spy_new.count());
  }

  QTest::mouseDClick(tab_bar, Qt::LeftButton, Qt::NoModifier, empty_pos);
  EXPECT_TRUE(editor->isHidden());
  EXPECT_EQ(1, spy_new.count());

  QTest::mouseDClick(tab_bar, Qt::LeftButton, Qt::NoModifier, tab_pos);
  EXPECT_FALSE(editor->isHidden());
  EXPECT_EQ(1, spy_new.count());

  // The editor uses the playlist manager when it's closed, which is deleted before the tab bar here.
  QTest::keyClick(editor, Qt::Key_Escape);
  EXPECT_TRUE(editor->isHidden());

}

// Regression test: opening the context menu of the editor canceled the renaming, so the name could not be pasted from the menu.
TEST_F(PlaylistManagerTest, ContextMenuDoesNotCancelRenamingTab) {

  WaitForOpenPlaylistsRestored();
  playlist_container_.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));
  playlist_manager_->New(u"Old name"_s);
  const int id = playlist_manager_->current_id();
  WaitForOpenPlaylistsRestored();

  playlist_container_.resize(600, 400);
  playlist_container_.show();
  playlist_container_.activateWindow();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&playlist_container_));

  PlaylistTabBar *tab_bar = playlist_container_.findChild<PlaylistTabBar*>();
  ASSERT_NE(nullptr, tab_bar);
  RenameTabLineEdit *editor = tab_bar->findChild<RenameTabLineEdit*>();
  ASSERT_NE(nullptr, editor);

  const auto paste_from_menu = [tab_bar, editor, id](const QString &name) {
    QTest::mouseDClick(tab_bar, Qt::LeftButton, Qt::NoModifier, tab_bar->tabRect(tab_bar->index_of(id)).center());
    ASSERT_TRUE(editor->hasFocus());
    // Type something first, so the editor has a change it could finish.
    editor->selectAll();
    QTest::keyClicks(editor, u"Typed"_s);
    editor->selectAll();
    QApplication::clipboard()->setText(name);

#if QT_VERSION >= QT_VERSION_CHECK(6, 13, 0)
    QContextMenuEvent event(editor->rect().center(), editor->mapToGlobal(editor->rect().center()));
#else
    QContextMenuEvent event(QContextMenuEvent::Mouse, editor->rect().center(), editor->mapToGlobal(editor->rect().center()));
#endif
    QCoreApplication::sendEvent(editor, &event);
    QMenu *menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
    ASSERT_NE(nullptr, menu);
    // Found by the text, which can have the shortcut after it, the object name is only set since Qt 6.8.
    const QList<QAction*> actions = menu->actions();
    const QList<QAction*>::const_iterator it = std::find_if(actions.cbegin(), actions.cend(), [](const QAction *action) { return action->text().startsWith(QLineEdit::tr("&Paste")); });
    QAction *action_paste = it == actions.cend() ? nullptr : *it;
    if (action_paste) action_paste->trigger();
    menu->close();
    ASSERT_NE(nullptr, action_paste);
    ASSERT_FALSE(editor->isHidden());
    EXPECT_TRUE(editor->hasFocus());
    EXPECT_EQ(name, editor->text());
    EXPECT_EQ(u"Old name"_s, tab_bar->tabText(tab_bar->index_of(id)));
  };

  // Moving the focus to another widget still discards the new name.
  paste_from_menu(u"Discarded name"_s);
  if (HasFatalFailure()) return;
  playlist_container_.view()->setFocus();
  EXPECT_TRUE(editor->isHidden());
  EXPECT_EQ(u"Old name"_s, playlist_manager_->GetPlaylistName(id));

  paste_from_menu(u"Pasted name"_s);
  if (HasFatalFailure()) return;
  QTest::keyClick(editor, Qt::Key_Return);
  EXPECT_TRUE(editor->isHidden());
  EXPECT_EQ(u"Pasted name"_s, playlist_manager_->GetPlaylistName(id));

}

// Regression test: the ratings could be changed in a view without edit triggers, like the preview of a smart playlist.
TEST_F(PlaylistManagerTest, RatingCantBeChangedWithoutEditTriggers) {

  WaitForOpenPlaylistsRestored();
  collection_backend_->AddDirectory(temp_dir_.path());
  Song song(Song::Source::Collection);
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_directory_id(1);
  song.set_url(QUrl::fromLocalFile(temp_dir_.filePath(u"song.mp3"_s)));
  song.set_filetype(Song::FileType::MPEG);
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  collection_backend_->AddOrUpdateSongs(SongList() << song);
  const SongList collection_songs = collection_backend_->GetAllSongs();
  ASSERT_EQ(1, collection_songs.count());
  Playlist *playlist = playlist_manager_->current();
  playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(collection_songs.first()));

  const int rating_column = static_cast<int>(Playlist::Column::Rating);
  const auto click_rating = [playlist](const QAbstractItemView::EditTriggers edit_triggers) {
    PlaylistView view;
    view.setEditTriggers(edit_triggers);
    view.setModel(playlist->filter());
    view.SetPlaylist(playlist);
    view.setHeaderHidden(true);
    for (int column = 0; column < view.header()->count(); ++column) {
      view.header()->setSectionHidden(column, column != rating_column);
    }
    view.resize(300, 300);
    view.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&view));
    const QModelIndex idx = view.model()->index(0, rating_column);
    ASSERT_TRUE(idx.data(Playlist::Role_CanSetRating).toBool());
    QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::NoModifier, view.visualRect(idx).center());
    QCoreApplication::processEvents();
    // The row is still selected.
    EXPECT_TRUE(view.selectionModel()->isSelected(idx));
  };
  const auto rating = [this]() { return collection_backend_->GetAllSongs().value(0).rating(); };
  const float old_rating = rating();

  click_rating(QAbstractItemView::NoEditTriggers);
  if (HasFatalFailure()) return;
  EXPECT_FLOAT_EQ(old_rating, rating());

  // The playlist has this edit trigger also when inline editing is disabled.
  click_rating(QAbstractItemView::EditKeyPressed);
  if (HasFatalFailure()) return;
  EXPECT_GT(rating(), 0.0F);

}

// Regression test: when the current tab was closed, and it was the first one, the playlist with the lowest ID was selected, instead of the nearest tab.
TEST_F(PlaylistManagerTest, ClosingCurrentTabSelectsNearestTab) {

  WaitForOpenPlaylistsRestored();
  const int first_id = playlist_manager_->current_id();
  playlist_container_.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));
  PlaylistTabBar *tab_bar = playlist_container_.findChild<PlaylistTabBar*>();
  ASSERT_NE(nullptr, tab_bar);
  // The first playlist was added before the container was connected.
  tab_bar->InsertTab(first_id, 0, u"First"_s, false);

  QList<int> ids;
  for (const QString &name : {u"Second"_s, u"Third"_s, u"Fourth"_s}) {
    playlist_manager_->New(name);
    ids << playlist_manager_->current_id();
    ASSERT_LT(first_id, ids.last());
  }
  WaitForOpenPlaylistsRestored();
  const int second_id = ids.at(0);
  const int third_id = ids.at(1);
  const int fourth_id = ids.at(2);

  const auto tab_ids = [tab_bar]() {
    QList<int> ret;
    for (int i = 0; i < tab_bar->count(); ++i) ret << tab_bar->id_of(i);
    return ret;
  };

  // The order is fourth, third, first, second.
  tab_bar->moveTab(tab_bar->index_of(fourth_id), 0);
  tab_bar->moveTab(tab_bar->index_of(third_id), 1);
  ASSERT_EQ(QList<int>() << fourth_id << third_id << first_id << second_id, tab_ids());

  // The first tab.
  playlist_manager_->SetCurrentPlaylist(fourth_id);
  ASSERT_EQ(0, tab_bar->currentIndex());
  tab_bar->CloseCurrentTab();
  ASSERT_EQ(QList<int>() << third_id << first_id << second_id, tab_ids());
  EXPECT_EQ(third_id, tab_bar->current_id());
  EXPECT_EQ(third_id, playlist_manager_->current_id());

  // A tab in the middle, the tab before it is selected.
  playlist_manager_->SetCurrentPlaylist(first_id);
  tab_bar->CloseCurrentTab();
  ASSERT_EQ(QList<int>() << third_id << second_id, tab_ids());
  EXPECT_EQ(third_id, tab_bar->current_id());
  EXPECT_EQ(third_id, playlist_manager_->current_id());

  // Closing another tab keeps the current tab.
  playlist_manager_->SetCurrentPlaylist(second_id);
  Q_EMIT tab_bar->tabCloseRequested(0);
  ASSERT_EQ(QList<int>() << second_id, tab_ids());
  EXPECT_EQ(second_id, tab_bar->current_id());
  EXPECT_EQ(second_id, playlist_manager_->current_id());

}

// Regression test: when the playlist was cleared while songs were loading, undoing it added them without the loaded metadata.
TEST_F(PlaylistManagerTest, ClearedItemsAreUpdatedWhenLoaded) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();
  const auto title = [playlist]() { return playlist->item_at(0)->EffectiveMetadata().title(); };

  // Clearing is undone before or after the songs are loaded.
  for (const bool undo_first : {true, false}) {
    SCOPED_TRACE(undo_first);
    SongLoaderInserter *inserter = new SongLoaderInserter(task_manager_, tagger_client_, make_shared<UrlHandlers>(), collection_backend_);
    // UDP streams are inserted at once, without connecting to them.
    inserter->Load(playlist, -1, false, false, false, QList<QUrl>() << QUrl(u"udp://127.0.0.1:1234"_s));
    ASSERT_EQ(1, playlist->rowCount(QModelIndex()));
    const QString old_title = title();
    ASSERT_NE(u"Loaded"_s, old_title);
    const Song song = playlist->item_at(0)->EffectiveMetadata();
    Song loaded_song = song;
    loaded_song.set_title(u"Loaded"_s);

    playlist->Clear();
    ASSERT_EQ(0, playlist->rowCount(QModelIndex()));
    if (undo_first) {
      playlist->undo_stack()->undo();
      Q_EMIT inserter->EffectiveLoadFinished(SongList() << loaded_song);
    }
    else {
      // A new item with the same URL is not updated.
      playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(song));
      Q_EMIT inserter->EffectiveLoadFinished(SongList() << loaded_song);
      ASSERT_EQ(1, playlist->rowCount(QModelIndex()));
      EXPECT_EQ(old_title, title());
      playlist->undo_stack()->undo();
      ASSERT_EQ(0, playlist->rowCount(QModelIndex()));
      playlist->undo_stack()->undo();
    }
    ASSERT_EQ(1, playlist->rowCount(QModelIndex()));
    EXPECT_EQ(u"Loaded"_s, title());
    playlist->Clear();
  }

}

// Regression test: when collection songs were changed while they were removed from the playlist, undoing the removal added them with the old metadata.
TEST_F(PlaylistManagerTest, RemovedCollectionSongsAreUpdated) {

  WaitForOpenPlaylistsRestored();
  collection_backend_->AddDirectory(temp_dir_.path());
  SongList songs;
  for (const QString &title : {u"A"_s, u"B"_s, u"C"_s}) {
    Song song(Song::Source::Collection);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_directory_id(1);
    song.set_url(QUrl::fromLocalFile(temp_dir_.filePath(title + u".mp3"_s)));
    song.set_filetype(Song::FileType::MPEG);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);
  songs = collection_backend_->GetAllSongs();
  ASSERT_EQ(3, songs.count());

  // Changes the titles in the collection.
  const auto change_titles = [this, &songs](const QString &suffix) {
    for (Song &song : songs) song.set_title(song.title().left(1) + suffix);
    collection_backend_->AddOrUpdateSongs(songs);
    QCoreApplication::processEvents();
  };

  Playlist *playlist = playlist_manager_->current();
  const auto titles = [playlist]() {
    QStringList ret;
    const SongList playlist_songs = playlist->GetAllSongs();
    for (const Song &song : playlist_songs) ret << song.title();
    std::sort(ret.begin(), ret.end());
    return ret;
  };

  // With auto sort the insert is a child of the undo step.
  for (const bool auto_sort : {false, true}) {
    SCOPED_TRACE(auto_sort);
    playlist->sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
    playlist->set_auto_sort(auto_sort);
    PlaylistItemPtrList items;
    for (const Song &song : std::as_const(songs)) items << PlaylistItem::NewFromSong(song);
    playlist->InsertItems(items);

    // One of the songs is removed, the others are still in the playlist.
    ASSERT_TRUE(playlist->removeRows(1, 1));
    change_titles(u"2"_s);
    EXPECT_EQ(QStringList() << u"A2"_s << u"C2"_s, titles());
    playlist->undo_stack()->undo();
    EXPECT_EQ(QStringList() << u"A2"_s << u"B2"_s << u"C2"_s, titles());

    // Adding the songs is undone.
    playlist->undo_stack()->undo();
    ASSERT_EQ(0, playlist->rowCount(QModelIndex()));
    change_titles(u"3"_s);
    playlist->undo_stack()->redo();
    EXPECT_EQ(QStringList() << u"A3"_s << u"B3"_s << u"C3"_s, titles());

    playlist->Clear();
  }

}

// Regression test: when collection songs were changed while the playlist was restoring, the songs were added with the old metadata, since they were read before the change.
TEST_F(PlaylistManagerTest, SongsChangedWhileRestoringAreUpdated) {

  WaitForOpenPlaylistsRestored();
  collection_backend_->AddDirectory(temp_dir_.path());
  SongList songs;
  for (const QString &title : {u"A"_s, u"B"_s}) {
    Song song(Song::Source::Collection);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_directory_id(1);
    song.set_url(QUrl::fromLocalFile(temp_dir_.filePath(title + u".mp3"_s)));
    song.set_filetype(Song::FileType::MPEG);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);
  songs = collection_backend_->GetAllSongs();
  ASSERT_EQ(2, songs.count());

  const int id = playlist_manager_->current_id();
  PlaylistItemPtrList items;
  for (const Song &song : std::as_const(songs)) items << PlaylistItem::NewFromSong(song);
  playlist_manager_->current()->InsertItems(items);
  playlist_manager_->current()->SavePending();
  ASSERT_EQ(2, WaitForSavedItems(id).count());

  RestartPlaylistManager();
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);

  // Wait until the items are read from the database, without handling the event which inserts them, then change one of the songs twice.
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  ASSERT_TRUE(playlist->is_restoring());
  ASSERT_EQ(0, playlist->rowCount(QModelIndex()));
  Song changed_song = songs.at(0);
  const QString other_title = songs.at(1).title();
  for (const QString &title : {u"Changed"_s, u"Changed again"_s}) {
    changed_song.set_title(title);
    collection_backend_->AddOrUpdateSongs(SongList() << changed_song);
  }
  ASSERT_TRUE(playlist->is_restoring());

  WaitForRestoreFinished(playlist);
  const SongList restored_songs = playlist->GetAllSongs();
  ASSERT_EQ(2, restored_songs.count());
  for (const Song &song : restored_songs) {
    EXPECT_EQ(song.id() == changed_song.id() ? u"Changed again"_s : other_title, song.title());
  }

  // The songs are updated as usual afterwards.
  changed_song.set_title(u"Changed later"_s);
  collection_backend_->AddOrUpdateSongs(SongList() << changed_song);
  EXPECT_EQ(1, playlist->collection_items(Song::Source::Collection, changed_song.id()).count());
  EXPECT_EQ(u"Changed later"_s, playlist->collection_items(Song::Source::Collection, changed_song.id()).value(0)->EffectiveMetadata().title());

}

// Regression test: a song moved to another collection directory kept its old path in the playlists, since only the songs with the same directory ID were updated.
TEST_F(PlaylistManagerTest, SongsMovedToOtherCollectionDirectoryAreUpdated) {

  WaitForOpenPlaylistsRestored();
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"old"_s)));
  ASSERT_TRUE(QDir().mkpath(temp_dir_.filePath(u"new"_s)));
  collection_backend_->AddDirectory(temp_dir_.filePath(u"old"_s));
  collection_backend_->AddDirectory(temp_dir_.filePath(u"new"_s));
  const CollectionDirectoryList directories = collection_backend_->GetAllDirectories();
  ASSERT_EQ(2, directories.count());
  const int old_directory_id = directories.at(0).id;
  const int new_directory_id = directories.at(1).id;

  const auto old_url = [this](const QString &title) { return QUrl::fromLocalFile(temp_dir_.filePath(u"old/"_s + title + u".mp3"_s)); };
  const auto new_url = [this](const QString &title) { return QUrl::fromLocalFile(temp_dir_.filePath(u"new/"_s + title + u".mp3"_s)); };
  SongList songs;
  for (const QString &title : {u"In playlist"_s, u"Removed"_s, u"Restoring"_s}) {
    Song song(Song::Source::Collection);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_directory_id(old_directory_id);
    song.set_url(old_url(title));
    song.set_filetype(Song::FileType::MPEG);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);
  for (Song &song : songs) {
    const SongList collection_songs = collection_backend_->GetSongsByUrl(song.url());
    ASSERT_EQ(1, collection_songs.count());
    song = collection_songs.first();
  }
  const auto move_song = [this, &new_url, new_directory_id](const Song &song) {
    collection_backend_->SongPathChanged(song, QFileInfo(new_url(song.title()).toLocalFile()), new_directory_id);
    QCoreApplication::processEvents();
  };
  const auto playlist_song = [](Playlist *playlist, const Song &song) {
    const PlaylistItemPtrList items = playlist->collection_items(Song::Source::Collection, song.id());
    return items.isEmpty() ? Song() : items.first()->EffectiveMetadata();
  };

  const int id = playlist_manager_->current_id();
  Playlist *playlist = playlist_manager_->current();
  PlaylistItemPtrList items;
  for (const Song &song : std::as_const(songs)) items << PlaylistItem::NewFromSong(song);
  playlist->InsertItems(items);

  move_song(songs.at(0));
  EXPECT_EQ(new_url(songs.at(0).title()), playlist_song(playlist, songs.at(0)).url());
  EXPECT_EQ(new_directory_id, playlist_song(playlist, songs.at(0)).directory_id());

  // Removed from the playlist when it's moved, and put back when the removal is undone.
  ASSERT_TRUE(playlist->removeRows(1, 1));
  move_song(songs.at(1));
  playlist->undo_stack()->undo();
  EXPECT_EQ(new_url(songs.at(1).title()), playlist_song(playlist, songs.at(1)).url());

  // Moved after the items are read from the database, before they are inserted.
  playlist->SavePending();
  ASSERT_EQ(3, WaitForSavedItems(id).count());
  RestartPlaylistManager();
  playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  ASSERT_TRUE(playlist->is_restoring());
  move_song(songs.at(2));
  WaitForRestoreFinished(playlist);
  ASSERT_EQ(3, playlist->rowCount(QModelIndex()));
  EXPECT_EQ(new_url(songs.at(2).title()), playlist_song(playlist, songs.at(2)).url());

}

// The ID of a song removed with its collection directory is used again for a new song, which must not replace the removed song in the playlist.
TEST_F(PlaylistManagerTest, NewSongWithIDOfRemovedSongDoesNotReplaceIt) {

  WaitForOpenPlaylistsRestored();
  collection_backend_->AddDirectory(temp_dir_.filePath(u"removed"_s));
  collection_backend_->AddDirectory(temp_dir_.filePath(u"other"_s));
  const CollectionDirectoryList directories = collection_backend_->GetAllDirectories();
  ASSERT_EQ(2, directories.count());

  const auto add_song = [this](const CollectionDirectory &directory, const QString &title) {
    Song song(Song::Source::Collection);
    song.Init(title, u"Artist"_s, u"Album"_s, 123);
    song.set_directory_id(directory.id);
    song.set_url(QUrl::fromLocalFile(directory.path + u'/' + title + u".mp3"_s));
    song.set_filetype(Song::FileType::MPEG);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    collection_backend_->AddOrUpdateSongs(SongList() << song);
    return collection_backend_->GetSongsByUrl(song.url()).value(0);
  };

  const Song removed_song = add_song(directories.at(0), u"Removed"_s);
  Playlist *playlist = playlist_manager_->current();
  playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(removed_song));
  collection_backend_->RemoveDirectory(directories.at(0));

  Song new_song = add_song(directories.at(1), u"New"_s);
  ASSERT_EQ(removed_song.id(), new_song.id());
  new_song.set_genre(u"Genre"_s);
  collection_backend_->AddOrUpdateSongs(SongList() << new_song);
  QCoreApplication::processEvents();

  ASSERT_EQ(1, playlist->rowCount(QModelIndex()));
  EXPECT_EQ(u"Removed"_s, playlist->item_at(0)->EffectiveMetadata().title());
  EXPECT_EQ(removed_song.url(), playlist->item_at(0)->EffectiveMetadata().url());

}

// Regression test: when a playlist was saved to a file while it was restoring, and then closed or cleared before it was restored, the file was not written, or written without the restored items.
TEST_F(PlaylistManagerTest, SaveRestoringPlaylistBeforeClosingOrClearingWritesAllItems) {

  WaitForOpenPlaylistsRestored();
  // The last playlist can't be closed.
  const int other_id = playlist_manager_->current_id();

  enum class Action {
    Close,
    ClearAfterSaving,
    ClearBeforeSaving,
  };
  for (const Action action : {Action::Close, Action::ClearAfterSaving, Action::ClearBeforeSaving}) {
    SCOPED_TRACE(static_cast<int>(action));
    playlist_manager_->New(u"Second"_s);
    const int id = playlist_manager_->current_id();
    ASSERT_NE(other_id, id);
    WaitForOpenPlaylistsRestored();
    playlist_manager_->current()->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Restored"_s));
    playlist_manager_->current()->SavePending();
    ASSERT_EQ(1, WaitForSavedItems(id).count());

    RestartPlaylistManager();
    Playlist *playlist = playlist_manager_->playlist(id);
    ASSERT_NE(nullptr, playlist);
    ASSERT_TRUE(playlist->is_restoring());
    if (action == Action::ClearBeforeSaving) playlist->Clear();
    playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));

    const QString filename = temp_dir_.filePath(u"saved%1.m3u"_s.arg(static_cast<int>(action)));
    playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);
    if (action == Action::Close) {
      ASSERT_TRUE(playlist_manager_->Close(id));
    }
    else if (action == Action::ClearAfterSaving) {
      playlist->Clear();
    }

    EXPECT_TRUE(QTest::qWaitFor([&filename]() { return QFile::exists(filename); }, 5000));
    QFile file(filename);
    EXPECT_TRUE(file.open(QIODevice::ReadOnly));
    const QString data = QString::fromUtf8(file.readAll());
    const qsizetype restored_position = data.indexOf("http://example.com/Restored"_L1);
    const qsizetype added_position = data.indexOf("http://example.com/Added"_L1);
    EXPECT_NE(-1, added_position) << data.toStdString();
    if (action == Action::ClearBeforeSaving) {
      EXPECT_EQ(-1, restored_position) << data.toStdString();
    }
    else {
      EXPECT_NE(-1, restored_position) << data.toStdString();
      EXPECT_LT(restored_position, added_position) << data.toStdString();
    }
    ASSERT_TRUE(QTest::qWaitFor([this]() {
      const QList<Playlist*> open_playlists = playlist_manager_->GetAllPlaylists();
      return std::none_of(open_playlists.begin(), open_playlists.end(), [](const Playlist *open_playlist) { return open_playlist->is_restoring(); });
    }, 5000));
  }

}

// Regression test: closing the tab of a playlist which was still restoring deleted the playlist without asking, since it didn't have any songs yet.
TEST_F(PlaylistManagerTest, ClosingRestoringPlaylistAsksBeforeDeleting) {

  const auto settings_guard = qScopeGuard([]() { Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup)); });
  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kWarnClosePlaylist, true);
    s.endGroup();
  }

  // The last playlist can't be closed.
  WaitForOpenPlaylistsRestored();
  const int other_id = playlist_manager_->current_id();

  enum class State {
    Restoring,
    RestoringFavorite,
    ClearedWhileRestoring,
    RestoreFailed,
  };
  for (const State state : {State::Restoring, State::RestoringFavorite, State::ClearedWhileRestoring, State::RestoreFailed}) {
    SCOPED_TRACE(static_cast<int>(state));
    playlist_manager_->New(u"Second"_s);
    const int id = playlist_manager_->current_id();
    ASSERT_NE(other_id, id);
    WaitForOpenPlaylistsRestored();
    if (state == State::RestoringFavorite) playlist_manager_->Favorite(id, true);
    playlist_manager_->current()->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Song"_s));
    playlist_manager_->current()->SavePending();
    ASSERT_EQ(1, WaitForSavedItems(id).count());

    if (state == State::RestoreFailed) {
      RestartWithFailedRestore();
      SetPlaylistItemsReadable(true);
    }
    else {
      RestartPlaylistManager();
    }
    Playlist *playlist = playlist_manager_->playlist(id);
    ASSERT_NE(nullptr, playlist);
    ASSERT_EQ(state != State::RestoreFailed, playlist->is_restoring());
    if (state == State::ClearedWhileRestoring) playlist->Clear();

    PlaylistTabBar tab_bar;
    tab_bar.SetManager(SharedPtr<PlaylistManager>(playlist_manager_.get(), [](PlaylistManager *manager) { Q_UNUSED(manager) }));
    tab_bar.InsertTab(other_id, 0, u"First"_s, false);
    tab_bar.InsertTab(id, 1, u"Second"_s, state == State::RestoringFavorite);
    QSignalSpy close_spy(&tab_bar, &PlaylistTabBar::Close);

    // Cancels the question, if there is one.
    bool asked = false;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &timer, [&asked]() {
      if (QMessageBox *message_box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
        asked = true;
        message_box->reject();
      }
    });
    timer.start(10);

    Q_EMIT tab_bar.tabCloseRequested(1);
    const bool should_ask = state == State::Restoring || state == State::RestoreFailed;
    EXPECT_EQ(should_ask, asked);
    EXPECT_EQ(should_ask ? 0 : 1, close_spy.count());
    timer.stop();

    ASSERT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->is_restoring(); }, 5000));
    ASSERT_TRUE(playlist_manager_->Close(id));
  }

}

// Regression test: the auto sort setting was only applied to a playlist when it was shown, so songs added to a sorted playlist which was not shown since starting were added at the end, and other playlists kept sorting after it was turned off.
TEST_F(PlaylistManagerTest, AutoSortSettingIsAppliedToAllPlaylists) {

  const auto settings_guard = qScopeGuard([]() { Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup)); });
  const auto set_auto_sort = [](const bool auto_sort) {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kAutoSort, auto_sort);
    s.endGroup();
  };
  const auto titles = [](const Playlist *playlist) {
    QStringList ret;
    for (int row = 0; row < playlist->rowCount(QModelIndex()); ++row) ret << playlist->item_at(row)->EffectiveMetadata().title();
    return ret;
  };

  WaitForOpenPlaylistsRestored();
  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  WaitForOpenPlaylistsRestored();
  playlist_manager_->Favorite(id, true);
  Playlist *playlist = playlist_manager_->playlist(id);
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"D"_s) << MakeStreamItem(u"B"_s));
  playlist->sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  playlist->SavePending();
  ASSERT_EQ(2, WaitForSavedItems(id).count());
  ASSERT_TRUE(QTest::qWaitFor([this, id]() { return playlist_backend_->GetPlaylist(id).sort_column == static_cast<int>(Playlist::Column::Title); }, 5000));

  // The playlist is restored, but not shown.
  set_auto_sort(true);
  RestartPlaylistManager();
  WaitForOpenPlaylistsRestored();
  ASSERT_NE(id, playlist_manager_->current_id());
  playlist = playlist_manager_->playlist(id);
  ASSERT_TRUE(playlist->is_sorted());
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"C"_s));
  EXPECT_EQ(QStringList() << u"B"_s << u"C"_s << u"D"_s, titles(playlist));

  // The setting is turned off and on while another playlist is shown.
  set_auto_sort(false);
  playlist_manager_->ReloadSettings();
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"A"_s));
  EXPECT_EQ(QStringList() << u"B"_s << u"C"_s << u"D"_s << u"A"_s, titles(playlist));
  set_auto_sort(true);
  playlist_manager_->ReloadSettings();
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"E"_s));
  EXPECT_EQ(QStringList() << u"A"_s << u"B"_s << u"C"_s << u"D"_s << u"E"_s, titles(playlist));

  // The setting is turned off while the playlist is closed, it's opened again before and after its changes are saved.
  for (const bool wait_for_saved : {false, true}) {
    SCOPED_TRACE(wait_for_saved);
    set_auto_sort(true);
    playlist_manager_->ReloadSettings();
    const qsizetype count = playlist_manager_->playlist(id)->rowCount(QModelIndex());
    ASSERT_TRUE(playlist_manager_->Close(id));
    if (wait_for_saved) QTest::qWait(200);
    set_auto_sort(false);
    playlist_manager_->ReloadSettings();
    playlist_manager_->Open(id);
    WaitForOpenPlaylistsRestored();
    playlist = playlist_manager_->playlist(id);
    ASSERT_NE(nullptr, playlist);
    ASSERT_EQ(count, playlist->rowCount(QModelIndex()));
    ASSERT_TRUE(playlist->is_sorted());
    playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"0"_s));
    EXPECT_EQ(u"0"_s, titles(playlist).constLast());
  }

}

// Regression test: the undo and redo shortcuts didn't work when the playlist toolbar was hidden.
TEST_F(PlaylistScrollPositionTest, UndoShortcutsWorkWithHiddenToolbar) {

  const auto settings_guard = qScopeGuard([]() { Settings().remove(QLatin1String(PlaylistSettings::kSettingsGroup)); });

  ShowContainer();
  if (HasFatalFailure()) return;
  playlist_container_.activateWindow();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&playlist_container_));
  QWidget *toolbar = playlist_container_.findChild<QWidget*>(u"toolbar"_s);
  ASSERT_NE(nullptr, toolbar);

  for (const bool show_toolbar : {true, false}) {
    SCOPED_TRACE(show_toolbar);
    {
      Settings s;
      s.beginGroup(PlaylistSettings::kSettingsGroup);
      s.setValue(PlaylistSettings::kShowToolbar, show_toolbar);
      s.endGroup();
    }
    playlist_container_.ReloadSettings();
    ASSERT_EQ(show_toolbar, toolbar->isVisible());

    // The actions are created again for each playlist.
    for (const QString &name : {u"First"_s, u"Second"_s}) {
      playlist_manager_->New(name);
      WaitForOpenPlaylistsRestored();
      const Playlist *playlist = playlist_manager_->current();
      playlist_manager_->current()->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Song"_s));
      playlist_container_.view()->setFocus();

      QTest::keySequence(playlist_container_.view(), QKeySequence(QKeySequence::Undo));
      EXPECT_EQ(0, playlist->rowCount(QModelIndex()));
      QTest::keySequence(playlist_container_.view(), QKeySequence(QKeySequence::Redo));
      EXPECT_EQ(1, playlist->rowCount(QModelIndex()));
    }
  }

}

// Metadata fetched for a streaming song is applied by the main window with UpdateItemMetadata(), and saved with ScheduleSaveItem().
TEST_F(PlaylistManagerTest, FetchedStreamingMetadataIsSaved) {

  const int id = AddPlaylistWithPendingItem(true);
  Playlist *playlist = playlist_manager_->playlist(id);
  PlaylistItemPtrList new_items;
  for (const QString &track_id : {u"1"_s, u"2"_s}) {
    Song song(Song::Source::Spotify);
    song.Init(u"Old title"_s, u"Old artist"_s, u"Old album"_s, 123);
    song.set_song_id(track_id);
    song.set_url(QUrl(u"spotify:track:"_s + track_id));
    new_items << PlaylistItem::NewFromSong(song);
  }
  playlist->InsertItems(new_items);
  playlist->SavePending();
  ASSERT_EQ(3, WaitForSavedItems(id).count());

  const PlaylistItemPtr item = playlist->item_at(1);
  Song fetched_song = item->OriginalMetadata();
  fetched_song.set_title(u"New title"_s);
  fetched_song.set_genre(u"New genre"_s);
  ASSERT_TRUE(playlist->UpdateItemMetadata(1, item, fetched_song, false));
  playlist->ScheduleSaveItem(item);

  // The save timer saves it, without other changes to the playlist.
  ASSERT_TRUE(QTest::qWaitFor([this, id]() { return playlist_backend_->GetPlaylistItems(id).value(1)->OriginalMetadata().title() == u"New title"_s; }, 10000));
  const PlaylistItemPtrList saved_items = playlist_backend_->GetPlaylistItems(id);
  ASSERT_EQ(3, saved_items.count());
  EXPECT_EQ(u"New genre"_s, saved_items.at(1)->OriginalMetadata().genre());
  EXPECT_EQ(u"Old artist"_s, saved_items.at(1)->OriginalMetadata().artist());
  EXPECT_EQ(u"Added"_s, saved_items.at(0)->OriginalMetadata().title());
  EXPECT_EQ(u"Old title"_s, saved_items.at(2)->OriginalMetadata().title());

}

class PlaylistMissingMetadataTest : public PlaylistManagerTest {
 protected:
  // An item as it's inserted before the tags are loaded, it only has the filename.
  PlaylistItemPtr MakeUnloadedItem(const QString &filename, const bool exists = true) const {
    const QString path = temp_dir_.filePath(filename);
    if (exists) {
      EXPECT_TRUE(QFile::copy(u":/audio/strawberry.flac"_s, path));
      EXPECT_TRUE(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner));
    }
    Song song(Song::Source::LocalFile);
    song.InitFromFilePartial(path, QFileInfo(path));
    return PlaylistItem::NewFromSong(song);
  }

  static bool IsLoaded(const PlaylistItemPtr &item) { return item && item->OriginalMetadata().mtime() > 0 && item->OriginalMetadata().length_nanosec() > 0; }

  bool WaitForSavedTitle(const int id, const int row, const QString &title) const {
    return QTest::qWaitFor([this, id, row, title]() {
      const PlaylistItemPtr item = playlist_backend_->GetPlaylistItems(id).value(row);
      return item && item->OriginalMetadata().title() == title;
    }, 10000);
  }
};

// Regression test: when a playlist was closed, or Strawberry was closed, before the tags of the added files were loaded, the songs only had the filename after that.
TEST_F(PlaylistMissingMetadataTest, MissingMetadataIsLoadedWhenRestored) {

  WaitForOpenPlaylistsRestored();
  const int id = playlist_manager_->current_id();
  playlist_manager_->current()->InsertItems(PlaylistItemPtrList() << MakeUnloadedItem(u"first.flac"_s) << MakeUnloadedItem(u"missing.flac"_s, false) << MakeUnloadedItem(u"second.flac"_s));
  playlist_manager_->current()->SavePending();
  ASSERT_EQ(3, WaitForSavedItems(id).count());
  ASSERT_FALSE(IsLoaded(playlist_backend_->GetPlaylistItems(id).value(0)));

  RestartPlaylistManager();
  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_EQ(3, playlist->rowCount(QModelIndex()));
  const QUuid uuid = playlist->item_at(0)->uuid();
  EXPECT_TRUE(QTest::qWaitFor([playlist]() { return IsLoaded(playlist->item_at(0)) && IsLoaded(playlist->item_at(2)); }, 10000));
  EXPECT_EQ(uuid, playlist->item_at(0)->uuid());
  EXPECT_EQ(u"missing.flac"_s, playlist->item_at(1)->OriginalMetadata().title());

  // The loaded songs are saved, and the missing file doesn't save the playlist again when it's restored.
  playlist->SavePending();
  ASSERT_TRUE(QTest::qWaitFor([this, id]() { return IsLoaded(playlist_backend_->GetPlaylistItems(id).value(2)); }, 10000));
  RestartPlaylistManager();
  WaitForOpenPlaylistsRestored();
  ASSERT_TRUE(QThreadPool::globalInstance()->waitForDone(10000));
  // The tags are read in the file threads of the playlists.
  ASSERT_TRUE(Playlist::FileThreadPool()->waitForDone(10000));
  QCoreApplication::processEvents();
  EXPECT_TRUE(IsLoaded(playlist_manager_->playlist(id)->item_at(0)));
  EXPECT_FALSE(playlist_manager_->playlist(id)->has_pending_save());

}

// Regression test: songs dragged to another playlist before their tags were loaded were copied without them, and only the songs in the first playlist were updated.
TEST_F(PlaylistMissingMetadataTest, MissingMetadataIsLoadedWhenDraggedToOtherPlaylist) {

  WaitForOpenPlaylistsRestored();
  Playlist *source_playlist = playlist_manager_->current();
  source_playlist->InsertItems(PlaylistItemPtrList() << MakeUnloadedItem(u"first.flac"_s) << MakeUnloadedItem(u"second.flac"_s));
  playlist_manager_->New(u"Second"_s);
  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();
  ASSERT_NE(source_playlist, playlist);

  const std::unique_ptr<QMimeData> mimedata(source_playlist->mimeData(QModelIndexList() << source_playlist->index(0, 0) << source_playlist->index(1, 0)));
  ASSERT_TRUE(playlist->dropMimeData(&*mimedata, Qt::MoveAction, -1, 0, QModelIndex()));
  ASSERT_EQ(2, playlist->rowCount(QModelIndex()));
  EXPECT_EQ(0, source_playlist->rowCount(QModelIndex()));
  EXPECT_TRUE(QTest::qWaitFor([playlist]() { return IsLoaded(playlist->item_at(0)) && IsLoaded(playlist->item_at(1)); }, 10000));

  // The loaded songs are kept when the drop is undone and done again.
  playlist->undo_stack()->undo();
  ASSERT_EQ(0, playlist->rowCount(QModelIndex()));
  playlist->undo_stack()->redo();
  ASSERT_EQ(2, playlist->rowCount(QModelIndex()));
  EXPECT_TRUE(IsLoaded(playlist->item_at(0)));
  EXPECT_TRUE(IsLoaded(playlist->item_at(1)));

}

// Regression test: songs added to another playlist from the playlist menu before their tags were loaded were copied without them, and only the songs in the first playlist were updated.
TEST_F(PlaylistMissingMetadataTest, MissingMetadataIsLoadedWhenCopiedToOtherPlaylist) {

  WaitForOpenPlaylistsRestored();
  Playlist *source_playlist = playlist_manager_->current();
  const PlaylistItemPtrList items = PlaylistItemPtrList() << MakeUnloadedItem(u"first.flac"_s) << MakeUnloadedItem(u"second.flac"_s);
  source_playlist->InsertItems(items);
  playlist_manager_->New(u"Second"_s);
  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();
  ASSERT_NE(source_playlist, playlist);

  playlist->InsertItemCopies(items);
  ASSERT_EQ(2, playlist->rowCount(QModelIndex()));
  EXPECT_TRUE(QTest::qWaitFor([playlist]() { return IsLoaded(playlist->item_at(0)) && IsLoaded(playlist->item_at(1)); }, 10000));

  // The items are not shared between the playlists.
  for (int row = 0; row < items.count(); ++row) {
    EXPECT_EQ(items[row], source_playlist->item_at(row)) << row;
    EXPECT_NE(items[row], playlist->item_at(row)) << row;
    EXPECT_NE(items[row]->uuid(), playlist->item_at(row)->uuid()) << row;
  }

}

// Regression test: the tags were read in the global thread pool, so when its threads were waiting for files on an unreachable share, the tags of other songs were not loaded, and other work in the pool waited for the tags.
TEST_F(PlaylistMissingMetadataTest, MissingMetadataIsLoadedWhileGlobalThreadPoolIsBusy) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();

  // Keep the threads of the global thread pool busy.
  QThreadPool *thread_pool = QThreadPool::globalInstance();
  const SharedPtr<QSemaphore> semaphore = make_shared<QSemaphore>();
  const int thread_count = thread_pool->maxThreadCount();
  for (int i = 0; i < thread_count; ++i) thread_pool->start([semaphore]() { semaphore->acquire(); });
  const QScopeGuard release_threads([semaphore, thread_count]() { semaphore->release(thread_count); });

  playlist->InsertItemCopies(PlaylistItemPtrList() << MakeUnloadedItem(u"first.flac"_s) << MakeUnloadedItem(u"second.flac"_s));
  ASSERT_EQ(2, playlist->rowCount(QModelIndex()));
  EXPECT_TRUE(QTest::qWaitFor([playlist]() { return IsLoaded(playlist->item_at(0)) && IsLoaded(playlist->item_at(1)); }, 10000));

}

// Regression test: when exiting, the file checks and tag loads waiting for the file threads were still done, so exiting waited for all of them when the threads were busy with files on an unreachable share.
TEST_F(PlaylistMissingMetadataTest, ExitingSkipsFileTasksWhichHaveNotStarted) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();

  // Keep the file threads busy, like reading files on an unreachable share.
  QThreadPool *thread_pool = Playlist::FileThreadPool();
  const SharedPtr<QSemaphore> semaphore = make_shared<QSemaphore>();
  const SharedPtr<QSemaphore> started = make_shared<QSemaphore>();
  const int thread_count = thread_pool->maxThreadCount();
  for (int i = 0; i < thread_count; ++i) {
    thread_pool->start([semaphore, started]() {
      started->release();
      semaphore->acquire();
    });
  }
  QScopeGuard release_threads([semaphore, thread_count]() { semaphore->release(thread_count); });
  ASSERT_TRUE(started->tryAcquire(thread_count, 5000));

  // The tags of the songs are loaded, and the missing file is removed, when the file threads are free.
  playlist->InsertItemCopies(PlaylistItemPtrList() << MakeUnloadedItem(u"first.flac"_s) << MakeUnloadedItem(u"missing.flac"_s, false));
  ASSERT_EQ(2, playlist->rowCount(QModelIndex()));
  playlist->RemoveUnavailableSongs();

  QSignalSpy spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
  playlist_manager_->SavePendingPlaylistsAsync();
  ASSERT_EQ(1, spy.count());

  release_threads.dismiss();
  semaphore->release(thread_count);
  ASSERT_TRUE(thread_pool->waitForDone(10000));
  QCoreApplication::processEvents();
  EXPECT_FALSE(IsLoaded(playlist->item_at(0)));
  EXPECT_EQ(2, playlist->rowCount(QModelIndex()));

  // No new file checks are started after that.
  playlist->RemoveUnavailableSongs();
  ASSERT_TRUE(thread_pool->waitForDone(10000));
  QCoreApplication::processEvents();
  EXPECT_EQ(2, playlist->rowCount(QModelIndex()));

}

// Regression test: a song edited in the playlist was only saved after the file was written and read again, so the edit was lost in the playlist when it was closed before that.
TEST_F(PlaylistMissingMetadataTest, EditIsSavedWhenPlaylistIsClosed) {

  playlist_manager_->New(u"Second"_s);
  const int id = playlist_manager_->current_id();
  playlist_manager_->Favorite(id, true);
  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->playlist(id);
  const PlaylistItemPtr item = MakeUnloadedItem(u"song.flac"_s);
  const QString filename = item->OriginalMetadata().url().toLocalFile();
  playlist->InsertItems(PlaylistItemPtrList() << item);
  playlist->SavePending();
  ASSERT_EQ(1, WaitForSavedItems(id).count());
  ASSERT_FALSE(playlist->has_pending_save());

  ASSERT_TRUE(playlist->setData(playlist->index(0, static_cast<int>(Playlist::Column::Title)), u"Edited"_s, Qt::EditRole));
  EXPECT_TRUE(playlist->has_pending_save());
  ASSERT_TRUE(playlist_manager_->Close(id));
  EXPECT_TRUE(WaitForSavedTitle(id, 0, u"Edited"_s));

  // The file is written too.
  EXPECT_TRUE(QTest::qWaitFor([this, filename]() {
    Song song;
    return tagger_client_->ReadFileBlocking(filename, song).success() && song.title() == u"Edited"_s;
  }, 10000));

}

// Regression test: when exiting while files were added, all of them were still loaded before the application exited.
TEST_F(PlaylistManagerTest, DeletedPlaylistStopsLoadingFiles) {

  WaitForOpenPlaylistsRestored();

  // Each file which doesn't exist is an error when it's loaded.
  QList<QUrl> urls;
  for (int i = 0; i < 5; ++i) urls << QUrl::fromLocalFile(temp_dir_.filePath(u"missing%1.mp3"_s.arg(i)));

  for (const bool delete_playlist : {false, true}) {
    SCOPED_TRACE(delete_playlist);
    Playlist *playlist = new Playlist(task_manager_, make_shared<UrlHandlers>(), playlist_backend_, collection_backend_, tagger_client_, 100);
    QPointer<SongLoaderInserter> inserter = new SongLoaderInserter(task_manager_, tagger_client_, make_shared<UrlHandlers>(), collection_backend_);
    std::atomic<int> errors(0);
    QObject::connect(inserter, &SongLoaderInserter::Error, inserter, [&errors]() { ++errors; }, Qt::DirectConnection);

    // Keep the threads busy, so the playlist is deleted before the files are loaded.
    QThreadPool *threadpool = QThreadPool::globalInstance();
    // The semaphore is shared with the threads, since some of them can still be waiting to acquire it when the inserter is finished.
    const SharedPtr<QSemaphore> semaphore = make_shared<QSemaphore>();
    const int thread_count = threadpool->maxThreadCount();
    for (int i = 0; i < thread_count; ++i) threadpool->start([semaphore]() { semaphore->acquire(); });
    inserter->Load(playlist, -1, false, false, false, urls);
    if (delete_playlist) delete playlist;
    semaphore->release(thread_count);

    ASSERT_TRUE(QTest::qWaitFor([&inserter]() { return inserter.isNull(); }, 10000));
    EXPECT_EQ(delete_playlist ? 0 : 5, errors.load());
    EXPECT_TRUE(task_manager_->GetTasks().isEmpty());
    if (!delete_playlist) delete playlist;
  }

}

// Regression test: nothing happened when a file which isn't a song or a playlist was added, without telling why.
TEST_F(PlaylistManagerTest, AddingOnlyUnsupportedFilesIsAnError) {

  WaitForOpenPlaylistsRestored();

  const QString text_filename = temp_dir_.filePath(u"notes.txt"_s);
  const QString cover_filename = temp_dir_.filePath(u"cover.jpg"_s);
  for (const QString &filename : {text_filename, cover_filename}) {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(4, file.write("text"));
  }
  const QString directory = temp_dir_.filePath(u"empty"_s);
  ASSERT_TRUE(QDir().mkpath(directory));
  const QString missing_filename = temp_dir_.filePath(u"missing.mp3"_s);

  Playlist playlist(task_manager_, make_shared<UrlHandlers>(), playlist_backend_, collection_backend_, tagger_client_, 100);
  const auto load = [this, &playlist](const QStringList &filenames, const QList<QUrl> &other_urls = QList<QUrl>()) {
    QList<QUrl> urls = other_urls;
    for (const QString &filename : filenames) urls << QUrl::fromLocalFile(filename);
    QStringList errors;
    QPointer<SongLoaderInserter> inserter = new SongLoaderInserter(task_manager_, tagger_client_, make_shared<UrlHandlers>(), collection_backend_);
    QObject::connect(inserter, &SongLoaderInserter::Error, &playlist, [&errors](const QString &error) { errors << error; });
    inserter->Load(&playlist, -1, false, false, false, urls);
    EXPECT_TRUE(QTest::qWaitFor([&inserter]() { return inserter.isNull(); }, 10000));
    return errors;
  };

  const QStringList text_errors = load(QStringList() << text_filename);
  ASSERT_EQ(1, text_errors.count());
  EXPECT_TRUE(text_errors.constFirst().contains(u"notes.txt"_s));
  EXPECT_EQ(1, load(QStringList() << directory).count());
  // There is one error for all of the files.
  EXPECT_EQ(1, load(QStringList() << text_filename << cover_filename).count());
  // The missing file is already an error.
  EXPECT_EQ(1, load(QStringList() << text_filename << missing_filename).count());
  EXPECT_EQ(QStringList(), load(QStringList()));
  EXPECT_EQ(0, playlist.rowCount());

  // The other files are skipped without an error when there are songs.
  EXPECT_EQ(QStringList(), load(QStringList() << cover_filename, QList<QUrl>() << QUrl(u"tidal:1"_s)));
  EXPECT_EQ(1, playlist.rowCount());

}

// Regression test: when exiting while a remote URL was loading, the thread waited forever for the event loop, which had already ended.
TEST_F(PlaylistManagerTest, DeletedPlaylistStopsLoadingRemoteUrl) {

  gst_init(nullptr, nullptr);
  if (!gst_uri_protocol_is_supported(GST_URI_SRC, "http")) {
    GTEST_SKIP() << "There is no GStreamer element for HTTP.";
  }

  WaitForOpenPlaylistsRestored();

  // Accepts the connection, but never replies.
  QTcpServer server;
  ASSERT_TRUE(server.listen(QHostAddress::LocalHost));

  Playlist *playlist = new Playlist(task_manager_, make_shared<UrlHandlers>(), playlist_backend_, collection_backend_, tagger_client_, 100);
  QPointer<SongLoaderInserter> inserter = new SongLoaderInserter(task_manager_, tagger_client_, make_shared<UrlHandlers>(), collection_backend_);
  inserter->Load(playlist, -1, false, false, false, QList<QUrl>() << QUrl(u"http://127.0.0.1:%1/playlist.m3u"_s.arg(server.serverPort())));
  EXPECT_TRUE(QTest::qWaitFor([&server]() { return server.hasPendingConnections(); }, 5000));

  // No events are processed in this thread while waiting, like when the application waits for the threads when exiting.
  delete playlist;
  EXPECT_TRUE(QThreadPool::globalInstance()->waitForDone(2000));

  EXPECT_TRUE(QTest::qWaitFor([&inserter]() { return inserter.isNull(); }, 10000));

}

// Regression test: a playlist which could not be read from the database was restored as an empty playlist, so the saved songs were deleted the next time it was saved.
TEST_F(PlaylistManagerTest, FailedRestoreKeepsSavedItems) {

  int id = -1;
  AddPlaylistWithFailedRestore(id);
  if (HasFatalFailure()) return;
  Playlist *playlist = playlist_manager_->playlist(id);
  EXPECT_TRUE(playlist->has_unrestored_items());

  // The playlist is restored again before it's saved, and not saved when that fails too.
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
  playlist->SavePending();
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->is_restoring(); }, 5000));
  EXPECT_TRUE(playlist->has_unrestored_items());
  EXPECT_FALSE(playlist->has_pending_save());
  EXPECT_EQ(1, playlist->rowCount());

  SetPlaylistItemsReadable(true);
  EXPECT_EQ(QStringList() << u"Saved"_s, SavedTitles(id));

  // The changes made before are saved too.
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added later"_s));
  playlist->SavePending();
  EXPECT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->has_unrestored_items(); }, 5000));
  EXPECT_EQ(3, playlist->rowCount());
  playlist->SavePending();
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList() << u"Saved"_s << u"Added"_s << u"Added later"_s, SavedTitles(id));

}

// Sorting a playlist which fails to restore is dropped, and sorting it after that also sorts the saved songs when they are restored.
TEST_F(PlaylistManagerTest, SortWithFailedRestoreSortsSavedItems) {

  int id = -1;
  AddPlaylistWithFailedRestore(id);
  if (HasFatalFailure()) return;
  Playlist *playlist = playlist_manager_->playlist(id);

  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"B"_s) << MakeStreamItem(u"A"_s));
  playlist->SavePending();
  ASSERT_TRUE(playlist->is_restoring());
  playlist->sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  QSignalSpy sort_state_spy(playlist, &Playlist::SortStateChanged);
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->is_restoring(); }, 5000));
  ASSERT_TRUE(playlist->has_unrestored_items());
  EXPECT_EQ(1, sort_state_spy.count());
  EXPECT_FALSE(playlist->is_sorted());

  SetPlaylistItemsReadable(true);
  playlist->sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);
  EXPECT_TRUE(playlist->is_sorted());
  playlist->SavePending();
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->has_unrestored_items(); }, 5000));
  EXPECT_TRUE(playlist->is_sorted());
  playlist->SavePending();
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList() << u"A"_s << u"B"_s << u"Saved"_s, SavedTitles(id));

}

// The changes to a playlist which could not be restored are saved with the saved songs when it's closed.
TEST_F(PlaylistManagerTest, ClosingPlaylistWithFailedRestoreKeepsSavedItems) {

  int id = -1;
  AddPlaylistWithFailedRestore(id);
  if (HasFatalFailure()) return;
  const QPointer<Playlist> playlist = playlist_manager_->playlist(id);
  SetPlaylistItemsReadable(true);

  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
  ASSERT_TRUE(playlist_manager_->Close(id));
  EXPECT_TRUE(QTest::qWaitFor([&playlist]() { return playlist.isNull(); }, 5000));
  EXPECT_EQ(QStringList() << u"Saved"_s << u"Added"_s, SavedTitles(id));

}

// A closed playlist which still can't be restored is deleted without saving it.
TEST_F(PlaylistManagerTest, ClosingPlaylistWhichStillFailsToRestoreKeepsSavedItems) {

  int id = -1;
  AddPlaylistWithFailedRestore(id);
  if (HasFatalFailure()) return;
  const QPointer<Playlist> playlist = playlist_manager_->playlist(id);

  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
  ASSERT_TRUE(playlist_manager_->Close(id));
  EXPECT_TRUE(QTest::qWaitFor([&playlist]() { return playlist.isNull(); }, 5000));
  SetPlaylistItemsReadable(true);
  EXPECT_EQ(QStringList() << u"Saved"_s, SavedTitles(id));

}

// Exiting waits for a playlist which is restored again before its changes are saved, and doesn't wait forever when that fails too.
TEST_F(PlaylistManagerTest, ExitingWithFailedRestoreKeepsSavedItems) {

  for (const bool readable : {false, true}) {
    SCOPED_TRACE(readable);
    int id = -1;
    AddPlaylistWithFailedRestore(id);
    if (HasFatalFailure()) return;
    if (readable) SetPlaylistItemsReadable(true);

    playlist_manager_->playlist(id)->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
    QSignalSpy saved_spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
    playlist_manager_->SavePendingPlaylistsAsync();
    EXPECT_TRUE(QTest::qWaitFor([&saved_spy]() { return saved_spy.count() == 1; }, 5000));
    QCoreApplication::processEvents();
    if (!readable) SetPlaylistItemsReadable(true);
    EXPECT_EQ(readable ? QStringList({u"Saved"_s, u"Added"_s}) : QStringList(u"Saved"_s), SavedTitles(id));
    RestartPlaylistManager();
  }

}

// Regression test: changes made while a playlist was restoring were lost when that restore failed, since the save was not started again, so closing the playlist or exiting did not save them.
TEST_F(PlaylistManagerTest, ChangesMadeWhileRestoreFailsAreSaved) {

  enum class Action {
    Close,
    Exit,
    ExitWhileRestoring,
    StillFails,
  };

  for (const Action action : {Action::Close, Action::Exit, Action::ExitWhileRestoring, Action::StillFails}) {
    SCOPED_TRACE(static_cast<int>(action));
    int id = -1;
    AddPlaylistWithFailedRestore(id);
    if (HasFatalFailure()) return;

    // It's closed and opened again, so it's restored again, from the start, rather than retried by saving it.
    QPointer<Playlist> playlist = playlist_manager_->playlist(id);
    ASSERT_TRUE(playlist_manager_->Close(id));
    ASSERT_TRUE(QTest::qWaitFor([&playlist]() { return playlist.isNull(); }, 5000));

    // The threads of the thread pool are kept busy, so the restore doesn't run until the changes are made.
    QThreadPool *thread_pool = QThreadPool::globalInstance();
    const int thread_count = thread_pool->maxThreadCount();
    QSemaphore started;
    QSemaphore release;
    const auto release_guard = qScopeGuard([&release, thread_count]() { release.release(thread_count); });
    for (int i = 0; i < thread_count; ++i) {
      thread_pool->start([&started, &release]() {
        started.release();
        release.acquire();
      });
    }
    ASSERT_TRUE(started.tryAcquire(thread_count, 5000));

    playlist_manager_->SetCurrentOrOpen(id);
    playlist = playlist_manager_->playlist(id);
    ASSERT_FALSE(playlist.isNull());
    ASSERT_TRUE(playlist->is_restoring());
    QSignalSpy restore_done_spy(playlist.data(), &Playlist::RestoreDone);
    playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
    // Like when the save timer ran out while restoring.
    playlist->SavePending();

    QSignalSpy saved_spy(&*playlist_manager_, &PlaylistManager::PendingPlaylistsSaved);
    if (action == Action::ExitWhileRestoring) {
      // The saved items can be read again when the restore is tried again.
      QObject::connect(playlist, &Playlist::RestoreDone, playlist, [this]() { SetPlaylistItemsReadable(true); }, Qt::SingleShotConnection);
      playlist_manager_->SavePendingPlaylistsAsync();
    }
    release.release(thread_count);
    ASSERT_TRUE(QTest::qWaitFor([&restore_done_spy]() { return restore_done_spy.count() >= 1; }, 5000));

    switch (action) {
      case Action::Close:
        SetPlaylistItemsReadable(true);
        ASSERT_TRUE(playlist_manager_->Close(id));
        EXPECT_TRUE(QTest::qWaitFor([&playlist]() { return playlist.isNull(); }, 5000));
        EXPECT_EQ(QStringList() << u"Saved"_s << u"Added"_s, SavedTitles(id));
        break;
      case Action::Exit:
        SetPlaylistItemsReadable(true);
        playlist_manager_->SavePendingPlaylistsAsync();
        [[fallthrough]];
      case Action::ExitWhileRestoring:
        EXPECT_TRUE(QTest::qWaitFor([&saved_spy]() { return saved_spy.count() == 1; }, 5000));
        QCoreApplication::processEvents();
        EXPECT_EQ(QStringList() << u"Saved"_s << u"Added"_s, SavedTitles(id));
        break;
      case Action::StillFails:
        // It's restored again once, and not over and over when that fails too.
        EXPECT_TRUE(QTest::qWaitFor([&restore_done_spy]() { return restore_done_spy.count() == 2; }, 5000));
        EXPECT_FALSE(playlist->is_restoring());
        EXPECT_FALSE(playlist->has_pending_save());
        QTest::qWait(1200);
        EXPECT_EQ(2, restore_done_spy.count());
        SetPlaylistItemsReadable(true);
        EXPECT_EQ(QStringList() << u"Saved"_s, SavedTitles(id));
        break;
    }
    RestartPlaylistManager();
  }

}

// Clearing a playlist which could not be restored removes the saved songs, like for any other playlist.
TEST_F(PlaylistManagerTest, ClearingPlaylistWithFailedRestoreRemovesSavedItems) {

  int id = -1;
  AddPlaylistWithFailedRestore(id);
  if (HasFatalFailure()) return;
  SetPlaylistItemsReadable(true);
  Playlist *playlist = playlist_manager_->playlist(id);

  playlist->Clear();
  EXPECT_FALSE(playlist->has_unrestored_items());
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
  playlist->SavePending();
  QCoreApplication::processEvents();
  EXPECT_EQ(QStringList() << u"Added"_s, SavedTitles(id));

}

// Regression test: saving a playlist to a file when its songs could not be read from the database replaced the file with an empty playlist.
TEST_F(PlaylistManagerTest, SavingPlaylistWithFailedRestoreToFile) {

  int id = -1;
  AddPlaylistWithFailedRestore(id);
  if (HasFatalFailure()) return;
  playlist_manager_->playlist(id)->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));

  const QString filename = temp_dir_.filePath(u"saved.m3u"_s);
  playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);
  QTest::qWait(200);
  EXPECT_FALSE(QFile::exists(filename));

  SetPlaylistItemsReadable(true);
  playlist_manager_->Save(id, u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);
  ASSERT_TRUE(QTest::qWaitFor([&filename]() { return QFile::exists(filename); }, 5000));
  QFile file(filename);
  ASSERT_TRUE(file.open(QIODevice::ReadOnly));
  const QString data = QString::fromUtf8(file.readAll());
  EXPECT_TRUE(data.contains("http://example.com/Saved"_L1)) << data.toStdString();
  EXPECT_TRUE(data.contains("http://example.com/Added"_L1)) << data.toStdString();

}

// Regression test: saving a playlist to a file while a radio station was playing saved the title and artist of the song it was playing as the name of the station.
TEST_F(PlaylistManagerTest, SavingPlaylistToFileKeepsNameOfPlayingRadioStation) {

  WaitForOpenPlaylistsRestored();

  Song station(Song::Source::Stream);
  station.set_title(u"Station"_s);
  station.set_url(QUrl(u"http://example.com/radio"_s));
  station.set_valid(true);
  Playlist *playlist = playlist_manager_->current();
  playlist->InsertItems(PlaylistItemPtrList() << PlaylistItem::NewFromSong(station));
  playlist->set_current_row(0);

  // Like Player::EngineMetadataReceived() does when the station starts playing a song.
  Song playing_song = playlist->current_item_metadata();
  playing_song.set_title(u"Current title"_s);
  playing_song.set_artist(u"Current artist"_s);
  playlist->UpdateItemMetadata(0, playlist->current_item(), playing_song, true);
  ASSERT_EQ(u"Current title"_s, playlist->current_item_metadata().title());

  for (const QString &extension : {u"m3u8"_s, u"xspf"_s}) {
    SCOPED_TRACE(extension.toStdString());
    const QString filename = temp_dir_.filePath(u"saved."_s + extension);
    playlist_manager_->Save(playlist->id(), u"Saved"_s, filename, PlaylistSettings::PathType::Absolute);
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    const QString data = QString::fromUtf8(file.readAll());
    EXPECT_TRUE(data.contains("http://example.com/radio"_L1)) << data.toStdString();
    EXPECT_TRUE(data.contains("Station"_L1)) << data.toStdString();
    EXPECT_FALSE(data.contains("Current"_L1)) << data.toStdString();
  }

  // The song it's playing is still shown.
  EXPECT_EQ(u"Current title"_s, playlist->current_item_metadata().title());

}

// Regression test: when a song was played before the playlist was restored, the saved last played song replaced it, so stopping and playing again started the wrong song.
TEST_F(PlaylistManagerTest, RestoringKeepsNewerLastPlayed) {

  enum class Action {
    None,
    Play,
    PlayToEnd,
    PlayAfterFailedRestore,
    PlayDynamic,
  };
  for (const Action action : {Action::None, Action::Play, Action::PlayToEnd, Action::PlayAfterFailedRestore, Action::PlayDynamic}) {
    SCOPED_TRACE(static_cast<int>(action));

    WaitForOpenPlaylistsRestored();
    playlist_manager_->New(u"Second"_s);
    const int id = playlist_manager_->current_id();
    WaitForOpenPlaylistsRestored();
    playlist_manager_->current()->SavePending();
    QCoreApplication::processEvents();

    // "Two" was last played.
    PlaylistItemSaveDataList items_save_data;
    for (const QString &title : {u"One"_s, u"Two"_s, u"Three"_s, u"Four"_s}) items_save_data << MakeStreamItem(title)->CreateSaveData();
    PlaylistGeneratorPtr generator;
    if (action == Action::PlayDynamic) {
      generator = make_shared<PlaylistQueryGenerator>();
      generator->set_collection_backend(collection_backend_);
    }
    playlist_backend_->SavePlaylist(id, items_save_data, 1, generator);

    if (action == Action::PlayAfterFailedRestore) {
      RestartWithFailedRestore();
      SetPlaylistItemsReadable(true);
    }
    else {
      RestartPlaylistManager();
    }
    Playlist *playlist = playlist_manager_->playlist(id);
    ASSERT_NE(nullptr, playlist);
    ASSERT_TRUE(playlist->has_unrestored_items());

    playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Added"_s));
    if (action != Action::None) playlist->set_current_row(0);
    if (action == Action::PlayToEnd) {
      // Like the player does at the end of the playlist.
      playlist->set_current_row(-1);
      playlist->reset_last_played();
    }
    if (action == Action::PlayAfterFailedRestore) playlist->SavePending();
    ASSERT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->has_unrestored_items(); }, 5000));
    ASSERT_EQ(action == Action::PlayDynamic, playlist->is_dynamic());

    QStringList expected_titles = QStringList() << u"One"_s << u"Two"_s << u"Three"_s << u"Four"_s << u"Added"_s;
    int expected_last_played = 4;
    if (action == Action::None) expected_last_played = 1;
    if (action == Action::PlayToEnd) expected_last_played = -1;
    if (action == Action::PlayDynamic) {
      // It's played after the saved history, and the songs which are not played yet are still after it.
      expected_titles.move(4, 2);
      expected_last_played = 2;
      EXPECT_EQ(3, playlist->dynamic_history_length());
    }
    EXPECT_EQ(expected_last_played, playlist->last_played_row());
    if (action != Action::None && action != Action::PlayToEnd) {
      EXPECT_EQ(expected_last_played, playlist->current_row());
    }

    playlist->SavePending();
    QCoreApplication::processEvents();
    EXPECT_EQ(expected_titles, SavedTitles(id));
    EXPECT_EQ(expected_last_played, playlist_backend_->GetPlaylist(id).last_played);
  }

}

// Regression test: when a dynamic playlist was turned on after the first restore failed, the saved dynamic playlist replaced it when the playlist was restored again.
TEST_F(PlaylistManagerTest, RestoreKeepsDynamicPlaylistTurnedOnAfterFailedRestore) {

  class StreamGenerator : public PlaylistGenerator {
   public:
    Type type() const override { return Type::Query; }
    void Load(const QByteArray &data) override { Q_UNUSED(data); }
    QByteArray Save() const override { return QByteArray("turned on"); }
    bool is_dynamic() const override { return true; }
    PlaylistItemPtrList Generate() override { return PlaylistItemPtrList() << MakeStreamItem(u"Generated"_s); }
  };

  WaitForOpenPlaylistsRestored();
  playlist_manager_->New(u"Dynamic"_s);
  const int id = playlist_manager_->current_id();
  WaitForOpenPlaylistsRestored();
  playlist_manager_->current()->SavePending();
  QCoreApplication::processEvents();

  // The saved dynamic playlist.
  PlaylistItemSaveDataList items_save_data;
  items_save_data << MakeStreamItem(u"Saved"_s)->CreateSaveData();
  PlaylistGeneratorPtr saved_generator = make_shared<PlaylistQueryGenerator>();
  saved_generator->set_collection_backend(collection_backend_);
  playlist_backend_->SavePlaylist(id, items_save_data, 0, saved_generator);
  const QByteArray saved_dynamic_data = playlist_backend_->GetPlaylist(id).dynamic_data;
  ASSERT_NE(QByteArray("turned on"), saved_dynamic_data);

  RestartWithFailedRestore();
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);
  ASSERT_FALSE(playlist->is_dynamic());

  // Saving the dynamic playlist turned on now restores the playlist again.
  playlist->InsertSmartPlaylist(make_shared<StreamGenerator>());
  ASSERT_TRUE(playlist->is_dynamic());
  SetPlaylistItemsReadable(true);
  playlist->SavePending();
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->has_unrestored_items(); }, 5000));
  ASSERT_TRUE(playlist->is_dynamic());

  // The changes made while restoring are saved with the restored items.
  playlist->SavePending();
  EXPECT_TRUE(QTest::qWaitFor([this, id]() { return playlist_backend_->GetPlaylist(id).dynamic_data == QByteArray("turned on"); }, 5000));

}

// Regression test: turning on the restored dynamic playlist scheduled a save, so all the items of a dynamic playlist were saved again each time it was restored.
TEST_F(PlaylistManagerTest, RestoringDynamicPlaylistDoesNotSaveIt) {

  class StreamGenerator : public PlaylistGenerator {
   public:
    Type type() const override { return Type::Query; }
    void Load(const QByteArray &data) override { Q_UNUSED(data); }
    QByteArray Save() const override { return QByteArray(); }
    bool is_dynamic() const override { return true; }
    PlaylistItemPtrList Generate() override { return PlaylistItemPtrList() << MakeStreamItem(u"Generated"_s); }
  };

  WaitForOpenPlaylistsRestored();
  playlist_manager_->New(u"Dynamic"_s);
  const int id = playlist_manager_->current_id();
  WaitForOpenPlaylistsRestored();
  playlist_manager_->current()->SavePending();
  QCoreApplication::processEvents();

  PlaylistItemSaveDataList items_save_data;
  for (const QString &title : {u"One"_s, u"Two"_s}) items_save_data << MakeStreamItem(title)->CreateSaveData();
  PlaylistGeneratorPtr generator = make_shared<PlaylistQueryGenerator>();
  generator->set_collection_backend(collection_backend_);
  playlist_backend_->SavePlaylist(id, items_save_data, 0, generator);

  RestartPlaylistManager();
  Playlist *playlist = playlist_manager_->playlist(id);
  ASSERT_NE(nullptr, playlist);
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return !playlist->has_unrestored_items(); }, 5000));
  ASSERT_TRUE(playlist->is_dynamic());
  ASSERT_EQ(2, playlist->rowCount(QModelIndex()));
  EXPECT_FALSE(playlist->has_pending_save());

  // Turning on a dynamic playlist is still saved.
  playlist_manager_->New(u"Other"_s);
  WaitForOpenPlaylistsRestored();
  Playlist *other_playlist = playlist_manager_->current();
  ASSERT_NE(playlist, other_playlist);
  other_playlist->SavePending();
  ASSERT_FALSE(other_playlist->has_pending_save());
  other_playlist->InsertSmartPlaylist(make_shared<StreamGenerator>());
  EXPECT_TRUE(other_playlist->is_dynamic());
  EXPECT_TRUE(other_playlist->has_pending_save());

}

// Regression test: adding a dynamic smart playlist to a normal playlist turned it into a dynamic playlist, so the songs which were already in it were removed while playing.
TEST_F(PlaylistManagerTest, DynamicSmartPlaylistIsNotAddedToPlaylistWithSongs) {

  class StreamGenerator : public PlaylistGenerator {
   public:
    explicit StreamGenerator(const bool dynamic) : dynamic_(dynamic) {}
    Type type() const override { return Type::Query; }
    void Load(const QByteArray &data) override { Q_UNUSED(data); }
    QByteArray Save() const override { return QByteArray(); }
    bool is_dynamic() const override { return dynamic_; }
    PlaylistItemPtrList Generate() override { return PlaylistItemPtrList() << MakeStreamItem(u"Generated1"_s) << MakeStreamItem(u"Generated2"_s); }

   private:
    bool dynamic_;
  };

  const auto drop = [](Playlist *playlist, const bool dynamic, const bool clear_first = false, const bool play_now = false) {
    PlaylistGeneratorMimeData mimedata(make_shared<StreamGenerator>(dynamic));
    mimedata.name_for_new_playlist_ = u"Smart"_s;
    mimedata.clear_first_ = clear_first;
    mimedata.play_now_ = play_now;
    EXPECT_TRUE(playlist->dropMimeData(&mimedata, Qt::CopyAction, -1, 0, QModelIndex()));
  };

  WaitForOpenPlaylistsRestored();
  playlist_manager_->New(u"Own"_s);
  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Own"_s));
  const qsizetype playlists = playlist_manager_->playlist_ids().count();

  // It's added to a new playlist.
  QSignalSpy spy_play(&*playlist_manager_, &PlaylistManager::PlayRequested);
  drop(playlist, true, false, true);
  ASSERT_TRUE(QTest::qWaitFor([this, playlist]() { return playlist_manager_->current() != playlist && playlist_manager_->current()->rowCount() == 2; }, 5000));
  Playlist *dynamic_playlist = playlist_manager_->current();
  EXPECT_EQ(playlists + 1, playlist_manager_->playlist_ids().count());
  EXPECT_EQ(u"Smart"_s, playlist_manager_->GetPlaylistName(dynamic_playlist->id()));
  EXPECT_TRUE(dynamic_playlist->is_dynamic());
  ASSERT_EQ(1, spy_play.count());
  EXPECT_EQ(dynamic_playlist, spy_play.first().first().toModelIndex().model());
  EXPECT_FALSE(playlist->is_dynamic());
  EXPECT_EQ(1, playlist->rowCount());

  // A playlist which is already dynamic is used.
  drop(dynamic_playlist, true);
  ASSERT_TRUE(QTest::qWaitFor([dynamic_playlist]() { return dynamic_playlist->rowCount() == 4; }, 5000));

  // A smart playlist which is not dynamic is added to the playlist.
  drop(playlist, false);
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return playlist->rowCount() == 3; }, 5000));
  EXPECT_FALSE(playlist->is_dynamic());

  // The playlist is replaced.
  drop(playlist, true, true);
  ASSERT_TRUE(QTest::qWaitFor([playlist]() { return playlist->rowCount() == 2; }, 5000));
  EXPECT_TRUE(playlist->is_dynamic());

  // An empty playlist is used.
  EXPECT_EQ(playlists + 1, playlist_manager_->playlist_ids().count());
  playlist_manager_->New(u"Empty"_s);
  WaitForOpenPlaylistsRestored();
  Playlist *empty_playlist = playlist_manager_->current();
  drop(empty_playlist, true);
  ASSERT_TRUE(QTest::qWaitFor([empty_playlist]() { return empty_playlist->rowCount() == 2; }, 5000));
  EXPECT_TRUE(empty_playlist->is_dynamic());
  EXPECT_EQ(playlists + 2, playlist_manager_->playlist_ids().count());

}

// Regression test: Strawberry was aborted when a new playlist could not be created in the database, like when the disk is full.
TEST_F(PlaylistScrollPositionTest, PlaylistWhichCannotBeCreatedIsNotAdded) {

  SetContainerManager();
  WaitForOpenPlaylistsRestored();
  const int id = playlist_manager_->current_id();
  Playlist *playlist = playlist_manager_->current();
  playlist->InsertItems(PlaylistItemPtrList() << MakeStreamItem(u"Existing"_s));
  const auto exec = [this](const QString &sql) {
    QMutexLocker l(database_->Mutex());
    QSqlDatabase db(database_->Connect());
    QSqlQuery query(db);
    return query.exec(sql);
  };
  ASSERT_TRUE(exec(u"CREATE TRIGGER test_insert BEFORE INSERT ON playlists BEGIN SELECT RAISE(ABORT, 'Test error'); END"_s));

  QSignalSpy spy_error(&*playlist_manager_, &PlaylistManager::Error);
  QSignalSpy spy_added(&*playlist_manager_, &PlaylistManager::PlaylistAdded);

  EXPECT_FALSE(playlist_manager_->New(u"New"_s));
  EXPECT_EQ(1, spy_error.count());

  // The songs which were to be added to the new playlist are not added to the current playlist, and it's not cleared.
  playlist_manager_->PlaySmartPlaylist(std::make_shared<PlaylistQueryGenerator>(u"Smart"_s, SmartPlaylistSearch()), true, true);
  EXPECT_EQ(2, spy_error.count());

  PlaylistTabBar *tab_bar = playlist_container_.findChild<PlaylistTabBar*>();
  ASSERT_NE(nullptr, tab_bar);
  MimeData mimedata;
  mimedata.setUrls(QList<QUrl>() << QUrl(u"udp://127.0.0.1:1234"_s));
  const auto drop_outside_tabs = [tab_bar, &mimedata]() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    const QPointF pos = tab_bar->tabRect(tab_bar->count() - 1).topRight() + QPoint(10, 5);
#else
    const QPoint pos = tab_bar->tabRect(tab_bar->count() - 1).topRight() + QPoint(10, 5);
#endif
    // The drop event is only sent to the widget which the drag entered.
    QDragEnterEvent drag_enter_event(pos, Qt::CopyAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(tab_bar, &drag_enter_event);
    QDragMoveEvent drag_move_event(pos, Qt::CopyAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(tab_bar, &drag_move_event);
    QDropEvent drop_event(pos, Qt::CopyAction, &mimedata, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(tab_bar, &drop_event);
  };
  drop_outside_tabs();
  EXPECT_EQ(3, spy_error.count());

  EXPECT_EQ(0, spy_added.count());
  EXPECT_EQ(QList<int>() << id, playlist_manager_->playlist_ids());
  EXPECT_EQ(id, playlist_manager_->current_id());
  QTest::qWait(200);
  EXPECT_EQ(1, playlist->rowCount());

  // It works again when the playlist can be created.
  ASSERT_TRUE(exec(u"DROP TRIGGER test_insert"_s));
  drop_outside_tabs();
  EXPECT_EQ(3, spy_error.count());
  EXPECT_EQ(1, spy_added.count());
  EXPECT_NE(id, playlist_manager_->current_id());
  Playlist *new_playlist = playlist_manager_->current();
  EXPECT_TRUE(QTest::qWaitFor([new_playlist]() { return new_playlist->rowCount() == 1; }));
  EXPECT_EQ(1, playlist->rowCount());

}

// Regression test: the metadata of all songs in a folder was loaded before any of them were inserted, so adding a large folder showed nothing until all files were read.
// When inserting the songs uses the metadata, like when the playlist is sorted automatically, it's still loaded first.
TEST_F(PlaylistManagerTest, FolderIsInsertedBeforeMetadataIsLoaded) {

  WaitForOpenPlaylistsRestored();
  Playlist *playlist = playlist_manager_->current();

  // The titles are in the opposite order of the filenames.
  const QString path = temp_dir_.filePath(u"folder"_s);
  ASSERT_TRUE(QDir().mkpath(path));
  const QStringList file_titles = QStringList() << u"C"_s << u"B"_s << u"A"_s;
  for (int i = 0; i < file_titles.count(); ++i) {
    const QString filename = path + u"/%1.mp3"_s.arg(i);
    ASSERT_TRUE(QFile::copy(u":/audio/strawberry.mp3"_s, filename));
    ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner));
    Song song;
    song.Init(file_titles[i], u"Artist"_s, u"Album"_s, 123);
    song.set_url(QUrl::fromLocalFile(filename));
    ASSERT_TRUE(tagger_client_->WriteFileBlocking(filename, song).success());
  }

  const auto titles = [playlist]() {
    QStringList ret;
    for (int row = 0; row < playlist->rowCount(); ++row) ret << playlist->item_at(row)->EffectiveMetadata().title();
    return ret;
  };

  struct Mode {
    bool auto_sort;
    PlaylistSequence::ShuffleMode shuffle_mode;
    bool metadata_loaded_first;
    QStringList loaded_titles;
  };
  const QStringList sorted_titles = QStringList() << u"A"_s << u"B"_s << u"C"_s;
  const QList<Mode> modes = {
    {false, PlaylistSequence::ShuffleMode::Off, false, file_titles},
    {false, PlaylistSequence::ShuffleMode::All, false, file_titles},
    {false, PlaylistSequence::ShuffleMode::Albums, true, file_titles},
    {false, PlaylistSequence::ShuffleMode::Grouping, true, file_titles},
    {true, PlaylistSequence::ShuffleMode::Off, true, sorted_titles},
  };
  for (int i = 0; i < modes.count(); ++i) {
    SCOPED_TRACE(i);
    const Mode &mode = modes[i];
    sequence_.SetShuffleMode(mode.shuffle_mode);
    playlist->set_auto_sort(mode.auto_sort);
    if (mode.auto_sort) playlist->sort(static_cast<int>(Playlist::Column::Title), Qt::AscendingOrder);

    QStringList inserted_titles;
    const QMetaObject::Connection connection = QObject::connect(playlist, &Playlist::rowsInserted, playlist, [&inserted_titles, &titles]() { inserted_titles = titles(); });
    playlist->InsertUrls(QList<QUrl>() << QUrl::fromLocalFile(path));
    EXPECT_TRUE(QTest::qWaitFor([&titles, &mode]() { return titles() == mode.loaded_titles; }, 10000));
    QObject::disconnect(connection);

    // The first song is always loaded, since it can be played at once.
    ASSERT_EQ(3, inserted_titles.count());
    EXPECT_EQ(u"C"_s, inserted_titles[0]);
    EXPECT_EQ(mode.metadata_loaded_first, inserted_titles[1] == u"B"_s);
    EXPECT_EQ(mode.metadata_loaded_first, inserted_titles[2] == u"A"_s);

    ASSERT_TRUE(QTest::qWaitFor([this]() { return task_manager_->GetTasks().isEmpty(); }, 10000));
    playlist->Clear();
  }

}

// Regression test: when switching back to a playlist, the last played song was made current instead of the selected song, so the keyboard and editing used another song than the selected one.
TEST_F(PlaylistScrollPositionTest, CurrentIndexIsKeptWhenSwitchingPlaylist) {

  ShowContainer();
  if (HasFatalFailure()) return;
  const int first_id = AddPlaylist(u"First"_s);
  const int second_id = AddPlaylist(u"Second"_s);
  PlaylistView *view = playlist_container_.view();

  const auto set_current_row = [view](const int row) {
    view->selectionModel()->setCurrentIndex(view->model()->index(row, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
  };
  const auto switch_playlist = [this](const int id) {
    playlist_manager_->SetCurrentPlaylist(id);
    QCoreApplication::processEvents();
  };
  const auto selected_rows = [view]() {
    QList<int> rows;
    const QModelIndexList indexes = view->selectionModel()->selectedRows();
    for (const QModelIndex &idx : indexes) rows << idx.row();
    return rows;
  };

  for (const bool played : {false, true}) {
    SCOPED_TRACE(played);
    switch_playlist(first_id);
    if (played) playlist_manager_->playlist(first_id)->set_current_row(150);
    set_current_row(5);
    ScrollBar()->setValue(100);
    switch_playlist(second_id);
    set_current_row(20);

    // The index is kept, without scrolling to it.
    switch_playlist(first_id);
    EXPECT_EQ(5, view->currentIndex().row());
    EXPECT_EQ(QList<int>() << 5, selected_rows());
    EXPECT_EQ(100, ScrollBar()->value());
    EXPECT_TRUE(view->hasAutoScroll());
    QTest::keyClick(view, Qt::Key_Down);
    EXPECT_EQ(QList<int>() << 6, selected_rows());
    switch_playlist(second_id);
    EXPECT_EQ(20, view->currentIndex().row());

    // Songs before it are removed while the other playlist is shown.
    playlist_manager_->playlist(first_id)->removeRows(0, 2);
    switch_playlist(first_id);
    EXPECT_EQ(4, view->currentIndex().row());
    EXPECT_EQ(QList<int>() << 4, selected_rows());
  }

  // The song itself is removed while the other playlist is shown.
  switch_playlist(second_id);
  playlist_manager_->playlist(first_id)->removeRows(4, 1);
  switch_playlist(first_id);
  EXPECT_TRUE(selected_rows().isEmpty());
  EXPECT_EQ(playlist_manager_->playlist(first_id)->last_played_row(), view->currentIndex().row());

}

// Regression test: when a closed playlist could not be read from the database, it was made current without being open, so there was no current playlist.
TEST_F(PlaylistManagerTest, PlaylistWhichCannotBeOpenedIsNotMadeCurrent) {

  WaitForOpenPlaylistsRestored();
  const int first_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Second"_s);
  const int second_id = playlist_manager_->current_id();
  WaitForOpenPlaylistsRestored();
  playlist_manager_->Favorite(second_id, true);
  ASSERT_TRUE(playlist_manager_->Close(second_id));
  ASSERT_EQ(first_id, playlist_manager_->current_id());

  const auto exec = [this](const QString &sql) {
    QMutexLocker l(database_->Mutex());
    QSqlDatabase db(database_->Connect());
    QSqlQuery query(db);
    return query.exec(sql);
  };
  QSignalSpy spy_error(&*playlist_manager_, &PlaylistManager::Error);
  QSignalSpy spy_current_changed(&*playlist_manager_, &PlaylistManager::CurrentChanged);

  // The playlist can't be read.
  ASSERT_TRUE(exec(u"ALTER TABLE playlists RENAME TO hidden_playlists"_s));
  playlist_manager_->SetCurrentOrOpen(second_id);
  ASSERT_TRUE(exec(u"ALTER TABLE hidden_playlists RENAME TO playlists"_s));
  EXPECT_EQ(1, spy_error.count());

  // The playlist doesn't exist.
  playlist_manager_->SetCurrentOrOpen(second_id + 100);
  EXPECT_EQ(2, spy_error.count());

  EXPECT_EQ(0, spy_current_changed.count());
  EXPECT_EQ(first_id, playlist_manager_->current_id());
  EXPECT_NE(nullptr, playlist_manager_->current());
  EXPECT_EQ(QList<int>() << first_id, playlist_manager_->playlist_ids());

  // It's opened when it can be read again.
  playlist_manager_->SetCurrentOrOpen(second_id);
  EXPECT_EQ(2, spy_error.count());
  EXPECT_EQ(second_id, playlist_manager_->current_id());
  ASSERT_NE(nullptr, playlist_manager_->current());
  WaitForOpenPlaylistsRestored();

}

// Regression test: when the playlists could not be read at startup, they were all marked as closed when the order of the tabs was saved, so they were not opened the next time either.
TEST_F(PlaylistManagerTest, PlaylistsWhichCouldNotBeReadAreNotClosed) {

  const auto exec = [this](const QString &sql) {
    QMutexLocker l(database_->Mutex());
    QSqlDatabase db(database_->Connect());
    QSqlQuery query(db);
    return query.exec(sql);
  };
  const auto save_order = [this]() { playlist_manager_->ChangePlaylistOrder(playlist_manager_->playlist_ids()); };

  // There are two open playlists and a closed favorite playlist.
  WaitForOpenPlaylistsRestored();
  const int first_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Second"_s);
  const int second_id = playlist_manager_->current_id();
  playlist_manager_->New(u"Closed"_s);
  const int closed_id = playlist_manager_->current_id();
  WaitForOpenPlaylistsRestored();
  playlist_manager_->Favorite(closed_id, true);
  save_order();
  ASSERT_TRUE(playlist_manager_->Close(closed_id));
  save_order();
  RestartPlaylistManager();
  WaitForOpenPlaylistsRestored();
  ASSERT_EQ(QList<int>() << first_id << second_id, playlist_manager_->playlist_ids());

  // The playlists can't be read, so there is only a new playlist.
  QSignalSpy spy_error(&*database_, &Database::Error);
  ASSERT_TRUE(exec(u"ALTER TABLE playlists RENAME COLUMN sort_column TO hidden_sort_column"_s));
  RestartPlaylistManager();
  EXPECT_GT(spy_error.count(), 0);
  const int new_id = playlist_manager_->current_id();
  ASSERT_EQ(QList<int>() << new_id, playlist_manager_->playlist_ids());
  ASSERT_TRUE(QTest::qWaitFor([this, new_id]() { return !playlist_manager_->playlist(new_id)->is_restoring(); }, 5000));
  save_order();
  ASSERT_TRUE(exec(u"ALTER TABLE playlists RENAME COLUMN hidden_sort_column TO sort_column"_s));

  // They are opened when they can be read again, and the closed playlist is still closed.
  RestartPlaylistManager();
  WaitForOpenPlaylistsRestored();
  EXPECT_EQ(QList<int>() << first_id << second_id << new_id, playlist_manager_->playlist_ids());

}

}  // namespace
