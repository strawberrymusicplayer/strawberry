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
#include <utility>

#include "gtest_include.h"

#include <QCheckBox>
#include <QIODevice>
#include <QLineEdit>
#include <QList>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPushButton>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QString>
#include <QTest>
#include <QTimer>
#include <QUrl>
#include <QVariant>

#include "includes/shared_ptr.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "core/urlhandlers.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "covermanager/albumcoverloader.h"
#include "credentialsmanager/credentialsmanager.h"
#include "constants/subsonicsettings.h"
#include "streaming/streamingservices.h"
#include "subsonic/subsonicservice.h"
#include "settings/subsonicsettingspage.h"

using std::make_shared;
using std::make_unique;
using namespace Qt::Literals::StringLiterals;

namespace {

// An empty reply, or a redirect when the URL is set, which is finished when the event loop runs.
class FakeNetworkReply : public QNetworkReply {
 public:
  explicit FakeNetworkReply(const QNetworkRequest &network_request, const QUrl &redirect_url, QObject *parent = nullptr) : QNetworkReply(parent) {
    setRequest(network_request);
    setUrl(network_request.url());
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, redirect_url.isEmpty() ? 200 : 302);
    if (!redirect_url.isEmpty()) setAttribute(QNetworkRequest::RedirectionTargetAttribute, redirect_url);
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    QTimer::singleShot(0, this, &FakeNetworkReply::Finish);
  }

  void abort() override { Finish(); }

 protected:
  qint64 readData(char *data, const qint64 maxlen) override {
    Q_UNUSED(data)
    Q_UNUSED(maxlen)
    return -1;
  }

 private:
  void Finish() {
    if (isFinished()) return;
    setFinished(true);
    Q_EMIT finished();
  }
};

// Redirects the first request to another path, nothing is sent to the network.
class FakeNetworkAccessManager : public NetworkAccessManager {
 public:
  QList<QNetworkRequest> requests;

 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {
    Q_UNUSED(op)
    Q_UNUSED(outgoing_data)
    requests << network_request;
    return new FakeNetworkReply(network_request, requests.count() == 1 ? QUrl(u"https://subsonic.example.com/redirected"_s) : QUrl(), this);
  }
};

class SubsonicSettingsPageTest : public ::testing::TestWithParam<bool> {
 protected:
  void SetUp() override {
    RemoveSettings();
    Settings s;
    s.beginGroup(CredentialsManager::kSettingsGroup);
    s.setValue(CredentialsManager::kBackend, CredentialsManager::BackendToString(CredentialsManager::BackendType::Settings));
    s.endGroup();
    s.beginGroup(SubsonicSettings::kSettingsGroup);
    s.setValue(SubsonicSettings::kEnabled, true);
    s.setValue(SubsonicSettings::kHTTP2, !GetParam());
    s.setValue(SubsonicSettings::kVerifyCertificate, !GetParam());
    s.endGroup();
    s.sync();
  }

  void TearDown() override { RemoveSettings(); }

  static void RemoveSettings() {
    Settings s;
    s.remove(QLatin1String(SubsonicSettings::kSettingsGroup));
    s.remove(QLatin1String(CredentialsManager::kSettingsGroup));
  }

  static QVariant SavedServerUrl() {
    Settings s;
    s.beginGroup(SubsonicSettings::kSettingsGroup);
    return s.value(SubsonicSettings::kUrl);
  }
};

// Regression test: the connection was tested with the saved HTTP/2 and certificate options instead of the ones shown on the page.
TEST_P(SubsonicSettingsPageTest, TestUsesShownOptions) {

  const SharedPtr<CredentialsManager> credentials_manager = make_shared<CredentialsManager>();
  const SharedPtr<FakeNetworkAccessManager> network = make_shared<FakeNetworkAccessManager>();
  const SharedPtr<StreamingServices> streaming_services = make_shared<StreamingServices>();
  streaming_services->AddService(make_shared<SubsonicService>(make_shared<TaskManager>(), make_shared<MemoryDatabase>(nullptr), network, credentials_manager, make_shared<UrlHandlers>(), make_shared<AlbumCoverLoader>(nullptr)));

  SubsonicSettingsPage page(nullptr, streaming_services, credentials_manager);
  page.Load();
  page.findChild<QLineEdit*>(u"server_url"_s)->setText(u"https://subsonic.example.com"_s);
  page.findChild<QLineEdit*>(u"username"_s)->setText(u"user"_s);
  page.findChild<QLineEdit*>(u"password"_s)->setText(u"password"_s);
  page.findChild<QCheckBox*>(u"checkbox_http2"_s)->setChecked(GetParam());
  page.findChild<QCheckBox*>(u"checkbox_verify_certificate"_s)->setChecked(GetParam());
  page.findChild<QPushButton*>(u"button_test"_s)->click();

  // The options are also used for the request to the redirected URL.
  ASSERT_TRUE(QTest::qWaitFor([&network]() { return network->requests.count() == 2; }, 5000));
  EXPECT_EQ(u"/rest/ping.view"_s, network->requests.constFirst().url().path());
  EXPECT_EQ(u"/redirected"_s, network->requests.constLast().url().path());
  for (const QNetworkRequest &network_request : std::as_const(network->requests)) {
    EXPECT_EQ(GetParam(), network_request.attribute(QNetworkRequest::Http2AllowedAttribute).toBool());
    EXPECT_EQ(GetParam(), network_request.sslConfiguration().peerVerifyMode() != QSslSocket::VerifyNone);
  }

}

// Regression test: a server URL that can't be parsed, like an address without "http://", was saved as an empty URL, so the text was gone when the settings were opened again.
TEST_P(SubsonicSettingsPageTest, InvalidServerUrlIsKept) {

  constexpr char kInvalidUrl[] = "192.168.1.5:4533";

  const SharedPtr<CredentialsManager> credentials_manager = make_shared<CredentialsManager>();
  SubsonicSettingsPage page(nullptr, nullptr, credentials_manager);
  page.Load();
  QLineEdit *server_url = page.findChild<QLineEdit*>(u"server_url"_s);
  ASSERT_NE(nullptr, server_url);
  server_url->setText(QLatin1String(kInvalidUrl));
  page.Apply();
  page.Load();
  EXPECT_EQ(QLatin1String(kInvalidUrl), server_url->text());
  // The service doesn't use it.
  EXPECT_FALSE(SavedServerUrl().toUrl().isValid());

}

// Regression test: a server URL pasted with a space at the end was invalid, and saved as an empty URL.
TEST_P(SubsonicSettingsPageTest, SpacesAroundServerUrlAreRemoved) {

  const SharedPtr<CredentialsManager> credentials_manager = make_shared<CredentialsManager>();
  SubsonicSettingsPage page(nullptr, nullptr, credentials_manager);
  page.Load();
  QLineEdit *server_url = page.findChild<QLineEdit*>(u"server_url"_s);
  ASSERT_NE(nullptr, server_url);
  server_url->setText(u" https://server.example.com:4533 "_s);
  page.Apply();
  EXPECT_EQ(QUrl(u"https://server.example.com:4533"_s), SavedServerUrl().toUrl());
  page.Load();
  EXPECT_EQ(u"https://server.example.com:4533"_s, server_url->text());

}

INSTANTIATE_TEST_SUITE_P(Options, SubsonicSettingsPageTest, ::testing::Bool());

}  // namespace
