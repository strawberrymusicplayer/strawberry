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

}  // namespace
