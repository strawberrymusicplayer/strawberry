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

#ifndef RAINBOWBASEANALYZER_H
#define RAINBOWBASEANALYZER_H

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

class RainbowBaseAnalyzer : public AnalyzerBase {
  Q_OBJECT

 public:
  explicit RainbowBaseAnalyzer(QWidget *parent);

 protected:
  virtual const QPixmap &pixmap() const = 0;
  virtual int picture_width() const = 0;
  virtual int picture_height() const = 0;
  virtual int sleeping_height() const = 0;
  virtual int frame_count() const = 0;
  virtual int rainbow_height() const = 0;
  virtual int rainbow_overlap() const = 0;

  void transform(Scope &s) override;
  void analyze(QPainter &p, const Scope &s, const bool new_frame) override;

  int IdleFrames(const EngineBase::State state) const override;
  void StartTimers() override;
  void StopTimers() override;
  void timerEvent(QTimerEvent *e) override;
  void resizeEvent(QResizeEvent *e) override;

 private:
  static const int kRainbowBands = 6;
  static const int kHistorySize = 128;

  inline QRect SourceRect() const {
    return QRect(0, picture_height() * frame_, picture_width(), picture_height());
  }

  inline QRect SleepingSourceRect() const {
    return QRect(0, picture_height() * frame_count(), picture_width(), sleeping_height());
  }

  inline QRect DestRect() const {
    return QRect(width() - picture_width(), (height() - picture_height()) / 2, picture_width(), picture_height());
  }

  inline QRect SleepingDestRect() const {
    return QRect(width() - picture_width(), (height() - sleeping_height()) / 2, picture_width(), sleeping_height());
  }

 private:
  float band_scale_[kRainbowBands]{};
  QPen colors_[kRainbowBands];

  QBasicTimer frame_timer_;
  int frame_;

  float history_[kHistorySize * kRainbowBands]{};

  QPixmap buffer_[2];
  int current_buffer_;

  int available_rainbow_width_;

  int px_per_frame_;

  int x_offset_;

  QBrush background_brush_;
};

#endif  // RAINBOWBASEANALYZER_H
