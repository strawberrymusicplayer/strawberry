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

#include <QApplication>
#include <QColor>
#include <QLabel>
#include <QPalette>
#include <QScopeGuard>
#include <QString>

#include "dialogs/aboutdialog.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// Regression test: the color of the links was set when the dialog was created, so after changing to a dark theme, the links were black on a dark background.
TEST(AboutDialogTest, LinkColorChangesWithPalette) {

  const QPalette original_palette = QApplication::palette();
  const auto restore_palette = qScopeGuard([&original_palette]() { QApplication::setPalette(original_palette); });

  AboutDialog dialog;
  dialog.show();
  QLabel *label = dialog.findChild<QLabel*>(u"label_text"_s);
  ASSERT_TRUE(label);

  for (const QColor &text_color : {QColor(16, 16, 16), QColor(238, 238, 238)}) {
    QPalette palette = original_palette;
    palette.setColor(QPalette::Text, text_color);
    QApplication::setPalette(palette);
    QCoreApplication::processEvents();
    const QString text = label->text();
    const QString style = u"<a style=\"color:%1;\""_s.arg(text_color.name());
    EXPECT_GT(text.count(style), 0) << text.toStdString();
    EXPECT_EQ(text.count("<a "_L1), text.count(style)) << text.toStdString();
  }

}

}  // namespace
