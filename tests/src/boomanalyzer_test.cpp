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

#include <algorithm>
#include <initializer_list>

#include <QColor>
#include <QCoreApplication>
#include <QImage>
#include <QPalette>
#include <QRgb>
#include <QSize>
#include <QTest>
#include <QWidget>

#include "analyzer/boomanalyzer.h"
#include "analyzer/turbineanalyzer.h"

namespace {

// Sets the heights of the bars, and returns the canvas, which the analyzer shows while paused.
template <typename Analyzer>
class TestAnalyzer : public Analyzer {
 public:
  TestAnalyzer() : Analyzer(nullptr) {}

  void SetFirstBar(const double bar_height, const double peak_height) {
    Analyzer::bar_height_[0] = bar_height;
    Analyzer::peak_height_[0] = peak_height;
  }

  void SetAllBars(const double bar_height, const double peak_height) {
    std::fill(Analyzer::bar_height_.begin(), Analyzer::bar_height_.end(), bar_height);
    std::fill(Analyzer::peak_height_.begin(), Analyzer::peak_height_.end(), peak_height);
  }

  int Bars() const { return Analyzer::bands_; }
  int ColumnWidth() const { return Analyzer::column_width_; }

  QImage Canvas() const { return Analyzer::canvas_.toImage(); }

  // Updates the heights for a spectrum with the value in all bands.
  void UpdateHeights(const float value) {

    std::fill(Analyzer::scope_.begin(), Analyzer::scope_.end(), value);
    Analyzer::UpdateHeights();

  }

  double BarHeight(const float value) const { return Analyzer::BarHeight(value); }
  double FirstBarHeight() const { return Analyzer::bar_height_[0]; }
  double FirstPeakHeight() const { return Analyzer::peak_height_[0]; }
  double BarFallSpeed() const { return Analyzer::kBarFallSpeed; }
};

// Returns true when the image has a pixel which isn't the color.
bool HasOtherColor(const QImage &image, const QColor &color) {

  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      if (image.pixelColor(x, y).rgb() != color.rgb()) return true;
    }
  }

  return false;

}

// Regression test: when the palette changed, the canvas was only filled with the background color, so while paused, the analyzer showed no bars until playback continued.
template <typename Analyzer>
void CheckBarsKeptWhenPaletteChanges() {

  TestAnalyzer<Analyzer> analyzer;
  analyzer.resize(200, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  analyzer.SetFirstBar(20, 30);

  QPalette palette = analyzer.palette();
  palette.setColor(QPalette::Window, QColor(0x20, 0x20, 0x40));
  palette.setColor(QPalette::Highlight, Qt::red);
  analyzer.setPalette(palette);

  const QImage canvas = analyzer.Canvas();
  ASSERT_FALSE(canvas.isNull());
  EXPECT_TRUE(HasOtherColor(canvas, palette.color(QPalette::Window)));
  // The background has the color of the new palette.
  EXPECT_EQ(palette.color(QPalette::Window).rgb(), canvas.pixelColor(canvas.width() - 1, 0).rgb());

}

// Regression test: when the analyzer was resized, the new canvas was only filled with the background color, so while paused, the analyzer showed no bars until playback continued.
template <typename Analyzer>
void CheckBarsKeptWhenResized() {

  TestAnalyzer<Analyzer> analyzer;
  analyzer.resize(200, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  analyzer.SetFirstBar(20, 30);
  analyzer.resize(300, 100);
  QCoreApplication::sendPostedEvents();

  const QImage canvas = analyzer.Canvas();
  ASSERT_EQ(QSize(300, 100), canvas.size());
  EXPECT_TRUE(HasOtherColor(canvas, analyzer.palette().color(QPalette::Window)));

}

// The bar and the peak go up to the height of the spectrum, then the bar falls at the same speed, and the peak falls faster and faster, but not below the bar.
template <typename Analyzer>
void CheckBarsRiseAndFall() {

  TestAnalyzer<Analyzer> analyzer;
  analyzer.resize(200, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  const double height = analyzer.BarHeight(1.0F);
  ASSERT_GT(height, 10.0);
  analyzer.UpdateHeights(1.0F);
  EXPECT_DOUBLE_EQ(height, analyzer.FirstBarHeight());
  EXPECT_DOUBLE_EQ(height, analyzer.FirstPeakHeight());

  double previous_peak_fall = 0.0;
  for (int frame = 1; frame <= 5; ++frame) {
    const double previous_peak_height = analyzer.FirstPeakHeight();
    analyzer.UpdateHeights(0.0F);
    EXPECT_DOUBLE_EQ(height - (frame * analyzer.BarFallSpeed()), analyzer.FirstBarHeight());
    const double peak_fall = previous_peak_height - analyzer.FirstPeakHeight();
    EXPECT_GT(peak_fall, previous_peak_fall);
    EXPECT_GE(analyzer.FirstPeakHeight(), analyzer.FirstBarHeight());
    previous_peak_fall = peak_fall;
  }

  // A bar which rises, but stays below the peak, doesn't stop the peak from falling, but the peak doesn't fall below the bar.
  // The value is found for a bar which is a bit lower than the peak, less than it falls in a frame.
  const double peak_height = analyzer.FirstPeakHeight();
  float low_value = 0.0F;
  float high_value = 1.0F;
  for (int i = 0; i < 100; ++i) {
    const float value = (low_value + high_value) / 2.0F;
    if (analyzer.BarHeight(value) < peak_height - 0.005) {
      low_value = value;
    }
    else {
      high_value = value;
    }
  }
  const double rising_bar_height = analyzer.BarHeight(low_value);
  ASSERT_GT(rising_bar_height, analyzer.FirstBarHeight());
  ASSERT_GT(rising_bar_height, peak_height - 0.01);
  ASSERT_LT(rising_bar_height, peak_height);
  analyzer.UpdateHeights(low_value);
  EXPECT_DOUBLE_EQ(rising_bar_height, analyzer.FirstBarHeight());
  EXPECT_DOUBLE_EQ(rising_bar_height, analyzer.FirstPeakHeight());

  // A higher value moves the bar and the peak up again.
  analyzer.UpdateHeights(1.0F);
  EXPECT_DOUBLE_EQ(height, analyzer.FirstBarHeight());
  EXPECT_DOUBLE_EQ(height, analyzer.FirstPeakHeight());

  // The bar falls to the bottom, and the peak doesn't fall below it.
  for (int frame = 0; frame < 200; ++frame) {
    analyzer.UpdateHeights(0.0F);
  }
  EXPECT_EQ(0.0, analyzer.FirstBarHeight());
  EXPECT_EQ(0.0, analyzer.FirstPeakHeight());

}

// Regression test: a bar fell below the spectrum and went up again with the next frame, so the bars flickered when the level didn't change.
template <typename Analyzer>
void CheckBarIsSteadyWithSameLevel() {

  TestAnalyzer<Analyzer> analyzer;
  analyzer.resize(200, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  const double height = analyzer.BarHeight(0.5F);
  ASSERT_GT(height, 10.0);
  for (int frame = 0; frame < 5; ++frame) {
    analyzer.UpdateHeights(0.5F);
    EXPECT_DOUBLE_EQ(height, analyzer.FirstBarHeight());
    EXPECT_DOUBLE_EQ(height, analyzer.FirstPeakHeight());
  }

  // A bar which falls stops at the spectrum.
  const double lower_height = height - (analyzer.BarFallSpeed() * 1.5);
  float low_value = 0.0F;
  float high_value = 0.5F;
  for (int i = 0; i < 100; ++i) {
    const float value = (low_value + high_value) / 2.0F;
    if (analyzer.BarHeight(value) < lower_height) {
      low_value = value;
    }
    else {
      high_value = value;
    }
  }
  analyzer.UpdateHeights(high_value);
  EXPECT_DOUBLE_EQ(height - analyzer.BarFallSpeed(), analyzer.FirstBarHeight());
  for (int frame = 0; frame < 5; ++frame) {
    analyzer.UpdateHeights(high_value);
    EXPECT_DOUBLE_EQ(analyzer.BarHeight(high_value), analyzer.FirstBarHeight());
  }

}

// Regression test: the bars and peaks fell the same distance for each frame, so they fell three times as fast with 60 fps as with 20 fps.
template <typename Analyzer>
void CheckFallTimeIsSameWithAllFramerates() {

  constexpr double kDefaultTimeout = 40.0;
  double default_bar_time = 0.0;
  double default_peak_time = 0.0;
  for (const int framerate : { 25, 20, 30, 60 }) {
    SCOPED_TRACE(framerate);
    TestAnalyzer<Analyzer> analyzer;
    analyzer.ChangeTimeout(1000 / framerate);
    analyzer.resize(200, 80);
    analyzer.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

    analyzer.UpdateHeights(1.0F);
    double bar_time = 0.0;
    double peak_time = 0.0;
    for (int frame = 1; frame < 1000 && analyzer.FirstPeakHeight() > 0.0; ++frame) {
      analyzer.UpdateHeights(0.0F);
      if (analyzer.FirstBarHeight() > 0.0) bar_time = frame * analyzer.timeout();
      peak_time = frame * analyzer.timeout();
    }
    ASSERT_EQ(0.0, analyzer.FirstPeakHeight());
    if (framerate == 25) {
      default_bar_time = bar_time;
      default_peak_time = peak_time;
    }
    EXPECT_NEAR(default_bar_time, bar_time, kDefaultTimeout * 2);
    EXPECT_NEAR(default_peak_time, peak_time, kDefaultTimeout * 2);
  }

}

}  // namespace

TEST(BoomAnalyzerTest, BarsRiseAndFall) {
  CheckBarsRiseAndFall<BoomAnalyzer>();
}

TEST(TurbineAnalyzerTest, BarsRiseAndFall) {
  CheckBarsRiseAndFall<TurbineAnalyzer>();
}

TEST(BoomAnalyzerTest, BarIsSteadyWithSameLevel) {
  CheckBarIsSteadyWithSameLevel<BoomAnalyzer>();
}

TEST(TurbineAnalyzerTest, BarIsSteadyWithSameLevel) {
  CheckBarIsSteadyWithSameLevel<TurbineAnalyzer>();
}

TEST(BoomAnalyzerTest, FallTimeIsSameWithAllFramerates) {
  CheckFallTimeIsSameWithAllFramerates<BoomAnalyzer>();
}

TEST(TurbineAnalyzerTest, FallTimeIsSameWithAllFramerates) {
  CheckFallTimeIsSameWithAllFramerates<TurbineAnalyzer>();
}

// The bars of the turbine analyzer go up and down from the middle, so they have half the height of the boom analyzer, up to half the height of the analyzer.
TEST(TurbineAnalyzerTest, BarsHaveHalfTheHeight) {

  TestAnalyzer<BoomAnalyzer> boom_analyzer;
  TestAnalyzer<TurbineAnalyzer> turbine_analyzer;
  for (QWidget *analyzer : std::initializer_list<QWidget*>{&boom_analyzer, &turbine_analyzer}) {
    analyzer->resize(200, 80);
    analyzer->show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(analyzer));
  }

  EXPECT_NEAR(boom_analyzer.BarHeight(0.5F) / 2.0, turbine_analyzer.BarHeight(0.5F), 0.0001);
  EXPECT_EQ(79.0, boom_analyzer.BarHeight(100.0F));
  EXPECT_EQ(39.0, turbine_analyzer.BarHeight(100.0F));

}

// Regression test: the picture of the bars was one row too low, so there was a gap between the bars and the outline at the bottom.
TEST(BoomAnalyzerTest, BarsAreFilledDownToTheOutline) {

  TestAnalyzer<BoomAnalyzer> analyzer;
  analyzer.resize(200, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  for (const int bar_height : { 2, 5, 40, 79 }) {
    SCOPED_TRACE(bar_height);
    analyzer.SetFirstBar(bar_height, bar_height);
    // The bars are drawn again when the palette changes, none of them have the color of the window.
    QPalette palette = analyzer.palette();
    palette.setColor(QPalette::Window, QColor(0, 0x80, bar_height));
    analyzer.setPalette(palette);
    const QRgb window_color = palette.color(QPalette::Window).rgb();

    // The second and third column of the bar are inside of the outline.
    const QImage canvas = analyzer.Canvas();
    const int device_pixel_ratio = canvas.height() / analyzer.height();
    for (int y = 0; y < canvas.height(); ++y) {
      for (int x = device_pixel_ratio; x < 3 * device_pixel_ratio; ++x) {
        EXPECT_EQ(y / device_pixel_ratio >= analyzer.height() - bar_height, canvas.pixel(x, y) != window_color) << "Row " << y << " column " << x;
      }
    }
  }

}

// Regression test: the width of the bars was rounded down to device pixels with fractional scaling, so with wide columns, there was a gap between the bars and the outline.
template <typename Analyzer>
void CheckBarsAreFilledWithDevicePixels() {

  for (const int width : { 1279, 1500, 1920, 2300, 2560, 3000 }) {
    TestAnalyzer<Analyzer> analyzer;
    analyzer.SetScaling(true);
    analyzer.resize(width, 60);
    analyzer.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));
    analyzer.SetAllBars(25, 26);
    // The bars are drawn again when the palette changes.
    QPalette palette = analyzer.palette();
    palette.setColor(QPalette::Window, QColor(1, 254, 1));
    palette.setColor(QPalette::Highlight, QColor(254, 1, 1));
    analyzer.setPalette(palette);
    const QRgb window_color = palette.color(QPalette::Window).rgb();
    const QRgb outline_color = palette.color(QPalette::Highlight).rgb();

    const QImage canvas = analyzer.Canvas();
    const qreal device_pixel_ratio = canvas.devicePixelRatio();
    const int y = static_cast<int>(48 * device_pixel_ratio);
    // The last bar can be outside of the analyzer.
    for (int bar = 0; bar < analyzer.Bars() - 1; ++bar) {
      SCOPED_TRACE(testing::Message() << "Width " << width << " bar " << bar);
      const int bar_start = qRound(bar * (analyzer.ColumnWidth() + 1) * device_pixel_ratio);
      const int next_bar_start = std::min(canvas.width(), qRound((bar + 1) * (analyzer.ColumnWidth() + 1) * device_pixel_ratio));
      int first_outline_x = -1;
      int last_outline_x = -1;
      for (int x = bar_start; x < next_bar_start; ++x) {
        if (canvas.pixel(x, y) != outline_color) continue;
        if (first_outline_x < 0) first_outline_x = x;
        last_outline_x = x;
      }
      ASSERT_GE(first_outline_x, 0);
      ASSERT_GT(last_outline_x, first_outline_x + 1);
      // The background is only outside of the outline.
      for (int x = bar_start; x < next_bar_start; ++x) {
        ASSERT_EQ(x < first_outline_x || x > last_outline_x, canvas.pixel(x, y) == window_color) << "Pixel " << x;
      }
    }
  }

}

TEST(BoomAnalyzerTest, BarsAreFilledWithDevicePixels) {
  CheckBarsAreFilledWithDevicePixels<BoomAnalyzer>();
}

TEST(TurbineAnalyzerTest, BarsAreFilledWithDevicePixels) {
  CheckBarsAreFilledWithDevicePixels<TurbineAnalyzer>();
}

// Regression test: the bars kept their height when the analyzer got lower, so they were too high for it, and the upper half of the turbine bars wasn't drawn.
template <typename Analyzer>
void CheckBarsAreLimitedWhenLower(const int max_height) {

  TestAnalyzer<Analyzer> analyzer;
  analyzer.resize(200, 100);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  const double height = analyzer.BarHeight(100.0F);
  ASSERT_GT(height, max_height);
  analyzer.SetFirstBar(height, height);
  analyzer.resize(200, 50);
  QCoreApplication::sendPostedEvents();
  EXPECT_EQ(max_height, analyzer.FirstBarHeight());
  EXPECT_EQ(max_height, analyzer.FirstPeakHeight());

  // The outline in the first column covers all rows, except for the first row, and the upper half is filled in the second column.
  const QImage canvas = analyzer.Canvas();
  const int device_pixel_ratio = canvas.height() / analyzer.height();
  const QRgb window_color = analyzer.palette().color(QPalette::Window).rgb();
  for (int y = 0; y < analyzer.height(); ++y) {
    EXPECT_EQ(y > 0, canvas.pixel(0, y * device_pixel_ratio) != window_color) << "Row " << y;
    if (y < analyzer.height() / 2) {
      EXPECT_EQ(y > 0, canvas.pixel(device_pixel_ratio, y * device_pixel_ratio) != window_color) << "Row " << y;
    }
  }

  // A bar which isn't too high is kept.
  analyzer.SetFirstBar(5.5, 8.5);
  analyzer.resize(200, 40);
  QCoreApplication::sendPostedEvents();
  EXPECT_EQ(5.5, analyzer.FirstBarHeight());
  EXPECT_EQ(8.5, analyzer.FirstPeakHeight());

}

TEST(BoomAnalyzerTest, BarsAreLimitedWhenLower) {
  CheckBarsAreLimitedWhenLower<BoomAnalyzer>(49);
}

TEST(TurbineAnalyzerTest, BarsAreLimitedWhenLower) {
  CheckBarsAreLimitedWhenLower<TurbineAnalyzer>(24);
}

// Regression test: the lower half of the bars wasn't limited to the height of the bar, so the lower half of the analyzer was always filled, also when it was silent.
TEST(TurbineAnalyzerTest, BarsGoUpAndDownFromTheMiddle) {

  TestAnalyzer<TurbineAnalyzer> analyzer;
  analyzer.resize(200, 80);
  analyzer.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&analyzer));

  constexpr int kMiddle = 40;
  for (const int bar_height : { 1, 5, 20, 39 }) {
    SCOPED_TRACE(bar_height);
    analyzer.SetFirstBar(bar_height, bar_height);
    // The bars are drawn again when the palette changes, none of them have the color of the window.
    QPalette palette = analyzer.palette();
    palette.setColor(QPalette::Window, QColor(0, 0x80, bar_height));
    analyzer.setPalette(palette);
    const QRgb window_color = palette.color(QPalette::Window).rgb();

    const QImage canvas = analyzer.Canvas();
    const int device_pixel_ratio = canvas.height() / analyzer.height();
    const auto pixel = [&canvas, device_pixel_ratio](const int x, const int y) { return canvas.pixel(x * device_pixel_ratio, y * device_pixel_ratio); };

    // The second column of the first bar is inside of the outline, and the peak is drawn on the row below the bar.
    for (int y = 0; y < analyzer.height(); ++y) {
      EXPECT_EQ(y >= kMiddle - bar_height && y <= kMiddle + bar_height, pixel(1, y) != window_color) << "Row " << y;
    }
    // The upper half is mirrored, without the first and last row, which have the outline and the peak.
    for (int i = 0; i < bar_height - 1; ++i) {
      EXPECT_EQ(pixel(1, kMiddle - 1 - i), pixel(1, kMiddle + i)) << "Row " << i;
    }
    // The second bar is silent, and only has the peak in the middle.
    for (int y = 0; y < analyzer.height(); ++y) {
      EXPECT_EQ(y == kMiddle, pixel(6, y) != window_color) << "Row " << y;
    }
  }

}

TEST(BoomAnalyzerTest, BarsKeptWhenPaletteChanges) {
  CheckBarsKeptWhenPaletteChanges<BoomAnalyzer>();
}

TEST(TurbineAnalyzerTest, BarsKeptWhenPaletteChanges) {
  CheckBarsKeptWhenPaletteChanges<TurbineAnalyzer>();
}

TEST(BoomAnalyzerTest, BarsKeptWhenResized) {
  CheckBarsKeptWhenResized<BoomAnalyzer>();
}

TEST(TurbineAnalyzerTest, BarsKeptWhenResized) {
  CheckBarsKeptWhenResized<TurbineAnalyzer>();
}
