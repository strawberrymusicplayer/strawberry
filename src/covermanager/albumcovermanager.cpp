/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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
#include <utility>
#include <chrono>
#include <optional>
#include <memory>

#include <QObject>
#include <QMainWindow>
#include <QWidget>
#include <QScreen>
#include <QListWidgetItem>
#include <QFile>
#include <QSet>
#include <QHash>
#include <QMap>
#include <QVariant>
#include <QChar>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QImage>
#include <QImageWriter>
#include <QPixmap>
#include <QPainter>
#include <QTimer>
#include <QMenu>
#include <QAction>
#include <QActionGroup>
#include <QShortcut>
#include <QSplitter>
#include <QStatusBar>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QToolButton>
#include <QKeySequence>
#include <QAbstractItemView>
#include <QScrollBar>
#include <QSettings>
#include <QFlags>
#include <QSize>
#include <QtEvents>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/iconloader.h"
#include "core/settings.h"
#include "core/database.h"
#include "core/songmimedata.h"
#include "network/networkaccessmanager.h"
#include "utilities/strutils.h"
#include "utilities/fileutils.h"
#include "utilities/imageutils.h"
#include "utilities/mimeutils.h"
#include "utilities/screenutils.h"
#include "widgets/searchfield.h"
#include "tagger/taggerclient.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmodel.h"
#include "collection/collectionquery.h"
#include "albumcovermanager.h"
#include "albumcoverchoicecontroller.h"
#include "albumcoverexport.h"
#include "albumcoverexporter.h"
#include "albumcoverfetcher.h"
#include "albumcoverloader.h"
#include "albumcoverloaderresult.h"
#include "coverproviders.h"
#include "coversearchstatistics.h"
#include "coversearchstatisticsdialog.h"
#include "albumcoverimageresult.h"

#include "ui_albumcovermanager.h"

using namespace std::literals::chrono_literals;
using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {
constexpr char kSettingsGroup[] = "CoverManager";
constexpr char kGeometry[] = "geometry";
constexpr char kSplitterState[] = "splitter_state";
constexpr char kSaveCoverType[] = "save_cover_type";
constexpr int kThumbnailSize = 120;
}  // namespace

AlbumCoverManager::AlbumCoverManager(const SharedPtr<NetworkAccessManager> network,
                                     const SharedPtr<CollectionBackend> collection_backend,
                                     const SharedPtr<TaggerClient> tagger_client,
                                     const SharedPtr<AlbumCoverLoader> albumcover_loader,
                                     const SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader,
                                     const SharedPtr<CoverProviders> cover_providers,
                                     const SharedPtr<StreamingServices> streaming_services,
                                     QMainWindow *mainwindow, QWidget *parent)
    : QMainWindow(parent),
      ui_(new Ui_CoverManager),
      mainwindow_(mainwindow),
      network_(network),
      collection_backend_(collection_backend),
      tagger_client_(tagger_client),
      albumcover_loader_(albumcover_loader),
      cover_providers_(cover_providers),
      album_cover_choice_controller_(new AlbumCoverChoiceController(this)),
      timer_album_cover_load_(new QTimer(this)),
      filter_all_(nullptr),
      filter_with_covers_(nullptr),
      filter_without_covers_(nullptr),
      cover_fetcher_(new AlbumCoverFetcher(cover_providers, network, this)),
      cover_export_(nullptr),
      cover_exporter_(new AlbumCoverExporter(tagger_client_, this)),
      artist_icon_(IconLoader::Load(u"folder-sound"_s)),
      all_artists_icon_(IconLoader::Load(u"library-music"_s)),
      image_nocover_thumbnail_(ImageUtils::GenerateNoCoverImage(QSize(120, 120), devicePixelRatio())),
      icon_nocover_item_(QPixmap::fromImage(image_nocover_thumbnail_)),
      context_menu_(new QMenu(this)),
      progress_bar_(new QProgressBar(this)),
      abort_progress_(new QPushButton(this)),
      jobs_(0),
      exiting_(false),
      all_artists_(nullptr),
      listed_artist_(nullptr),
      artist_change_pending_(false) {

  ui_->setupUi(this);
  ui_->albums->set_cover_manager(this);

  timer_album_cover_load_->setSingleShot(false);
  timer_album_cover_load_->setInterval(10ms);
  QObject::connect(timer_album_cover_load_, &QTimer::timeout, this, &AlbumCoverManager::LoadAlbumCovers);

  // Icons
  ui_->action_fetch->setIcon(IconLoader::Load(u"download"_s));
  ui_->export_covers->setIcon(IconLoader::Load(u"document-save"_s));
  ui_->view->setIcon(IconLoader::Load(u"view-choose"_s));
  ui_->button_fetch->setIcon(IconLoader::Load(u"download"_s));
  ui_->action_add_to_playlist->setIcon(IconLoader::Load(u"media-playback-start"_s));
  ui_->action_load->setIcon(IconLoader::Load(u"media-playback-start"_s));

  album_cover_choice_controller_->Init(network, tagger_client, collection_backend, albumcover_loader, current_albumcover_loader, cover_providers, streaming_services);

  cover_export_ = new AlbumCoverExport(this);

  // Set up the status bar
  statusBar()->addPermanentWidget(progress_bar_);
  statusBar()->addPermanentWidget(abort_progress_);
  progress_bar_->hide();
  abort_progress_->hide();
  abort_progress_->setText(tr("Abort"));
  QObject::connect(abort_progress_, &QPushButton::clicked, this, &AlbumCoverManager::AbortRequests);

  ui_->albums->setAttribute(Qt::WA_MacShowFocusRect, false);
  ui_->artists->setAttribute(Qt::WA_MacShowFocusRect, false);

  QShortcut *close = new QShortcut(QKeySequence::Close, this);
  QObject::connect(close, &QShortcut::activated, this, &AlbumCoverManager::close);

  EnableCoversButtons();

}

AlbumCoverManager::~AlbumCoverManager() {

  CancelRequests();
  delete ui_;

}

void AlbumCoverManager::Init() {

  // View menu
  QActionGroup *filter_group = new QActionGroup(this);
  filter_all_ = filter_group->addAction(tr("All albums"));
  filter_with_covers_ = filter_group->addAction(tr("Albums with covers"));
  filter_without_covers_ = filter_group->addAction(tr("Albums without covers"));
  filter_all_->setCheckable(true);
  filter_with_covers_->setCheckable(true);
  filter_without_covers_->setCheckable(true);
  filter_group->setExclusive(true);
  filter_all_->setChecked(true);

  QMenu *view_menu = new QMenu(this);
  view_menu->addActions(filter_group->actions());

  ui_->view->setMenu(view_menu);

  // Context menu

  QList<QAction*> actions = album_cover_choice_controller_->GetAllActions();

  QObject::connect(album_cover_choice_controller_, &AlbumCoverChoiceController::Error, this, &AlbumCoverManager::Error);
  QObject::connect(album_cover_choice_controller_->cover_from_file_action(), &QAction::triggered, this, &AlbumCoverManager::LoadCoverFromFile);
  QObject::connect(album_cover_choice_controller_->cover_to_file_action(), &QAction::triggered, this, &AlbumCoverManager::SaveCoverToFile);
  QObject::connect(album_cover_choice_controller_->cover_from_url_action(), &QAction::triggered, this, &AlbumCoverManager::LoadCoverFromURL);
  QObject::connect(album_cover_choice_controller_->search_for_cover_action(), &QAction::triggered, this, &AlbumCoverManager::SearchForCover);
  QObject::connect(album_cover_choice_controller_->unset_cover_action(), &QAction::triggered, this, &AlbumCoverManager::UnsetCover);
  QObject::connect(album_cover_choice_controller_->clear_cover_action(), &QAction::triggered, this, &AlbumCoverManager::ClearCover);
  QObject::connect(album_cover_choice_controller_->delete_cover_action(), &QAction::triggered, this, &AlbumCoverManager::DeleteCover);
  QObject::connect(album_cover_choice_controller_->show_cover_action(), &QAction::triggered, this, &AlbumCoverManager::ShowCover);

  QObject::connect(cover_exporter_, &AlbumCoverExporter::AlbumCoversExportUpdate, this, &AlbumCoverManager::UpdateExportStatus);

  context_menu_->addActions(actions);
  context_menu_->insertAction(album_cover_choice_controller_->search_for_cover_action(), ui_->action_fetch);
  context_menu_->addSeparator();
  context_menu_->addAction(ui_->action_load);
  context_menu_->addAction(ui_->action_add_to_playlist);

  ui_->albums->installEventFilter(this);

  // Connections
  QObject::connect(ui_->artists, &QListWidget::currentItemChanged, this, &AlbumCoverManager::ArtistChanged);
  QObject::connect(ui_->filter, &SearchField::textChanged, this, &AlbumCoverManager::UpdateFilter);
  QObject::connect(filter_group, &QActionGroup::triggered, this, &AlbumCoverManager::UpdateFilter);
  QObject::connect(ui_->view, &QToolButton::clicked, ui_->view, &QToolButton::showMenu);
  QObject::connect(ui_->button_fetch, &QPushButton::clicked, this, &AlbumCoverManager::FetchAlbumCovers);
  QObject::connect(ui_->export_covers, &QPushButton::clicked, this, &AlbumCoverManager::ExportCovers);
  QObject::connect(cover_fetcher_, &AlbumCoverFetcher::AlbumCoverFetched, this, &AlbumCoverManager::AlbumCoverFetched);
  QObject::connect(ui_->action_fetch, &QAction::triggered, this, &AlbumCoverManager::FetchSingleCover);
  QObject::connect(ui_->albums, &QListWidget::doubleClicked, this, &AlbumCoverManager::AlbumDoubleClicked);
  QObject::connect(ui_->action_add_to_playlist, &QAction::triggered, this, &AlbumCoverManager::AddSelectedToPlaylist);
  QObject::connect(ui_->action_load, &QAction::triggered, this, &AlbumCoverManager::LoadSelectedToPlaylist);

  // Restore settings
  Settings s;
  s.beginGroup(kSettingsGroup);

  if (s.contains(kGeometry)) {
    restoreGeometry(s.value(kGeometry).toByteArray());
  }

  if (!s.contains(kSplitterState) || !ui_->splitter->restoreState(s.value(kSplitterState).toByteArray())) {
    // Sensible default size for the artists view
    ui_->splitter->setSizes(QList<int>() << 200 << width() - 200);
  }

  s.endGroup();

  QObject::connect(&*albumcover_loader_, &AlbumCoverLoader::AlbumCoverLoaded, this, &AlbumCoverManager::AlbumCoverLoaded);
  QObject::connect(&*collection_backend_, &CollectionBackend::AlbumArtChanged, this, &AlbumCoverManager::CollectionAlbumArtChanged);
  QObject::connect(&*collection_backend_, &CollectionBackend::SongsChanged, this, &AlbumCoverManager::CollectionSongsChanged);

  ui_->albums->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
  ui_->albums->verticalScrollBar()->setSingleStep(20);

}

// The settings can be changed while the window is open.
// Which cover is shown, and whether an album has a cover, depends on the cover types, so the thumbnails are loaded again when they changed.
void AlbumCoverManager::ReloadSettings() {

  album_cover_choice_controller_->ReloadSettings();

  const AlbumCoverLoaderOptions::Types cover_types = AlbumCoverLoaderOptions::LoadTypes();
  if (cover_types == cover_types_) return;
  cover_types_ = cover_types;

  for (int i = 0; i < ui_->albums->count(); ++i) {
    AlbumItem *album_item = static_cast<AlbumItem*>(ui_->albums->item(i));
    if (album_item->data(Role_ArtEmbedded).toBool() || !album_item->data(Role_ArtAutomatic).toUrl().isEmpty() || !album_item->data(Role_ArtManual).toUrl().isEmpty()) {
      album_item->setData(Role_CoverLoaded, false);
      QueueAlbumCoverLoad(album_item);
    }
  }

  UpdateFilter();

}

void AlbumCoverManager::showEvent(QShowEvent *e) {

  if (!e->spontaneous()) {
    LoadGeometry();
    ReloadSettings();
    Reset();
  }

  QMainWindow::showEvent(e);

}

// Asks whether to stop fetching or exporting covers.
// Pressing Escape or closing the question continues, otherwise the abort button would be used, since it's the only button with the reject role.
bool AlbumCoverManager::ConfirmStop(const QString &text) {

  ScopedPtr<QMessageBox> message_box(new QMessageBox(QMessageBox::Question, tr("Really cancel?"), text, QMessageBox::Abort, this));
  QPushButton *button_continue = message_box->addButton(tr("Don't stop!"), QMessageBox::AcceptRole);
  message_box->setEscapeButton(button_continue);

  return message_box->exec() == QMessageBox::Abort;

}

void AlbumCoverManager::closeEvent(QCloseEvent *e) {

  if (!exiting_ && !cover_fetching_tasks_.isEmpty() && !ConfirmStop(tr("Closing this window will stop searching for album covers."))) {
    e->ignore();
    return;
  }

  SaveSettings();

  // Cancel any outstanding requests
  CancelRequests();

  // The window is also closed when quitting, while a dialog for the albums of the context menu can still be answered, then nothing is done with the albums.
  context_menu_items_.clear();
  listed_artist_ = nullptr;
  ui_->artists->clear();
  album_items_.clear();
  ui_->albums->clear();

  QMainWindow::closeEvent(e);

}

// Stops fetching covers and closes the window without asking, the application is exiting.
void AlbumCoverManager::Exit() {

  exiting_ = true;
  AbortRequests();
  if (isVisible()) {
    close();
  }

}

void AlbumCoverManager::LoadGeometry() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  if (s.contains(kGeometry)) {
    restoreGeometry(s.value(kGeometry).toByteArray());
  }
  if (s.contains(kSplitterState)) {
    ui_->splitter->restoreState(s.value(kSplitterState).toByteArray());
  }
  else {
    // Sensible default size for the artists view
    ui_->splitter->setSizes(QList<int>() << 200 << width() - 200);
  }
  s.endGroup();

  // Center the window on the same screen as the mainwindow.
  Utilities::CenterWidgetOnScreen(mainwindow_->screen(), this);

}

void AlbumCoverManager::SaveSettings() {

  Settings s;
  s.beginGroup(kSettingsGroup);
  s.setValue(kGeometry, saveGeometry());
  s.setValue(kSplitterState, ui_->splitter->saveState());
  s.setValue(kSaveCoverType, static_cast<int>(album_cover_choice_controller_->get_save_album_cover_type()));
  s.endGroup();

}

void AlbumCoverManager::CancelRequests() {

  albumcover_loader_->CancelTasks(QSet<quint64>(cover_loading_tasks_.keyBegin(), cover_loading_tasks_.keyEnd()));
  cover_loading_pending_.clear();
  cover_loading_tasks_.clear();
  // The covers being saved are still saved, and the collection is updated, but the albums are cleared.
  for (CoverSave &cover_save : cover_saves_) {
    cover_save.album_item = nullptr;
  }

  AbortRequests();

}

// Aborts fetching and exporting covers, the thumbnails are still loaded, since whether the albums have covers is only known when they are loaded.
void AlbumCoverManager::AbortRequests() {

  cover_exporter_->Cancel();

  cover_fetching_tasks_.clear();
  cover_fetcher_->Clear();
  progress_bar_->hide();
  abort_progress_->hide();
  statusBar()->clearMessage();
  EnableCoversButtons();

}

static bool CompareNocase(const QString &left, const QString &right) {
  return QString::localeAwareCompare(left, right) < 0;
}

static bool CompareAlbumNameNocase(const CollectionBackend::Album &left, const CollectionBackend::Album &right) {
  return CompareNocase(left.album, right.album);
}

void AlbumCoverManager::Reset() {

  EnableCoversButtons();

  listed_artist_ = nullptr;
  ui_->artists->clear();
  all_artists_ = new QListWidgetItem(all_artists_icon_, tr("All artists"), ui_->artists, All_Artists);
  new AlbumItem(artist_icon_, tr("Various artists"), ui_->artists, Various_Artists);

  QStringList artists = collection_backend_->GetAllArtistsWithAlbums();
  std::stable_sort(artists.begin(), artists.end(), CompareNocase);

  for (const QString &artist : std::as_const(artists)) {
    if (artist.isEmpty()) continue;
    new QListWidgetItem(artist_icon_, artist, ui_->artists, Specific_Artist);
  }

}

void AlbumCoverManager::EnableCoversButtons() {
  ui_->button_fetch->setEnabled(cover_providers_->HasAnyProviders());
  ui_->export_covers->setEnabled(true);
}

// Covers are either fetched or exported, since both use the progress bar and the abort button.
void AlbumCoverManager::DisableCoversButtons() {
  ui_->button_fetch->setEnabled(false);
  ui_->export_covers->setEnabled(false);
}

// Fetching and exporting covers is stopped when the albums of another artist are listed, so the user is asked first.
// The question is shown from the event loop, since the artist list is still handling the mouse or key press here, and would select the new artist after the previous artist was selected again.
void AlbumCoverManager::ArtistChanged(QListWidgetItem *current) {

  if (!current || current == listed_artist_) return;

  // The buttons are disabled while fetching or exporting covers.
  if (ui_->export_covers->isEnabled()) {
    ListAlbums(current);
  }
  else if (!artist_change_pending_) {
    artist_change_pending_ = true;
    QMetaObject::invokeMethod(this, &AlbumCoverManager::ConfirmArtistChange, Qt::QueuedConnection);
  }

}

// The covers can be finished before or while the user is asked, and the window can be closed while the user is asked, when the application is exiting.
void AlbumCoverManager::ConfirmArtistChange() {

  bool change_artist = true;
  if (ui_->artists->currentItem() && ui_->artists->currentItem() != listed_artist_ && !ui_->export_covers->isEnabled()) {
    change_artist = ConfirmStop(cover_fetching_tasks_.isEmpty() ? tr("Selecting another artist will stop exporting album covers.") : tr("Selecting another artist will stop searching for album covers."));
  }
  artist_change_pending_ = false;

  QListWidgetItem *current = ui_->artists->currentItem();
  if (!current || current == listed_artist_) return;

  if (change_artist) {
    ListAlbums(current);
  }
  else {
    ui_->artists->setCurrentItem(listed_artist_);
  }

}

void AlbumCoverManager::ListAlbums(QListWidgetItem *current) {

  listed_artist_ = current;

  album_items_.clear();
  ui_->albums->clear();
  context_menu_items_.clear();
  CancelRequests();

  // Get the list of albums.  How we do it depends on what thing we have selected in the artist list.
  CollectionBackend::AlbumList albums;
  switch (current->type()) {
    case Various_Artists: albums = collection_backend_->GetCompilationAlbums(); break;
    case Specific_Artist: albums = collection_backend_->GetAlbumsByArtist(current->text()); break;
    case All_Artists:
    default:              albums = collection_backend_->GetAllAlbums(); break;
  }

  // Sort by album name.  The list is already sorted by sqlite but it was done case sensitively.
  std::stable_sort(albums.begin(), albums.end(), CompareAlbumNameNocase);

  for (const CollectionBackend::Album &album_info : std::as_const(albums)) {

    // Don't show songs without an album, obviously
    if (album_info.album.isEmpty()) continue;

    const QString album_name = CollectionModel::PrettyAlbumDisc(album_info.album, album_info.disc);
    // Compilations and albums without an artist have no album artist.
    const QString artist_album_name = album_info.album_artist.isEmpty() ? album_name : QString(album_info.album_artist + " - "_L1 + album_name);

    AlbumItem *album_item = new AlbumItem(icon_nocover_item_, current->type() == Specific_Artist ? album_name : artist_album_name, ui_->albums);
    album_item->setData(Role_AlbumArtist, album_info.album_artist);
    album_item->setData(Role_CoverAlbumArtist, album_info.cover_albumartist);
    album_item->setData(Role_Compilation, album_info.compilation);
    album_item->setData(Role_Album, album_info.album);
    album_item->setData(Role_Disc, album_info.disc);
    album_item->setData(Role_Filetype, QVariant::fromValue(album_info.filetype));
    album_item->setData(Role_CuePath, album_info.cue_path);
    album_item->setData(Qt::TextAlignmentRole, QVariant(Qt::AlignTop | Qt::AlignHCenter));
    album_item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled | Qt::ItemIsDragEnabled);
    album_item->urls = album_info.urls;
    album_items_.insert(AlbumKey(album_item), album_item);

    album_item->setToolTip(artist_album_name);

    album_item->setData(Role_ArtEmbedded, album_info.art_embedded);
    album_item->setData(Role_ArtAutomatic, album_info.art_automatic);
    album_item->setData(Role_ArtManual, album_info.art_manual);
    album_item->setData(Role_ArtUnset, album_info.art_unset);

    if (album_info.art_embedded || !album_info.art_automatic.isEmpty() || !album_info.art_manual.isEmpty()) {
      QueueAlbumCoverLoad(album_item);
    }

  }

  UpdateFilter();

}

// The songs still have the same cover when an embedded cover was replaced, or a cover file was overwritten, so the thumbnails are always loaded again.
void AlbumCoverManager::CollectionAlbumArtChanged(const SongList &songs) {
  UpdateAlbumArt(songs, true);
}

void AlbumCoverManager::CollectionSongsChanged(const SongList &songs) {
  UpdateAlbumArt(songs, false);
}

// The covers can be changed while the window is open, like in the main window or the tag editor.
// A cover being fetched for an album is no longer needed when the cover was changed, it would otherwise replace the new cover.
void AlbumCoverManager::UpdateAlbumArt(const SongList &songs, const bool reload) {

  if (ui_->albums->count() == 0) return;

  QHash<QUrl, Song> songs_by_url;
  songs_by_url.reserve(songs.count());
  for (const Song &song : songs) {
    songs_by_url.insert(song.url(), song);
  }

  QList<AlbumItem*> changed_album_items;
  bool updated = false;
  for (int i = 0; i < ui_->albums->count(); ++i) {
    AlbumItem *album_item = static_cast<AlbumItem*>(ui_->albums->item(i));
    // The cover listed for the album is the cover of its first song.
    const QHash<QUrl, Song>::const_iterator it = songs_by_url.constFind(album_item->urls.constFirst());
    if (it == songs_by_url.constEnd()) continue;
    const Song &song = it.value();
    // The song can have been moved to another album since the albums were listed.
    if (song.album() != album_item->data(Role_Album).toString() || std::max(0, song.disc()) != std::max(0, album_item->data(Role_Disc).toInt())) continue;

    if (SetAlbumArt(album_item, song)) {
      changed_album_items << album_item;
    }
    else if (!reload) {
      continue;
    }
    updated = true;

    CancelAlbumCoverLoading(album_item);
    if (song.art_embedded() || !song.art_automatic().isEmpty() || !song.art_manual().isEmpty()) {
      album_item->setData(Role_CoverLoaded, false);
      QueueAlbumCoverLoad(album_item);
    }
    else {
      album_item->setData(Role_CoverLoaded, true);
      album_item->setIcon(icon_nocover_item_);
    }
  }
  if (!updated) return;

  CancelFetching(changed_album_items);
  UpdateFilter();

}

// Returns false when the album already has the same cover, like when the cover was changed here.
bool AlbumCoverManager::SetAlbumArt(AlbumItem *album_item, const Song &song) {

  if (album_item->data(Role_ArtEmbedded).toBool() == song.art_embedded() &&
      album_item->data(Role_ArtAutomatic).toUrl() == song.art_automatic() &&
      album_item->data(Role_ArtManual).toUrl() == song.art_manual() &&
      album_item->data(Role_ArtUnset).toBool() == song.art_unset()) {
    return false;
  }

  album_item->setData(Role_ArtEmbedded, song.art_embedded());
  album_item->setData(Role_ArtAutomatic, song.art_automatic());
  album_item->setData(Role_ArtManual, song.art_manual());
  album_item->setData(Role_ArtUnset, song.art_unset());

  return true;

}

void AlbumCoverManager::QueueAlbumCoverLoad(AlbumItem *album_item) {

  cover_loading_pending_.enqueue(album_item);

  if (!timer_album_cover_load_->isActive()) {
    timer_album_cover_load_->start();
  }

}

void AlbumCoverManager::LoadAlbumCovers() {

  if (cover_loading_pending_.isEmpty()) {
    if (timer_album_cover_load_->isActive()) {
      timer_album_cover_load_->stop();
    }
    return;
  }

  LoadAlbumCoverAsync(cover_loading_pending_.dequeue());

}

void AlbumCoverManager::LoadAlbumCoverAsync(AlbumItem *album_item) {

  AlbumCoverLoaderOptions cover_options(AlbumCoverLoaderOptions::Option::ScaledImage | AlbumCoverLoaderOptions::Option::PadScaledImage);
  cover_options.types = cover_types_;
  cover_options.desired_scaled_size = QSize(kThumbnailSize, kThumbnailSize);
  cover_options.device_pixel_ratio = devicePixelRatioF();
  CancelAlbumCoverLoading(album_item);
  album_item->setData(Role_CoverLoaded, false);
  quint64 cover_load_id = albumcover_loader_->LoadImageAsync(cover_options, album_item->data(Role_ArtEmbedded).toBool(), album_item->data(Role_ArtAutomatic).toUrl(), album_item->data(Role_ArtManual).toUrl(), album_item->data(Role_ArtUnset).toBool(), album_item->urls.constFirst());
  cover_loading_tasks_.insert(cover_load_id, album_item);

}

// Cancels loading the thumbnail of the album, a thumbnail which was loaded before the cover was changed would show the old cover.
void AlbumCoverManager::CancelAlbumCoverLoading(AlbumItem *album_item) {

  cover_loading_pending_.removeAll(album_item);

  QSet<quint64> ids;
  for (QMap<quint64, AlbumItem*>::iterator it = cover_loading_tasks_.begin(); it != cover_loading_tasks_.end();) {
    if (it.value() == album_item) {
      ids << it.key();
      it = cover_loading_tasks_.erase(it);
    }
    else {
      ++it;
    }
  }

  if (!ids.isEmpty()) {
    albumcover_loader_->CancelTasks(ids);
  }

}

void AlbumCoverManager::AlbumCoverLoaded(const quint64 id, const AlbumCoverLoaderResult &result) {

  if (!cover_loading_tasks_.contains(id)) return;

  AlbumItem *album_item = cover_loading_tasks_.take(id);
  album_item->setData(Role_CoverLoaded, true);

  if (!result.success || result.image_scaled.isNull() || result.type == AlbumCoverLoaderResult::Type::Unset) {
    album_item->setIcon(icon_nocover_item_);
  }
  else {
    album_item->setIcon(QPixmap::fromImage(result.image_scaled));
  }

  UpdateFilter();

}

// This is called for each thumbnail which is loaded, so the albums are only hidden or shown when that changes, since the view lays out all the albums again each time, also when nothing changed.
void AlbumCoverManager::UpdateFilter() {

  const QString filter = ui_->filter->text().toLower();
  const bool hide_with_covers = filter_without_covers_->isChecked();
  const bool hide_without_covers = filter_with_covers_->isChecked();

  HideCovers hide_covers = HideCovers::None;
  if (hide_with_covers) {
    hide_covers = HideCovers::WithCovers;
  }
  else if (hide_without_covers) {
    hide_covers = HideCovers::WithoutCovers;
  }

  qint32 total_count = 0;
  qint32 without_cover = 0;

  for (int i = 0; i < ui_->albums->count(); ++i) {
    AlbumItem *album_item = static_cast<AlbumItem*>(ui_->albums->item(i));
    bool should_hide = ShouldHide(*album_item, filter, hide_covers);
    if (album_item->isHidden() != should_hide) {
      album_item->setHidden(should_hide);
    }

    if (!should_hide) {
      ++total_count;
      if (!ItemHasCover(*album_item)) {
        ++without_cover;
      }
    }
  }

  ui_->total_albums->setText(QString::number(total_count));
  ui_->without_cover->setText(QString::number(without_cover));

}

bool AlbumCoverManager::ShouldHide(const AlbumItem &album_item, const QString &filter, const HideCovers hide_covers) const {

  bool has_cover = ItemHasCover(album_item);
  if (hide_covers == HideCovers::WithCovers && has_cover) {
    return true;
  }
  else if (hide_covers == HideCovers::WithoutCovers && !has_cover) {
    return true;
  }

  if (filter.isEmpty()) {
    return false;
  }

  const QStringList query = filter.split(u' ');
  for (const QString &s : query) {
    bool in_text = album_item.text().contains(s, Qt::CaseInsensitive);
    bool in_albumartist = album_item.data(Role_AlbumArtist).toString().contains(s, Qt::CaseInsensitive);
    if (!in_text && !in_albumartist) {
      return true;
    }
  }

  return false;

}

// Albums where the user has unset the cover should have no cover, so they are skipped, the cover can still be fetched from the context menu.
void AlbumCoverManager::FetchAlbumCovers() {

  QList<AlbumItem*> album_items;
  for (int i = 0; i < ui_->albums->count(); ++i) {
    AlbumItem *album_item = static_cast<AlbumItem*>(ui_->albums->item(i));
    if (album_item->isHidden()) continue;
    if (album_item->data(Role_ArtUnset).toBool() || ItemHasCover(*album_item)) continue;
    album_items << album_item;
  }

  FetchCovers(album_items, true);

}

// An album is listed once for each disc and file type, but these are not part of the search, so the cover is only searched for once, and set for all the items of the album.
void AlbumCoverManager::FetchCovers(const QList<AlbumItem*> &album_items, const bool batch) {

  // The covers fetched before were finished or aborted, so the count and the statistics start from the beginning, otherwise the covers are added to the covers being fetched.
  if (cover_fetching_tasks_.isEmpty()) {
    jobs_ = 0;
    fetch_statistics_ = CoverSearchStatistics();
  }

  QHash<std::pair<QString, QString>, quint64> ids;
  for (AlbumItem *album_item : album_items) {
    const QString albumartist = album_item->data(Role_AlbumArtist).toString();
    const QString album = Song::AlbumRemoveDiscMisc(album_item->data(Role_Album).toString());
    const std::pair<QString, QString> search = std::make_pair(albumartist, album);
    if (!ids.contains(search)) {
      ids.insert(search, cover_fetcher_->FetchAlbumCover(albumartist, album, QString(), batch));
      ++jobs_;
    }
    cover_fetching_tasks_[ids.value(search)] << album_item;
  }

  if (!cover_fetching_tasks_.isEmpty()) DisableCoversButtons();

  progress_bar_->setMaximum(jobs_);
  progress_bar_->show();
  abort_progress_->show();
  UpdateStatusText();

}

// Stops fetching covers for the albums, when the user changed the cover while it was fetched, the fetched cover would otherwise replace it.
// The albums are no longer included in the progress.
void AlbumCoverManager::CancelFetching(const QList<AlbumItem*> &album_items) {

  if (cover_fetching_tasks_.isEmpty()) return;

  const QSet<AlbumItem*> unique_album_items(album_items.begin(), album_items.end());
  bool canceled = false;
  for (QMap<quint64, QList<AlbumItem*>>::iterator it = cover_fetching_tasks_.begin(); it != cover_fetching_tasks_.end();) {
    it.value().removeIf([&unique_album_items](AlbumItem *album_item) { return unique_album_items.contains(album_item); });
    // The cover is still fetched for the other items of the album.
    if (!it.value().isEmpty()) {
      ++it;
      continue;
    }
    cover_fetcher_->Cancel(it.key());
    it = cover_fetching_tasks_.erase(it);
    --jobs_;
    canceled = true;
  }
  if (!canceled) return;

  // Nothing was fetched, so there are no statistics to show.
  if (jobs_ == 0) {
    AbortRequests();
    return;
  }

  if (cover_fetching_tasks_.isEmpty()) EnableCoversButtons();
  progress_bar_->setMaximum(jobs_);
  UpdateStatusText();

}

void AlbumCoverManager::AlbumCoverFetched(const quint64 id, const AlbumCoverImageResult &result, const CoverSearchStatistics &statistics) {

  if (!cover_fetching_tasks_.contains(id)) return;

  const QList<AlbumItem*> album_items = cover_fetching_tasks_.take(id);
  if (!result.image.isNull()) {
    for (AlbumItem *album_item : album_items) {
      SaveAndSetCover(album_item, result);
    }
  }

  if (cover_fetching_tasks_.isEmpty()) {
    EnableCoversButtons();
  }

  fetch_statistics_ += statistics;
  UpdateStatusText();

}

void AlbumCoverManager::UpdateStatusText() {

  QString message = tr("Got %1 covers out of %2 (%3 failed)").arg(fetch_statistics_.chosen_images_).arg(jobs_).arg(fetch_statistics_.missing_images_);

  if (fetch_statistics_.bytes_transferred_ > 0) {
    message += ", "_L1 + tr("%1 transferred").arg(Utilities::PrettySize(fetch_statistics_.bytes_transferred_));
  }

  statusBar()->showMessage(message);
  progress_bar_->setValue(static_cast<int>(fetch_statistics_.chosen_images_ + fetch_statistics_.missing_images_));

  if (cover_fetching_tasks_.isEmpty()) {
    QTimer::singleShot(2000, statusBar(), &QStatusBar::clearMessage);
    progress_bar_->hide();
    abort_progress_->hide();

    CoverSearchStatisticsDialog *dialog = new CoverSearchStatisticsDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->Show(fetch_statistics_);

    jobs_ = 0;
  }

}

// Returns the selected albums which are shown, albums stay selected when they are hidden by the filter, but nothing should be done with albums the user can't see.
QList<QListWidgetItem*> AlbumCoverManager::SelectedAlbumItems() const {

  QList<QListWidgetItem*> list_widget_items = ui_->albums->selectedItems();
  list_widget_items.removeIf([](const QListWidgetItem *list_widget_item) { return list_widget_item->isHidden(); });

  return list_widget_items;

}

QModelIndexList AlbumCoverManager::SelectedAlbumIndexes() const {

  const QList<QListWidgetItem*> list_widget_items = SelectedAlbumItems();
  QModelIndexList indexes;
  indexes.reserve(list_widget_items.count());
  for (const QListWidgetItem *list_widget_item : list_widget_items) {
    indexes << ui_->albums->indexFromItem(list_widget_item);
  }

  return indexes;

}

// A cover which couldn't be loaded, like a cover file which was deleted, is shown as no cover, but it's still set for the album, so it can be unset and cleared.
bool AlbumCoverManager::eventFilter(QObject *obj, QEvent *e) {

  if (obj == ui_->albums && e->type() == QEvent::ContextMenu) {
    context_menu_items_ = SelectedAlbumItems();
    if (context_menu_items_.isEmpty()) return QMainWindow::eventFilter(obj, e);

    bool some_with_covers = false;
    bool some_unset = false;
    bool some_not_unset = false;
    bool some_with_art = false;

    for (QListWidgetItem *list_widget_item : std::as_const(context_menu_items_)) {
      AlbumItem *album_item = static_cast<AlbumItem*>(list_widget_item);
      if (ItemHasCover(*album_item)) some_with_covers = true;
      if (album_item->data(Role_ArtUnset).toBool()) {
        some_unset = true;
      }
      else {
        some_not_unset = true;
      }
      if (album_item->data(Role_ArtEmbedded).toBool() || !album_item->data(Role_ArtAutomatic).toUrl().isEmpty() || !album_item->data(Role_ArtManual).toUrl().isEmpty()) {
        some_with_art = true;
      }
    }

    album_cover_choice_controller_->show_cover_action()->setEnabled(some_with_covers && context_menu_items_.size() == 1);
    album_cover_choice_controller_->cover_to_file_action()->setEnabled(some_with_covers && context_menu_items_.size() == 1);
    album_cover_choice_controller_->cover_from_file_action()->setEnabled(context_menu_items_.size() == 1);
    album_cover_choice_controller_->cover_from_url_action()->setEnabled(context_menu_items_.size() == 1);
    album_cover_choice_controller_->search_for_cover_action()->setEnabled(cover_providers_->HasAnyProviders());
    // The buttons are disabled while exporting too, more covers can be fetched while fetching covers, but not while exporting.
    ui_->action_fetch->setEnabled(cover_providers_->HasAnyProviders() && (ui_->export_covers->isEnabled() || !cover_fetching_tasks_.isEmpty()));
    album_cover_choice_controller_->unset_cover_action()->setEnabled(some_with_covers || some_not_unset);
    album_cover_choice_controller_->clear_cover_action()->setEnabled(some_with_covers || some_with_art || some_unset);
    album_cover_choice_controller_->delete_cover_action()->setEnabled(some_with_covers);

    QContextMenuEvent *context_menu_event = static_cast<QContextMenuEvent*>(e);
    context_menu_->popup(context_menu_event->globalPos());
    return true;
  }

  return QMainWindow::eventFilter(obj, e);

}

// Returns the selected element in form of a Song ready to be used by AlbumCoverChoiceController or invalid song if there's nothing or multiple elements selected.
Song AlbumCoverManager::GetSingleSelectionAsSong() {
  return context_menu_items_.size() != 1 ? Song() : AlbumItemAsSong(context_menu_items_.value(0));
}

// Returns the first of the selected elements in form of a Song ready to be used by AlbumCoverChoiceController or invalid song if there's nothing selected.
Song AlbumCoverManager::GetFirstSelectedAsSong() {
  return context_menu_items_.isEmpty() ? Song() : AlbumItemAsSong(context_menu_items_.value(0));
}

// Compilations are listed without an album artist, but the song has it, so the cover is saved with the same filename as the songs of the compilation use.
Song AlbumCoverManager::AlbumItemAsSong(AlbumItem *album_item) {

  Song result(Song::Source::Collection);

  QString title = album_item->data(Role_Album).toString();
  QString artist_name = album_item->data(Role_AlbumArtist).toString();
  if (!artist_name.isEmpty()) {
    result.set_title(artist_name + " - "_L1 + title);
  }
  else {
    result.set_title(title);
  }

  result.set_artist(album_item->data(Role_AlbumArtist).toString());
  result.set_compilation(album_item->data(Role_Compilation).toBool());
  result.set_albumartist(result.compilation() ? album_item->data(Role_CoverAlbumArtist).toString() : artist_name);
  result.set_album(album_item->data(Role_Album).toString());
  result.set_disc(album_item->data(Role_Disc).toInt());

  result.set_filetype(static_cast<Song::FileType>(album_item->data(Role_Filetype).toInt()));
  result.set_url(album_item->urls.constFirst());
  result.set_cue_path(album_item->data(Role_CuePath).toString());

  result.set_art_embedded(album_item->data(Role_ArtEmbedded).toBool());
  result.set_art_automatic(album_item->data(Role_ArtAutomatic).toUrl());
  result.set_art_manual(album_item->data(Role_ArtManual).toUrl());
  result.set_art_unset(album_item->data(Role_ArtUnset).toBool());

  // force validity
  result.set_valid(true);
  result.set_id(0);

  return result;

}

void AlbumCoverManager::ShowCover() {

  const Song song = GetSingleSelectionAsSong();
  if (!song.is_valid()) return;

  album_cover_choice_controller_->ShowCover(song);

}

void AlbumCoverManager::FetchSingleCover() {

  QList<AlbumItem*> album_items;
  album_items.reserve(context_menu_items_.count());
  for (QListWidgetItem *list_widget_item : std::as_const(context_menu_items_)) {
    album_items << static_cast<AlbumItem*>(list_widget_item);
  }

  FetchCovers(album_items, false);

}

// Returns the same key for all the items of a disc of an album, the parts are separated by a null character, which can't be in the tags.
QString AlbumCoverManager::AlbumKey(const AlbumItem *album_item) {

  return album_item->data(Role_AlbumArtist).toString() + QChar(u'\0') + album_item->data(Role_Album).toString() + QChar(u'\0') + QString::number(std::max(0, album_item->data(Role_Disc).toInt()));

}

// Returns all the items listed for the album, the album is listed once for each file type, and separately for CUE sheets, but the cover in the collection is changed for all of them.
QList<AlbumItem*> AlbumCoverManager::ItemsOfSameAlbum(AlbumItem *album_item) const {

  const QList<AlbumItem*> album_items = album_items_.values(AlbumKey(album_item));

  return album_items.isEmpty() ? QList<AlbumItem*>() << album_item : album_items;

}

void AlbumCoverManager::UpdateCoverInList(AlbumItem *album_item, const QUrl &cover_url) {

  const QList<AlbumItem*> album_items = ItemsOfSameAlbum(album_item);
  for (AlbumItem *same_album_item : album_items) {
    same_album_item->setData(Role_ArtManual, cover_url);
    same_album_item->setData(Role_ArtUnset, false);
    LoadAlbumCoverAsync(same_album_item);
  }

}

void AlbumCoverManager::RemoveCoverInList(AlbumItem *album_item, const bool art_unset) {

  const QList<AlbumItem*> album_items = ItemsOfSameAlbum(album_item);
  for (AlbumItem *same_album_item : album_items) {
    // The thumbnail of the removed cover could still be loading.
    CancelAlbumCoverLoading(same_album_item);
    same_album_item->setData(Role_CoverLoaded, true);
    same_album_item->setIcon(icon_nocover_item_);
    same_album_item->setData(Role_ArtEmbedded, false);
    same_album_item->setData(Role_ArtAutomatic, QUrl());
    same_album_item->setData(Role_ArtManual, QUrl());
    same_album_item->setData(Role_ArtUnset, art_unset);
  }

}

void AlbumCoverManager::LoadCoverFromFile() {

  Song song = GetSingleSelectionAsSong();
  if (!song.is_valid()) return;

  const AlbumCoverImageResult result = album_cover_choice_controller_->LoadImageFromFile(song);
  if (!result.image.isNull()) {
    SaveImageToAlbums(result);
  }

}

void AlbumCoverManager::SaveCoverToFile() {

  Song song = GetSingleSelectionAsSong();
  if (!song.is_valid()) return;

  // Load the image from disk
  AlbumCoverImageResult result;
  for (const AlbumCoverLoaderOptions::Type cover_type : std::as_const(cover_types_)) {
    switch (cover_type) {
      case AlbumCoverLoaderOptions::Type::Unset:
        if (song.art_unset()) {
          return;
        }
        break;
      case AlbumCoverLoaderOptions::Type::Embedded:
        if (song.art_embedded()) {
          const TaggerResult taggerclient_result = tagger_client_->LoadCoverDataBlocking(song.url().toLocalFile(), result.image_data);
          if (!taggerclient_result.success()) {
            qLog(Error) << "Could not load embedded art from" << song.url() << taggerclient_result.error_string();
          }
        }
        break;
      case AlbumCoverLoaderOptions::Type::Automatic:
        if (song.art_automatic_is_valid()) {
          result.image_data = Utilities::ReadDataFromFile(song.art_automatic().toLocalFile());
        }
        break;
      case AlbumCoverLoaderOptions::Type::Manual:
        if (song.art_manual_is_valid()) {
          result.image_data = Utilities::ReadDataFromFile(song.art_manual().toLocalFile());
        }
        break;
    }
    if (result.is_valid()) break;
  }

  if (!result.is_valid()) return;

  result.mime_type = Utilities::MimeTypeFromData(result.image_data);

  if (!result.image_data.isEmpty()) {
    result.image.loadFromData(result.image_data);
  }

  album_cover_choice_controller_->SaveCoverToFileManual(song, result);

}

void AlbumCoverManager::LoadCoverFromURL() {

  Song song = GetSingleSelectionAsSong();
  if (!song.is_valid()) return;

  const AlbumCoverImageResult result = album_cover_choice_controller_->LoadImageFromURL();
  if (result.is_valid()) {
    SaveImageToAlbums(result);
  }

}

void AlbumCoverManager::SearchForCover() {

  Song song = GetFirstSelectedAsSong();
  if (!song.is_valid()) return;

  const AlbumCoverImageResult result = album_cover_choice_controller_->SearchForImage(song);
  if (result.is_valid()) {
    SaveImageToAlbums(result);
  }

}

bool AlbumCoverManager::SaveEmbeddedCover(const AlbumItem *album_item) const {

  // Covers can't be embedded in all file types, and not in songs from CUE sheets.
  return album_cover_choice_controller_->get_save_album_cover_type() == CoverOptions::CoverType::Embedded &&
         Song::save_embedded_cover_supported(static_cast<Song::FileType>(album_item->data(Role_Filetype).toInt())) &&
         album_item->data(Role_CuePath).toString().isEmpty();

}

// When covers are embedded, but the cover can't be embedded for this album, it's saved to a file for the album instead, like when saving a cover for a song from the player.
// An embedded cover already in the files is shown before the cover file, and it can't be replaced, so it's no longer used, like when clearing the cover, without changing the files.
// The album item only has the embedded cover state of its first file, so this is done for all the files, and only for the files of this album, a copy of the album in another file type is listed as another album, and its embedded cover is still used.
void AlbumCoverManager::StopUsingEmbeddedCover(AlbumItem *album_item, Song &song) {

  if (album_cover_choice_controller_->get_save_album_cover_type() != CoverOptions::CoverType::Embedded) return;

  album_item->setData(Role_ArtEmbedded, false);
  album_cover_choice_controller_->SaveArtEmbeddedToSong(song, false, album_item->urls);

}

void AlbumCoverManager::SaveImageToAlbums(const AlbumCoverImageResult &result) {

  // The cover is saved once for each destination, so each album and disc has its own cover file in the cache, which is overwritten when the cover of that album and disc is changed.
  QMap<QString, QUrl> cover_urls;

  QList<AlbumItem*> changed_album_items;

  // Force the found cover on all of the selected items
  for (QListWidgetItem *list_widget_item : std::as_const(context_menu_items_)) {
    AlbumItem *album_item = static_cast<AlbumItem*>(list_widget_item);
    if (SaveEmbeddedCover(album_item)) {
      changed_album_items << album_item;
      SaveEmbeddedCoverToFiles(album_item, SaveTagCoverData(result.image_data, result.mime_type), !result.image_data.isEmpty());
      continue;
    }
    Song current_song = AlbumItemAsSong(album_item);
    QUrl album_cover_url = result.cover_url;
    if (!album_cover_url.isValid() || !album_cover_url.isLocalFile()) {
      const QString cover_filepath = album_cover_choice_controller_->CoverFilePath(current_song, result.cover_url);
      if (!cover_urls.contains(cover_filepath)) {
        cover_urls.insert(cover_filepath, album_cover_choice_controller_->SaveCoverToFileAutomatic(current_song, result));
      }
      album_cover_url = cover_urls.value(cover_filepath);
    }
    // Saving the cover failed, keep the existing cover instead of clearing it.
    if (album_cover_url.isEmpty()) continue;
    StopUsingEmbeddedCover(album_item, current_song);
    album_cover_choice_controller_->SaveArtManualToSong(current_song, album_cover_url);
    UpdateCoverInList(album_item, album_cover_url);
    changed_album_items << ItemsOfSameAlbum(album_item);
  }

  CancelFetching(changed_album_items);

}

void AlbumCoverManager::UnsetCover() {

  if (context_menu_items_.isEmpty()) return;

  QList<AlbumItem*> changed_album_items;

  // Force the 'none' cover on all of the selected items
  for (QListWidgetItem *list_widget_item : std::as_const(context_menu_items_)) {
    AlbumItem *album_item = static_cast<AlbumItem*>(list_widget_item);
    RemoveCoverInList(album_item, true);
    changed_album_items << ItemsOfSameAlbum(album_item);

    Song current_song = AlbumItemAsSong(album_item);
    album_cover_choice_controller_->UnsetAlbumCoverForSong(current_song);
  }

  CancelFetching(changed_album_items);
  UpdateFilter();

}

void AlbumCoverManager::ClearCover() {

  if (context_menu_items_.isEmpty()) return;

  QList<AlbumItem*> changed_album_items;

  // Force the 'none' cover on all of the selected items
  for (QListWidgetItem *list_widget_item : std::as_const(context_menu_items_)) {
    AlbumItem *album_item = static_cast<AlbumItem*>(list_widget_item);
    RemoveCoverInList(album_item, false);
    changed_album_items << ItemsOfSameAlbum(album_item);

    Song current_song = AlbumItemAsSong(album_item);
    album_cover_choice_controller_->ClearAlbumCoverForSong(current_song);
  }

  CancelFetching(changed_album_items);
  UpdateFilter();

}

void AlbumCoverManager::DeleteCover() {

  const QList<QListWidgetItem*> list_widget_items = context_menu_items_;
  SongList songs;
  std::optional<ConfirmedCoverFiles> confirmed_files;
  Q_FOREVER {
    songs.clear();
    songs.reserve(list_widget_items.count());
    for (QListWidgetItem *list_widget_item : list_widget_items) {
      songs << AlbumItemAsSong(static_cast<AlbumItem*>(list_widget_item));
    }
    // Ask once for all the albums, the cover files can be the user's own images.
    confirmed_files = album_cover_choice_controller_->ConfirmDeleteCover(songs);
    if (!confirmed_files) return;
    // The albums are cleared when another artist is selected.
    if (context_menu_items_ != list_widget_items) return;
    // The covers can change while the user is asked, like when a fetched cover is saved, then the user is asked again about the new covers.
    // Skipping only the changed albums is not enough, since an album can change to the cover of another album, which would then be deleted.
    bool covers_changed = false;
    for (qsizetype i = 0; i < list_widget_items.count(); ++i) {
      if (!AlbumItemAsSong(static_cast<AlbumItem*>(list_widget_items.value(i))).IsArtEqual(songs.at(i))) {
        covers_changed = true;
        break;
      }
    }
    if (!covers_changed) break;
  }

  // Albums can share a cover file, so none of the covers are deleted when a cover file of one of the albums changed.
  if (!album_cover_choice_controller_->CanDeleteCovers(songs, *confirmed_files)) return;

  QList<AlbumItem*> changed_album_items;
  for (qsizetype i = 0; i < list_widget_items.count(); ++i) {
    AlbumItem *album_item = static_cast<AlbumItem*>(list_widget_items.value(i));
    Song song = songs.at(i);
    // The album keeps the cover when a cover file changed since the user was asked, or deleting it failed.
    if (!album_cover_choice_controller_->DeleteCover(song, false, *confirmed_files, album_item->urls)) continue;
    // The thumbnail of the removed cover could still be loading.
    CancelAlbumCoverLoading(album_item);
    album_item->setData(Role_CoverLoaded, true);
    album_item->setIcon(icon_nocover_item_);
    album_item->setData(Role_ArtEmbedded, false);
    album_item->setData(Role_ArtManual, QUrl());
    album_item->setData(Role_ArtAutomatic, QUrl());
    ClearDeletedCoverFiles(album_item, songs.at(i));
    changed_album_items << album_item;
  }

  CancelFetching(changed_album_items);
  UpdateFilter();

}

// The album in another file type is listed as another album, it keeps its embedded cover, but the cover files can be the same.
void AlbumCoverManager::ClearDeletedCoverFiles(AlbumItem *album_item, const Song &song) {

  const QList<QUrl> art_urls = QList<QUrl>() << song.art_automatic() << song.art_manual();
  const QList<AlbumItem*> album_items = ItemsOfSameAlbum(album_item);
  for (AlbumItem *same_album_item : album_items) {
    bool cleared = false;
    for (const int role : {Role_ArtAutomatic, Role_ArtManual}) {
      const QUrl art_url = same_album_item->data(role).toUrl();
      if (art_url.isEmpty() || !art_urls.contains(art_url)) continue;
      same_album_item->setData(role, QUrl());
      cleared = true;
    }
    if (cleared) LoadAlbumCoverAsync(same_album_item);
  }

}

// Compilations and albums without an artist are both listed without an album artist, and can be listed as the same album, but only the compilations are listed for various artists.
// The songs of the album in another file type, or from CUE sheets, are listed as another album.
SongList AlbumCoverManager::GetSongsInAlbum(const QModelIndex &idx) const {

  SongList ret;

  QMutexLocker l(collection_backend_->db()->Mutex());
  QSqlDatabase db(collection_backend_->db()->Connect());

  CollectionQuery q(db, collection_backend_->songs_table());
  q.SetColumnSpec(Song::kRowIdColumnSpec);
  const QString albumartist = idx.data(Role_AlbumArtist).toString();
  q.AddAlbumRequirement(albumartist, idx.data(Role_Album).toString());
  if (!albumartist.isEmpty()) {
    q.AddCompilationRequirement(false);
  }
  else if (ui_->artists->currentItem() && ui_->artists->currentItem()->type() == Various_Artists) {
    q.AddCompilationRequirement(true);
  }
  q.AddDiscRequirement(idx.data(Role_Disc).toInt());
  q.SetOrderBy(u"disc, track, title"_s);

  if (!q.Exec()) return ret;

  const QString filetype = Song::TextForFiletype(static_cast<Song::FileType>(idx.data(Role_Filetype).toInt()));
  const bool has_cue = !idx.data(Role_CuePath).toString().isEmpty();
  while (q.Next()) {
    Song song;
    song.InitFromQuery(q, true);
    if (Song::TextForFiletype(song.filetype()) != filetype || song.cue_path().isEmpty() == has_cue) continue;
    ret << song;
  }
  return ret;

}

SongList AlbumCoverManager::GetSongsInAlbums(const QModelIndexList &indexes) const {

  SongList ret;
  for (const QModelIndex &idx : indexes) {
    ret << GetSongsInAlbum(idx);
  }
  return ret;

}

SongMimeData *AlbumCoverManager::GetMimeDataForAlbums(const QModelIndexList &indexes) const {

  SongList songs = GetSongsInAlbums(indexes);
  if (songs.isEmpty()) return nullptr;

  SongMimeData *mimedata = new SongMimeData;
  mimedata->backend = collection_backend_;
  mimedata->songs = songs;
  return mimedata;

}

void AlbumCoverManager::AlbumDoubleClicked(const QModelIndex &idx) {

  AlbumItem *album_item = static_cast<AlbumItem*>(idx.internalPointer());
  if (!album_item) return;
  album_cover_choice_controller_->ShowCover(AlbumItemAsSong(album_item));

}

void AlbumCoverManager::AddSelectedToPlaylist() {
  Q_EMIT AddToPlaylist(GetMimeDataForAlbums(SelectedAlbumIndexes()));
}

void AlbumCoverManager::LoadSelectedToPlaylist() {

  SongMimeData *mimedata = GetMimeDataForAlbums(SelectedAlbumIndexes());
  if (mimedata) {
    mimedata->clear_first_ = true;
    Q_EMIT AddToPlaylist(mimedata);
  }

}

void AlbumCoverManager::SaveAndSetCover(AlbumItem *album_item, const AlbumCoverImageResult &result) {

  if (SaveEmbeddedCover(album_item)) {
    // The cover is embedded from the cover file or from the image data.
    const bool art_embedded = (result.cover_url.isValid() && result.cover_url.isLocalFile()) || !result.image_data.isEmpty();
    SaveEmbeddedCoverToFiles(album_item, SaveTagCoverData(result.cover_url.isValid() ? result.cover_url.toLocalFile() : QString(), result.image_data, result.mime_type), art_embedded);
  }
  else {
    Song song = AlbumItemAsSong(album_item);
    QUrl cover_url;
    if (!result.cover_url.isEmpty() && result.cover_url.isValid() && result.cover_url.isLocalFile()) {
      cover_url = result.cover_url;
    }
    else if (!result.image_data.isEmpty() || !result.image.isNull()) {
      cover_url = album_cover_choice_controller_->SaveCoverToFileAutomatic(song, result);
    }

    if (cover_url.isEmpty()) return;

    StopUsingEmbeddedCover(album_item, song);

    // Save the image in the database, and show it for the current song
    album_cover_choice_controller_->SaveArtManualToSong(song, cover_url);

    // Update the icon in our list
    UpdateCoverInList(album_item, cover_url);
  }

}

void AlbumCoverManager::ExportCovers() {

  AlbumCoverExport::DialogResult result = cover_export_->Exec();

  if (result.cancelled_) {
    return;
  }

  cover_exporter_->SetDialogResult(result);
  cover_exporter_->SetCoverTypes(cover_types_);

  for (int i = 0; i < ui_->albums->count(); ++i) {
    AlbumItem *album_item = static_cast<AlbumItem*>(ui_->albums->item(i));

    // skip hidden and coverless albums
    if (album_item->isHidden() || !ItemHasCover(*album_item)) {
      continue;
    }

    cover_exporter_->AddExportRequest(AlbumItemAsSong(album_item));
  }

  if (cover_exporter_->request_count() > 0) {
    DisableCoversButtons();
    progress_bar_->setMaximum(cover_exporter_->request_count());
    progress_bar_->setValue(0);
    progress_bar_->show();
    abort_progress_->show();

    cover_exporter_->StartExporting();
  }
  else {
    QMessageBox msg;
    msg.setWindowTitle(tr("Export finished"));
    msg.setText(tr("No covers to export."));
    msg.exec();
  }

}

void AlbumCoverManager::UpdateExportStatus(const int exported, const int skipped, const int max) {

  progress_bar_->setValue(exported + skipped);

  QString message = tr("Exported %1 covers out of %2 (%3 skipped)").arg(exported).arg(max).arg(skipped);
  statusBar()->showMessage(message);

  // End of the current process
  if (exported + skipped >= max) {
    QTimer::singleShot(2000, statusBar(), &QStatusBar::clearMessage);

    progress_bar_->hide();
    abort_progress_->hide();
    EnableCoversButtons();

    QMessageBox msg;
    msg.setWindowTitle(tr("Export finished"));
    msg.setText(message);
    msg.exec();
  }

}

// Until the thumbnail is loaded, the album is checked for a cover instead of the thumbnail.
bool AlbumCoverManager::ItemHasCover(const AlbumItem &album_item) const {

  // The thumbnails are loaded in the background, until then the items show no cover, then albums with covers would be handled as albums without covers, like when fetching the missing covers, which replaces the covers.
  // The cover types are checked in the same order as when loading the thumbnail, an album without a cover is only handled as unset when that type is used before the other types.
  if (!album_item.data(Role_CoverLoaded).toBool()) {
    for (const AlbumCoverLoaderOptions::Type cover_type : std::as_const(cover_types_)) {
      switch (cover_type) {
        case AlbumCoverLoaderOptions::Type::Embedded:
          if (album_item.data(Role_ArtEmbedded).toBool()) return true;
          break;
        case AlbumCoverLoaderOptions::Type::Automatic:
          if (album_item.data(Role_ArtAutomatic).toUrl().isValid()) return true;
          break;
        case AlbumCoverLoaderOptions::Type::Manual:
          if (album_item.data(Role_ArtManual).toUrl().isValid()) return true;
          break;
        case AlbumCoverLoaderOptions::Type::Unset:
          if (album_item.data(Role_ArtUnset).toBool()) return false;
          break;
      }
    }
    return false;
  }

  // A cover which couldn't be loaded, like a cover file which was deleted, is missing.
  return album_item.icon().cacheKey() != icon_nocover_item_.cacheKey();

}

quint64 AlbumCoverManager::AddCoverSave(AlbumItem *album_item, const bool art_embedded) {

  const quint64 id = album_cover_choice_controller_->NextCoverSaveId();
  CoverSave &cover_save = cover_saves_[id];
  cover_save.album_item = album_item;
  cover_save.song = AlbumItemAsSong(album_item);
  cover_save.art_embedded = art_embedded;
  cover_save.pending_urls = album_item->urls;

  return id;

}

// Saves the cover in the files of the album, the collection is updated when the cover is saved, also when the album is no longer listed.
void AlbumCoverManager::SaveEmbeddedCoverToFiles(AlbumItem *album_item, const SaveTagCoverData &save_tag_cover_data, const bool art_embedded) {

  const quint64 id = AddCoverSave(album_item, art_embedded);
  const QList<QUrl> urls = album_item->urls;
  for (const QUrl &url : urls) {
    TaggerReplyPtr reply = tagger_client_->SaveCoverAsync(url.toLocalFile(), save_tag_cover_data);
    SharedPtr<QMetaObject::Connection> connection = make_shared<QMetaObject::Connection>();
    *connection = QObject::connect(&*reply, &TaggerReply::Finished, this, [this, reply, id, url, connection]() {
      SaveEmbeddedCoverFinished(reply, id, url);
      QObject::disconnect(*connection);
    });
  }

}

void AlbumCoverManager::SaveEmbeddedCoverFinished(TaggerReplyPtr reply, const quint64 id, const QUrl &url) {

  const QHash<quint64, CoverSave>::iterator it = cover_saves_.find(id);
  if (it == cover_saves_.end()) return;
  CoverSave &cover_save = it.value();

  // Only remove this save, the same file can be listed more than once.
  cover_save.pending_urls.removeOne(url);

  if (reply->success()) {
    if (!cover_save.saved_urls.contains(url)) {
      cover_save.saved_urls << url;
    }
  }
  else {
    Q_EMIT Error(tr("Could not save cover to file %1.").arg(url.toLocalFile()));
  }

  // The result is applied when all the files were saved, for the files the cover was saved to.
  if (!cover_save.pending_urls.isEmpty()) return;
  const CoverSave finished_cover_save = cover_saves_.take(id);
  if (finished_cover_save.saved_urls.isEmpty()) return;

  // The user removed the cover while it was saved.
  if (album_cover_choice_controller_->CoverRemovedSinceSave(finished_cover_save.song, id)) return;

  Song song = finished_cover_save.song;
  album_cover_choice_controller_->SaveArtEmbeddedToSong(song, finished_cover_save.art_embedded, finished_cover_save.saved_urls);

  AlbumItem *album_item = finished_cover_save.album_item;
  if (!album_item) return;
  album_item->setData(Role_ArtEmbedded, finished_cover_save.art_embedded);
  if (finished_cover_save.art_embedded) {
    // The cover listed for the album is the cover of its first song, which keeps the manual cover when saving to its file failed.
    if (finished_cover_save.saved_urls.contains(album_item->urls.constFirst())) {
      album_item->setData(Role_ArtManual, QUrl());
    }
    album_item->setData(Role_ArtUnset, false);
  }
  LoadAlbumCoverAsync(album_item);

}
