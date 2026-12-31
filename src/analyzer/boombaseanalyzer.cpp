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

#include "boombaseanalyzer.h"

#include <cmath>
#include <algorithm>

#include <QWidget>
#include <QPixmap>
#include <QPainter>
#include <QRectF>
#include <QPalette>
#include <QColor>

#include "engine/enginebase.h"
#include "fht.h"
#include "analyzerbase.h"

const int BoomBaseAnalyzer::kColumnWidth = 4;
const int BoomBaseAnalyzer::kMaxBandCount = 256;
const int BoomBaseAnalyzer::kMinBandCount = 32;
const double BoomBaseAnalyzer::kBarFallSpeed = 1.271;
const double BoomBaseAnalyzer::kPeakAcceleration = 1.103;

BoomBaseAnalyzer::BoomBaseAnalyzer(QWidget *parent)
    : AnalyzerBase(parent, 9),
      bands_(0),
      column_width_(kColumnWidth),
      scope_(kMinBandCount),
      F_(1.0),
      bar_height_(kMaxBandCount, 0),
      peak_height_(kMaxBandCount, 0),
      peak_speed_(kMaxBandCount, 0.01),
      barPixmap_(kColumnWidth, 50) {

  setMinimumWidth(kMinBandCount * (kColumnWidth + 1) - 1);
  BoomBaseAnalyzer::SetScaling(false);

}

// The columns are wider when the analyzer is wider than the maximum number of columns, so it only has a maximum width without scaling.
void BoomBaseAnalyzer::SetScaling(const bool scaling) {
  setMaximumWidth(scaling ? QWIDGETSIZE_MAX : kMaxBandCount * (kColumnWidth + 1) - 1);
}

void BoomBaseAnalyzer::resizeEvent(QResizeEvent *e) {

  QWidget::resizeEvent(e);

  const int HEIGHT = height() - 2;
  const double h = 1.2 / HEIGHT;

  column_width_ = ScaledColumnWidth(width(), kColumnWidth, kMaxBandCount);
  bands_ = std::min(static_cast<int>(static_cast<double>(width() + 1) / (column_width_ + 1)) + 1, kMaxBandCount);
  scope_.resize(static_cast<size_t>(bands_));

  F_ = static_cast<double>(HEIGHT) / (log10(256) * 1.1 /*<- max. amplitude*/);

  // The bars are filled down to the outline in the last row.
  const int bar_pixmap_height = height() - 1;
  barPixmap_ = CreatePixmap(column_width_ - 2, bar_pixmap_height);
  canvas_ = CreatePixmap(size());
  canvas_.fill(palette().color(QPalette::Window));

  QPainter p(&barPixmap_);
  for (int y = 0; y < bar_pixmap_height; ++y) {
    const double F = static_cast<double>(y) * h;

    // A rectangle covers the row exactly, a line with a pen is centered on the edge of the row on high DPI screens, so it covers half of two rows.
    p.fillRect(0, y, column_width_ - 2, 1, QColor(std::max(0, 255 - static_cast<int>(229.0 * F)), std::max(0, 255 - static_cast<int>(229.0 * F)), std::max(0, 255 - static_cast<int>(191.0 * F))));
  }
  p.end();

  // The bars and peaks can be too high when the analyzer gets lower.
  const double max_height = MaxBarHeight();
  for (size_t i = 0; i < bar_height_.size(); ++i) {
    bar_height_[i] = std::min(bar_height_[i], max_height);
    peak_height_[i] = std::min(peak_height_[i], max_height);
  }

  // The bars are drawn on the new canvas, so the analyzer keeps showing them while paused.
  DrawCanvas();

}

void BoomBaseAnalyzer::paletteChange() {

  // The bars are drawn again with the new palette, without moving them, so the analyzer keeps showing them while paused.
  DrawCanvas();

}

void BoomBaseAnalyzer::transform(Scope &s) {

  fht_->spectrum(s.data());
  fht_->scale(s.data(), 1.0F / 50);

  // Scaled columns show the whole spectrum, with the highest value of those which share a column.
  if (column_width_ > kColumnWidth) {
    s.resize(static_cast<size_t>(kMaxBandCount));
  }
  else {
    s.resize(scope_.size() <= static_cast<quint64>(kMaxBandCount) / 2 ? kMaxBandCount / 2 : scope_.size());
  }

}

void BoomBaseAnalyzer::analyze(QPainter &p, const Scope &scope, const bool new_frame) {

  if (!new_frame || engine_->state() == EngineBase::State::Paused) {
    p.drawPixmap(0, 0, canvas_);
    return;
  }

  interpolate(scope, scope_);
  UpdateHeights();

  DrawCanvas();
  p.drawPixmap(0, 0, canvas_);

}

// Moves the bars and peaks to the heights of the spectrum, which is interpolated to the bands, the bars fall slowly, but not below the spectrum, and the peaks fall faster and faster.
void BoomBaseAnalyzer::UpdateHeights() {

  const double frame_step = FrameStep();
  const double peak_acceleration = std::pow(kPeakAcceleration, frame_step);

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
      bar_height_[i] = std::max({ 0.0, h, bar_height_[i] - (kBarFallSpeed * frame_step) });
    }

    // The peak falls faster and faster, but not below the bar.
    if (peak_height_[i] > 0.0) {
      peak_height_[i] -= peak_speed_[i] * frame_step;
      peak_speed_[i] *= peak_acceleration;
      peak_height_[i] = std::max(0.0, std::max(bar_height_[i], peak_height_[i]));
    }
  }

}

// Draws a part of the bar inside of the outline, which is drawn on top of it.
// The width of the pixmap is rounded to whole device pixels, so it's stretched to end below the outline at both sides, otherwise there could be a gap between them on screens with fractional scaling.
void BoomBaseAnalyzer::DrawBar(QPainter &p, const QPixmap &bar_pixmap, const int x, const int y, const qreal source_y, const int bar_height) const {

  if (bar_height <= 0) return;

  p.drawPixmap(QRectF(x + 0.5, y, column_width_ - 1, bar_height), bar_pixmap, PixmapRect(bar_pixmap, 0, source_y, -1, bar_height));

}
