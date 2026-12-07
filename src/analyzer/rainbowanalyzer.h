/*
   Strawberry Music Player
   This file was part of Clementine.
   Copyright 2011, Tyler Rhodes <tyler.s.rhodes@gmail.com>
   Copyright 2011-2012, 2014, David Sansome <me@davidsansome.com>
   Copyright 2011, 2014, John Maguire <john.maguire@gmail.com>
   Copyright 2014, Alibek Omarov <a1ba.omarov@gmail.com>
   Copyright 2014, Krzysztof Sobiecki <sobkas@gmail.com>
   Copyright 2014-2015, Mark Furneaux <mark@furneaux.ca>
   Copyright 2015, Arun Narayanankutty <n.arun.lifescience@gmail.com>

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

#ifndef RAINBOWANALYZER_H
#define RAINBOWANALYZER_H

#include "analyzerbase.h"

#include <QObject>
#include <QWidget>
#include <QPixmap>
#include <QPainter>
#include <QPen>
#include <QBrush>
#include <QRect>
#include <QBasicTimer>

class QWidget;
class QTimerEvent;
class QResizeEvent;
class QShowEvent;
class QHideEvent;

class RainbowAnalyzer : public AnalyzerBase {
  Q_OBJECT

 public:
  enum class RainbowType : int {
    Nyancat = 0,
    Dash = 1,
  };

  explicit RainbowAnalyzer(const RainbowType rbtype, QWidget *parent);

 protected:
  void transform(Scope &s) override;
  void analyze(QPainter &p, const Scope &s, const bool new_frame) override;

  void showEvent(QShowEvent *e) override;
  void hideEvent(QHideEvent *e) override;
  void timerEvent(QTimerEvent *e) override;
  void resizeEvent(QResizeEvent *e) override;

 private:
  static const int kRainbowBands = 6;
  static const int kHistorySize = 128;
  RainbowType rainbowtype_;
  static const int kHeight[];
  static const int kWidth[];
  static const int kFrameCount[];
  static const int kSleepingHeight[];

  // The index into the arrays with the sizes and pictures for the type.
  static int Index(const RainbowType _rainbowtype) { return static_cast<int>(_rainbowtype); }

  inline QRect SourceRect(const RainbowType _rainbowtype) const {
    return QRect(0, kHeight[Index(_rainbowtype)] * frame_, kWidth[Index(_rainbowtype)], kHeight[Index(_rainbowtype)]);
  }

  inline QRect SleepingSourceRect(const RainbowType _rainbowtype) const {
    return QRect(0, kHeight[Index(_rainbowtype)] * kFrameCount[Index(_rainbowtype)], kWidth[Index(_rainbowtype)], kSleepingHeight[Index(_rainbowtype)]);
  }

  inline QRect DestRect(const RainbowType _rainbowtype) const {
    return QRect(width() - kWidth[Index(_rainbowtype)], (height() - kHeight[Index(_rainbowtype)]) / 2, kWidth[Index(_rainbowtype)], kHeight[Index(_rainbowtype)]);
  }

  inline QRect SleepingDestRect(const RainbowType _rainbowtype) const {
    return QRect(width() - kWidth[Index(_rainbowtype)], (height() - kSleepingHeight[Index(_rainbowtype)]) / 2, kWidth[Index(_rainbowtype)], kSleepingHeight[Index(_rainbowtype)]);
  }

 private:
  // "constants" that get initialized in the constructor
  float band_scale_[kRainbowBands]{};
  QPen colors_[kRainbowBands];

  // Rainbow Nyancat & Dash
  QPixmap cat_dash_[2];

  // For the cat or dash animation, only running while the analyzer is shown.
  QBasicTimer frame_timer_;
  int frame_;

  // The y positions of each point on the rainbow.
  float history_[kHistorySize * kRainbowBands]{};

  // A cache of the last frame's rainbow,
  // so it can be used in the next frame.
  QPixmap buffer_[2];
  int current_buffer_;

  // Geometry information that's updated on resize:
  // The width of the widget minus the space for the cat
  int available_rainbow_width_;

  // X spacing between each point in the polyline.
  int px_per_frame_;

  // Amount the buffer_ is shifted to the left (off the edge of the widget)
  // to make the rainbow extend from 0 to available_rainbow_width_.
  int x_offset_;

  QBrush background_brush_;
};

class NyanCatAnalyzer : public RainbowAnalyzer {
  Q_OBJECT

 public:
  Q_INVOKABLE explicit NyanCatAnalyzer(QWidget *parent);

  static const char *kName;
};

class RainbowDashAnalyzer : public RainbowAnalyzer {
  Q_OBJECT

 public:
  Q_INVOKABLE explicit RainbowDashAnalyzer(QWidget *parent);

  static const char *kName;
};

#endif  // RAINBOWANALYZER_H
