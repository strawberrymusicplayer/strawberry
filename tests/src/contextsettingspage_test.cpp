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

#include "core/settings.h"
#include "constants/contextsettings.h"
#include "constants/mainwindowsettings.h"
#include "settings/contextsettingspage.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class ContextSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings s;
    s.remove(QLatin1String(ContextSettings::kSettingsGroup));
    s.remove(QLatin1String(MainWindowSettings::kSettingsGroup));
  }

  void TearDown() override {
    Settings s;
    s.remove(QLatin1String(ContextSettings::kSettingsGroup));
    s.remove(QLatin1String(MainWindowSettings::kSettingsGroup));
  }

  static void SetValue(const char *group, const char *key, const bool value) {
    Settings s;
    s.beginGroup(group);
    s.setValue(QLatin1String(key), value);
    s.endGroup();
  }

  static QVariant SavedValue(const char *group, const char *key) {
    Settings s;
    s.beginGroup(group);
    return s.value(QLatin1String(key));
  }

  static QVariant SavedClickToSeek() {
    Settings s;
    s.beginGroup(ContextSettings::kSettingsGroup);
    return s.value(ContextSettings::kSyncedLyricsClickToSeek);
  }

  static QCheckBox *CheckBox(ContextSettingsPage *page, const QString &name) { return page->findChild<QCheckBox*>(name); }
};

// Seeking by clicking a synchronized lyrics line is off by default, and saved when turned on.
TEST_F(ContextSettingsPageTest, ClickToSeekIsOffByDefaultAndSaved) {

  {
    ContextSettingsPage page(nullptr);
    page.Load();
    QCheckBox *checkbox_click_to_seek = CheckBox(&page, u"checkbox_synced_lyrics_click_to_seek"_s);
    ASSERT_NE(nullptr, checkbox_click_to_seek);
    EXPECT_FALSE(checkbox_click_to_seek->isChecked());
    EXPECT_EQ(ContextSettings::kDefaultSyncedLyricsClickToSeek, checkbox_click_to_seek->isChecked());
    checkbox_click_to_seek->setChecked(true);
    page.Save();
  }

  EXPECT_TRUE(SavedClickToSeek().toBool());

  ContextSettingsPage page(nullptr);
  page.Load();
  EXPECT_TRUE(CheckBox(&page, u"checkbox_synced_lyrics_click_to_seek"_s)->isChecked());

}

// The option only applies when synchronized lyrics are shown.
TEST_F(ContextSettingsPageTest, ClickToSeekIsDisabledWithoutSyncedLyrics) {

  ContextSettingsPage page(nullptr);
  page.Load();
  QCheckBox *checkbox_song_lyrics = CheckBox(&page, u"checkbox_song_lyrics"_s);
  QCheckBox *checkbox_synced_lyrics = CheckBox(&page, u"checkbox_synced_lyrics"_s);
  QCheckBox *checkbox_click_to_seek = CheckBox(&page, u"checkbox_synced_lyrics_click_to_seek"_s);
  ASSERT_TRUE(checkbox_song_lyrics->isChecked());
  ASSERT_TRUE(checkbox_synced_lyrics->isChecked());
  EXPECT_TRUE(checkbox_click_to_seek->isEnabled());

  checkbox_synced_lyrics->setChecked(false);
  EXPECT_FALSE(checkbox_click_to_seek->isEnabled());

  checkbox_synced_lyrics->setChecked(true);
  checkbox_song_lyrics->setChecked(false);
  EXPECT_FALSE(checkbox_click_to_seek->isEnabled());

}

// Regression test: the page saved all its settings with the values it loaded when another setting on it was changed, so the settings changed in the main window and the context menu while the dialog was open were changed back.
TEST_F(ContextSettingsPageTest, SettingsChangedOutsideDialogAreNotSavedWithLoadedValue) {

  SetValue(MainWindowSettings::kSettingsGroup, MainWindowSettings::kSearchForCoverAuto, true);
  SetValue(ContextSettings::kSettingsGroup, ContextSettings::kAlbum, true);

  ContextSettingsPage page(nullptr);
  page.Load();

  // Changed in the main window and the context menu while the dialog is open.
  SetValue(MainWindowSettings::kSettingsGroup, MainWindowSettings::kSearchForCoverAuto, false);
  page.SetSearchCoverAuto(false);
  SetValue(ContextSettings::kSettingsGroup, ContextSettings::kAlbum, false);
  page.SetEnabled(QLatin1String(ContextSettings::kAlbum), false);

  // Another setting is changed in the dialog.
  CheckBox(&page, u"checkbox_synced_lyrics_click_to_seek"_s)->setChecked(true);
  page.Apply();

  EXPECT_TRUE(SavedClickToSeek().toBool());
  EXPECT_FALSE(SavedValue(MainWindowSettings::kSettingsGroup, MainWindowSettings::kSearchForCoverAuto).toBool());
  EXPECT_FALSE(SavedValue(ContextSettings::kSettingsGroup, ContextSettings::kAlbum).toBool());

}

// A setting changed outside the dialog is not a change of the page, so the page isn't saved for it.
TEST_F(ContextSettingsPageTest, SettingChangedOutsideDialogDoesNotChangePage) {

  ContextSettingsPage page(nullptr);
  page.Load();
  page.Apply();
  ASSERT_FALSE(SavedClickToSeek().toBool());

  page.SetEnabled(QLatin1String(ContextSettings::kAlbum), false);
  SetValue(ContextSettings::kSettingsGroup, ContextSettings::kSyncedLyricsClickToSeek, true);
  page.Apply();

  EXPECT_TRUE(SavedClickToSeek().toBool());

}

}  // namespace
