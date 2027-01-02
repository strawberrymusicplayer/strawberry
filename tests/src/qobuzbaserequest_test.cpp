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

#include <memory>

#include "gtest_include.h"

#include <QtGlobal>
#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QNetworkAccessManager>

#include "includes/shared_ptr.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "core/urlhandlers.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "covermanager/albumcoverloader.h"
#include "constants/qobuzsettings.h"
#include "qobuz/qobuzservice.h"
#include "qobuz/qobuzbaserequest.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

// A finished reply rejected with HTTP status 401, for a request sent with the given user authentication token.
class UnauthorizedNetworkReply : public QNetworkReply {
 public:
  explicit UnauthorizedNetworkReply(const QString &user_auth_token, QObject *parent = nullptr) : QNetworkReply(parent) {
    QNetworkRequest network_request(QUrl(u"https://www.qobuz.com/api.json/0.2/favorite/getUserFavorites"_s));
    network_request.setRawHeader("X-User-Auth-Token", user_auth_token.toUtf8());
    setRequest(network_request);
    setUrl(network_request.url());
    setOperation(QNetworkAccessManager::GetOperation);
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 401);
    // Opening the reply clears the error string, so the error is set after.
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    setError(QNetworkReply::AuthenticationRequiredError, u"Host requires authentication"_s);
    setFinished(true);
  }

  void abort() override {}

 protected:
  qint64 readData(char *data, const qint64 maxlen) override {
    Q_UNUSED(data)
    Q_UNUSED(maxlen)
    return -1;
  }
};

class TestQobuzRequest : public QobuzBaseRequest {
 public:
  explicit TestQobuzRequest(QobuzService *service) : QobuzBaseRequest(service, make_shared<NetworkAccessManager>()) {}

  void ParseUnauthorizedReply(const QString &user_auth_token) {
    UnauthorizedNetworkReply reply(user_auth_token);
    ParseJsonObject(&reply);
  }
};

class QobuzBaseRequestTest : public ::testing::Test {
 protected:
  void SetUp() override {

    Settings s;
    s.remove(QLatin1String(QobuzSettings::kSettingsGroup));
    s.beginGroup(QobuzSettings::kSettingsGroup);
    s.setValue(QobuzSettings::kAppId, u"app_id"_s);
    s.setValue(QobuzSettings::kAppSecret, u"app_secret"_s);
    s.setValue(QobuzSettings::kUserAuthToken, u"new_token"_s);
    s.endGroup();

    service_ = std::make_unique<QobuzService>(make_shared<TaskManager>(), make_shared<MemoryDatabase>(nullptr), make_shared<NetworkAccessManager>(), make_shared<UrlHandlers>(), make_shared<AlbumCoverLoader>(nullptr));
    service_->ReloadSettings();

  }

  void TearDown() override {

    service_.reset();
    Settings s;
    s.remove(QLatin1String(QobuzSettings::kSettingsGroup));

  }

  std::unique_ptr<QobuzService> service_;
};

}  // namespace

// Regression test: a request sent before logging in again cleared the new login when it was rejected after it.
TEST_F(QobuzBaseRequestTest, RejectedRequestWithOldTokenKeepsNewLogin) {

  ASSERT_TRUE(service_->authenticated());

  TestQobuzRequest request(&*service_);
  request.ParseUnauthorizedReply(u"old_token"_s);

  EXPECT_TRUE(service_->authenticated());
  EXPECT_EQ(u"new_token"_s, service_->user_auth_token());

}

// A request rejected with the current token clears the session.
TEST_F(QobuzBaseRequestTest, RejectedRequestWithCurrentTokenClearsSession) {

  ASSERT_TRUE(service_->authenticated());

  TestQobuzRequest request(&*service_);
  request.ParseUnauthorizedReply(u"new_token"_s);

  EXPECT_FALSE(service_->authenticated());

}
