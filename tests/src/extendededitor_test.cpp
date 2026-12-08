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
#include <QWidget>
#include <QTest>

#include "widgets/lineedit.h"

namespace {

// Regression test: the reset button was only counted when it could be seen, so it was not counted when the editor was hidden, like in a tab which is not shown.
TEST(ExtendedEditorTest, ResetButtonOfHiddenEditor) {

  // An editor in a widget which is shown.
  QWidget shown_parent;
  LineEdit *shown_editor = new LineEdit(&shown_parent);
  shown_parent.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&shown_parent));
  const QString style_sheet_without_reset_button = shown_editor->styleSheet();
  shown_editor->set_reset_button(true);
  ASSERT_TRUE(shown_editor->has_reset_button());
  const QString style_sheet_with_reset_button = shown_editor->styleSheet();
  ASSERT_NE(style_sheet_without_reset_button, style_sheet_with_reset_button);

  // The same editor in a widget which is not shown.
  QWidget hidden_parent;
  LineEdit *hidden_editor = new LineEdit(&hidden_parent);
  hidden_editor->set_reset_button(true);
  EXPECT_TRUE(hidden_editor->has_reset_button());
  EXPECT_EQ(style_sheet_with_reset_button, hidden_editor->styleSheet());

  hidden_editor->set_reset_button(false);
  EXPECT_FALSE(hidden_editor->has_reset_button());
  EXPECT_EQ(style_sheet_without_reset_button, hidden_editor->styleSheet());

}

}  // namespace
