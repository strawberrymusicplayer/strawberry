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
#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QIODevice>
#include <QList>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPushButton>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QString>
#include <QStringList>
#include <QUrl>

#include "messageboxreader.h"
#include "includes/shared_ptr.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "core/urlhandlers.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "covermanager/albumcoverloader.h"
#include "constants/plexsettings.h"
#include "streaming/streamingservices.h"
#include "plex/plexservice.h"
#include "settings/plexsettingspage.h"

using std::make_shared;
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

// Regression test: a server URL that can't be parsed, like an address without "http://", was saved as an empty URL, so the text was gone when the settings were opened again.
TEST_F(PlexSettingsPageTest, InvalidServerUrlIsKept) {

  page_->Load();
  server_url_->setCurrentText(u"192.168.1.5:32400"_s);
  page_->Apply();
  page_->Load();
  EXPECT_EQ(u"192.168.1.5:32400"_s, server_url_->currentText());

  // Another invalid URL replaces it.
  server_url_->setCurrentText(u"192.168.1.6:32400"_s);
  page_->Apply();
  page_->Load();
  EXPECT_EQ(u"192.168.1.6:32400"_s, server_url_->currentText());

  // It's removed when the field is cleared.
  server_url_->clearEditText();
  page_->Apply();
  page_->Load();
  EXPECT_EQ(QString(), server_url_->currentText());

}

// Records the requests, the replies have no data, and nothing is sent to the network.
class FakeNetworkAccessManager : public NetworkAccessManager {
 public:
  QList<QNetworkRequest> requests;

 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {
    Q_UNUSED(op)
    Q_UNUSED(outgoing_data)
    requests << network_request;
    return NetworkAccessManager::createRequest(GetOperation, QNetworkRequest(QUrl(u"data:,"_s)), nullptr);
  }
};

class PlexSettingsPageVerifyCertificateTest : public ::testing::TestWithParam<bool> {
 protected:
  void SetUp() override {
    Settings s;
    s.remove(QLatin1String(PlexSettings::kSettingsGroup));
    s.beginGroup(PlexSettings::kSettingsGroup);
    s.setValue(PlexSettings::kEnabled, true);
    s.setValue(PlexSettings::kToken, QByteArray("token").toBase64());
    s.setValue(PlexSettings::kVerifyCertificate, !GetParam());
    s.endGroup();
    s.sync();
  }

  void TearDown() override {
    Settings s;
    s.remove(QLatin1String(PlexSettings::kSettingsGroup));
  }
};

// Regression test: the connection was tested with the saved certificate option instead of the one shown on the page.
TEST_P(PlexSettingsPageVerifyCertificateTest, TestUsesShownOption) {

  const SharedPtr<FakeNetworkAccessManager> network = make_shared<FakeNetworkAccessManager>();
  const SharedPtr<StreamingServices> streaming_services = make_shared<StreamingServices>();
  streaming_services->AddService(make_shared<PlexService>(make_shared<TaskManager>(), make_shared<MemoryDatabase>(nullptr), network, make_shared<UrlHandlers>(), make_shared<AlbumCoverLoader>(nullptr)));

  PlexSettingsPage page(nullptr, streaming_services);
  page.Load();
  page.findChild<QComboBox*>(u"server_url"_s)->setCurrentText(u"https://plex.example.com:32400"_s);
  page.findChild<QCheckBox*>(u"checkbox_verify_certificate"_s)->setChecked(GetParam());
  network->requests.clear();
  page.findChild<QPushButton*>(u"button_test"_s)->click();

  ASSERT_EQ(1, network->requests.count());
  const QNetworkRequest network_request = network->requests.constFirst();
  EXPECT_EQ(QUrl(u"https://plex.example.com:32400/identity"_s), network_request.url());
  EXPECT_EQ(GetParam(), network_request.sslConfiguration().peerVerifyMode() != QSslSocket::VerifyNone);

}

INSTANTIATE_TEST_SUITE_P(VerifyCertificate, PlexSettingsPageVerifyCertificateTest, ::testing::Bool());

// Regression test: the error of a failed login can have text from the web browser or the server, and was shown as HTML when it had HTML tags.
TEST_F(PlexSettingsPageTest, LoginErrorIsShownAsPlainText) {

  const SharedPtr<PlexService> service = make_shared<PlexService>(make_shared<TaskManager>(), make_shared<MemoryDatabase>(nullptr), make_shared<FakeNetworkAccessManager>(), make_shared<UrlHandlers>(), make_shared<AlbumCoverLoader>(nullptr));
  const SharedPtr<StreamingServices> streaming_services = make_shared<StreamingServices>();
  streaming_services->AddService(service);
  PlexSettingsPage page(nullptr, streaming_services);
  page.show();

  const QString error = u"Access denied, <a href=\"https://example.com/\">log in here</a>"_s;
  const MessageBoxReader messagebox_reader;
  Q_EMIT service->LoginFailure(error);
  EXPECT_EQ(QStringList() << error, messagebox_reader.texts());
  EXPECT_EQ(QList<Qt::TextFormat>() << Qt::PlainText, messagebox_reader.text_formats());

}

}  // namespace
