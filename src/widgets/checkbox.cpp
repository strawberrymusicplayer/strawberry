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
#include <QCheckBox>
#include <QSize>
#include <QStyle>
#include <QToolButton>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QGuiApplication>

#include "checkbox.h"

CheckBox::CheckBox(QWidget *parent)
    : QCheckBox(parent), ExtendedEditor(this, 4, false) {

  has_clear_button_ = false;
  is_rtl_ = QGuiApplication::isRightToLeft();
  QObject::connect(reset_button_, &QToolButton::clicked, this, &CheckBox::Reset);

}

void CheckBox::paintEvent(QPaintEvent *e) {
  QCheckBox::paintEvent(e);
  Paint(this);
}

void CheckBox::resizeEvent(QResizeEvent *e) {
  QCheckBox::resizeEvent(e);
  Resize();
}

// The partially checked state is only for different values, so clicking changes between checked and unchecked.
void CheckBox::nextCheckState() {
  QCheckBox::setCheckState(checkState() == Qt::Checked ? Qt::Unchecked : Qt::Checked);
}

void CheckBox::Resize() {

  const QSize sz = widget_->sizeHint();
  const int frame_width = widget_->style()->pixelMetric(QStyle::PM_DefaultFrameWidth);
  const int y = (rect().height() - sz.height()) / 2 - frame_width; // Less frame width as outside

  if (!is_rtl_) {
    reset_button_->move(frame_width + sz.width() + extra_right_padding_, y); // Using `extra_right_padding_` as how far to right of checkbox
  }
  else {
    reset_button_->move(rect().width() - (frame_width + sz.width() + kResetIconSize + extra_right_padding_), y);
  }

}
