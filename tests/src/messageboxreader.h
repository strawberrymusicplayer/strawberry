/*
 * Strawberry Music Player
 * Copyright 2027, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef MESSAGEBOXREADER_H
#define MESSAGEBOXREADER_H

#include <QApplication>
#include <QList>
#include <QMessageBox>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

class MessageBoxReader {
 public:
  explicit MessageBoxReader() {
    QObject::connect(&timer_, &QTimer::timeout, &timer_, [this]() { ReadMessageBox(); });
    timer_.start(10);
  }

  QStringList texts() const { return texts_; }
  QList<Qt::TextFormat> text_formats() const { return text_formats_; }

 private:
  void ReadMessageBox() {
    QMessageBox *messagebox = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    if (!messagebox) return;
    texts_ << messagebox->text();
    text_formats_ << messagebox->textFormat();
    messagebox->accept();
  }

  QTimer timer_;
  QStringList texts_;
  QList<Qt::TextFormat> text_formats_;
};

#endif  // MESSAGEBOXREADER_H
