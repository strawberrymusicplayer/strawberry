/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include "config.h"

#include <algorithm>
#include <memory>

#include "gtest_include.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QImage>
#include <QColor>
#include <QRegion>
#include <QString>
#include <QList>
#include <QTimer>
#include <QGraphicsOpacityEffect>
#include <QApplication>
#include <QWidget>
#include <QLabel>
#include <QFont>
#include <QSize>
#include <QPixmap>
#include <QPoint>
#include <QTest>
#include <QUrl>
#include <QScreen>
#include <QGuiApplication>
#include <QJsonObject>
#include <QJsonArray>
#include <QScopeGuard>
#include <QMouseEvent>
#include <QRect>


#include "includes/shared_ptr.h"
#include "core/song.h"
#include "settings/settings.h"
#include "constants/notificationssettings.h"
#include "osd/osdpretty.h"
#include "osd/osdbase.h"
#include "utilities/colorutils.h"

#include "devicepixels.h"
#include "pixmaprecordingpaintdevice.h"
#include "offscreenscreens.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class OSDPrettyTest : public ::testing::Test {
 protected:
  void SetUp() override {

    Settings s;
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    s.setValue(OSDPrettySettings::kFading, true);
    s.setValue(OSDPrettySettings::kDisableDuration, false);
    s.endGroup();

    osd_ = std::make_unique<OSDPretty>(OSDPretty::Mode::Popup);
    ASSERT_TRUE(osd_->fading());

  }

  // Processes events until the condition is true, returns false on timeout.
  template <typename Condition>
  static bool WaitFor(Condition condition, const int timeout_msec = 5000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
      if (timer.elapsed() > timeout_msec) return false;
      QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    return true;
  }

  // Processes events for the time.
  static void Wait(const int msec) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < msec) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
  }

  // Returns the opacity of the OSD, on Wayland with layer shell the opacity is set with a graphics effect instead of the window opacity.
  qreal Opacity() const {
    QGraphicsOpacityEffect *opacity_effect = qobject_cast<QGraphicsOpacityEffect*>(osd_->graphicsEffect());
    return opacity_effect ? opacity_effect->opacity() : osd_->windowOpacity();
  }

  // Moves the mouse over the OSD.
  void Hover() {
    const QPointF pos(osd_->rect().center());
    QEnterEvent enter_event(pos, pos, osd_->mapToGlobal(pos));
    QCoreApplication::sendEvent(osd_.get(), &enter_event);
  }

  // Moves the mouse away from the OSD.
  void Leave() {
    QEvent leave_event(QEvent::Leave);
    QCoreApplication::sendEvent(osd_.get(), &leave_event);
  }

  // Returns the timer which hides the OSD after the popup duration.
  QTimer *PopupTimer() const {
    const QList<QTimer*> timers = osd_->findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
    return timers.count() == 1 ? timers.first() : nullptr;
  }

  // Shows the OSD, waits for it to fade in, then starts fading it out.
  void ShowAndStartFadeOut() {
    osd_->ShowMessage(u"Summary 1"_s, u"Message 1"_s, QImage());
    ASSERT_TRUE(WaitFor([this]() { return Opacity() >= 1.0; }));
    osd_->hide();
    // The fade-out takes 300 ms, the OSD is still visible part way through it.
    Wait(100);
    ASSERT_TRUE(osd_->isVisible());
    ASSERT_LT(Opacity(), 1.0);
  }

  std::unique_ptr<OSDPretty> osd_;
};

TEST_F(OSDPrettyTest, MessageDuringFadeOutIsShown) {

  osd_->set_popup_duration(5000);
  ShowAndStartFadeOut();

  osd_->ShowMessage(u"Summary 2"_s, u"Message 2"_s, QImage());

  // Well past the end of the fade-out, the OSD is shown again at full opacity.
  Wait(600);
  EXPECT_TRUE(osd_->isVisible());
  EXPECT_EQ(Opacity(), 1.0);

}

TEST_F(OSDPrettyTest, MessageDuringFadeOutIsHiddenAfterDurationAndShownAgain) {

  osd_->set_popup_duration(5000);
  ShowAndStartFadeOut();

  osd_->set_popup_duration(200);
  osd_->ShowMessage(u"Summary 2"_s, u"Message 2"_s, QImage());

  // The popup duration starts again when the OSD has faded back in, and then it fades out and is hidden.
  ASSERT_TRUE(WaitFor([this]() { return Opacity() >= 1.0; }));
  EXPECT_TRUE(osd_->isVisible());
  ASSERT_TRUE(WaitFor([this]() { return !osd_->isVisible(); }));

  // A message after the fade-out has finished shows the OSD again.
  osd_->ShowMessage(u"Summary 3"_s, u"Message 3"_s, QImage());
  EXPECT_TRUE(osd_->isVisible());

}

// Hiding the OSD again while it fades out hides it at once, a message then shows it again.
TEST_F(OSDPrettyTest, MessageAfterSecondHideDuringFadeOutIsShown) {

  osd_->set_popup_duration(5000);
  ShowAndStartFadeOut();

  osd_->hide();
  ASSERT_FALSE(osd_->isVisible());

  osd_->ShowMessage(u"Summary 2"_s, u"Message 2"_s, QImage());
  EXPECT_TRUE(osd_->isVisible());
  EXPECT_TRUE(WaitFor([this]() { return Opacity() >= 1.0; }));
  EXPECT_TRUE(osd_->isVisible());

}

// Regression test: hiding a hidden OSD started the fade-out, so a message right after it was not shown.
TEST_F(OSDPrettyTest, MessageAfterHidingHiddenOSDIsShown) {

  osd_->set_popup_duration(5000);
  ASSERT_FALSE(osd_->isVisible());
  osd_->hide();
  EXPECT_FALSE(osd_->isVisible());

  osd_->ShowMessage(u"Summary"_s, u"Message"_s, QImage());
  EXPECT_TRUE(osd_->isVisible());
  EXPECT_TRUE(WaitFor([this]() { return Opacity() >= 1.0; }));
  EXPECT_TRUE(osd_->isVisible());

  // A visible OSD is still faded out.
  osd_->hide();
  EXPECT_TRUE(osd_->isVisible());
  EXPECT_TRUE(WaitFor([this]() { return !osd_->isVisible(); }));

}

// Clicking the OSD fades it out before the timeout of the message, the timeout must not fade out the next message while it fades in.
TEST_F(OSDPrettyTest, MessageAfterClickDuringFadeOutStopsPreviousTimeout) {

  QTimer *popup_timer = PopupTimer();
  ASSERT_TRUE(popup_timer);

  osd_->set_popup_duration(5000);
  ShowAndStartFadeOut();
  EXPECT_FALSE(popup_timer->isActive());

  osd_->ShowMessage(u"Summary 2"_s, u"Message 2"_s, QImage());
  EXPECT_FALSE(popup_timer->isActive());

  // The timeout is started again when the OSD has faded back in.
  ASSERT_TRUE(WaitFor([this]() { return Opacity() >= 1.0; }));
  EXPECT_TRUE(WaitFor([popup_timer]() { return popup_timer->isActive(); }));

}

// Regression test: clicking the OSD hid it without stopping the timeout of the message, so the timeout could fade out the next message while it faded in.
TEST_F(OSDPrettyTest, ClickStopsTimeout) {

  QTimer *popup_timer = PopupTimer();
  ASSERT_TRUE(popup_timer);

  osd_->set_popup_duration(5000);
  osd_->ShowMessage(u"Summary 1"_s, u"Message 1"_s, QImage());
  ASSERT_TRUE(WaitFor([this]() { return Opacity() >= 1.0; }));
  ASSERT_TRUE(popup_timer->isActive());

  QTest::mouseClick(osd_.get(), Qt::LeftButton);
  ASSERT_TRUE(WaitFor([this]() { return !osd_->isVisible(); }));
  EXPECT_FALSE(popup_timer->isActive());

  // The next message starts the timeout again when it has faded in.
  osd_->ShowMessage(u"Summary 2"_s, u"Message 2"_s, QImage());
  ASSERT_TRUE(WaitFor([this]() { return Opacity() >= 1.0; }));
  EXPECT_TRUE(WaitFor([popup_timer]() { return popup_timer->isActive(); }));
  EXPECT_TRUE(osd_->isVisible());

}

// Regression test: fading set the opacity without the mouse over the OSD, so it was fully visible after fading in under the mouse, and it became visible again before it faded out.
TEST_F(OSDPrettyTest, StaysTransparentUnderMouseWhileFading) {

  // The window opacity is stored with 8 bits.
  constexpr qreal kMaximumHoverOpacity = 0.26;

  QTimer *popup_timer = PopupTimer();
  ASSERT_TRUE(popup_timer);

  osd_->set_popup_duration(5000);
  osd_->ShowMessage(u"Summary 1"_s, u"Message 1"_s, QImage());
  Hover();
  ASSERT_TRUE(WaitFor([popup_timer]() { return popup_timer->isActive(); }));
  EXPECT_NEAR(Opacity(), 0.25, 0.01);

  Leave();
  EXPECT_EQ(Opacity(), 1.0);

  Hover();
  EXPECT_NEAR(Opacity(), 0.25, 0.01);
  osd_->hide();
  qreal highest_opacity = 0.0;
  ASSERT_TRUE(WaitFor([this, &highest_opacity]() {
    highest_opacity = std::max(highest_opacity, Opacity());
    return !osd_->isVisible();
  }));
  EXPECT_LE(highest_opacity, kMaximumHoverOpacity);

  // The next message is not transparent when the mouse is not over it.
  osd_->ShowMessage(u"Summary 2"_s, u"Message 2"_s, QImage());
  EXPECT_TRUE(WaitFor([this]() { return Opacity() >= 1.0; }));

}

// The OSD keeps fading out when the mouse leaves it, instead of being fully visible.
TEST_F(OSDPrettyTest, KeepsFadingWhenMouseLeaves) {

  osd_->set_popup_duration(5000);
  ShowAndStartFadeOut();

  Hover();
  Leave();
  EXPECT_LT(Opacity(), 1.0);
  EXPECT_TRUE(WaitFor([this]() { return !osd_->isVisible(); }));

}

// Regression test: when the duration was enabled while the OSD was shown, the timeout was not started, so the OSD was shown until it was clicked.
TEST_F(OSDPrettyTest, HiddenWhenDurationIsEnabledWhileShown) {

  const auto set_disable_duration = [this](const bool disable_duration) {
    Settings s;
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    s.setValue(OSDPrettySettings::kDisableDuration, disable_duration);
    s.endGroup();
    osd_->ReloadSettings();
  };

  QTimer *popup_timer = PopupTimer();
  ASSERT_TRUE(popup_timer);

  set_disable_duration(true);
  osd_->set_popup_duration(200);
  osd_->ShowMessage(u"Summary"_s, u"Message"_s, QImage());
  ASSERT_TRUE(WaitFor([this]() { return Opacity() >= 1.0; }));
  Wait(100);
  EXPECT_TRUE(osd_->isVisible());

  // Reloading the settings with the duration still disabled doesn't start the timeout.
  osd_->ReloadSettings();
  EXPECT_FALSE(popup_timer->isActive());

  set_disable_duration(false);
  EXPECT_TRUE(popup_timer->isActive());
  EXPECT_TRUE(WaitFor([this]() { return !osd_->isVisible(); }));

  // Reloading the settings doesn't start the timeout for a hidden OSD, or while it fades in.
  osd_->ReloadSettings();
  EXPECT_FALSE(popup_timer->isActive());
  osd_->ShowMessage(u"Summary"_s, u"Message"_s, QImage());
  osd_->ReloadSettings();
  EXPECT_FALSE(popup_timer->isActive());

}

// Regression test: changing the font resized and repositioned the OSD also when it was hidden, which is done anyway when it's shown.
TEST_F(OSDPrettyTest, FontChangeOnlyResizesShownOSD) {

  osd_->SetMessage(u"Summary"_s, u"Message"_s, QImage());
  const QSize hidden_size = osd_->size();
  const QPoint hidden_pos = osd_->pos();

  QFont large_font = osd_->osd_font();
  large_font.setPointSize(40);
  osd_->set_font(large_font);
  EXPECT_EQ(hidden_size, osd_->size());
  EXPECT_EQ(hidden_pos, osd_->pos());

  // It's resized for the font when it's shown.
  osd_->show();
  const QSize large_size = osd_->size();
  EXPECT_EQ(osd_->sizeHint(), large_size);

  // A shown OSD is resized right away.
  QFont small_font = large_font;
  small_font.setPointSize(10);
  osd_->set_font(small_font);
  EXPECT_EQ(osd_->sizeHint(), osd_->size());
  EXPECT_LT(osd_->size().height(), large_size.height());

}

// Regression test: the drop shadow was drawn with pixmaps without device pixels, so it was scaled up on high DPI screens.
TEST(OSDPrettyPaintTest, ShadowIsDrawnWithDevicePixels) {

  OSDPretty osd(OSDPretty::Mode::Popup);
  osd.SetMessage(u"Summary"_s, u"Message"_s, QImage());
  osd.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&osd));
  const int device_pixel_ratio = WholeDevicePixelRatio(osd);
  if (device_pixel_ratio == 0) GTEST_SKIP() << "Needs a whole device pixel ratio above 1, like with QT_SCALE_FACTOR=2.";

  // Only the background pattern is drawn from a pixmap without device pixels, since there is no larger version of it.
  const QSize background_pattern_size = QPixmap(u":/pictures/osd_background.png"_s).size();
  ASSERT_FALSE(background_pattern_size.isEmpty());

  PixmapRecordingPaintDevice paint_device(osd.size());
  osd.render(&paint_device);
  const QList<QPixmap> pixmaps = paint_device.pixmaps();
  for (const QPixmap &pixmap : pixmaps) {
    if (pixmap.devicePixelRatio() < device_pixel_ratio) {
      EXPECT_EQ(background_pattern_size, pixmap.size());
    }
  }

}

// The text is readable on the painted background with the color of any album cover, including the gradient.
TEST(OSDPrettyPaintTest, TextIsReadableOnAlbumCoverColor) {

  OSDPretty osd(OSDPretty::Mode::Popup);
  osd.set_background_opacity(1.0);
  osd.set_background_album_cover_color(true);
  osd.resize(400, 200);
  for (const QColor &foreground_color : {QColor(Qt::white), QColor(Qt::black)}) {
    osd.set_foreground_color(foreground_color.rgb());
    for (const QColor &album_cover_color : {QColor(117, 117, 117), QColor(Qt::black), QColor(Qt::white), QColor(Qt::red), QColor(Qt::yellow), QColor(Qt::blue)}) {
      osd.set_album_cover_color(album_cover_color);
      QImage image(osd.size(), QImage::Format_ARGB32_Premultiplied);
      image.fill(Qt::transparent);
      osd.render(&image, QPoint(), QRegion(), QWidget::RenderFlags());
      for (int y = image.height() / 4; y < image.height() * 3 / 4; y += 10) {
        EXPECT_GE(Utilities::ColorContrast(foreground_color, image.pixelColor(image.width() / 2, y)), 4.4F) << album_cover_color.name().toStdString() << " " << y;
      }
    }
  }

}

// A draggable OSD, like the preview in the settings, which is shown at the top left corner of the screen.
class OSDPrettyDragTest : public ::testing::Test {
 protected:
  void SetUp() override {

    Settings s;
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    s.remove(OSDPrettySettings::kPopupScreen);
    s.setValue(OSDPrettySettings::kPopupPos, QPoint(0, 0));
    s.setValue(OSDPrettySettings::kFading, false);
    s.endGroup();

    osd_ = std::make_unique<OSDPretty>(OSDPretty::Mode::Draggable);
    osd_->SetMessage(u"Summary"_s, u"Message"_s, QImage());
    osd_->show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(osd_.get()));
    screen_geometry_ = osd_->screen()->availableGeometry();
    ASSERT_EQ(screen_geometry_.topLeft(), osd_->pos());

  }

  void TearDown() override {

    osd_.reset();
    Settings s;
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    s.remove(OSDPrettySettings::kPopupPos);
    s.remove(OSDPrettySettings::kFading);
    s.endGroup();

  }

  // Drags the OSD by the mouse from its top left corner, by the distance.
  void Drag(const QPoint distance) {

    const QPoint start = osd_->pos() + QPoint(1, 1);
    QMouseEvent press_event(QEvent::MouseButtonPress, QPointF(1, 1), QPointF(start), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(osd_.get(), &press_event);
    QMouseEvent move_event(QEvent::MouseMove, QPointF(QPoint(1, 1) + distance), QPointF(start + distance), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(osd_.get(), &move_event);

  }

  std::unique_ptr<OSDPretty> osd_;
  QRect screen_geometry_;
};

// The OSD can't be dragged off the screen, it stops at the edges.
TEST_F(OSDPrettyDragTest, KeptOnScreen) {

  Drag(QPoint(10000, 10000));
  EXPECT_EQ(screen_geometry_.topLeft() + QPoint(screen_geometry_.width() - osd_->width(), screen_geometry_.height() - osd_->height()), osd_->pos());

  Drag(QPoint(-10000, -10000));
  EXPECT_EQ(screen_geometry_.topLeft(), osd_->pos());

}

// The OSD snaps to the horizontal center of the screen when it's dragged near it.
TEST_F(OSDPrettyDragTest, SnapsToCenter) {

  const int center_x = (screen_geometry_.width() - osd_->width()) / 2;
  Drag(QPoint(center_x + 10, 50));
  EXPECT_EQ(screen_geometry_.topLeft() + QPoint(center_x, 50), osd_->pos());

  // Further from the center, it's not snapped.
  Drag(QPoint(100, 0));
  EXPECT_EQ(screen_geometry_.left() + center_x + 100, osd_->pos().x());

}

#ifdef HAVE_QPA_QPLATFORMNATIVEINTERFACE

// Regression test: on a narrow screen, like with a large scale factor, the maximum width of the labels was less than the minimum width of the summary, which asserts in the layout.
TEST(OSDPrettyScreenTest, LabelsFitOnNarrowScreen) {

  if (QGuiApplication::platformName() != "offscreen"_L1) GTEST_SKIP() << "Needs the offscreen platform to configure the screens.";

  const QJsonObject original_configuration = OffscreenConfiguration();
  const QScopeGuard restore_configuration([original_configuration]() {
    SetOffscreenConfiguration(original_configuration);
    Settings s;
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    s.remove(OSDPrettySettings::kPopupScreen);
    s.remove(OSDPrettySettings::kPopupPos);
    s.endGroup();
  });

  QJsonObject narrow_screen = OffscreenScreen(u"Narrow"_s, 0);
  narrow_screen[u"width"_s] = 400;
  QJsonObject narrow_configuration = original_configuration;
  narrow_configuration[u"screens"_s] = QJsonArray { narrow_screen };
  SetOffscreenConfiguration(narrow_configuration);
  ASSERT_EQ(1, QGuiApplication::screens().count());

  {
    Settings s;
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    s.remove(OSDPrettySettings::kPopupScreen);
    s.setValue(OSDPrettySettings::kPopupPos, QPoint(0, 0));
    s.endGroup();
  }

  OSDPretty osd(OSDPretty::Mode::Popup);
  osd.SetMessage(u"Summary"_s, u"Message"_s, QImage());
  osd.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&osd));

  const QList<QLabel*> labels = { osd.findChild<QLabel*>(u"summary"_s), osd.findChild<QLabel*>(u"message"_s) };
  for (const QLabel *label : labels) {
    ASSERT_NE(nullptr, label);
    SCOPED_TRACE(label->objectName().toStdString());
    EXPECT_LE(label->minimumWidth(), label->maximumWidth());
  }

}

// The OSD is shown on the configured screen, on another screen while the configured screen is removed, and on the configured screen again when it is added back.
TEST(OSDPrettyScreenTest, ShownOnConfiguredScreenWhenAddedBack) {

  if (QGuiApplication::platformName() != "offscreen"_L1) GTEST_SKIP() << "Needs the offscreen platform to add and remove screens.";

  const QJsonObject original_configuration = OffscreenConfiguration();
  const QScopeGuard restore_configuration([original_configuration]() {
    SetOffscreenConfiguration(original_configuration);
    Settings s;
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    s.remove(OSDPrettySettings::kPopupScreen);
    s.remove(OSDPrettySettings::kPopupPos);
    s.remove(OSDPrettySettings::kFading);
    s.endGroup();
  });

  QJsonObject two_screens = original_configuration;
  two_screens[u"screens"_s] = QJsonArray { OffscreenScreen(u"First"_s, 0), OffscreenScreen(u"Second"_s, 800) };
  QJsonObject first_screen = original_configuration;
  first_screen[u"screens"_s] = QJsonArray { OffscreenScreen(u"First"_s, 0) };
  SetOffscreenConfiguration(two_screens);
  ASSERT_EQ(2, QGuiApplication::screens().count());

  {
    Settings s;
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    s.setValue(OSDPrettySettings::kPopupScreen, u"Second"_s);
    s.setValue(OSDPrettySettings::kPopupPos, QPoint(0, 0));
    s.setValue(OSDPrettySettings::kFading, false);
    s.endGroup();
  }

  OSDPretty osd(OSDPretty::Mode::Popup);
  osd.set_popup_duration(60000);
  osd.ShowMessage(u"Summary"_s, u"Message"_s, QImage());
  ASSERT_TRUE(osd.isVisible());
  EXPECT_EQ(u"Second"_s, osd.popup_screen());
  EXPECT_GE(osd.geometry().left(), 800);

  SetOffscreenConfiguration(first_screen);
  ASSERT_EQ(1, QGuiApplication::screens().count());
  EXPECT_LT(osd.geometry().left(), 800);
  EXPECT_EQ(u"Second"_s, osd.popup_screen());

  SetOffscreenConfiguration(two_screens);
  ASSERT_EQ(2, QGuiApplication::screens().count());
  EXPECT_GE(osd.geometry().left(), 800);

}

// Regression test: the image was scaled for the device pixel ratio of the screen the hidden OSD was on before it was moved to the screen it is shown on, and it was not scaled again.
TEST(OSDPrettyScreenTest, ImageScaledForScreenOfOSD) {

  if (QGuiApplication::platformName() != "offscreen"_L1) GTEST_SKIP() << "Needs the offscreen platform to add screens.";
  if (!OffscreenMovesWindowsBetweenScreens()) GTEST_SKIP() << "Needs Qt 6.11.2 or later to move the OSD to another screen of the offscreen platform.";

  const QJsonObject original_configuration = OffscreenConfiguration();
  const QScopeGuard restore_configuration([original_configuration]() {
    SetOffscreenConfiguration(original_configuration);
    Settings s;
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    s.remove(OSDPrettySettings::kPopupScreen);
    s.remove(OSDPrettySettings::kPopupPos);
    s.remove(OSDPrettySettings::kFading);
    s.endGroup();
  });

  QJsonObject two_screens = original_configuration;
  two_screens[u"screens"_s] = QJsonArray { OffscreenScreen(u"First"_s, 0), OffscreenScreen(u"Second"_s, 800, 2) };
  SetOffscreenConfiguration(two_screens);
  ASSERT_EQ(2, QGuiApplication::screens().count());

  {
    Settings s;
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    s.setValue(OSDPrettySettings::kPopupScreen, u"Second"_s);
    s.setValue(OSDPrettySettings::kPopupPos, QPoint(0, 0));
    s.setValue(OSDPrettySettings::kFading, false);
    s.endGroup();
  }

  QImage image(400, 400, QImage::Format_RGB32);
  image.fill(Qt::red);

  OSDPretty osd(OSDPretty::Mode::Popup);
  osd.set_popup_duration(60000);
  osd.ShowMessage(u"Summary"_s, u"Message"_s, image);
  ASSERT_TRUE(osd.isVisible());
  // The platform moves the window to the screen with a window system event, after it was shown.
  ASSERT_TRUE(QTest::qWaitFor([&osd]() { return osd.screen()->name() == "Second"_L1; }));
  const qreal device_pixel_ratio = osd.devicePixelRatioF();
  ASSERT_DOUBLE_EQ(QGuiApplication::screens().constFirst()->devicePixelRatio() * 2, device_pixel_ratio);

  QLabel *icon = osd.findChild<QLabel*>(u"icon"_s);
  ASSERT_NE(nullptr, icon);
  const QPixmap pixmap = icon->pixmap();
  EXPECT_DOUBLE_EQ(device_pixel_ratio, pixmap.devicePixelRatio());
  const int pixmap_size = qRound(100 * device_pixel_ratio);
  EXPECT_EQ(QSize(pixmap_size, pixmap_size), pixmap.size());

}

#endif  // HAVE_QPA_QPLATFORMNATIVEINTERFACE

// Returns the text of the label of the pretty OSD.
QString PrettyOSDText(const QString &label_name) {
  const QList<QWidget*> widgets = QApplication::topLevelWidgets();
  for (QWidget *widget : widgets) {
    if (OSDPretty *osd_pretty = qobject_cast<OSDPretty*>(widget)) {
      if (QLabel *label = osd_pretty->findChild<QLabel*>(label_name)) {
        return label->text();
      }
    }
  }
  return QString();
}

Song HtmlSong() {
  Song song;
  song.Init(u"<i>Title</i>"_s, u"Artist & Co"_s, u"<b>Album</b>"_s, 123);
  return song;
}

// Regression test: the summary was escaped for the type of notification in the settings, not for the pretty OSD shown in toggle mode, so the summary was shown as HTML there.
TEST(OSDBaseTest, SummaryEscapedInToggleMode) {

  // The type of notification is native without reloading the settings, where the summary isn't escaped.
  OSDBase osd{SharedPtr<SystemTrayIconInterface>()};
  const Song song = HtmlSong();
  osd.SongChanged(song);
  osd.AlbumCoverLoaded(song, QUrl(), QImage());

  osd.SetPrettyOSDToggleMode(true);
  osd.ReshowCurrentSong();

  EXPECT_EQ(u"Artist &amp; Co - &lt;i&gt;Title&lt;/i&gt;"_s, PrettyOSDText(u"summary"_s));
  EXPECT_EQ(u"&lt;b&gt;Album&lt;/b&gt;"_s, PrettyOSDText(u"message"_s));

}

// The pretty OSD is also shown when notifications are disabled and the song is shown again, like with the global shortcut.
TEST(OSDBaseTest, SummaryAndMessageEscapedWhenDisabled) {

  Settings s;
  s.beginGroup(OSDSettings::kSettingsGroup);
  s.setValue(OSDSettings::kType, static_cast<int>(OSDSettings::Type::Disabled));
  s.setValue(OSDSettings::kCustomTextEnabled, false);
  s.endGroup();

  OSDBase osd{SharedPtr<SystemTrayIconInterface>()};
  osd.ReloadSettings();
  const Song song = HtmlSong();
  osd.SongChanged(song);
  osd.AlbumCoverLoaded(song, QUrl(), QImage());
  osd.ReshowCurrentSong();

  EXPECT_EQ(u"Artist &amp; Co - &lt;i&gt;Title&lt;/i&gt;"_s, PrettyOSDText(u"summary"_s));
  EXPECT_EQ(u"&lt;b&gt;Album&lt;/b&gt;"_s, PrettyOSDText(u"message"_s));

  s.beginGroup(OSDSettings::kSettingsGroup);
  s.remove(OSDSettings::kType);
  s.remove(OSDSettings::kCustomTextEnabled);
  s.endGroup();

}

// Regression test: the song shown again with the pretty OSD in toggle mode, or with another type of notification, left the pretty OSD to be shown for the next message, so it was shown for the next song after notifications were disabled.
TEST(OSDBaseTest, ShownAgainDoesntShowNextMessageWhenDisabled) {

  Settings s;
  s.beginGroup(OSDSettings::kSettingsGroup);
  s.setValue(OSDSettings::kType, static_cast<int>(OSDSettings::Type::Pretty));
  s.setValue(OSDSettings::kCustomTextEnabled, false);
  s.endGroup();

  OSDBase osd{SharedPtr<SystemTrayIconInterface>()};
  osd.ReloadSettings();

  Song first_song;
  first_song.Init(u"First"_s, u"Artist"_s, u"Album"_s, 123);
  osd.SongChanged(first_song);
  osd.AlbumCoverLoaded(first_song, QUrl(), QImage());

  osd.SetPrettyOSDToggleMode(true);
  osd.ReshowCurrentSong();
  ASSERT_EQ(u"Artist - First"_s, PrettyOSDText(u"summary"_s));
  osd.SetPrettyOSDToggleMode(false);

  // Notifications are disabled, and the next song starts.
  s.beginGroup(OSDSettings::kSettingsGroup);
  s.setValue(OSDSettings::kType, static_cast<int>(OSDSettings::Type::Disabled));
  s.endGroup();
  osd.ReloadSettings();

  Song second_song;
  second_song.Init(u"Second"_s, u"Artist"_s, u"Album"_s, 123);
  osd.SongChanged(second_song);
  osd.AlbumCoverLoaded(second_song, QUrl(), QImage());

  EXPECT_EQ(u"Artist - First"_s, PrettyOSDText(u"summary"_s));

  // Showing the song again still shows it when notifications are disabled.
  osd.ReshowCurrentSong();
  EXPECT_EQ(u"Artist - Second"_s, PrettyOSDText(u"summary"_s));

  s.beginGroup(OSDSettings::kSettingsGroup);
  s.remove(OSDSettings::kType);
  s.remove(OSDSettings::kCustomTextEnabled);
  s.endGroup();

}

// The paused, stopped and volume messages are escaped for the pretty OSD like the song.
TEST(OSDBaseTest, PausedStoppedAndVolumeEscapedForPrettyOSD) {

  Settings s;
  s.beginGroup(OSDSettings::kSettingsGroup);
  s.setValue(OSDSettings::kType, static_cast<int>(OSDSettings::Type::Pretty));
  s.setValue(OSDSettings::kCustomTextEnabled, false);
  s.setValue(OSDSettings::kShowOnPausePlayback, true);
  s.setValue(OSDSettings::kShowOnVolumeChange, true);
  s.endGroup();
  const QScopeGuard remove_settings([]() {
    Settings settings;
    settings.beginGroup(OSDSettings::kSettingsGroup);
    settings.remove(OSDSettings::kType);
    settings.remove(OSDSettings::kCustomTextEnabled);
    settings.remove(OSDSettings::kShowOnPausePlayback);
    settings.remove(OSDSettings::kShowOnVolumeChange);
    settings.endGroup();
  });

  OSDBase osd{SharedPtr<SystemTrayIconInterface>()};
  osd.ReloadSettings();
  const Song song = HtmlSong();
  osd.SongChanged(song);
  osd.AlbumCoverLoaded(song, QUrl(), QImage());
  EXPECT_EQ(u"Artist &amp; Co - &lt;i&gt;Title&lt;/i&gt;"_s, PrettyOSDText(u"summary"_s));
  EXPECT_EQ(u"&lt;b&gt;Album&lt;/b&gt;"_s, PrettyOSDText(u"message"_s));

  osd.Paused();
  EXPECT_EQ(u"Artist &amp; Co - &lt;i&gt;Title&lt;/i&gt;"_s, PrettyOSDText(u"summary"_s));
  EXPECT_EQ(u"Paused"_s, PrettyOSDText(u"message"_s));

  osd.VolumeChanged(50);
  EXPECT_EQ(u"Volume 50%"_s, PrettyOSDText(u"message"_s));

  osd.Stopped();
  EXPECT_EQ(u"Artist &amp; Co - &lt;i&gt;Title&lt;/i&gt;"_s, PrettyOSDText(u"summary"_s));
  EXPECT_EQ(u"Stopped"_s, PrettyOSDText(u"message"_s));

}

#if defined(HAVE_DBUS) && !defined(Q_OS_MACOS)

// Records the native notification instead of showing it, like a D-Bus notification server which supports markup.
class NativeOSD : public OSDBase {
 public:
  NativeOSD() : OSDBase(SharedPtr<SystemTrayIconInterface>()) {}

  bool SupportsNativeNotifications() const override { return true; }
  bool NativeNotificationsSupportMarkup() const override { return true; }

  QString summary_;
  QString message_;
  QString icon_;
  QImage image_;

 private:
  void ShowMessageNative(const QString &summary, const QString &message, const QString &icon, const QImage &image) override {
    summary_ = summary;
    message_ = message;
    icon_ = icon;
    image_ = image;
  }

};

// Records the native notification, where the pretty OSD is not supported, like on Wayland without layer shell.
class NativeOSDWithoutPrettyOSD : public NativeOSD {
 public:
  bool SupportsOSDPretty() const override { return false; }
};

// Returns true when a pretty OSD is shown.
bool PrettyOSDShown() {

  const QList<QWidget*> widgets = QApplication::topLevelWidgets();
  for (QWidget *widget : widgets) {
    if (qobject_cast<OSDPretty*>(widget) && widget->isVisible()) return true;
  }

  return false;

}

// Regression test: the pretty OSD was toggled with the global shortcut also where it's not supported, the song is shown with the configured type of notification instead.
TEST(OSDBaseTest, ToggledPrettyOSDNotShownWhereNotSupported) {

  NativeOSDWithoutPrettyOSD osd;
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  osd.SongChanged(song);
  osd.AlbumCoverLoaded(song, QUrl(), QImage());
  osd.summary_.clear();

  osd.SetPrettyOSDToggleMode(true);
  osd.ReshowCurrentSong();

  EXPECT_FALSE(PrettyOSDShown());
  EXPECT_EQ(u"Artist - Title"_s, osd.summary_);

}

// Regression test: with notifications disabled, the global shortcut showed the pretty OSD also where it's not supported, the song is shown with another type of notification instead.
TEST(OSDBaseTest, ForcedOSDNotShownAsPrettyOSDWhereNotSupported) {

  {
    Settings s;
    s.beginGroup(OSDSettings::kSettingsGroup);
    s.setValue(OSDSettings::kType, static_cast<int>(OSDSettings::Type::Disabled));
    s.setValue(OSDSettings::kCustomTextEnabled, false);
    s.endGroup();
  }
  const QScopeGuard remove_settings([]() {
    Settings s;
    s.remove(QLatin1String(OSDSettings::kSettingsGroup));
  });

  NativeOSDWithoutPrettyOSD osd;
  osd.ReloadSettings();
  Song song;
  song.Init(u"Title"_s, u"Artist & Co"_s, u"Album"_s, 123);
  osd.SongChanged(song);
  osd.AlbumCoverLoaded(song, QUrl(), QImage());
  EXPECT_TRUE(osd.summary_.isEmpty());

  osd.ReshowCurrentSong();

  EXPECT_FALSE(PrettyOSDShown());
  // The summary of native notifications is plain text.
  EXPECT_EQ(u"Artist & Co - Title"_s, osd.summary_);

}

// Regression test: the new line in the summary of the native notification was replaced with nothing, so the artist and title were shown as one word.
TEST(OSDBaseTest, NewLineInNativeSummaryKeepsWordsApart) {

  NativeOSD osd;
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  osd.ShowPreview(OSDSettings::Type::Native, u"%artist%%newline%%title%"_s, u"%album%%newline%%title%"_s, song);

  EXPECT_EQ(u"Artist Title"_s, osd.summary_);
  EXPECT_EQ(u"Album<br />Title"_s, osd.message_);

}

// Regression test: with the art shown, the paused and stopped notifications of a song without a cover had no icon, instead of the icon of Strawberry.
TEST(OSDBaseTest, PausedAndStoppedWithoutCoverHaveIcon) {

  NativeOSD osd;
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  osd.SongChanged(song);
  osd.AlbumCoverLoaded(song, QUrl(), QImage());

  osd.Paused();
  EXPECT_EQ(u"Paused"_s, osd.message_);
  EXPECT_EQ(u"strawberry"_s, osd.icon_);
  EXPECT_TRUE(osd.image_.isNull());

  osd.Stopped();
  EXPECT_EQ(u"Stopped"_s, osd.message_);
  EXPECT_EQ(u"strawberry"_s, osd.icon_);
  EXPECT_TRUE(osd.image_.isNull());

}

// Regression test: when the playlist finished after playback had already stopped, like after an error, the stopped notification was hidden the next time playback was stopped.
TEST(OSDBaseTest, StoppedShownAfterPlaylistFinishedWhileStopped) {

  NativeOSD osd;
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  osd.SongChanged(song);
  osd.AlbumCoverLoaded(song, QUrl(), QImage());

  // The track can't be played, the player stops, and then finishes the playlist.
  osd.Stopped();
  EXPECT_EQ(u"Stopped"_s, osd.message_);
  osd.PlaylistFinished();
  EXPECT_EQ(u"Playlist finished"_s, osd.message_);
  osd.Stopped();
  EXPECT_EQ(u"Playlist finished"_s, osd.message_);

  Song next_song;
  next_song.Init(u"Next title"_s, u"Artist"_s, u"Album"_s, 123);
  osd.SongChanged(next_song);
  osd.AlbumCoverLoaded(next_song, QUrl(), QImage());
  EXPECT_NE(u"Stopped"_s, osd.message_);

  osd.Stopped();
  EXPECT_EQ(u"Stopped"_s, osd.message_);

}

// The stopped notification which follows the playlist finished notification is not shown.
TEST(OSDBaseTest, StoppedAfterPlaylistFinishedIsNotShown) {

  NativeOSD osd;
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  osd.SongChanged(song);
  osd.AlbumCoverLoaded(song, QUrl(), QImage());

  osd.PlaylistFinished();
  EXPECT_EQ(u"Playlist finished"_s, osd.message_);
  osd.Stopped();
  EXPECT_EQ(u"Playlist finished"_s, osd.message_);

  // The next stop is shown again.
  osd.SongChanged(song);
  osd.AlbumCoverLoaded(song, QUrl(), QImage());
  osd.Stopped();
  EXPECT_EQ(u"Stopped"_s, osd.message_);

}

// Regression test: the paused and stopped notifications had the previous song and its cover, or no title for the first song, until the cover of the playing song was loaded.
TEST(OSDBaseTest, PlayingSongIsShownBeforeCoverIsLoaded) {

  NativeOSDWithoutPrettyOSD osd;
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl(u"https://example.com/1"_s));
  osd.SongChanged(song);
  osd.Paused();
  EXPECT_EQ(u"Artist - Title"_s, osd.summary_);

  QImage image(10, 10, QImage::Format_RGB32);
  image.fill(Qt::red);
  osd.AlbumCoverLoaded(song, QUrl(), image);
  EXPECT_EQ(image, osd.image_);

  Song next_song;
  next_song.Init(u"Next title"_s, u"Artist"_s, u"Album"_s, 123);
  next_song.set_url(QUrl(u"https://example.com/2"_s));
  osd.SongChanged(next_song);
  osd.Paused();
  EXPECT_EQ(u"Paused"_s, osd.message_);
  EXPECT_EQ(u"Artist - Next title"_s, osd.summary_);
  EXPECT_TRUE(osd.image_.isNull());

  osd.summary_.clear();
  osd.ReshowCurrentSong();
  EXPECT_EQ(u"Artist - Next title"_s, osd.summary_);
  EXPECT_TRUE(osd.image_.isNull());

  osd.Stopped();
  EXPECT_EQ(u"Stopped"_s, osd.message_);
  EXPECT_EQ(u"Artist - Next title"_s, osd.summary_);
  EXPECT_TRUE(osd.image_.isNull());

  // The cover is still shown when only the title of the song changed.
  osd.SongChanged(song);
  osd.AlbumCoverLoaded(song, QUrl(), image);
  song.set_title(u"New title"_s);
  osd.SongChanged(song);
  osd.Paused();
  EXPECT_EQ(u"Artist - New title"_s, osd.summary_);
  EXPECT_EQ(image, osd.image_);

}

// Regression test: when the track or disc of the playing song was edited, the notifications had the old track and disc until the song changed.
TEST(OSDBaseTest, EditedMetadataOfPlayingSongIsShown) {

  NativeOSDWithoutPrettyOSD osd;
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  song.set_url(QUrl(u"https://example.com/1"_s));
  song.set_track(1);
  osd.SongChanged(song);

  // The song is edited while the cover is loaded.
  Song edited_song = song;
  edited_song.set_track(2);
  osd.SongMetadataChanged(edited_song);
  QImage image(10, 10, QImage::Format_RGB32);
  image.fill(Qt::red);
  osd.AlbumCoverLoaded(song, QUrl(), image);
  EXPECT_EQ(u"Album, track 2"_s, osd.message_);

  // The change itself is not shown, and the cover is kept.
  osd.message_.clear();
  edited_song.set_track(3);
  osd.SongMetadataChanged(edited_song);
  EXPECT_TRUE(osd.message_.isEmpty());
  osd.ReshowCurrentSong();
  EXPECT_EQ(u"Album, track 3"_s, osd.message_);
  EXPECT_EQ(image, osd.image_);

  // Another song is ignored, also when playback is stopped.
  Song other_song = song;
  other_song.set_url(QUrl(u"https://example.com/2"_s));
  other_song.set_title(u"Other title"_s);
  osd.SongMetadataChanged(other_song);
  osd.Paused();
  EXPECT_EQ(u"Artist - Title"_s, osd.summary_);
  osd.Stopped();
  osd.SongMetadataChanged(edited_song);
  osd.ReshowCurrentSong();
  EXPECT_TRUE(osd.summary_.isEmpty());

}

// Regression test: when a radio stream was started again after the playlist finished, it was taken for a title change, so it was not shown when notifications for title changes are turned off.
TEST(OSDBaseTest, RadioStreamStartedAgainAfterPlaylistFinishedIsShown) {

  const auto remove_settings = qScopeGuard([]() {
    Settings s;
    s.beginGroup(OSDSettings::kSettingsGroup);
    s.remove(QString());
    s.endGroup();
  });
  {
    Settings s;
    s.beginGroup(OSDSettings::kSettingsGroup);
    s.setValue(OSDSettings::kShowOnStreamTitleChange, false);
    s.endGroup();
  }

  NativeOSDWithoutPrettyOSD osd;
  osd.ReloadSettings();

  Song song(Song::Source::RadioParadise);
  song.set_url(QUrl(u"https://example.com/radio"_s));
  song.set_title(u"Station"_s);
  song.set_valid(true);
  osd.SongChanged(song);
  osd.AlbumCoverLoaded(song, QUrl(), QImage());
  EXPECT_EQ(u"Station"_s, osd.summary_);

  // A title change is not shown.
  song.set_title(u"Stream title"_s);
  osd.SongChanged(song);
  osd.AlbumCoverLoaded(song, QUrl(), QImage());
  EXPECT_EQ(u"Station"_s, osd.summary_);

  osd.PlaylistFinished();
  osd.Stopped();
  EXPECT_EQ(u"Playlist finished"_s, osd.message_);

  song.set_title(u"Station"_s);
  osd.SongChanged(song);
  osd.AlbumCoverLoaded(song, QUrl(), QImage());
  EXPECT_EQ(u"Station"_s, osd.summary_);

}

// With a cover, the paused and stopped notifications have the cover.
TEST(OSDBaseTest, PausedAndStoppedWithCoverHaveCover) {

  NativeOSD osd;
  Song song;
  song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
  QImage image(10, 10, QImage::Format_RGB32);
  image.fill(Qt::red);
  osd.SongChanged(song);
  osd.AlbumCoverLoaded(song, QUrl(), image);

  osd.Paused();
  EXPECT_EQ(u"Paused"_s, osd.message_);
  EXPECT_EQ(image, osd.image_);

  osd.Stopped();
  EXPECT_EQ(u"Stopped"_s, osd.message_);
  EXPECT_EQ(image, osd.image_);

}

#endif

}  // namespace
