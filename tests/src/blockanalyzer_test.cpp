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

#include <vector>

#include <QColor>
#include <QImage>
#include <QList>
#include <QPainter>
#include <QPalette>
#include <QRgb>
#include <QSet>
#include <QTest>

#include "analyzer/blockanalyzer.h"

namespace {

class TestBlockAnalyzer : public BlockAnalyzer {
 public:
  TestBlockAnalyzer() : BlockAnalyzer(nullptr) {}

  // Draws a new frame for a spectrum with the value in all bands.
  QImage DrawFrame(const float value) {

    QImage image(size() * devicePixelRatioF(), QImage::Format_RGB32);
    image.setDevicePixelRatio(devicePixelRatioF());
    QPainter painter(&image);
    analyze(painter, std::vector<float>(128, value), true);
    painter.end();
    return image;

  }

  // The row of the top of the first bar, which has the color of the top bar.
  int FirstBarRow(const QImage &image) const {

    const QColor top_bar_color = EnsureContrast(palette().color(QPalette::Active, QPalette::Window), palette().color(QPalette::Active, QPalette::Highlight));
    const int rows = (height() + 1) / 3;
    for (int row = 0; row < rows; ++row) {
      if (image.pixel(1, row * 3) == top_bar_color.rgb()) return row;
    }

    return rows;

  }

  using BlockAnalyzer::framerateChanged;
};

}  // namespace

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

// Regression test: the width of the bars was rounded up to device pixels with fractional scaling, so with wide columns, some bars covered the space to the next bar.
TEST(BlockAnalyzerTest, BarsHaveSameWidthAsBackgroundWithDevicePixels) {

  for (const int width : { 1279, 1500, 1920, 2300, 2560, 3000 }) {
    TestBlockAnalyzer analyzer;
    analyzer.SetScaling(true);
    analyzer.resize(width, 59);
    analyzer.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

    // Wait until the bars have fallen and faded, then there's only the background.
    for (int frame = 0; frame < 400; ++frame) {
      analyzer.DrawFrame(0.0F);
    }
    const QImage background_image = analyzer.DrawFrame(0.0F);
    const QImage image = analyzer.DrawFrame(1.0F);
    const QRgb window_color = analyzer.palette().color(QPalette::Window).rgb();

    // A row of blocks in the middle.
    const int y = static_cast<int>(31 * image.devicePixelRatio());
    int spaces = 0;
    for (int x = 0; x < image.width(); ++x) {
      SCOPED_TRACE(testing::Message() << "Width " << width << " pixel " << x);
      const bool space = background_image.pixel(x, y) == window_color;
      ASSERT_EQ(space, image.pixel(x, y) == window_color);
      if (!space) {
        ASSERT_NE(background_image.pixel(x, y), image.pixel(x, y));
      }
      if (space && x > 0 && background_image.pixel(x - 1, y) != window_color) ++spaces;
    }
    EXPECT_GE(spaces, 213);
  }

}

// Regression test: the rows of the bars and the background were rounded differently to device pixels with fractional scaling, so some rows of the bars were one pixel off.
TEST(BlockAnalyzerTest, BarsHaveSameRowsAsBackgroundWithDevicePixels) {

  for (const int height : { 36, 48, 59, 60, 61, 80 }) {
    TestBlockAnalyzer analyzer;
    analyzer.resize(200, height);
    analyzer.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

    // Wait until the bars have fallen and faded, then there's only the background.
    for (int frame = 0; frame < 400; ++frame) {
      analyzer.DrawFrame(0.0F);
    }
    const QImage background_image = analyzer.DrawFrame(0.0F);
    const QImage bar_image = analyzer.DrawFrame(1.0F);
    // The bar has fallen a few rows, and the fade bar is shown above it.
    QImage fade_image;
    for (int frame = 0; frame < 6; ++frame) {
      fade_image = analyzer.DrawFrame(0.0F);
    }
    const QRgb window_color = analyzer.palette().color(QPalette::Window).rgb();

    int spaces = 0;
    for (int y = 0; y < background_image.height(); ++y) {
      SCOPED_TRACE(testing::Message() << "Height " << height << " pixel " << y);
      const bool space = background_image.pixel(1, y) == window_color;
      ASSERT_EQ(space, bar_image.pixel(1, y) == window_color);
      ASSERT_EQ(space, fade_image.pixel(1, y) == window_color);
      if (!space) {
        ASSERT_NE(background_image.pixel(1, y), bar_image.pixel(1, y));
      }
      if (space && y > 0 && background_image.pixel(1, y - 1) != window_color) ++spaces;
    }
    EXPECT_GE(spaces, (height / 3) - 1);
  }

}

// Regression test: a bar moved more than one row for each frame with a low framerate, so it could fall one row below the spectrum, and went up again with the next frame.
TEST(BlockAnalyzerTest, BarDoesNotFallBelowSpectrum) {

  for (const int framerate : { 20, 25, 30, 60 }) {
    TestBlockAnalyzer analyzer;
    analyzer.ChangeTimeout(1000 / framerate);
    analyzer.resize(200, 59);
    analyzer.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));
    analyzer.framerateChanged();

    // The bar falls from the top to each of the rows.
    QSet<int> spectrum_rows;
    for (int i = 0; i < 100; ++i) {
      SCOPED_TRACE(testing::Message() << "Framerate " << framerate << " value " << i);
      const float value = static_cast<float>(i) / 100.0F;
      ASSERT_EQ(0, analyzer.FirstBarRow(analyzer.DrawFrame(1.0F)));
      QList<int> rows;
      for (int frame = 0; frame < 40; ++frame) {
        rows << analyzer.FirstBarRow(analyzer.DrawFrame(value));
      }
      for (int frame = 1; frame < rows.count(); ++frame) {
        ASSERT_GE(rows.at(frame), rows.at(frame - 1)) << "Frame " << frame;
      }
      spectrum_rows << rows.last();
    }
    EXPECT_GT(spectrum_rows.count(), 15);
  }

}

// Regression test: the fade bars faded the same amount for each frame, so they faded three times as fast with 60 fps as with 20 fps.
TEST(BlockAnalyzerTest, FadeTimeIsSameWithAllFramerates) {

  int default_fade_time = 0;
  for (const int framerate : { 25, 20, 30, 60 }) {
    SCOPED_TRACE(framerate);
    TestBlockAnalyzer analyzer;
    analyzer.ChangeTimeout(1000 / framerate);
    analyzer.resize(200, 59);
    analyzer.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));
    analyzer.framerateChanged();

    // The bars start at the top, the first row has the color of the background when they have fallen and faded.
    for (int frame = 0; frame < 400; ++frame) {
      analyzer.DrawFrame(0.0F);
    }
    const QColor background_color = analyzer.DrawFrame(0.0F).pixelColor(1, 1);
    analyzer.DrawFrame(1.0F);
    int fade_time = 0;
    for (int frame = 1; frame < 500; ++frame) {
      if (analyzer.DrawFrame(0.0F).pixelColor(1, 1) != background_color) {
        fade_time = frame * analyzer.timeout();
      }
    }
    if (framerate == 25) {
      default_fade_time = fade_time;
      EXPECT_GT(default_fade_time, 1000);
    }
    EXPECT_NEAR(default_fade_time, fade_time, 100);
  }

}
