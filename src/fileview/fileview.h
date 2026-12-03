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

#ifndef FILEVIEW_H
#define FILEVIEW_H

#include <QObject>
#include <QWidget>
#include <QAbstractItemModel>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QUndoCommand>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "core/song.h"

class QMimeData;
class QFileSystemModel;
class QFileIconProvider;
class QUndoStack;
class QKeyEvent;
class QShowEvent;
class QSpacerItem;

class MusicStorage;
class TaskManager;
class Ui_FileView;
class FileViewTreeModel;

class FileView : public QWidget {
  Q_OBJECT

 public:
  explicit FileView(QWidget *parent = nullptr);
  ~FileView() override;

  void ReloadSettings();

  void SetPath(const QString &path);

  // Returns true when the path is the root or inside it, the paths are compared without resolving them, and case-insensitively on Windows.
  static bool PathIsInsideRoot(const QString &path, const QString &root);
  void SetTaskManager(SharedPtr<TaskManager> task_manager);

 protected:
  void showEvent(QShowEvent *e) override;
  void keyPressEvent(QKeyEvent *e) override;

 Q_SIGNALS:
  void PathChanged(const QString &path);

  void AddToPlaylist(QMimeData *data);
  void CopyToCollection(const QList<QUrl> &urls);
  void MoveToCollection(const QList<QUrl> &urls);
  void CopyToDevice(const QList<QUrl> &urls);
  void EditTags(const QList<QUrl> &urls);

 private Q_SLOTS:
  void FileUp();
  void FileHome();
  void ChangeFilePath(const QString &new_path);
  void ItemActivated(const QModelIndex &idx);
  void ItemDoubleClick(const QModelIndex &idx);
  void ToggleViewMode();

  void Delete(const QStringList &filenames);
  void DeleteFinished(const SongList &songs_with_errors, const QStringList &log);

 public Q_SLOTS:
  void AddTreeRootPath(const QString &path);
  void RemoveTreeRootPath(const QString &path);

 private:
  void ChangeFilePathWithoutUndo(const QString &new_path);
  void SetupTreeView();
  void SaveTreeRootPaths();
  void AddRootButtonClicked();
  void RemoveRootButtonClicked();
  void UpdateViewModeUI();

 private:
  class UndoCommand : public QUndoCommand {
   public:
    UndoCommand(FileView *view, const QString &new_path);

    QString undo_path() const { return old_state_.path; }

    void undo() override;
    void redo() override;

   private:
    struct State {
      State() : scroll_pos(-1) {}

      QString path;
      // The path of the selected item, a model index of the file system model points to an item which is freed when the file or directory is removed.
      QString selected_path;
      int scroll_pos;
    };

    void SaveSelection(State *state) const;
    void RestoreSelection(const State &state) const;

    FileView *view_;
    State old_state_;
    State new_state_;
  };

  Ui_FileView *ui_;

  QFileSystemModel *model_;
  FileViewTreeModel *tree_model_;
  QUndoStack *undo_stack_;

  SharedPtr<TaskManager> task_manager_;
  SharedPtr<MusicStorage> storage_;

  QString lazy_set_path_;
  QStringList tree_root_paths_;

  QStringList filter_list_;

  ScopedPtr<QFileIconProvider> file_icon_provider_;

  bool tree_view_active_;
  QSpacerItem *view_mode_spacer_;
};

#endif  // FILEVIEW_H
