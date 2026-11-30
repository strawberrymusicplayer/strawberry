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

#include <QWidget>
#include <QSize>
#include <QStyle>
#include <QToolButton>
#include <QPaintEvent>
#include <QResizeEvent>

#include "ratingbox.h"

RatingBox::RatingBox(QWidget *parent)
    : RatingWidget(parent),
      ExtendedEditor(this, 6) {

  has_clear_button_ = false;
  QObject::connect(reset_button_, &QToolButton::clicked, this, &RatingBox::Reset);

}

void RatingBox::paintEvent(QPaintEvent *e) {
  RatingWidget::paintEvent(e);
  Paint(this);
}

void RatingBox::resizeEvent(QResizeEvent *e) {
  RatingWidget::resizeEvent(e);
  Resize();
}

void RatingBox::Resize() {

  const QSize sz = widget_->sizeHint();
  const int frame_width = widget_->style()->pixelMetric(QStyle::PM_DefaultFrameWidth);
  const int y = (rect().height() - sz.height()) / 2 + frame_width; // Plus frame width as inside

  reset_button_->move(frame_width + rect().width() - (kResetIconSize + extra_right_padding_), y);

}
