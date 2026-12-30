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

  // The bars go up and down from the middle, so they have half the height.
  const uint max_height = static_cast<uint>(height() / 2) - 1;
  return static_cast<float>(std::min(log10(value * 256.0) * F_ * 0.5, max_height * 1.0));

}

// Draws the bars up and down from the middle, the lower half is the mirror image of the upper half.
void TurbineAnalyzer::DrawCanvas() {

  if (canvas_.isNull()) return;

  const uint hd2 = static_cast<uint>(height() / 2);

  canvas_.fill(palette().color(QPalette::Window));
  QPainter canvas_painter(&canvas_);

  const QPixmap mirrored_bar_pixmap = barPixmap_.transformed(QTransform::fromScale(1, -1));
  const qreal mirrored_bar_y = barPixmap_.deviceIndependentSize().height() - hd2;

  for (uint i = 0, x = 0, y = 0; i < static_cast<uint>(bands_); ++i, x += kColumnWidth + 1) {
    y = hd2 - static_cast<uint>(bar_height_[i]);
    const int bar_height = static_cast<int>(bar_height_[i]);
    if (bar_height > 0) {
      canvas_painter.drawPixmap(QPointF(x + 1, y), barPixmap_, PixmapRect(barPixmap_, 0, y, -1, bar_height));
      canvas_painter.drawPixmap(QPointF(x + 1, hd2), mirrored_bar_pixmap, PixmapRect(mirrored_bar_pixmap, 0, mirrored_bar_y, -1, bar_height));
      DrawPixelOutline(canvas_painter, static_cast<int>(x), static_cast<int>(y), kColumnWidth - 1, bar_height * 2 - 1, palette().color(QPalette::Active, QPalette::Highlight));
    }

    const uint x2 = x + kColumnWidth - 1;
    const QColor peak_color = palette().color(QPalette::Midlight);
    y = hd2 - static_cast<uint>(peak_height_[i]);
    DrawPixelLine(canvas_painter, static_cast<int>(x), static_cast<int>(x2), static_cast<int>(y), peak_color);
    y = hd2 + static_cast<uint>(peak_height_[i]);
    DrawPixelLine(canvas_painter, static_cast<int>(x), static_cast<int>(x2), static_cast<int>(y), peak_color);
  }

}
