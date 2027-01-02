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

#ifndef QUEUEVIEW_H
#define QUEUEVIEW_H

#include "config.h"

#include <QObject>
#include <QWidget>
#include <QList>
#include <QString>

#include "includes/shared_ptr.h"

class QKeySequence;
class QToolButton;
class Playlist;
class PlaylistManager;
class QueuedItemDelegate;
class Ui_QueueView;

class QueueView : public QWidget {
  Q_OBJECT

 public:
  explicit QueueView(QWidget *parent = nullptr);
  ~QueueView() override;

  void SetPlaylistManager(SharedPtr<PlaylistManager> playlist_manager);
  void ReloadSettings();

 private Q_SLOTS:
  void CurrentPlaylistChanged(Playlist *playlist);
  void PlaylistDestroyed();
  void UpdateButtonState();
  void TracksAboutToBeRemoved();
  void TracksRemoved();

  void MoveUp();
  void MoveDown();
  void Remove();
  void Clear();

 private:
  void AddListShortcut(const QKeySequence &key_sequence, QToolButton *button);
  QList<int> SelectedRows() const;

  Ui_QueueView *ui_;
  QueuedItemDelegate *delegate_;

  SharedPtr<PlaylistManager> playlist_manager_;
  Playlist *current_playlist_;
  bool removing_tracks_;
};

#endif  // QUEUEVIEW_H
