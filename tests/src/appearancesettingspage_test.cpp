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
#include <QCoreApplication>
#include <QGuiApplication>
#include <QStyleHints>
#include <QTest>
#include <QWidget>
#include <QListWidget>
#include <QVBoxLayout>
#include <QString>
#include <QList>
#include <QMap>
#include <QColor>
#include <QPalette>
#include <QStyle>
#include <QCheckBox>
#include <QPushButton>
#include <QRadioButton>

#include "includes/shared_ptr.h"
#include "core/appearance.h"
#include "settings/settings.h"
#include "utilities/colorutils.h"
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

// The colors stay light or dark, have the hue of the album cover, and all text is readable, also for covers with extreme colors.
TEST_F(AppearanceSettingsPageTest, AlbumCoverColorsAreReadable) {

  const QPalette light_palette = QApplication::palette();
  QPalette dark_palette = light_palette;
  for (const Appearance::ColorRole &color_role : Appearance::ColorRoles()) {
    dark_palette.setColor(color_role.role, Appearance::DarkColors().value(color_role.role));
  }

  QList<QColor> cover_colors = QList<QColor>() << Qt::black << Qt::white << Qt::gray << Qt::yellow << Qt::blue;
  for (int hue = 0; hue < 360; hue += 20) cover_colors << QColor::fromHsv(hue, 255, 255) << QColor::fromHsv(hue, 120, 90);

  for (const QPalette &palette : {light_palette, dark_palette}) {
    for (const QColor &cover_color : cover_colors) {
      SCOPED_TRACE(cover_color.name().toStdString());
      const QMap<QPalette::ColorRole, QColor> colors = Appearance::AlbumCoverColors(palette, cover_color);
      for (const Appearance::ColorRole &color_role : Appearance::ColorRoles()) {
        EXPECT_TRUE(colors.value(color_role.role).isValid());
      }
      EXPECT_EQ(Utilities::IsColorDark(palette.color(QPalette::Window)), Utilities::IsColorDark(colors.value(QPalette::Window)));
      EXPECT_GE(Utilities::ColorContrast(colors.value(QPalette::WindowText), colors.value(QPalette::Window)), 6.8F);
      EXPECT_GE(Utilities::ColorContrast(colors.value(QPalette::Text), colors.value(QPalette::Base)), 6.8F);
      EXPECT_GE(Utilities::ColorContrast(colors.value(QPalette::Text), colors.value(QPalette::AlternateBase)), 4.5F);
      EXPECT_GE(Utilities::ColorContrast(colors.value(QPalette::ButtonText), colors.value(QPalette::Button)), 6.8F);
      EXPECT_GE(Utilities::ColorContrast(colors.value(QPalette::ToolTipText), colors.value(QPalette::ToolTipBase)), 6.8F);
      EXPECT_GE(Utilities::ColorContrast(colors.value(QPalette::HighlightedText), colors.value(QPalette::Highlight)), 4.4F);
      EXPECT_GE(Utilities::ColorContrast(colors.value(QPalette::Highlight), colors.value(QPalette::Base)), 2.9F);
    }
  }

}

// The palette follows the album cover only when it's the saved setting, and the preview is restored by Cancel.
TEST_F(AppearanceSettingsPageTest, AlbumCoverColorSet) {

  const auto window_color = []() { return QApplication::palette().color(QPalette::Window); };
  const QColor system_highlight_color = QApplication::palette().color(QPalette::Highlight);
  const auto cover_window_color = [this](const QColor &color) { return Appearance::AlbumCoverColors(appearance_->system_palette(), color).value(QPalette::Window); };

  appearance_->SetAlbumCoverColor(Qt::red);
  EXPECT_EQ(system_window_color_, window_color());

  {
    AppearanceSettingsPage page(nullptr, appearance_);
    QRadioButton *radiobutton = page.findChild<QRadioButton*>(u"use_album_cover_color_set"_s);
    ASSERT_NE(nullptr, radiobutton);
    EXPECT_FALSE(radiobutton->isChecked());
    radiobutton->setChecked(true);
    EXPECT_EQ(cover_window_color(Qt::red), window_color());
    page.Reject();
    EXPECT_EQ(system_window_color_, window_color());
    EXPECT_EQ(system_highlight_color, QApplication::palette().color(QPalette::Highlight));
  }
  appearance_->SetAlbumCoverColor(Qt::green);
  EXPECT_EQ(system_window_color_, window_color());

  {
    AppearanceSettingsPage page(nullptr, appearance_);
    page.findChild<QRadioButton*>(u"use_album_cover_color_set"_s)->setChecked(true);
    page.Apply();
  }
  EXPECT_EQ(cover_window_color(Qt::green), window_color());
  // The next songs are based on the system colors, not on the colors of the previous album cover.
  appearance_->SetAlbumCoverColor(Qt::blue);
  EXPECT_EQ(cover_window_color(Qt::blue), window_color());
  appearance_->SetAlbumCoverColor(QColor());
  EXPECT_EQ(system_window_color_, window_color());
  EXPECT_EQ(system_highlight_color, QApplication::palette().color(QPalette::Highlight));

  // Used again after a restart.
  appearance_ = make_shared<Appearance>();
  appearance_->set_default_style(QApplication::style()->objectName());
  appearance_->LoadCustomPaletteColors();
  appearance_->SetAlbumCoverColor(Qt::blue);
  EXPECT_EQ(cover_window_color(Qt::blue), window_color());

  // The custom colors don't keep the highlight color of the album cover, also when the song changes while the settings are open.
  AppearanceSettingsPage page(nullptr, appearance_);
  EXPECT_TRUE(page.findChild<QRadioButton*>(u"use_album_cover_color_set"_s)->isChecked());
  SelectDarkColors(&page);
  EXPECT_EQ(dark_window_color_, window_color());
  EXPECT_EQ(system_highlight_color, QApplication::palette().color(QPalette::Highlight));
  appearance_->SetAlbumCoverColor(Qt::red);
  EXPECT_EQ(dark_window_color_, window_color());
  page.Apply();
  EXPECT_EQ(dark_window_color_, window_color());
  EXPECT_EQ(system_highlight_color, QApplication::palette().color(QPalette::Highlight));
  appearance_->SetAlbumCoverColor(Qt::green);
  EXPECT_EQ(dark_window_color_, window_color());

}

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
// Regression test: the colors of the album cover were still based on the previous system colors after changing between light and dark.
TEST_F(AppearanceSettingsPageTest, ColorSchemeChangeUpdatesAlbumCoverColors) {

  appearance_->set_use_album_cover_color_set(true);
  appearance_->SetAlbumCoverColor(Qt::red);

  QPalette dark_palette = appearance_->system_palette();
  dark_palette.setColor(QPalette::Window, QColor(30, 30, 30));
  appearance_->set_system_palette(dark_palette);
  Q_EMIT QGuiApplication::styleHints()->colorSchemeChanged(Qt::ColorScheme::Dark);
  QCoreApplication::processEvents();

  EXPECT_EQ(Appearance::AlbumCoverColors(dark_palette, Qt::red).value(QPalette::Window), QApplication::palette().color(QPalette::Window));

}
#endif

// Regression test: setting the same colors again, for example when opening the settings or clicking Cancel, left the lists and buttons with the system colors, while the window kept the colors of the album cover.
TEST_F(AppearanceSettingsPageTest, SameColorsAgainUpdatesAllWidgets) {

  QWidget window;
  QVBoxLayout *layout = new QVBoxLayout(&window);
  QListWidget *list = new QListWidget(&window);
  QPushButton *button = new QPushButton(&window);
  QRadioButton *radiobutton = new QRadioButton(&window);
  layout->addWidget(list);
  layout->addWidget(button);
  layout->addWidget(radiobutton);
  // Widgets with a style sheet, like in the main window, don't get the palette from their parent.
  window.setStyleSheet(u"#playlist { background-color: red; }"_s);
  window.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&window));

  const QList<const QWidget*> widgets = QList<const QWidget*>() << &window << list << button << radiobutton;
  const auto check_colors = [&widgets]() {
    QCoreApplication::processEvents();
    const QPalette palette = QApplication::palette();
    for (const QWidget *widget : widgets) {
      SCOPED_TRACE(widget->metaObject()->className());
      for (const QPalette::ColorRole role : {QPalette::Window, QPalette::Base, QPalette::Button, QPalette::Highlight}) {
        EXPECT_EQ(palette.color(role), widget->palette().color(role));
      }
    }
  };

  // Without any colors set explicitly, this is the palette of the system, like when Strawberry is started.
  QPalette system_palette = appearance_->system_palette();
  system_palette.setResolveMask(0);
  appearance_->set_system_palette(system_palette);

  appearance_->set_use_album_cover_color_set(true);
  appearance_->SetAlbumCoverColor(QColor(190, 110, 70));
  check_colors();
  appearance_->ApplyAlbumCoverColors(system_palette);
  EXPECT_NE(system_window_color_, QApplication::palette().color(QPalette::Window));
  check_colors();

  // Platform themes like GTK set a palette for these widgets when the system palette is set, the platform used for the tests doesn't.
  for (int i = 0; i < 2; ++i) {
    QApplication::setPalette(system_palette);
    QPalette theme_palette = QApplication::palette();
    theme_palette.setResolveMask(~QPalette::ResolveMask(0));
    QApplication::setPalette(theme_palette, "QAbstractItemView");
    QApplication::setPalette(theme_palette, "QAbstractButton");
    Appearance::SetCustomPaletteColors(Appearance::DarkColors());
    EXPECT_EQ(dark_window_color_, QApplication::palette().color(QPalette::Window));
    check_colors();
  }

  appearance_->SetAlbumCoverColor(QColor());
  check_colors();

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

}  // namespace
