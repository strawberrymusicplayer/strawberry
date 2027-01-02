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

#include <memory>

#include "gtest_include.h"

#include <QDesktopServices>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QString>
#include <QUrl>
#include <QUrlQuery>
#include <QVariant>

#include "test_utils.h"
#include "includes/shared_ptr.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "core/urlhandlers.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "covermanager/albumcoverloader.h"
#include "constants/qobuzsettings.h"
#include "streaming/streamingservices.h"
#include "qobuz/qobuzservice.h"
#include "settings/qobuzsettingspage.h"

using std::make_shared;
using std::make_unique;
using namespace Qt::Literals::StringLiterals;

namespace {

constexpr int kSavedSearchDelay = 1000;
constexpr int kChangedSearchDelay = 2000;

class QobuzSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings s;
    s.remove(QLatin1String(QobuzSettings::kSettingsGroup));
    s.beginGroup(QobuzSettings::kSettingsGroup);
    s.setValue(QobuzSettings::kEnabled, true);
    s.setValue(QobuzSettings::kSearchDelay, kSavedSearchDelay);
    s.endGroup();
    s.sync();

    // The login page must not be opened in a real web browser.
    QDesktopServices::setUrlHandler(u"https"_s, &url_handler_, "OpenUrl");

    service_ = CreateService();
    streaming_services_ = make_shared<StreamingServices>();
    streaming_services_->AddService(service_);
    page_ = make_unique<QobuzSettingsPage>(nullptr, streaming_services_, make_shared<NetworkAccessManager>());
    page_->Load();
  }

  void TearDown() override {
    page_.reset();
    QDesktopServices::unsetUrlHandler(u"https"_s);
    Settings s;
    s.remove(QLatin1String(QobuzSettings::kSettingsGroup));
  }

  static SharedPtr<QobuzService> CreateService() {
    return make_shared<QobuzService>(make_shared<TaskManager>(), make_shared<MemoryDatabase>(nullptr), make_shared<NetworkAccessManager>(), make_shared<UrlHandlers>(), make_shared<AlbumCoverLoader>(nullptr));
  }

  static QVariant SavedValue(const char *key) {
    Settings s;
    s.beginGroup(QobuzSettings::kSettingsGroup);
    return s.value(key);
  }

  void EnterAndLogin() const {
    page_->findChild<QSpinBox*>(u"searchdelay"_s)->setValue(kChangedSearchDelay);
    page_->findChild<QLineEdit*>(u"app_id"_s)->setText(u"entered_id"_s);
    page_->findChild<QLineEdit*>(u"app_secret"_s)->setText(u"entered_secret"_s);
    page_->findChild<QLineEdit*>(u"private_key"_s)->setText(u"entered_key"_s);
    page_->findChild<QPushButton*>(u"button_login"_s)->click();
  }

  TestUrlHandler url_handler_;
  SharedPtr<QobuzService> service_;
  SharedPtr<StreamingServices> streaming_services_;
  std::unique_ptr<QobuzSettingsPage> page_;
};

// Regression test: the session was saved without the API credentials when the dialog was cancelled, so the login was lost after a restart.
TEST_F(QobuzSettingsPageTest, EnteredCredentialsAreKeptWhenCancelledAfterLogin) {

  EnterAndLogin();
  ASSERT_EQ(1, url_handler_.urls().count());
  EXPECT_EQ(u"entered_id"_s, QUrlQuery(url_handler_.urls().constFirst()).queryItemValue(u"ext_app_id"_s));
  page_->Reject();

  EXPECT_EQ(u"entered_id"_s, SavedValue(QobuzSettings::kAppId).toString());
  EXPECT_EQ(u"entered_secret"_s, SavedValue(QobuzSettings::kAppSecret).toString());
  EXPECT_EQ(u"entered_key"_s, SavedValue(QobuzSettings::kPrivateKey).toString());

  // The service saves the token when the login is finished.
  Settings s;
  s.beginGroup(QobuzSettings::kSettingsGroup);
  s.setValue(QobuzSettings::kUserAuthToken, u"token"_s);
  s.endGroup();
  s.sync();
  EXPECT_TRUE(CreateService()->authenticated());

  // The other options are not saved by the login.
  EXPECT_EQ(kSavedSearchDelay, SavedValue(QobuzSettings::kSearchDelay).toInt());

}

}  // namespace
