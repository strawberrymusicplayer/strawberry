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

#include <QObject>
#include <QEvent>
#include <QTimerEvent>
#include <QSet>
#include <QString>
#include <QImage>
#include <QPainter>
#include <QRect>
#include <QPoint>
#include <QTest>

#include "analyzer/rainbowdashanalyzer.h"
#include "analyzer/nyancatanalyzer.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// Long enough for the cat or dash animation timer, which fires every 150 ms, to fire twice.
constexpr int kWaitMs = 400;

// Keeps the IDs of the timers that fired for the analyzer.
class TimerEventFilter : public QObject {
 public:
  bool eventFilter(QObject *watched, QEvent *event) override {

    Q_UNUSED(watched)

    if (event->type() == QEvent::Timer) {
      timer_ids_.insert(static_cast<QTimerEvent*>(event)->timerId());
    }

    return false;

  }

  QSet<int> timer_ids_;
};

template <typename Analyzer>
void CheckTimersOnlyRunWhileShown() {

  Analyzer analyzer(nullptr);
  analyzer.resize(200, 40);
  TimerEventFilter filter;
  analyzer.installEventFilter(&filter);

  // Not shown yet.
  QTest::qWait(kWaitMs);
  EXPECT_TRUE(filter.timer_ids_.isEmpty());

  // Shown, so both the analyzer timer and the animation timer run.
  analyzer.show();
  QTest::qWait(kWaitMs);
  EXPECT_EQ(2, filter.timer_ids_.size());

  // Hidden again, like when minimized to the system tray.
  analyzer.hide();
  filter.timer_ids_.clear();
  QTest::qWait(kWaitMs);
  EXPECT_TRUE(filter.timer_ids_.isEmpty());

}

template <typename Analyzer>
class DrawableAnalyzer : public Analyzer {
 public:
  DrawableAnalyzer() : Analyzer(nullptr) {}
  using typename Analyzer::Scope;
  using Analyzer::analyze;
};

// Draws the analyzer while not playing, and checks that the sleeping picture, which is source_rect in the image file, is drawn at the right side.
template <typename Analyzer>
void CheckSleepingPictureIsDrawn(const QString &filename, const QRect &source_rect) {

  const QImage picture = QImage(filename).copy(source_rect).convertToFormat(QImage::Format_ARGB32);
  ASSERT_FALSE(picture.isNull());

  DrawableAnalyzer<Analyzer> analyzer;
  analyzer.resize(200, 40);
  // Sends the resize event.
  analyzer.grab();

  QImage image(analyzer.size(), QImage::Format_ARGB32);
  image.fill(Qt::black);
  {
    QPainter painter(&image);
    analyzer.analyze(painter, typename DrawableAnalyzer<Analyzer>::Scope(512), true);
  }

  const QPoint position(image.width() - picture.width(), (image.height() - picture.height()) / 2);
  int opaque_pixels = 0;
  int different_pixels = 0;
  for (int y = 0; y < picture.height(); ++y) {
    for (int x = 0; x < picture.width(); ++x) {
      // The rainbow and the background are seen through the other pixels.
      if (qAlpha(picture.pixel(x, y)) != 255) continue;
      ++opaque_pixels;
      if (image.pixel(position + QPoint(x, y)) != picture.pixel(x, y)) ++different_pixels;
    }
  }
  EXPECT_GT(opaque_pixels, 100);
  EXPECT_EQ(0, different_pixels);

}

}  // namespace

TEST(RainbowAnalyzerTest, NyanCatTimersOnlyRunWhileShown) {
  CheckTimersOnlyRunWhileShown<NyanCatAnalyzer>();
}

TEST(RainbowAnalyzerTest, RainbowDashTimersOnlyRunWhileShown) {
  CheckTimersOnlyRunWhileShown<RainbowDashAnalyzer>();
}

TEST(RainbowAnalyzerTest, NyanCatPictureIsDrawn) {
  CheckSleepingPictureIsDrawn<NyanCatAnalyzer>(u":/pictures/nyancat.png"_s, QRect(0, 126, 34, 24));
}

TEST(RainbowAnalyzerTest, RainbowDashPictureIsDrawn) {
  CheckSleepingPictureIsDrawn<RainbowDashAnalyzer>(u":/pictures/rainbowdash.png"_s, QRect(0, 528, 53, 33));
}
