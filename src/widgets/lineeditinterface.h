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

#ifndef LINEEDITINTERFACE_H
#define LINEEDITINTERFACE_H

#include <QtGlobal>
#include <QString>
#include <QVariant>

class QWidget;
class QFont;

class LineEditInterface {

 public:
  explicit LineEditInterface(QWidget *widget);
  virtual ~LineEditInterface();

  QWidget *widget() const;

  virtual void set_enabled(const bool enabled) = 0;
  virtual void set_font(const QFont &font) = 0;
  virtual void set_focus() = 0;

  virtual void clear() = 0;
  virtual QVariant value() const = 0;
  virtual void set_value(const QVariant &value) = 0;

  virtual QString hint() const = 0;
  virtual void set_hint(const QString &hint) = 0;
  virtual void clear_hint() = 0;

  virtual void set_partially();

 protected:
  QWidget *widget_;

 private:
  Q_DISABLE_COPY(LineEditInterface)
};

#endif  // LINEEDITINTERFACE_H
