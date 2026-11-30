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
#include <QLineEdit>
#include <QToolButton>
#include <QPaintEvent>
#include <QResizeEvent>

#include "lineedit.h"

LineEdit::LineEdit(QWidget *parent) : QLineEdit(parent), ExtendedEditor(this) {
  QObject::connect(reset_button_, &QToolButton::clicked, this, &LineEdit::Reset);
  QObject::connect(this, &LineEdit::textChanged, this, &LineEdit::text_changed);
}

void LineEdit::text_changed(const QString &text) {

  if (text.isEmpty()) {
    // Consider empty string as LTR
    set_rtl(false);
  }
  else {
    // For some reason Qt will detect any text with LTR at the end as LTR, so instead compare only the first character
    set_rtl(QString(text.at(0)).isRightToLeft());
  }
  Resize();

}

void LineEdit::paintEvent(QPaintEvent *e) {
  QLineEdit::paintEvent(e);
  Paint(this);
}

void LineEdit::resizeEvent(QResizeEvent *e) {
  QLineEdit::resizeEvent(e);
  Resize();
}
