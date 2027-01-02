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
#include <QLineEdit>

#include "settings/settings.h"
#include "settings/settingsmigration.h"
#include "constants/acoustidsettings.h"
#include "settings/acoustidsettingspage.h"
#include "tagfetcher/acoustidclient.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class AcoustidSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings s;
    s.remove(QLatin1String(AcoustidSettings::kSettingsGroup));
  }

  void TearDown() override {
    Settings s;
    s.remove(QLatin1String(AcoustidSettings::kSettingsGroup));
  }
};

// Regression test: the field stayed disabled, because the field and the widget around it were enabled separately.
TEST_F(AcoustidSettingsPageTest, AppApiKeyCanBeEntered) {

  AcoustidSettingsPage page(nullptr, nullptr);
  page.Load();

  const QLineEdit *app_api_key = page.findChild<QLineEdit*>(u"app_api_key"_s);
  const QLineEdit *user_api_key = page.findChild<QLineEdit*>(u"user_api_key"_s);
  QCheckBox *checkbox = page.findChild<QCheckBox*>(u"checkbox_use_custom_api_key"_s);
  ASSERT_TRUE(app_api_key);
  ASSERT_TRUE(user_api_key);
  ASSERT_TRUE(checkbox);

  // The user API key is always needed.
  EXPECT_TRUE(user_api_key->isEnabled());

  // Without a compiled key there is no checkbox, and the app API key is always needed.
  EXPECT_EQ(AcoustidClient::HasCompiledApiKey(), !checkbox->isHidden());
  if (AcoustidClient::HasCompiledApiKey()) {
    EXPECT_FALSE(app_api_key->isEnabled());
    checkbox->setChecked(true);
    EXPECT_TRUE(app_api_key->isEnabled());
    checkbox->setChecked(false);
    EXPECT_FALSE(app_api_key->isEnabled());
  }
  else {
    EXPECT_TRUE(app_api_key->isEnabled());
  }

}

// A custom key saved by a version before the user API key was added is kept when upgrading.
TEST_F(AcoustidSettingsPageTest, CustomApiKeyOfOlderVersionIsMigrated) {

  {
    Settings s;
    s.beginGroup(QLatin1String(AcoustidSettings::kSettingsGroup));
    s.setValue("use_custom_api_key", true);
    s.setValue("api_key", u"customkey"_s);
    s.endGroup();
  }

  SettingsMigration::Migrate();

  AcoustidSettingsPage page(nullptr, nullptr);
  page.Load();

  const QLineEdit *app_api_key = page.findChild<QLineEdit*>(u"app_api_key"_s);
  const QCheckBox *checkbox = page.findChild<QCheckBox*>(u"checkbox_use_custom_api_key"_s);
  ASSERT_TRUE(app_api_key);
  ASSERT_TRUE(checkbox);
  EXPECT_EQ(u"customkey"_s, app_api_key->text());
  EXPECT_TRUE(app_api_key->isEnabled());
  if (AcoustidClient::HasCompiledApiKey()) {
    EXPECT_TRUE(checkbox->isChecked());
  }

}

}  // namespace
