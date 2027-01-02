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

#include <QVariant>
#include <QString>
#include <QGroupBox>
#include <QSpinBox>

#include "settings/settings.h"
#include "constants/networkproxysettings.h"
#include "settings/networkproxysettingspage.h"

using namespace Qt::Literals::StringLiterals;

namespace {

class NetworkProxySettingsPageTest : public ::testing::TestWithParam<bool> {
 protected:
  void SetUp() override {
    Settings s;
    s.remove(QLatin1String(NetworkProxySettings::kSettingsGroup));
  }

  void TearDown() override {
    Settings s;
    s.remove(QLatin1String(NetworkProxySettings::kSettingsGroup));
  }

  static void SetUseAuthentication(const bool use_authentication) {
    Settings s;
    s.beginGroup(NetworkProxySettings::kSettingsGroup);
    s.setValue(NetworkProxySettings::kUseAuthentication, use_authentication);
    s.endGroup();
  }

  static void SetPort(const int port) {
    Settings s;
    s.beginGroup(NetworkProxySettings::kSettingsGroup);
    s.setValue(NetworkProxySettings::kPort, port);
    s.endGroup();
  }

  static QVariant SavedPort() {
    Settings s;
    s.beginGroup(NetworkProxySettings::kSettingsGroup);
    return s.value(NetworkProxySettings::kPort);
  }

  static bool SavedUseAuthentication() {
    Settings s;
    s.beginGroup(NetworkProxySettings::kSettingsGroup);
    return s.value(NetworkProxySettings::kUseAuthentication).toBool();
  }
};

// Regression test: checkable group boxes were not checked for changes, so the settings were not saved when only the use of authentication was changed.
TEST_P(NetworkProxySettingsPageTest, ChangingOnlyUseAuthenticationIsSaved) {

  const bool use_authentication = GetParam();
  SetUseAuthentication(!use_authentication);

  NetworkProxySettingsPage page(nullptr);
  page.Load();
  QGroupBox *proxy_auth = page.findChild<QGroupBox*>(u"proxy_auth"_s);
  ASSERT_NE(nullptr, proxy_auth);
  ASSERT_EQ(!use_authentication, proxy_auth->isChecked());

  proxy_auth->setChecked(use_authentication);
  page.Apply();
  EXPECT_EQ(use_authentication, SavedUseAuthentication());

  // The page can stay open after applying the settings.
  proxy_auth->setChecked(!use_authentication);
  page.Apply();
  EXPECT_EQ(!use_authentication, SavedUseAuthentication());

}

// Settings changed by something else are not overwritten when nothing was changed on the page.
TEST_P(NetworkProxySettingsPageTest, UnchangedUseAuthenticationIsNotSaved) {

  const bool use_authentication = GetParam();
  SetUseAuthentication(use_authentication);
  SetPort(8080);

  NetworkProxySettingsPage page(nullptr);
  page.Load();
  SetUseAuthentication(!use_authentication);
  page.Apply();
  EXPECT_EQ(!use_authentication, SavedUseAuthentication());

}

// Regression test: the default port was not used when loading the settings, so port 0 was shown, and saved the first time the settings were saved.
TEST_F(NetworkProxySettingsPageTest, DefaultPortIsShownAndSaved) {

  NetworkProxySettingsPage page(nullptr);
  page.Load();
  QSpinBox *proxy_port = page.findChild<QSpinBox*>(u"proxy_port"_s);
  ASSERT_NE(nullptr, proxy_port);
  EXPECT_EQ(8080, proxy_port->value());

  page.Apply();
  EXPECT_EQ(8080, SavedPort().toInt());

}

// Port 0 saved by previous versions is replaced with the default port the next time the settings are saved.
TEST_F(NetworkProxySettingsPageTest, SavedPortZeroIsReplaced) {

  SetPort(0);

  NetworkProxySettingsPage page(nullptr);
  page.Load();
  QSpinBox *proxy_port = page.findChild<QSpinBox*>(u"proxy_port"_s);
  ASSERT_NE(nullptr, proxy_port);
  EXPECT_EQ(8080, proxy_port->value());

  page.Apply();
  EXPECT_EQ(8080, SavedPort().toInt());

}

TEST_F(NetworkProxySettingsPageTest, SavedPortIsKept) {

  SetPort(3128);

  NetworkProxySettingsPage page(nullptr);
  page.Load();
  QSpinBox *proxy_port = page.findChild<QSpinBox*>(u"proxy_port"_s);
  ASSERT_NE(nullptr, proxy_port);
  EXPECT_EQ(3128, proxy_port->value());

  // Nothing is changed, so the settings are not saved.
  SetPort(3129);
  page.Apply();
  EXPECT_EQ(3129, SavedPort().toInt());

  // Port 0 can't be entered.
  proxy_port->setValue(0);
  EXPECT_EQ(1, proxy_port->value());

}

INSTANTIATE_TEST_SUITE_P(UseAuthentication, NetworkProxySettingsPageTest, ::testing::Bool());

}  // namespace
