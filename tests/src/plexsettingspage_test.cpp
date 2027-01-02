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

#include <memory>

#include <QObject>
#include <QCheckBox>
#include <QComboBox>
#include <QString>
#include <QUrl>

#include "settings/settings.h"
#include "constants/plexsettings.h"
#include "plex/plexservice.h"
#include "settings/plexsettingspage.h"

using std::make_unique;
using namespace Qt::Literals::StringLiterals;

namespace {

class PlexSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings s;
    s.remove(QLatin1String(PlexSettings::kSettingsGroup));
    s.beginGroup(PlexSettings::kSettingsGroup);
    s.setValue(PlexSettings::kEnabled, false);
    s.endGroup();
    page_ = make_unique<PlexSettingsPage>(nullptr, nullptr);
    server_url_ = page_->findChild<QComboBox*>(u"server_url"_s);
    ASSERT_NE(nullptr, server_url_);
  }

  void TearDown() override {
    page_.reset();
    Settings s;
    s.remove(QLatin1String(PlexSettings::kSettingsGroup));
  }

  void CancelAndOpenAgain() const {
    page_->Reject();
    page_->Load();
  }

  void ChangeOtherOptionAndApply() const {
    QCheckBox *verify_certificate = page_->findChild<QCheckBox*>(u"checkbox_verify_certificate"_s);
    ASSERT_NE(nullptr, verify_certificate);
    verify_certificate->toggle();
    page_->Apply();
  }

  void FindServer() const {
    PlexService::Server server;
    server.name = u"Server"_s;
    server.url = QUrl(u"https://server.example.com:32400"_s);
    server.machine_identifier = u"machine"_s;
    ASSERT_TRUE(QMetaObject::invokeMethod(&*page_, "ServersFound", Qt::DirectConnection, Q_ARG(PlexService::ServerList, PlexService::ServerList() << server)));
  }

  static QString SavedValue(const char *key) {
    Settings s;
    s.beginGroup(PlexSettings::kSettingsGroup);
    return s.value(key).toString();
  }

  std::unique_ptr<PlexSettingsPage> page_;
  QComboBox *server_url_ = nullptr;
};

// Regression test: the server was not cleared when no server was saved, so a cancelled server URL was shown again, and saved when another option was changed.
TEST_F(PlexSettingsPageTest, CancelledServerUrlIsNotShownOrSaved) {

  page_->Load();
  server_url_->setCurrentText(u"http://cancelled.example.com:32400"_s);

  CancelAndOpenAgain();
  EXPECT_EQ(QString(), server_url_->currentText());

  ChangeOtherOptionAndApply();
  EXPECT_EQ(QString(), SavedValue(PlexSettings::kServerUrl));
  EXPECT_EQ(QString(), SavedValue(PlexSettings::kServerMachineIdentifier));

}

// Regression test: the server selected after login looked like it was saved when it was cancelled, but applying the settings didn't save it.
TEST_F(PlexSettingsPageTest, CancelledServerFromListIsNotSelected) {

  page_->Load();
  FindServer();
  ASSERT_EQ(u"Server"_s, server_url_->currentText());

  CancelAndOpenAgain();
  EXPECT_EQ(-1, server_url_->currentIndex());
  EXPECT_EQ(QString(), server_url_->currentText());

  // The server can still be selected.
  ASSERT_EQ(1, server_url_->count());
  server_url_->setCurrentIndex(0);
  page_->Apply();
  EXPECT_EQ(u"machine"_s, SavedValue(PlexSettings::kServerMachineIdentifier));

  // The saved server is shown again after a cancelled change.
  server_url_->setCurrentText(u"http://cancelled.example.com:32400"_s);
  CancelAndOpenAgain();
  EXPECT_EQ(0, server_url_->currentIndex());
  EXPECT_EQ(u"Server"_s, server_url_->currentText());

}

TEST_F(PlexSettingsPageTest, SavedServerUrlIsShownAfterCancel) {

  page_->Load();
  server_url_->setCurrentText(u"http://saved.example.com:32400"_s);
  page_->Apply();
  EXPECT_EQ(u"http://saved.example.com:32400"_s, SavedValue(PlexSettings::kServerUrl));

  server_url_->setCurrentText(u"http://cancelled.example.com:32400"_s);
  CancelAndOpenAgain();
  EXPECT_EQ(u"http://saved.example.com:32400"_s, server_url_->currentText());

}

}  // namespace
