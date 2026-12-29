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

#include <QWidget>
#include <QLineEdit>
#include <QTest>

#include "widgets/searchfield.h"

namespace {

// Regression test: SearchField hid QWidget::setFocus() instead of using a focus proxy, so the line edit didn't get the focus when it was given to the search field as a QWidget, like by Qt itself.
TEST(SearchFieldTest, FocusGoesToLineEdit) {

  QWidget window;
  SearchField *search_field = new SearchField(&window);
  window.show();
  window.activateWindow();
  ASSERT_TRUE(QTest::qWaitForWindowActive(&window));

  QLineEdit *line_edit = search_field->findChild<QLineEdit*>();
  ASSERT_NE(nullptr, line_edit);

  QWidget *widget = search_field;
  widget->setFocus(Qt::OtherFocusReason);
  EXPECT_TRUE(line_edit->hasFocus());
  EXPECT_TRUE(widget->hasFocus());

}

}  // namespace
