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
#include <functional>

#include "gtest_include.h"

#include <QMainWindow>
#include <QListWidget>
#include <QLabel>
#include <QAction>
#include <QCoreApplication>
#include <QPoint>
#include <QMenu>
#include <QContextMenuEvent>
#include <QPushButton>
#include <QProgressBar>
#include <QStatusBar>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QFile>
#include <QBuffer>
#include <QByteArray>
#include <QFileInfo>
#include <QStandardPaths>
#include <QVariant>
#include <QImage>
#include <QColor>
#include <QList>
#include <QListWidgetItem>
#include <QAbstractItemModel>
#include <QItemSelectionModel>
#include <QMimeData>
#include <QSignalSpy>
#include <QEvent>
#include <QThread>
#include <QTest>
#include <QTemporaryDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QMessageBox>
#include <QPointer>
#include <QTimer>
#include <QApplication>
#include <QScopeGuard>

#include "test_utils.h"

#include "includes/shared_ptr.h"
#include "includes/scoped_ptr.h"
#include "constants/coverssettings.h"
#include "core/database.h"
#include "core/memorydatabase.h"
#include "core/songmimedata.h"
#include "core/taskmanager.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "tagger/taggerclient.h"
#include "tagger/taggerreply.h"
#include "tagger/taggerresult.h"
#include "utilities/coveroptions.h"
#include "utilities/coverutils.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmanager.h"
#include "covermanager/albumcoverloader.h"
#include "covermanager/albumcoverloaderoptions.h"
#include "covermanager/albumcoverloaderresult.h"
#include "covermanager/albumcoverimageresult.h"
#include "covermanager/coversearchstatistics.h"
#include "covermanager/currentalbumcoverloader.h"
#include "covermanager/albumcoverchoicecontroller.h"
#include "covermanager/albumcoversearcher.h"
#include "covermanager/coverproviders.h"
#include "covermanager/musicbrainzcoverprovider.h"
#include "widgets/searchfield.h"
#include "covermanager/albumcovermanager.h"
#include "streaming/streamingservices.h"

#include "deleteconfirmationanswer.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

class AlbumCoverManagerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // The tag reader runs on its own thread like in the application, saving covers asynchronously requires it.
    tagger_client_ = SharedPtr<TaggerClient>(new TaggerClient(), [](TaggerClient *tagger_client) { tagger_client->deleteLater(); });
    tagger_client_thread_ = new QThread();
    tagger_client_->moveToThread(tagger_client_thread_);
    tagger_client_thread_->start();
    task_manager_ = make_shared<TaskManager>();
    database_ = make_shared<MemoryDatabase>(nullptr);
    collection_backend_ = make_shared<CollectionBackend>();
    collection_backend_->Init(database_, task_manager_, Song::Source::Collection, QLatin1String(CollectionManager::kSongsTable), QLatin1String(CollectionManager::kDirsTable), QLatin1String(CollectionManager::kSubdirsTable));
    albumcover_loader_ = make_shared<AlbumCoverLoader>(tagger_client_);
    current_albumcover_loader_ = make_shared<CurrentAlbumCoverLoader>(albumcover_loader_);
    cover_manager_ = std::make_unique<AlbumCoverManager>(make_shared<NetworkAccessManager>(), collection_backend_, tagger_client_, albumcover_loader_, current_albumcover_loader_, make_shared<CoverProviders>(), make_shared<StreamingServices>(), &mainwindow_);
    cover_manager_->Init();
    // The default cover types.
    SetCoverTypes(AlbumCoverLoaderOptions::Types() << AlbumCoverLoaderOptions::Type::Unset << AlbumCoverLoaderOptions::Type::Embedded << AlbumCoverLoaderOptions::Type::Manual << AlbumCoverLoaderOptions::Type::Automatic);
  }

  void TearDown() override {
    cover_manager_.reset();
    // Release the tag reader before stopping its thread, it's deleted with deleteLater() on its thread.
    current_albumcover_loader_.reset();
    albumcover_loader_.reset();
    tagger_client_.reset();
    tagger_client_thread_->exit();
    tagger_client_thread_->wait(5000);
    delete tagger_client_thread_;
  }

  // Adds an album which shows no cover, like before the thumbnail is loaded.
  AlbumItem *AddAlbum() {
    QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
    AlbumItem *album_item = new AlbumItem(cover_manager_->icon_nocover_item_, u"Artist - Album"_s, albums);
    album_item->urls << QUrl::fromLocalFile(u"/music/song.flac"_s);
    return album_item;
  }

  bool ItemHasCover(const AlbumItem *album_item) const { return cover_manager_->ItemHasCover(*album_item); }

  void SetCoverTypes(const AlbumCoverLoaderOptions::Types &cover_types) { cover_manager_->cover_types_ = cover_types; }

  // Queues loading the thumbnail, and adds a running thumbnail load, without loading them.
  void AddThumbnailLoads(AlbumItem *pending_album_item, AlbumItem *loading_album_item) {
    cover_manager_->cover_loading_pending_.enqueue(pending_album_item);
    cover_manager_->cover_loading_tasks_.insert(1, loading_album_item);
  }

  qsizetype PendingThumbnailLoads() const { return cover_manager_->cover_loading_pending_.count(); }
  qsizetype RunningThumbnailLoads() const { return cover_manager_->cover_loading_tasks_.count(); }

  // Opens the context menu for the selected albums, returns true when the action is in the menu and enabled.
  bool IsEnabledInContextMenu(const QAction *action) {
    QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
#if QT_VERSION >= QT_VERSION_CHECK(6, 13, 0)
    QContextMenuEvent e(QPoint(0, 0), albums->mapToGlobal(QPoint(0, 0)));
#else
    QContextMenuEvent e(QContextMenuEvent::Mouse, QPoint(0, 0), albums->mapToGlobal(QPoint(0, 0)));
#endif
    QCoreApplication::sendEvent(albums, &e);
    const bool enabled = cover_manager_->context_menu_->isVisible() && cover_manager_->context_menu_->actions().contains(action) && action->isEnabled();
    cover_manager_->context_menu_->close();
    return enabled;
  }
  bool CanFetchFromContextMenu() { return IsEnabledInContextMenu(FetchAction()); }
  bool CanShowCoverFromContextMenu() { return IsEnabledInContextMenu(cover_manager_->album_cover_choice_controller_->show_cover_action()); }
  bool CanSaveCoverToFileFromContextMenu() { return IsEnabledInContextMenu(cover_manager_->album_cover_choice_controller_->cover_to_file_action()); }
  bool CanUnsetCoverFromContextMenu() { return IsEnabledInContextMenu(cover_manager_->album_cover_choice_controller_->unset_cover_action()); }
  bool CanClearCoverFromContextMenu() { return IsEnabledInContextMenu(cover_manager_->album_cover_choice_controller_->clear_cover_action()); }
  bool CanDeleteCoverFromContextMenu() { return IsEnabledInContextMenu(cover_manager_->album_cover_choice_controller_->delete_cover_action()); }
  QAction *FetchAction() const { return cover_manager_->findChild<QAction*>(u"action_fetch"_s); }
  // The provider is only added, nothing is sent.
  void AddCoverProvider() { cover_manager_->cover_providers_->AddProvider(new MusicbrainzCoverProvider(make_shared<NetworkAccessManager>(), &*cover_manager_->cover_providers_)); }
  // Disables the buttons like when covers are exported.
  void StartExport() { cover_manager_->DisableCoversButtons(); }

  void ExportCovers() { cover_manager_->ExportCovers(); }
  QPushButton *ExportButton() const { return cover_manager_->findChild<QPushButton*>(u"export_covers"_s); }
  QPushButton *FetchButton() const { return cover_manager_->findChild<QPushButton*>(u"button_fetch"_s); }

  void ClickAbort() { cover_manager_->abort_progress_->click(); }

  qsizetype FetchingCovers() const { return cover_manager_->cover_fetching_tasks_.count(); }
  void FetchAlbumCovers() { cover_manager_->FetchAlbumCovers(); }
  void FetchSingleCover() { cover_manager_->FetchSingleCover(); }
  // Finishes fetching one of the covers without finding a cover.
  void FinishFetchingCoverNotFound() {
    CoverSearchStatistics statistics;
    statistics.missing_images_ = 1;
    cover_manager_->AlbumCoverFetched(cover_manager_->cover_fetching_tasks_.firstKey(), AlbumCoverImageResult(), statistics);
  }
  // Finishes fetching one of the covers with a cover.
  void FinishFetchingCover(const AlbumCoverImageResult &result) {
    CoverSearchStatistics statistics;
    statistics.chosen_images_ = 1;
    cover_manager_->AlbumCoverFetched(cover_manager_->cover_fetching_tasks_.firstKey(), result, statistics);
  }
  int ProgressMaximum() const { return cover_manager_->progress_bar_->maximum(); }
  int ProgressValue() const { return cover_manager_->progress_bar_->value(); }
  QString StatusText() const { return cover_manager_->statusBar()->currentMessage(); }

  void StartThumbnailLoad(const quint64 id, AlbumItem *album_item) { cover_manager_->cover_loading_tasks_.insert(id, album_item); }

  // Delivers a successful thumbnail result for the load.
  void ThumbnailLoaded(const quint64 id) {
    QImage image(16, 16, QImage::Format_RGB32);
    image.fill(Qt::red);
    cover_manager_->AlbumCoverLoaded(id, AlbumCoverLoaderResult(true, AlbumCoverLoaderResult::Type::Manual, AlbumCoverImageResult(), image));
  }

  void ConfirmArtistChange() { cover_manager_->ConfirmArtistChange(); }

  // Adds a song to the collection, in the first directory.
  void AddCollectionSong(const QString &album, const Song::FileType filetype, const QUrl &url) {
    Song song(Song::Source::Collection);
    song.Init(u"Title"_s, u"Artist"_s, album, 1'000'000'000LL);
    song.set_url(url);
    song.set_filetype(filetype);
    song.set_directory_id(1);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    collection_backend_->AddOrUpdateSongs(SongList() << song);
  }

  // Lists the albums of all artists.
  void ShowAllArtists() {
    cover_manager_->Reset();
    cover_manager_->ArtistChanged(cover_manager_->all_artists_);
  }
  SongList SongsInAlbum(const QModelIndex &idx) const { return cover_manager_->GetSongsInAlbum(idx); }

  // The texts of the listed albums, sorted, the tooltip is added when it's different.
  QString TextsOfAlbums() const {
    QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
    QStringList texts;
    for (int i = 0; i < albums->count(); ++i) {
      const QListWidgetItem *item = albums->item(i);
      texts << (item->toolTip() == item->text() ? item->text() : QString(item->text() + u" ("_s + item->toolTip() + u')'));
    }
    texts.sort();
    return texts.join(u'|');
  }

  // The titles of the songs of each listed album, sorted.
  QString TitlesOfAlbums() const {
    QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
    QStringList album_titles;
    for (int i = 0; i < albums->count(); ++i) {
      QStringList titles;
      const SongList album_songs = SongsInAlbum(albums->model()->index(i, 0));
      for (const Song &song : album_songs) {
        titles << song.title();
      }
      album_titles << titles.join(u", "_s);
    }
    album_titles.sort();
    return album_titles.join(u'|');
  }
  void SelectVariousArtists() { SelectArtist(1); }
  // Lists the albums of the artist in the row, the first two rows are all artists and various artists.
  void SelectArtist(const int row) {
    cover_manager_->Reset();
    QListWidget *artists = cover_manager_->findChild<QListWidget*>(u"artists"_s);
    artists->setCurrentItem(artists->item(row));
  }

  void ShowWindow() { cover_manager_->show(); }
  void ReloadSettings() { cover_manager_->ReloadSettings(); }
  CoverOptions::CoverType SaveCoverType() const { return cover_manager_->album_cover_choice_controller_->get_save_album_cover_type(); }
  static bool ThumbnailIsLoaded(const AlbumItem *album_item) { return album_item->data(AlbumCoverManager::Role_CoverLoaded).toBool(); }
  static void SetArtManual(AlbumItem *album_item, const QUrl &url) { album_item->setData(AlbumCoverManager::Role_ArtManual, url); }
  QAction *AddToPlaylistAction() const { return cover_manager_->findChild<QAction*>(u"action_add_to_playlist"_s); }
  QAction *LoadToPlaylistAction() const { return cover_manager_->findChild<QAction*>(u"action_load"_s); }
  // Triggers the action, and returns the titles of the songs added to the playlist.
  QString TitlesAddedToPlaylist(QAction *action) {
    QStringList titles;
    const QMetaObject::Connection connection = QObject::connect(&*cover_manager_, &AlbumCoverManager::AddToPlaylist, &*cover_manager_, [&titles](QMimeData *data) {
      if (const SongMimeData *mimedata = qobject_cast<SongMimeData*>(data)) {
        for (const Song &song : mimedata->songs) {
          titles << song.title();
        }
      }
      delete data;
    });
    action->trigger();
    QObject::disconnect(connection);
    titles.sort();
    return titles.join(u", "_s);
  }
  // Returns the titles of the songs in the data for dragging the selected albums.
  // The data is created in the same way as when dragging in icon mode, where Qt gets the albums from the selection model, which includes the hidden ones.
  QString DraggedTitles() const {
    const QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
    const ScopedPtr<QMimeData> data(albums->model()->mimeData(albums->selectionModel()->selectedIndexes()));
    QStringList titles;
    if (const SongMimeData *mimedata = qobject_cast<const SongMimeData*>(data.get())) {
      for (const Song &song : mimedata->songs) {
        titles << song.title();
      }
      EXPECT_EQ(mimedata->songs.count(), mimedata->urls().count());
    }
    titles.sort();
    return titles.join(u", "_s);
  }
  void SetFilter(const QString &filter) { cover_manager_->findChild<SearchField*>(u"filter"_s)->setText(filter); }

  void SetContextMenuItems(const QList<QListWidgetItem*> &items) { cover_manager_->context_menu_items_ = items; }

  // Starts saving an embedded cover to the files of the album, without saving it in the files.
  quint64 StartEmbeddedCoverSave(AlbumItem *album_item) { return cover_manager_->AddCoverSave(album_item, true); }

  // Finishes saving the embedded cover to one of the files, like the tag reader does when the cover was saved or saving it failed.
  void FinishEmbeddedCoverSave(const quint64 id, const QUrl &url, const bool success) {
    TaggerReplyPtr reply = TaggerReply::Create<TaggerReply>(url.toLocalFile());
    reply->set_result(TaggerResult(success ? TaggerResult::ErrorCode::Success : TaggerResult::ErrorCode::FileOpenError));
    cover_manager_->SaveEmbeddedCoverFinished(reply, id, url);
  }
  // Clears the albums, like when another artist is selected.
  void ClearAlbums() {
    cover_manager_->findChild<QListWidget*>(u"albums"_s)->clear();
    cover_manager_->context_menu_items_.clear();
    cover_manager_->CancelRequests();
  }
  void SetSaveEmbeddedCover() { cover_manager_->album_cover_choice_controller_->set_save_embedded_cover_override(true); }
  void SaveImageToAlbums(const AlbumCoverImageResult &result) {
    cover_manager_->SaveImageToAlbums(result);
  }
  bool CoverIsBeingEmbedded(AlbumItem *album_item) const {
    for (const AlbumCoverManager::CoverSave &cover_save : std::as_const(cover_manager_->cover_saves_)) {
      if (cover_save.album_item == album_item) return true;
    }
    return false;
  }
  void SaveFetchedCover(AlbumItem *album_item, const AlbumCoverImageResult &result) { cover_manager_->SaveAndSetCover(album_item, result); }
  // Plays a song of the album created by SetAlbum().
  void PlaySong(const QString &title, const QString &album, const QUrl &url, const bool compilation = false) {
    Song song(Song::Source::Collection);
    song.Init(title, u"Artist"_s, album, 1'000'000'000LL);
    song.set_url(url);
    song.set_compilation(compilation);
    current_albumcover_loader_->LoadAlbumCover(song);
  }
  const Song &CurrentSong() const { return current_albumcover_loader_->last_song(); }
  static void SetAlbumArtist(AlbumItem *album_item, const QString &album_artist) { album_item->setData(AlbumCoverManager::Role_AlbumArtist, album_artist); }
  static void SetAlbum(AlbumItem *album_item, const QString &album, const Song::FileType filetype, const QUrl &url) {
    album_item->setData(AlbumCoverManager::Role_AlbumArtist, u"Artist"_s);
    album_item->setData(AlbumCoverManager::Role_Album, album);
    album_item->setData(AlbumCoverManager::Role_Filetype, QVariant::fromValue(filetype));
    album_item->urls = QList<QUrl>() << url;
  }
  void UnsetCover() { cover_manager_->UnsetCover(); }
  void ClearCover() { cover_manager_->ClearCover(); }
  void DeleteCover() { cover_manager_->DeleteCover(); }
  // Searches for a cover, and closes the search dialog, returns true when the dialog was shown.
  bool SearchForCover() {
    bool shown = false;
    QTimer timer;
    timer.setInterval(10);
    QObject::connect(&timer, &QTimer::timeout, &timer, [&shown]() {
      if (AlbumCoverSearcher *dialog = qobject_cast<AlbumCoverSearcher*>(QApplication::activeModalWidget())) {
        shown = true;
        dialog->reject();
      }
    });
    timer.start();
    cover_manager_->SearchForCover();
    return shown;
  }

  void ShowAlbumsWithCovers() { cover_manager_->filter_with_covers_->setChecked(true); }
  void UpdateFilter() { cover_manager_->UpdateFilter(); }
  QString AlbumsWithoutCover() const { return cover_manager_->findChild<QLabel*>(u"without_cover"_s)->text(); }

  // Returns a cover with the image data set, like the covers loaded from a file, downloaded or found by searching, the image data is what's embedded.
  static AlbumCoverImageResult JpegCover() {
    AlbumCoverImageResult result;
    result.image = QImage(16, 16, QImage::Format_RGB32);
    result.image.fill(Qt::red);
    QBuffer buffer(&result.image_data);
    if (buffer.open(QIODevice::WriteOnly)) {
      result.image.save(&buffer, "JPG");
      buffer.close();
    }
    result.mime_type = u"image/jpeg"_s;
    return result;
  }

  static void SetCoverLoaded(AlbumItem *album_item) { album_item->setData(AlbumCoverManager::Role_CoverLoaded, true); }

  static constexpr int kRoleArtEmbedded = AlbumCoverManager::Role_ArtEmbedded;
  static constexpr int kRoleArtAutomatic = AlbumCoverManager::Role_ArtAutomatic;
  static constexpr int kRoleArtManual = AlbumCoverManager::Role_ArtManual;
  static constexpr int kRoleArtUnset = AlbumCoverManager::Role_ArtUnset;
  static constexpr int kRoleAlbum = AlbumCoverManager::Role_Album;
  static constexpr int kRoleCuePath = AlbumCoverManager::Role_CuePath;

  QMainWindow mainwindow_;
  QThread *tagger_client_thread_ = nullptr;
  SharedPtr<TaggerClient> tagger_client_;
  SharedPtr<TaskManager> task_manager_;
  SharedPtr<Database> database_;
  SharedPtr<CollectionBackend> collection_backend_;
  SharedPtr<AlbumCoverLoader> albumcover_loader_;
  SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader_;
  std::unique_ptr<AlbumCoverManager> cover_manager_;
};

namespace {

// Regression test: albums were handled as albums without covers until their thumbnails were loaded, so fetching the missing covers right after opening the cover manager replaced the existing covers.
TEST_F(AlbumCoverManagerTest, AlbumWithCoverHasCoverBeforeThumbnailIsLoaded) {

  AlbumItem *manual_album_item = AddAlbum();
  manual_album_item->setData(kRoleArtManual, QUrl::fromLocalFile(u"/covers/manual.jpg"_s));
  EXPECT_TRUE(ItemHasCover(manual_album_item));

  AlbumItem *automatic_album_item = AddAlbum();
  automatic_album_item->setData(kRoleArtAutomatic, QUrl::fromLocalFile(u"/music/cover.jpg"_s));
  EXPECT_TRUE(ItemHasCover(automatic_album_item));

  AlbumItem *embedded_album_item = AddAlbum();
  embedded_album_item->setData(kRoleArtEmbedded, true);
  EXPECT_TRUE(ItemHasCover(embedded_album_item));

}

TEST_F(AlbumCoverManagerTest, AlbumWithoutCoverHasNoCoverBeforeThumbnailIsLoaded) {

  EXPECT_FALSE(ItemHasCover(AddAlbum()));

  AlbumItem *unset_album_item = AddAlbum();
  unset_album_item->setData(kRoleArtManual, QUrl::fromLocalFile(u"/covers/manual.jpg"_s));
  unset_album_item->setData(kRoleArtUnset, true);
  EXPECT_FALSE(ItemHasCover(unset_album_item));

}

// Only the cover types shown in the cover manager are used.
TEST_F(AlbumCoverManagerTest, CoverTypeNotShownIsNotUsedBeforeThumbnailIsLoaded) {

  SetCoverTypes(AlbumCoverLoaderOptions::Types() << AlbumCoverLoaderOptions::Type::Manual);

  AlbumItem *embedded_album_item = AddAlbum();
  embedded_album_item->setData(kRoleArtEmbedded, true);
  EXPECT_FALSE(ItemHasCover(embedded_album_item));

}

// A cover which couldn't be loaded, like a deleted cover file, is missing, so it's fetched.
TEST_F(AlbumCoverManagerTest, CoverWhichCouldNotBeLoadedIsMissing) {

  AlbumItem *album_item = AddAlbum();
  album_item->setData(kRoleArtManual, QUrl::fromLocalFile(u"/covers/deleted.jpg"_s));
  SetCoverLoaded(album_item);
  EXPECT_FALSE(ItemHasCover(album_item));

}

// An unset album is only handled as an album without a cover when the unset type is used before the other types, like when the thumbnail is loaded.
TEST_F(AlbumCoverManagerTest, UnsetAfterOtherCoverTypesUsesCoverBeforeThumbnailIsLoaded) {

  SetCoverTypes(AlbumCoverLoaderOptions::Types() << AlbumCoverLoaderOptions::Type::Manual << AlbumCoverLoaderOptions::Type::Unset);

  AlbumItem *album_item = AddAlbum();
  album_item->setData(kRoleArtManual, QUrl::fromLocalFile(u"/covers/manual.jpg"_s));
  album_item->setData(kRoleArtUnset, true);
  EXPECT_TRUE(ItemHasCover(album_item));

  // The unset type is not used.
  SetCoverTypes(AlbumCoverLoaderOptions::Types() << AlbumCoverLoaderOptions::Type::Manual);
  EXPECT_TRUE(ItemHasCover(album_item));

}

// Regression test: aborting fetching the covers also stopped loading the thumbnails, then albums with covers which couldn't be loaded were not handled as missing until the albums were reloaded.
TEST_F(AlbumCoverManagerTest, AbortKeepsLoadingThumbnails) {

  AddThumbnailLoads(AddAlbum(), AddAlbum());
  ClickAbort();
  EXPECT_EQ(1, PendingThumbnailLoads());
  EXPECT_EQ(1, RunningThumbnailLoads());

}

// Regression test: aborting didn't reset the number of covers to fetch, so the next fetch counted the aborted covers too, and the progress never finished.
TEST_F(AlbumCoverManagerTest, FetchingAfterAbortCountsOnlyNewCovers) {

  AlbumItem *album_item1 = AddAlbum();
  AlbumItem *album_item2 = AddAlbum();
  SetAlbum(album_item1, u"Album 1"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album1/song.flac"_s));
  SetAlbum(album_item2, u"Album 2"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album2/song.flac"_s));

  FetchAlbumCovers();
  ASSERT_EQ(2, ProgressMaximum());
  FinishFetchingCoverNotFound();
  ASSERT_TRUE(StatusText().contains(u"(1 failed)"_s)) << StatusText().toStdString();
  ClickAbort();

  FetchAlbumCovers();
  EXPECT_EQ(2, ProgressMaximum());
  EXPECT_TRUE(StatusText().contains(u"out of 2 (0 failed)"_s)) << StatusText().toStdString();

  // Fetching the cover of one album after aborting only counts that cover.
  ClickAbort();
  SetContextMenuItems(QList<QListWidgetItem*>() << album_item1);
  FetchSingleCover();
  EXPECT_EQ(1, ProgressMaximum());
  EXPECT_TRUE(StatusText().contains(u"out of 1"_s)) << StatusText().toStdString();

}

// Regression test: the buttons stayed disabled when there were no covers to export, until another artist was selected.
TEST_F(AlbumCoverManagerTest, ExportWithoutCoversKeepsButtonsEnabled) {

  // Accepts the export dialog, and closes the messages.
  int messages = 0;
  QTimer timer_accept;
  QObject::connect(&timer_accept, &QTimer::timeout, &timer_accept, [&messages]() {
    QDialog *dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
    if (!dialog) return;
    if (qobject_cast<QMessageBox*>(dialog)) ++messages;
    dialog->accept();
  });
  timer_accept.start(10);

  // Without cover providers the button to fetch covers is disabled.
  FetchButton()->setEnabled(true);

  AlbumItem *album_item = AddAlbum();
  ExportCovers();
  EXPECT_EQ(1, messages);
  EXPECT_TRUE(ExportButton()->isEnabled());
  EXPECT_TRUE(FetchButton()->isEnabled());

  // The buttons are disabled while exporting, the cover file doesn't exist, so the cover is skipped.
  album_item->setData(kRoleArtManual, QUrl::fromLocalFile(u"/covers/manual.jpg"_s));
  ExportCovers();
  EXPECT_FALSE(ExportButton()->isEnabled());
  EXPECT_FALSE(FetchButton()->isEnabled());
  EXPECT_TRUE(QTest::qWaitFor([this, &messages]() { return messages == 2 && ExportButton()->isEnabled(); }));

}

// Regression test: the progress of the export didn't include the skipped covers, and started with the progress of the last export.
TEST_F(AlbumCoverManagerTest, ExportProgressIncludesSkippedCovers) {

  // Accepts the export dialog, and closes the message when the export is finished.
  int messages = 0;
  int finished_progress = -1;
  QTimer timer_accept;
  QObject::connect(&timer_accept, &QTimer::timeout, &timer_accept, [this, &messages, &finished_progress]() {
    QDialog *dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
    if (!dialog) return;
    if (qobject_cast<QMessageBox*>(dialog)) {
      ++messages;
      finished_progress = ProgressValue();
    }
    dialog->accept();
  });
  timer_accept.start(10);

  // The cover files don't exist, so the covers are skipped.
  for (int i = 0; i < 3; ++i) {
    AddAlbum()->setData(kRoleArtManual, QUrl::fromLocalFile(u"/covers/manual.jpg"_s));
  }

  for (int i = 1; i <= 2; ++i) {
    SCOPED_TRACE(i);
    finished_progress = -1;
    ExportCovers();
    EXPECT_EQ(3, ProgressMaximum());
    EXPECT_EQ(0, ProgressValue());
    EXPECT_TRUE(QTest::qWaitFor([this, &messages, i]() { return messages == i && ExportButton()->isEnabled(); }));
    EXPECT_EQ(3, finished_progress);
  }

}

// Regression test: covers could be exported while fetching covers, then the one finishing first hid the progress and the abort button of the other.
TEST_F(AlbumCoverManagerTest, ExportIsDisabledWhileFetching) {

  AlbumItem *album_item = AddAlbum();
  SetAlbum(album_item, u"Album 1"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album1/song.flac"_s));
  SetAlbum(AddAlbum(), u"Album 2"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album2/song.flac"_s));

  // The export is enabled again when all the covers are fetched.
  FetchAlbumCovers();
  ASSERT_EQ(2, FetchingCovers());
  EXPECT_FALSE(ExportButton()->isEnabled());
  FinishFetchingCoverNotFound();
  EXPECT_FALSE(ExportButton()->isEnabled());
  FinishFetchingCoverNotFound();
  EXPECT_TRUE(ExportButton()->isEnabled());

  // Or when fetching the covers is aborted.
  FetchAlbumCovers();
  EXPECT_FALSE(ExportButton()->isEnabled());
  ClickAbort();
  EXPECT_TRUE(ExportButton()->isEnabled());

  // Also when fetching the cover of one album.
  SetContextMenuItems(QList<QListWidgetItem*>() << album_item);
  FetchSingleCover();
  EXPECT_FALSE(ExportButton()->isEnabled());
  FinishFetchingCoverNotFound();
  EXPECT_TRUE(ExportButton()->isEnabled());

}

// Regression test: closing the window while fetching covers asks first, also when the application was exiting, and the windows are closed when the shutdown has finished, so when it was canceled, the application kept running without the database.
TEST_F(AlbumCoverManagerTest, ExitWhileFetchingClosesWithoutAsking) {

  // Answers with "Don't stop!".
  int asked = 0;
  QTimer answer_timer;
  QObject::connect(&answer_timer, &QTimer::timeout, &answer_timer, [&asked]() {
    QMessageBox *message_box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    if (!message_box) return;
    ++asked;
    message_box->done(QMessageBox::AcceptRole);
  });
  answer_timer.start(10);

  // The first artist is selected when the window gets the focus, which loads the albums again, so the albums are added after that.
  cover_manager_->show();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&*cover_manager_));
  QCoreApplication::processEvents();

  SetAlbum(AddAlbum(), u"Album 1"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album1/song.flac"_s));
  SetAlbum(AddAlbum(), u"Album 2"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album2/song.flac"_s));
  FetchAlbumCovers();
  ASSERT_EQ(2, FetchingCovers());

  // The window is not closed when the user wants to continue fetching the covers.
  EXPECT_FALSE(cover_manager_->close());
  EXPECT_EQ(1, asked);
  EXPECT_TRUE(cover_manager_->isVisible());

  // There are no cover providers, so fetching the covers finished while the question was shown.
  FetchAlbumCovers();
  ASSERT_EQ(2, FetchingCovers());
  cover_manager_->Exit();
  EXPECT_EQ(1, asked);
  EXPECT_FALSE(cover_manager_->isVisible());
  EXPECT_EQ(0, FetchingCovers());

}

// Regression test: a cover which couldn't be loaded, like a deleted cover file, couldn't be unset or cleared, since the album is shown without a cover.
TEST_F(AlbumCoverManagerTest, CoverWhichCouldNotBeLoadedCanBeUnsetAndCleared) {

  ShowWindow();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&*cover_manager_));
  QCoreApplication::processEvents();

  AlbumItem *album_item = AddAlbum();
  SetAlbum(album_item, u"Album 1"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album1/song.flac"_s));
  SetCoverLoaded(album_item);
  album_item->setSelected(true);

  // An album without a cover can only be unset.
  EXPECT_TRUE(CanUnsetCoverFromContextMenu());
  EXPECT_FALSE(CanClearCoverFromContextMenu());
  EXPECT_FALSE(CanDeleteCoverFromContextMenu());

  SetArtManual(album_item, QUrl::fromLocalFile(u"/covers/deleted.jpg"_s));
  ASSERT_FALSE(ItemHasCover(album_item));
  EXPECT_TRUE(CanUnsetCoverFromContextMenu());
  EXPECT_TRUE(CanClearCoverFromContextMenu());
  EXPECT_FALSE(CanDeleteCoverFromContextMenu());

  // An unset album can only be cleared.
  UnsetCover();
  EXPECT_TRUE(album_item->data(kRoleArtUnset).toBool());
  EXPECT_TRUE(album_item->data(kRoleArtManual).toUrl().isEmpty());
  EXPECT_FALSE(CanUnsetCoverFromContextMenu());
  EXPECT_TRUE(CanClearCoverFromContextMenu());

  album_item->setData(kRoleArtUnset, false);
  SetArtManual(album_item, QUrl::fromLocalFile(u"/covers/deleted.jpg"_s));
  ASSERT_TRUE(CanClearCoverFromContextMenu());
  ClearCover();
  EXPECT_FALSE(album_item->data(kRoleArtUnset).toBool());
  EXPECT_TRUE(album_item->data(kRoleArtManual).toUrl().isEmpty());
  EXPECT_FALSE(CanClearCoverFromContextMenu());

}

// Regression test: fetching the missing covers also fetched covers for albums where the user had unset the cover.
TEST_F(AlbumCoverManagerTest, MissingCoverIsNotFetchedForUnsetAlbum) {

  AlbumItem *album_item = AddAlbum();
  AlbumItem *unset_album_item = AddAlbum();
  SetAlbum(album_item, u"Album 1"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album1/song.flac"_s));
  SetAlbum(unset_album_item, u"Album 2"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album2/song.flac"_s));

  SetContextMenuItems(QList<QListWidgetItem*>() << unset_album_item);
  UnsetCover();
  ASSERT_TRUE(unset_album_item->data(kRoleArtUnset).toBool());
  FetchAlbumCovers();
  EXPECT_EQ(1, FetchingCovers());
  EXPECT_EQ(1, ProgressMaximum());

  // The user can still fetch the cover of the album from the context menu.
  FetchSingleCover();
  EXPECT_EQ(2, FetchingCovers());
  ClickAbort();

  // The cover is missing again when it's cleared.
  ClearCover();
  ASSERT_FALSE(unset_album_item->data(kRoleArtUnset).toBool());
  FetchAlbumCovers();
  EXPECT_EQ(2, FetchingCovers());

}

// Regression test: the cover settings were only loaded when the window was shown, so settings changed while it was open were not used.
TEST_F(AlbumCoverManagerTest, SettingsChangedWhileOpenAreUsed) {

  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(CoversSettings::kSettingsGroup)); });
  const auto save_settings = [](const CoverOptions::CoverType save_type, const QStringList &cover_types) {
    Settings s;
    s.beginGroup(CoversSettings::kSettingsGroup);
    s.setValue(CoversSettings::kSaveType, static_cast<int>(save_type));
    s.setValue(CoversSettings::kTypes, cover_types);
    s.endGroup();
  };

  const QStringList all_cover_types = QStringList() << u"art_unset"_s << u"art_embedded"_s << u"art_manual"_s << u"art_automatic"_s;
  const QStringList cover_types_without_manual = QStringList() << u"art_unset"_s << u"art_embedded"_s << u"art_automatic"_s;

  save_settings(CoverOptions::CoverType::Cache, all_cover_types);
  ShowWindow();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&*cover_manager_));
  QCoreApplication::processEvents();
  EXPECT_EQ(CoverOptions::CoverType::Cache, SaveCoverType());

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString cover_filename = temp_dir.filePath(u"cover.png"_s);
  QImage image(16, 16, QImage::Format_RGB32);
  image.fill(Qt::red);
  ASSERT_TRUE(image.save(cover_filename, "PNG"));

  AlbumItem *album_item = AddAlbum();
  SetAlbum(album_item, u"Album 1"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album1/song.flac"_s));
  SetArtManual(album_item, QUrl::fromLocalFile(cover_filename));
  StartThumbnailLoad(1000000, album_item);
  ThumbnailLoaded(1000000);
  ASSERT_TRUE(ThumbnailIsLoaded(album_item));
  EXPECT_TRUE(ItemHasCover(album_item));

  // The thumbnails are not loaded again when only the other settings changed.
  save_settings(CoverOptions::CoverType::Album, all_cover_types);
  ReloadSettings();
  EXPECT_EQ(CoverOptions::CoverType::Album, SaveCoverType());
  EXPECT_EQ(0, PendingThumbnailLoads());
  EXPECT_TRUE(ThumbnailIsLoaded(album_item));

  // The album has no cover without the manual cover, both before and after the thumbnail is loaded.
  save_settings(CoverOptions::CoverType::Album, cover_types_without_manual);
  ReloadSettings();
  EXPECT_FALSE(ItemHasCover(album_item));
  EXPECT_TRUE(QTest::qWaitFor([album_item]() { return ThumbnailIsLoaded(album_item); }, 5000));
  EXPECT_FALSE(ItemHasCover(album_item));

  save_settings(CoverOptions::CoverType::Album, all_cover_types);
  ReloadSettings();
  EXPECT_TRUE(ItemHasCover(album_item));
  EXPECT_TRUE(QTest::qWaitFor([album_item]() { return ThumbnailIsLoaded(album_item); }, 5000));
  EXPECT_TRUE(ItemHasCover(album_item));

}

// Regression test: pressing Escape or closing the question when closing the window while fetching covers was handled as abort, so fetching was stopped and the window was closed.
TEST_F(AlbumCoverManagerTest, DismissingCloseQuestionContinuesFetching) {

  enum class Answer {
    Escape,
    Close,
    Abort
  };

  // The first artist is selected when the window gets the focus, which loads the albums again, so the albums are added after that.
  ShowWindow();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&*cover_manager_));
  QCoreApplication::processEvents();
  SetAlbum(AddAlbum(), u"Album 1"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album1/song.flac"_s));

  for (const Answer answer : {Answer::Escape, Answer::Close, Answer::Abort}) {
    SCOPED_TRACE(static_cast<int>(answer));

    // Each question is only answered once, on macOS Escape clicks the button after a delay, which starts again when Escape is pressed again.
    int asked = 0;
    QPointer<QMessageBox> answered_message_box;
    QTimer answer_timer;
    QObject::connect(&answer_timer, &QTimer::timeout, &answer_timer, [&asked, &answered_message_box, answer]() {
      QMessageBox *message_box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
      if (!message_box || message_box == answered_message_box) return;
      answered_message_box = message_box;
      ++asked;
      switch (answer) {
        case Answer::Escape:
          QTest::keyClick(message_box, Qt::Key_Escape);
          break;
        case Answer::Close:
          message_box->close();
          break;
        case Answer::Abort:
          message_box->button(QMessageBox::Abort)->click();
          break;
      }
    });
    answer_timer.start(10);

    // There are no cover providers, so fetching the cover can finish while the question is shown.
    if (FetchingCovers() == 0) {
      FetchAlbumCovers();
    }
    ASSERT_EQ(1, FetchingCovers());

    const bool closed = cover_manager_->close();
    EXPECT_EQ(1, asked);
    EXPECT_EQ(answer == Answer::Abort, closed);
    EXPECT_EQ(answer != Answer::Abort, cover_manager_->isVisible());
  }

  EXPECT_EQ(0, FetchingCovers());

}

// Fetching the cover of an album while fetching the missing covers adds it to the covers being fetched.
TEST_F(AlbumCoverManagerTest, FetchingSingleCoverWhileFetchingAddsToCount) {

  AlbumItem *album_item1 = AddAlbum();
  AlbumItem *album_item2 = AddAlbum();
  SetAlbum(album_item1, u"Album 1"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album1/song.flac"_s));
  SetAlbum(album_item2, u"Album 2"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album2/song.flac"_s));

  FetchAlbumCovers();
  SetContextMenuItems(QList<QListWidgetItem*>() << album_item1);
  FetchSingleCover();
  EXPECT_EQ(3, ProgressMaximum());

}

// Regression test: updating the filter laid out and painted all the albums again, also when no album was hidden or shown, which is slow with many albums, since the filter is updated for each thumbnail which is loaded.
TEST_F(AlbumCoverManagerTest, UpdatingFilterOnlyUpdatesViewWhenAlbumsChange) {

  class PaintCounter : public QObject {
   public:
    bool eventFilter(QObject *object, QEvent *e) override {
      if (e->type() == QEvent::Paint) ++count_;
      return QObject::eventFilter(object, e);
    }
    int count_ = 0;
  };

  // The albums are added after showing the window, since showing it lists the albums of the collection.
  ShowWindow();
  QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
  ASSERT_TRUE(QTest::qWaitForWindowExposed(albums));
  AlbumItem *album_item1 = AddAlbum();
  AlbumItem *album_item2 = AddAlbum();
  album_item1->setText(u"First"_s);
  album_item2->setText(u"Second"_s);
  UpdateFilter();
  QTest::qWait(300);

  PaintCounter paint_counter;
  albums->viewport()->installEventFilter(&paint_counter);
  UpdateFilter();
  QTest::qWait(300);
  EXPECT_EQ(0, paint_counter.count_);

  SetFilter(u"second"_s);
  EXPECT_TRUE(album_item1->isHidden());
  EXPECT_FALSE(album_item2->isHidden());
  EXPECT_TRUE(QTest::qWaitFor([&paint_counter]() { return paint_counter.count_ > 0; }, 5000));

  SetFilter(QString());
  EXPECT_FALSE(album_item1->isHidden());
  EXPECT_FALSE(album_item2->isHidden());

}

// The covers of the selected albums can be fetched from the context menu, also while fetching covers, but not while exporting covers, since both use the progress bar.
TEST_F(AlbumCoverManagerTest, FetchFromContextMenu) {

  AlbumItem *album_item1 = AddAlbum();
  AlbumItem *album_item2 = AddAlbum();
  AddAlbum();
  SetAlbum(album_item1, u"Album 1"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album1/song.flac"_s));
  SetAlbum(album_item2, u"Album 2"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album2/song.flac"_s));
  album_item1->setSelected(true);
  album_item2->setSelected(true);

  EXPECT_FALSE(CanFetchFromContextMenu());

  // Only the covers of the selected albums are fetched, without providers no cover is found.
  FetchAction()->setEnabled(true);
  FetchAction()->trigger();
  EXPECT_EQ(2, FetchingCovers());

  AddCoverProvider();
  EXPECT_TRUE(CanFetchFromContextMenu());
  ClickAbort();
  EXPECT_TRUE(CanFetchFromContextMenu());
  StartExport();
  EXPECT_FALSE(CanFetchFromContextMenu());

}

// Regression test: saving the cover to disk was enabled with several albums selected, but did nothing, since it only saves the cover of a single album.
TEST_F(AlbumCoverManagerTest, SaveCoverToFileIsOnlyEnabledForSingleAlbum) {

  AlbumItem *album_item1 = AddAlbum();
  AlbumItem *album_item2 = AddAlbum();
  AlbumItem *no_cover_album_item = AddAlbum();
  for (AlbumItem *album_item : {album_item1, album_item2}) {
    album_item->setData(kRoleArtManual, QUrl::fromLocalFile(u"/covers/manual.jpg"_s));
  }

  album_item1->setSelected(true);
  EXPECT_TRUE(CanSaveCoverToFileFromContextMenu());
  EXPECT_TRUE(CanShowCoverFromContextMenu());

  album_item2->setSelected(true);
  EXPECT_FALSE(CanSaveCoverToFileFromContextMenu());
  EXPECT_FALSE(CanShowCoverFromContextMenu());

  album_item1->setSelected(false);
  album_item2->setSelected(false);
  no_cover_album_item->setSelected(true);
  EXPECT_FALSE(CanSaveCoverToFileFromContextMenu());

}

// Regression test: the thumbnail of a cover which was removed while it was loading was shown when it was loaded, and the album was handled as an album with a cover.
TEST_F(AlbumCoverManagerTest, ThumbnailLoadedAfterRemovingCoverIsIgnored) {

  AlbumItem *unset_album_item = AddAlbum();
  AlbumItem *clear_album_item = AddAlbum();
  AlbumItem *deleted_album_item = AddAlbum();
  // Deleting the cover needs the album artist and album.
  SetAlbum(deleted_album_item, u"Album"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/song.flac"_s));
  quint64 id = 0;
  for (AlbumItem *album_item : {unset_album_item, clear_album_item, deleted_album_item}) {
    album_item->setData(kRoleArtManual, QUrl::fromLocalFile(u"/covers/manual.jpg"_s));
    StartThumbnailLoad(++id, album_item);
  }

  SetContextMenuItems(QList<QListWidgetItem*>() << unset_album_item);
  UnsetCover();
  SetContextMenuItems(QList<QListWidgetItem*>() << clear_album_item);
  ClearCover();
  SetContextMenuItems(QList<QListWidgetItem*>() << deleted_album_item);
  DeleteCover();
  EXPECT_EQ(0, RunningThumbnailLoads());

  for (quint64 loaded_id = 1; loaded_id <= id; ++loaded_id) {
    ThumbnailLoaded(loaded_id);
  }
  EXPECT_FALSE(ItemHasCover(unset_album_item));
  EXPECT_FALSE(ItemHasCover(clear_album_item));
  EXPECT_FALSE(ItemHasCover(deleted_album_item));

}

// Regression test: removing a cover while its thumbnail was loading didn't update the albums shown and the number of albums without covers, since the thumbnail load which updated them was canceled.
TEST_F(AlbumCoverManagerTest, RemovingCoverWhileThumbnailIsLoadingUpdatesFilter) {

  AlbumItem *unset_album_item = AddAlbum();
  AlbumItem *clear_album_item = AddAlbum();
  AlbumItem *deleted_album_item = AddAlbum();
  // Deleting the cover needs the album artist and album.
  SetAlbum(deleted_album_item, u"Album"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/song.flac"_s));
  quint64 id = 0;
  for (AlbumItem *album_item : {unset_album_item, clear_album_item, deleted_album_item}) {
    album_item->setData(kRoleArtManual, QUrl::fromLocalFile(u"/covers/manual.jpg"_s));
    StartThumbnailLoad(++id, album_item);
  }
  ShowAlbumsWithCovers();
  UpdateFilter();
  EXPECT_EQ(u"0"_s, AlbumsWithoutCover());

  SetContextMenuItems(QList<QListWidgetItem*>() << unset_album_item);
  UnsetCover();
  EXPECT_TRUE(unset_album_item->isHidden());
  EXPECT_FALSE(clear_album_item->isHidden());

  SetContextMenuItems(QList<QListWidgetItem*>() << clear_album_item);
  ClearCover();
  EXPECT_TRUE(clear_album_item->isHidden());
  EXPECT_FALSE(deleted_album_item->isHidden());

  SetContextMenuItems(QList<QListWidgetItem*>() << deleted_album_item);
  DeleteCover();
  EXPECT_TRUE(deleted_album_item->isHidden());

}

// The number of albums without covers is updated when all albums are shown.
TEST_F(AlbumCoverManagerTest, RemovingCoverWhileThumbnailIsLoadingUpdatesAlbumsWithoutCover) {

  AlbumItem *album_item = AddAlbum();
  album_item->setData(kRoleArtManual, QUrl::fromLocalFile(u"/covers/manual.jpg"_s));
  StartThumbnailLoad(1, album_item);
  UpdateFilter();
  EXPECT_EQ(u"0"_s, AlbumsWithoutCover());

  SetContextMenuItems(QList<QListWidgetItem*>() << album_item);
  UnsetCover();
  EXPECT_EQ(u"1"_s, AlbumsWithoutCover());

}

// Regression test: embedding a cover in one copy of an album also marked the songs of the copy in another file type as having an embedded cover, the cover manager lists the copies as separate albums.
TEST_F(AlbumCoverManagerTest, EmbeddedCoverOnlyUpdatesSongsOfTheAlbumFiles) {

  collection_backend_->AddDirectory(u"/tmp"_s);
  SongList songs;
  int i = 0;
  for (const QString &extension : {u"flac"_s, u"mp3"_s}) {
    for (const QString &artist : {u"Artist 1"_s, u"Artist 2"_s}) {
      Song song(Song::Source::Collection);
      song.set_directory_id(1);
      song.set_mtime(1);
      song.set_ctime(1);
      song.set_filesize(1);
      song.set_title(QStringLiteral("Title %1").arg(++i));
      song.set_artist(artist);
      song.set_album(u"Album"_s);
      song.set_compilation(true);
      song.set_url(QUrl::fromLocalFile(QStringLiteral("/tmp/%1.%2").arg(i).arg(extension)));
      songs << song;
    }
  }
  // A third FLAC song, saving the cover to this file fails.
  Song failed_song = songs[0];
  failed_song.set_title(u"Title 5"_s);
  failed_song.set_artist(u"Artist 3"_s);
  failed_song.set_url(QUrl::fromLocalFile(u"/tmp/5.flac"_s));
  songs << failed_song;
  collection_backend_->AddOrUpdateSongs(songs);

  // The FLAC copy of the compilation, as it's listed in the cover manager.
  AlbumItem *flac_album_item = AddAlbum();
  flac_album_item->setData(kRoleAlbum, u"Album"_s);
  flac_album_item->urls = QList<QUrl>() << songs[0].url() << songs[1].url() << songs[4].url();

  // All the saves are started before any of them finish, like when saving the cover, and the failed save finishes between the successful ones.
  QSignalSpy changed_spy(&*collection_backend_, &CollectionBackend::SongsChanged);
  const quint64 id = StartEmbeddedCoverSave(flac_album_item);
  FinishEmbeddedCoverSave(id, songs[0].url(), true);
  FinishEmbeddedCoverSave(id, songs[4].url(), false);
  FinishEmbeddedCoverSave(id, songs[1].url(), true);
  ASSERT_TRUE(changed_spy.wait(5000));

  // One update for the files the cover was saved to.
  ASSERT_EQ(1, changed_spy.count());
  QStringList changed_titles;
  const SongList changed_songs = changed_spy.first().first().value<SongList>();
  for (const Song &song : changed_songs) {
    changed_titles << song.title();
  }
  changed_titles.sort();
  EXPECT_EQ(QStringList() << u"Title 1"_s << u"Title 2"_s, changed_titles);

  EXPECT_TRUE(collection_backend_->GetSongById(1).art_embedded());
  EXPECT_TRUE(collection_backend_->GetSongById(2).art_embedded());
  EXPECT_FALSE(collection_backend_->GetSongById(3).art_embedded());
  EXPECT_FALSE(collection_backend_->GetSongById(4).art_embedded());
  EXPECT_FALSE(collection_backend_->GetSongById(5).art_embedded());

}

// Regression test: selecting another artist cleared the covers being saved, so when they were saved, the collection wasn't updated, and the files had an embedded cover which wasn't used.
TEST_F(AlbumCoverManagerTest, EmbeddedCoverSavedAfterArtistChangedUpdatesCollection) {

  collection_backend_->AddDirectory(u"/tmp"_s);
  SongList songs;
  for (int i = 1; i <= 2; ++i) {
    Song song(Song::Source::Collection);
    song.set_directory_id(1);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    song.set_title(QStringLiteral("Title %1").arg(i));
    song.set_artist(u"Artist"_s);
    song.set_album(u"Album"_s);
    song.set_url(QUrl::fromLocalFile(QStringLiteral("/tmp/%1.flac").arg(i)));
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);

  AlbumItem *album_item = AddAlbum();
  album_item->setData(kRoleAlbum, u"Album"_s);
  album_item->urls = QList<QUrl>() << songs[0].url() << songs[1].url();

  QSignalSpy changed_spy(&*collection_backend_, &CollectionBackend::SongsChanged);
  const quint64 id = StartEmbeddedCoverSave(album_item);
  FinishEmbeddedCoverSave(id, songs[0].url(), true);

  // Another artist is selected, which deletes the album item, while the cover is still saved to the second file.
  ClearAlbums();
  FinishEmbeddedCoverSave(id, songs[1].url(), true);
  ASSERT_TRUE(changed_spy.wait(5000));

  EXPECT_TRUE(collection_backend_->GetSongById(1).art_embedded());
  EXPECT_TRUE(collection_backend_->GetSongById(2).art_embedded());

}

// When the cover couldn't be saved to any of the files, the songs are not marked as having an embedded cover.
TEST_F(AlbumCoverManagerTest, EmbeddedCoverNotSavedToAnyFileDoesNotUpdateCollection) {

  collection_backend_->AddDirectory(u"/tmp"_s);
  Song song(Song::Source::Collection);
  song.set_directory_id(1);
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  song.set_title(u"Title"_s);
  song.set_artist(u"Artist"_s);
  song.set_album(u"Album"_s);
  song.set_url(QUrl::fromLocalFile(u"/tmp/1.flac"_s));
  collection_backend_->AddOrUpdateSongs(SongList() << song);

  AlbumItem *album_item = AddAlbum();
  album_item->setData(kRoleAlbum, u"Album"_s);
  album_item->urls = QList<QUrl>() << song.url();

  QSignalSpy changed_spy(&*collection_backend_, &CollectionBackend::SongsChanged);
  FinishEmbeddedCoverSave(StartEmbeddedCoverSave(album_item), song.url(), false);
  EXPECT_FALSE(changed_spy.wait(500));

  EXPECT_FALSE(collection_backend_->GetSongById(1).art_embedded());
  EXPECT_FALSE(album_item->data(kRoleArtEmbedded).toBool());
  EXPECT_FALSE(CoverIsBeingEmbedded(album_item));

}

// Regression test: covers were embedded in all the selected albums, also in file types which can't have embedded covers, so the cover was not saved for those albums.
TEST_F(AlbumCoverManagerTest, CoverIsSavedToFileForAlbumsWhichCantEmbedCovers) {

  TemporaryResource flac_file(u":/audio/strawberry.flac"_s);
  AlbumItem *flac_album_item = AddAlbum();
  SetAlbum(flac_album_item, u"FLAC Album"_s, Song::FileType::FLAC, QUrl::fromLocalFile(flac_file.fileName()));
  AlbumItem *ape_album_item = AddAlbum();
  SetAlbum(ape_album_item, u"APE Album"_s, Song::FileType::APE, QUrl::fromLocalFile(u"/music/song.ape"_s));
  AlbumItem *cue_album_item = AddAlbum();
  SetAlbum(cue_album_item, u"CUE Album"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/cue.flac"_s));
  cue_album_item->setData(kRoleCuePath, u"/music/cue.cue"_s);
  // The file of the CUE sheet already has an embedded cover, which can't be replaced.
  cue_album_item->setData(kRoleArtEmbedded, true);
  collection_backend_->AddDirectory(u"/music"_s);
  Song cue_song(Song::Source::Collection);
  cue_song.set_directory_id(1);
  cue_song.set_mtime(1);
  cue_song.set_ctime(1);
  cue_song.set_filesize(1);
  cue_song.set_title(u"Title"_s);
  cue_song.set_artist(u"Artist"_s);
  cue_song.set_album(u"CUE Album"_s);
  cue_song.set_url(QUrl::fromLocalFile(u"/music/cue.flac"_s));
  cue_song.set_cue_path(u"/music/cue.cue"_s);
  cue_song.set_art_embedded(true);
  collection_backend_->AddOrUpdateSongs(SongList() << cue_song);
  ASSERT_TRUE(collection_backend_->GetSongById(1).art_embedded());

  // The cover files are saved in the image cache, which is only redirected for the tests on Linux and BSD, keep them out of the users own cache on Windows and macOS.
  QStandardPaths::setTestModeEnabled(true);

  SetSaveEmbeddedCover();
  SetContextMenuItems(QList<QListWidgetItem*>() << flac_album_item << ape_album_item << cue_album_item);
  const AlbumCoverImageResult result = JpegCover();
  ASSERT_FALSE(result.image_data.isEmpty());
  QSignalSpy changed_spy(&*collection_backend_, &CollectionBackend::SongsChanged);
  SaveImageToAlbums(result);

  // The cover is embedded in the FLAC album.
  EXPECT_TRUE(CoverIsBeingEmbedded(flac_album_item));
  ASSERT_TRUE(QTest::qWaitFor([this, flac_album_item]() { return !CoverIsBeingEmbedded(flac_album_item); }, 10000));
  EXPECT_TRUE(flac_album_item->data(kRoleArtEmbedded).toBool());
  EXPECT_TRUE(flac_album_item->data(kRoleArtManual).toUrl().isEmpty());
  QByteArray embedded_cover_data;
  ASSERT_TRUE(tagger_client_->LoadCoverDataBlocking(flac_file.fileName(), embedded_cover_data).success());
  EXPECT_EQ(result.image_data, embedded_cover_data);

  // The embedded cover of the CUE sheet album is no longer used, so the new cover file is shown instead of it, the file is not changed.
  const QUrl cue_cover_url = cue_album_item->data(kRoleArtManual).toUrl();
  EXPECT_FALSE(cue_album_item->data(kRoleArtEmbedded).toBool());
  // The songs read from the collection get a cover file in the image cache as manual cover, also before the collection is updated, so wait for the updates, the embedded cover and the manual cover of the CUE sheet album.
  ASSERT_TRUE(QTest::qWaitFor([&changed_spy]() { return changed_spy.count() >= 2; }, 10000));
  EXPECT_EQ(cue_cover_url, collection_backend_->GetSongById(1).art_manual());
  EXPECT_FALSE(collection_backend_->GetSongById(1).art_embedded());

  // The APE album and the CUE sheet album get a cover file instead.
  for (AlbumItem *album_item : {ape_album_item, cue_album_item}) {
    EXPECT_FALSE(CoverIsBeingEmbedded(album_item));
    const QUrl cover_url = album_item->data(kRoleArtManual).toUrl();
    ASSERT_TRUE(cover_url.isLocalFile()) << cover_url.toString().toStdString();
    EXPECT_TRUE(QFileInfo::exists(cover_url.toLocalFile())) << cover_url.toLocalFile().toStdString();
    EXPECT_TRUE(QFile::remove(cover_url.toLocalFile()));
  }

}

// Regression test: when the cover was saved to a file for an album which can't have embedded covers, the embedded cover was no longer used for all the songs with the same album artist and album, also for a copy of the album in another file type, which is listed as another album.
TEST_F(AlbumCoverManagerTest, CoverFileForAlbumOnlyChangesTheFilesOfTheAlbum) {

  // A CUE sheet album and an MP3 copy of it, with the same tags, both files have embedded covers.
  TemporaryResource mp3_file(u":/audio/strawberry.mp3"_s);
  collection_backend_->AddDirectory(u"/music"_s);
  Song cue_song(Song::Source::Collection);
  cue_song.set_directory_id(1);
  cue_song.set_mtime(1);
  cue_song.set_ctime(1);
  cue_song.set_filesize(1);
  cue_song.set_title(u"Title"_s);
  cue_song.set_artist(u"Artist"_s);
  cue_song.set_album(u"Album"_s);
  cue_song.set_url(QUrl::fromLocalFile(u"/music/cue.flac"_s));
  cue_song.set_cue_path(u"/music/cue.cue"_s);
  cue_song.set_art_embedded(true);
  Song mp3_song = cue_song;
  mp3_song.set_url(QUrl::fromLocalFile(mp3_file.fileName()));
  mp3_song.set_cue_path(QString());
  collection_backend_->AddOrUpdateSongs(SongList() << cue_song << mp3_song);
  ASSERT_TRUE(collection_backend_->GetSongById(1).art_embedded());
  ASSERT_TRUE(collection_backend_->GetSongById(2).art_embedded());

  AlbumItem *cue_album_item = AddAlbum();
  SetAlbum(cue_album_item, u"Album"_s, Song::FileType::FLAC, cue_song.url());
  cue_album_item->setData(kRoleCuePath, cue_song.cue_path());
  cue_album_item->setData(kRoleArtEmbedded, true);
  AlbumItem *mp3_album_item = AddAlbum();
  SetAlbum(mp3_album_item, u"Album"_s, Song::FileType::MPEG, mp3_song.url());
  mp3_album_item->setData(kRoleArtEmbedded, true);

  // The cover files are saved in the image cache, which is only redirected for the tests on Linux and BSD, keep them out of the users own cache on Windows and macOS.
  QStandardPaths::setTestModeEnabled(true);
  SetSaveEmbeddedCover();
  const AlbumCoverImageResult result = JpegCover();
  ASSERT_FALSE(result.image_data.isEmpty());

  // Only the CUE sheet album is selected, the embedded cover of the MP3 copy is still used.
  SetContextMenuItems(QList<QListWidgetItem*>() << cue_album_item);
  QSignalSpy changed_spy(&*collection_backend_, &CollectionBackend::SongsChanged);
  SaveImageToAlbums(result);
  const QUrl cover_url = cue_album_item->data(kRoleArtManual).toUrl();
  ASSERT_TRUE(cover_url.isLocalFile()) << cover_url.toString().toStdString();
  // The songs read from the collection get a cover file in the image cache as manual cover, also before the collection is updated, so wait for the updates, the embedded cover and the manual cover.
  ASSERT_TRUE(QTest::qWaitFor([&changed_spy]() { return changed_spy.count() >= 2; }, 10000));
  EXPECT_EQ(cover_url, collection_backend_->GetSongById(1).art_manual());
  EXPECT_FALSE(collection_backend_->GetSongById(1).art_embedded());
  EXPECT_TRUE(collection_backend_->GetSongById(2).art_embedded());
  EXPECT_TRUE(mp3_album_item->data(kRoleArtEmbedded).toBool());

  // Both albums are selected, the cover is embedded in the MP3 copy, and the CUE sheet album keeps using the cover file.
  SetContextMenuItems(QList<QListWidgetItem*>() << mp3_album_item << cue_album_item);
  SaveImageToAlbums(result);
  ASSERT_TRUE(QTest::qWaitFor([this, mp3_album_item]() { return !CoverIsBeingEmbedded(mp3_album_item); }, 10000));
  QByteArray embedded_cover_data;
  ASSERT_TRUE(tagger_client_->LoadCoverDataBlocking(mp3_file.fileName(), embedded_cover_data).success());
  EXPECT_EQ(result.image_data, embedded_cover_data);
  ASSERT_TRUE(QTest::qWaitFor([this]() { return collection_backend_->GetSongById(2).art_embedded(); }, 10000));
  // The collection is updated asynchronously, give it time to apply a wrong update.
  QTest::qWait(500);
  EXPECT_FALSE(collection_backend_->GetSongById(1).art_embedded());
  EXPECT_FALSE(cue_album_item->data(kRoleArtEmbedded).toBool());

  EXPECT_TRUE(QFile::remove(cover_url.toLocalFile()));

}

// Regression test: when a cover was fetched for an album which can't have embedded covers, the old embedded cover was still used, and shown instead of the fetched cover.
TEST_F(AlbumCoverManagerTest, FetchedCoverIsUsedInsteadOfEmbeddedCover) {

  collection_backend_->AddDirectory(u"/music"_s);
  Song song(Song::Source::Collection);
  song.set_directory_id(1);
  song.set_mtime(1);
  song.set_ctime(1);
  song.set_filesize(1);
  song.set_title(u"Title"_s);
  song.set_artist(u"Artist"_s);
  song.set_album(u"Album"_s);
  song.set_url(QUrl::fromLocalFile(u"/music/cue.flac"_s));
  song.set_cue_path(u"/music/cue.cue"_s);
  song.set_art_embedded(true);
  collection_backend_->AddOrUpdateSongs(SongList() << song);
  ASSERT_TRUE(collection_backend_->GetSongById(1).art_embedded());

  AlbumItem *cue_album_item = AddAlbum();
  SetAlbum(cue_album_item, u"Album"_s, Song::FileType::FLAC, song.url());
  cue_album_item->setData(kRoleCuePath, song.cue_path());
  cue_album_item->setData(kRoleArtEmbedded, true);

  // The cover files are saved in the image cache, which is only redirected for the tests on Linux and BSD, keep them out of the users own cache on Windows and macOS.
  QStandardPaths::setTestModeEnabled(true);
  const AlbumCoverImageResult result = JpegCover();
  ASSERT_FALSE(result.image_data.isEmpty());

  // Covers are not embedded, so the embedded cover is still used, like when choosing a cover.
  SetContextMenuItems(QList<QListWidgetItem*>() << cue_album_item);
  FetchSingleCover();
  FinishFetchingCover(result);
  EXPECT_TRUE(cue_album_item->data(kRoleArtEmbedded).toBool());

  // Covers are embedded, but not for a CUE sheet album.
  SetSaveEmbeddedCover();
  FetchSingleCover();
  FinishFetchingCover(result);
  EXPECT_FALSE(CoverIsBeingEmbedded(cue_album_item));
  EXPECT_FALSE(cue_album_item->data(kRoleArtEmbedded).toBool());
  const QUrl cover_url = cue_album_item->data(kRoleArtManual).toUrl();
  ASSERT_TRUE(cover_url.isLocalFile()) << cover_url.toString().toStdString();
  EXPECT_TRUE(QTest::qWaitFor([this]() { return !collection_backend_->GetSongById(1).art_embedded(); }, 10000));
  EXPECT_EQ(cover_url, collection_backend_->GetSongById(1).art_manual());

  EXPECT_TRUE(QFile::remove(cover_url.toLocalFile()));

}

// Regression test: the embedded cover was only no longer used when the first file of the album had an embedded cover, the album only has the state of its first file, so the embedded cover of another file of the album was still shown instead of the new cover file.
TEST_F(AlbumCoverManagerTest, CoverFileForAlbumIsUsedForAllFilesOfTheAlbum) {

  // An APE album where only the second file has an embedded cover.
  collection_backend_->AddDirectory(u"/music"_s);
  SongList songs;
  for (int i = 1; i <= 2; ++i) {
    Song song(Song::Source::Collection);
    song.set_directory_id(1);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    song.set_title(QStringLiteral("Title %1").arg(i));
    song.set_artist(u"Artist"_s);
    song.set_album(u"Album"_s);
    song.set_url(QUrl::fromLocalFile(QStringLiteral("/music/%1.ape").arg(i)));
    song.set_art_embedded(i == 2);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);
  ASSERT_FALSE(collection_backend_->GetSongById(1).art_embedded());
  ASSERT_TRUE(collection_backend_->GetSongById(2).art_embedded());

  // The album item has the state of the first file, like the albums listed by CollectionBackend::GetAlbums().
  AlbumItem *ape_album_item = AddAlbum();
  SetAlbum(ape_album_item, u"Album"_s, Song::FileType::APE, songs[0].url());
  ape_album_item->urls << songs[1].url();
  ape_album_item->setData(kRoleArtEmbedded, false);

  // The cover files are saved in the image cache, which is only redirected for the tests on Linux and BSD, keep them out of the users own cache on Windows and macOS.
  QStandardPaths::setTestModeEnabled(true);
  SetSaveEmbeddedCover();
  const AlbumCoverImageResult result = JpegCover();
  ASSERT_FALSE(result.image_data.isEmpty());

  SetContextMenuItems(QList<QListWidgetItem*>() << ape_album_item);
  QSignalSpy changed_spy(&*collection_backend_, &CollectionBackend::SongsChanged);
  SaveImageToAlbums(result);
  const QUrl cover_url = ape_album_item->data(kRoleArtManual).toUrl();
  ASSERT_TRUE(cover_url.isLocalFile()) << cover_url.toString().toStdString();
  // The songs read from the collection get a cover file in the image cache as manual cover, also before the collection is updated, so wait for the updates, the embedded cover and the manual cover.
  ASSERT_TRUE(QTest::qWaitFor([&changed_spy]() { return changed_spy.count() >= 2; }, 10000));

  // The cover file is used for both files, the embedded cover of the second file is no longer used.
  for (const int id : {1, 2}) {
    EXPECT_EQ(cover_url, collection_backend_->GetSongById(id).art_manual());
    EXPECT_FALSE(collection_backend_->GetSongById(id).art_embedded());
  }

  EXPECT_TRUE(QFile::remove(cover_url.toLocalFile()));

}

// Regression test: deleting the cover deleted the user's own image in the album directory without asking.
TEST_F(AlbumCoverManagerTest, DeleteCoverAsksBeforeDeletingCoverOutsideCache) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString cover_filename = temp_dir.filePath(u"cover.jpg"_s);
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(Qt::red);
  ASSERT_TRUE(image.save(cover_filename, "JPG"));

  AlbumItem *album_item1 = AddAlbum();
  AlbumItem *album_item2 = AddAlbum();
  SetAlbum(album_item1, u"Album 1"_s, Song::FileType::FLAC, QUrl::fromLocalFile(temp_dir.filePath(u"song1.flac"_s)));
  SetAlbum(album_item2, u"Album 2"_s, Song::FileType::FLAC, QUrl::fromLocalFile(temp_dir.filePath(u"song2.flac"_s)));
  for (AlbumItem *album_item : {album_item1, album_item2}) {
    album_item->setData(kRoleArtAutomatic, QUrl::fromLocalFile(cover_filename));
  }
  SetContextMenuItems(QList<QListWidgetItem*>() << album_item1 << album_item2);

  // The albums keep the cover when canceling, the file is asked about once for both albums.
  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Cancel);
    DeleteCover();
    EXPECT_EQ(1, answer.shown());
    EXPECT_EQ(QStringList() << cover_filename, answer.files());
  }
  EXPECT_TRUE(QFile::exists(cover_filename));
  EXPECT_TRUE(ItemHasCover(album_item1));
  EXPECT_TRUE(ItemHasCover(album_item2));

  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes);
    DeleteCover();
    EXPECT_EQ(1, answer.shown());
  }
  EXPECT_FALSE(QFile::exists(cover_filename));
  EXPECT_FALSE(ItemHasCover(album_item1));
  EXPECT_FALSE(ItemHasCover(album_item2));

}

// Regression test: deleting the cover of an album also removed the embedded cover of the album in another file type, which is listed as another album.
// The cover file used by both albums is deleted for both, but the other album keeps its own cover file and embedded cover.
TEST_F(AlbumCoverManagerTest, DeleteCoverKeepsEmbeddedCoverInOtherFileType) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QByteArray image_data = JpegCover().image_data;
  ASSERT_FALSE(image_data.isEmpty());
  const QString shared_cover_filename = temp_dir.filePath(u"shared.jpg"_s);
  const QString mp3_cover_filename = temp_dir.filePath(u"mp3.jpg"_s);
  for (const QString &filename : {shared_cover_filename, mp3_cover_filename}) {
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(image_data.size(), file.write(image_data));
  }

  collection_backend_->AddDirectory(temp_dir.path());
  SongList songs;
  // Two FLAC files and one MP3 file.
  for (const QString &name : {u"1.flac"_s, u"2.flac"_s, u"1.mp3"_s}) {
    const bool flac = name.endsWith(u"flac"_s);
    const QString filename = temp_dir.filePath(name);
    ASSERT_TRUE(QFile::copy(flac ? u":/audio/strawberry.flac"_s : u":/audio/strawberry.mp3"_s, filename));
    ASSERT_TRUE(QFile::setPermissions(filename, QFile::ReadOwner | QFile::WriteOwner));
    ASSERT_TRUE(tagger_client_->SaveCoverBlocking(filename, SaveTagCoverData(image_data, u"image/jpeg"_s)).success());
    Song song(Song::Source::Collection);
    song.Init(name, u"Artist"_s, u"Album"_s, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(filename));
    song.set_directory_id(1);
    song.set_filetype(flac ? Song::FileType::FLAC : Song::FileType::MPEG);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    song.set_art_embedded(true);
    song.set_art_automatic(QUrl::fromLocalFile(shared_cover_filename));
    if (!flac) song.set_art_manual(QUrl::fromLocalFile(mp3_cover_filename));
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);

  ShowAllArtists();
  QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
  ASSERT_EQ(2, albums->count());
  AlbumItem *flac_album_item = static_cast<AlbumItem*>(albums->item(0));
  AlbumItem *mp3_album_item = static_cast<AlbumItem*>(albums->item(1));
  if (flac_album_item->urls.count() != 2) std::swap(flac_album_item, mp3_album_item);

  SetContextMenuItems(QList<QListWidgetItem*>() << flac_album_item);
  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes);
    DeleteCover();
    EXPECT_EQ(QStringList() << shared_cover_filename, answer.files());
  }

  const auto has_embedded_cover = [this](const Song &song) {
    QByteArray embedded_cover_data;
    return tagger_client_->LoadCoverDataBlocking(song.url().toLocalFile(), embedded_cover_data).success() && !embedded_cover_data.isEmpty();
  };
  EXPECT_TRUE(QTest::qWaitFor([&songs, &has_embedded_cover]() { return !has_embedded_cover(songs.at(0)) && !has_embedded_cover(songs.at(1)); }, 10000));
  QTest::qWait(200);
  EXPECT_TRUE(has_embedded_cover(songs.at(2)));
  EXPECT_FALSE(QFile::exists(shared_cover_filename));
  EXPECT_TRUE(QFile::exists(mp3_cover_filename));

  for (const int id : {1, 2}) {
    const Song song = collection_backend_->GetSongById(id);
    EXPECT_FALSE(song.art_embedded());
    EXPECT_TRUE(song.art_automatic().isEmpty());
  }
  const Song mp3_song = collection_backend_->GetSongById(3);
  EXPECT_TRUE(mp3_song.art_embedded());
  EXPECT_TRUE(mp3_song.art_automatic().isEmpty());
  EXPECT_EQ(QUrl::fromLocalFile(mp3_cover_filename), mp3_song.art_manual());

  EXPECT_FALSE(ItemHasCover(flac_album_item));
  EXPECT_TRUE(ItemHasCover(mp3_album_item));
  EXPECT_TRUE(mp3_album_item->data(kRoleArtEmbedded).toBool());
  EXPECT_TRUE(mp3_album_item->data(kRoleArtAutomatic).toUrl().isEmpty());
  EXPECT_EQ(QUrl::fromLocalFile(mp3_cover_filename), mp3_album_item->data(kRoleArtManual).toUrl());

}

// Regression test: the cover is changed for the whole album in the collection, but the album in another file type, which is listed as another album, still showed its old cover.
TEST_F(AlbumCoverManagerTest, ChangedCoverIsShownForOtherFileType) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  collection_backend_->AddDirectory(temp_dir.path());
  const QUrl old_cover_url = QUrl::fromLocalFile(temp_dir.filePath(u"old.jpg"_s));

  // The other disc and the other album keep their cover.
  struct TestSong {
    QString name;
    QString album;
    int disc;
  };
  const QList<TestSong> test_songs = QList<TestSong>() << TestSong{u"1.flac"_s, u"Album"_s, 1} << TestSong{u"1.mp3"_s, u"Album"_s, 1} << TestSong{u"2.mp3"_s, u"Album"_s, 2} << TestSong{u"3.mp3"_s, u"Another Album"_s, 1};
  SongList songs;
  for (const TestSong &test_song : test_songs) {
    Song song(Song::Source::Collection);
    song.Init(test_song.name, u"Artist"_s, test_song.album, 1'000'000'000LL);
    song.set_disc(test_song.disc);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(test_song.name)));
    song.set_directory_id(1);
    song.set_filetype(test_song.name.endsWith(u"flac"_s) ? Song::FileType::FLAC : Song::FileType::MPEG);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    song.set_art_automatic(old_cover_url);
    song.set_art_manual(old_cover_url);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);

  // The albums are listed twice, only the albums listed last are updated.
  ShowAllArtists();
  ShowAllArtists();
  QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
  ASSERT_EQ(songs.count(), albums->count());
  QList<AlbumItem*> album_items;
  for (const Song &song : std::as_const(songs)) {
    for (int i = 0; i < albums->count(); ++i) {
      AlbumItem *album_item = static_cast<AlbumItem*>(albums->item(i));
      if (album_item->urls.constFirst() == song.url()) album_items << album_item;
    }
  }
  ASSERT_EQ(songs.count(), album_items.count());
  SetContextMenuItems(QList<QListWidgetItem*>() << album_items.first());

  for (const QString &action : {u"unset"_s, u"clear"_s, u"new"_s}) {
    SCOPED_TRACE(action.toStdString());
    if (action == u"unset"_s) {
      UnsetCover();
    }
    else if (action == u"new"_s) {
      SaveImageToAlbums(JpegCover());
    }
    else {
      ClearCover();
    }
    // The collection is updated from the event loop.
    QTest::qWait(100);
    for (qsizetype i = 0; i < songs.count(); ++i) {
      SCOPED_TRACE(test_songs.at(i).name.toStdString());
      const Song song = collection_backend_->GetSongsByUrl(songs.at(i).url()).value(0);
      ASSERT_TRUE(song.is_valid());
      const AlbumItem *album_item = album_items.at(i);
      EXPECT_EQ(song.art_automatic(), album_item->data(kRoleArtAutomatic).toUrl());
      EXPECT_EQ(song.art_manual(), album_item->data(kRoleArtManual).toUrl());
      EXPECT_EQ(song.art_unset(), album_item->data(kRoleArtUnset).toBool());
      if (i < 2) {
        EXPECT_EQ(action == u"unset"_s, song.art_unset());
        EXPECT_EQ(action == u"new"_s, !song.art_manual().isEmpty());
        EXPECT_EQ(action == u"new"_s, ItemHasCover(album_item));
      }
      else {
        EXPECT_EQ(old_cover_url, song.art_manual());
      }
    }
  }

  // The new cover is saved to the cache, which is also used by the other tests.
  QFile::remove(album_items.first()->data(kRoleArtManual).toUrl().toLocalFile());

}

// Regression test: compilations are listed without an album artist, and searching for a cover and deleting the cover did nothing for them.
TEST_F(AlbumCoverManagerTest, SearchAndDeleteCoverOfCompilation) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(Qt::red);
  const QString compilation_cover_filename = temp_dir.filePath(u"compilation.jpg"_s);
  const QString album_cover_filename = temp_dir.filePath(u"album.jpg"_s);
  ASSERT_TRUE(image.save(compilation_cover_filename, "JPG"));
  ASSERT_TRUE(image.save(album_cover_filename, "JPG"));

  // A compilation with two artists, and an album with the same name by one of the artists.
  collection_backend_->AddDirectory(temp_dir.path());
  SongList songs;
  for (int i = 1; i <= 3; ++i) {
    Song song(Song::Source::Collection);
    song.set_directory_id(1);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    song.set_title(QStringLiteral("Title %1").arg(i));
    song.set_artist(i == 2 ? u"Artist 2"_s : u"Artist 1"_s);
    song.set_album(u"Album"_s);
    song.set_compilation(i <= 2);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(QStringLiteral("%1.flac").arg(i))));
    song.set_art_automatic(QUrl::fromLocalFile(i <= 2 ? compilation_cover_filename : album_cover_filename));
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);

  ShowAllArtists();
  QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
  ASSERT_EQ(2, albums->count());
  AlbumItem *compilation_album_item = nullptr;
  for (int i = 0; i < albums->count(); ++i) {
    AlbumItem *album_item = static_cast<AlbumItem*>(albums->item(i));
    if (album_item->urls.count() == 2) compilation_album_item = album_item;
  }
  ASSERT_NE(nullptr, compilation_album_item);
  SetContextMenuItems(QList<QListWidgetItem*>() << compilation_album_item);

  EXPECT_TRUE(SearchForCover());

  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes);
    DeleteCover();
    EXPECT_EQ(1, answer.shown());
    EXPECT_EQ(QStringList() << compilation_cover_filename, answer.files());
  }
  EXPECT_FALSE(QFile::exists(compilation_cover_filename));
  EXPECT_FALSE(ItemHasCover(compilation_album_item));
  EXPECT_TRUE(QTest::qWaitFor([this]() { return collection_backend_->GetSongById(1).art_automatic().isEmpty() && collection_backend_->GetSongById(2).art_automatic().isEmpty(); }, 10000));

  // The album by the artist keeps its cover.
  EXPECT_TRUE(QFile::exists(album_cover_filename));
  EXPECT_EQ(QUrl::fromLocalFile(album_cover_filename), collection_backend_->GetSongById(3).art_automatic());

}

// Regression test: a fetched cover could be saved while the user was asked, and then the new cover file was deleted, which the user wasn't asked about.
// When a cover changed while the user was asked, the user is asked again about the new covers.
// Skipping only the changed albums is not enough, an album can change to the cover of another album, which was deleted with that album.
TEST_F(AlbumCoverManagerTest, DeleteCoverAsksAgainWhenCoverChangedWhileAsking) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(Qt::red);

  constexpr int kAlbums = 5;
  QList<AlbumItem*> album_items;
  QStringList cover_filenames;
  for (int i = 0; i < kAlbums; ++i) {
    const QString cover_filename = temp_dir.filePath(QStringLiteral("%1.jpg").arg(i));
    ASSERT_TRUE(image.save(cover_filename, "JPG"));
    AlbumItem *album_item = AddAlbum();
    SetAlbum(album_item, QStringLiteral("Album %1").arg(i), Song::FileType::FLAC, QUrl::fromLocalFile(temp_dir.filePath(QStringLiteral("%1.flac").arg(i))));
    album_item->setData(kRoleArtAutomatic, QUrl::fromLocalFile(cover_filename));
    album_items << album_item;
    cover_filenames << cover_filename;
  }
  SetContextMenuItems(QList<QListWidgetItem*>(album_items.begin(), album_items.end()));

  // Each album but the last changes one part of the cover, the second album changes to the cover file of the last album.
  const QString new_cover_filename = temp_dir.filePath(u"new.jpg"_s);
  ASSERT_TRUE(image.save(new_cover_filename, "JPG"));
  const auto change_covers = [&album_items, &cover_filenames, &new_cover_filename]() {
    album_items.at(0)->setData(kRoleArtEmbedded, true);
    album_items.at(1)->setData(kRoleArtAutomatic, QUrl::fromLocalFile(cover_filenames.last()));
    album_items.at(2)->setData(kRoleArtManual, QUrl::fromLocalFile(new_cover_filename));
    album_items.at(3)->setData(kRoleArtUnset, true);
  };

  {
    DeleteConfirmationAnswer answer(QList<QDialogButtonBox::StandardButton>() << QDialogButtonBox::Yes << QDialogButtonBox::Cancel, change_covers);
    DeleteCover();
    EXPECT_EQ(2, answer.shown());
    // The second time the files of the changed covers are listed.
    const QStringList second_files = answer.files().mid(cover_filenames.count());
    EXPECT_FALSE(second_files.contains(cover_filenames.at(1)));
    EXPECT_TRUE(second_files.contains(new_cover_filename));
  }

  EXPECT_TRUE(QFile::exists(new_cover_filename));
  for (int i = 0; i < kAlbums; ++i) {
    SCOPED_TRACE(i);
    EXPECT_TRUE(QFile::exists(cover_filenames.at(i)));
    EXPECT_FALSE(album_items.at(i)->data(kRoleArtAutomatic).toUrl().isEmpty());
  }

}

// Selecting another artist while the user is asked clears the albums, then nothing is deleted.
TEST_F(AlbumCoverManagerTest, DeleteCoverDoesNothingWhenAlbumsChangedWhileAsking) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString cover_filename = temp_dir.filePath(u"cover.jpg"_s);
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(Qt::red);
  ASSERT_TRUE(image.save(cover_filename, "JPG"));

  AlbumItem *album_item = AddAlbum();
  SetAlbum(album_item, u"Album"_s, Song::FileType::FLAC, QUrl::fromLocalFile(temp_dir.filePath(u"song.flac"_s)));
  album_item->setData(kRoleArtAutomatic, QUrl::fromLocalFile(cover_filename));
  SetContextMenuItems(QList<QListWidgetItem*>() << album_item);

  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes, [this]() { SetContextMenuItems(QList<QListWidgetItem*>()); });
    DeleteCover();
    EXPECT_EQ(1, answer.shown());
  }
  EXPECT_TRUE(QFile::exists(cover_filename));
  EXPECT_TRUE(ItemHasCover(album_item));

}

// Regression test: the cover manager is closed when quitting, which deleted the albums while the user was asked, which were used when the user answered.
TEST_F(AlbumCoverManagerTest, DeleteCoverDoesNothingWhenQuittingWhileAsking) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString cover_filename = temp_dir.filePath(u"cover.jpg"_s);
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(Qt::red);
  ASSERT_TRUE(image.save(cover_filename, "JPG"));

  // The first artist is selected when the window gets the focus, which loads the albums again, so the albums are added after that.
  cover_manager_->show();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&*cover_manager_));
  QCoreApplication::processEvents();

  AlbumItem *album_item = AddAlbum();
  SetAlbum(album_item, u"Album"_s, Song::FileType::FLAC, QUrl::fromLocalFile(temp_dir.filePath(u"song.flac"_s)));
  album_item->setData(kRoleArtAutomatic, QUrl::fromLocalFile(cover_filename));
  SetContextMenuItems(QList<QListWidgetItem*>() << album_item);

  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes, [this]() { cover_manager_->Exit(); });
    DeleteCover();
    EXPECT_EQ(1, answer.shown());
  }
  EXPECT_FALSE(cover_manager_->isVisible());
  EXPECT_TRUE(QFile::exists(cover_filename));

}

// Regression test: albums can share a cover file, when another cover file of one of the albums changed while the user was asked, that album kept the cover, but the shared file was deleted with the other album.
// None of the covers are deleted then.
TEST_F(AlbumCoverManagerTest, DeleteCoverKeepsSharedCoverFileWhenCoverFileChangedWhileAsking) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  QImage image(8, 8, QImage::Format_RGB32);
  image.fill(Qt::red);
  const QString shared_cover_filename = temp_dir.filePath(u"shared.jpg"_s);
  const QString changed_cover_filename = temp_dir.filePath(u"changed.jpg"_s);
  ASSERT_TRUE(image.save(shared_cover_filename, "JPG"));
  ASSERT_TRUE(image.save(changed_cover_filename, "JPG"));

  AlbumItem *changed_album_item = AddAlbum();
  AlbumItem *unchanged_album_item = AddAlbum();
  SetAlbum(changed_album_item, u"Album 1"_s, Song::FileType::FLAC, QUrl::fromLocalFile(temp_dir.filePath(u"song1.flac"_s)));
  SetAlbum(unchanged_album_item, u"Album 2"_s, Song::FileType::FLAC, QUrl::fromLocalFile(temp_dir.filePath(u"song2.flac"_s)));
  changed_album_item->setData(kRoleArtAutomatic, QUrl::fromLocalFile(changed_cover_filename));
  changed_album_item->setData(kRoleArtManual, QUrl::fromLocalFile(shared_cover_filename));
  unchanged_album_item->setData(kRoleArtManual, QUrl::fromLocalFile(shared_cover_filename));
  SetContextMenuItems(QList<QListWidgetItem*>() << changed_album_item << unchanged_album_item);

  {
    DeleteConfirmationAnswer answer(QDialogButtonBox::Yes, [&changed_cover_filename]() {
      QFile file(changed_cover_filename);
      if (file.open(QIODevice::Append)) file.write("new");
    });
    DeleteCover();
    EXPECT_EQ(1, answer.shown());
  }

  EXPECT_TRUE(QFile::exists(shared_cover_filename));
  EXPECT_TRUE(QFile::exists(changed_cover_filename));
  // None of the albums are changed.
  EXPECT_TRUE(ItemHasCover(changed_album_item));
  EXPECT_TRUE(ItemHasCover(unchanged_album_item));
  EXPECT_EQ(QUrl::fromLocalFile(changed_cover_filename), changed_album_item->data(kRoleArtAutomatic).toUrl());
  EXPECT_EQ(QUrl::fromLocalFile(shared_cover_filename), changed_album_item->data(kRoleArtManual).toUrl());
  EXPECT_EQ(QUrl::fromLocalFile(shared_cover_filename), unchanged_album_item->data(kRoleArtManual).toUrl());

}

// Regression test: no songs were found for albums without an artist, so adding them to the playlist did nothing.
// Songs of a compilation and of an album with an artist are not mixed, also when the albums have the same name.
TEST_F(AlbumCoverManagerTest, SongsInAlbumWithoutArtist) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  collection_backend_->AddDirectory(temp_dir.path());

  struct TestSong {
    QString title;
    QString artist;
    QString album;
    bool compilation;
  };
  const QList<TestSong> test_songs = QList<TestSong>() << TestSong{u"No artist"_s, QString(), u"Album 1"_s, false}
                                                       << TestSong{u"Compilation 1"_s, u"Artist 1"_s, u"Album 2"_s, true}
                                                       << TestSong{u"Compilation 2"_s, u"Artist 2"_s, u"Album 2"_s, true}
                                                       << TestSong{u"Artist"_s, u"Artist 1"_s, u"Album 2"_s, false};
  SongList songs;
  for (const TestSong &test_song : test_songs) {
    Song song(Song::Source::Collection);
    song.Init(test_song.title, test_song.artist, test_song.album, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(test_song.title + u".flac"_s)));
    song.set_directory_id(1);
    song.set_compilation(test_song.compilation);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);

  ShowAllArtists();
  EXPECT_EQ("Artist|Compilation 1, Compilation 2|No artist", TitlesOfAlbums().toStdString());

  // Regression test: albums without an album artist were shown as " - Album".
  EXPECT_EQ("Album 1|Album 2|Artist 1 - Album 2", TextsOfAlbums().toStdString());
  SelectVariousArtists();
  EXPECT_EQ("Album 2", TextsOfAlbums().toStdString());
  SelectArtist(2);
  EXPECT_EQ("Album 2 (Artist 1 - Album 2)", TextsOfAlbums().toStdString());

}

// Regression test: an album in several file types, or also with songs from a CUE sheet, is listed as several albums, but each of them had the songs of all of them, so the songs were added to the playlist several times.
TEST_F(AlbumCoverManagerTest, SongsInAlbumWithSeveralFileTypes) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  collection_backend_->AddDirectory(temp_dir.path());

  struct TestSong {
    QString title;
    Song::FileType filetype;
    bool cue;
  };
  // The module file types are listed as one album.
  const QList<TestSong> test_songs = QList<TestSong>() << TestSong{u"CUE"_s, Song::FileType::FLAC, true}
                                                       << TestSong{u"FLAC 1"_s, Song::FileType::FLAC, false}
                                                       << TestSong{u"FLAC 2"_s, Song::FileType::FLAC, false}
                                                       << TestSong{u"MP3"_s, Song::FileType::MPEG, false}
                                                       << TestSong{u"Module 1"_s, Song::FileType::MOD, false}
                                                       << TestSong{u"Module 2"_s, Song::FileType::XM, false};
  SongList songs;
  for (const TestSong &test_song : test_songs) {
    Song song(Song::Source::Collection);
    song.Init(test_song.title, u"Artist"_s, u"Album"_s, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(test_song.title)));
    song.set_directory_id(1);
    song.set_filetype(test_song.filetype);
    if (test_song.cue) song.set_cue_path(temp_dir.filePath(u"album.cue"_s));
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);

  ShowAllArtists();
  EXPECT_EQ("CUE|FLAC 1, FLAC 2|MP3|Module 1, Module 2", TitlesOfAlbums().toStdString());

}

// Regression test: a cover the user set or unset while covers were fetched was replaced by the fetched cover.
TEST_F(AlbumCoverManagerTest, FetchedCoverDoesNotReplaceCoverChangedWhileFetching) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const AlbumCoverImageResult jpeg_cover = JpegCover();
  AlbumCoverImageResult chosen_cover = jpeg_cover;
  const QString chosen_cover_filename = temp_dir.filePath(u"chosen.jpg"_s);
  ASSERT_TRUE(chosen_cover.image.save(chosen_cover_filename, "JPG"));
  chosen_cover.cover_url = QUrl::fromLocalFile(chosen_cover_filename);

  // The first album is listed for two file types.
  struct TestSong {
    QString album;
    Song::FileType filetype;
  };
  const QList<TestSong> test_songs = QList<TestSong>() << TestSong{u"Changed 1"_s, Song::FileType::FLAC}
                                                       << TestSong{u"Changed 1"_s, Song::FileType::MPEG}
                                                       << TestSong{u"Changed 2"_s, Song::FileType::FLAC}
                                                       << TestSong{u"Changed 3"_s, Song::FileType::FLAC};
  collection_backend_->AddDirectory(temp_dir.path());
  SongList songs;
  for (const TestSong &test_song : test_songs) {
    Song song(Song::Source::Collection);
    song.Init(u"Title"_s, u"Artist"_s, test_song.album, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"%1.audio"_s.arg(songs.count()))));
    song.set_directory_id(1);
    song.set_filetype(test_song.filetype);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    song.set_valid(true);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);

  ShowAllArtists();
  QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
  ASSERT_EQ(4, albums->count());

  // The searches without providers are finished from the event loop, so events are only processed when all of them are finished.
  FetchAlbumCovers();
  ASSERT_EQ(3, FetchingCovers());
  EXPECT_EQ(3, ProgressMaximum());

  // The chosen cover is set for both file types.
  SetContextMenuItems(QList<QListWidgetItem*>() << albums->item(0));
  SaveImageToAlbums(chosen_cover);
  EXPECT_EQ(2, FetchingCovers());
  EXPECT_EQ(2, ProgressMaximum());

  SetContextMenuItems(QList<QListWidgetItem*>() << albums->item(2));
  UnsetCover();
  EXPECT_EQ(1, FetchingCovers());
  EXPECT_EQ(1, ProgressMaximum());
  EXPECT_FALSE(FetchButton()->isEnabled());

  FinishFetchingCover(jpeg_cover);
  EXPECT_EQ(0, FetchingCovers());
  EXPECT_TRUE(ExportButton()->isEnabled());
  EXPECT_EQ("Got 1 covers out of 1 (0 failed)", StatusText().toStdString());

  QCoreApplication::processEvents();
  EXPECT_EQ(chosen_cover.cover_url, collection_backend_->GetSongById(1).art_manual());
  EXPECT_EQ(chosen_cover.cover_url, collection_backend_->GetSongById(2).art_manual());
  EXPECT_TRUE(collection_backend_->GetSongById(3).art_unset());
  EXPECT_TRUE(collection_backend_->GetSongById(3).art_manual().isEmpty());
  const QUrl fetched_cover_url = collection_backend_->GetSongById(4).art_manual();
  EXPECT_TRUE(QFile::exists(fetched_cover_url.toLocalFile()));
  // The cover is in the cache, which is shared with the other tests.
  EXPECT_TRUE(QFile::remove(fetched_cover_url.toLocalFile()));

  // Changing the cover of the only album being fetched ends the fetching.
  SetContextMenuItems(QList<QListWidgetItem*>() << albums->item(3));
  FetchSingleCover();
  ASSERT_EQ(1, FetchingCovers());
  ClearCover();
  EXPECT_EQ(0, FetchingCovers());
  EXPECT_TRUE(ExportButton()->isEnabled());
  EXPECT_EQ("", StatusText().toStdString());

}

// Regression test: the cover of an album was searched for once for each disc and file type, with the same search.
TEST_F(AlbumCoverManagerTest, CoverIsFetchedOnceForAllDiscsAndFileTypes) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  struct TestSong {
    QString artist;
    QString album;
    int disc;
    Song::FileType filetype;
  };
  const QList<TestSong> test_songs = QList<TestSong>() << TestSong{u"Fetched Once 1"_s, u"Album"_s, 1, Song::FileType::FLAC}
                                                       << TestSong{u"Fetched Once 1"_s, u"Album"_s, 1, Song::FileType::MPEG}
                                                       << TestSong{u"Fetched Once 1"_s, u"Album"_s, 2, Song::FileType::FLAC}
                                                       << TestSong{u"Fetched Once 1"_s, u"Album"_s, 2, Song::FileType::MPEG}
                                                       << TestSong{u"Fetched Once 2"_s, u"Album"_s, -1, Song::FileType::FLAC}
                                                       << TestSong{u"Fetched Once 2"_s, u"Other Album (Disc 1)"_s, -1, Song::FileType::FLAC}
                                                       << TestSong{u"Fetched Once 2"_s, u"Other Album (Disc 2)"_s, -1, Song::FileType::FLAC};
  collection_backend_->AddDirectory(temp_dir.path());
  SongList songs;
  for (const TestSong &test_song : test_songs) {
    Song song(Song::Source::Collection);
    song.Init(u"Title"_s, test_song.artist, test_song.album, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"%1.audio"_s.arg(songs.count()))));
    song.set_directory_id(1);
    song.set_disc(test_song.disc);
    song.set_filetype(test_song.filetype);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    song.set_valid(true);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);

  ShowAllArtists();
  QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
  ASSERT_EQ(7, albums->count());

  // Also when fetching the covers of the selected albums.
  QList<QListWidgetItem*> items;
  for (int i = 0; i < albums->count(); ++i) {
    items << albums->item(i);
  }
  SetContextMenuItems(items);
  FetchSingleCover();
  EXPECT_EQ(3, FetchingCovers());
  ClickAbort();

  FetchAlbumCovers();
  EXPECT_EQ(3, FetchingCovers());
  EXPECT_EQ(3, ProgressMaximum());

  // The cover is still fetched for the other disc when the cover of one disc is unset.
  for (int i = 0; i < albums->count(); ++i) {
    const SongList album_songs = SongsInAlbum(albums->model()->index(i, 0));
    ASSERT_EQ(1, album_songs.count());
    if (album_songs.first().id() == 3) {
      SetContextMenuItems(QList<QListWidgetItem*>() << albums->item(i));
    }
  }
  UnsetCover();
  EXPECT_EQ(3, FetchingCovers());
  EXPECT_EQ(3, ProgressMaximum());

  const AlbumCoverImageResult jpeg_cover = JpegCover();
  while (FetchingCovers() > 0) {
    FinishFetchingCover(jpeg_cover);
  }
  EXPECT_EQ("Got 3 covers out of 3 (0 failed)", StatusText().toStdString());
  QCoreApplication::processEvents();

  // Each disc has its own cover file, which is the same for the file types.
  QStringList cover_filenames;
  for (int id = 1; id <= 7; ++id) {
    const Song song = collection_backend_->GetSongById(id);
    const bool unset = id == 3 || id == 4;
    EXPECT_EQ(unset, song.art_unset()) << id;
    EXPECT_EQ(unset, song.art_manual().isEmpty()) << id;
    cover_filenames << song.art_manual().toLocalFile();
  }
  EXPECT_EQ(cover_filenames.at(0), cover_filenames.at(1));
  cover_filenames.removeAll(QString());
  cover_filenames.removeDuplicates();
  EXPECT_EQ(4, cover_filenames.count());
  // The covers are in the cache, which is shared with the other tests.
  for (const QString &cover_filename : std::as_const(cover_filenames)) {
    EXPECT_TRUE(QFile::remove(cover_filename)) << cover_filename.toStdString();
  }

}

// Regression test: albums stay selected when they are hidden by the filter, and the context menu actions changed the covers of the hidden albums, and added their songs to the playlist.
TEST_F(AlbumCoverManagerTest, SelectedAlbumsHiddenByFilterAreNotUsed) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  collection_backend_->AddDirectory(temp_dir.path());
  SongList songs;
  for (const QString &album : {u"First"_s, u"Second"_s, u"Third"_s}) {
    Song song(Song::Source::Collection);
    song.Init(album, u"Artist"_s, album, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(album + u".flac"_s)));
    song.set_directory_id(1);
    song.set_art_automatic(QUrl::fromLocalFile(temp_dir.filePath(album + u".jpg"_s)));
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    song.set_valid(true);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);

  ShowWindow();
  SelectArtist(0);
  QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
  ASSERT_EQ(3, albums->count());
  albums->selectAll();
  EXPECT_EQ("First, Second, Third", TitlesAddedToPlaylist(AddToPlaylistAction()).toStdString());

  SetFilter(u"second"_s);
  EXPECT_EQ("Second", TitlesAddedToPlaylist(AddToPlaylistAction()).toStdString());
  EXPECT_EQ("Second", TitlesAddedToPlaylist(LoadToPlaylistAction()).toStdString());

  // Only one album is shown, so the actions for a single album are enabled.
  EXPECT_TRUE(CanShowCoverFromContextMenu());
  UnsetCover();
  QCoreApplication::processEvents();
  EXPECT_FALSE(collection_backend_->GetSongById(1).art_unset());
  EXPECT_TRUE(collection_backend_->GetSongById(2).art_unset());
  EXPECT_FALSE(collection_backend_->GetSongById(3).art_unset());

  // Nothing is done when all the selected albums are hidden.
  SetFilter(u"fourth"_s);
  EXPECT_EQ("", TitlesAddedToPlaylist(AddToPlaylistAction()).toStdString());
  EXPECT_FALSE(CanShowCoverFromContextMenu());

  // The albums are still selected when they are shown again.
  SetFilter(QString());
  EXPECT_EQ("First, Second, Third", TitlesAddedToPlaylist(AddToPlaylistAction()).toStdString());

}

// Regression test: albums stay selected when they are hidden by the filter, and dragging the selected albums also dragged the songs of the hidden albums.
TEST_F(AlbumCoverManagerTest, SelectedAlbumsHiddenByFilterAreNotDragged) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  collection_backend_->AddDirectory(temp_dir.path());
  SongList songs;
  for (const QString &album : {u"First"_s, u"Second"_s, u"Third"_s}) {
    Song song(Song::Source::Collection);
    song.Init(album, u"Artist"_s, album, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(album + u".flac"_s)));
    song.set_directory_id(1);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);

  ShowWindow();
  SelectArtist(0);
  QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
  ASSERT_EQ(3, albums->count());
  albums->selectAll();
  EXPECT_EQ("First, Second, Third", DraggedTitles().toStdString());

  SetFilter(u"second"_s);
  EXPECT_EQ("Second", DraggedTitles().toStdString());

  SetFilter(u"fourth"_s);
  EXPECT_EQ("", DraggedTitles().toStdString());

  // The albums are still selected when they are shown again.
  SetFilter(QString());
  EXPECT_EQ("First, Second, Third", DraggedTitles().toStdString());

}

// A compilation and an album without an artist with the same name are listed as one album, but only the compilation is listed for various artists.
TEST_F(AlbumCoverManagerTest, SongsInCompilationOfVariousArtists) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  collection_backend_->AddDirectory(temp_dir.path());
  SongList songs;
  for (const bool compilation : {true, false}) {
    Song song(Song::Source::Collection);
    song.Init(compilation ? u"Compilation"_s : u"No artist"_s, compilation ? u"Artist"_s : QString(), u"Album"_s, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(song.title())));
    song.set_directory_id(1);
    song.set_compilation(compilation);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);

  ShowAllArtists();
  EXPECT_EQ("Compilation, No artist", TitlesOfAlbums().toStdString());
  SelectVariousArtists();
  EXPECT_EQ("Compilation", TitlesOfAlbums().toStdString());

}

// The discs of an album are listed separately, and a new cover is only set for the selected disc.
TEST_F(AlbumCoverManagerTest, CoverIsSetForDisc) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  collection_backend_->AddDirectory(temp_dir.path());
  SongList songs;
  for (const int disc : {1, 2}) {
    Song song(Song::Source::Collection);
    song.Init(u"Title %1"_s.arg(disc), u"Artist"_s, u"Album"_s, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"%1.flac"_s.arg(disc))));
    song.set_directory_id(1);
    song.set_disc(disc);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    song.set_valid(true);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);

  ShowAllArtists();
  QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
  ASSERT_EQ(2, albums->count());
  EXPECT_EQ(u"Artist - Album - (Disc 1)"_s, albums->item(0)->text());
  EXPECT_EQ(u"Artist - Album - (Disc 2)"_s, albums->item(1)->text());
  for (int i = 0; i < albums->count(); ++i) {
    const SongList album_songs = SongsInAlbum(albums->model()->index(i, 0));
    ASSERT_EQ(1, album_songs.count());
    EXPECT_EQ(i + 1, album_songs.first().disc());
  }

  SetContextMenuItems(QList<QListWidgetItem*>() << albums->item(1));
  SaveImageToAlbums(JpegCover());
  QCoreApplication::processEvents();
  const QUrl cover_url = collection_backend_->GetSongById(2).art_manual();
  EXPECT_TRUE(QFile::exists(cover_url.toLocalFile()));
  EXPECT_TRUE(collection_backend_->GetSongById(1).art_manual().isEmpty());

  // Setting the cover for both discs saves it to a file for each disc, so changing one of them later doesn't change the other.
  SetContextMenuItems(QList<QListWidgetItem*>() << albums->item(0) << albums->item(1));
  SaveImageToAlbums(JpegCover());
  QCoreApplication::processEvents();
  const QUrl first_cover_url = collection_backend_->GetSongById(1).art_manual();
  EXPECT_TRUE(QFile::exists(first_cover_url.toLocalFile()));
  EXPECT_EQ(cover_url, collection_backend_->GetSongById(2).art_manual());
  EXPECT_NE(cover_url, first_cover_url);

  QFile::remove(cover_url.toLocalFile());
  QFile::remove(first_cover_url.toLocalFile());

}

// Regression test: a cover chosen or fetched in the cover manager was not shown for the current song, except when it was chosen, and the current song was in the first file of the album.
// The current song was replaced by the album then, so it lost its title.
TEST_F(AlbumCoverManagerTest, NewCoverIsUsedForCurrentSong) {

  const QUrl first_url = QUrl::fromLocalFile(u"/music/album/1.flac"_s);
  const QUrl second_url = QUrl::fromLocalFile(u"/music/album/2.flac"_s);
  AlbumItem *album_item = AddAlbum();
  SetAlbum(album_item, u"Album"_s, Song::FileType::FLAC, first_url);
  album_item->urls << second_url;
  SetContextMenuItems(QList<QListWidgetItem*>() << album_item);

  AlbumCoverImageResult cover = JpegCover();
  cover.cover_url = QUrl::fromLocalFile(u"/covers/new.jpg"_s);

  for (const QUrl &url : {first_url, second_url}) {
    SCOPED_TRACE(url.toString().toStdString());

    PlaySong(u"Title"_s, u"Album"_s, url);
    SaveImageToAlbums(cover);
    EXPECT_EQ(cover.cover_url, CurrentSong().art_manual());
    EXPECT_EQ(url, CurrentSong().url());
    EXPECT_EQ(u"Title"_s, CurrentSong().title());

    UnsetCover();
    EXPECT_TRUE(CurrentSong().art_unset());
    EXPECT_TRUE(CurrentSong().art_manual().isEmpty());
    EXPECT_EQ(u"Title"_s, CurrentSong().title());

    SaveFetchedCover(album_item, cover);
    EXPECT_FALSE(CurrentSong().art_unset());
    EXPECT_EQ(cover.cover_url, CurrentSong().art_manual());
    EXPECT_EQ(u"Title"_s, CurrentSong().title());
  }

  // The cover of a song from another album is not changed.
  PlaySong(u"Title"_s, u"Other Album"_s, QUrl::fromLocalFile(u"/music/other/1.flac"_s));
  SaveImageToAlbums(cover);
  SaveFetchedCover(album_item, cover);
  EXPECT_TRUE(CurrentSong().art_manual().isEmpty());

}

// Regression test: compilations are listed without an album artist, so changing the cover never changed it for the current song.
TEST_F(AlbumCoverManagerTest, CoverOfCompilationIsUsedForCurrentSong) {

  AlbumItem *album_item = AddAlbum();
  SetAlbum(album_item, u"Compilation"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/compilation/1.flac"_s));
  SetAlbumArtist(album_item, QString());
  SetContextMenuItems(QList<QListWidgetItem*>() << album_item);

  AlbumCoverImageResult cover = JpegCover();
  cover.cover_url = QUrl::fromLocalFile(u"/covers/new.jpg"_s);
  const QUrl url = QUrl::fromLocalFile(u"/music/compilation/2.flac"_s);

  PlaySong(u"Title"_s, u"Compilation"_s, url, true);
  SaveImageToAlbums(cover);
  EXPECT_EQ(cover.cover_url, CurrentSong().art_manual());
  UnsetCover();
  EXPECT_TRUE(CurrentSong().art_unset());

  // An album with the same name by an artist is another album.
  PlaySong(u"Title"_s, u"Compilation"_s, url);
  SaveImageToAlbums(cover);
  EXPECT_TRUE(CurrentSong().art_manual().isEmpty());

}

// Regression test: a cover embedded in the files of the album was only shown for the current song when it was in the first file.
TEST_F(AlbumCoverManagerTest, NewEmbeddedCoverIsUsedForCurrentSong) {

  const QUrl first_url = QUrl::fromLocalFile(u"/music/album/1.flac"_s);
  const QUrl second_url = QUrl::fromLocalFile(u"/music/album/2.flac"_s);
  AlbumItem *album_item = AddAlbum();
  SetAlbum(album_item, u"Album"_s, Song::FileType::FLAC, first_url);
  album_item->urls << second_url;

  // The cover is not used when it couldn't be saved to the file of the current song.
  for (const bool success : {false, true}) {
    SCOPED_TRACE(success);
    PlaySong(u"Title"_s, u"Album"_s, second_url);
    const quint64 id = StartEmbeddedCoverSave(album_item);
    FinishEmbeddedCoverSave(id, first_url, true);
    FinishEmbeddedCoverSave(id, second_url, success);
    EXPECT_EQ(success, CurrentSong().art_embedded());
    EXPECT_EQ(u"Title"_s, CurrentSong().title());
  }

  // The cover can't be embedded in songs from CUE sheets, so it's saved to a file, and the embedded cover is no longer used.
  ASSERT_TRUE(CurrentSong().art_embedded());
  album_item->setData(kRoleCuePath, u"/music/album/album.cue"_s);
  SetSaveEmbeddedCover();
  SetContextMenuItems(QList<QListWidgetItem*>() << album_item);
  AlbumCoverImageResult cover = JpegCover();
  cover.cover_url = QUrl::fromLocalFile(u"/covers/new.jpg"_s);
  SaveImageToAlbums(cover);
  EXPECT_FALSE(CurrentSong().art_embedded());
  EXPECT_EQ(cover.cover_url, CurrentSong().art_manual());

}

// Regression test: selecting another artist while fetching or exporting covers stopped it without asking.
TEST_F(AlbumCoverManagerTest, SelectingArtistAsksBeforeStopping) {

  // The first artist is selected when the window gets the focus.
  ShowWindow();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&*cover_manager_));
  QCoreApplication::processEvents();
  QListWidget *artists = cover_manager_->findChild<QListWidget*>(u"artists"_s);
  QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
  artists->setCurrentRow(0);
  SetAlbum(AddAlbum(), u"Album 1"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album1/song.flac"_s));

  // Each question is only answered once, on macOS Escape clicks the button after a delay, which starts again when Escape is pressed again.
  int asked = 0;
  bool abort = false;
  QPointer<QMessageBox> answered_message_box;
  QTimer answer_timer;
  QObject::connect(&answer_timer, &QTimer::timeout, &answer_timer, [&asked, &abort, &answered_message_box]() {
    QMessageBox *message_box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    if (!message_box || message_box == answered_message_box) return;
    answered_message_box = message_box;
    ++asked;
    if (abort) {
      message_box->button(QMessageBox::Abort)->click();
    }
    else {
      QTest::keyClick(message_box, Qt::Key_Escape);
    }
  });
  answer_timer.start(10);
  const auto click_various_artists = [artists]() { QTest::mouseClick(artists->viewport(), Qt::LeftButton, Qt::NoModifier, artists->visualItemRect(artists->item(1)).center()); };

  // Continuing selects the previous artist again, and keeps the albums.
  StartExport();
  click_various_artists();
  EXPECT_EQ(1, artists->currentRow());
  QCoreApplication::processEvents();
  EXPECT_EQ(1, asked);
  EXPECT_EQ(0, artists->currentRow());
  EXPECT_TRUE(artists->item(0)->isSelected());
  EXPECT_FALSE(artists->item(1)->isSelected());
  EXPECT_EQ(1, albums->count());
  EXPECT_FALSE(ExportButton()->isEnabled());

  // The user is only asked once when the artist is changed again before the question is shown.
  artists->setCurrentRow(1);
  artists->setCurrentRow(0);
  artists->setCurrentRow(1);
  QCoreApplication::processEvents();
  EXPECT_EQ(2, asked);
  EXPECT_EQ(0, artists->currentRow());

  // The user is not asked when the previous artist is selected again.
  artists->setCurrentRow(1);
  artists->setCurrentRow(0);
  QCoreApplication::processEvents();
  EXPECT_EQ(2, asked);
  EXPECT_EQ(1, albums->count());

  abort = true;
  click_various_artists();
  QCoreApplication::processEvents();
  EXPECT_EQ(3, asked);
  EXPECT_EQ(1, artists->currentRow());
  EXPECT_EQ(0, albums->count());
  EXPECT_TRUE(ExportButton()->isEnabled());

  // The user is not asked when nothing is stopped.
  artists->setCurrentRow(0);
  QCoreApplication::processEvents();
  EXPECT_EQ(3, asked);
  EXPECT_EQ(0, artists->currentRow());

  // Fetching covers is stopped too.
  SetAlbum(AddAlbum(), u"Album 1"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/music/album1/song.flac"_s));
  FetchAlbumCovers();
  ASSERT_EQ(1, FetchingCovers());
  artists->setCurrentRow(1);
  EXPECT_EQ(1, FetchingCovers());
  ConfirmArtistChange();
  EXPECT_EQ(4, asked);
  EXPECT_EQ(0, FetchingCovers());
  EXPECT_EQ(0, albums->count());

}

// The window is closed while the user is asked when the application is exiting.
TEST_F(AlbumCoverManagerTest, ExitWhileAskingToChangeArtist) {

  ShowWindow();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&*cover_manager_));
  QCoreApplication::processEvents();
  QListWidget *artists = cover_manager_->findChild<QListWidget*>(u"artists"_s);
  artists->setCurrentRow(0);
  StartExport();

  int asked = 0;
  QTimer exit_timer;
  QObject::connect(&exit_timer, &QTimer::timeout, &exit_timer, [this, &asked]() {
    QMessageBox *message_box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    if (!message_box) return;
    ++asked;
    cover_manager_->Exit();
    message_box->close();
  });
  exit_timer.start(10);
  artists->setCurrentRow(1);
  QCoreApplication::processEvents();
  EXPECT_EQ(1, asked);
  EXPECT_FALSE(cover_manager_->isVisible());
  EXPECT_EQ(0, artists->count());

}

// Regression test: covers changed while the cover manager was open, like in the main window, were not listed, so fetching the missing covers replaced them.
TEST_F(AlbumCoverManagerTest, CoverChangedInCollectionIsListed) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  collection_backend_->AddDirectory(temp_dir.path());
  const QUrl first_url = QUrl::fromLocalFile(temp_dir.filePath(u"1.flac"_s));
  const QUrl second_url = QUrl::fromLocalFile(temp_dir.filePath(u"2.flac"_s));
  const QUrl second_mp3_url = QUrl::fromLocalFile(temp_dir.filePath(u"2.mp3"_s));
  AddCollectionSong(u"Album 1"_s, Song::FileType::FLAC, first_url);
  AddCollectionSong(u"Album 2"_s, Song::FileType::FLAC, second_url);
  AddCollectionSong(u"Album 2"_s, Song::FileType::MPEG, second_mp3_url);
  ShowAllArtists();

  AlbumItem *first_album_item = nullptr;
  AlbumItem *second_album_item = nullptr;
  AlbumItem *second_mp3_album_item = nullptr;
  QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
  ASSERT_EQ(3, albums->count());
  for (int i = 0; i < albums->count(); ++i) {
    AlbumItem *album_item = static_cast<AlbumItem*>(albums->item(i));
    if (album_item->urls.first() == first_url) first_album_item = album_item;
    if (album_item->urls.first() == second_url) second_album_item = album_item;
    if (album_item->urls.first() == second_mp3_url) second_mp3_album_item = album_item;
  }
  ASSERT_NE(nullptr, first_album_item);
  ASSERT_NE(nullptr, second_album_item);
  ASSERT_NE(nullptr, second_mp3_album_item);

  // The cover is no longer fetched for the album with the new cover.
  FetchAlbumCovers();
  EXPECT_EQ(2, FetchingCovers());
  const QUrl cover_url = QUrl::fromLocalFile(temp_dir.filePath(u"cover.png"_s));
  collection_backend_->UpdateManualAlbumArt(u"Artist"_s, u"Album 1"_s, -1, cover_url);
  EXPECT_EQ(1, FetchingCovers());
  EXPECT_EQ(cover_url, first_album_item->data(kRoleArtManual).toUrl());
  EXPECT_TRUE(ItemHasCover(first_album_item));
  EXPECT_FALSE(ItemHasCover(second_album_item));
  EXPECT_EQ(u"2"_s, AlbumsWithoutCover());

  // It's still fetched for the other file type when the cover is only embedded in one of them.
  collection_backend_->UpdateEmbeddedAlbumArtByUrls(QList<QUrl>() << second_url, true);
  EXPECT_TRUE(second_album_item->data(kRoleArtEmbedded).toBool());
  EXPECT_FALSE(second_mp3_album_item->data(kRoleArtEmbedded).toBool());
  EXPECT_EQ(1, FetchingCovers());
  ClickAbort();
  EXPECT_EQ(0, FetchingCovers());

  collection_backend_->UnsetAlbumArt(u"Artist"_s, u"Album 1"_s, -1);
  EXPECT_FALSE(ItemHasCover(first_album_item));
  EXPECT_TRUE(first_album_item->data(kRoleArtUnset).toBool());
  EXPECT_TRUE(first_album_item->data(kRoleArtManual).toUrl().isEmpty());

  collection_backend_->ClearAlbumArt(u"Artist"_s, u"Album 1"_s, -1, false);
  EXPECT_FALSE(ItemHasCover(first_album_item));
  EXPECT_FALSE(first_album_item->data(kRoleArtUnset).toBool());

}

// The cover file is the same when it's overwritten, like a cover in the cache, but the thumbnail is not.
TEST_F(AlbumCoverManagerTest, OverwrittenCoverFileIsLoadedAgain) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  const QString cover_filename = temp_dir.filePath(u"cover.png"_s);
  collection_backend_->AddDirectory(temp_dir.path());
  AddCollectionSong(u"Album"_s, Song::FileType::FLAC, QUrl::fromLocalFile(temp_dir.filePath(u"1.flac"_s)));
  ShowAllArtists();
  QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
  ASSERT_EQ(1, albums->count());
  const AlbumItem *album_item = static_cast<AlbumItem*>(albums->item(0));

  for (const QColor &color : {QColor(Qt::red), QColor(Qt::blue)}) {
    QImage image(120, 120, QImage::Format_RGB32);
    image.fill(color);
    ASSERT_TRUE(image.save(cover_filename, "PNG"));
    collection_backend_->UpdateManualAlbumArt(u"Artist"_s, u"Album"_s, -1, QUrl::fromLocalFile(cover_filename));
    EXPECT_FALSE(ThumbnailIsLoaded(album_item));
    ASSERT_TRUE(QTest::qWaitFor([album_item]() { return ThumbnailIsLoaded(album_item); }));
    EXPECT_EQ(color, album_item->icon().pixmap(120, 120).toImage().pixelColor(60, 60));
  }

  // The thumbnail is not loaded again when other metadata was changed.
  SongList songs = collection_backend_->GetAllSongs();
  ASSERT_EQ(1, songs.count());
  songs.first().set_title(u"New Title"_s);
  collection_backend_->AddOrUpdateSongs(songs);
  EXPECT_TRUE(ThumbnailIsLoaded(album_item));

}

// Regression test: changing the cover of a song of a compilation without an album artist, like the current song, only changed the songs of the compilation with the same artist, and also another album by that artist with the same name.
TEST_F(AlbumCoverManagerTest, CoverOfCompilationSongIsChangedForCompilation) {

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());
  collection_backend_->AddDirectory(temp_dir.path());
  // Two songs of a compilation, and an album by the artist of the second song.
  const QStringList artists = QStringList() << u"First Artist"_s << u"Second Artist"_s << u"Second Artist"_s;
  SongList songs;
  for (int i = 0; i < artists.count(); ++i) {
    Song song(Song::Source::Collection);
    song.Init(u"Title"_s, artists.at(i), u"Compilation Cover Hits"_s, 1'000'000'000LL);
    song.set_url(QUrl::fromLocalFile(temp_dir.filePath(u"%1.flac"_s.arg(i))));
    song.set_filetype(Song::FileType::FLAC);
    song.set_directory_id(1);
    song.set_compilation(i < 2);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    songs << song;
  }
  collection_backend_->AddOrUpdateSongs(songs);
  ShowAllArtists();
  EXPECT_EQ(u"2"_s, AlbumsWithoutCover());

  AlbumCoverChoiceController *controller = cover_manager_->findChild<AlbumCoverChoiceController*>();
  ASSERT_NE(nullptr, controller);
  const QUrl cover_url = QUrl::fromLocalFile(temp_dir.filePath(u"cover.png"_s));
  const QUrl album_cover_url = QUrl::fromLocalFile(temp_dir.filePath(u"album.png"_s));

  Song compilation_song = collection_backend_->GetSongById(2);
  ASSERT_TRUE(compilation_song.is_compilation());
  controller->SaveArtManualToSong(compilation_song, cover_url);
  ASSERT_TRUE(QTest::qWaitFor([this]() { return AlbumsWithoutCover() == u"1"_s; }));
  EXPECT_EQ(cover_url, collection_backend_->GetSongById(1).art_manual());
  EXPECT_EQ(cover_url, collection_backend_->GetSongById(2).art_manual());
  EXPECT_TRUE(collection_backend_->GetSongById(3).art_manual().isEmpty());

  Song album_song = collection_backend_->GetSongById(3);
  controller->SaveArtManualToSong(album_song, album_cover_url);
  ASSERT_TRUE(QTest::qWaitFor([this]() { return AlbumsWithoutCover() == u"0"_s; }));
  EXPECT_EQ(cover_url, collection_backend_->GetSongById(1).art_manual());
  EXPECT_EQ(cover_url, collection_backend_->GetSongById(2).art_manual());
  EXPECT_EQ(album_cover_url, collection_backend_->GetSongById(3).art_manual());

  controller->UnsetAlbumCoverForSong(compilation_song);
  ASSERT_TRUE(QTest::qWaitFor([this]() { return collection_backend_->GetSongById(1).art_unset(); }));
  EXPECT_TRUE(collection_backend_->GetSongById(2).art_unset());
  EXPECT_FALSE(collection_backend_->GetSongById(3).art_unset());

  controller->ClearAlbumCoverForSong(compilation_song);
  ASSERT_TRUE(QTest::qWaitFor([this]() { return !collection_backend_->GetSongById(1).art_unset(); }));
  EXPECT_FALSE(collection_backend_->GetSongById(2).art_unset());
  EXPECT_EQ(album_cover_url, collection_backend_->GetSongById(3).art_manual());

}

// Regression test: unsetting or clearing the cover while a cover was embedded was undone when the files were saved.
TEST_F(AlbumCoverManagerTest, CoverRemovedWhileEmbeddingStaysRemoved) {

  enum class Action {
    Unset,
    Clear,
    Delete,
    UnsetAndEmbedAgain,
    UnsetOther
  };

  collection_backend_->AddDirectory(u"/tmp"_s);
  for (const Action action : {Action::Unset, Action::Clear, Action::Delete, Action::UnsetAndEmbedAgain, Action::UnsetOther}) {
    SCOPED_TRACE(static_cast<int>(action));
    const QString album = u"Removed album %1"_s.arg(static_cast<int>(action));
    const QUrl url = QUrl::fromLocalFile(u"/tmp/removed%1.flac"_s.arg(static_cast<int>(action)));
    AddCollectionSong(album, Song::FileType::FLAC, url);
    AlbumItem *album_item = AddAlbum();
    SetAlbum(album_item, album, Song::FileType::FLAC, url);
    AlbumItem *other_album_item = AddAlbum();
    SetAlbum(other_album_item, u"Other album"_s, Song::FileType::FLAC, QUrl::fromLocalFile(u"/tmp/other.flac"_s));

    quint64 id = StartEmbeddedCoverSave(album_item);
    SetContextMenuItems(QList<QListWidgetItem*>() << (action == Action::UnsetOther ? other_album_item : album_item));
    if (action == Action::Clear) {
      ClearCover();
    }
    else if (action == Action::Delete) {
      DeleteCover();
    }
    else {
      UnsetCover();
    }
    if (action == Action::UnsetAndEmbedAgain) {
      const quint64 new_id = StartEmbeddedCoverSave(album_item);
      FinishEmbeddedCoverSave(id, url, true);
      EXPECT_FALSE(album_item->data(kRoleArtEmbedded).toBool());
      EXPECT_TRUE(album_item->data(kRoleArtUnset).toBool());
      id = new_id;
    }
    FinishEmbeddedCoverSave(id, url, true);
    // The collection is updated from the event loop, in the order of the changes.
    QCoreApplication::processEvents();

    const bool embedded = action == Action::UnsetAndEmbedAgain || action == Action::UnsetOther;
    EXPECT_EQ(embedded, album_item->data(kRoleArtEmbedded).toBool());
    EXPECT_EQ(action == Action::Unset, album_item->data(kRoleArtUnset).toBool());
    const Song song = collection_backend_->GetSongsByUrl(url).value(0);
    ASSERT_TRUE(song.is_valid());
    EXPECT_EQ(embedded, song.art_embedded());
    EXPECT_EQ(action == Action::Unset, song.art_unset());
    EXPECT_FALSE(CoverIsBeingEmbedded(album_item));
  }

}

// The cover listed for the album is the cover of its first song, so the manual cover is only replaced when the cover was saved to that file.
TEST_F(AlbumCoverManagerTest, EmbeddedCoverReplacesManualCoverInList) {

  const QUrl cover_url = QUrl::fromLocalFile(u"/covers/cover.jpg"_s);
  const QList<QUrl> urls = QList<QUrl>() << QUrl::fromLocalFile(u"/tmp/1.flac"_s) << QUrl::fromLocalFile(u"/tmp/2.flac"_s);
  for (const bool first_saved : {true, false}) {
    SCOPED_TRACE(first_saved);
    AlbumItem *album_item = AddAlbum();
    SetAlbum(album_item, u"Album"_s, Song::FileType::FLAC, urls.first());
    album_item->urls = urls;
    SetArtManual(album_item, cover_url);

    const quint64 id = StartEmbeddedCoverSave(album_item);
    FinishEmbeddedCoverSave(id, urls.first(), first_saved);
    FinishEmbeddedCoverSave(id, urls.last(), true);
    EXPECT_EQ(first_saved ? QUrl() : cover_url, album_item->data(kRoleArtManual).toUrl());
  }

}

// Regression test: compilations are listed without an album artist, so their covers were saved in the cache with another filename than the songs of the compilation use.
// A song added later didn't get the cover, and fetching the missing covers replaced it.
TEST_F(AlbumCoverManagerTest, CoverOfCompilationIsSavedWithAlbumArtist) {

  enum class SaveMethod {
    Choose,
    Fetch
  };

  // The cover files are saved in the image cache, which is only redirected for the tests on Linux and BSD, keep them out of the users own cache on Windows and macOS.
  QStandardPaths::setTestModeEnabled(true);
  collection_backend_->AddDirectory(u"/music"_s);

  for (const SaveMethod save_method : {SaveMethod::Choose, SaveMethod::Fetch}) {
    SCOPED_TRACE(save_method == SaveMethod::Choose ? "Choose" : "Fetch");

    const QString album = save_method == SaveMethod::Choose ? u"Chosen Compilation"_s : u"Fetched Compilation"_s;
    const QUrl url = QUrl::fromLocalFile(u"/music/"_s + album + u".flac"_s);
    Song song(Song::Source::Collection);
    song.Init(u"Title"_s, u"Artist"_s, album, 1'000'000'000LL);
    song.set_albumartist(u"Various Artists"_s);
    song.set_compilation(true);
    song.set_url(url);
    song.set_filetype(Song::FileType::FLAC);
    song.set_directory_id(1);
    song.set_mtime(1);
    song.set_ctime(1);
    song.set_filesize(1);
    collection_backend_->AddOrUpdateSongs(SongList() << song);

    SelectVariousArtists();
    QListWidget *albums = cover_manager_->findChild<QListWidget*>(u"albums"_s);
    AlbumItem *album_item = nullptr;
    for (int i = 0; i < albums->count(); ++i) {
      if (albums->item(i)->data(kRoleAlbum).toString() == album) album_item = static_cast<AlbumItem*>(albums->item(i));
    }
    ASSERT_TRUE(album_item);

    if (save_method == SaveMethod::Choose) {
      SetContextMenuItems(QList<QListWidgetItem*>() << album_item);
      SaveImageToAlbums(JpegCover());
    }
    else {
      SaveFetchedCover(album_item, JpegCover());
    }

    const QUrl cover_url = album_item->data(kRoleArtManual).toUrl();
    ASSERT_TRUE(QFile::exists(cover_url.toLocalFile())) << cover_url.toString().toStdString();
    const QScopeGuard remove_cover([&cover_url]() { QFile::remove(cover_url.toLocalFile()); });
    EXPECT_EQ(QString::fromLatin1(CoverUtils::Sha1CoverHash(u"Various Artists"_s, album, -1).toHex()) + u".jpg"_s, cover_url.fileName());

    // The cover is still set for the songs of the compilation.
    EXPECT_TRUE(QTest::qWaitFor([this, &url, &cover_url]() { return collection_backend_->GetSongByUrl(url).art_manual() == cover_url; }, 10000));
  }

}

}  // namespace
