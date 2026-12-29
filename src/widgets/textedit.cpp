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
#include <QPlainTextEdit>
#include <QToolButton>
#include <QPaintEvent>
#include <QResizeEvent>

#include "textedit.h"

TextEdit::TextEdit(QWidget *parent)
    : QPlainTextEdit(parent),
      ExtendedEditor(this) {

  QObject::connect(reset_button_, &QToolButton::clicked, this, &TextEdit::Reset);
  QObject::connect(this, &TextEdit::textChanged, [this]() { viewport()->update(); });  // To clear the hint

}

void TextEdit::paintEvent(QPaintEvent *e) {
  QPlainTextEdit::paintEvent(e);
  Paint(viewport());
}

void TextEdit::resizeEvent(QResizeEvent *e) {
  QPlainTextEdit::resizeEvent(e);
  Resize();
}
