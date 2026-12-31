/*
   Strawberry Music Player
   This file was part of Clementine.
   Copyright 2004, Melchior FRANZ <mfranz@kde.org>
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

#include <algorithm>
#include <cmath>

#include <QtGlobal>
#include <QPainter>
#include <QColor>
#include <QImage>
#include <QPixmap>
#include <QPalette>
#include <QRgb>
#include <QRectF>
#include <QResizeEvent>

#include "engine/enginebase.h"

#include "sonogramanalyzer.h"

namespace {
constexpr float kMinValue = 0.005F;
constexpr float kMaxValue = 50.0F;
constexpr int kMinValueHue = 95;
}  // namespace

const char *SonogramAnalyzer::kName = QT_TRANSLATE_NOOP("AnalyzerContainer", "Sonogram analyzer");

SonogramAnalyzer::SonogramAnalyzer(QWidget *parent)
    : AnalyzerBase(parent, 9) {}

// The sonogram is kept, with the newest column at the right side, and scaled to the new height.
void SonogramAnalyzer::resizeEvent(QResizeEvent *e) {

  Q_UNUSED(e)

  const QPixmap previous_canvas = canvas_;

  if (!window_color_.isValid()) {
    window_color_ = palette().color(QPalette::Active, QPalette::Window);
  }

  canvas_ = CreatePixmap(size());
  canvas_.fill(window_color_);

  if (canvas_.isNull() || previous_canvas.isNull()) return;

  const qreal previous_width = previous_canvas.deviceIndependentSize().width();
  QPainter canvas_painter(&canvas_);
  canvas_painter.drawPixmap(QRectF(width() - previous_width, 0, previous_width, height()), previous_canvas, QRectF(previous_canvas.rect()));

}

// The sonogram is kept, only the color of the background is replaced, the colors of the levels don't depend on the palette.
// It's also kept when the window is activated or deactivated, so the color of the active window is used.
void SonogramAnalyzer::paletteChange() {

  const QColor previous_window_color = window_color_;
  window_color_ = palette().color(QPalette::Active, QPalette::Window);

  if (canvas_.isNull() || window_color_ == previous_window_color) return;

  const QRgb previous_rgb = previous_window_color.rgb();
  const QRgb rgb = window_color_.rgb();
  QImage image = canvas_.toImage().convertToFormat(QImage::Format_RGB32);
  for (int y = 0; y < image.height(); ++y) {
    QRgb *line = reinterpret_cast<QRgb*>(image.scanLine(y));
    std::replace(line, line + image.width(), previous_rgb, rgb);
  }
  canvas_ = QPixmap::fromImage(image);

}

// The color goes from green to red with the level in dB, over 40 dB, since the values are the power of the frequencies, which is far higher for loud sounds.
// The highest value is about 10 dB below a tone with the highest level.
QColor SonogramAnalyzer::LevelColor(const float value, const QColor &window_color) {

  if (!(value >= kMinValue)) return window_color;

  const float level = std::min(1.0F, std::log10(value / kMinValue) / std::log10(kMaxValue / kMinValue));

  return QColor::fromHsv(kMinValueHue - static_cast<int>(level * static_cast<float>(kMinValueHue)), 255, 255);

}

// The whole spectrum is shown from the bottom to the top, with the highest value of the frequencies which share a row, so a single tone is also shown.
void SonogramAnalyzer::analyze(QPainter &p, const Scope &s, const bool new_frame) {

  if (!new_frame || engine_->state() == EngineBase::State::Paused) {
    p.drawPixmap(0, 0, canvas_);
    return;
  }

  // The canvas is moved one pixel to the left, the pixmap has device pixels, so one pixel is the device pixel ratio.
  const qreal device_pixel_ratio = canvas_.devicePixelRatio();
  const int column_device_width = std::max(1, qRound(device_pixel_ratio));
  canvas_.scroll(-column_device_width, 0, canvas_.rect());

  // The new column is drawn in an image with a pixel for each row, which is scaled to the device pixels when it's drawn on the canvas.
  QImage column(1, height(), QImage::Format_RGB32);
  column.fill(window_color_);

  const size_t rows = static_cast<size_t>(std::max(0, height() - 1));

  for (size_t row = 0; row < rows; ++row) {
    const size_t first = row * s.size() / rows;
    const size_t last = std::max(first + 1, (row + 1) * s.size() / rows);
    const float value = *std::max_element(s.begin() + static_cast<Scope::difference_type>(first), s.begin() + static_cast<Scope::difference_type>(last));

    reinterpret_cast<QRgb*>(column.scanLine(height() - 1 - static_cast<int>(row)))[0] = LevelColor(value, window_color_).rgb();
  }

  QPainter canvas_painter(&canvas_);
  const qreal column_width = static_cast<qreal>(column_device_width) / device_pixel_ratio;
  canvas_painter.drawImage(QRectF(width() - column_width, 0, column_width, height()), column);
  canvas_painter.end();

  p.drawPixmap(0, 0, canvas_);

}

void SonogramAnalyzer::transform(Scope &scope) {

  fht_->power2(scope.data());
  fht_->scale(scope.data(), 1.0 / 256);
  scope.resize(static_cast<size_t>(fht_->size() / 2));

}

void SonogramAnalyzer::demo(QPainter &p) {
  analyze(p, Scope(static_cast<size_t>(fht_->size()), 0), new_frame_);
}

// The sonogram is moved out of the canvas when stopped, by at least one device pixel for each frame.
int SonogramAnalyzer::IdleFrames(const EngineBase::State state) const {
  return state == EngineBase::State::Paused ? 1 : canvas_.width();
}
