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

#include <QObject>
#include <QFlags>
#include <QMimeData>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QIcon>
#include <QStandardItemModel>
#include <QAbstractItemModel>

#include "playlistlistmodel.h"

PlaylistListModel::PlaylistListModel(QObject *parent) : QStandardItemModel(parent), dropping_rows_(false) {

  QObject::connect(this, &PlaylistListModel::dataChanged, this, &PlaylistListModel::RowsChanged);
  QObject::connect(this, &PlaylistListModel::rowsAboutToBeRemoved, this, &PlaylistListModel::RowsAboutToBeRemoved);
  QObject::connect(this, &PlaylistListModel::rowsInserted, this, &PlaylistListModel::RowsInserted);

}

// Sets the icons used for newly created playlists and folders.
// The caller will need to set these icons on existing items if there are any.
void PlaylistListModel::SetIcons(const QIcon &playlist_icon, const QIcon &folder_icon) {
  playlist_icon_ = playlist_icon;
  folder_icon_ = folder_icon;
}

bool PlaylistListModel::dropMimeData(const QMimeData *data, Qt::DropAction action, int row, int column, const QModelIndex &parent) {

  dropping_rows_ = true;
  bool ret = QStandardItemModel::dropMimeData(data, action, row, column, parent);
  dropping_rows_ = false;

  return ret;

}

// Walks from the given item to the root, returning the / separated path of
// all the parent folders.  The path includes this item if it is a folder.
QString PlaylistListModel::ItemPath(const QStandardItem *item) {

  QStringList components;

  const QStandardItem *current = item;
  while (current) {
    if (current->data(Role_Type).toInt() == Type_Folder) {
      components.insert(0, current->data(Qt::DisplayRole).toString());
    }
    current = current->parent();
  }

  return components.join(u'/');

}

// Returns the name to use for a folder with the name entered by the user, or an empty string if it can't be used.
QString PlaylistListModel::FolderName(const QString &name) {

  // The folders are saved as a path separated by "/", where empty names are skipped.
  QString folder_name = name;
  folder_name.replace(u'/', u' ');

  return folder_name.trimmed().isEmpty() ? QString() : folder_name;

}

void PlaylistListModel::RowsChanged(const QModelIndex &begin, const QModelIndex &end) {
  AddRowMappings(begin, end);
}

void PlaylistListModel::RowsInserted(const QModelIndex &parent, const int start, const int end) {

  // RowsChanged will take care of these when dropping.
  if (!dropping_rows_) {
    AddRowMappings(index(start, 0, parent), index(end, 0, parent));
  }

}

void PlaylistListModel::AddRowMappings(const QModelIndex &begin, const QModelIndex &end) {

  for (int i = begin.row(); i <= end.row(); ++i) {
    const QModelIndex index = begin.sibling(i, 0);
    QStandardItem *item = itemFromIndex(index);
    AddRowItem(item);
  }

}

void PlaylistListModel::AddRowItem(QStandardItem *item) {

  switch (item->data(Role_Type).toInt()) {
    case Type_Playlist:{
      const int id = item->data(Role_PlaylistId).toInt();

      playlists_by_id_[id] = item;
      // The path is taken from the playlist itself, the rows can be folders with subfolders, so the playlists can be in different folders.
      if (dropping_rows_) {
        Q_EMIT PlaylistPathChanged(id, ItemPath(item));
      }

      break;
    }

    case Type_Folder:
      for (int j = 0; j < item->rowCount(); ++j) {
        QStandardItem *child_item = item->child(j);
        AddRowItem(child_item);
      }
      break;

    default:
      break;
  }

}

void PlaylistListModel::RowsAboutToBeRemoved(const QModelIndex &parent, const int start, const int end) {

  for (int i = start; i <= end; ++i) {
    RemoveRowItem(itemFromIndex(index(i, 0, parent)));
  }

}

void PlaylistListModel::RemoveRowItem(const QStandardItem *item) {

  if (!item) return;

  if (item->data(Role_Type).toInt() == Type_Playlist) {
    const int id = item->data(Role_PlaylistId).toInt();
    // When the item was moved, the playlist already has a new item.
    QMap<int, QStandardItem*>::const_iterator it = playlists_by_id_.constFind(id);
    if (it != playlists_by_id_.constEnd() && it.value() == item) {
      playlists_by_id_.erase(it);
    }
  }

  // The items inside are deleted with the item, but only the removal of the item itself is signaled.
  for (int i = 0; i < item->rowCount(); ++i) {
    RemoveRowItem(item->child(i));
  }

}

// Finds the playlist with the given ID, returns 0 if it doesn't exist.
QStandardItem *PlaylistListModel::PlaylistById(const int id) const {
  return playlists_by_id_[id];
}

// Finds the folder with the given path, creating it (and its parents) if they
// do not exist.  Returns invisibleRootItem() if path is empty.
QStandardItem *PlaylistListModel::FolderByPath(const QString &path) {

  if (path.isEmpty()) {
    return invisibleRootItem();
  }

  // Walk down from the root until we find the target folder.  This is pretty
  // inefficient but maintaining a path -> item map is difficult.
  QStandardItem *parent = invisibleRootItem();

  const QStringList parts = path.split(u'/', Qt::SkipEmptyParts);
  for (const QString &part : parts) {
    QStandardItem *matching_child = nullptr;

    const int child_count = parent->rowCount();
    for (int i = 0; i < child_count; ++i) {
      QStandardItem *child = parent->child(i);
      // A playlist can have the same name as the folder.
      if (child->data(Role_Type).toInt() == Type_Folder && child->data(Qt::DisplayRole).toString() == part) {
        matching_child = child;
        break;
      }
    }

    // Does this folder exist already?
    if (matching_child) {
      parent = matching_child;
    }
    else {
      QStandardItem *child = NewFolder(part);
      parent->appendRow(child);
      parent = child;
    }
  }

  return parent;

}

// Returns a new folder item with the given name.  The item isn't added to
// the model yet.
QStandardItem *PlaylistListModel::NewFolder(const QString &name) const {

  QStandardItem *ret = new QStandardItem;
  ret->setText(name);
  ret->setData(PlaylistListModel::Type_Folder, PlaylistListModel::Role_Type);
  ret->setIcon(folder_icon_);
  ret->setFlags(Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled | Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable);
  return ret;

}

// Returns a new playlist item with the given name and ID.  The item isn't
// added to the model yet.
QStandardItem *PlaylistListModel::NewPlaylist(const QString &name, const int id) const {

  QStandardItem *ret = new QStandardItem;
  ret->setText(name);
  ret->setData(PlaylistListModel::Type_Playlist, PlaylistListModel::Role_Type);
  ret->setData(id, PlaylistListModel::Role_PlaylistId);
  ret->setIcon(playlist_icon_);
  ret->setFlags(Qt::ItemIsDragEnabled | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
  return ret;

}

bool PlaylistListModel::setData(const QModelIndex &idx, const QVariant &value, int role) {

  QVariant new_value = value;
  if ((role == Qt::EditRole || role == Qt::DisplayRole) && idx.data(Role_Type).toInt() == Type_Folder) {
    const QString folder_name = FolderName(value.toString());
    if (folder_name.isEmpty()) return false;
    new_value = folder_name;
  }

  if (!QStandardItemModel::setData(idx, new_value, role)) {
    return false;
  }

  switch (idx.data(Role_Type).toInt()) {
    case Type_Playlist:
      Q_EMIT PlaylistRenamed(idx.data(Role_PlaylistId).toInt(), value.toString());
      break;

    case Type_Folder:
      // Walk all the children and modify their paths.
      UpdatePathsRecursive(idx);
      break;

    default:
      break;
  }

  return true;

}

void PlaylistListModel::UpdatePathsRecursive(const QModelIndex &parent) {

  switch (parent.data(Role_Type).toInt()) {
    case Type_Playlist:
      Q_EMIT PlaylistPathChanged(parent.data(Role_PlaylistId).toInt(), ItemPath(itemFromIndex(parent)));
      break;

    case Type_Folder:
      for (int i = 0; i < rowCount(parent); ++i) {
        UpdatePathsRecursive(index(i, 0, parent));
      }
      break;
  }

}
