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
#include <algorithm>
#include <cstdlib>
#include <QImage>
#include <QPainter>
#include <QSize>
#include <QString>

#include "utilities/imageutils.h"
#include "utilities/colorutils.h"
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

TEST(ImageUtilsTest, ProminentColorPrefersColorfulArea) {

  QImage image(500, 400, QImage::Format_RGB32);
  image.fill(QColor(30, 30, 30));
  QPainter p(&image);
  p.fillRect(0, 0, 100, 400, QColor(240, 240, 240));
  p.fillRect(100, 0, 60, 400, QColor(200, 40, 30));
  p.fillRect(160, 0, 20, 400, QColor(30, 60, 200));
  p.end();

  const QColor color = ImageUtils::ProminentColor(image);
  ASSERT_TRUE(color.isValid());
  EXPECT_NEAR(200, color.red(), 12);
  EXPECT_NEAR(40, color.green(), 12);
  EXPECT_NEAR(30, color.blue(), 12);

}

TEST(ImageUtilsTest, ProminentColorOfGrayAndEmptyImages) {

  EXPECT_FALSE(ImageUtils::ProminentColor(QImage()).isValid());

  QImage image(100, 100, QImage::Format_ARGB32);
  image.fill(Qt::transparent);
  EXPECT_FALSE(ImageUtils::ProminentColor(image).isValid());

  image.fill(QColor(120, 120, 120));
  EXPECT_EQ(QColor(120, 120, 120).rgb(), ImageUtils::ProminentColor(image).rgb());

}

TEST(ImageUtilsTest, ColorWithContrastKeepsHue) {

  for (const QColor &background : {QColor(Qt::white), QColor(Qt::black), QColor(49, 54, 59), QColor(128, 128, 128)}) {
    for (int hue = 0; hue < 360; hue += 30) {
      for (const int value : {20, 128, 255}) {
        const QColor color = QColor::fromHsv(hue, 200, value);
        const QColor changed_color = Utilities::ColorWithContrast(color, background, 4.5F);
        EXPECT_GE(Utilities::ColorContrast(changed_color, background), 4.4F);
        if (changed_color.hslSaturation() > 50 && changed_color.lightness() > 30 && changed_color.lightness() < 225) {
          EXPECT_LE(std::min(std::abs(changed_color.hslHue() - color.hslHue()), 360 - std::abs(changed_color.hslHue() - color.hslHue())), 4);
        }
      }
    }
  }
  // A color which is already readable is not changed.
  EXPECT_EQ(QColor(Qt::darkBlue), Utilities::ColorWithContrast(QColor(Qt::darkBlue), Qt::white, 4.5F));
  // No color has this contrast to a medium gray, black has more than white.
  EXPECT_EQ(QColor(Qt::black), Utilities::ColorWithContrast(QColor(Qt::black), QColor(128, 128, 128), 7.0F));

}

}  // namespace
