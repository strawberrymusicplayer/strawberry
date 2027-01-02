/*
 * Strawberry Music Player
 * Copyright 2027, Jonas Kvinge <jonas@jkvinge.net>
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
#include <QComboBox>

#include "settings/settings.h"
#include "constants/moodbarsettings.h"
#include "settings/moodbarsettingspage.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class MoodbarSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override { Settings().remove(QLatin1String(MoodbarSettings::kSettingsGroup)); }
  void TearDown() override { Settings().remove(QLatin1String(MoodbarSettings::kSettingsGroup)); }

  static void SaveStyle(const MoodbarSettings::Style style) {
    Settings s;
    s.beginGroup(MoodbarSettings::kSettingsGroup);
    s.setValue(MoodbarSettings::kStyle, static_cast<int>(style));
    s.endGroup();
  }

  static int SavedStyle() {
    Settings s;
    s.beginGroup(MoodbarSettings::kSettingsGroup);
    return s.value(MoodbarSettings::kStyle, -1).toInt();
  }
};

// Regression test: the style selected in the menu of the track slider while the settings dialog was open was changed back when another option on the page was saved.
TEST_F(MoodbarSettingsPageTest, StyleChangedOutsideThePageIsKept) {

  MoodbarSettingsPage page(nullptr);
  page.Load();
  page.Apply();
  QComboBox *combobox_style = page.findChild<QComboBox*>(u"moodbar_style"_s);
  QCheckBox *checkbox_save = page.findChild<QCheckBox*>(u"moodbar_save"_s);
  ASSERT_NE(nullptr, combobox_style);
  ASSERT_NE(nullptr, checkbox_save);
  ASSERT_EQ(static_cast<int>(MoodbarSettings::Style::StyleCount), combobox_style->count());
  ASSERT_EQ(static_cast<int>(MoodbarSettings::Style::Normal), SavedStyle());

  SaveStyle(MoodbarSettings::Style::Frozen);
  checkbox_save->toggle();
  page.Apply();
  EXPECT_EQ(static_cast<int>(MoodbarSettings::Style::Frozen), SavedStyle());
  EXPECT_EQ(static_cast<int>(MoodbarSettings::Style::Frozen), combobox_style->currentIndex());

  // Changing it on the page is saved.
  combobox_style->setCurrentIndex(static_cast<int>(MoodbarSettings::Style::Happy));
  page.Apply();
  EXPECT_EQ(static_cast<int>(MoodbarSettings::Style::Happy), SavedStyle());

}

}  // namespace
