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

#ifndef SPINBOX_H
#define SPINBOX_H

#include <QtGlobal>
#include <QObject>
#include <QWidget>
#include <QString>
#include <QSpinBox>

#include "extendededitor.h"

class QPaintEvent;
class QResizeEvent;

class SpinBox : public QSpinBox, public ExtendedEditor {
  Q_OBJECT
  Q_PROPERTY(QString hint READ hint WRITE set_hint)  // clazy:exclude=qproperty-without-notify
  Q_PROPERTY(bool has_clear_button READ has_clear_button WRITE set_clear_button)  // clazy:exclude=qproperty-without-notify
  Q_PROPERTY(bool has_reset_button READ has_reset_button WRITE set_reset_button)  // clazy:exclude=qproperty-without-notify

 public:
  explicit SpinBox(QWidget *parent = nullptr);

  // QSpinBox
  QString textFromValue(int val) const override;

  // ExtendedEditor
  void set_enabled(bool enabled) override { QSpinBox::setEnabled(enabled); }
  void set_font(const QFont &font) override { QSpinBox::setFont(font); }

  QVariant value() const override { return QSpinBox::value(); }
  void set_value(const QVariant &value) override { QSpinBox::setValue(value.toInt()); }
  bool is_empty() const override { return text().isEmpty() || text() == QStringLiteral("0"); }

 public Q_SLOTS:
  void set_focus() override { QSpinBox::setFocus(); }
  void clear() override { QSpinBox::clear(); }

 protected:
  void paintEvent(QPaintEvent *e) override;
  void resizeEvent(QResizeEvent *e) override;

 Q_SIGNALS:
  void Reset();
};

#endif  // SPINBOX_H
