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

#include <QtGlobal>
#include <QString>
#include <QStringList>
#include <QFont>
#include <QImage>
#include <QTest>
#include <QScopeGuard>

#include "widgets/freespacebar.h"

#include "devicepixels.h"

namespace {

// The height of the bar and the space between the bar and the labels, like in FreeSpaceBar.
constexpr int kBarHeight = 20;
constexpr int kLabelBoxPadding = 4;

// Regression test: the reflection of the bar was drawn on an image without device pixels, so it was scaled up on high DPI screens.
TEST(FreeSpaceBarTest, ReflectionIsDrawnWithDevicePixels) {

  FreeSpaceBar bar;
  bar.set_total_bytes(1000);
  bar.set_free_bytes(400);
  bar.resize(300, bar.sizeHint().height());
  bar.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&bar));
  const int device_pixel_ratio = WholeDevicePixelRatio(bar);
  if (device_pixel_ratio == 0) GTEST_SKIP() << "Needs a whole device pixel ratio above 1, like with QT_SCALE_FACTOR=2.";

  // Between the bar and the labels, only the reflection is drawn, except for the border of the bar in the first row.
  const QImage image = bar.grab().toImage();
  const QImage reflection = image.copy(0, (kBarHeight + 1) * device_pixel_ratio, image.width(), (kLabelBoxPadding - 1) * device_pixel_ratio);

  EXPECT_TRUE(HasDetailWithinPixels(reflection, device_pixel_ratio));

}

QStringList *g_warnings = nullptr;

void WarningHandler(const QtMsgType type, const QMessageLogContext &context, const QString &message) {

  Q_UNUSED(context)

  if (g_warnings && type == QtWarningMsg) g_warnings->append(message);

}

// Regression test: the small font was one point smaller than the font of the widget, but a font sized in pixels has no point size, so the point size was set to -2, which Qt warned about each time the bar was drawn.
TEST(FreeSpaceBarTest, SmallFontWithPixelSize) {

  FreeSpaceBar bar;
  QFont font = bar.font();
  font.setPixelSize(14);
  bar.setFont(font);
  bar.set_total_bytes(1000);
  bar.set_free_bytes(400);
  bar.resize(300, bar.sizeHint().height());

  QStringList warnings;
  g_warnings = &warnings;
  const QtMessageHandler previous_handler = qInstallMessageHandler(WarningHandler);
  const QScopeGuard restore_handler([previous_handler]() {
    qInstallMessageHandler(previous_handler);
    g_warnings = nullptr;
  });

  const QImage image = bar.grab().toImage();
  ASSERT_FALSE(image.isNull());

  EXPECT_TRUE(warnings.isEmpty()) << warnings.join(u'\n').toStdString();

}

}  // namespace
