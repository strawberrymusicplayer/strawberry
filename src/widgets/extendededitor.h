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

#ifndef EXTENDEDEDITOR_H
#define EXTENDEDEDITOR_H

#include <QtGlobal>
#include <QString>

#include "lineeditinterface.h"

class QWidget;
class QToolButton;
class QPaintDevice;

// The hint/clear/reset properties on the editor classes derived from ExtendedEditor are Designer and stylesheet setup properties whose setters live in the non-QObject ExtendedEditor base, so they cannot have NOTIFY signals and are excluded from the clazy qproperty-without-notify check.
class ExtendedEditor : public LineEditInterface {

 public:
  explicit ExtendedEditor(QWidget *widget, const int extra_right_padding = 0, const bool draw_hint = true);
  ~ExtendedEditor() override {}

  virtual bool is_empty() const { return value().toString().isEmpty(); }

  QString hint() const override { return hint_; }
  void set_hint(const QString &hint) override;
  void clear_hint() override { set_hint(QString()); }

  bool has_clear_button() const { return has_clear_button_; }
  void set_clear_button(const bool visible);

  bool has_reset_button() const { return has_reset_button_; }
  void set_reset_button(const bool visible);

  qreal font_point_size() const { return font_point_size_; }
  void set_font_point_size(const qreal size) { font_point_size_ = size; }

 protected:
  static constexpr int kResetIconSize = 16;

  void Paint(QPaintDevice *device);
  virtual void Resize();

 private:
  void UpdateButtonGeometry();

 protected:
  QString hint_;

  bool has_clear_button_;
  bool has_reset_button_;
  QToolButton *clear_button_;
  QToolButton *reset_button_;

  int extra_right_padding_;
  bool draw_hint_;
  qreal font_point_size_;
  bool is_rtl_;
};

#endif  // EXTENDEDEDITOR_H
