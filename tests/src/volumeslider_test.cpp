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

#include <QImage>
#include <QColor>
#include <QPalette>
#include <QTest>

#include "widgets/volumeslider.h"

#include "devicepixels.h"

// At file scope, since it's a friend of VolumeSlider.
class VolumeSliderTest : public ::testing::Test {
 protected:
  VolumeSliderTest() : slider_(nullptr, 100) {}

  void SetUp() override {

    slider_.resize(200, 36);
    slider_.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&slider_));
    Draw();

  }

  void Draw() {

    const QImage image = slider_.grab().toImage();
    Q_UNUSED(image)

  }

  // A new pixmap is created each time the gradient or the handle is drawn.
  qint64 GradientKey() const { return slider_.pixmap_gradient_.cacheKey(); }
  qint64 HandleKey() const { return slider_.handle_pixmaps_.value(0).cacheKey(); }

  void SetColor(const QPalette::ColorRole role, const QColor &color) {

    QPalette palette = slider_.palette();
    palette.setColor(role, color);
    slider_.setPalette(palette);

  }

  VolumeSlider slider_;
};

// Regression test: when the highlight color changed, the gradient was drawn when the palette changed, and again with the handle when the slider was drawn.
TEST_F(VolumeSliderTest, GradientDrawnOnceWhenHighlightChanges) {

  const qint64 handle_key = HandleKey();
  SetColor(QPalette::Highlight, Qt::red);
  const qint64 gradient_key = GradientKey();
  Draw();

  EXPECT_EQ(gradient_key, GradientKey());
  EXPECT_NE(handle_key, HandleKey());

}

// The handle is only drawn again when the highlight color changes.
TEST_F(VolumeSliderTest, HandleNotDrawnWhenWindowChanges) {

  const qint64 gradient_key = GradientKey();
  const qint64 handle_key = HandleKey();
  SetColor(QPalette::Window, Qt::red);
  Draw();

  EXPECT_NE(gradient_key, GradientKey());
  EXPECT_EQ(handle_key, HandleKey());

}

// Regression test: the volume was drawn with the text color of the application, not the one of the slider.
TEST_F(VolumeSliderTest, VolumeDrawnWithTextColorOfSlider) {

  SetColor(QPalette::Text, QColor(255, 0, 0));
  const QImage image = slider_.grab().toImage();

  // The volume is drawn right aligned in the top left of the slider.
  bool red_found = false;
  for (int y = 0; y < 15 * image.devicePixelRatio() && !red_found; ++y) {
    for (int x = 0; x < 34 * image.devicePixelRatio() && !red_found; ++x) {
      const QColor color = image.pixelColor(x, y);
      red_found = color.red() > 200 && color.green() < 80 && color.blue() < 80;
    }
  }
  EXPECT_TRUE(red_found);

}

// Regression test: the track of the slider was drawn on a pixmap without device pixels, so it was scaled up on high DPI screens.
TEST_F(VolumeSliderTest, TrackIsDrawnWithDevicePixels) {

  const int device_pixel_ratio = WholeDevicePixelRatio(slider_);
  if (device_pixel_ratio == 0) GTEST_SKIP() << "Needs a whole device pixel ratio above 1, like with QT_SCALE_FACTOR=2.";

  // At 0%, below the text and right of the handle, only the track is drawn.
  const QImage image = slider_.grab().toImage();
  const QImage track = image.copy(40 * device_pixel_ratio, 16 * device_pixel_ratio, image.width() - (40 * device_pixel_ratio), image.height() - (16 * device_pixel_ratio));

  EXPECT_TRUE(HasDetailWithinPixels(track, device_pixel_ratio));

}
