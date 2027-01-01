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

#include <algorithm>
#include <array>
#include <utility>

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QBuffer>
#include <QImage>
#include <QColor>
#include <QImageReader>
#include <QColorSpace>
#include <QPainter>
#include <QSize>

#include "imageutils.h"
#include "fileutils.h"
#include "mimeutils.h"
#include "core/logging.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// The no cover image is drawn partly transparent.
constexpr qreal kNoCoverOpacity = 0.4;

}  // namespace

const QStringList &ImageUtils::SupportedImageMimeTypes() {

  static const QStringList supported_image_mimetypes = []() {
    const QList<QByteArray> imagereader_supported_mime_types = QImageReader::supportedMimeTypes();
    QStringList result;
    result.reserve(imagereader_supported_mime_types.count());
    for (const QByteArray &i : imagereader_supported_mime_types) {
      result << QString::fromUtf8(i);
    }
    return result;
  }();

  return supported_image_mimetypes;

}

const QStringList &ImageUtils::SupportedImageFormats() {

  static const QStringList supported_image_formats = []() {
    const QList<QByteArray> imagereader_supported_image_formats = QImageReader::supportedImageFormats();
    QStringList result;
    result.reserve(imagereader_supported_image_formats.count());
    for (const QByteArray &i : imagereader_supported_image_formats) {
      result << QString::fromUtf8(i);
    }
    return result;
  }();

  return supported_image_formats;

}

// Returns true when the image reader supports the MIME type, or the format name, like "jpeg", the case doesn't matter.
bool ImageUtils::IsSupportedImageType(const QString &type) {

  return SupportedImageMimeTypes().contains(type, Qt::CaseInsensitive) || SupportedImageFormats().contains(type, Qt::CaseInsensitive);

}

// Returns the image on a white background if it can have transparent parts, JPEG images can't be transparent, and the transparent parts would be black when saving it.
QImage ImageUtils::RemoveTransparency(const QImage &image) {

  if (!image.hasAlphaChannel()) return image;

  QImage opaque_image(image.size(), QImage::Format_RGB32);
  if (opaque_image.isNull()) return image;
  opaque_image.setDevicePixelRatio(image.devicePixelRatio());
  opaque_image.setColorSpace(image.colorSpace());
  opaque_image.fill(Qt::white);

  QPainter p(&opaque_image);
  p.drawImage(0, 0, image);
  p.end();

  return opaque_image;

}

// The default quality is 75, covers set for songs are saved with kCoverJpegQuality instead.
// Up to quality 90, Qt also saves the colors in half the resolution, which blurs text in strong colors.
QByteArray ImageUtils::SaveImageToJpegData(const QImage &image, const int quality) {

  if (image.isNull()) return QByteArray();

  QByteArray image_data;
  QBuffer buffer(&image_data);
  if (!buffer.open(QIODevice::WriteOnly)) return QByteArray();

  // The JPEG writer writes the data while encoding, so the start of the image can be written before it fails.
  const bool success = RemoveTransparency(image).save(&buffer, "JPEG", quality);
  buffer.close();
  if (!success) {
    qLog(Error) << "Could not save image as JPEG";
    return QByteArray();
  }

  return image_data;

}

QByteArray ImageUtils::FileToJpegData(const QString &filename) {

  if (filename.isEmpty()) return QByteArray();

  QByteArray image_data = Utilities::ReadDataFromFile(filename);
  if (Utilities::MimeTypeFromData(image_data) == u"image/jpeg"_s) {
    return image_data;
  }

  QImage image;
  if (image.loadFromData(image_data)) {
    if (!image.isNull()) {
      image_data = SaveImageToJpegData(image);
    }
  }

  return image_data;

}

QImage ImageUtils::ScaleImage(const QImage &image, const QSize desired_size, const qreal device_pixel_ratio, const Padding padding) {

  if (image.isNull()) return image;

  QSize scale_size(static_cast<int>(desired_size.width() * device_pixel_ratio), static_cast<int>(desired_size.height() * device_pixel_ratio));

  // Scale the image
  QImage image_scaled = image.scaled(scale_size, Qt::KeepAspectRatio, Qt::SmoothTransformation);

  // Pad the image
  if (padding == Padding::Pad && image_scaled.width() != image_scaled.height()) {
    QImage image_padded(scale_size, QImage::Format_ARGB32);
    image_padded.fill(Qt::transparent);

    QPainter p(&image_padded);
    p.drawImage((image_padded.width() - image_scaled.width()) / 2, (image_padded.height() - image_scaled.height()) / 2, image_scaled);
    p.end();

    image_scaled = image_padded;
  }

  image_scaled.setDevicePixelRatio(device_pixel_ratio);

  return image_scaled;

}

QImage ImageUtils::GenerateNoCoverImage(const QSize size, const qreal device_pixel_ratio) {

  QImage image(u":/pictures/cdcase.png"_s);
  QSize scale_size(static_cast<int>(size.width() * device_pixel_ratio), static_cast<int>(size.height() * device_pixel_ratio));

  // Get a square version of the nocover image with some transparency:
  QImage image_scaled = image.scaled(scale_size, Qt::KeepAspectRatio, Qt::SmoothTransformation);

  QImage image_square(scale_size, QImage::Format_ARGB32);
  image_square.fill(0);
  QPainter p(&image_square);
  p.setOpacity(kNoCoverOpacity);
  p.drawImage((image_square.width() - image_scaled.width()) / 2, (image_square.height() - image_scaled.height()) / 2, image_scaled);
  p.end();

  image_square.setDevicePixelRatio(device_pixel_ratio);

  return image_square;

}

QColor ImageUtils::ProminentColor(const QImage &image) {

  if (image.isNull()) return QColor();

  constexpr int kSize = 64;
  constexpr int kHues = 24;
  // The colorful areas need to be at least this part of the image, otherwise it's a gray image.
  constexpr double kMinimumColorful = 0.02;

  struct ColorSum {
    double red = 0;
    double green = 0;
    double blue = 0;
    double weight = 0;
    void Add(const QColor &color, const double color_weight) {
      red += color.redF() * color_weight;
      green += color.greenF() * color_weight;
      blue += color.blueF() * color_weight;
      weight += color_weight;
    }
    void Add(const ColorSum &other) {
      red += other.red;
      green += other.green;
      blue += other.blue;
      weight += other.weight;
    }
    QColor Color() const { return QColor::fromRgbF(static_cast<float>(std::clamp(red / weight, 0.0, 1.0)), static_cast<float>(std::clamp(green / weight, 0.0, 1.0)), static_cast<float>(std::clamp(blue / weight, 0.0, 1.0))); }
  };

  const QImage scaled_image = image.scaled(kSize, kSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_ARGB32);

  ColorSum all;
  std::array<ColorSum, kHues> hues;
  for (int y = 0; y < scaled_image.height(); ++y) {
    for (int x = 0; x < scaled_image.width(); ++x) {
      const QColor color = scaled_image.pixelColor(x, y);
      if (color.alpha() < 128) continue;
      all.Add(color, 1.0);
      // The difference between the channels, which is low for grays and also for dark colors.
      const double chroma = static_cast<double>(color.hsvSaturationF()) * static_cast<double>(color.valueF());
      if (color.hsvHue() < 0 || chroma < 0.15) continue;
      hues[static_cast<size_t>(color.hsvHue() * kHues / 360)].Add(color, chroma);
    }
  }

  if (all.weight == 0) return QColor();

  // The neighboring hues are included, a color is often at the border of two of them.
  ColorSum prominent;
  for (size_t i = 0; i < kHues; ++i) {
    ColorSum sum = hues[i];
    sum.Add(hues[(i + 1) % kHues]);
    sum.Add(hues[(i + kHues - 1) % kHues]);
    if (sum.weight > prominent.weight) prominent = sum;
  }

  return prominent.weight < all.weight * kMinimumColorful ? all.Color() : prominent.Color();

}
