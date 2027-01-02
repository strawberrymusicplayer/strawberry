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

#include "gtest_include.h"

#include <memory>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QByteArray>
#include <QByteArrayList>
#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QSignalSpy>
#include <QUrlQuery>
#include <QDesktopServices>

#include "includes/shared_ptr.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "network/oauthenticator.h"
#include "test_utils.h"
#include "redirectingserver.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kSettingsGroup[] = "OAuthenticatorTest";

// A token server which answers the token request when the test tells it to.
class TokenServer {
 public:
  TokenServer() : socket_(nullptr) {}

  bool Listen() { return server_.listen(QHostAddress::LocalHost); }
  QUrl url() const { return QUrl(u"http://127.0.0.1:%1/token"_s.arg(server_.serverPort())); }

  bool WaitForRequest(const qint64 timeout = 5000) {

    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeout) {
      // A new request can be sent on a new connection, the connection is a child of the server.
      if (server_.hasPendingConnections()) {
        socket_ = server_.nextPendingConnection();
      }
      // The request is read, so it's not seen again by the next call.
      if (socket_ && socket_->bytesAvailable() > 0) {
        request_ = socket_->readAll();
        return true;
      }
      QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    return false;

  }

  void Reply(const QByteArray &user = QByteArray(), const QByteArray &expires_in = QByteArrayLiteral("3600")) {

    if (!socket_ || socket_->state() != QAbstractSocket::ConnectedState) return;
    const QByteArray body = R"({"token_type":"Bearer","access_token":"access_token","refresh_token":"refresh_token","expires_in":)" + expires_in + (user.isEmpty() ? QByteArray() : R"(,"user":)" + user) + "}";
    socket_->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
    socket_->flush();

  }

  QTcpSocket *socket() const { return socket_; }
  const QByteArray &request() const { return request_; }

  static void ReplyInvalidGrant(QTcpSocket *socket) {

    if (!socket || socket->state() != QAbstractSocket::ConnectedState) return;
    const QByteArray body = R"({"error":"invalid_grant"})";
    socket->write("HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
    socket->flush();

  }

  void ReplyServerError() {

    if (!socket_ || socket_->state() != QAbstractSocket::ConnectedState) return;
    socket_->write("HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    socket_->flush();

  }

 private:
  QTcpServer server_;
  QTcpSocket *socket_;
  QByteArray request_;
};

// Opens the path on the local redirect server like the web browser does, and returns the reply.
QByteArray SendRedirect(const quint16 port, const QByteArray &path) {

  QTcpSocket socket;
  socket.connectToHost(QHostAddress(QHostAddress::LocalHost), port);
  if (!socket.waitForConnected(5000)) return QByteArray();
  socket.write("GET " + path + " HTTP/1.1\r\nHost: localhost\r\n\r\n");

  QElapsedTimer timer;
  timer.start();
  while (socket.state() != QAbstractSocket::UnconnectedState && timer.elapsed() < 5000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
  }
  return socket.readAll();

}

class OAuthenticatorTest : public ::testing::Test {
 protected:
  void SetUp() override {

    Settings s;
    s.remove(QLatin1String(kSettingsGroup));

    ASSERT_TRUE(token_server_.Listen());

    oauth_ = std::make_unique<OAuthenticator>(make_shared<NetworkAccessManager>());
    oauth_->set_settings_group(QLatin1String(kSettingsGroup));
    oauth_->set_type(OAuthenticator::Type::Client_Credentials);
    oauth_->set_access_token_url(token_server_.url());
    oauth_->set_client_id(u"client_id"_s);
    oauth_->set_client_secret(u"client_secret"_s);

  }

  void TearDown() override {

    oauth_.reset();
    Settings s;
    s.remove(QLatin1String(kSettingsGroup));

  }

  void LoadSession(const QString &refresh_token) {

    Settings s;
    s.beginGroup(QLatin1String(kSettingsGroup));
    s.setValue(u"token_type"_s, u"Bearer"_s);
    s.setValue(u"access_token"_s, u"old_access_token"_s);
    s.setValue(u"refresh_token"_s, refresh_token);
    s.setValue(u"expires_in"_s, 3600);
    s.setValue(u"login_time"_s, QDateTime::currentSecsSinceEpoch());
    s.endGroup();
    oauth_->LoadSession();

  }

  static QString SavedAccessToken() {

    Settings s;
    s.beginGroup(QLatin1String(kSettingsGroup));
    return s.value(u"access_token"_s).toString();

  }

  TokenServer token_server_;
  std::unique_ptr<OAuthenticator> oauth_;
};

}  // namespace

TEST_F(OAuthenticatorTest, TokenIsSaved) {

  QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);
  oauth_->Authenticate();
  ASSERT_TRUE(token_server_.WaitForRequest());

  token_server_.Reply();
  ASSERT_TRUE(spy_finished.wait(5000));

  EXPECT_TRUE(spy_finished.first().value(0).toBool());
  EXPECT_TRUE(oauth_->authenticated());
  EXPECT_EQ(SavedAccessToken(), u"access_token"_s);

}

// An expired access token is not used with client credentials, a new one can be requested, unless it's refreshed instead.
TEST_F(OAuthenticatorTest, ExpiredAccessTokenIsNotAuthenticated) {

  const auto load_session = [this](const qint64 age, const QString &refresh_token) {
    Settings s;
    s.beginGroup(QLatin1String(kSettingsGroup));
    s.setValue(u"token_type"_s, u"Bearer"_s);
    s.setValue(u"access_token"_s, u"access_token"_s);
    s.setValue(u"refresh_token"_s, refresh_token);
    s.setValue(u"expires_in"_s, 3600);
    s.setValue(u"login_time"_s, QDateTime::currentSecsSinceEpoch() - age);
    s.endGroup();
    oauth_->LoadSession();
  };

  load_session(0, QString());
  EXPECT_TRUE(oauth_->authenticated());
  EXPECT_EQ("Bearer access_token", oauth_->authorization_header().toStdString());

  load_session(7200, QString());
  EXPECT_FALSE(oauth_->authenticated());
  EXPECT_TRUE(oauth_->authorization_header().isEmpty());

  load_session(7200, u"refresh_token"_s);
  EXPECT_TRUE(oauth_->authenticated());

  // The user has to log in, so it's used until the server rejects it.
  oauth_->set_type(OAuthenticator::Type::Authorization_Code);
  load_session(7200, QString());
  EXPECT_TRUE(oauth_->authenticated());

}

// Regression test: the user ID and country code were cleared when the reply for refreshing the access token was without the user.
TEST_F(OAuthenticatorTest, UserIsKeptWhenAccessTokenIsRefreshed) {

  const auto saved_value = [](const QString &key) {
    Settings s;
    s.beginGroup(QLatin1String(kSettingsGroup));
    return s.value(key).toString();
  };

  QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);
  oauth_->Authenticate();
  ASSERT_TRUE(token_server_.WaitForRequest());
  token_server_.Reply(R"({"userId":123,"countryCode":"NO"})");
  ASSERT_TRUE(spy_finished.wait(5000));
  EXPECT_EQ(123U, oauth_->user_id());
  EXPECT_EQ(u"NO"_s, oauth_->country_code());

  ASSERT_TRUE(oauth_->RefreshAccessToken());
  ASSERT_TRUE(token_server_.WaitForRequest());
  token_server_.Reply();
  ASSERT_TRUE(spy_finished.wait(5000));
  EXPECT_TRUE(spy_finished.last().value(0).toBool());
  EXPECT_EQ(123U, oauth_->user_id());
  EXPECT_EQ(u"NO"_s, oauth_->country_code());
  EXPECT_EQ(u"123"_s, saved_value(u"user_id"_s));
  EXPECT_EQ(u"NO"_s, saved_value(u"country_code"_s));

  // The user in the reply is still used.
  ASSERT_TRUE(oauth_->RefreshAccessToken());
  ASSERT_TRUE(token_server_.WaitForRequest());
  token_server_.Reply(R"({"userId":123,"countryCode":"SE"})");
  ASSERT_TRUE(spy_finished.wait(5000));
  EXPECT_EQ(u"SE"_s, oauth_->country_code());
  EXPECT_EQ(u"SE"_s, saved_value(u"country_code"_s));

  // A new login can be for another user.
  oauth_->Authenticate();
  ASSERT_TRUE(token_server_.WaitForRequest());
  token_server_.Reply();
  ASSERT_TRUE(spy_finished.wait(5000));
  EXPECT_EQ(0U, oauth_->user_id());
  EXPECT_TRUE(oauth_->country_code().isEmpty());
  EXPECT_TRUE(saved_value(u"user_id"_s).isEmpty());
  EXPECT_TRUE(saved_value(u"country_code"_s).isEmpty());

}

// Regression test: the timer refreshing the access token was stopped by a new login, and not started again when the login failed, so the session which was kept was not refreshed.
TEST_F(OAuthenticatorTest, SessionIsRefreshedAfterFailedLogin) {

  {
    Settings s;
    s.beginGroup(QLatin1String(kSettingsGroup));
    s.setValue(u"token_type"_s, u"Bearer"_s);
    s.setValue(u"access_token"_s, u"old_access_token"_s);
    s.setValue(u"refresh_token"_s, u"old_refresh_token"_s);
    s.setValue(u"expires_in"_s, 3600);
    // Expired, so it's refreshed a second after the timer is started.
    s.setValue(u"login_time"_s, QDateTime::currentSecsSinceEpoch() - 3600);
    s.endGroup();
  }
  oauth_->LoadSession();

  QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);
  oauth_->Authenticate();
  ASSERT_TRUE(token_server_.WaitForRequest());
  token_server_.ReplyServerError();
  ASSERT_TRUE(spy_finished.wait(5000));
  EXPECT_FALSE(spy_finished.first().value(0).toBool());
  EXPECT_EQ(u"old_access_token"_s, oauth_->access_token());

  ASSERT_TRUE(token_server_.WaitForRequest());
  token_server_.Reply();
  ASSERT_TRUE(spy_finished.wait(5000));
  EXPECT_TRUE(spy_finished.last().value(0).toBool());
  EXPECT_EQ(u"access_token"_s, oauth_->access_token());

}

// Regression test: when a refresh which was already sent was rejected while logging in, the session was cleared, which aborted the login.
TEST_F(OAuthenticatorTest, LoginAbortsRefresh) {

  LoadSession(u"old_refresh_token"_s);
  QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);

  ASSERT_TRUE(oauth_->RefreshAccessToken());
  ASSERT_TRUE(token_server_.WaitForRequest());
  QTcpSocket *refresh_socket = token_server_.socket();

  oauth_->Authenticate();
  ASSERT_TRUE(token_server_.WaitForRequest());
  ASSERT_NE(refresh_socket, token_server_.socket());

  TokenServer::ReplyInvalidGrant(refresh_socket);
  EXPECT_FALSE(spy_finished.wait(500));

  token_server_.Reply();
  ASSERT_TRUE(spy_finished.wait(5000));
  EXPECT_EQ(1, spy_finished.count());
  EXPECT_TRUE(spy_finished.first().value(0).toBool());
  EXPECT_EQ(u"access_token"_s, oauth_->access_token());
  EXPECT_EQ(u"access_token"_s, SavedAccessToken());

}

// Regression test: when the access token was rejected while logging in, the session was refreshed at the same time, or without a refresh token, the services cleared the session, which aborted the login.
TEST_F(OAuthenticatorTest, SessionIsNotRefreshedWhileLoggingIn) {

  const QStringList refresh_tokens = QStringList() << u"old_refresh_token"_s << QString();
  for (const QString &refresh_token : refresh_tokens) {
    LoadSession(refresh_token);
    QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);

    oauth_->Authenticate();
    ASSERT_TRUE(token_server_.WaitForRequest());

    EXPECT_TRUE(oauth_->RefreshAccessToken());
    EXPECT_FALSE(token_server_.WaitForRequest(500));

    token_server_.Reply();
    ASSERT_TRUE(spy_finished.wait(5000));
    EXPECT_TRUE(spy_finished.first().value(0).toBool());
    EXPECT_EQ(u"access_token"_s, oauth_->access_token());

    // The new session can be refreshed.
    EXPECT_TRUE(oauth_->RefreshAccessToken());
    ASSERT_TRUE(token_server_.WaitForRequest());
    token_server_.Reply();
    ASSERT_TRUE(spy_finished.wait(5000));
  }

}

// Regression test: a user ID which doesn't fit in an int was read as 0.
TEST_F(OAuthenticatorTest, LargeUserIdIsRead) {

  QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);
  oauth_->Authenticate();
  ASSERT_TRUE(token_server_.WaitForRequest());
  token_server_.Reply(R"({"userId":2147483648,"countryCode":"NO"})");
  ASSERT_TRUE(spy_finished.wait(5000));
  EXPECT_EQ(2147483648ULL, oauth_->user_id());

  // It's also loaded from the settings.
  oauth_->LoadSession();
  EXPECT_EQ(2147483648ULL, oauth_->user_id());

}

// Regression test: the time until the access token expires was read as 0 when it was sent as a string, so the access token was not refreshed before it expired.
TEST_F(OAuthenticatorTest, ExpiresInIsReadFromNumberAndString) {

  QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);

  const auto login = [this, &spy_finished](const QByteArray &expires_in) {
    spy_finished.clear();
    oauth_->Authenticate();
    ASSERT_TRUE(token_server_.WaitForRequest());
    token_server_.Reply(QByteArray(), expires_in);
    ASSERT_TRUE(spy_finished.wait(5000));
    EXPECT_TRUE(spy_finished.first().value(0).toBool());
  };

  login(QByteArrayLiteral("7200"));
  EXPECT_EQ(7200, oauth_->expires_in());

  login(QByteArrayLiteral("\"1800\""));
  EXPECT_EQ(1800, oauth_->expires_in());

  // It's also saved to the settings.
  oauth_->LoadSession();
  EXPECT_EQ(1800, oauth_->expires_in());

  login(QByteArrayLiteral("\"unknown\""));
  EXPECT_EQ(0, oauth_->expires_in());

}

// Regression test: the service of a removed streaming service could save its token to the settings, which the new service for the same settings uses.
TEST_F(OAuthenticatorTest, TokenIsNotSavedAfterStop) {

  QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);
  oauth_->Authenticate();
  ASSERT_TRUE(token_server_.WaitForRequest());

  oauth_->Stop();
  token_server_.Reply();
  EXPECT_FALSE(spy_finished.wait(500));

  EXPECT_FALSE(oauth_->authenticated());
  EXPECT_TRUE(SavedAccessToken().isEmpty());

}

// Regression test: a request of a removed streaming service which is rejected later refreshed the access token and saved it to the settings, or cleared the session in the settings, which the new service for the same settings uses.
TEST_F(OAuthenticatorTest, SessionIsNotRefreshedOrClearedAfterStop) {

  QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);
  oauth_->Authenticate();
  ASSERT_TRUE(token_server_.WaitForRequest());
  token_server_.Reply();
  ASSERT_TRUE(spy_finished.wait(5000));
  ASSERT_EQ(SavedAccessToken(), u"access_token"_s);

  oauth_->Stop();

  // The services clear the session when it can't be refreshed.
  EXPECT_FALSE(oauth_->RefreshAccessToken());
  oauth_->ClearSession();

  EXPECT_FALSE(token_server_.WaitForRequest(200));
  EXPECT_EQ(SavedAccessToken(), u"access_token"_s);

}

// Regression test: the browser login of a removed streaming service could be finished after the service exited.
TEST_F(OAuthenticatorTest, AuthorizationUrlOfStartedLoginIsRejectedAfterStop) {

  TestUrlHandler url_handler;
  QDesktopServices::setUrlHandler(u"strawberrytest"_s, &url_handler, "OpenUrl");

  oauth_->set_type(OAuthenticator::Type::Authorization_Code);
  oauth_->set_authorize_url(QUrl(u"strawberrytest://authorize"_s));
  oauth_->set_redirect_url(QUrl(u"strawberrytest://callback"_s));
  oauth_->set_use_local_redirect_server(false);
  oauth_->Authenticate();

  QDesktopServices::unsetUrlHandler(u"strawberrytest"_s);
  ASSERT_EQ(url_handler.urls().count(), 1);
  const QString state = QUrlQuery(url_handler.urls().first()).queryItemValue(u"state"_s);
  ASSERT_FALSE(state.isEmpty());

  oauth_->Stop();

  QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);
  QUrl callback_url(u"strawberrytest://callback"_s);
  callback_url.setQuery(QUrlQuery({{u"code"_s, u"code"_s}, {u"state"_s, state}}));
  oauth_->ExternalAuthorizationUrlReceived(callback_url);

  ASSERT_EQ(spy_finished.count(), 1);
  EXPECT_FALSE(spy_finished.first().value(0).toBool());
  EXPECT_FALSE(token_server_.WaitForRequest(200));

}

// A login can't be finished when none was started.
TEST_F(OAuthenticatorTest, AuthorizationUrlIsRejectedWithoutStartedLogin) {

  oauth_->set_type(OAuthenticator::Type::Authorization_Code);

  QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);
  oauth_->ExternalAuthorizationUrlReceived(QUrl(u"strawberrytest://callback?code=code&state="_s));

  ASSERT_EQ(spy_finished.count(), 1);
  EXPECT_FALSE(spy_finished.first().value(0).toBool());
  EXPECT_FALSE(token_server_.WaitForRequest(200));

}

// Regression test: the state of a login was kept after its authorization code was used, so opening the same login link again, like after reloading the page in the browser, requested a token with the used code, which the server rejected with invalid_grant, and that cleared the session.
TEST_F(OAuthenticatorTest, AuthorizationUrlIsOnlyUsedOnce) {

  TestUrlHandler url_handler;
  QDesktopServices::setUrlHandler(u"strawberrytest"_s, &url_handler, "OpenUrl");

  oauth_->set_type(OAuthenticator::Type::Authorization_Code);
  oauth_->set_authorize_url(QUrl(u"strawberrytest://authorize"_s));
  oauth_->set_redirect_url(QUrl(u"strawberrytest://callback"_s));
  oauth_->set_use_local_redirect_server(false);
  oauth_->Authenticate();

  QDesktopServices::unsetUrlHandler(u"strawberrytest"_s);
  ASSERT_EQ(url_handler.urls().count(), 1);
  const QString state = QUrlQuery(url_handler.urls().first()).queryItemValue(u"state"_s);
  ASSERT_FALSE(state.isEmpty());

  QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);
  QUrl callback_url(u"strawberrytest://callback"_s);
  callback_url.setQuery(QUrlQuery({{u"code"_s, u"code"_s}, {u"state"_s, state}}));
  oauth_->ExternalAuthorizationUrlReceived(callback_url);
  ASSERT_TRUE(token_server_.WaitForRequest());
  token_server_.Reply();
  ASSERT_TRUE(spy_finished.wait(5000));
  ASSERT_TRUE(spy_finished.first().value(0).toBool());

  // The same link is opened again, it's ignored, and the login is kept.
  oauth_->ExternalAuthorizationUrlReceived(callback_url);
  EXPECT_FALSE(token_server_.WaitForRequest(500));
  EXPECT_EQ(1, spy_finished.count());
  EXPECT_TRUE(oauth_->authenticated());
  EXPECT_EQ(SavedAccessToken(), u"access_token"_s);

}

// Regression test: any request with a code or an error ended the login before the state was checked, so another web page or local program could end it.
TEST_F(OAuthenticatorTest, RedirectWithoutTheStateDoesNotEndTheLogin) {

  TestUrlHandler url_handler;
  QDesktopServices::setUrlHandler(u"strawberrytest"_s, &url_handler, "OpenUrl");

  oauth_->set_type(OAuthenticator::Type::Authorization_Code);
  oauth_->set_authorize_url(QUrl(u"strawberrytest://authorize"_s));
  oauth_->set_redirect_url(QUrl(u"http://localhost"_s));
  oauth_->set_use_local_redirect_server(true);
  oauth_->set_port_type(OAuthenticator::PortType::SetToRedirectURL);

  QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);

  const auto authenticate = [this, &url_handler](QString &state, quint16 &port) {
    oauth_->Authenticate();
    ASSERT_FALSE(url_handler.urls().isEmpty());
    const QUrlQuery url_query(url_handler.urls().last());
    state = url_query.queryItemValue(u"state"_s);
    port = static_cast<quint16>(QUrl(url_query.queryItemValue(u"redirect_uri"_s, QUrl::FullyDecoded)).port(0));
    ASSERT_FALSE(state.isEmpty());
    ASSERT_NE(0, port);
  };

  QString state;
  quint16 port = 0;
  ASSERT_NO_FATAL_FAILURE(authenticate(state, port));

  EXPECT_TRUE(SendRedirect(port, "/?error=access_denied").startsWith("HTTP/1.0 404"));
  EXPECT_TRUE(SendRedirect(port, "/?error=access_denied&state=wrong").startsWith("HTTP/1.0 404"));
  EXPECT_TRUE(SendRedirect(port, "/?code=code&state=wrong").startsWith("HTTP/1.0 404"));
  EXPECT_EQ(0, spy_finished.count());

  // The login can still be finished.
  EXPECT_TRUE(SendRedirect(port, "/?code=code&state=" + state.toLatin1()).startsWith("HTTP/1.0 200"));
  ASSERT_TRUE(token_server_.WaitForRequest());
  token_server_.Reply();
  ASSERT_TRUE(spy_finished.count() == 1 || spy_finished.wait(5000));
  EXPECT_TRUE(spy_finished.first().value(0).toBool());

  // An error with the state ends the login.
  spy_finished.clear();
  ASSERT_NO_FATAL_FAILURE(authenticate(state, port));
  QDesktopServices::unsetUrlHandler(u"strawberrytest"_s);
  EXPECT_TRUE(SendRedirect(port, "/?error=access_denied&state=" + state.toLatin1()).startsWith("HTTP/1.0 200"));
  ASSERT_EQ(1, spy_finished.count());
  EXPECT_FALSE(spy_finished.first().value(0).toBool());

}

// Regression test: the code was not fully decoded, and then encoded again, so the token request had another code than the redirect.
TEST_F(OAuthenticatorTest, CodeIsNotEncodedTwice) {

  TestUrlHandler url_handler;
  QDesktopServices::setUrlHandler(u"strawberrytest"_s, &url_handler, "OpenUrl");
  oauth_->set_type(OAuthenticator::Type::Authorization_Code);
  oauth_->set_authorize_url(QUrl(u"strawberrytest://authorize"_s));
  oauth_->set_redirect_url(QUrl(u"http://localhost"_s));
  oauth_->set_use_local_redirect_server(true);
  oauth_->set_port_type(OAuthenticator::PortType::SetToRedirectURL);

  const QByteArrayList codes = QByteArrayList() << "abc-_.123" << "a%2Fb" << "a%2Bb" << "a%25b" << "a%3Db" << "a%26b";
  for (const QByteArray &code : codes) {
    oauth_->Authenticate();
    ASSERT_FALSE(url_handler.urls().isEmpty());
    const QUrlQuery url_query(url_handler.urls().last());
    const QByteArray state = url_query.queryItemValue(u"state"_s).toLatin1();
    const quint16 port = static_cast<quint16>(QUrl(url_query.queryItemValue(u"redirect_uri"_s, QUrl::FullyDecoded)).port(0));

    ASSERT_TRUE(SendRedirect(port, "/?code=" + code + "&state=" + state).startsWith("HTTP/1.0 200"));
    ASSERT_TRUE(token_server_.WaitForRequest());
    // The headers and the body can arrive separately.
    QByteArray request = token_server_.request();
    if (!request.contains("code=")) {
      ASSERT_TRUE(token_server_.WaitForRequest());
      request = token_server_.request();
    }
    const QByteArray expected_code = "code=" + code + "&";
    EXPECT_TRUE(request.contains(expected_code)) << code.constData() << " " << request.constData();
    QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);
    token_server_.Reply();
    ASSERT_TRUE(spy_finished.count() == 1 || spy_finished.wait(5000));
  }

  QDesktopServices::unsetUrlHandler(u"strawberrytest"_s);

}

// Regression test: the client secret in the Authorization header was sent to another server when the token server redirected to it.
TEST_F(OAuthenticatorTest, TokenRequestIsNotRedirectedToOtherServer) {

  RedirectingServer server;
  RedirectingServer other_server;
  ASSERT_TRUE(server.Listen());
  ASSERT_TRUE(other_server.Listen());
  server.set_redirect_url(other_server.Url(u"/target"_s));
  oauth_->set_access_token_url(server.Url(u"/token"_s));

  QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);
  oauth_->Authenticate();
  ASSERT_TRUE(spy_finished.wait(5000));

  EXPECT_FALSE(spy_finished.first().value(0).toBool());
  EXPECT_TRUE(spy_finished.first().value(1).toString().contains(u"127.0.0.1"_s));
  EXPECT_EQ(1, server.requests().count());
  EXPECT_TRUE(other_server.requests().isEmpty());

}

TEST_F(OAuthenticatorTest, TokenRequestIsRedirectedToSameServer) {

  RedirectingServer server;
  ASSERT_TRUE(server.Listen());
  server.set_redirect_url(server.Url(u"/target"_s));
  server.set_reply(R"({"token_type":"Bearer","access_token":"access_token","expires_in":3600})");
  oauth_->set_access_token_url(server.Url(u"/token"_s));

  QSignalSpy spy_finished(&*oauth_, &OAuthenticator::AuthenticationFinished);
  oauth_->Authenticate();
  ASSERT_TRUE(spy_finished.wait(5000));

  EXPECT_TRUE(spy_finished.first().value(0).toBool());
  EXPECT_EQ(2, server.requests().count());

}
