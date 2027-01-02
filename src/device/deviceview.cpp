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

#include <algorithm>
#include <memory>

#include <QApplication>
#include <QObject>
#include <QWidget>
#include <QAbstractItemView>
#include <QSortFilterProxyModel>
#include <QItemSelectionModel>
#include <QStyleOptionViewItem>
#include <QMimeData>
#include <QAction>
#include <QVariant>
#include <QFont>
#include <QFontInfo>
#include <QFontMetrics>
#include <QString>
#include <QStringList>
#include <QPixmap>
#include <QPainter>
#include <QPalette>
#include <QRect>
#include <QStyle>
#include <QMenu>
#include <QFlags>
#include <QPushButton>
#include <QMessageBox>
#include <QtEvents>

#include "includes/shared_ptr.h"
#include "includes/scoped_ptr.h"
#include "core/iconloader.h"
#include "core/deletefiles.h"
#include "models/mergedproxymodel.h"
#include "core/mimedata.h"
#include "core/musicstorage.h"
#include "models/treesortfilterproxymodel.h"
#include "utilities/colorutils.h"
#include "utilities/modelutils.h"
#include "utilities/screenutils.h"
#include "utilities/strutils.h"
#include "organize/organizedialog.h"
#include "organize/organizeerrordialog.h"
#include "collection/collectiondirectorymodel.h"
#include "collection/collectionmodel.h"
#include "collection/collectionitemdelegate.h"
#include "devicelister.h"
#include "connecteddevice.h"
#include "devicemanager.h"
#include "deviceproperties.h"
#include "deviceview.h"

using namespace Qt::Literals::StringLiterals;
using std::make_unique;

namespace {
constexpr char kSongCount[] = QT_TRANSLATE_N_NOOP("DeviceItemDelegate", "%n song(s)");
}  // namespace

const int DeviceItemDelegate::kIconPadding = 6;

DeviceItemDelegate::DeviceItemDelegate(QObject *parent) : CollectionItemDelegate(parent) {}

// A font with the size set in pixels, like from a stylesheet, has no point size, so the size is taken from the font which is used.
QFont DeviceItemDelegate::StatusFont(const QFont &font) {

#ifdef Q_OS_WIN32
  constexpr qreal kSizeDifference = 1.0;
#else
  constexpr qreal kSizeDifference = 2.0;
#endif

  const qreal font_size = font.pointSizeF() > 0.0 ? font.pointSizeF() : QFontInfo(font).pointSizeF();

  QFont status_font(font);
  status_font.setPointSizeF(std::max(font_size - kSizeDifference, 1.0));

  return status_font;

}

void DeviceItemDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &idx) const {

  // Is it a device or a collection item?
  if (idx.data(DeviceManager::Role::Role_State).isNull()) {
    CollectionItemDelegate::paint(painter, option, idx);
    return;
  }

  // Draw the background
  const QWidget *widget = option.widget;
  QStyle *style = widget->style() ? widget->style() : QApplication::style();
  style->drawPrimitive(QStyle::PE_PanelItemViewItem, &option, painter, widget);

  painter->save();

  // Font for the status line
  const QFont status_font = StatusFont(option.font);

  const int text_height = QFontMetrics(option.font).height() + QFontMetrics(status_font).height();

  QRect line1(option.rect);
  QRect line2(option.rect);
  line1.setTop(line1.top() + (option.rect.height() - text_height) / 2);
  line2.setTop(line1.top() + QFontMetrics(option.font).height());
  line1.setLeft(line1.left() + DeviceManager::kDeviceIconSize + kIconPadding);
  line2.setLeft(line2.left() + DeviceManager::kDeviceIconSize + kIconPadding);

  // Change the color for selected items
  if (option.state & QStyle::State_Selected) {
    painter->setPen(option.palette.color(QPalette::HighlightedText));
  }

  // Draw the icon
  painter->drawPixmap(option.rect.topLeft(), idx.data(Qt::DecorationRole).value<QPixmap>());

  // Draw the first line (device name)
  painter->drawText(line1, Qt::AlignLeft | Qt::AlignTop, idx.data().toString());

  // Draw the second line (status)
  DeviceManager::State state = static_cast<DeviceManager::State>(idx.data(DeviceManager::Role_State).toInt());
  QVariant progress = idx.data(DeviceManager::Role_UpdatingPercentage);
  QString status_text;

  if (progress.isValid()) {
    status_text = tr("Updating %1%...").arg(progress.toInt());
  }
  else {
    switch (state) {
      case DeviceManager::State::Remembered:
        status_text = tr("Not connected");
        break;

      case DeviceManager::State::NotMounted:
        status_text = tr("Not mounted - double click to mount");
        break;

      case DeviceManager::State::NotConnected:
        status_text = tr("Double click to open");
        break;

      case DeviceManager::State::Connected:{
        QVariant song_count = idx.data(DeviceManager::Role_SongCount);
        if (song_count.isValid()) {
          status_text = Utilities::CountText("DeviceItemDelegate", kSongCount, song_count.toInt(), u"%1 song"_s, u"%1 songs"_s);
        }
        else {
          status_text = idx.data(DeviceManager::Role_MountPath).toString();
        }
        break;
      }
    }
  }

  if (option.state & QStyle::State_Selected) {
    painter->setPen(option.palette.color(QPalette::HighlightedText));
  }
  else {
    if (Utilities::IsPaletteDark(option.palette, QPalette::Base, QPalette::Text)) {
      painter->setPen(option.palette.color(QPalette::Midlight).lighter().lighter());
    }
    else {
      painter->setPen(option.palette.color(QPalette::Dark));
    }
  }

  painter->setFont(status_font);
  painter->drawText(line2, Qt::AlignLeft | Qt::AlignTop, status_text);

  painter->restore();

}

DeviceView::DeviceView(QWidget *parent)
    : AutoExpandingTreeView(parent),
      merged_model_(nullptr),
      sort_model_(nullptr),
      properties_dialog_(new DeviceProperties),
      device_menu_(nullptr),
      eject_action_(nullptr),
      forget_action_(nullptr),
      properties_action_(nullptr),
      collection_menu_(nullptr),
      load_action_(nullptr),
      add_to_playlist_action_(nullptr),
      open_in_new_playlist_(nullptr),
      organize_action_(nullptr),
      delete_action_(nullptr) {

  setItemDelegate(new DeviceItemDelegate(this));
  setAttribute(Qt::WA_MacShowFocusRect, false);
  setHeaderHidden(true);
  setAllColumnsShowFocus(true);
  setDragEnabled(true);
  setDragDropMode(QAbstractItemView::DragOnly);
  setSelectionMode(QAbstractItemView::ExtendedSelection);
}

DeviceView::~DeviceView() = default;

void DeviceView::Init(const SharedPtr<TaskManager> task_manager,
                      const SharedPtr<TaggerClient> tagger_client,
                      const SharedPtr<DeviceManager> device_manager,
                      CollectionDirectoryModel *collection_directory_model) {

  task_manager_ = task_manager;
  tagger_client_ = tagger_client;
  device_manager_ = device_manager;

  QObject::connect(&*device_manager_, &DeviceManager::DeviceConnected, this, &DeviceView::DeviceConnected);
  QObject::connect(&*device_manager_, &DeviceManager::DeviceDisconnected, this, &DeviceView::DeviceDisconnected);

  sort_model_ = new QSortFilterProxyModel(this);
  sort_model_->setSourceModel(&*device_manager_);
  sort_model_->setDynamicSortFilter(true);
  sort_model_->setSortCaseSensitivity(Qt::CaseInsensitive);
  sort_model_->sort(0);

  merged_model_ = new MergedProxyModel(this);
  merged_model_->setSourceModel(sort_model_);
  setModel(merged_model_);

  properties_dialog_->Init(device_manager_);

  organize_dialog_ = make_unique<OrganizeDialog>(task_manager, tagger_client, nullptr, this);
  organize_dialog_->SetCollectionDirectoryModel(collection_directory_model);
  organize_dialog_->SetDestinationModel(collection_directory_model);

}

void DeviceView::contextMenuEvent(QContextMenuEvent *e) {

  if (!device_menu_) {
    device_menu_ = new QMenu(this);
    collection_menu_ = new QMenu(this);

    // Device menu
    eject_action_ = device_menu_->addAction(IconLoader::Load(u"media-eject"_s), tr("Safely remove device"), this, &DeviceView::Unmount);
    forget_action_ = device_menu_->addAction(IconLoader::Load(u"list-remove"_s), tr("Forget device"), this, &DeviceView::Forget);
    device_menu_->addSeparator();
    properties_action_ = device_menu_->addAction(IconLoader::Load(u"configure"_s), tr("Device properties..."), this, &DeviceView::Properties);

    // Collection menu
    add_to_playlist_action_ = collection_menu_->addAction(IconLoader::Load(u"media-playback-start"_s), tr("Append to current playlist"), this, &DeviceView::AddToPlaylist);
    load_action_ = collection_menu_->addAction(IconLoader::Load(u"media-playback-start"_s), tr("Replace current playlist"), this, &DeviceView::Load);
    open_in_new_playlist_ = collection_menu_->addAction(IconLoader::Load(u"document-new"_s), tr("Open in new playlist"), this, &DeviceView::OpenInNewPlaylist);

    collection_menu_->addSeparator();
    organize_action_ = collection_menu_->addAction(IconLoader::Load(u"edit-copy"_s), tr("Copy to collection..."), this, &DeviceView::Organize);
    delete_action_ = collection_menu_->addAction(IconLoader::Load(u"edit-delete"_s), tr("Delete from device..."), this, &DeviceView::Delete);
  }

  menu_index_ = currentIndex();

  const QModelIndex device_index = MapToDevice(menu_index_);
  const QModelIndex collection_index = MapToCollection(menu_index_);

  if (device_index.isValid()) {
    const bool is_remembered = device_manager_->GetDatabaseId(device_index) != -1;

    forget_action_->setEnabled(is_remembered);
    eject_action_->setEnabled(device_manager_->CanUnmount(device_index));

    device_menu_->popup(e->globalPos());
  }
  else if (collection_index.isValid()) {
    organize_action_->setEnabled(CanCopySelectedSongs());
    delete_action_->setEnabled(CanDeleteSelectedSongs());

    collection_menu_->popup(e->globalPos());
  }

}

QModelIndex DeviceView::MapToDevice(const QModelIndex &merged_model_index) const {

  QModelIndex sort_model_index = merged_model_->mapToSource(merged_model_index);
  if (sort_model_index.model() != sort_model_) return QModelIndex();
  return sort_model_->mapToSource(sort_model_index);

}

QModelIndex DeviceView::FindParentDevice(const QModelIndex &merged_model_index) const {

  QModelIndex idx = merged_model_->FindSourceParent(merged_model_index);
  if (idx.model() != sort_model_) return QModelIndex();
  return sort_model_->mapToSource(idx);

}

// The selection can contain songs of more than one device, and only songs with a local file can be copied to the collection, the others would be skipped.
bool DeviceView::CanCopySelectedSongs() const {

  bool can_copy = false;
  const QModelIndexList selected_indexes = selectionModel()->selectedRows();
  for (const QModelIndex &selected_index : selected_indexes) {
    const SharedPtr<ConnectedDevice> device = device_manager_->GetConnectedDevice(FindParentDevice(selected_index));
    if (!device) continue;
    if (!device->SongsAreLocalFiles()) return false;
    can_copy = true;
  }

  return can_copy;

}

// The selection can contain songs of more than one device, and songs on a CD can't be deleted.
bool DeviceView::CanDeleteSelectedSongs() const {

  const QModelIndexList selected_indexes = selectionModel()->selectedRows();
  for (const QModelIndex &selected_index : selected_indexes) {
    const SharedPtr<ConnectedDevice> device = device_manager_->GetConnectedDevice(FindParentDevice(selected_index));
    if (device && !device->CanDeleteSongs()) return false;
  }

  return true;

}

QModelIndex DeviceView::MapToCollection(const QModelIndex &merged_model_index) const {

  QModelIndex sort_model_index = merged_model_->mapToSource(merged_model_index);
  if (const QSortFilterProxyModel *sort_model = qobject_cast<const QSortFilterProxyModel*>(sort_model_index.model())) {
    return sort_model->mapToSource(sort_model_index);
  }
  return QModelIndex();

}

void DeviceView::Connect() {
  QModelIndex device_idx = MapToDevice(menu_index_);
  device_manager_->data(device_idx, MusicStorage::Role_StorageForceConnect);
}

void DeviceView::DeviceConnected(const QModelIndex &idx) {

  if (!idx.isValid()) return;

  SharedPtr<ConnectedDevice> device = device_manager_->GetConnectedDevice(idx);
  if (!device) return;

  QModelIndex sort_idx = sort_model_->mapFromSource(idx);
  if (!sort_idx.isValid()) return;

  QSortFilterProxyModel *sort_model = new TreeSortFilterProxyModel(device->collection_model());
  sort_model->setSourceModel(device->collection_model());
  sort_model->setSortRole(CollectionModel::Role_SortText);
  sort_model->setSortLocaleAware(true);
  sort_model->setDynamicSortFilter(true);
  sort_model->sort(0);
  merged_model_->AddSubModel(sort_idx, sort_model);

  expand(merged_model_->mapFromSource(sort_idx));

}

void DeviceView::DeviceDisconnected(const QModelIndex &idx) {
  if (!idx.isValid()) return;
  merged_model_->RemoveSubModel(sort_model_->mapFromSource(idx));
}

void DeviceView::Forget() {

  // Devices can be added and removed while the dialog is open.
  const QPersistentModelIndex device_idx(MapToDevice(menu_index_));
  const QString unique_id = device_manager_->data(device_idx, DeviceManager::Role_UniqueId).toString();
  if (device_manager_->GetLister(device_idx) && device_manager_->GetLister(device_idx)->AskForScan(unique_id)) {
    ScopedPtr<QMessageBox> dialog(new QMessageBox(
        QMessageBox::Question, tr("Forget device"),
        tr("Forgetting a device will remove it from this list and Strawberry will have to rescan all the songs again next time you connect it."),
        QMessageBox::Cancel, this));
    QPushButton *forget = dialog->addButton(tr("Forget device"), QMessageBox::DestructiveRole);
    dialog->exec();

    if (dialog->clickedButton() != forget) return;
  }

  device_manager_->Forget(device_idx);

}

void DeviceView::Properties() {

  const QModelIndex device_idx = MapToDevice(menu_index_);
  if (!device_idx.isValid()) return;

  properties_dialog_->ShowDevice(device_idx);

}

void DeviceView::mouseDoubleClickEvent(QMouseEvent *e) {

  AutoExpandingTreeView::mouseDoubleClickEvent(e);

  QModelIndex merged_index = indexAt(e->pos());
  QModelIndex device_index = MapToDevice(merged_index);
  if (device_index.isValid()) {
    if (!device_manager_->GetConnectedDevice(device_index)) {
      menu_index_ = merged_index;
      Connect();
    }
  }

}

// Returns the songs of each device in the order they are shown, a song is only included once, also when both the song and a container of the song are selected.
DeviceView::DeviceSongsList DeviceView::GetDeviceSongs(const MergedProxyModel *merged_model, const QModelIndexList &merged_indexes) {

  QList<const CollectionModel*> collections;
  QList<QModelIndex> device_indexes;
  QList<QModelIndexList> collection_indexes;
  const QModelIndexList sorted_merged_indexes = Utilities::IndexesInTreeOrder(merged_indexes);
  for (const QModelIndex &merged_index : sorted_merged_indexes) {
    const QModelIndex sort_model_index = merged_model->mapToSource(merged_index);
    const QSortFilterProxyModel *sort_model = qobject_cast<const QSortFilterProxyModel*>(sort_model_index.model());
    if (!sort_model) continue;

    const CollectionModel *collection = qobject_cast<const CollectionModel*>(sort_model->sourceModel());
    if (!collection) continue;

    qsizetype i = collections.indexOf(collection);
    if (i == -1) {
      i = collections.count();
      collections << collection;
      device_indexes << merged_model->FindSourceParent(merged_index);
      collection_indexes << QModelIndexList();
    }
    collection_indexes[i] << sort_model->mapToSource(sort_model_index);
  }

  DeviceSongsList device_songs_list;
  device_songs_list.reserve(collections.count());
  for (qsizetype i = 0; i < collections.count(); ++i) {
    device_songs_list << DeviceSongs{device_indexes.at(i), collections.at(i)->GetChildSongs(collection_indexes.at(i))};
  }

  return device_songs_list;

}

SongList DeviceView::GetSelectedSongs() const {

  SongList songs;
  const DeviceSongsList device_songs_list = GetDeviceSongs(merged_model_, selectionModel()->selectedRows());
  for (const DeviceSongs &device_songs : device_songs_list) {
    songs << device_songs.songs;
  }

  return songs;

}

DeviceView::StorageSongsList DeviceView::GetSelectedSongsByStorage() const {

  StorageSongsList storage_songs_list;
  const DeviceSongsList device_songs_list = GetDeviceSongs(merged_model_, selectionModel()->selectedRows());
  for (const DeviceSongs &device_songs : device_songs_list) {
    AddStorageSongs(storage_songs_list, device_songs.device_index.data(MusicStorage::Role_Storage).value<SharedPtr<MusicStorage>>(), device_songs.songs);
  }

  return storage_songs_list;

}

// Adds the songs to the songs of the storage in the list, there's one entry for each storage.
void DeviceView::AddStorageSongs(StorageSongsList &storage_songs_list, const SharedPtr<MusicStorage> &storage, const SongList &songs) {

  if (!storage || songs.isEmpty()) return;

  for (StorageSongs &storage_songs : storage_songs_list) {
    if (storage_songs.storage == storage) {
      storage_songs.songs << songs;
      return;
    }
  }

  storage_songs_list.append(StorageSongs{storage, songs});

}

void DeviceView::Load() {

  QMimeData *q_mimedata = model()->mimeData(selectedIndexes());
  if (MimeData *mimedata = qobject_cast<MimeData*>(q_mimedata)) {
    mimedata->clear_first_ = true;
  }
  Q_EMIT AddToPlaylistSignal(q_mimedata);

}

void DeviceView::AddToPlaylist() {
  Q_EMIT AddToPlaylistSignal(model()->mimeData(selectedIndexes()));
}

void DeviceView::OpenInNewPlaylist() {

  QMimeData *q_mimedata = model()->mimeData(selectedIndexes());
  if (MimeData *mimedata = qobject_cast<MimeData*>(q_mimedata)) {
    mimedata->open_in_new_playlist_ = true;
  }
  Q_EMIT AddToPlaylistSignal(q_mimedata);

}

void DeviceView::Delete() {

  const StorageSongsList storage_songs_list = GetSelectedSongsByStorage();
  if (storage_songs_list.isEmpty()) return;

  if (QMessageBox::question(this, tr("Delete files"), tr("These files will be deleted from the device, are you sure you want to continue?"), QMessageBox::Yes, QMessageBox::Cancel) != QMessageBox::Yes) {
    return;
  }

  // The selection can contain songs of more than one device, they are deleted from the device they are on.
  for (const StorageSongs &storage_songs : storage_songs_list) {
    DeleteFiles *delete_files = new DeleteFiles(task_manager_, storage_songs.storage, false);
    QObject::connect(delete_files, &DeleteFiles::Finished, this, &DeviceView::DeleteFinished);
    delete_files->Start(storage_songs.songs);
  }

}

void DeviceView::Organize() {

  const SongList songs = GetSelectedSongs();
  QStringList filenames;
  filenames.reserve(songs.count());
  for (const Song &song : songs) {
    filenames << song.url().toLocalFile();
  }

  // Empty directories left by moving the songs are removed inside the directories of the devices they are on.
  // Songs on a device without a directory, like an iPod, can only be copied, the files are also in its database.
  bool can_move = true;
  QStringList source_roots;
  const QModelIndexList selected_indexes = selectionModel()->selectedRows();
  for (const QModelIndex &selected_index : selected_indexes) {
    const QModelIndex device_index = FindParentDevice(selected_index);
    if (!device_index.isValid()) continue;
    SharedPtr<MusicStorage> storage = device_index.data(MusicStorage::Role_Storage).value<SharedPtr<MusicStorage>>();
    if (!storage) continue;
    if (storage->LocalPath().isEmpty()) {
      can_move = false;
    }
    else if (!source_roots.contains(storage->LocalPath())) {
      source_roots << storage->LocalPath();
    }
  }
  organize_dialog_->SetSourceRoots(source_roots);

  organize_dialog_->SetCopy(true);
  organize_dialog_->SetCanMove(can_move);
  if (organize_dialog_->SetFilenames(filenames)) {
    Utilities::ShowAndActivateWindow(&*organize_dialog_);
  }
  else {
    organize_dialog_->ShowNoSongsWarning();
  }

}

void DeviceView::Unmount() {
  QModelIndex device_idx = MapToDevice(menu_index_);
  device_manager_->Unmount(device_idx);
}

void DeviceView::DeleteFinished(const SongList &songs_with_errors, const QStringList &log) {

  if (songs_with_errors.isEmpty() && log.isEmpty()) return;

  OrganizeErrorDialog *dialog = new OrganizeErrorDialog(this);
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->Show(OrganizeErrorDialog::OperationType::Delete, songs_with_errors, log);

}
