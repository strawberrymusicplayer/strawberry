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

#include <gst/gst.h>

#include "gtest_include.h"

#include <QApplication>
#include <QDesktopServices>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QList>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QVariant>
#include <QWidget>

#include "test_utils.h"
#include "messageboxreader.h"
#include "includes/shared_ptr.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "constants/spotifysettings.h"
#include "streaming/streamingservices.h"
#include "spotify/spotifyservice.h"
#include "settings/spotifysettingspage.h"

using std::make_shared;
using std::make_unique;
using namespace Qt::Literals::StringLiterals;

namespace {

constexpr int kSavedSearchDelay = 1000;
constexpr int kChangedSearchDelay = 2000;

class SpotifySettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    gst_init(nullptr, nullptr);

    Settings s;
    s.remove(QLatin1String(SpotifySettings::kSettingsGroup));
    s.beginGroup(SpotifySettings::kSettingsGroup);
    s.setValue(SpotifySettings::kEnabled, true);
    s.setValue(SpotifySettings::kUseCustomApiCredentials, true);
    s.setValue(SpotifySettings::kClientId, u"saved_id"_s);
    s.setValue(SpotifySettings::kClientSecret, u"saved_secret"_s);
    s.setValue(SpotifySettings::kSearchDelay, kSavedSearchDelay);
    s.setValue("token_type", u"Bearer"_s);
    s.setValue("access_token", u"access_token"_s);
    s.endGroup();
    s.sync();

    // The login page must not be opened in a real web browser.
    QDesktopServices::setUrlHandler(u"https"_s, &url_handler_, "OpenUrl");

    SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
    service_ = make_shared<SpotifyService>(task_manager, make_shared<MemoryDatabase>(task_manager), make_shared<NetworkAccessManager>(), nullptr);
    streaming_services_ = make_shared<StreamingServices>();
    streaming_services_->AddService(service_);

    page_ = make_unique<SpotifySettingsPage>(nullptr, streaming_services_);
    page_->Load();
    page_->show();
    client_id_ = page_->findChild<QLineEdit*>(u"client_id"_s);
    client_secret_ = page_->findChild<QLineEdit*>(u"client_secret"_s);
    button_login_ = page_->findChild<QPushButton*>(u"button_login"_s);
    signed_in_ = page_->findChild<QWidget*>(u"signed_in"_s);
    ASSERT_NE(nullptr, client_id_);
    ASSERT_NE(nullptr, client_secret_);
    ASSERT_NE(nullptr, button_login_);
    ASSERT_NE(nullptr, signed_in_);
    ASSERT_TRUE(service_->authenticated());
    ASSERT_FALSE(signed_in_->isHidden());
  }

  void TearDown() override {
    page_.reset();
    QDesktopServices::unsetUrlHandler(u"https"_s);
    Settings s;
    s.remove(QLatin1String(SpotifySettings::kSettingsGroup));
  }

  static QVariant SavedValue(const char *key) {
    Settings s;
    s.beginGroup(SpotifySettings::kSettingsGroup);
    return s.value(key);
  }

  TestUrlHandler url_handler_;
  SharedPtr<SpotifyService> service_;
  SharedPtr<StreamingServices> streaming_services_;
  std::unique_ptr<SpotifySettingsPage> page_;
  QLineEdit *client_id_ = nullptr;
  QLineEdit *client_secret_ = nullptr;
  QPushButton *button_login_ = nullptr;
  QWidget *signed_in_ = nullptr;
};

// Regression test: the login used the saved API credentials instead of the ones entered on the page.
TEST_F(SpotifySettingsPageTest, LoginUsesEnteredCredentials) {

  QSpinBox *search_delay = page_->findChild<QSpinBox*>(u"searchdelay"_s);
  ASSERT_NE(nullptr, search_delay);
  search_delay->setValue(kChangedSearchDelay);
  client_id_->setText(u"entered_id"_s);
  client_secret_->setText(u"entered_secret"_s);
  button_login_->click();

  ASSERT_EQ(1, url_handler_.urls().count());
  EXPECT_EQ(u"entered_id"_s, QUrlQuery(url_handler_.urls().constFirst()).queryItemValue(u"client_id"_s));
  EXPECT_EQ(u"entered_id"_s, SavedValue(SpotifySettings::kClientId).toString());
  EXPECT_EQ(u"entered_secret"_s, SavedValue(SpotifySettings::kClientSecret).toString());

  // The session of the previous API credentials is not valid anymore.
  EXPECT_FALSE(service_->authenticated());
  EXPECT_TRUE(signed_in_->isHidden());

  // The other options are not saved by the login.
  EXPECT_EQ(kSavedSearchDelay, SavedValue(SpotifySettings::kSearchDelay).toInt());

}

TEST_F(SpotifySettingsPageTest, LoginWithSavedCredentialsKeepsSession) {

  button_login_->click();

  ASSERT_EQ(1, url_handler_.urls().count());
  EXPECT_EQ(u"saved_id"_s, QUrlQuery(url_handler_.urls().constFirst()).queryItemValue(u"client_id"_s));
  EXPECT_TRUE(service_->authenticated());
  EXPECT_FALSE(signed_in_->isHidden());
  EXPECT_FALSE(button_login_->isEnabled());

}

// Regression test: the login button was disabled after the login had already failed, so it was not possible to try again right away.
TEST_F(SpotifySettingsPageTest, LoginButtonIsEnabledAfterLoginWithoutCredentials) {

  client_id_->clear();
  client_secret_->clear();

  int messageboxes = 0;
  QTimer timer;
  QObject::connect(&timer, &QTimer::timeout, &timer, [&messageboxes]() {
    QMessageBox *messagebox = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    if (!messagebox) return;
    ++messageboxes;
    messagebox->accept();
  });
  timer.start(10);
  button_login_->click();

  EXPECT_EQ(1, messageboxes);
  EXPECT_TRUE(url_handler_.urls().isEmpty());
  EXPECT_TRUE(button_login_->isEnabled());

}

// Regression test: the error of a failed login can have text from the web browser or the server, and was shown as HTML when it had HTML tags.
TEST_F(SpotifySettingsPageTest, LoginErrorIsShownAsPlainText) {

  const QString error = u"Access denied, <a href=\"https://example.com/\">log in here</a>"_s;
  const MessageBoxReader messagebox_reader;
  Q_EMIT service_->LoginFailure(error);
  EXPECT_EQ(QStringList() << error, messagebox_reader.texts());
  EXPECT_EQ(QList<Qt::TextFormat>() << Qt::PlainText, messagebox_reader.text_formats());

}

// Regression test: the page still showed that the user was signed in after the session was cleared by applying other API credentials.
TEST_F(SpotifySettingsPageTest, LoginStateIsUpdatedWhenSettingsAreReloaded) {

  client_id_->setText(u"other_id"_s);
  page_->Apply();
  service_->ReloadSettings();
  page_->SettingsReloaded();

  EXPECT_FALSE(service_->authenticated());
  EXPECT_TRUE(signed_in_->isHidden());

}

}  // namespace
