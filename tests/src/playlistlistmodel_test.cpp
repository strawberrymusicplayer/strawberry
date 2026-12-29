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

#include "gtest_include.h"

#include <QMap>
#include <QString>
#include <QMimeData>
#include <QModelIndex>
#include <QStandardItem>
#include <QSignalSpy>

#include "playlist/playlistlistmodel.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// The last path sent for each playlist, this is what is saved in the database.
QMap<int, QString> PlaylistPaths(const QSignalSpy &spy) {

  QMap<int, QString> playlist_paths;
  for (const QList<QVariant> &arguments : spy) {
    playlist_paths.insert(arguments.value(0).toInt(), arguments.value(1).toString());
  }
  return playlist_paths;

}

// Moves the item to the root, like dragging it in the Playlists panel.
bool MoveToRoot(PlaylistListModel *model, QStandardItem *item) {

  std::unique_ptr<QMimeData> mime_data(model->mimeData(QModelIndexList() << item->index()));
  if (!mime_data) return false;
  return model->dropMimeData(mime_data.get(), Qt::MoveAction, model->rowCount(), 0, QModelIndex());

}

// Regression test: the playlists in a dragged folder were all saved with the path of the folder, also the playlists in its subfolders, so after a restart they were in the wrong folder.
TEST(PlaylistListModelTest, DroppingFolderSendsPathsOfNestedPlaylists) {

  PlaylistListModel model;

  QStandardItem *folder_b = model.FolderByPath(u"A/B"_s);
  QStandardItem *folder_c = model.FolderByPath(u"A/B/C"_s);
  folder_b->appendRow(model.NewPlaylist(u"Playlist 1"_s, 1));
  folder_c->appendRow(model.NewPlaylist(u"Playlist 2"_s, 2));
  folder_c->appendRow(model.NewPlaylist(u"Playlist 3"_s, 3));
  ASSERT_EQ(u"A/B/C"_s, PlaylistListModel::ItemPath(model.PlaylistById(2)));

  QSignalSpy spy(&model, &PlaylistListModel::PlaylistPathChanged);
  ASSERT_TRUE(MoveToRoot(&model, folder_b));

  const QMap<int, QString> playlist_paths = PlaylistPaths(spy);
  EXPECT_EQ(u"B"_s, playlist_paths.value(1));
  EXPECT_EQ(u"B/C"_s, playlist_paths.value(2));
  EXPECT_EQ(u"B/C"_s, playlist_paths.value(3));

  // The paths match where the playlists are in the model.
  for (const int id : {1, 2, 3}) {
    ASSERT_NE(nullptr, model.PlaylistById(id));
    EXPECT_EQ(playlist_paths.value(id), PlaylistListModel::ItemPath(model.PlaylistById(id)));
  }

}

// Dragging a single playlist out of a folder sends its new path.
TEST(PlaylistListModelTest, DroppingPlaylistSendsPath) {

  PlaylistListModel model;

  QStandardItem *folder_a = model.FolderByPath(u"A"_s);
  QStandardItem *playlist_item = model.NewPlaylist(u"Playlist 1"_s, 1);
  folder_a->appendRow(playlist_item);

  QSignalSpy spy(&model, &PlaylistListModel::PlaylistPathChanged);
  ASSERT_TRUE(MoveToRoot(&model, playlist_item));

  const QMap<int, QString> playlist_paths = PlaylistPaths(spy);
  ASSERT_TRUE(playlist_paths.contains(1));
  EXPECT_EQ(QString(), playlist_paths.value(1));

}

// Regression test: a playlist with the same name as the folder was used as the folder, so the playlists in the folder were added to that playlist, and deleted with it.
TEST(PlaylistListModelTest, FolderWithSameNameAsPlaylist) {

  PlaylistListModel model;

  // The playlists are added before the folders, at the root and in a folder.
  model.invisibleRootItem()->appendRow(model.NewPlaylist(u"Rock"_s, 1));
  model.FolderByPath(u"Folder"_s)->appendRow(model.NewPlaylist(u"Rock"_s, 2));

  QStandardItem *folder = model.FolderByPath(u"Rock"_s);
  ASSERT_NE(model.PlaylistById(1), folder);
  EXPECT_EQ(PlaylistListModel::Type_Folder, folder->data(PlaylistListModel::Role_Type).toInt());
  EXPECT_EQ(folder, model.FolderByPath(u"Rock"_s));

  QStandardItem *nested_folder = model.FolderByPath(u"Folder/Rock"_s);
  ASSERT_NE(model.PlaylistById(2), nested_folder);
  EXPECT_EQ(PlaylistListModel::Type_Folder, nested_folder->data(PlaylistListModel::Role_Type).toInt());

  folder->appendRow(model.NewPlaylist(u"Playlist 3"_s, 3));
  EXPECT_EQ(u"Rock"_s, PlaylistListModel::ItemPath(model.PlaylistById(3)));

  // Removing the playlist keeps the folder with the same name.
  model.removeRow(model.PlaylistById(1)->row());
  EXPECT_EQ(nullptr, model.PlaylistById(1));
  ASSERT_NE(nullptr, model.PlaylistById(3));
  EXPECT_EQ(u"Rock"_s, PlaylistListModel::ItemPath(model.PlaylistById(3)));

}

// Regression test: when a folder was removed, the playlists inside it were still found by their ID, although their items were deleted.
TEST(PlaylistListModelTest, RemovingFolderRemovesNestedPlaylists) {

  PlaylistListModel model;

  QStandardItem *folder_a = model.FolderByPath(u"A"_s);
  folder_a->appendRow(model.NewPlaylist(u"Playlist 1"_s, 1));
  model.FolderByPath(u"A/B"_s)->appendRow(model.NewPlaylist(u"Playlist 2"_s, 2));
  model.invisibleRootItem()->appendRow(model.NewPlaylist(u"Playlist 3"_s, 3));

  model.removeRow(folder_a->row());

  EXPECT_EQ(nullptr, model.PlaylistById(1));
  EXPECT_EQ(nullptr, model.PlaylistById(2));
  EXPECT_NE(nullptr, model.PlaylistById(3));

}

// When a folder is moved, the old rows are removed after the new rows are added, so the playlists inside it must still be found.
TEST(PlaylistListModelTest, RemovingOldRowsOfMovedFolderKeepsPlaylists) {

  PlaylistListModel model;

  QStandardItem *folder_b = model.FolderByPath(u"A/B"_s);
  folder_b->appendRow(model.NewPlaylist(u"Playlist 1"_s, 1));
  model.FolderByPath(u"A/B/C"_s)->appendRow(model.NewPlaylist(u"Playlist 2"_s, 2));

  ASSERT_TRUE(MoveToRoot(&model, folder_b));
  folder_b->parent()->removeRow(folder_b->row());

  ASSERT_NE(nullptr, model.PlaylistById(1));
  ASSERT_NE(nullptr, model.PlaylistById(2));
  EXPECT_EQ(u"B"_s, PlaylistListModel::ItemPath(model.PlaylistById(1)));
  EXPECT_EQ(u"B/C"_s, PlaylistListModel::ItemPath(model.PlaylistById(2)));

}

// Regression test: a folder could be renamed to a name with "/", which separates the folders in the saved path, so after a restart the playlists were in a subfolder.
TEST(PlaylistListModelTest, RenamingFolderReplacesSlash) {

  PlaylistListModel model;

  QStandardItem *folder = model.FolderByPath(u"Rock/Bands"_s);
  folder->appendRow(model.NewPlaylist(u"Playlist 1"_s, 1));

  QSignalSpy spy(&model, &PlaylistListModel::PlaylistPathChanged);
  EXPECT_TRUE(model.setData(folder->index(), u"AC/DC"_s, Qt::EditRole));

  EXPECT_EQ(u"AC DC"_s, folder->text());
  ASSERT_EQ(1, spy.count());
  EXPECT_EQ(u"Rock/AC DC"_s, PlaylistPaths(spy).value(1));
  // The saved path leads back to the same folder.
  EXPECT_EQ(folder, model.FolderByPath(PlaylistPaths(spy).value(1)));

}

// Regression test: a folder could be renamed to an empty name, which is skipped in the saved path, so after a restart the folder was gone and the playlists were in the folder above.
TEST(PlaylistListModelTest, RenamingFolderToEmptyNameKeepsName) {

  PlaylistListModel model;

  QStandardItem *folder = model.FolderByPath(u"Rock"_s);
  folder->appendRow(model.NewPlaylist(u"Playlist 1"_s, 1));

  QSignalSpy spy(&model, &PlaylistListModel::PlaylistPathChanged);
  for (const QString &name : {QString(), u" "_s, u"/"_s}) {
    EXPECT_FALSE(model.setData(folder->index(), name, Qt::EditRole));
    EXPECT_EQ(u"Rock"_s, folder->text());
  }
  EXPECT_EQ(0, spy.count());

}

}  // namespace
