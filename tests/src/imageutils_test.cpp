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

#include "gtest_include.h"

#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QSize>
#include <QString>

#include "utilities/imageutils.h"
#include "utilities/mimeutils.h"

using namespace Qt::Literals::StringLiterals;

namespace {

QImage MakeImage(const int width, const int height) {
  QImage image(width, height, QImage::Format_ARGB32);
  image.fill(Qt::red);
  return image;
}

// Regression test: an image with the size asked for was returned as it was, so the device pixel ratio was not applied.
TEST(ImageUtilsTest, ScaleImageAppliesDevicePixelRatioToImageWithDesiredSize) {

  const QImage image = ImageUtils::ScaleImage(MakeImage(32, 32), QSize(32, 32), 2.0, ImageUtils::Padding::None);

  EXPECT_EQ(QSize(64, 64), image.size());
  EXPECT_EQ(2.0, image.devicePixelRatio());

}

TEST(ImageUtilsTest, ScaleImageAppliesDevicePixelRatioToImageWithScaledSize) {

  const QImage image = ImageUtils::ScaleImage(MakeImage(64, 64), QSize(32, 32), 2.0, ImageUtils::Padding::None);

  EXPECT_EQ(QSize(64, 64), image.size());
  EXPECT_EQ(2.0, image.devicePixelRatio());

}

TEST(ImageUtilsTest, ScaleImageKeepsAspectRatio) {

  const QImage image = ImageUtils::ScaleImage(MakeImage(300, 100), QSize(32, 32), 2.0, ImageUtils::Padding::None);

  EXPECT_EQ(QSize(64, 21), image.size());
  EXPECT_EQ(2.0, image.devicePixelRatio());

}

TEST(ImageUtilsTest, ScaleImagePadsToKeepAspectRatio) {

  const QImage image = ImageUtils::ScaleImage(MakeImage(300, 100), QSize(32, 32), 2.0, ImageUtils::Padding::Pad);

  ASSERT_EQ(QSize(64, 64), image.size());
  EXPECT_EQ(2.0, image.devicePixelRatio());
  EXPECT_EQ(0, image.pixelColor(32, 0).alpha());
  EXPECT_EQ(QColor(Qt::red), image.pixelColor(32, 32));

}

TEST(ImageUtilsTest, SaveImageToJpegDataSavesJpeg) {

  const QByteArray image_data = ImageUtils::SaveImageToJpegData(MakeImage(64, 32));

  ASSERT_TRUE(image_data.startsWith("\xFF\xD8"));
  ASSERT_TRUE(image_data.endsWith("\xFF\xD9"));
  const QImage image = QImage::fromData(image_data, "JPEG");
  EXPECT_EQ(QSize(64, 32), image.size());

}

// Regression test: JPEG images can't be transparent, and the transparent parts of a cover were black, so a dark logo couldn't be seen.
TEST(ImageUtilsTest, SaveImageToJpegDataUsesWhiteBackgroundForTransparentImage) {

  // The left half is transparent, and the right half is half transparent black.
  QImage image(64, 32, QImage::Format_ARGB32);
  image.fill(Qt::transparent);
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 32; x < image.width(); ++x) {
      image.setPixelColor(x, y, QColor(0, 0, 0, 128));
    }
  }
  image.setDevicePixelRatio(2.0);

  const QImage jpeg_image = QImage::fromData(ImageUtils::SaveImageToJpegData(image), "JPEG");
  ASSERT_EQ(QSize(64, 32), jpeg_image.size());
  EXPECT_GT(qGray(jpeg_image.pixel(8, 16)), 250);
  EXPECT_NEAR(127, qGray(jpeg_image.pixel(56, 16)), 5);

}

TEST(ImageUtilsTest, RemoveTransparencyKeepsImageWithoutTransparency) {

  QImage image(32, 32, QImage::Format_RGB32);
  image.fill(Qt::blue);
  const QImage opaque_image = ImageUtils::RemoveTransparency(image);
  EXPECT_EQ(image.cacheKey(), opaque_image.cacheKey());
  EXPECT_TRUE(ImageUtils::RemoveTransparency(QImage()).isNull());

}

// An image which can't be saved as JPEG gives no data.
TEST(ImageUtilsTest, SaveImageToJpegDataGivesNoDataWhenSavingFails) {

  // JPEG images can't be wider than 65500 pixels.
  EXPECT_TRUE(ImageUtils::SaveImageToJpegData(MakeImage(70000, 1)).isEmpty());

}

TEST(ImageUtilsTest, IsSupportedImageType) {

  // MIME types and format names, the case doesn't matter.
  EXPECT_TRUE(ImageUtils::IsSupportedImageType(u"image/jpeg"_s));
  EXPECT_TRUE(ImageUtils::IsSupportedImageType(u"IMAGE/PNG"_s));
  EXPECT_TRUE(ImageUtils::IsSupportedImageType(u"jpeg"_s));
  EXPECT_TRUE(ImageUtils::IsSupportedImageType(u"PNG"_s));

  EXPECT_FALSE(ImageUtils::IsSupportedImageType(u"text/html"_s));
  EXPECT_FALSE(ImageUtils::IsSupportedImageType(QString()));

}

// Regression test: the Content-Type of a cover was only cut at the ";", so spaces before it and aliases like "image/jpg" made a supported image unsupported.
TEST(ImageUtilsTest, MimeTypeFromContentTypeIsSupportedImageType) {

  EXPECT_EQ(u"image/jpeg"_s, Utilities::MimeTypeFromContentType(u"image/jpeg"_s));
  EXPECT_EQ(u"image/jpeg"_s, Utilities::MimeTypeFromContentType(u"image/jpeg ; charset=binary"_s));
  EXPECT_EQ(u"image/png"_s, Utilities::MimeTypeFromContentType(u" Image/PNG "_s));
  EXPECT_EQ(u"image/jpeg"_s, Utilities::MimeTypeFromContentType(u"image/jpg"_s));
  // An unknown MIME type is kept, so it can be logged.
  EXPECT_EQ(u"application/x-strawberry-unknown"_s, Utilities::MimeTypeFromContentType(u"application/x-strawberry-unknown; a=b"_s));
  EXPECT_EQ(QString(), Utilities::MimeTypeFromContentType(QString()));

  for (const QString &content_type : {u"image/jpeg ; charset=binary"_s, u" Image/PNG "_s, u"image/jpg"_s}) {
    EXPECT_TRUE(ImageUtils::IsSupportedImageType(Utilities::MimeTypeFromContentType(content_type))) << content_type.toStdString();
  }
  EXPECT_FALSE(ImageUtils::IsSupportedImageType(Utilities::MimeTypeFromContentType(u"text/html; charset=utf-8"_s)));

}

// The colors of thin lines are kept with the quality used for covers.
TEST(ImageUtilsTest, SaveImageToJpegDataUsesQuality) {

  // Red lines on black, with the default quality they get dark, since the colors are blurred.
  QImage image(64, 64, QImage::Format_RGB32);
  image.fill(Qt::black);
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); x += 4) {
      image.setPixel(x, y, qRgb(255, 0, 0));
    }
  }

  const QImage default_image = QImage::fromData(ImageUtils::SaveImageToJpegData(image), "JPEG");
  const QImage cover_image = QImage::fromData(ImageUtils::SaveImageToJpegData(image, ImageUtils::kCoverJpegQuality), "JPEG");
  ASSERT_EQ(image.size(), default_image.size());
  ASSERT_EQ(image.size(), cover_image.size());
  EXPECT_LT(qRed(default_image.pixel(32, 32)), 200);
  EXPECT_GT(qRed(cover_image.pixel(32, 32)), 230);

}

}  // namespace
