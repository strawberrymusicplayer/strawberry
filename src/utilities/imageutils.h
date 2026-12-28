/*
 * Strawberry Music Player
 * Copyright 2019-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#ifndef IMAGEUTILS_H
#define IMAGEUTILS_H

#include <QByteArray>
#include <QByteArrayList>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QImage>
#include <QColor>
#include <QPixmap>

class ImageUtils {

 public:
  // Whether a scaled image which isn't square is padded with transparency to the square size.
  enum class Padding {
    None,
    Pad,
  };

  static const QStringList &SupportedImageFormats();
  // Returns true when the image reader supports the MIME type, or the format name, like "jpeg", the case doesn't matter.
  static bool IsSupportedImageType(const QString &type);
  static QByteArray SaveImageToJpegData(const QImage &image);
  static QByteArray FileToJpegData(const QString &filename);
  static QImage ScaleImage(const QImage &image, const QSize desired_size, const qreal device_pixel_ratio, const Padding padding);
  // Returns the most prominent color of the image, colorful areas count more than gray ones. The color is invalid when there is no image.
  static QColor ProminentColor(const QImage &image);
  static QImage GenerateNoCoverImage(const QSize size, const qreal device_pixel_ratio);

 private:
  static const QStringList &SupportedImageMimeTypes();
};

#endif  // IMAGEUTILS_H
