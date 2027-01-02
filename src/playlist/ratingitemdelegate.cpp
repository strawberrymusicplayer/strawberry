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

#include "config.h"

#include <cmath>

#include <QObject>
#include <QWidget>
#include <QAbstractItemView>
#include <QItemSelectionModel>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QModelIndex>
#include <QPersistentModelIndex>
#include <QVariant>
#include <QString>
#include <QLocale>
#include <QPainter>
#include <QPoint>
#include <QSize>

#include "widgets/ratingwidget.h"
#include "playlist.h"
#include "playlistdelegatebase.h"
#include "ratingitemdelegate.h"

RatingItemDelegate::RatingItemDelegate(QObject *parent) : PlaylistDelegateBase(parent) {}

void RatingItemDelegate::set_mouse_over(const QModelIndex &idx, const QPoint pos) {

  mouse_over_index_ = idx;
  mouse_over_pos_ = pos;

}

void RatingItemDelegate::set_mouse_out() {

  mouse_over_index_ = QPersistentModelIndex();

}

void RatingItemDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &idx) const {

  // Draw the background
  option.widget->style()->drawPrimitive(QStyle::PE_PanelItemViewItem, &option, painter, option.widget);

  // Don't draw anything else if the user can't set the rating of this item
  if (!idx.data(Playlist::Role_CanSetRating).toBool()) return;

  bool hover = mouse_over_index_.isValid() && mouse_over_index_ == idx;
  if (!hover && mouse_over_index_.isValid()) {
    // The hovered rating is shown on all selected rows when the hovered row is selected.
    // Ask the selection model instead of using a list of the selected cells, which is slow with a large selection.
    const QAbstractItemView *view = qobject_cast<const QAbstractItemView*>(option.widget);
    const QItemSelectionModel *selection_model = view ? view->selectionModel() : nullptr;
    hover = selection_model && selection_model->isSelected(mouse_over_index_) && selection_model->isSelected(idx);
  }

  // The stars can be at another position in the hovered row, see PlaylistView::ContentRect().
  const float rating = (hover ? RatingPainter::RatingForPos(mouse_over_pos_, Adjusted(option, mouse_over_index_).rect) : idx.data().toFloat());

  painter_.Paint(painter, Adjusted(option, idx).rect, rating);

}

QSize RatingItemDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &idx) const {

  QSize size = PlaylistDelegateBase::sizeHint(option, idx);
  size.setWidth(size.height() * RatingPainter::kStarCount);
  return size;

}

QString RatingItemDelegate::displayText(const QVariant &value, const QLocale &locale) const {

  Q_UNUSED(locale)

  if (value.isNull() || value.toFloat() <= 0) return QString();

  // Round to the nearest 0.5
  const float rating = static_cast<float>(lround(value.toFloat() * RatingPainter::kStarCount * 2)) / 2;

  return QString::number(rating, 'f', 1);

}
