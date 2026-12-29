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

#include <utility>

#include "gtest_include.h"

#include <QString>
#include <QVariant>
#include <QList>
#include <QSlider>
#include <QComboBox>
#include <QApplication>
#include <QColor>
#include <QDialog>
#include <QTimer>
#include <QWidget>

#include "includes/shared_ptr.h"
#include "core/settings.h"
#include "constants/notificationssettings.h"
#include "osd/osdbase.h"
#include "osd/osdpretty.h"
#include "settings/notificationssettingspage.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// An OSD without a system tray icon.
class TestOSD : public OSDBase {
 public:
  TestOSD() : OSDBase(SharedPtr<SystemTrayIcon>()) {}
  bool SupportsTrayPopups() const override { return false; }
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

  TestOSD osd_;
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
  // The preview and the popup of the OSD itself.
  ASSERT_EQ(2, popups.count());
  for (const QColor &color : {QColor(Qt::red), QColor()}) {
    osd_.SetAlbumCoverColor(color);
    for (const OSDPretty *popup : std::as_const(popups)) EXPECT_EQ(color, popup->album_cover_color());
  }

}

}  // namespace
