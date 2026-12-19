/*
 * Strawberry Music Player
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

#ifndef TAGCOMPLETIONITEMDELEGATE_H
#define TAGCOMPLETIONITEMDELEGATE_H

#include "config.h"

#include <QObject>
#include <QStyleOptionViewItem>
#include <QModelIndex>

#include "includes/shared_ptr.h"
#include "playlist.h"
#include "playlistdelegatebase.h"

class QWidget;
class CollectionBackend;

class TagCompletionItemDelegate : public PlaylistDelegateBase {
  Q_OBJECT

 public:
  explicit TagCompletionItemDelegate(QObject *parent, SharedPtr<CollectionBackend> backend, Playlist::Column column) : PlaylistDelegateBase(parent), backend_(backend), column_(column) {};

  QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &option, const QModelIndex &idx) const override;

 private:
  SharedPtr<CollectionBackend> backend_;
  Playlist::Column column_;
};

#endif  // TAGCOMPLETIONITEMDELEGATE_H
