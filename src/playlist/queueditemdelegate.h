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

#ifndef QUEUEDITEMDELEGATE_H
#define QUEUEDITEMDELEGATE_H

#include "config.h"

#include <QObject>
#include <QStyledItemDelegate>
#include <QStyleOptionViewItem>
#include <QModelIndex>
#include <QString>
#include <QRect>
#include <QFont>

#include "playlist.h"

class QPainter;

class QueuedItemDelegate : public QStyledItemDelegate {
  Q_OBJECT

 public:
  explicit QueuedItemDelegate(QObject *parent, const int indicator_column = static_cast<int>(Playlist::Column::Title));

  void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &idx) const override;
  static void DrawBox(QPainter *painter, const QRect line_rect, const QFont &font, const QString &text, int width = -1, const float opacity = 1.0);

  int queue_indicator_size(const QModelIndex &idx) const;

  void set_show_explicit(const bool show_explicit) { show_explicit_ = show_explicit; }

 protected:
  void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &idx) const override;

 private:
  int indicator_column_;
  bool show_explicit_;
};

#endif  // QUEUEDITEMDELEGATE_H
