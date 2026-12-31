/*
   Strawberry Music Player
   This file was part of Amarok.
   Copyright 2003-2004, Max Howell <max.howell@methylblue.com>
   Copyright 2009-2012, David Sansome <me@davidsansome.com>
   Copyright 2010, 2012, 2014, John Maguire <john.maguire@gmail.com>
   Copyright 2017, Santiago Gil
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

#ifndef ANALYZERBASE_H
#define ANALYZERBASE_H

#include "config.h"

#ifdef __FreeBSD__
#  include <sys/types.h>
#endif

#include <vector>

#include <QWidget>
#include <QBasicTimer>
#include <QString>
#include <QPainter>
#include <QColor>
#include <QPixmap>
#include <QRectF>
#include <QSize>

#include "includes/shared_ptr.h"
#include "analyzer/fht.h"
#include "engine/enginebase.h"

class QHideEvent;
class QShowEvent;
class QPaintEvent;
class QTimerEvent;
class QEvent;

class AnalyzerBase : public QWidget {
  Q_OBJECT

 public:
  ~AnalyzerBase() override;

  int timeout() const { return timeout_; }

  void set_engine(SharedPtr<EngineBase> engine);

  void ChangeTimeout(const int timeout);

  virtual void framerateChanged() {}
  virtual void SetScaling(const bool scaling) { Q_UNUSED(scaling) }
  virtual void paletteChange() {}

 protected:
  using Scope = std::vector<float>;
  explicit AnalyzerBase(QWidget *parent, const uint scope_size = 7);

  bool event(QEvent *e) override;
  void hideEvent(QHideEvent *e) override;
  void showEvent(QShowEvent *e) override;
  void paintEvent(QPaintEvent *e) override;
  void timerEvent(QTimerEvent *e) override;
  void changeEvent(QEvent *e) override;

  virtual void transform(Scope &scope) = 0;
  virtual void analyze(QPainter &p, const Scope &s, const bool new_frame) = 0;
  virtual void demo(QPainter &p);
  virtual int IdleFrames(const EngineBase::State state) const;

  virtual void StartTimers();
  virtual void StopTimers();

  QPixmap CreatePixmap(const QSize &size);
  QPixmap CreatePixmap(const int pixmap_width, const int pixmap_height) { return CreatePixmap(QSize(pixmap_width, pixmap_height)); }

  static QRectF PixmapRect(const QPixmap &pixmap, const qreal source_x, const qreal source_y, const qreal source_width, const qreal source_height);

  static void DrawPixelOutline(QPainter &p, const int x, const int y, const int outline_width, const int outline_height, const QColor &color);
  static void DrawPixelLine(QPainter &p, const int x1, const int x2, const int y, const QColor &color);

  void interpolate(const Scope &in_scope, Scope &out_scope);

  double FrameStep() const;

  static int ScaledColumnWidth(const int analyzer_width, const int column_width, const int max_columns);

 protected:
  QBasicTimer timer_;
  FHT *fht_;
  SharedPtr<EngineBase> engine_;
  Scope lastscope_;
  Scope analyzed_scope_;

  bool new_frame_;
  bool is_playing_;
  int timeout_;

 private:
  void RestartTimers();
  bool IsIdle() const;

 private Q_SLOTS:
  void EngineStateChanged(const EngineBase::State state);

 private:
  double demo_position_;
  qreal pixmap_device_pixel_ratio_;
  bool shown_;
  EngineBase::State engine_state_;
  EngineBase::State idle_state_;
  int idle_frames_;
};

#endif  // ANALYZERBASE_H
