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

#include <QCheckBox>
#include <QDesktopServices>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QList>
#include <QLabel>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QUrlQuery>
#include <QVariant>

#include "test_utils.h"
#include "messageboxreader.h"
#include "includes/shared_ptr.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "core/urlhandlers.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "covermanager/albumcoverloader.h"
#include "constants/tidalsettings.h"
#include "streaming/streamingservices.h"
#include "tidal/tidalservice.h"
#include "settings/tidalsettingspage.h"

using std::make_shared;
using std::make_unique;
using namespace Qt::Literals::StringLiterals;

namespace {

constexpr int kSavedSearchDelay = 1000;
constexpr int kChangedSearchDelay = 2000;

class TidalSettingsPageTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings s;
    s.remove(QLatin1String(TidalSettings::kSettingsGroup));
    s.beginGroup(TidalSettings::kSettingsGroup);
    s.setValue(TidalSettings::kEnabled, true);
    s.setValue(TidalSettings::kSearchDelay, kSavedSearchDelay);
    s.endGroup();
    s.sync();

    // The login page must not be opened in a real web browser.
    QDesktopServices::setUrlHandler(u"https"_s, &url_handler_, "OpenUrl");

    service_ = CreateService();
    streaming_services_ = make_shared<StreamingServices>();
    streaming_services_->AddService(service_);
    page_ = make_unique<TidalSettingsPage>(nullptr, streaming_services_);
    page_->Load();
  }

  void TearDown() override {
    page_.reset();
    QDesktopServices::unsetUrlHandler(u"https"_s);
    Settings s;
    s.remove(QLatin1String(TidalSettings::kSettingsGroup));
  }

  static SharedPtr<TidalService> CreateService() {
    return make_shared<TidalService>(make_shared<TaskManager>(), make_shared<MemoryDatabase>(nullptr), make_shared<NetworkAccessManager>(), make_shared<UrlHandlers>(), make_shared<AlbumCoverLoader>(nullptr));
  }

  static QVariant SavedValue(const char *key) {
    Settings s;
    s.beginGroup(TidalSettings::kSettingsGroup);
    return s.value(key);
  }

  void EnterAndLogin() const {
    page_->findChild<QSpinBox*>(u"searchdelay"_s)->setValue(kChangedSearchDelay);
    if (TidalService::HasCompiledCredentials()) page_->findChild<QCheckBox*>(u"checkbox_use_custom_client_id"_s)->setChecked(true);
    page_->findChild<QLineEdit*>(u"client_id"_s)->setText(u"entered_id"_s);
    page_->findChild<QPushButton*>(u"button_login"_s)->click();
  }

  TestUrlHandler url_handler_;
  SharedPtr<TidalService> service_;
  SharedPtr<StreamingServices> streaming_services_;
  std::unique_ptr<TidalSettingsPage> page_;
};

// Regression test: the session was saved without the client ID it was granted for when the dialog was cancelled, so it couldn't be refreshed after a restart.
TEST_F(TidalSettingsPageTest, EnteredClientIdIsKeptWhenCancelledAfterLogin) {

  EnterAndLogin();
  ASSERT_EQ(1, url_handler_.urls().count());
  EXPECT_EQ(u"entered_id"_s, QUrlQuery(url_handler_.urls().constFirst()).queryItemValue(u"client_id"_s));
  page_->Reject();

  EXPECT_EQ(u"entered_id"_s, SavedValue(TidalSettings::kClientId).toString());
  EXPECT_EQ(u"entered_id"_s, service_->client_id());
  EXPECT_EQ(u"entered_id"_s, CreateService()->client_id());

  // The other options are not saved by the login.
  EXPECT_EQ(kSavedSearchDelay, SavedValue(TidalSettings::kSearchDelay).toInt());

}

// Regression test: the error of a failed login can have text from the web browser or the server, and was shown as HTML when it had HTML tags.
TEST_F(TidalSettingsPageTest, LoginErrorIsShownAsPlainText) {

  page_->show();
  const QString error = u"Access denied, <a href=\"https://example.com/\">log in here</a>"_s;
  const MessageBoxReader messagebox_reader;
  Q_EMIT service_->LoginFailure(error);
  EXPECT_EQ(QStringList() << error, messagebox_reader.texts());
  EXPECT_EQ(QList<Qt::TextFormat>() << Qt::PlainText, messagebox_reader.text_formats());

}

// Regression test: the internal name of the service was shown, which is in lower case.
TEST_F(TidalSettingsPageTest, NoteHasDisplayNameOfService) {

  const TidalSettingsPage page(nullptr, make_shared<StreamingServices>());
  QStringList notes;
  const QList<QLabel*> labels = page.findChildren<QLabel*>();
  for (const QLabel *label : labels) {
    if (label->text().contains(u"is only running"_s)) notes << label->text();
  }
  ASSERT_EQ(1, notes.count());
  EXPECT_TRUE(notes.constFirst().startsWith(u"Tidal "_s)) << notes.constFirst().toStdString();

}

}  // namespace
