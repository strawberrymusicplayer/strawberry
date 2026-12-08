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

#ifndef DEVICEPIXELS_H
#define DEVICEPIXELS_H

#include <QWidget>
#include <QImage>
#include <QRgb>

// Helpers for tests which are also run with QT_SCALE_FACTOR=2, to test drawing on high DPI screens, where pixmaps should have device pixels.

// Returns the device pixel ratio when it's a whole number above 1, otherwise 0.
inline int WholeDevicePixelRatio(const QWidget &widget) {

  const qreal device_pixel_ratio = widget.devicePixelRatioF();
  const int whole_device_pixel_ratio = static_cast<int>(device_pixel_ratio);
  return whole_device_pixel_ratio > 1 && device_pixel_ratio == whole_device_pixel_ratio ? whole_device_pixel_ratio : 0;

}

// Returns true when a square of device pixels for one device independent pixel has pixels with different colors, which isn't the case when a pixmap without device pixels is scaled up.
inline bool HasDetailWithinPixels(const QImage &image, const int device_pixel_ratio) {

  for (int y = 0; y + device_pixel_ratio <= image.height(); y += device_pixel_ratio) {
    for (int x = 0; x + device_pixel_ratio <= image.width(); x += device_pixel_ratio) {
      const QRgb first_pixel = image.pixel(x, y);
      for (int pixel_y = y; pixel_y < y + device_pixel_ratio; ++pixel_y) {
        for (int pixel_x = x; pixel_x < x + device_pixel_ratio; ++pixel_x) {
          if (image.pixel(pixel_x, pixel_y) != first_pixel) return true;
        }
      }
    }
  }

  return false;

}

#endif  // DEVICEPIXELS_H
