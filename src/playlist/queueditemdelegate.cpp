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

#include <algorithm>

#include <QObject>
#include <QStyledItemDelegate>
#include <QStyleOptionViewItem>
#include <QModelIndex>
#include <QString>
#include <QPainter>
#include <QPen>
#include <QColor>
#include <QRgb>
#include <QLinearGradient>
#include <QFont>
#include <QFontMetrics>
#include <QRect>

#include "widgets/expliciticon.h"
#include "playlist.h"
#include "playlistview.h"
#include "queueditemdelegate.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr int kQueueBoxBorder = 1;
constexpr int kQueueBoxCornerRadius = 3;
constexpr int kQueueBoxLength = 30;
constexpr QRgb kQueueBoxGradientColor1 = qRgb(102, 150, 227);
constexpr QRgb kQueueBoxGradientColor2 = qRgb(77, 121, 200);
constexpr int kQueueOpacitySteps = 10;
constexpr float kQueueOpacityLowerBound = 0.4F;
}  // namespace

QueuedItemDelegate::QueuedItemDelegate(QObject *parent, const int indicator_column)
    : QStyledItemDelegate(parent),
      indicator_column_(indicator_column),
      show_explicit_(false) {}

void QueuedItemDelegate::initStyleOption(QStyleOptionViewItem *option, const QModelIndex &idx) const {

  QStyledItemDelegate::initStyleOption(option, idx);

  if (show_explicit_ && idx.column() == indicator_column_ && idx.data(Playlist::Role_IsExplicit).toBool()) {
    ExplicitIcon::InitStyleOption(option);
    // The play or pause icon can reach into the column, move the explicit icon after it.
    // When the start of the column is scrolled out of the view, the title is not moved along.
    const PlaylistView *view = qobject_cast<const PlaylistView*>(option->widget);
    if (view && option->direction == Qt::LeftToRight && option->rect.left() >= 0 && idx.data(Playlist::Role_IsCurrent).toBool()) {
      option->rect.setLeft(std::min(std::max(option->rect.left(), view->CurrentTrackIconRight()), option->rect.right()));
    }
  }

}

void QueuedItemDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &idx) const {

  QStyledItemDelegate::paint(painter, option, idx);

  if (idx.column() == indicator_column_) {
    bool ok = false;
    const int queue_pos = idx.data(Playlist::Role_QueuePosition).toInt(&ok);
    if (ok && queue_pos != -1) {
      float opacity = static_cast<float>(kQueueOpacitySteps - std::min(kQueueOpacitySteps, queue_pos));
      opacity /= kQueueOpacitySteps;
      opacity *= 1.0F - kQueueOpacityLowerBound;
      opacity += kQueueOpacityLowerBound;
      DrawBox(painter, option.rect, option.font, QString::number(queue_pos + 1), kQueueBoxLength, opacity);
    }
  }

}

void QueuedItemDelegate::DrawBox(QPainter *painter, const QRect line_rect, const QFont &font, const QString &text, int width, const float opacity) {

  QFont smaller = font;
  smaller.setPointSize(smaller.pointSize() - 1);
  smaller.setBold(true);

  if (width == -1) {
    width = QFontMetrics(font).horizontalAdvance(text + u"  "_s);
  }

  QRect rect(line_rect);
  rect.setLeft(rect.right() - width - kQueueBoxBorder);
  rect.setWidth(width);
  rect.setTop(rect.top() + kQueueBoxBorder);
  rect.setBottom(rect.bottom() - kQueueBoxBorder - 1);

  QRect text_rect(rect);
  text_rect.setBottom(text_rect.bottom() + 1);

  QLinearGradient gradient(rect.topLeft(), rect.bottomLeft());
  gradient.setColorAt(0.0, kQueueBoxGradientColor1);
  gradient.setColorAt(1.0, kQueueBoxGradientColor2);

  painter->save();

  painter->setOpacity(opacity);

  // Turn on antialiasing
  painter->setRenderHint(QPainter::Antialiasing);

  // Draw the box
  painter->translate(0.5, 0.5);
  painter->setPen(QPen(Qt::white, 1));
  painter->setBrush(gradient);
  painter->drawRoundedRect(rect, kQueueBoxCornerRadius, kQueueBoxCornerRadius);

  // Draw the text
  painter->setFont(smaller);
  painter->drawText(rect, Qt::AlignCenter, text);
  painter->translate(-0.5, -0.5);

  painter->restore();

}

int QueuedItemDelegate::queue_indicator_size(const QModelIndex &idx) const {

  if (idx.column() == indicator_column_) {
    const int queue_pos = idx.data(Playlist::Role_QueuePosition).toInt();
    if (queue_pos != -1) {
      return kQueueBoxLength + kQueueBoxBorder * 2;
    }
  }
  return 0;

}
