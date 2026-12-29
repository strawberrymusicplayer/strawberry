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

#include "config.h"

#include "gtest_include.h"

#include <QWidget>
#include <QByteArray>
#include <QColor>
#include <QFile>
#include <QIODevice>
#include <QList>
#include <QMetaEnum>
#include <QPalette>
#include <QString>
#include <QTemporaryDir>

#include "core/stylesheetloader.h"

using namespace Qt::Literals::StringLiterals;

// Regression test: the name of a role was replaced in the names of the roles starting with it, so %palette-windowtext was replaced with the color of the window followed by "text".
TEST(StyleSheetLoaderTest, ReplacesWholeRoleNames) {

  const QList<QPalette::ColorRole> roles = QList<QPalette::ColorRole>() << QPalette::Window << QPalette::WindowText << QPalette::Base << QPalette::AlternateBase << QPalette::ToolTipBase << QPalette::ToolTipText << QPalette::Text << QPalette::Button << QPalette::ButtonText << QPalette::BrightText << QPalette::Light << QPalette::Midlight << QPalette::Dark << QPalette::Mid << QPalette::Shadow << QPalette::Highlight << QPalette::HighlightedText << QPalette::Link << QPalette::LinkVisited;

  // Each role has its own color.
  QPalette palette;
  for (const QPalette::ColorRole role : roles) {
    palette.setColor(role, QColor(100, 100, 50 + static_cast<int>(role)));
  }

  QTemporaryDir temp_dir;
  ASSERT_TRUE(temp_dir.isValid());

  for (const QPalette::ColorRole role : roles) {
    const QByteArray name = QByteArray(QMetaEnum::fromType<QPalette::ColorRole>().valueToKey(role)).toLower();
    const QString filename = temp_dir.filePath(QString::fromLatin1(name) + u".css"_s);
    QFile file(filename);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.write("QLabel { color: %palette-" + name + "; background-color: %palette-" + name + "-lighter; border-color: %palette-" + name + "-darker; }");
    file.close();

    QWidget widget;
    widget.setPalette(palette);
    StyleSheetLoader loader;
    loader.SetStyleSheet(&widget, filename);

    const QColor color = palette.color(role);
    EXPECT_EQ(u"QLabel { color: %1; background-color: %2; border-color: %3; }"_s.arg(color.name(), color.lighter().name(), color.darker().name()), widget.styleSheet()) << name.toStdString();
  }

}
