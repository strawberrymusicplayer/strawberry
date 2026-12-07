/*
   Strawberry Music Player
   This file was part of Amarok.
   Copyright 2003-2004, Max Howell <max.howell@methylblue.com>
   Copyright 2009-2012, David Sansome <me@davidsansome.com>
   Copyright 2010, 2012, 2014, John Maguire <john.maguire@gmail.com>
   Copyright 2017, Santiago Gil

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

#include "config.h"

#include "analyzerbase.h"

#include <cstdint>
#include <cmath>
#include <algorithm>

#include <QWidget>
#include <QList>
#include <QPainter>
#include <QColor>
#include <QPalette>
#include <QBasicTimer>
#include <QShowEvent>
#include <QHideEvent>
#include <QTimerEvent>
#include <QEvent>
#include <QResizeEvent>
#include <QPixmap>
#include <QRectF>
#include <QSize>

#include "engine/enginebase.h"

// INSTRUCTIONS Base2D
// 1. do anything that depends on height() in init(), Base2D will call it before you are shown
// 2. otherwise you can use the constructor to initialize things
// 3. reimplement analyze(), and paint to canvas(), Base2D will update the widget when you return control to it
// 4. if you want to manipulate the scope, reimplement transform()
// 5. for convenience <vector> <qpixmap.h> <qwdiget.h> are pre-included
//
// TODO:
// Make an INSTRUCTIONS file
// can't mod scope in analyze you have to use transform for 2D use setErasePixmap Qt function insetead of m_background

AnalyzerBase::AnalyzerBase(QWidget *parent, const uint scope_size)
    : QWidget(parent),
      fht_(new FHT(scope_size)),
      engine_(nullptr),
      lastscope_(512),
      paused_scope_(lastscope_),
      new_frame_(false),
      is_playing_(false),
      timeout_(40),
      pixmap_device_pixel_ratio_(0.0) {

  setAttribute(Qt::WA_OpaquePaintEvent, true);

}

AnalyzerBase::~AnalyzerBase() {
  delete fht_;
}

void AnalyzerBase::showEvent(QShowEvent *e) {
  Q_UNUSED(e)
  timer_.start(timeout(), this);
}

void AnalyzerBase::hideEvent(QHideEvent *e) {
  Q_UNUSED(e)
  timer_.stop();
}

void AnalyzerBase::ChangeTimeout(const int timeout) {

  timeout_ = timeout;
  if (timer_.isActive()) {
    timer_.stop();
    timer_.start(timeout_, this);
  }

}

void AnalyzerBase::transform(Scope &scope) {

  QList<float> aux(fht_->size());
  if (static_cast<quint64>(aux.size()) >= scope.size()) {
    std::copy(scope.begin(), scope.end(), aux.begin());
  }
  else {
    std::copy(scope.begin(), scope.begin() + aux.size(), aux.begin());
  }

  fht_->logSpectrum(scope.data(), aux.data());
  fht_->scale(scope.data(), 1.0F / 20);

  scope.resize(static_cast<size_t>(fht_->size() / 2));  // second half of values are rubbish

}

void AnalyzerBase::paintEvent(QPaintEvent *e) {

  if (devicePixelRatioF() != pixmap_device_pixel_ratio_) {
    pixmap_device_pixel_ratio_ = devicePixelRatioF();
    QResizeEvent resize_event(size(), size());
    resizeEvent(&resize_event);
  }

  QPainter p(this);
  p.fillRect(e->rect(), palette().color(QPalette::Window));

  if (!engine_) return;

  switch (engine_->state()) {
    case EngineBase::State::Playing:{
      const EngineBase::Scope &thescope = engine_->scope(timeout_);
      size_t i = 0;

      // convert to mono here - our built in analyzers need mono, but the engines provide interleaved pcm
      // Clamp to the samples actually available so a short scope buffer can't be read past its end.
      const size_t scope_frames = thescope.size() / 2;
      for (uint x = 0; static_cast<int>(x) < fht_->size() && x < scope_frames; ++x) {
        lastscope_[x] = static_cast<float>(thescope[i] + thescope[i + 1]) / (2 * (1U << 15U));
        i += 2;
      }

      is_playing_ = true;
      transform(lastscope_);
      analyze(p, lastscope_, new_frame_);

      // The scope can be resized by transform(), like to the bands shown by the analyzer, so it's kept as it was analyzed, before it's resized back for the next samples.
      // Otherwise the analyzer would be given the samples together with the bands while paused, and show the bands squeezed together.
      paused_scope_ = lastscope_;
      lastscope_.resize(static_cast<size_t>(fht_->size()));

      break;
    }
    case EngineBase::State::Paused:
      is_playing_ = false;
      analyze(p, paused_scope_, new_frame_);
      break;

    default:
      is_playing_ = false;
      demo(p);
  }

  new_frame_ = false;

}

int AnalyzerBase::resizeExponent(int exp) {

  if (exp < 3) {
    exp = 3;
  }
  else if (exp > 9) {
    exp = 9;
  }

  if (exp != fht_->sizeExp()) {
    delete fht_;
    fht_ = nullptr;
    fht_ = new FHT(static_cast<uint>(exp));
  }
  return exp;

}

int AnalyzerBase::resizeForBands(const int bands) {

  int exp = 0;
  if (bands <= 8) {
    exp = 4;
  }
  else if (bands <= 16) {
    exp = 5;
  }
  else if (bands <= 32) {
    exp = 6;
  }
  else if (bands <= 64) {
    exp = 7;
  }
  else if (bands <= 128) {
    exp = 8;
  }
  else {
    exp = 9;
  }

  resizeExponent(exp);
  return fht_->size() / 2;

}

void AnalyzerBase::demo(QPainter &p) {

  static int t = 201;  // FIXME make static to namespace perhaps

  if (t > 999) {
    t = 1;  // 0 = wasted calculations
  }
  if (t < 201) {
    Scope s(32);

    const double dt = static_cast<double>(t) / 200;
    for (uint i = 0; i < s.size(); ++i) {
      s[i] = static_cast<float>(dt * (sin(M_PI + (i * M_PI) / static_cast<double>(s.size())) + 1.0));
    }

    analyze(p, s, new_frame_);
  }
  else {
    analyze(p, Scope(32, 0), new_frame_);
  }

  ++t;

}

void AnalyzerBase::interpolate(const Scope &in_scope, Scope &out_scope) {

  double pos = 0.0;
  const double step = static_cast<double>(in_scope.size()) / static_cast<double>(out_scope.size());

  for (uint i = 0; i < out_scope.size(); ++i, pos += step) {
    const double error = pos - std::floor(pos);
    const uint64_t offset = static_cast<uint64_t>(pos);

    uint64_t indexLeft = offset + 0;

    if (indexLeft >= in_scope.size()) {
      indexLeft = in_scope.size() - 1;
    }

    uint64_t indexRight = offset + 1;

    if (indexRight >= in_scope.size()) {
      indexRight = in_scope.size() - 1;
    }

    out_scope[i] = in_scope[indexLeft] * (1.0F - static_cast<float>(error)) + in_scope[indexRight] * static_cast<float>(error);
  }

}

void AnalyzerBase::initSin(Scope &v, const uint size) {

  double step = (M_PI * 2) / size;
  double radian = 0;

  for (uint i = 0; i < size; i++) {
    v.push_back(static_cast<float>(sin(radian)));
    radian += step;
  }

}

QPixmap AnalyzerBase::CreatePixmap(const QSize &size) {

  const qreal device_pixel_ratio = devicePixelRatioF();
  pixmap_device_pixel_ratio_ = device_pixel_ratio;

  QPixmap pixmap(size * device_pixel_ratio);
  pixmap.setDevicePixelRatio(device_pixel_ratio);

  return pixmap;

}

QRectF AnalyzerBase::PixmapRect(const QPixmap &pixmap, const qreal source_x, const qreal source_y, const qreal source_width, const qreal source_height) {

  const qreal device_pixel_ratio = pixmap.devicePixelRatio();

  return QRectF(source_x * device_pixel_ratio, source_y * device_pixel_ratio, source_width > 0 ? source_width * device_pixel_ratio : source_width, source_height > 0 ? source_height * device_pixel_ratio : source_height);

}

void AnalyzerBase::DrawPixelOutline(QPainter &p, const int x, const int y, const int outline_width, const int outline_height, const QColor &color) {

  p.fillRect(x, y, outline_width + 1, 1, color);
  p.fillRect(x, y + outline_height, outline_width + 1, 1, color);
  p.fillRect(x, y, 1, outline_height + 1, color);
  p.fillRect(x + outline_width, y, 1, outline_height + 1, color);

}

void AnalyzerBase::DrawPixelLine(QPainter &p, const int x1, const int x2, const int y, const QColor &color) {

  p.fillRect(qMin(x1, x2), y, qAbs(x2 - x1) + 1, 1, color);

}

void AnalyzerBase::changeEvent(QEvent *e) {

  if (e->type() == QEvent::PaletteChange) {
    paletteChange();
    update();
  }

  QWidget::changeEvent(e);

}

void AnalyzerBase::timerEvent(QTimerEvent *e) {

  QWidget::timerEvent(e);
  if (e->timerId() != timer_.timerId()) {
    return;
  }

  new_frame_ = true;
  update();

}
