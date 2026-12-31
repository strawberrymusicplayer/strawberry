/*
   Strawberry Music Player
   This file was part of Clementine.
   Copyright 2004, Max Howell <max.howell@methylblue.com>
   Copyright 2009-2010, David Sansome <davidsansome@gmail.com>
   Copyright 2010, 2014, John Maguire <john.maguire@gmail.com>
   Copyright 2014-2015, Mark Furneaux <mark@furneaux.ca>
   Copyright 2014, Krzysztof Sobiecki <sobkas@gmail.com>
   Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>

   Strawberry is free software: you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
   (at your option) any later version.

   Strawberry is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with Strawberry.  If not, see <http://www.gnu.org/licenses/>.

 */

#ifndef BOOMBASEANALYZER_H
#define BOOMBASEANALYZER_H

#include "analyzerbase.h"

#include <QtGlobal>
#include <QObject>
#include <QPixmap>
#include <QPainter>
#include <QColor>

class QWidget;
class QResizeEvent;

class BoomBaseAnalyzer : public AnalyzerBase {
  Q_OBJECT

 public:
  explicit BoomBaseAnalyzer(QWidget *parent);

  void SetScaling(const bool scaling) override;

  void transform(Scope &s) override;
  void analyze(QPainter &p, const Scope &scope, const bool new_frame) override;

 protected:
  void resizeEvent(QResizeEvent *e) override;
  void paletteChange() override;

  virtual double BarHeight(const float value) const = 0;
  virtual int MaxBarHeight() const = 0;

  void UpdateHeights();

  void DrawBar(QPainter &p, const QPixmap &bar_pixmap, const int x, const int y, const qreal source_y, const int bar_height) const;

  virtual void DrawCanvas() = 0;

  static const int kColumnWidth;
  static const int kMaxBandCount;
  static const int kMinBandCount;
  static const double kBarFallSpeed;
  static const double kPeakAcceleration;

  int bands_;
  int column_width_;
  Scope scope_;

  double F_;

  std::vector<double> bar_height_;
  std::vector<double> peak_height_;
  std::vector<double> peak_speed_;

  QPixmap barPixmap_;
  QPixmap canvas_;
};

#endif  // BOOMBASEANALYZER_H
