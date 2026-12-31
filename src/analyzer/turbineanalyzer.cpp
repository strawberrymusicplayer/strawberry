/*
   Strawberry Music Player
   This file was part of Clementine.
   Copyright 2003, Stanislav Karchebny <berkus@users.sf.net>
   Copyright 2003, Max Howell <max.howell@methylblue.com>
   Copyright 2009-2010, David Sansome <davidsansome@gmail.com>
   Copyright 2014-2015, Mark Furneaux <mark@furneaux.ca>
   Copyright 2014, Krzysztof Sobiecki <sobkas@gmail.com>
   Copyright 2014, John Maguire <john.maguire@gmail.com>
   Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>

   Clementine is free software: you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
   (at your option) any later version.

   Clementine is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with Clementine.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "config.h"

#include <cmath>
#include <algorithm>

#include <QPainter>
#include <QColor>
#include <QPixmap>
#include <QPointF>
#include <QTransform>

#include "turbineanalyzer.h"

const char *TurbineAnalyzer::kName = QT_TRANSLATE_NOOP("AnalyzerContainer", "Turbine");

TurbineAnalyzer::TurbineAnalyzer(QWidget *parent) : BoomBaseAnalyzer(parent) {}

double TurbineAnalyzer::BarHeight(const float value) const {

  return static_cast<float>(std::min(log10(value * 256.0) * F_ * 0.5, static_cast<double>(MaxBarHeight())));

}

// The bars go up and down from the middle, so they have half the height.
int TurbineAnalyzer::MaxBarHeight() const {
  return std::max(0, (height() / 2) - 1);
}

// Draws the bars up and down from the middle, the lower half is the mirror image of the upper half.
void TurbineAnalyzer::DrawCanvas() {

  if (canvas_.isNull()) return;

  const int hd2 = height() / 2;

  canvas_.fill(palette().color(QPalette::Window));
  QPainter canvas_painter(&canvas_);

  const QPixmap mirrored_bar_pixmap = barPixmap_.transformed(QTransform::fromScale(1, -1));
  const qreal mirrored_bar_y = barPixmap_.deviceIndependentSize().height() - hd2;

  int x = 0;
  for (size_t i = 0; i < static_cast<size_t>(bands_); ++i, x += column_width_ + 1) {
    const int bar_height = static_cast<int>(bar_height_[i]);
    const int y = hd2 - bar_height;
    if (bar_height > 0) {
      canvas_painter.drawPixmap(QPointF(x + 1, y), barPixmap_, PixmapRect(barPixmap_, 0, y, -1, bar_height));
      canvas_painter.drawPixmap(QPointF(x + 1, hd2), mirrored_bar_pixmap, PixmapRect(mirrored_bar_pixmap, 0, mirrored_bar_y, -1, bar_height));
      DrawPixelOutline(canvas_painter, x, y, column_width_ - 1, bar_height * 2 - 1, palette().color(QPalette::Active, QPalette::Highlight));
    }

    const int x2 = x + column_width_ - 1;
    const int peak_height = static_cast<int>(peak_height_[i]);
    const QColor peak_color = palette().color(QPalette::Midlight);
    DrawPixelLine(canvas_painter, x, x2, hd2 - peak_height, peak_color);
    DrawPixelLine(canvas_painter, x, x2, hd2 + peak_height, peak_color);
  }

}
