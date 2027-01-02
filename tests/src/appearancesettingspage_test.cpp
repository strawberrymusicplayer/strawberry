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

#include <memory>

#include "gtest_include.h"

#include <QApplication>
#include <QLabel>
#include <QSlider>
#include <QString>
#include <QColor>
#include <QComboBox>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>
#include <QCheckBox>
#include <QPushButton>
#include <QRadioButton>

#include "includes/shared_ptr.h"
#include "core/appearance.h"
#include "utilities/styleutils.h"
#include "widgets/fancytabwidget.h"
#include "settings/settings.h"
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

  // Selects the style of the platform which doesn't support custom colors, it's not always available, so Fusion is used with its name.
  static void SelectStyleWithoutCustomColors(QComboBox *combobox_style) {
#if defined(Q_OS_WIN32)
    const QString style_name = u"windows"_s;
#elif defined(Q_OS_MACOS)
    const QString style_name = u"macos"_s;
#else
    const QString style_name = u"breeze"_s;
#endif
    QStyle *style = QStyleFactory::create(u"Fusion"_s);
    ASSERT_NE(nullptr, style);
    style->setObjectName(style_name);
    QApplication::setStyle(style);
    combobox_style->addItem(style_name, style_name);
    combobox_style->setCurrentIndex(combobox_style->count() - 1);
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

// Regression test: "Do not cut" was enabled when "Stretch" was turned on with "Keep aspect ratio" off, it's only used when both are on.
TEST_F(AppearanceSettingsPageTest, DoNotCutIsOnlyEnabledWithStretchAndKeepAspectRatio) {

  AppearanceSettingsPage page(nullptr, appearance_);
  QCheckBox *checkbox_stretch = page.findChild<QCheckBox*>(u"checkbox_background_image_stretch"_s);
  QCheckBox *checkbox_keep_aspect_ratio = page.findChild<QCheckBox*>(u"checkbox_background_image_keep_aspect_ratio"_s);
  QCheckBox *checkbox_do_not_cut = page.findChild<QCheckBox*>(u"checkbox_background_image_do_not_cut"_s);
  QRadioButton *radiobutton_album_cover = page.findChild<QRadioButton*>(u"use_album_cover_background"_s);
  ASSERT_NE(nullptr, checkbox_stretch);
  ASSERT_NE(nullptr, checkbox_keep_aspect_ratio);
  ASSERT_NE(nullptr, checkbox_do_not_cut);
  ASSERT_NE(nullptr, radiobutton_album_cover);

  // The options are only enabled with a background image.
  radiobutton_album_cover->setChecked(true);
  checkbox_stretch->setChecked(true);
  checkbox_keep_aspect_ratio->setChecked(true);
  EXPECT_TRUE(checkbox_do_not_cut->isEnabled());

  checkbox_keep_aspect_ratio->setChecked(false);
  EXPECT_FALSE(checkbox_do_not_cut->isEnabled());

  checkbox_stretch->setChecked(false);
  EXPECT_FALSE(checkbox_do_not_cut->isEnabled());
  checkbox_stretch->setChecked(true);
  EXPECT_TRUE(checkbox_keep_aspect_ratio->isEnabled());
  EXPECT_FALSE(checkbox_do_not_cut->isEnabled());

  checkbox_keep_aspect_ratio->setChecked(true);
  EXPECT_TRUE(checkbox_do_not_cut->isEnabled());

  // It's the same when the saved settings are loaded.
  for (const bool keep_aspect_ratio : {false, true}) {
    checkbox_keep_aspect_ratio->setChecked(keep_aspect_ratio);
    page.Save();
    page.Load();
    EXPECT_EQ(keep_aspect_ratio, checkbox_do_not_cut->isEnabled());
  }

}

// Regression test: the custom color set was deselected when a style without support for custom colors was selected, and not selected again with the previous style, so saving removed the custom colors.
TEST_F(AppearanceSettingsPageTest, CustomColorsAreRestoredAfterStyleWithoutCustomColors) {

  StartWithDarkColors();
  if (HasFatalFailure()) return;

  AppearanceSettingsPage page(nullptr, appearance_);
  ASSERT_TRUE(UseCustomColorSetChecked(&page));
  QComboBox *combobox_style = page.findChild<QComboBox*>(u"combobox_style"_s);
  ASSERT_NE(nullptr, combobox_style);
  const int style_index = combobox_style->currentIndex();

  SelectStyleWithoutCustomColors(combobox_style);
  if (HasFatalFailure()) return;
  EXPECT_FALSE(UseCustomColorSetChecked(&page));

  combobox_style->setCurrentIndex(style_index);
  EXPECT_TRUE(UseCustomColorSetChecked(&page));
  EXPECT_EQ(dark_window_color_, QApplication::palette().color(QPalette::Window));

  page.set_changed();
  page.Accept();
  Settings s;
  s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
  EXPECT_TRUE(s.value(QLatin1String(AppearanceSettings::kUseCustomColorSet)).toBool());
  for (const Appearance::ColorRole &color_role : Appearance::ColorRoles()) {
    EXPECT_EQ(Appearance::DarkColors().value(color_role.role), s.value(color_role.settings_key).value<QColor>());
  }
  s.endGroup();

}

// The custom color set selected before the dialog was cancelled is not selected when the style is changed after the settings are loaded again.
TEST_F(AppearanceSettingsPageTest, CancelledCustomColorsAreNotRestoredWithStyle) {

  AppearanceSettingsPage page(nullptr, appearance_);
  QComboBox *combobox_style = page.findChild<QComboBox*>(u"combobox_style"_s);
  ASSERT_NE(nullptr, combobox_style);
  const int style_index = combobox_style->currentIndex();

  SelectDarkColors(&page);
  if (HasFatalFailure()) return;
  SelectStyleWithoutCustomColors(combobox_style);
  if (HasFatalFailure()) return;
  page.Reject();
  page.Load();
  ASSERT_EQ(style_index, combobox_style->currentIndex());

  SelectStyleWithoutCustomColors(combobox_style);
  if (HasFatalFailure()) return;
  combobox_style->setCurrentIndex(style_index);
  EXPECT_FALSE(UseCustomColorSetChecked(&page));
  EXPECT_EQ(system_window_color_, QApplication::palette().color(QPalette::Window));

}

// Regression test: selecting the system color for the tab bar or the currently playing song replaced the chosen color, so it was lost when the custom color was selected again.
TEST_F(AppearanceSettingsPageTest, ChosenColorsAreKeptWhenSystemColorsAreSelected) {

  const QColor tabbar_color(1, 2, 3);
  const QColor playing_song_color(4, 5, 6);

  Settings s;
  s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
  s.setValue(AppearanceSettings::kTabBarSystemColor, false);
  s.setValue(AppearanceSettings::kTabBarColor, tabbar_color);
  s.setValue(AppearanceSettings::kPlaylistPlayingSongColor, playing_song_color);

  AppearanceSettingsPage page(nullptr, appearance_);
  QRadioButton *tabbar_system_color = page.findChild<QRadioButton*>(u"tabbar_system_color"_s);
  QRadioButton *tabbar_custom_color = page.findChild<QRadioButton*>(u"tabbar_custom_color"_s);
  QRadioButton *playing_song_color_system = page.findChild<QRadioButton*>(u"playlist_playing_song_color_system"_s);
  QRadioButton *playing_song_color_custom = page.findChild<QRadioButton*>(u"playlist_playing_song_color_custom"_s);
  QPushButton *select_tabbar_color = page.findChild<QPushButton*>(u"select_tabbar_color"_s);
  QPushButton *select_playing_song_color = page.findChild<QPushButton*>(u"select_playlist_playing_song_color"_s);
  ASSERT_NE(nullptr, tabbar_system_color);
  ASSERT_NE(nullptr, tabbar_custom_color);
  ASSERT_NE(nullptr, playing_song_color_system);
  ASSERT_NE(nullptr, playing_song_color_custom);
  ASSERT_NE(nullptr, select_tabbar_color);
  ASSERT_NE(nullptr, select_playing_song_color);
  const QString tabbar_color_style = select_tabbar_color->styleSheet();
  const QString playing_song_color_style = select_playing_song_color->styleSheet();

  // The buttons show the system colors while they are selected.
  tabbar_system_color->setChecked(true);
  playing_song_color_system->setChecked(true);
  EXPECT_NE(tabbar_color_style, select_tabbar_color->styleSheet());
  EXPECT_NE(playing_song_color_style, select_playing_song_color->styleSheet());

  tabbar_custom_color->setChecked(true);
  playing_song_color_custom->setChecked(true);
  EXPECT_EQ(tabbar_color_style, select_tabbar_color->styleSheet());
  EXPECT_EQ(playing_song_color_style, select_playing_song_color->styleSheet());

  page.Save();
  EXPECT_EQ(tabbar_color, s.value(AppearanceSettings::kTabBarColor).value<QColor>());
  EXPECT_EQ(playing_song_color, s.value(AppearanceSettings::kPlaylistPlayingSongColor).value<QColor>());

}

// The system colors are saved like before when they are selected, and used when the custom color is selected without a chosen color.
TEST_F(AppearanceSettingsPageTest, SystemColorsAreUsedWithoutChosenColors) {

  Settings s;
  s.beginGroup(QLatin1String(AppearanceSettings::kSettingsGroup));
  s.setValue(AppearanceSettings::kTabBarSystemColor, false);
  s.setValue(AppearanceSettings::kTabBarColor, QColor(1, 2, 3));
  s.setValue(AppearanceSettings::kPlaylistPlayingSongColor, QColor(4, 5, 6));

  AppearanceSettingsPage page(nullptr, appearance_);
  QRadioButton *tabbar_system_color = page.findChild<QRadioButton*>(u"tabbar_system_color"_s);
  QRadioButton *tabbar_custom_color = page.findChild<QRadioButton*>(u"tabbar_custom_color"_s);
  QRadioButton *playing_song_color_system = page.findChild<QRadioButton*>(u"playlist_playing_song_color_system"_s);
  QRadioButton *playing_song_color_custom = page.findChild<QRadioButton*>(u"playlist_playing_song_color_custom"_s);
  ASSERT_NE(nullptr, tabbar_system_color);
  ASSERT_NE(nullptr, tabbar_custom_color);
  ASSERT_NE(nullptr, playing_song_color_system);
  ASSERT_NE(nullptr, playing_song_color_custom);

  tabbar_system_color->setChecked(true);
  playing_song_color_system->setChecked(true);
  page.Save();
  EXPECT_TRUE(s.value(AppearanceSettings::kTabBarSystemColor).toBool());
  EXPECT_EQ(FancyTabWidget::DefaultTabbarBgColor(), s.value(AppearanceSettings::kTabBarColor).value<QColor>());
  EXPECT_FALSE(s.value(AppearanceSettings::kPlaylistPlayingSongColor).value<QColor>().isValid());

  page.Load();
  tabbar_custom_color->setChecked(true);
  playing_song_color_custom->setChecked(true);
  page.Save();
  EXPECT_FALSE(s.value(AppearanceSettings::kTabBarSystemColor).toBool());
  EXPECT_EQ(FancyTabWidget::DefaultTabbarBgColor(), s.value(AppearanceSettings::kTabBarColor).value<QColor>());
  EXPECT_EQ(Utilities::StyleHighlightColor(), s.value(AppearanceSettings::kPlaylistPlayingSongColor).value<QColor>());

}

// Regression test: the opacity was written to the label with the name of the option, and the label for the value always showed the default.
TEST_F(AppearanceSettingsPageTest, OpacityIsShownBesideSlider) {

  AppearanceSettingsPage page(nullptr, appearance_);
  page.Load();

  const QLabel *label = page.findChild<QLabel*>(u"label_background_image_opacity"_s);
  const QLabel *label_level = page.findChild<QLabel*>(u"label_background_image_opacity_level"_s);
  QSlider *slider = page.findChild<QSlider*>(u"slider_background_image_opacity"_s);
  ASSERT_NE(nullptr, label);
  ASSERT_NE(nullptr, label_level);
  ASSERT_NE(nullptr, slider);

  for (const int opacity : {75, 10}) {
    slider->setValue(opacity);
    EXPECT_EQ(u"Opacity"_s, label->text());
    EXPECT_EQ(QString::number(opacity) + u'%', label_level->text());
  }

}

}  // namespace
