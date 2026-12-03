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
#include <QCheckBox>
#include <QRadioButton>

#include "core/settings.h"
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

// Turning the glow effect off with the bars on is saved.
TEST_F(PlaylistSettingsPageTest, SavingWithBarsOnSavesGlow) {

  SetBarsAndGlow(true, true);

  PlaylistSettingsPage page(nullptr);
  page.Load();
  page.findChild<QCheckBox*>(u"checkbox_glowcurrenttrack"_s)->setChecked(false);
  page.Save();

  EXPECT_FALSE(SavedGlow());

}

// Regression test: the page saved all its settings with the values it loaded when another setting on it was changed, so the settings changed when closing a playlist and saving a playlist while the dialog was open were changed back.
TEST_F(PlaylistSettingsPageTest, SettingsChangedOutsideDialogAreNotSavedWithLoadedValue) {

  SetBarsAndGlow(true, true);
  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kWarnClosePlaylist, true);
    s.setValue(PlaylistSettings::kPathType, static_cast<int>(PlaylistSettings::PathType::Ask_User));
    s.endGroup();
  }

  PlaylistSettingsPage page(nullptr);
  page.Load();

  // Changed when closing a playlist and saving a playlist while the dialog is open.
  {
    Settings s;
    s.beginGroup(PlaylistSettings::kSettingsGroup);
    s.setValue(PlaylistSettings::kWarnClosePlaylist, false);
    s.setValue(PlaylistSettings::kPathType, static_cast<int>(PlaylistSettings::PathType::Relative));
    s.endGroup();
  }
  page.SetWarnClosePlaylist(false);
  page.SetPathType(PlaylistSettings::PathType::Relative);
  EXPECT_TRUE(page.findChild<QRadioButton*>(u"radiobutton_relativepath"_s)->isChecked());

  // Another setting is changed in the dialog.
  page.findChild<QCheckBox*>(u"checkbox_glowcurrenttrack"_s)->setChecked(false);
  page.Apply();

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  EXPECT_FALSE(s.value(PlaylistSettings::kGlowEffect).toBool());
  EXPECT_FALSE(s.value(PlaylistSettings::kWarnClosePlaylist).toBool());
  EXPECT_EQ(static_cast<int>(PlaylistSettings::PathType::Relative), s.value(PlaylistSettings::kPathType).toInt());
  s.endGroup();

}

}  // namespace
