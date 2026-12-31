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

#include <QAction>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTest>

#include "core/settings.h"
#include "analyzer/analyzerbase.h"
#include "analyzer/analyzercontainer.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kSettingsGroup[] = "Analyzer";

class AnalyzerContainerTest : public ::testing::Test {
 protected:
  void SetUp() override { RemoveSettings(); }
  void TearDown() override { RemoveSettings(); }

  static void RemoveSettings() {
    Settings s;
    s.remove(QLatin1String(kSettingsGroup));
  }

  static void SaveFramerate(const int framerate) {
    Settings s;
    s.beginGroup(kSettingsGroup);
    s.setValue("type", u"BlockAnalyzer"_s);
    s.setValue("framerate", framerate);
    s.endGroup();
  }

  static QAction *ScalingAction(const AnalyzerContainer &container) {
    const QList<QAction*> actions = container.findChildren<QAction*>();
    for (QAction *action : actions) {
      if (action->text() == "Scale to the size of the window"_L1) return action;
    }
    return nullptr;
  }

  // Returns the texts of the checked framerate actions.
  static QStringList CheckedFramerates(const AnalyzerContainer &container) {
    QStringList texts;
    const QList<QAction*> actions = container.findChildren<QAction*>();
    for (QAction *action : actions) {
      if (action->isChecked() && action->text().contains("fps"_L1)) {
        texts << action->text();
      }
    }
    return texts;
  }
};

}  // namespace

// The block, boom and turbine analyzers have a maximum width, unless they are scaled, which is the default.
TEST_F(AnalyzerContainerTest, ScalingIsSavedAndFillsTheWidth) {

  for (const QString &type : { u"BlockAnalyzer"_s, u"BoomAnalyzer"_s, u"TurbineAnalyzer"_s }) {
    SCOPED_TRACE(type.toStdString());
    RemoveSettings();
    {
      Settings s;
      s.beginGroup(kSettingsGroup);
      s.setValue("type", type);
      s.endGroup();
    }

    {
      AnalyzerContainer container(nullptr);
      container.resize(2000, 60);
      container.show();
      ASSERT_TRUE(QTest::qWaitForWindowExposed(&container));
      AnalyzerBase *analyzer = container.findChild<AnalyzerBase*>();
      ASSERT_TRUE(analyzer);
      EXPECT_EQ(2000, analyzer->width());

      QAction *action = ScalingAction(container);
      ASSERT_TRUE(action);
      EXPECT_TRUE(action->isChecked());
      action->trigger();
      EXPECT_TRUE(QTest::qWaitFor([analyzer]() { return analyzer->width() == 1279; }, 1000));
      action->trigger();
      EXPECT_TRUE(QTest::qWaitFor([analyzer]() { return analyzer->width() == 2000; }, 1000));
      action->trigger();
    }

    AnalyzerContainer container(nullptr);
    container.resize(2000, 60);
    container.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&container));
    EXPECT_FALSE(ScalingAction(container)->isChecked());
    EXPECT_EQ(1279, container.findChild<AnalyzerBase*>()->width());
  }

}

// Regression test: a saved framerate which isn't in the menu was used, a framerate above 1000 gave the timer interval 0, so the analyzer was drawn all the time.
TEST_F(AnalyzerContainerTest, FramerateAboveMaximumUsesMediumFramerate) {

  SaveFramerate(5000);

  AnalyzerContainer container(nullptr);
  AnalyzerBase *analyzer = container.findChild<AnalyzerBase*>();
  ASSERT_TRUE(analyzer);

  EXPECT_EQ(40, analyzer->timeout());
  EXPECT_EQ(QStringList() << u"Medium (25 fps)"_s, CheckedFramerates(container));

}

// A negative framerate gave a negative timer interval, so the analyzer was never drawn.
TEST_F(AnalyzerContainerTest, NegativeFramerateUsesMediumFramerate) {

  SaveFramerate(-5);

  AnalyzerContainer container(nullptr);
  AnalyzerBase *analyzer = container.findChild<AnalyzerBase*>();
  ASSERT_TRUE(analyzer);

  EXPECT_EQ(40, analyzer->timeout());
  EXPECT_EQ(QStringList() << u"Medium (25 fps)"_s, CheckedFramerates(container));

}

TEST_F(AnalyzerContainerTest, SavedFramerateIsUsed) {

  SaveFramerate(60);

  AnalyzerContainer container(nullptr);
  AnalyzerBase *analyzer = container.findChild<AnalyzerBase*>();
  ASSERT_TRUE(analyzer);

  EXPECT_EQ(1000 / 60, analyzer->timeout());
  EXPECT_EQ(QStringList() << u"Super high (60 fps)"_s, CheckedFramerates(container));

}
