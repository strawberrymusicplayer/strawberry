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

#include "boomanalyzer.h"

#include <cmath>
#include <algorithm>

#include <QWidget>
#include <QPixmap>
#include <QPainter>
#include <QPointF>
#include <QPalette>
#include <QColor>

#include "engine/enginebase.h"
#include "fht.h"
#include "analyzerbase.h"

const int BoomAnalyzer::kColumnWidth = 4;
const int BoomAnalyzer::kMaxBandCount = 256;
const int BoomAnalyzer::kMinBandCount = 32;

const char *BoomAnalyzer::kName = QT_TRANSLATE_NOOP("AnalyzerContainer", "Boom analyzer");

BoomAnalyzer::BoomAnalyzer(QWidget *parent)
    : AnalyzerBase(parent, 9),
      bands_(0),
      scope_(kMinBandCount),
      K_barHeight_(1.271),
      F_peakSpeed_(1.103),
      F_(1.0),
      bar_height_(kMaxBandCount, 0),
      peak_height_(kMaxBandCount, 0),
      peak_speed_(kMaxBandCount, 0.01),
      barPixmap_(kColumnWidth, 50) {

  setMinimumWidth(kMinBandCount * (kColumnWidth + 1) - 1);
  setMaximumWidth(kMaxBandCount * (kColumnWidth + 1) - 1);

}

void BoomAnalyzer::changeK_barHeight(const int new_value) {
  K_barHeight_ = static_cast<double>(new_value) / 1000;
}

void BoomAnalyzer::changeF_peakSpeed(const int new_value) {
  F_peakSpeed_ = static_cast<double>(new_value) / 1000;
}

void BoomAnalyzer::resizeEvent(QResizeEvent *e) {

  QWidget::resizeEvent(e);

  const int HEIGHT = height() - 2;
  const double h = 1.2 / HEIGHT;

  bands_ = std::min(static_cast<int>(static_cast<double>(width() + 1) / (kColumnWidth + 1)) + 1, kMaxBandCount);
  scope_.resize(static_cast<size_t>(bands_));

  F_ = static_cast<double>(HEIGHT) / (log10(256) * 1.1 /*<- max. amplitude*/);

  barPixmap_ = CreatePixmap(kColumnWidth - 2, HEIGHT);
  canvas_ = CreatePixmap(size());
  canvas_.fill(palette().color(QPalette::Window));

  QPainter p(&barPixmap_);
  for (int y = 0; y < HEIGHT; ++y) {
    const double F = static_cast<double>(y) * h;

    // A rectangle covers the row exactly, a line with a pen is centered on the edge of the row on high DPI screens, so it covers half of two rows.
    p.fillRect(0, y, kColumnWidth - 2, 1, QColor(std::max(0, 255 - static_cast<int>(229.0 * F)), std::max(0, 255 - static_cast<int>(229.0 * F)), std::max(0, 255 - static_cast<int>(191.0 * F))));
  }
  p.end();

  // The bars are drawn on the new canvas, so the analyzer keeps showing them while paused.
  DrawCanvas();

}

void BoomAnalyzer::paletteChange() {

  // The bars are drawn again with the new palette, without moving them, so the analyzer keeps showing them while paused.
  DrawCanvas();

}

void BoomAnalyzer::transform(Scope &s) {

  fht_->spectrum(s.data());
  fht_->scale(s.data(), 1.0F / 50);

  s.resize(scope_.size() <= static_cast<quint64>(kMaxBandCount) / 2 ? kMaxBandCount / 2 : scope_.size());

}

void BoomAnalyzer::analyze(QPainter &p, const Scope &scope, const bool new_frame) {

  if (!new_frame || engine_->state() == EngineBase::State::Paused) {
    p.drawPixmap(0, 0, canvas_);
    return;
  }

  interpolate(scope, scope_);
  UpdateHeights();

  DrawCanvas();
  p.drawPixmap(0, 0, canvas_);

}

// The height of a bar for a value of the spectrum.
double BoomAnalyzer::BarHeight(const float value) const {

  const uint max_height = static_cast<uint>(height() - 1);
  return std::min(log10(value * 256.0) * F_, static_cast<double>(max_height));

}

// Moves the bars and peaks to the heights of the spectrum, which is interpolated to the bands, the bars fall slowly and the peaks fall faster and faster.
void BoomAnalyzer::UpdateHeights() {

  for (size_t i = 0; i < static_cast<size_t>(bands_); ++i) {
    const double h = BarHeight(scope_[i]);

    if (h > bar_height_[i]) {
      bar_height_[i] = h;
      // A new peak is kept at the top of the bar, and starts to fall slowly with the next frame.
      if (h > peak_height_[i]) {
        peak_height_[i] = h;
        peak_speed_[i] = 0.01;
        continue;
      }
    }
    else if (bar_height_[i] > 0.0) {
      bar_height_[i] = std::max(0.0, bar_height_[i] - K_barHeight_);
    }

    // The peak falls faster and faster, but not below the bar.
    if (peak_height_[i] > 0.0) {
      peak_height_[i] -= peak_speed_[i];
      peak_speed_[i] *= F_peakSpeed_;
      peak_height_[i] = std::max(0.0, std::max(bar_height_[i], peak_height_[i]));
    }
  }

}

// Draws the bars and peaks with their current heights on the canvas.
void BoomAnalyzer::DrawCanvas() {

  if (canvas_.isNull()) return;

  canvas_.fill(palette().color(QPalette::Window));
  QPainter canvas_painter(&canvas_);

  int x = 0;
  for (size_t i = 0; i < static_cast<size_t>(bands_); ++i, x += kColumnWidth + 1) {
    int y = height() - static_cast<int>(bar_height_[i]);
    canvas_painter.drawPixmap(QPointF(x + 1, y), barPixmap_, PixmapRect(barPixmap_, 0, y, -1, -1));
    if (bar_height_[i] > 0) {
      DrawPixelOutline(canvas_painter, x, y, kColumnWidth - 1, height() - y - 1, palette().color(QPalette::Active, QPalette::Highlight));
    }

    y = height() - static_cast<int>(peak_height_[i]);
    DrawPixelLine(canvas_painter, x, x + kColumnWidth - 1, y, palette().color(QPalette::Midlight));
  }

}
