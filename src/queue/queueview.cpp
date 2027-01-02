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

#include "config.h"

#include <algorithm>

#include <QWidget>
#include <QAbstractItemModel>
#include <QItemSelectionModel>
#include <QList>
#include <QMetaObject>
#include <QKeySequence>
#include <QLabel>
#include <QToolButton>
#include <QShortcut>

#include "includes/shared_ptr.h"
#include "core/iconloader.h"
#include "settings/settings.h"
#include "playlist/playlist.h"
#include "playlist/queueditemdelegate.h"
#include "playlist/playlistmanager.h"
#include "queue.h"
#include "queueview.h"
#include "ui_queueview.h"
#include "constants/appearancesettings.h"
#include "widgets/expliciticon.h"

using namespace Qt::Literals::StringLiterals;

QueueView::QueueView(QWidget *parent)
    : QWidget(parent),
      ui_(new Ui_QueueView),
      delegate_(new QueuedItemDelegate(this, 0)),
      playlist_manager_(nullptr),
      current_playlist_(nullptr),
      removing_tracks_(false) {

  ui_->setupUi(this);
  ui_->list->setItemDelegate(delegate_);

  // Set icons on buttons
  ui_->move_down->setIcon(IconLoader::Load(u"go-down"_s));
  ui_->move_up->setIcon(IconLoader::Load(u"go-up"_s));
  ui_->remove->setIcon(IconLoader::Load(u"edit-delete"_s));
  ui_->clear->setIcon(IconLoader::Load(u"edit-clear-list"_s));

  AddListShortcut(QKeySequence(Qt::CTRL | Qt::Key_Down), ui_->move_down);
  AddListShortcut(QKeySequence(Qt::CTRL | Qt::Key_Up), ui_->move_up);
  AddListShortcut(QKeySequence(QKeySequence::Delete), ui_->remove);

  // Button connections
  QObject::connect(ui_->move_down, &QToolButton::clicked, this, &QueueView::MoveDown);
  QObject::connect(ui_->move_up, &QToolButton::clicked, this, &QueueView::MoveUp);
  QObject::connect(ui_->remove, &QToolButton::clicked, this, &QueueView::Remove);
  QObject::connect(ui_->clear, &QToolButton::clicked, this, &QueueView::Clear);

  ReloadSettings();

}

QueueView::~QueueView() {
  delete ui_;
}

// The keys only change the queue when the queue has the focus, a shortcut of the button would be for the whole window, so it would also change the songs selected in the queue when pressing the key in the playlist.
void QueueView::AddListShortcut(const QKeySequence &key_sequence, QToolButton *button) {

  QShortcut *shortcut = new QShortcut(key_sequence, ui_->list);
  shortcut->setContext(Qt::WidgetShortcut);
  QObject::connect(shortcut, &QShortcut::activated, button, &QToolButton::click);

}

void QueueView::SetPlaylistManager(SharedPtr<PlaylistManager> playlist_manager) {

  playlist_manager_ = playlist_manager;

  QObject::connect(&*playlist_manager, &PlaylistManager::CurrentChanged, this, &QueueView::CurrentPlaylistChanged);
  CurrentPlaylistChanged(playlist_manager_->current());

}

void QueueView::ReloadSettings() {

  Settings s;
  s.beginGroup(AppearanceSettings::kSettingsGroup);
  int iconsize = s.value(AppearanceSettings::kIconSizeLeftPanelButtons, AppearanceSettings::kDefaultIconSizeLeftPanelButtons).toInt();
  s.endGroup();

  ui_->move_down->setIconSize(QSize(iconsize, iconsize));
  ui_->move_up->setIconSize(QSize(iconsize, iconsize));
  ui_->remove->setIconSize(QSize(iconsize, iconsize));
  ui_->clear->setIconSize(QSize(iconsize, iconsize));

  delegate_->set_show_explicit(ExplicitIcon::IsEnabled());
  ui_->list->viewport()->update();

}

// The selection model updates the selected rows when the layout of the queue changes, so the buttons are connected to it after setting the model, otherwise they are updated with the old selection.
void QueueView::CurrentPlaylistChanged(Playlist *playlist) {

  if (current_playlist_) {
    QObject::disconnect(current_playlist_->queue(), &Queue::rowsInserted, this, &QueueView::UpdateButtonState);
    QObject::disconnect(current_playlist_->queue(), &Queue::TracksAboutToBeRemoved, this, &QueueView::TracksAboutToBeRemoved);
    QObject::disconnect(current_playlist_->queue(), &Queue::TracksRemoved, this, &QueueView::TracksRemoved);
    QObject::disconnect(current_playlist_->queue(), &Queue::layoutChanged, this, &QueueView::UpdateButtonState);
    QObject::disconnect(current_playlist_->queue(), &Queue::SummaryTextChanged, ui_->summary, &QLabel::setText);
    QObject::disconnect(current_playlist_, &Playlist::destroyed, this, &QueueView::PlaylistDestroyed);
  }

  if (!playlist) {
    current_playlist_ = nullptr;
    return;
  }

  current_playlist_ = playlist;

  QObject::connect(current_playlist_->queue(), &Queue::rowsInserted, this, &QueueView::UpdateButtonState);
  QObject::connect(current_playlist_->queue(), &Queue::TracksAboutToBeRemoved, this, &QueueView::TracksAboutToBeRemoved);
  QObject::connect(current_playlist_->queue(), &Queue::TracksRemoved, this, &QueueView::TracksRemoved);
  QObject::connect(current_playlist_->queue(), &Queue::SummaryTextChanged, ui_->summary, &QLabel::setText);
  QObject::connect(current_playlist_, &Playlist::destroyed, this, &QueueView::PlaylistDestroyed);

  ui_->list->setModel(current_playlist_->queue());

  // Qt creates a new selection model for the list and its header each time the model is changed, and only deletes the old ones with their model or the list.
  const QList<QItemSelectionModel*> selection_models = ui_->list->findChildren<QItemSelectionModel*>();
  for (QItemSelectionModel *selection_model : selection_models) {
    if (selection_model != ui_->list->selectionModel()) selection_model->deleteLater();
  }

  QObject::connect(current_playlist_->queue(), &Queue::layoutChanged, this, &QueueView::UpdateButtonState);
  QObject::connect(ui_->list->selectionModel(), &QItemSelectionModel::currentChanged, this, &QueueView::UpdateButtonState);
  QObject::connect(ui_->list->selectionModel(), &QItemSelectionModel::selectionChanged, this, &QueueView::UpdateButtonState);

  // The new queue can have songs when the previous one was empty, and nothing is selected in it.
  UpdateButtonState();

  QMetaObject::invokeMethod(current_playlist_->queue(), &Queue::UpdateSummaryText);

}

QList<int> QueueView::SelectedRows() const {

  QList<int> rows;
  const QModelIndexList indexes = ui_->list->selectionModel()->selectedRows();
  rows.reserve(indexes.count());
  for (const QModelIndex &idx : indexes) rows << idx.row();
  std::sort(rows.begin(), rows.end());

  return rows;

}

void QueueView::MoveUp() {
  current_playlist_->queue()->MoveUp(SelectedRows());
}

void QueueView::MoveDown() {
  current_playlist_->queue()->MoveDown(SelectedRows());
}

void QueueView::Clear() {
  current_playlist_->queue()->Clear();
}

void QueueView::Remove() {

  // collect the rows to be removed
  QList<int> row_list;
  const QModelIndexList indexes = ui_->list->selectionModel()->selectedRows();
  for (const QModelIndex &idx : indexes) {
    if (idx.isValid()) row_list << idx.row();
  }

  current_playlist_->queue()->Remove(row_list);

}

// Tracks which are not next to each other are removed separately, and each time the selection changes too, so the buttons are updated once when all of them are removed.
void QueueView::TracksAboutToBeRemoved() {
  removing_tracks_ = true;
}

void QueueView::TracksRemoved() {

  removing_tracks_ = false;
  UpdateButtonState();

}

void QueueView::UpdateButtonState() {

  if (removing_tracks_) return;

  if (ui_->list->selectionModel()->selectedRows().count() > 0) {
    ui_->remove->setEnabled(true);
    QModelIndex index_top = ui_->list->model()->index(0, 0);
    QModelIndex index_bottom = ui_->list->model()->index(ui_->list->model()->rowCount() - 1, 0);
    const QModelIndexList selected = ui_->list->selectionModel()->selectedIndexes();
    bool all_selected = ui_->list->selectionModel()->selectedRows().count() == ui_->list->model()->rowCount();
    ui_->move_up->setEnabled(!all_selected && !selected.contains(index_top));
    ui_->move_down->setEnabled(!all_selected && !selected.contains(index_bottom));
  }
  else {
    ui_->move_up->setEnabled(false);
    ui_->move_down->setEnabled(false);
    ui_->remove->setEnabled(false);
  }

  ui_->clear->setEnabled(!current_playlist_->queue()->is_empty());

}

void QueueView::PlaylistDestroyed() {
  current_playlist_ = nullptr;
  // We'll get another CurrentPlaylistChanged() soon
}
