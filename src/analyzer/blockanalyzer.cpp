/*
   Strawberry Music Player
   This file was part of Amarok.
   Copyright 2003-2005, Max Howell <max.howell@methylblue.com>
   Copyright 2005, Mark Kretschmann <markey@web.de>
   Copyright 2009-2010, David Sansome <davidsansome@gmail.com>
   Copyright 2010, 2014, John Maguire <john.maguire@gmail.com>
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

#include "blockanalyzer.h"

#include <cstdlib>
#include <algorithm>
#include <cmath>

#include <QWidget>
#include <QPixmap>
#include <QPainter>
#include <QRectF>
#include <QPalette>
#include <QColor>

#include "analyzerbase.h"
#include "fht.h"

namespace {
constexpr int kHeight = 2;
constexpr int kWidth = 4;
constexpr int kMinRows = 3;       // arbitrary
constexpr int kMinColumns = 32;   // arbitrary
constexpr int kMaxColumns = 256;  // must be 2**n
constexpr int kFadeSize = 90;
}  // namespace

const char *BlockAnalyzer::kName = QT_TRANSLATE_NOOP("AnalyzerContainer", "Block analyzer");

BlockAnalyzer::BlockAnalyzer(QWidget *parent)
    : AnalyzerBase(parent, 9),
      columns_(0),
      rows_(0),
      column_width_(kWidth),
      y_(0),
      barpixmap_(1, 1),
      topbarpixmap_(kWidth, kHeight),
      scope_(kMinColumns),
      store_(1 << 8, 0),
      fade_bars_(kFadeSize),
      fade_pos_(1 << 8, 50),
      fade_intensity_(1 << 8, 32),
      step_(0) {

  setMinimumSize(kMinColumns * (kWidth + 1) - 1, kMinRows * (kHeight + 1) - 1);  // -1 is padding, no drawing takes place there
  BlockAnalyzer::SetScaling(false);

  // mxcl says null pixmaps cause crashes, so let's play it safe
  std::fill(fade_bars_.begin(), fade_bars_.end(), QPixmap(1, 1));

}

// The columns are wider when the analyzer is wider than the maximum number of columns, so it only has a maximum width without scaling.
void BlockAnalyzer::SetScaling(const bool scaling) {
  setMaximumWidth(scaling ? QWIDGETSIZE_MAX : kMaxColumns * (kWidth + 1) - 1);
}

void BlockAnalyzer::resizeEvent(QResizeEvent *e) {

  QWidget::resizeEvent(e);

  background_ = CreatePixmap(size());
  canvas_ = CreatePixmap(size());

  const int oldRows = rows_;
  const int old_column_width = column_width_;
  const int old_y = y_;

  column_width_ = ScaledColumnWidth(width(), kWidth, kMaxColumns);

  // all is explained in analyze()..
  // +1 to counter -1 in maxSizes, trust me we need this!
  columns_ = std::min(static_cast<int>(static_cast<double>(width() + 1) / (column_width_ + 1)) + 1, kMaxColumns);
  rows_ = static_cast<int>(static_cast<double>(height() + 1) / (kHeight + 1));

  // this is the y-offset for drawing from the top of the widget
  y_ = (height() - (rows_ * (kHeight + 1)) + 2) / 2;

  scope_.resize(static_cast<size_t>(columns_));

  // The rows of the pixmaps are at the same position as in the widget, so they are rounded to the same device pixels as the background on screens with fractional scaling.
  if (rows_ != oldRows || y_ != old_y || column_width_ != old_column_width || barpixmap_.devicePixelRatio() != canvas_.devicePixelRatio()) {
    const int pixmap_height = y_ + (rows_ * (kHeight + 1));
    barpixmap_ = CreatePixmap(column_width_, pixmap_height);
    topbarpixmap_ = CreatePixmap(column_width_, kHeight);

    std::fill(fade_bars_.begin(), fade_bars_.end(), CreatePixmap(column_width_, pixmap_height));

    yscale_.resize(rows_ + 1);

    const int PRE = 1, PRO = 1;  // PRE and PRO allow us to restrict the range somewhat

    for (int z = 0; z < rows_; ++z) {
      yscale_[z] = 1 - (log10(PRE + z) / log10(PRE + rows_ + PRO));
    }

    yscale_[rows_] = 0;

    determineStep();
    paletteChange();
  }

  drawBackground();

  // The new canvas isn't initialized, and it's drawn when the analyzer is painted before the next frame, like right after the resize, so it shows the background until then.
  if (!canvas_.isNull()) {
    QPainter canvas_painter(&canvas_);
    canvas_painter.drawPixmap(0, 0, background_);
  }

}

void BlockAnalyzer::determineStep() {

  // falltime is dependent on rowcount due to our digital resolution (ie we have boxes/blocks of pixels)
  // I calculated the value 30 based on some trial and error

  // the fall time of 30 is too slow on framerates above 50fps
  const double fallTime = static_cast<double>(timeout() < 20 ? 20 * rows_ : 30 * rows_);

  step_ = static_cast<double>(rows_ * timeout()) / fallTime;

}

void BlockAnalyzer::framerateChanged() {
  determineStep();
}

// The bars fall to the last spectrum while paused, and a fade bar can start to fade until the bars have fallen.
int BlockAnalyzer::IdleFrames(const EngineBase::State state) const {

  if (state != EngineBase::State::Paused) return -1;
  if (rows_ <= 0) return 1;

  return static_cast<int>(std::ceil(rows_ / step_) + std::ceil(kFadeSize / FrameStep())) + 2;

}

void BlockAnalyzer::transform(Scope &s) {

  for (uint x = 0; x < s.size(); ++x) s[x] *= 2;

  fht_->spectrum(s.data());
  fht_->scale(s.data(), 1.0F / 20);

  // the second half is pretty dull, so only show it if the user has a large analyzer by setting to scope_.size() if large we prevent interpolation of large analyzers, this is good!
  // Scaled columns show the whole spectrum, with the highest value of those which share a column.
  if (column_width_ > kWidth) {
    s.resize(kMaxColumns);
  }
  else {
    s.resize(scope_.size() <= kMaxColumns / 2 ? kMaxColumns / 2 : scope_.size());
  }

}

void BlockAnalyzer::analyze(QPainter &p, const Scope &s, const bool new_frame) {

  // y = 2 3 2 1 0 2
  //     . . . . # .
  //     . . . # # .
  //     # . # # # #
  //     # # # # # #
  //
  // visual aid for how this analyzer works.
  // y represents the number of blanks
  // y starts from the top and increases in units of blocks

  // yscale_ looks similar to: { 0.7, 0.5, 0.25, 0.15, 0.1, 0 }
  // if it contains 6 elements there are 5 rows in the analyzer

  if (!new_frame) {
    p.drawPixmap(0, 0, canvas_);
    return;
  }

  QPainter canvas_painter(&canvas_);

  interpolate(s, scope_);

  const double fade_step = FrameStep();

  // Paint the background
  canvas_painter.drawPixmap(0, 0, background_);

  for (qint64 x = 0, y = 0; x < static_cast<qint64>(scope_.size()); ++x) {
    // determine y
    // Cap at rows_: a negative or NaN scope value would otherwise walk past the yscale_ sentinel and read out of bounds.
    for (y = 0; y < rows_ && scope_[static_cast<quint64>(x)] < yscale_.at(y); ++y);

    // This is opposite to what you'd think, higher than y means the bar is lower than y (physically)
    // The bar falls slowly, but not below the spectrum.
    if (static_cast<double>(y) > store_.at(x)) {
      store_[x] = std::min(store_.at(x) + step_, static_cast<double>(y));
      y = static_cast<int>(store_.value(x));
    }
    else {
      store_[x] = static_cast<double>(y);
    }

    // If y is lower than fade_pos_, then the bar has exceeded the height of the fadeout
    // if the fadeout is quite faded now, then display the new one
    if (y <= fade_pos_.at(x) /*|| fade_intensity_[x] < kFadeSize / 3*/) {
      fade_pos_[x] = static_cast<int>(y);
      fade_intensity_[x] = kFadeSize;
    }

    if (fade_intensity_.at(x) > 0) {
      fade_intensity_[x] = std::max(0.0, fade_intensity_.at(x) - fade_step);
      const int offset = static_cast<int>(fade_intensity_.at(x));
      const int y2 = y_ + (fade_pos_.value(x) * (kHeight + 1));
      DrawColumn(canvas_painter, fade_bars_[offset], static_cast<int>(x), y2);
    }

    if (fade_intensity_.at(x) <= 0) fade_pos_[x] = rows_;

    // REMEMBER: y is a number from 0 to rows_, 0 means all blocks are glowing, rows_ means none are
    DrawColumn(canvas_painter, *bar(), static_cast<int>(x), y_ + (static_cast<int>(y) * (kHeight + 1)));
  }

  // Only the columns which fit in the widget are drawn, store_ has room for the maximum number of columns.
  for (int x = 0; x < columns_; ++x) {
    canvas_painter.drawPixmap(QRectF(x * (column_width_ + 1), y_ + (static_cast<int>(store_[x]) * (kHeight + 1)), column_width_, kHeight), topbarpixmap_, QRectF(topbarpixmap_.rect()));
  }

  p.drawPixmap(0, 0, canvas_);

}

// Draws a pixmap in a column, from y to the last row.
// The width of the pixmap is rounded to whole device pixels, so it's stretched to the same width as the background of the column, otherwise it could cover the space between the columns on screens with fractional scaling.
// It starts at a whole device pixel, so the rows are not moved.
void BlockAnalyzer::DrawColumn(QPainter &p, const QPixmap &pixmap, const int column, const int y) const {

  const qreal device_pixel_ratio = pixmap.devicePixelRatio();
  const int device_y = qRound(y * device_pixel_ratio);
  const int device_height = pixmap.height() - device_y;
  if (device_height <= 0) return;

  p.drawPixmap(QRectF(column * (column_width_ + 1), device_y / device_pixel_ratio, column_width_, device_height / device_pixel_ratio), pixmap, QRectF(0, device_y, pixmap.width(), device_height));

}

static inline void adjustToLimits(const int b, int &f, int &amount) {

  // with a range of 0-255 and maximum adjustment of amount, maximise the difference between f and b

  if (b < f) {
    if (b > 255 - f) {
      amount -= f;
      f = 0;
    }
    else {
      amount -= (255 - f);
      f = 255;
    }
  }
  else {
    if (f > 255 - b) {
      amount -= f;
      f = 0;
    }
    else {
      amount -= (255 - f);
      f = 255;
    }
  }

}

/**
 * Clever contrast function
 *
 * It will try to adjust the foreground color such that it contrasts well with
 * the background
 * It won't modify the hue of fg unless absolutely necessary
 * @return the adjusted form of fg
 */
QColor BlockAnalyzer::EnsureContrast(const QColor &bg, const QColor &fg, int amount) {

  class OutputOnExit {
   public:
    explicit OutputOnExit(const QColor &color) : c(color) {}
    ~OutputOnExit() {
      int h = 0, s = 0, v = 0;
      c.getHsv(&h, &s, &v);
    }

   private:
    const QColor &c;

    Q_DISABLE_COPY(OutputOnExit)
  };

  OutputOnExit allocateOnTheStack(fg);

  int bh = 0, bs = 0, bv = 0;
  int fh = 0, fs = 0, fv = 0;

  bg.getHsv(&bh, &bs, &bv);
  fg.getHsv(&fh, &fs, &fv);

  int dv = abs(bv - fv);

  // value is the best measure of contrast
  // if there is enough difference in value already, return fg unchanged
  if (dv > amount) return fg;

  int ds = abs(bs - fs);

  // saturation is good enough too. But not as good. TODO adapt this a little
  if (ds > amount) return fg;

  int dh = abs(bh - fh);

  if (dh > 120) {
    // a third of the colour wheel automatically guarantees contrast
    // but only if the values are high enough and saturations significant enough
    // to allow the colours to be visible and not be shades of grey or black

    // check the saturation for the two colours is sufficient that hue alone can
    // provide sufficient contrast
    if (ds > amount / 2 && (bs > 125 && fs > 125)) {
      return fg;
    }
    if (dv > amount / 2 && (bv > 125 && fv > 125)) {
      return fg;
    }
  }

  if (fs < 50 && ds < 40) {
    // low saturation on a low saturation is sad
    const int tmp = 50 - fs;
    fs = 50;
    if (amount > tmp) {
      amount -= tmp;
    }
    else {
      amount = 0;
    }
  }

  // test that there is available value to honor our contrast requirement
  if (255 - dv < amount) {
    // we have to modify the value and saturation of fg
    // adjustToLimits( bv, fv, amount );
    // see if we need to adjust the saturation
    if (amount > 0) adjustToLimits(bs, fs, amount);

    // see if we need to adjust the hue
    // QColor::fromHsv() returns an invalid color, which is black, for a hue of 360 or more, so the hue is wrapped around.
    if (amount > 0) {
      fh = (fh + amount) % 360;
    }

    return QColor::fromHsv(fh, fs, fv);
  }

  if (fv > bv && bv > amount) {
    return QColor::fromHsv(fh, fs, bv - amount);
  }

  if (fv < bv && fv > amount) {
    return QColor::fromHsv(fh, fs, fv - amount);
  }

  if (fv > bv && (255 - fv > amount)) {
    return QColor::fromHsv(fh, fs, fv + amount);
  }

  if (fv < bv && (255 - bv > amount)) {
    return QColor::fromHsv(fh, fs, bv + amount);
  }

  return Qt::blue;

}

// The color the fade bars fade to, a darker color with the hue opposite of the window color.
QColor BlockAnalyzer::FadeBarColor(const QColor &window_color) {

  int h = 0, s = 0, v = 0;
  window_color.darker(150).getHsv(&h, &s, &v);

  // QColor::fromHsv() returns an invalid color, which is black, for a hue of 360 or more, so the hue is wrapped around.
  // A color without a hue, like gray, has the hue -1 and no saturation, so it stays gray.
  return QColor::fromHsv((h + 120) % 360, s, v);

}

void BlockAnalyzer::paletteChange() {

  // The pixmaps are kept when the window is activated or deactivated, so the colors of the active window are used.
  const QColor bg = palette().color(QPalette::Active, QPalette::Window);
  const QColor fg = EnsureContrast(bg, palette().color(QPalette::Active, QPalette::Highlight));

  topbarpixmap_.fill(fg);

  const double dr = 15 * static_cast<double>(bg.red() - fg.red()) / (rows_ * 16);
  const double dg = 15 * static_cast<double>(bg.green() - fg.green()) / (rows_ * 16);
  const double db = 15 * static_cast<double>(bg.blue() - fg.blue()) / (rows_ * 16);
  const int r = fg.red(), g = fg.green(), b = fg.blue();

  bar()->fill(bg);

  QPainter p(bar());
  for (int y = 0; y < rows_; ++y) {
    // graduate the fg color
    p.fillRect(0, y_ + (y * (kHeight + 1)), column_width_, kHeight, QColor(r + static_cast<int>(dr * y), g + static_cast<int>(dg * y), b + static_cast<int>(db * y)));
  }

  {
    const QColor bg2 = palette().color(QPalette::Active, QPalette::Window).darker(112);

    const QColor fg2 = FadeBarColor(palette().color(QPalette::Active, QPalette::Window));

    const double dr2 = fg2.red() - bg2.red();
    const double dg2 = fg2.green() - bg2.green();
    const double db2 = fg2.blue() - bg2.blue();
    const int r2 = bg2.red(), g2 = bg2.green(), b2 = bg2.blue();

    // Precalculate all fade-bar pixmaps
    for (int y = 0; y < kFadeSize; ++y) {
      fade_bars_[y].fill(palette().color(QPalette::Active, QPalette::Window));
      QPainter f(&fade_bars_[y]);
      for (int z = 0; z < rows_; ++z) {
        const double Y = 1.0 - (log10(kFadeSize - y) / log10(kFadeSize));
        f.fillRect(0, y_ + (z * (kHeight + 1)), column_width_, kHeight, QColor(r2 + static_cast<int>(dr2 * Y), g2 + static_cast<int>(dg2 * Y), b2 + static_cast<int>(db2 * Y)));
      }
    }
  }

  drawBackground();

}

// The background is kept when the window is activated or deactivated, so the color of the active window is used, like for the bars.
void BlockAnalyzer::drawBackground() {

  if (background_.isNull()) {
    return;
  }

  const QColor bg = palette().color(QPalette::Active, QPalette::Window);
  const QColor bgdark = bg.darker(112);

  background_.fill(bg);

  QPainter p(&background_);

  if (!p.paintEngine()) return;

  for (int x = 0; x < columns_; ++x) {
    for (int y = 0; y < rows_; ++y) {
      p.fillRect(x * (column_width_ + 1), y * (kHeight + 1) + y_, column_width_, kHeight, bgdark);
    }
  }

}
