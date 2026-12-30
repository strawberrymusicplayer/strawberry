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

#ifndef CHECKBOX_H
#define CHECKBOX_H

#include <QtGlobal>
#include <QObject>
#include <QWidget>
#include <QString>
#include <QCheckBox>

#include "extendededitor.h"

class QPaintEvent;
class QResizeEvent;

class CheckBox : public QCheckBox, public ExtendedEditor {
  Q_OBJECT
  Q_PROPERTY(QString hint READ hint WRITE set_hint)  // clazy:exclude=qproperty-without-notify
  Q_PROPERTY(bool has_clear_button READ has_clear_button WRITE set_clear_button)  // clazy:exclude=qproperty-without-notify
  Q_PROPERTY(bool has_reset_button READ has_reset_button WRITE set_reset_button)  // clazy:exclude=qproperty-without-notify

 public:
  explicit CheckBox(QWidget *parent = nullptr);

  void set_enabled(bool enabled) override { QCheckBox::setEnabled(enabled); }
  void set_font(const QFont &font) override { QCheckBox::setFont(font); }

  bool is_empty() const override { return QCheckBox::checkState() == Qt::PartiallyChecked; }
  QVariant value() const override { return QCheckBox::isChecked(); }
  void set_value(const QVariant &value) override { QCheckBox::setCheckState(value.toBool() ? Qt::Checked : Qt::Unchecked); }
  void set_partially() override { QCheckBox::setCheckState(Qt::PartiallyChecked); }

 protected:
  void Resize() override;

 public Q_SLOTS:
  void set_focus() override { QCheckBox::setFocus(); }
  void clear() override { QCheckBox::setChecked(false); }

 protected:
  void paintEvent(QPaintEvent *e) override;
  void resizeEvent(QResizeEvent *e) override;
  void nextCheckState() override;

 Q_SIGNALS:
  void Reset();
};

#endif  // CHECKBOX_H
