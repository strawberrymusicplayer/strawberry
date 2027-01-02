/*
 * Strawberry Music Player
 * Copyright 2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include "gtest_include.h"

#include <QWidget>
#include <QTest>

#include "utilities/screenutils.h"

namespace {

// Regression test: dialogs which were open already, but minimized, were not restored when they were opened again from the menu.
TEST(ScreenUtilsTest, ShowAndActivateWindowRestoresMinimizedWindow) {

  QWidget other_window;
  other_window.show();

  // The window isn't open yet.
  QWidget window;
  Utilities::ShowAndActivateWindow(&window);
  EXPECT_TRUE(window.isVisible());
  EXPECT_TRUE(QTest::qWaitForWindowActive(&window));

  // The window is minimized, it is maximized again if it was before.
  for (const bool maximized : {false, true}) {
    SCOPED_TRACE(maximized);
    window.setWindowState(maximized ? Qt::WindowMaximized : Qt::WindowNoState);
    window.setWindowState(window.windowState() | Qt::WindowMinimized);
    other_window.activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(&other_window));
    ASSERT_TRUE(window.isMinimized());

    Utilities::ShowAndActivateWindow(&window);
    EXPECT_FALSE(window.isMinimized());
    EXPECT_EQ(maximized, window.isMaximized());
    EXPECT_TRUE(QTest::qWaitForWindowActive(&window));
  }

}

}  // namespace
