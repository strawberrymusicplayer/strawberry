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

#ifndef RATINGBOX_H
#define RATINGBOX_H

#include <QtGlobal>
#include <QObject>
#include <QWidget>

#include "ratingwidget.h"
#include "extendededitor.h"

class QPaintEvent;
class QResizeEvent;

class RatingBox : public RatingWidget, public ExtendedEditor {
  Q_OBJECT

  Q_PROPERTY(QString hint READ hint WRITE set_hint)  // clazy:exclude=qproperty-without-notify

 public:
  explicit RatingBox(QWidget *parent = nullptr);

  void set_enabled(bool enabled) override { RatingWidget::setEnabled(enabled); }
  void set_font(const QFont &font) override { RatingWidget::setFont(font); }

  QVariant value() const override { return RatingWidget::rating(); }
  void set_value(const QVariant &value) override { RatingWidget::set_rating(value.toFloat()); }

  void set_partially() override { RatingWidget::set_rating(0.0F); }

 protected:
  void Resize() override;

 public Q_SLOTS:
  void set_focus() override { RatingWidget::setFocus(); }
  void clear() override {}

 protected:
  void paintEvent(QPaintEvent *e) override;
  void resizeEvent(QResizeEvent *e) override;

 Q_SIGNALS:
  void Reset();
};

#endif  // RATINGBOX_H
