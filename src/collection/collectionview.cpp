/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QtGlobal>
#include <QWidget>
#include <QItemSelectionModel>
#include <QSortFilterProxyModel>
#include <QSet>
#include <QList>
#include <QMap>
#include <QMultiMap>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QMenu>
#include <QAction>
#include <QMessageBox>

#include "core/iconloader.h"
#include "core/musicstorage.h"
#include "core/filesystemmusicstorage.h"
#include "core/deletefiles.h"
#include "settings/settings.h"
#include "utilities/filemanagerutils.h"
#include "utilities/screenutils.h"
#include "collectionmanager.h"
#include "collectionbackend.h"
#include "collectiondirectorymodel.h"
#include "collectionitemdelegate.h"
#include "collectionmodel.h"
#include "collectionview.h"
#include "device/devicemanager.h"
#include "device/devicestatefiltermodel.h"
#include "songeditor/tageditor.h"
#include "songeditor/lyricseditor.h"
#include "dialogs/deleteconfirmationdialog.h"
#include "organize/organizedialog.h"
#include "organize/organizeerrordialog.h"
#include "constants/collectionsettings.h"
#include "widgets/expliciticon.h"

using std::make_unique;
using std::make_shared;
using namespace Qt::Literals::StringLiterals;

CollectionView::CollectionView(QWidget *parent)
    : CollectionTreeView(parent, -1),
      total_artist_count_(-1),
      total_album_count_(-1),
      action_organize_(nullptr),
      action_copy_to_device_(nullptr),
      action_edit_track_(nullptr),
      action_edit_tracks_(nullptr),
      action_edit_lyrics_(nullptr),
      action_rescan_songs_(nullptr),
      action_show_in_browser_(nullptr),
      action_show_in_various_(nullptr),
      action_no_show_in_various_(nullptr),
      action_delete_files_(nullptr),
      delete_files_(false) {

  setObjectName(QLatin1String(QObject::metaObject()->className()));

}

CollectionView::~CollectionView() = default;

void CollectionView::Init(const SharedPtr<TaskManager> task_manager,
                          const SharedPtr<TaggerClient> tagger_client,
                          const SharedPtr<NetworkAccessManager> network,
                          const SharedPtr<AlbumCoverLoader> albumcover_loader,
                          const SharedPtr<CurrentAlbumCoverLoader> current_albumcover_loader,
                          const SharedPtr<CoverProviders> cover_providers,
                          const SharedPtr<LyricsProviders> lyrics_providers,
                          const SharedPtr<CollectionManager> collection,
                          const SharedPtr<DeviceManager> device_manager,
                          const SharedPtr<StreamingServices> streaming_services) {

  task_manager_ = task_manager;
  tagger_client_ = tagger_client;
  network_ = network;
  albumcover_loader_ = albumcover_loader;
  current_albumcover_loader_ = current_albumcover_loader;
  cover_providers_ = cover_providers;
  lyrics_providers_ = lyrics_providers;
  collection_ = collection;
  device_manager_ = device_manager;
  streaming_services_ = streaming_services;
  backend_ = collection_->backend();
  SetCollectionModel(collection_->model());

  ReloadSettings();

}

void CollectionView::ReloadSettings() {

  Settings settings;
  settings.beginGroup(CollectionSettings::kSettingsGroup);
  SetAutoOpen(settings.value(CollectionSettings::kAutoOpen, CollectionSettings::kDefaultAutoOpen).toBool());
  delete_files_ = settings.value(CollectionSettings::kDeleteFiles, CollectionSettings::kDefaultDeleteFiles).toBool();
  settings.endGroup();

  if (CollectionItemDelegate *delegate = qobject_cast<CollectionItemDelegate*>(itemDelegate())) {
    delegate->set_show_explicit(ExplicitIcon::IsEnabled());
    viewport()->update();
  }

}

void CollectionView::TotalArtistCountUpdated(const int count) {

  total_artist_count_ = count;
  Q_EMIT TotalArtistCountUpdated_();

}

void CollectionView::TotalAlbumCountUpdated(const int count) {

  total_album_count_ = count;
  Q_EMIT TotalAlbumCountUpdated_();

}

QString CollectionView::EmptyTitleText() const {
  return tr("Your collection is empty!");
}

QString CollectionView::EmptyText() const {
  return tr("Click here to add some music");
}

void CollectionView::EmptyClicked() {
  Q_EMIT ShowSettingsDialog();
}

void CollectionView::AddContextMenuActions(QMenu *menu) {

  action_organize_ = menu->addAction(IconLoader::Load(u"edit-copy"_s), tr("Organize files..."), this, &CollectionView::Organize);
  action_copy_to_device_ = menu->addAction(IconLoader::Load(u"device"_s), tr("Copy to device..."), this, &CollectionView::CopyToDevice);
  action_delete_files_ = menu->addAction(IconLoader::Load(u"edit-delete"_s), tr("Delete from disk..."), this, &CollectionView::Delete);

  menu->addSeparator();
  action_edit_track_ = menu->addAction(IconLoader::Load(u"edit-rename"_s), tr("Edit track information..."), this, &CollectionView::EditTracks);
  action_edit_tracks_ = menu->addAction(IconLoader::Load(u"edit-rename"_s), tr("Edit tracks information..."), this, &CollectionView::EditTracks);
  action_edit_lyrics_ = menu->addAction(IconLoader::Load(u"view-media-lyrics"_s), tr("Edit lyrics..."), this, &CollectionView::EditLyrics);
  action_show_in_browser_ = menu->addAction(IconLoader::Load(u"document-open-folder"_s), tr("Show in file browser..."), this, &CollectionView::ShowInBrowser);

  menu->addSeparator();

  action_rescan_songs_ = menu->addAction(tr("Rescan song(s)"), this, &CollectionView::RescanSongs);

  menu->addSeparator();
  action_show_in_various_ = menu->addAction(tr("Show in various artists"), this, &CollectionView::ShowInVarious);
  action_no_show_in_various_ = menu->addAction(tr("Don't show in various artists"), this, &CollectionView::NoShowInVarious);

  menu->addSeparator();

  action_copy_to_device_->setDisabled(device_manager_->connected_devices_model()->rowCount() == 0);
  QObject::connect(device_manager_->connected_devices_model(), &DeviceStateFilterModel::IsEmptyChanged, action_copy_to_device_, &QAction::setDisabled);

}

void CollectionView::UpdateContextMenuActions(const bool has_selection) {

  int regular_elements = 0;
  int regular_editable = 0;

  if (filter_model() && selectionModel()) {
    const QModelIndexList selected_indexes = filter_model()->mapSelectionToSource(selectionModel()->selection()).indexes();
    for (const QModelIndex &idx : selected_indexes) {
      ++regular_elements;
      if (collection_model()->data(idx, CollectionModel::Role_Editable).toBool()) {
        ++regular_editable;
      }
    }
  }

  // If neither edit_track not edit_tracks are available, we show disabled edit_track element
  action_edit_track_->setVisible(regular_editable == 1);
  action_edit_track_->setEnabled(regular_editable == 1);
  action_edit_tracks_->setVisible(regular_editable > 1);
  action_edit_tracks_->setEnabled(regular_editable > 1);
  action_edit_lyrics_->setVisible(regular_editable > 0);
  action_edit_lyrics_->setEnabled(regular_editable > 0);

  action_rescan_songs_->setVisible(regular_editable > 0);
  action_rescan_songs_->setEnabled(regular_editable > 0);

  // Nothing is selected when a divider was right-clicked, it can't be selected.
  const bool has_selected_elements = regular_elements > 0;

  // Only when all selected items are editable
  action_organize_->setVisible(regular_elements == regular_editable);
  action_organize_->setEnabled(has_selected_elements && regular_elements == regular_editable);
  action_copy_to_device_->setVisible(regular_elements == regular_editable);
  // Also needs a connected device, IsEmptyChanged keeps it disabled while there is none.
  action_copy_to_device_->setEnabled(has_selected_elements && regular_elements == regular_editable && device_manager_->connected_devices_model()->rowCount() > 0);

  action_show_in_browser_->setEnabled(has_selected_elements);

  action_delete_files_->setVisible(delete_files_);
  action_delete_files_->setEnabled(delete_files_ && has_selected_elements);

  action_show_in_various_->setVisible(has_selection);
  action_no_show_in_various_->setVisible(has_selection);

}

void CollectionView::ShowInVarious() { SetShowInVarious(true); }

void CollectionView::NoShowInVarious() { SetShowInVarious(false); }

void CollectionView::SetShowInVarious(const bool on) {

  if (!context_menu_index().isValid()) return;

  // Map is from album name -> all artists sharing that album name, built from each selected song.
  // We put through "Various Artists" changes one album at a time,
  // to make sure the old album node gets removed (due to all children removed), before the new one gets added
  QMultiMap<QString, QString> albums;
  // The directories of the selected songs of each album, only the songs in them are changed, the album name can be of other albums in other directories.
  QMap<QString, QStringList> album_directories;
  const SongList songs = GetSelectedSongs();
  for (const Song &song : songs) {
    if (albums.find(song.album(), song.artist()) == albums.end())
      albums.insert(song.album(), song.artist());
    const QString directory = song.url().toString(QUrl::PreferLocalFile | QUrl::RemoveFilename);
    if (!album_directories[song.album()].contains(directory)) {
      album_directories[song.album()] << directory;
    }
  }

  // If we have only one album and we are putting it into Various Artists, check to see
  // if there are other Artists in this album and prompt the user if they'd like them moved, too
  // The map has an entry for each artist of the album, so the selected songs can be of several artists.
  if (on && albums.uniqueKeys().count() == 1) {
    const QString album = albums.cbegin().key();
    const QStringList other_artists = OtherArtistsOfAlbum(songs, backend_->GetSongsByAlbum(album));
    if (!other_artists.isEmpty()) {
      if (QMessageBox::question(this, tr("There are other songs in this album"), tr("Would you like to move the other songs on this album to Various Artists as well?"), QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) == QMessageBox::Yes) {
        for (const QString &s : other_artists) {
          albums.insert(album, s);
        }
      }
    }
  }

  const QSet<QString> albums_set = QSet<QString>(albums.keyBegin(), albums.keyEnd());
  for (const QString &album : albums_set) {
    backend_->ForceCompilation(album, albums.values(album), album_directories.value(album), on);
  }

}

QStringList CollectionView::OtherArtistsOfAlbum(const SongList &selected_songs, const SongList &album_songs) {

  // Songs of an album with the same name in another directory are of another album, like when compilations are detected, for example "Greatest Hits" of another artist.
  QSet<QString> directories;
  QSet<QString> artists;
  for (const Song &song : selected_songs) {
    directories << song.url().toString(QUrl::PreferLocalFile | QUrl::RemoveFilename);
    artists << song.artist();
  }

  QStringList other_artists;
  for (const Song &song : album_songs) {
    if (artists.contains(song.artist()) || other_artists.contains(song.artist())) continue;
    if (!directories.contains(song.url().toString(QUrl::PreferLocalFile | QUrl::RemoveFilename))) continue;
    other_artists << song.artist();
  }

  return other_artists;

}

void CollectionView::Organize() {

  if (!organize_dialog_) {
    organize_dialog_ = make_unique<OrganizeDialog>(task_manager_, tagger_client_, backend_, this);
    organize_dialog_->SetCollectionDirectoryModel(collection_model()->directory_model());
  }

  organize_dialog_->SetDestinationModel(collection_model()->directory_model());
  organize_dialog_->SetCopy(false);
  const SongList songs = GetSelectedSongs();
  if (organize_dialog_->SetSongs(songs)) {
    Utilities::ShowAndActivateWindow(&*organize_dialog_);
  }
  else {
    organize_dialog_->ShowNoSongsWarning();
  }

}

void CollectionView::EditTracks() {

  if (!tag_editor_) {
    tag_editor_ = make_unique<TagEditor>(network_, tagger_client_, backend_, albumcover_loader_, current_albumcover_loader_, cover_providers_, lyrics_providers_, streaming_services_, this);
    QObject::connect(&*tag_editor_, &TagEditor::Error, this, &CollectionView::EditTagError);
  }
  const SongList songs = GetSelectedSongs();
  tag_editor_->SetSongs(songs);
  Utilities::ShowAndActivateWindow(&*tag_editor_);

}

void CollectionView::EditLyrics() {

  if (!lyrics_editor_) {
    lyrics_editor_ = make_unique<LyricsEditor>(tagger_client_, backend_, lyrics_providers_, this);
    QObject::connect(&*lyrics_editor_, &LyricsEditor::Error, this, &CollectionView::EditTagError);
  }
  const SongList songs = GetSelectedSongs();
  lyrics_editor_->SetSongs(songs);
  Utilities::ShowAndActivateWindow(&*lyrics_editor_);

}

void CollectionView::EditTagError(const QString &message) {
  Q_EMIT Error(message);
}

void CollectionView::RescanSongs() {

  collection_->Rescan(GetSelectedSongs());

}

void CollectionView::CopyToDevice() {

  if (!copy_to_device_dialog_) {
    copy_to_device_dialog_ = make_unique<OrganizeDialog>(task_manager_, tagger_client_, nullptr, this);
    copy_to_device_dialog_->SetCollectionDirectoryModel(collection_model()->directory_model());
  }

  copy_to_device_dialog_->SetDestinationModel(device_manager_->connected_devices_model(), true);
  copy_to_device_dialog_->SetCopy(true);
  if (copy_to_device_dialog_->SetSongs(GetSelectedSongs())) {
    Utilities::ShowAndActivateWindow(&*copy_to_device_dialog_);
  }
  else {
    copy_to_device_dialog_->ShowNoSongsWarning();
  }

}

void CollectionView::ShowInBrowser() {

  const SongList songs = GetSelectedSongs();
  QList<QUrl> urls;
  urls.reserve(songs.count());
  for (const Song &song : songs) {
    urls << song.url();
  }

  Utilities::OpenInFileBrowser(urls, this);

}

void CollectionView::Delete() {

  if (!delete_files_) return;

  const SongList selected_songs = GetSelectedSongs();

  SongList songs;
  QStringList files;
  songs.reserve(selected_songs.count());
  files.reserve(selected_songs.count());
  for (const Song &song : selected_songs) {
    QString filename = song.url().toLocalFile();
    if (!files.contains(filename)) {
      songs << song;
      files << filename;
    }
  }
  if (songs.isEmpty()) return;
  if (DeleteConfirmationDialog::warning(files, this) != QDialogButtonBox::Yes) return;

  // Deleting only uses the paths of the files, not the collection directory, the storage of a collection directory can be gone when the dialog was answered, like when it was the only one and it was removed.
  SharedPtr<MusicStorage> storage = make_shared<FilesystemMusicStorage>(backend_->source(), u"/"_s);

  DeleteFiles *delete_files = new DeleteFiles(task_manager_, storage, true);
  QObject::connect(delete_files, &DeleteFiles::Finished, this, &CollectionView::DeleteFilesFinished);
  delete_files->Start(songs);

}

void CollectionView::DeleteFilesFinished(const SongList &songs_with_errors, const QStringList &log) {

  if (songs_with_errors.isEmpty() && log.isEmpty()) return;

  OrganizeErrorDialog *dialog = new OrganizeErrorDialog(this);
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->Show(OrganizeErrorDialog::OperationType::Delete, songs_with_errors, log);

}
