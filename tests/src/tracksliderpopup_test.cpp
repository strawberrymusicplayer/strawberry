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

#include <QString>
#include <QPointF>
#include <QWidget>
#include <QEnterEvent>
#include <QMouseEvent>
#include <QApplication>
#include <QTest>

#include "widgets/tracksliderslider.h"
#include "widgets/tracksliderpopup.h"

#include "devicepixels.h"

using namespace Qt::Literals::StringLiterals;

// At file scope, since it's a friend of TrackSliderPopup.
class TrackSliderPopupTest : public ::testing::Test {
 protected:
  // A new pixmap is created each time the popup is drawn.
  static qint64 PixmapKey(const TrackSliderPopup *popup) { return popup->pixmap_.cacheKey(); }
};

namespace {

// Moves the mouse to the position in the slider, after entering it when enter is set.
void MoveMouse(TrackSliderSlider *slider, const QPointF pos, const bool enter) {

  if (enter) {
    QEnterEvent enter_event(pos, slider->mapToGlobal(pos), slider->mapToGlobal(pos));
    QApplication::sendEvent(slider, &enter_event);
  }
  QMouseEvent move_event(QEvent::MouseMove, pos, slider->mapToGlobal(pos), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(slider, &move_event);

}

}  // namespace

// Regression test: the popup was drawn again each time a text was set, also when the text was the same.
TEST_F(TrackSliderPopupTest, SameTextNotDrawnAgain) {

  QWidget window;
  TrackSliderPopup *popup = new TrackSliderPopup(&window);
  popup->SetSmallText(u"+0:10"_s);
  const qint64 pixmap_key = PixmapKey(popup);
  ASSERT_NE(0, pixmap_key);

  popup->SetSmallText(u"+0:10"_s);
  EXPECT_EQ(pixmap_key, PixmapKey(popup));

  popup->SetSmallText(u"+0:11"_s);
  EXPECT_NE(pixmap_key, PixmapKey(popup));

}

// Regression test: the popup was drawn again each time the position of the song changed, 5 times a second, also when the time shown only changes once a second.
// The popup was also drawn again when the mouse moved without changing the time shown.
TEST_F(TrackSliderPopupTest, PopupNotDrawnAgainWithinSameSecond) {

  TrackSliderSlider slider;
  slider.setRange(0, 600000);
  slider.resize(400, 30);
  slider.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&slider));
  TrackSliderPopup *popup = slider.findChild<TrackSliderPopup*>();
  ASSERT_NE(nullptr, popup);

  const QPointF pos(slider.width() / 2.0, slider.height() / 2.0);
  MoveMouse(&slider, pos, true);
  ASSERT_TRUE(popup->isVisible());

  // The position of the song is updated 5 times a second, the time from the position to the mouse changes once a second.
  slider.setValue(1000);
  const qint64 pixmap_key = PixmapKey(popup);
  slider.setValue(1200);
  slider.setValue(1400);
  EXPECT_EQ(pixmap_key, PixmapKey(popup));

  slider.setValue(2000);
  EXPECT_NE(pixmap_key, PixmapKey(popup));

  // The mouse moves to the same position.
  const qint64 pixmap_key_move = PixmapKey(popup);
  MoveMouse(&slider, pos, false);
  EXPECT_EQ(pixmap_key_move, PixmapKey(popup));

}

// Regression test: the popup was drawn on a pixmap without device pixels, so it was scaled up and blurry on high DPI screens.
TEST_F(TrackSliderPopupTest, PopupIsDrawnWithDevicePixels) {

  QWidget window;
  window.resize(400, 300);
  TrackSliderPopup *popup = new TrackSliderPopup(&window);
  window.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&window));
  const int device_pixel_ratio = WholeDevicePixelRatio(*popup);
  if (device_pixel_ratio == 0) GTEST_SKIP() << "Needs a whole device pixel ratio above 1, like with QT_SCALE_FACTOR=2.";

  popup->SetTexts(u"1:00"_s, u"+0:10"_s);
  popup->show();

  EXPECT_TRUE(HasDetailWithinPixels(popup->grab().toImage(), device_pixel_ratio));

}
