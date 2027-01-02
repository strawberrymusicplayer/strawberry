/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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
#include <QCheckBox>
#include <QRadioButton>

#include "settings/settings.h"
#include "constants/playlistsettings.h"
#include "settings/playlistsettingspage.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class PlaylistSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings s;
    s.remove(QLatin1String(PlaylistSettings::kSettingsGroup));
  }

  void TearDown() override {
    Settings s;
    s.remove(QLatin1String(PlaylistSettings::kSettingsGroup));
  }

  static void SetBarsAndGlow(const bool bars, const bool glow) {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kShowBars, bars);
    s.setValue(PlaylistSettings::kGlowEffect, glow);
    s.endGroup();
  }

  static bool SavedGlow() {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    return s.value(PlaylistSettings::kGlowEffect).toBool();
  }
};

// Regression test: the glow setting wasn't loaded while the bars were turned off, so saving the settings turned the glow effect off, and it was off when the bars were turned on again.
TEST_F(PlaylistSettingsPageTest, SavingWithBarsOffKeepsGlow) {

  SetBarsAndGlow(false, true);

  PlaylistSettingsPage page(nullptr);
  page.Load();
  page.Save();

  EXPECT_TRUE(SavedGlow());

}

// The glow checkbox shows the setting while the bars are turned off, and is disabled until they are turned on.
TEST_F(PlaylistSettingsPageTest, GlowCheckboxShowsSettingWithBarsOff) {

  SetBarsAndGlow(false, true);

  PlaylistSettingsPage page(nullptr);
  page.Load();

  QCheckBox *checkbox_bars = page.findChild<QCheckBox*>(u"checkbox_barscurrenttrack"_s);
  QCheckBox *checkbox_glow = page.findChild<QCheckBox*>(u"checkbox_glowcurrenttrack"_s);
  ASSERT_NE(nullptr, checkbox_bars);
  ASSERT_NE(nullptr, checkbox_glow);
  EXPECT_FALSE(checkbox_glow->isEnabled());
  EXPECT_TRUE(checkbox_glow->isChecked());

  checkbox_bars->setChecked(true);
  EXPECT_TRUE(checkbox_glow->isEnabled());
  EXPECT_TRUE(checkbox_glow->isChecked());

}

// The icon for explicit songs is off by default, and is saved.
TEST_F(PlaylistSettingsPageTest, ExplicitIconIsOffByDefault) {

  PlaylistSettingsPage page(nullptr);
  page.Load();
  QCheckBox *checkbox_show_explicit = page.findChild<QCheckBox*>(u"checkbox_show_explicit"_s);
  ASSERT_NE(nullptr, checkbox_show_explicit);
  EXPECT_FALSE(checkbox_show_explicit->isChecked());

  checkbox_show_explicit->setChecked(true);
  page.Save();
  checkbox_show_explicit->setChecked(false);
  page.Load();
  EXPECT_TRUE(checkbox_show_explicit->isChecked());

}

// Turning the glow effect off with the bars on is saved.
TEST_F(PlaylistSettingsPageTest, SavingWithBarsOnSavesGlow) {

  SetBarsAndGlow(true, true);

  PlaylistSettingsPage page(nullptr);
  page.Load();
  page.findChild<QCheckBox*>(u"checkbox_glowcurrenttrack"_s)->setChecked(false);
  page.Save();

  EXPECT_FALSE(SavedGlow());

}

// Regression test: options changed when closing or saving a playlist while the settings dialog was open were changed back when another option on the page was saved.
TEST_F(PlaylistSettingsPageTest, OptionsChangedOutsideThePageAreKept) {

  PlaylistSettingsPage page(nullptr);
  page.Load();
  page.Apply();
  QCheckBox *checkbox_warn = page.findChild<QCheckBox*>(u"checkbox_warncloseplaylist"_s);
  QCheckBox *checkbox_bars = page.findChild<QCheckBox*>(u"checkbox_barscurrenttrack"_s);
  QRadioButton *radiobutton_relative = page.findChild<QRadioButton*>(u"radiobutton_relativepath"_s);
  QRadioButton *radiobutton_absolute = page.findChild<QRadioButton*>(u"radiobutton_absolutepath"_s);
  ASSERT_NE(nullptr, checkbox_warn);
  ASSERT_NE(nullptr, checkbox_bars);
  ASSERT_NE(nullptr, radiobutton_relative);
  ASSERT_NE(nullptr, radiobutton_absolute);
  ASSERT_FALSE(radiobutton_relative->isChecked());

  const bool warn = !checkbox_warn->isChecked();
  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  s.setValue(PlaylistSettings::kWarnClosePlaylist, warn);
  s.setValue(PlaylistSettings::kPathType, static_cast<int>(PlaylistSettings::PathType::Relative));

  checkbox_bars->toggle();
  page.Apply();
  EXPECT_EQ(warn, s.value(PlaylistSettings::kWarnClosePlaylist).toBool());
  EXPECT_EQ(static_cast<int>(PlaylistSettings::PathType::Relative), s.value(PlaylistSettings::kPathType).toInt());
  EXPECT_EQ(warn, checkbox_warn->isChecked());
  EXPECT_TRUE(radiobutton_relative->isChecked());

  // Changing them on the page is saved.
  checkbox_warn->setChecked(!warn);
  radiobutton_absolute->setChecked(true);
  page.Apply();
  EXPECT_EQ(!warn, s.value(PlaylistSettings::kWarnClosePlaylist).toBool());
  EXPECT_EQ(static_cast<int>(PlaylistSettings::PathType::Absolute), s.value(PlaylistSettings::kPathType).toInt());

}

}  // namespace
