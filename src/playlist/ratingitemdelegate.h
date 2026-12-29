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

#ifndef RATINGITEMDELEGATE_H
#define RATINGITEMDELEGATE_H

#include "config.h"

#include <QObject>
#include <QStyleOptionViewItem>
#include <QModelIndex>
#include <QPersistentModelIndex>
#include <QVariant>
#include <QString>
#include <QLocale>
#include <QPoint>
#include <QSize>

#include "widgets/ratingwidget.h"
#include "playlistdelegatebase.h"

class QPainter;

class RatingItemDelegate : public PlaylistDelegateBase {
  Q_OBJECT

 public:
  explicit RatingItemDelegate(QObject *parent);
  void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &idx) const override;
  QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &idx) const override;
  QString displayText(const QVariant &value, const QLocale &locale) const override;

  void set_mouse_over(const QModelIndex &idx, const QPoint pos);
  void set_mouse_out();
  bool is_mouse_over() const { return mouse_over_index_.isValid(); }
  QModelIndex mouse_over_index() const { return mouse_over_index_; }

 private:
  RatingPainter painter_;

  // A persistent index, since rows can be inserted, removed or moved while the mouse is over the rating, which would make a plain index point to another row.
  QPersistentModelIndex mouse_over_index_;
  QPoint mouse_over_pos_;
};

#endif  // RATINGITEMDELEGATE_H
