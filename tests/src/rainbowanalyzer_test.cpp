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
#include <QTest>

#include "analyzer/rainbowanalyzer.h"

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

}  // namespace

TEST(RainbowAnalyzerTest, NyanCatTimersOnlyRunWhileShown) {
  CheckTimersOnlyRunWhileShown<NyanCatAnalyzer>();
}

TEST(RainbowAnalyzerTest, RainbowDashTimersOnlyRunWhileShown) {
  CheckTimersOnlyRunWhileShown<RainbowDashAnalyzer>();
}
