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

#ifndef DEVICEVIEW_H
#define DEVICEVIEW_H

#include "config.h"

#include <QObject>
#include <QStyleOption>
#include <QStyleOptionViewItem>
#include <QAbstractItemModel>
#include <QPersistentModelIndex>
#include <QList>
#include <QString>
#include <QStringList>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "core/song.h"
#include "collection/collectionitemdelegate.h"
#include "widgets/autoexpandingtreeview.h"

class QSortFilterProxyModel;
class QPainter;
class QWidget;
class QMenu;
class QAction;
class QMouseEvent;
class QContextMenuEvent;

class TaskManager;
class TaggerClient;
class DeviceManager;
class DeviceProperties;
class CollectionDirectoryModel;
class MergedProxyModel;
class OrganizeDialog;
class MusicStorage;

class DeviceItemDelegate : public CollectionItemDelegate {
  Q_OBJECT

 public:
  explicit DeviceItemDelegate(QObject *parent);

  static const int kIconPadding;

  void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &idx) const override;
};

class DeviceView : public AutoExpandingTreeView {
  Q_OBJECT

 public:
  explicit DeviceView(QWidget *parent = nullptr);
  ~DeviceView() override;

  struct StorageSongs {
    SharedPtr<MusicStorage> storage;
    SongList songs;
  };
  using StorageSongsList = QList<StorageSongs>;

  struct DeviceSongs {
    QModelIndex device_index;
    SongList songs;
  };
  using DeviceSongsList = QList<DeviceSongs>;

  static DeviceSongsList GetDeviceSongs(const MergedProxyModel *merged_model, const QModelIndexList &merged_indexes);

  // Adds the songs to the songs of the storage in the list, there's one entry for each storage.
  static void AddStorageSongs(StorageSongsList &storage_songs_list, const SharedPtr<MusicStorage> &storage, const SongList &songs);

  void Init(const SharedPtr<TaskManager> task_manager,
            const SharedPtr<TaggerClient> tagger_client,
            const SharedPtr<DeviceManager> device_manager,
            CollectionDirectoryModel *collection_directory_model);

 protected:
  void contextMenuEvent(QContextMenuEvent *e) override;
  void mouseDoubleClickEvent(QMouseEvent *e) override;

 private Q_SLOTS:
  // Device menu actions
  void Connect();
  void Unmount();
  void Forget();
  void Properties();

  // Collection menu actions
  void Load();
  void AddToPlaylist();
  void OpenInNewPlaylist();
  void Organize();
  void Delete();

  void DeviceConnected(const QModelIndex &idx);
  void DeviceDisconnected(const QModelIndex &idx);

  void DeleteFinished(const SongList &songs_with_errors, const QStringList &log);

 private:
  QModelIndex MapToDevice(const QModelIndex &merged_model_index) const;
  QModelIndex MapToCollection(const QModelIndex &merged_model_index) const;
  QModelIndex FindParentDevice(const QModelIndex &merged_model_index) const;
  SongList GetSelectedSongs() const;
  StorageSongsList GetSelectedSongsByStorage() const;

 private:
  SharedPtr<TaskManager> task_manager_;
  SharedPtr<TaggerClient> tagger_client_;
  SharedPtr<DeviceManager> device_manager_;
  MergedProxyModel *merged_model_;
  QSortFilterProxyModel *sort_model_;

  ScopedPtr<DeviceProperties> properties_dialog_;
  ScopedPtr<OrganizeDialog> organize_dialog_;

  QMenu *device_menu_;
  QAction *eject_action_;
  QAction *forget_action_;
  QAction *properties_action_;

  QMenu *collection_menu_;
  QAction *load_action_;
  QAction *add_to_playlist_action_;
  QAction *open_in_new_playlist_;
  QAction *organize_action_;
  QAction *delete_action_;

  QPersistentModelIndex menu_index_;
};

#endif  // DEVICEVIEW_H
