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
#include <QString>
#include <QSpinBox>
#include <QToolButton>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QGuiApplication>

#include "spinbox.h"

using namespace Qt::Literals::StringLiterals;

SpinBox::SpinBox(QWidget *parent)
    : QSpinBox(parent),
      ExtendedEditor(this, 14, false) {

  if (QGuiApplication::isRightToLeft()) {
    extra_right_padding_ = 0; // Up/down arrows on left
  }
  QObject::connect(reset_button_, &QToolButton::clicked, this, &SpinBox::Reset);
}

QString SpinBox::textFromValue(int val) const {

  if (val <= 0 && !hint_.isEmpty()) {
    return u"-"_s;
  }
  return QSpinBox::textFromValue(val);

}

void SpinBox::paintEvent(QPaintEvent *e) {
  QSpinBox::paintEvent(e);
  Paint(this);
}

void SpinBox::resizeEvent(QResizeEvent *e) {
  QSpinBox::resizeEvent(e);
  Resize();
}
