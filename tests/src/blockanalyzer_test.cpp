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

#include <QColor>

#include "analyzer/blockanalyzer.h"

// Regression test: QColor::fromHsv() doesn't wrap a hue of 360 or more around, it returns an invalid color, so with a window color with a hue of 240 or more, like blue, purple and magenta themes, the fade bars faded to black.
TEST(BlockAnalyzerTest, FadeBarColorWrapsHueAround) {

  const QColor fade_bar_color = BlockAnalyzer::FadeBarColor(QColor::fromHsv(250, 150, 200));

  EXPECT_TRUE(fade_bar_color.isValid());
  EXPECT_EQ(10, fade_bar_color.hsvHue());
  EXPECT_EQ(150, fade_bar_color.hsvSaturation());
  EXPECT_EQ(133, fade_bar_color.value());

}

TEST(BlockAnalyzerTest, FadeBarColorHasOppositeHue) {

  const QColor fade_bar_color = BlockAnalyzer::FadeBarColor(QColor::fromHsv(100, 150, 200));

  EXPECT_TRUE(fade_bar_color.isValid());
  EXPECT_EQ(220, fade_bar_color.hsvHue());

}

TEST(BlockAnalyzerTest, FadeBarColorOfGrayIsGray) {

  const QColor fade_bar_color = BlockAnalyzer::FadeBarColor(QColor(120, 120, 120));

  EXPECT_TRUE(fade_bar_color.isValid());
  EXPECT_EQ(QColor(80, 80, 80), fade_bar_color.toRgb());

}

// Regression test: the hue of the foreground color was increased without wrapping it around, so with a highlight color with a hue near the end of the color wheel, like pink, on a dark window, QColor::fromHsv() returned an invalid color, and the top bars were black.
TEST(BlockAnalyzerTest, EnsureContrastWrapsHueAround) {

  const QColor color = BlockAnalyzer::EnsureContrast(QColor::fromHsv(300, 50, 30), QColor::fromHsv(330, 150, 150));

  EXPECT_TRUE(color.isValid());
  EXPECT_EQ(15, color.hsvHue());
  EXPECT_EQ(255, color.hsvSaturation());
  EXPECT_EQ(150, color.value());

}

TEST(BlockAnalyzerTest, EnsureContrastKeepsColorWithEnoughContrast) {

  const QColor fg = QColor::fromHsv(200, 150, 250);

  EXPECT_EQ(fg, BlockAnalyzer::EnsureContrast(QColor::fromHsv(200, 150, 30), fg));

}
