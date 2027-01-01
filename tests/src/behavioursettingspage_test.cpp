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

#include <QString>
#include <QVariant>
#include <QCheckBox>
#include <QRadioButton>
#include <QSystemTrayIcon>

#include "settings/settings.h"
#include "constants/behavioursettings.h"
#include "settings/behavioursettingspage.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class BehaviourSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings s;
    s.remove(QLatin1String(BehaviourSettings::kSettingsGroup));
  }

  void TearDown() override {
    Settings s;
    s.remove(QLatin1String(BehaviourSettings::kSettingsGroup));
  }

  static QVariant SavedValue(const char *key) {
    Settings s;
    s.beginGroup(BehaviourSettings::kSettingsGroup);
    return s.value(QLatin1String(key));
  }
};

// Regression test: the tray icon settings were turned off when the system tray was not available, so saving the settings turned the tray icon off, also when the system tray became available later, for example when the desktop started it after Strawberry.
// The offscreen platform used by the tests has no system tray.
TEST_F(BehaviourSettingsPageTest, TrayIconSettingsAreKeptWithoutSystemTray) {

  if (QSystemTrayIcon::isSystemTrayAvailable()) {
    GTEST_SKIP() << "The system tray is available.";
  }

  {
    Settings s;
    s.beginGroup(BehaviourSettings::kSettingsGroup);
    s.setValue(BehaviourSettings::kShowTrayIcon, true);
    s.setValue(BehaviourSettings::kKeepRunning, true);
    s.setValue(BehaviourSettings::kTrayIconProgress, true);
    s.setValue(BehaviourSettings::kStartupBehaviour, static_cast<int>(BehaviourSettings::StartupBehaviour::Hide));
    s.endGroup();
  }

  BehaviourSettingsPage page(nullptr);
  page.Load();

  QCheckBox *checkbox_showtrayicon = page.findChild<QCheckBox*>(u"checkbox_showtrayicon"_s);
  QRadioButton *radiobutton_hide = page.findChild<QRadioButton*>(u"radiobutton_hide"_s);
  ASSERT_NE(nullptr, checkbox_showtrayicon);
  ASSERT_NE(nullptr, radiobutton_hide);
  EXPECT_TRUE(checkbox_showtrayicon->isEnabled());
  EXPECT_TRUE(checkbox_showtrayicon->isChecked());
  EXPECT_TRUE(radiobutton_hide->isEnabled());
  EXPECT_TRUE(radiobutton_hide->isChecked());

  page.Save();

  EXPECT_TRUE(SavedValue(BehaviourSettings::kShowTrayIcon).toBool());
  EXPECT_TRUE(SavedValue(BehaviourSettings::kKeepRunning).toBool());
  EXPECT_TRUE(SavedValue(BehaviourSettings::kTrayIconProgress).toBool());
  EXPECT_EQ(static_cast<int>(BehaviourSettings::StartupBehaviour::Hide), SavedValue(BehaviourSettings::kStartupBehaviour).toInt());

}

}  // namespace
