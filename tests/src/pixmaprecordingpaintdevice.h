/*
 * Strawberry Music Player
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
 *
 * Strawberry is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * Strawberry is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Strawberry.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#ifndef PIXMAPRECORDINGPAINTDEVICE_H
#define PIXMAPRECORDINGPAINTDEVICE_H

#include <QList>
#include <QSize>
#include <QRectF>
#include <QPointF>
#include <QPixmap>
#include <QPainterPath>
#include <QPaintDevice>
#include <QPaintEngine>

// A paint engine which keeps the pixmaps drawn with it, and draws nothing else.
class PixmapRecordingPaintEngine : public QPaintEngine {
 public:
  PixmapRecordingPaintEngine() : QPaintEngine(QPaintEngine::AllFeatures) {}

  bool begin(QPaintDevice *paint_device) override {

    Q_UNUSED(paint_device)
    return true;

  }

  bool end() override { return true; }

  void updateState(const QPaintEngineState &engine_state) override { Q_UNUSED(engine_state) }

  void drawPixmap(const QRectF &rect, const QPixmap &pixmap, const QRectF &source_rect) override {

    Q_UNUSED(rect)
    Q_UNUSED(source_rect)
    pixmaps_ << pixmap;

  }

  void drawPath(const QPainterPath &path) override { Q_UNUSED(path) }

  void drawPolygon(const QPointF *points, const int point_count, const PolygonDrawMode mode) override {

    Q_UNUSED(points)
    Q_UNUSED(point_count)
    Q_UNUSED(mode)

  }

  Type type() const override { return QPaintEngine::User; }

  QList<QPixmap> pixmaps() const { return pixmaps_; }

 private:
  QList<QPixmap> pixmaps_;
};

// A paint device for rendering a widget, to see which pixmaps the widget draws.
class PixmapRecordingPaintDevice : public QPaintDevice {
 public:
  explicit PixmapRecordingPaintDevice(const QSize size) : size_(size) {}

  QPaintEngine *paintEngine() const override { return &paint_engine_; }

  QList<QPixmap> pixmaps() const { return paint_engine_.pixmaps(); }

 protected:
  int metric(const PaintDeviceMetric paint_device_metric) const override {

    switch (paint_device_metric) {
      case PdmWidth:
        return size_.width();
      case PdmHeight:
        return size_.height();
      case PdmWidthMM:
        return size_.width() * 254 / 960;
      case PdmHeightMM:
        return size_.height() * 254 / 960;
      case PdmDepth:
        return 32;
      case PdmDpiX:
      case PdmDpiY:
      case PdmPhysicalDpiX:
      case PdmPhysicalDpiY:
        return 96;
      case PdmDevicePixelRatio:
      case PdmDevicePixelRatioScaled:
      case PdmNumColors:
        return QPaintDevice::metric(paint_device_metric);
      default:
        return 0;
    }

  }

 private:
  QSize size_;
  mutable PixmapRecordingPaintEngine paint_engine_;
};

#endif  // PIXMAPRECORDINGPAINTDEVICE_H
