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

#include <memory>

#include "gtest_include.h"

#include <QApplication>
#include <QString>
#include <QColor>
#include <QPalette>
#include <QStyle>
#include <QPushButton>
#include <QRadioButton>

#include "includes/shared_ptr.h"
#include "core/settings.h"
#include "core/appearance.h"
#include "settings/appearancesettingspage.h"
#include "constants/appearancesettings.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {

class AppearanceSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings().remove(QLatin1String(AppearanceSettings::kSettingsGroup));
    // Native styles on Windows and macOS, and Breeze, don't support custom palette colors, then the custom colors are not saved, so the tests use Fusion with its own palette, which doesn't depend on the platform.
    original_style_ = QApplication::style()->name();
    ASSERT_NE(nullptr, QApplication::setStyle(u"Fusion"_s));
    QApplication::setPalette(QApplication::style()->standardPalette());
    appearance_ = make_shared<Appearance>();
    // The page uses the default style for the "default" entry in the style list.
    appearance_->set_default_style(QApplication::style()->objectName());
    system_window_color_ = QApplication::palette().color(QPalette::Window);
    dark_window_color_ = Appearance::DarkColors().value(QPalette::Window);
  }

  void TearDown() override {
    Settings().remove(QLatin1String(AppearanceSettings::kSettingsGroup));
    if (!original_style_.isEmpty()) {
      QApplication::setStyle(original_style_);
    }
    QApplication::setPalette(QPalette());
  }

  // Switches to the custom color set with the dark colors, like clicking the button for dark colors.
  static void SelectDarkColors(AppearanceSettingsPage *page) {
    QPushButton *button_dark_colors = page->findChild<QPushButton*>(u"button_dark_colors"_s);
    ASSERT_NE(nullptr, button_dark_colors);
    Q_EMIT button_dark_colors->pressed();
  }

  // Saves the dark colors as the custom color set and applies them, like when Strawberry is started with a custom color set.
  void StartWithDarkColors() {
    Settings s;
    s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
    s.setValue(QLatin1String(AppearanceSettings::kUseCustomColorSet), true);
    for (const Appearance::ColorRole &color_role : Appearance::ColorRoles()) {
      s.setValue(color_role.settings_key, Appearance::DarkColors().value(color_role.role));
    }
    s.endGroup();
    appearance_->LoadCustomPaletteColors();
    ASSERT_EQ(dark_window_color_, QApplication::palette().color(QPalette::Window));
  }

  static void ResetColors(AppearanceSettingsPage *page) {
    QPushButton *button_reset_colors = page->findChild<QPushButton*>(u"button_reset_colors"_s);
    ASSERT_NE(nullptr, button_reset_colors);
    Q_EMIT button_reset_colors->pressed();
  }

  static bool UseCustomColorSetChecked(AppearanceSettingsPage *page) {
    QRadioButton *radiobutton_use_custom_color_set = page->findChild<QRadioButton*>(u"use_custom_color_set"_s);
    return radiobutton_use_custom_color_set && radiobutton_use_custom_color_set->isChecked();
  }

  QString original_style_;
  SharedPtr<Appearance> appearance_;
  QColor system_window_color_;
  QColor dark_window_color_;
};

// Cancel without Apply restores the look from when the dialog was opened.
TEST_F(AppearanceSettingsPageTest, CancelRestoresColors) {

  ASSERT_NE(system_window_color_, dark_window_color_);

  AppearanceSettingsPage page(nullptr, appearance_);
  ASSERT_FALSE(UseCustomColorSetChecked(&page));

  SelectDarkColors(&page);
  if (HasFatalFailure()) return;
  ASSERT_EQ(dark_window_color_, QApplication::palette().color(QPalette::Window));

  page.Reject();
  EXPECT_EQ(system_window_color_, QApplication::palette().color(QPalette::Window));

  Settings s;
  s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
  EXPECT_FALSE(s.value(QLatin1String(AppearanceSettings::kUseCustomColorSet), false).toBool());
  s.endGroup();

}

// Regression test: Cancel after Apply restored the look from when the dialog was opened, while the applied settings were kept, so the look didn't match the settings until the next restart.
TEST_F(AppearanceSettingsPageTest, CancelAfterApplyKeepsAppliedColors) {

  ASSERT_NE(system_window_color_, dark_window_color_);

  AppearanceSettingsPage page(nullptr, appearance_);
  ASSERT_FALSE(UseCustomColorSetChecked(&page));

  SelectDarkColors(&page);
  if (HasFatalFailure()) return;
  page.Apply();

  Settings s;
  s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
  ASSERT_TRUE(s.value(QLatin1String(AppearanceSettings::kUseCustomColorSet), false).toBool());
  s.endGroup();

  page.Reject();
  EXPECT_EQ(dark_window_color_, QApplication::palette().color(QPalette::Window));

}

// Regression test: when Strawberry was started with a custom color set, the custom colors were used as the system colors, so switching to the system colors didn't change anything until the next restart.
TEST_F(AppearanceSettingsPageTest, SystemColorsAfterStartingWithCustomColors) {

  ASSERT_NO_FATAL_FAILURE(StartWithDarkColors());

  AppearanceSettingsPage page(nullptr, appearance_);
  ASSERT_TRUE(UseCustomColorSetChecked(&page));

  QRadioButton *radiobutton_use_system_color_set = page.findChild<QRadioButton*>(u"use_system_color_set"_s);
  ASSERT_NE(nullptr, radiobutton_use_system_color_set);
  radiobutton_use_system_color_set->setChecked(true);
  EXPECT_EQ(system_window_color_, QApplication::palette().color(QPalette::Window));

  page.Apply();
  EXPECT_EQ(system_window_color_, QApplication::palette().color(QPalette::Window));
  EXPECT_EQ(system_window_color_, appearance_->system_palette().color(QPalette::Window));

}

// Regression test: when Strawberry was started with a custom color set, resetting the colors set the same custom colors again.
TEST_F(AppearanceSettingsPageTest, ResetColorsAfterStartingWithCustomColors) {

  ASSERT_NO_FATAL_FAILURE(StartWithDarkColors());

  AppearanceSettingsPage page(nullptr, appearance_);
  ASSERT_NO_FATAL_FAILURE(ResetColors(&page));
  EXPECT_TRUE(UseCustomColorSetChecked(&page));
  EXPECT_EQ(system_window_color_, QApplication::palette().color(QPalette::Window));

  page.Apply();
  Settings s;
  s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
  EXPECT_EQ(system_window_color_, s.value(QLatin1String(AppearanceSettings::kColorWindow)).value<QColor>());
  s.endGroup();

}

// The colors are reset to the current system colors, also when they changed since Strawberry was started.
TEST_F(AppearanceSettingsPageTest, ResetColorsUsesCurrentSystemColors) {

  QApplication::setPalette(QPalette());
  const QColor current_window_color = QApplication::palette().color(QPalette::Window);
  // The system palette doesn't have any colors set explicitly.
  QPalette old_system_palette = QApplication::palette();
  old_system_palette.setColor(QPalette::Window, QColor(1, 2, 3));
  old_system_palette.setResolveMask(0);
  ASSERT_NE(current_window_color, old_system_palette.color(QPalette::Window));
  appearance_->set_system_palette(old_system_palette);
  ASSERT_NO_FATAL_FAILURE(StartWithDarkColors());

  AppearanceSettingsPage page(nullptr, appearance_);
  ASSERT_NO_FATAL_FAILURE(ResetColors(&page));
  EXPECT_EQ(current_window_color, QApplication::palette().color(QPalette::Window));

}

// The color of the album cover is a separate option, and the system color is saved for when there is no album cover.
TEST_F(AppearanceSettingsPageTest, AlbumCoverColorIsSaved) {

  const auto button = [](AppearanceSettingsPage *page, const QString &name) { return page->findChild<QRadioButton*>(name); };
  {
    AppearanceSettingsPage page(nullptr, appearance_);
    ASSERT_NE(nullptr, button(&page, u"tabbar_album_cover_color"_s));
    ASSERT_NE(nullptr, button(&page, u"playlist_playing_song_color_album_cover"_s));
    EXPECT_FALSE(button(&page, u"tabbar_album_cover_color"_s)->isChecked());
    EXPECT_FALSE(button(&page, u"playlist_playing_song_color_album_cover"_s)->isChecked());
    button(&page, u"tabbar_custom_color"_s)->setChecked(true);
    EXPECT_TRUE(page.findChild<QPushButton*>(u"select_tabbar_color"_s)->isEnabled());
    button(&page, u"tabbar_album_cover_color"_s)->setChecked(true);
    EXPECT_FALSE(page.findChild<QPushButton*>(u"select_tabbar_color"_s)->isEnabled());
    button(&page, u"playlist_playing_song_color_album_cover"_s)->setChecked(true);
    page.Save();
  }

  Settings s;
  s.beginGroup(AppearanceSettings::kSettingsGroup);
  EXPECT_TRUE(s.value(AppearanceSettings::kTabBarSystemColor).toBool());
  EXPECT_FALSE(s.value(AppearanceSettings::kPlaylistPlayingSongColor).value<QColor>().isValid());

  AppearanceSettingsPage page(nullptr, appearance_);
  EXPECT_TRUE(button(&page, u"tabbar_album_cover_color"_s)->isChecked());
  EXPECT_TRUE(button(&page, u"playlist_playing_song_color_album_cover"_s)->isChecked());

  button(&page, u"tabbar_system_color"_s)->setChecked(true);
  button(&page, u"playlist_playing_song_color_custom"_s)->setChecked(true);
  page.Save();
  page.Load();
  EXPECT_TRUE(button(&page, u"tabbar_system_color"_s)->isChecked());
  EXPECT_TRUE(button(&page, u"playlist_playing_song_color_custom"_s)->isChecked());

}

}  // namespace
