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
#include <QStringList>
#include <QVariant>
#include <QList>
#include <QCheckBox>
#include <QWidget>
#include <QRadioButton>
#include <QSlider>
#include <QSpinBox>

#include "includes/shared_ptr.h"
#include "settings/settings.h"
#include "constants/notificationssettings.h"
#include "osd/osdbase.h"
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

// Regression test: the labels were enabled at first when the custom text was off, while the fields next to them were disabled.
TEST_F(NotificationsSettingsPageTest, CustomTextLabelsAreOnlyEnabledWithCustomText) {

  NotificationsSettingsPage page(nullptr, &osd_);
  page.Load();

  QCheckBox *checkbox_custom_text = page.findChild<QCheckBox*>(u"notifications_custom_text_enabled"_s);
  ASSERT_NE(nullptr, checkbox_custom_text);
  ASSERT_FALSE(checkbox_custom_text->isChecked());

  const QStringList names = QStringList() << u"label_summary"_s << u"label_body"_s << u"notifications_custom_text1"_s << u"notifications_custom_text2"_s << u"notifications_exp_chooser1"_s << u"notifications_exp_chooser2"_s << u"notifications_preview"_s;
  for (const bool enabled : {false, true, false}) {
    checkbox_custom_text->setChecked(enabled);
    for (const QString &name : names) {
      const QWidget *widget = page.findChild<QWidget*>(name);
      ASSERT_NE(nullptr, widget);
      EXPECT_EQ(enabled, widget->isEnabledTo(widget->parentWidget())) << name.toStdString();
    }
  }

}

}  // namespace
