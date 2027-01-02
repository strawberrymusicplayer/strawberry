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

#include <QDialog>
#include <QShowEvent>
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

// Counts the show events which are not from the window system.
class TestDialog : public QDialog {
 public:
  int show_events = 0;

 protected:
  void showEvent(QShowEvent *e) override {
    if (!e->spontaneous()) ++show_events;
    QDialog::showEvent(e);
  }
};

// Regression test: with Qt 6.8 to 6.10 an open dialog got another show event, so the settings were loaded again when the open settings dialog was activated, and changes which were not saved were lost.
TEST(ScreenUtilsTest, ShowAndActivateWindowDoesNotShowOpenDialogAgain) {

  TestDialog dialog;
  Utilities::ShowAndActivateWindow(&dialog);
  ASSERT_TRUE(QTest::qWaitForWindowActive(&dialog));
  EXPECT_EQ(1, dialog.show_events);

  Utilities::ShowAndActivateWindow(&dialog);
  EXPECT_EQ(1, dialog.show_events);

  dialog.showMinimized();
  ASSERT_TRUE(dialog.isMinimized());
  const int show_events = dialog.show_events;
  Utilities::ShowAndActivateWindow(&dialog);
  EXPECT_FALSE(dialog.isMinimized());
  EXPECT_EQ(show_events, dialog.show_events);

  // A closed dialog is shown again.
  dialog.close();
  Utilities::ShowAndActivateWindow(&dialog);
  EXPECT_TRUE(dialog.isVisible());
  EXPECT_EQ(show_events + 1, dialog.show_events);

}

}  // namespace
