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
#include <QTest>

#include "widgets/volumeslider.h"

#include "devicepixels.h"

namespace {

// Regression test: the track of the slider was drawn on a pixmap without device pixels, so it was scaled up on high DPI screens.
TEST(VolumeSliderTest, TrackIsDrawnWithDevicePixels) {

  VolumeSlider slider(nullptr, 100);
  slider.resize(200, 36);
  slider.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&slider));
  const int device_pixel_ratio = WholeDevicePixelRatio(slider);
  if (device_pixel_ratio == 0) GTEST_SKIP() << "Needs a whole device pixel ratio above 1, like with QT_SCALE_FACTOR=2.";

  // At 0%, below the text and right of the handle, only the track is drawn.
  const QImage image = slider.grab().toImage();
  const QImage track = image.copy(40 * device_pixel_ratio, 16 * device_pixel_ratio, image.width() - (40 * device_pixel_ratio), image.height() - (16 * device_pixel_ratio));

  EXPECT_TRUE(HasDetailWithinPixels(track, device_pixel_ratio));

}

}  // namespace
