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

#include <utility>

#include "gtest_include.h"

#include <QString>
#include <QVariant>
#include <QList>
#include <QCheckBox>
#include <QRadioButton>
#include <QSlider>
#include <QSpinBox>
#include <QComboBox>
#include <QApplication>
#include <QColor>
#include <QDialog>
#include <QTimer>
#include <QWidget>

#include "includes/shared_ptr.h"
#include "settings/settings.h"
#include "constants/notificationssettings.h"
#include "osd/osdbase.h"
#include "osd/osdpretty.h"
#include "settings/notificationssettingspage.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// An OSD without a system tray icon.
class TestOSD : public OSDBase {
 public:
  TestOSD() : OSDBase(SharedPtr<SystemTrayIconInterface>()) {}
  bool SupportsTrayPopups() const override { return false; }
};

// An OSD which supports all types.
class AllTypesOSD : public OSDBase {
 public:
  AllTypesOSD() : OSDBase(SharedPtr<SystemTrayIconInterface>()) {}
  bool SupportsNativeNotifications() const override { return true; }
  bool SupportsTrayPopups() const override { return true; }
};

class NotificationsSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override { RemoveSettings(); }

  void TearDown() override { RemoveSettings(); }

  static void RemoveSettings() {

    Settings s;
    s.remove(QLatin1String(OSDSettings::kSettingsGroup));
    s.remove(QLatin1String(OSDPrettySettings::kSettingsGroup));

  }

  static void SaveBackgroundOpacity(const double opacity) {

    Settings s;
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    s.setValue(OSDPrettySettings::kBackgroundOpacity, opacity);
    s.endGroup();

  }

  static QVariant SavedBackgroundOpacity() {

    Settings s;
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    const QVariant opacity = s.value(OSDPrettySettings::kBackgroundOpacity);
    s.endGroup();
    return opacity;

  }

  static void SaveTypeAndDisableDuration(const OSDSettings::Type type, const bool disable_duration) {

    Settings s;
    s.beginGroup(OSDSettings::kSettingsGroup);
    s.setValue(OSDSettings::kType, static_cast<int>(type));
    s.endGroup();
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    s.setValue(OSDPrettySettings::kDisableDuration, disable_duration);
    s.endGroup();

  }

  TestOSD osd_;
  AllTypesOSD all_types_osd_;
};

// Regression test: the opacity was truncated to a whole percent when the settings were loaded, so an opacity like 0.29, which is slightly below 29 percent as a floating point number, was saved one percent lower every time.
TEST_F(NotificationsSettingsPageTest, BackgroundOpacityIsKeptWhenLoadedAndSaved) {

  const QList<int> percents = QList<int>() << 29 << 57 << 58 << 85;
  for (const int percent : percents) {
    const double opacity = percent / 100.0;
    SaveBackgroundOpacity(opacity);

    NotificationsSettingsPage page(nullptr, &osd_);
    page.Load();
    QSlider *slider_opacity = page.findChild<QSlider*>(u"notifications_opacity"_s);
    ASSERT_NE(nullptr, slider_opacity);
    EXPECT_EQ(percent, slider_opacity->value());
    page.Save();

    EXPECT_DOUBLE_EQ(opacity, SavedBackgroundOpacity().toDouble()) << percent;
  }

}

TEST_F(NotificationsSettingsPageTest, AlbumCoverBackgroundIsSaved) {

  {
    NotificationsSettingsPage page(nullptr, &osd_);
    page.Load();
    QComboBox *combobox = page.findChild<QComboBox*>(u"notifications_bg_preset"_s);
    ASSERT_NE(nullptr, combobox);
    ASSERT_EQ(4, combobox->count());
    EXPECT_EQ(0, combobox->currentIndex());
  }

  {
    Settings s;
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    s.setValue(OSDPrettySettings::kBackgroundAlbumCoverColor, true);
    s.endGroup();
  }
  NotificationsSettingsPage page(nullptr, &osd_);
  page.Load();
  EXPECT_EQ(3, page.findChild<QComboBox*>(u"notifications_bg_preset"_s)->currentIndex());
  page.Save();

  Settings s;
  s.beginGroup(OSDPrettySettings::kSettingsGroup);
  EXPECT_TRUE(s.value(OSDPrettySettings::kBackgroundAlbumCoverColor).toBool());
  // The color for when there is no album cover is kept.
  EXPECT_EQ(OSDPrettySettings::kPresetBlue, static_cast<QRgb>(s.value(OSDPrettySettings::kBackgroundColor).toInt()));

}

// Closing the color dialog without choosing a color keeps the background.
TEST_F(NotificationsSettingsPageTest, CanceledColorKeepsAlbumCoverBackground) {

  {
    Settings s;
    s.beginGroup(OSDPrettySettings::kSettingsGroup);
    s.setValue(OSDPrettySettings::kBackgroundAlbumCoverColor, true);
    s.endGroup();
  }
  NotificationsSettingsPage page(nullptr, &osd_);
  page.Load();
  QComboBox *combobox = page.findChild<QComboBox*>(u"notifications_bg_preset"_s);
  combobox->setCurrentIndex(2);
  bool rejected = false;
  QTimer::singleShot(100, &page, [&rejected]() {
    if (QDialog *dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
      rejected = true;
      dialog->reject();
    }
  });
  ASSERT_TRUE(QMetaObject::invokeMethod(&page, "ChooseBgColor"));
  EXPECT_TRUE(rejected);
  EXPECT_EQ(3, combobox->currentIndex());
  page.Save();

  Settings s;
  s.beginGroup(OSDPrettySettings::kSettingsGroup);
  EXPECT_TRUE(s.value(OSDPrettySettings::kBackgroundAlbumCoverColor).toBool());

}

// The preview has the color of the song which is playing now, also when it changes while the settings are open.
TEST_F(NotificationsSettingsPageTest, PreviewFollowsAlbumCoverColor) {

  NotificationsSettingsPage page(nullptr, &osd_);
  page.Load();
  const QWidgetList widgets = QApplication::topLevelWidgets();
  QList<OSDPretty*> popups;
  for (QWidget *widget : widgets) {
    if (OSDPretty *popup = qobject_cast<OSDPretty*>(widget)) popups << popup;
  }
  // The preview and the popups of both OSDs.
  ASSERT_EQ(3, popups.count());
  for (const QColor &color : {QColor(Qt::red), QColor()}) {
    osd_.SetAlbumCoverColor(color);
    all_types_osd_.SetAlbumCoverColor(color);
    for (const OSDPretty *popup : std::as_const(popups)) EXPECT_EQ(color, popup->album_cover_color());
  }

}

// Regression test: the slider had the default maximum of 99, so the background could not be fully opaque, and a saved opacity of 1.0 was saved as 0.99.
TEST_F(NotificationsSettingsPageTest, BackgroundCanBeFullyOpaque) {

  SaveBackgroundOpacity(1.0);

  NotificationsSettingsPage page(nullptr, &osd_);
  page.Load();
  QSlider *slider_opacity = page.findChild<QSlider*>(u"notifications_opacity"_s);
  ASSERT_NE(nullptr, slider_opacity);
  EXPECT_EQ(100, slider_opacity->maximum());
  EXPECT_EQ(100, slider_opacity->value());
  page.Save();
  EXPECT_DOUBLE_EQ(1.0, SavedBackgroundOpacity().toDouble());

  // Selected with the slider.
  slider_opacity->setValue(50);
  slider_opacity->setValue(slider_opacity->maximum());
  page.Save();
  EXPECT_DOUBLE_EQ(1.0, SavedBackgroundOpacity().toDouble());

}

// Regression test: the duration was disabled when the settings were loaded with "Disable duration" on, also with native and tray notifications, which use the duration.
// On macOS all the options beside the type are disabled without pretty OSD, so only the duration itself is checked, not the widget it's in.
TEST_F(NotificationsSettingsPageTest, DisableDurationIsOnlyUsedWithPrettyOSD) {

  const QList<OSDSettings::Type> types = QList<OSDSettings::Type>() << OSDSettings::Type::Native << OSDSettings::Type::TrayPopup;
  for (const OSDSettings::Type type : types) {
    SaveTypeAndDisableDuration(type, true);

    NotificationsSettingsPage page(nullptr, &all_types_osd_);
    page.Load();
    QRadioButton *radiobutton = page.findChild<QRadioButton*>(type == OSDSettings::Type::Native ? u"notifications_native"_s : u"notifications_tray"_s);
    QRadioButton *radiobutton_pretty = page.findChild<QRadioButton*>(u"notifications_pretty"_s);
    QCheckBox *checkbox_disable_duration = page.findChild<QCheckBox*>(u"notifications_disable_duration"_s);
    QSpinBox *spinbox_duration = page.findChild<QSpinBox*>(u"notifications_duration"_s);
    ASSERT_NE(nullptr, radiobutton);
    ASSERT_NE(nullptr, radiobutton_pretty);
    ASSERT_NE(nullptr, checkbox_disable_duration);
    ASSERT_NE(nullptr, spinbox_duration);
    ASSERT_TRUE(radiobutton->isChecked());
    EXPECT_TRUE(checkbox_disable_duration->isChecked());
    EXPECT_FALSE(checkbox_disable_duration->isEnabled());
    EXPECT_TRUE(spinbox_duration->isEnabledTo(spinbox_duration->parentWidget())) << static_cast<int>(type);

    radiobutton_pretty->setChecked(true);
    EXPECT_FALSE(spinbox_duration->isEnabled());
    radiobutton->setChecked(true);
    EXPECT_TRUE(spinbox_duration->isEnabledTo(spinbox_duration->parentWidget()));
  }

}

TEST_F(NotificationsSettingsPageTest, DisableDurationDisablesDurationWithPrettyOSD) {

  SaveTypeAndDisableDuration(OSDSettings::Type::Pretty, true);

  NotificationsSettingsPage page(nullptr, &all_types_osd_);
  page.Load();
  QRadioButton *radiobutton_pretty = page.findChild<QRadioButton*>(u"notifications_pretty"_s);
  QCheckBox *checkbox_disable_duration = page.findChild<QCheckBox*>(u"notifications_disable_duration"_s);
  QSpinBox *spinbox_duration = page.findChild<QSpinBox*>(u"notifications_duration"_s);
  ASSERT_NE(nullptr, radiobutton_pretty);
  ASSERT_NE(nullptr, checkbox_disable_duration);
  ASSERT_NE(nullptr, spinbox_duration);
  ASSERT_TRUE(radiobutton_pretty->isChecked());
  EXPECT_TRUE(checkbox_disable_duration->isEnabled());
  EXPECT_FALSE(spinbox_duration->isEnabled());

  checkbox_disable_duration->setChecked(false);
  EXPECT_TRUE(spinbox_duration->isEnabled());
  checkbox_disable_duration->setChecked(true);
  EXPECT_FALSE(spinbox_duration->isEnabled());

}

}  // namespace
