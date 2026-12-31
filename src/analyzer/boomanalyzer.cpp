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

#include <cmath>
#include <algorithm>

#include <QWidget>
#include <QPainter>
#include <QPointF>
#include <QPalette>

#include "boombaseanalyzer.h"
#include "boomanalyzer.h"

const char *BoomAnalyzer::kName = QT_TRANSLATE_NOOP("AnalyzerContainer", "Boom analyzer");

BoomAnalyzer::BoomAnalyzer(QWidget *parent) : BoomBaseAnalyzer(parent) {}

// The height of a bar for a value of the spectrum.
double BoomAnalyzer::BarHeight(const float value) const {

  return std::min(log10(value * 256.0) * F_, static_cast<double>(MaxBarHeight()));

}

int BoomAnalyzer::MaxBarHeight() const {
  return std::max(0, height() - 1);
}

// Draws the bars and peaks with their current heights on the canvas.
void BoomAnalyzer::DrawCanvas() {

  if (canvas_.isNull()) return;

  canvas_.fill(palette().color(QPalette::Window));
  QPainter canvas_painter(&canvas_);

  int x = 0;
  for (size_t i = 0; i < static_cast<size_t>(bands_); ++i, x += column_width_ + 1) {
    int y = height() - static_cast<int>(bar_height_[i]);
    canvas_painter.drawPixmap(QPointF(x + 1, y), barPixmap_, PixmapRect(barPixmap_, 0, y, -1, -1));
    if (bar_height_[i] > 0) {
      DrawPixelOutline(canvas_painter, x, y, column_width_ - 1, height() - y - 1, palette().color(QPalette::Active, QPalette::Highlight));
    }

    y = height() - static_cast<int>(peak_height_[i]);
    DrawPixelLine(canvas_painter, x, x + column_width_ - 1, y, palette().color(QPalette::Midlight));
  }

}
