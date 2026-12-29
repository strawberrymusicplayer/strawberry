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

#include <QByteArray>
#include <QByteArrayList>
#include <QHostAddress>
#include <QNetworkReply>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "core/httpbaserequest.h"
#include "core/networkaccessmanager.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

// clazy:excludeall=non-pod-global-static

namespace {

// Redirects the requests for /redirect to the redirect URL, and replies to the other requests.
class RedirectingServer {
 public:
  RedirectingServer() {
    QObject::connect(&server_, &QTcpServer::newConnection, &server_, [this]() {
      while (QTcpSocket *socket = server_.nextPendingConnection()) {
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket]() { ReadyRead(socket); });
      }
    });
  }

  bool Listen() { return server_.listen(QHostAddress::LocalHost); }
  QUrl Url(const QString &path) const { return QUrl(u"http://127.0.0.1:%1%2"_s.arg(server_.serverPort()).arg(path)); }
  void set_redirect_url(const QUrl &redirect_url) { redirect_url_ = redirect_url; }
  const QByteArrayList &requests() const { return requests_; }

 private:
  void ReadyRead(QTcpSocket *socket) {
    QByteArray data = socket->property("data").toByteArray() + socket->readAll();
    if (!data.contains("\r\n\r\n")) {
      socket->setProperty("data", data);
      return;
    }
    socket->setProperty("data", QByteArray());
    requests_ << data;
    if (data.contains(" /redirect ")) {
      socket->write("HTTP/1.1 302 Found\r\nLocation: " + redirect_url_.toEncoded() + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    }
    else {
      socket->write("HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok");
    }
    socket->disconnectFromHost();
  }

  QTcpServer server_;
  QUrl redirect_url_;
  QByteArrayList requests_;
};

class TestRequest : public HttpBaseRequest {
 public:
  explicit TestRequest(const bool authenticated) : HttpBaseRequest(make_shared<NetworkAccessManager>()), authenticated_(authenticated) {}

  using HttpBaseRequest::CreateGetRequest;
  using HttpBaseRequest::CreateGetRequestWithoutCredentials;
  using HttpBaseRequest::CreatePostRequest;

 protected:
  QString service_name() const override { return u"Test"_s; }
  bool authentication_required() const override { return true; }
  bool authenticated() const override { return authenticated_; }
  bool use_authorization_header() const override { return true; }
  QByteArray authorization_header() const override { return "Bearer token"; }

 private:
  bool authenticated_;
};

class HttpBaseRequestTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(server_.Listen());
    ASSERT_TRUE(other_server_.Listen());
  }

  static bool WaitForFinished(QNetworkReply *reply) {
    return QTest::qWaitFor([reply]() { return reply->isFinished(); }, 5000);
  }

  static bool HasCredentials(const QByteArray &request) { return request.toLower().contains("authorization: bearer token"); }

  RedirectingServer server_;
  RedirectingServer other_server_;
};

// Regression test: a request with credentials was also redirected to other servers, and the credentials were sent to them.
TEST_F(HttpBaseRequestTest, RequestWithCredentialsIsNotRedirectedToOtherServer) {

  server_.set_redirect_url(other_server_.Url(u"/target"_s));
  TestRequest request(true);

  QNetworkReply *get_reply = request.CreateGetRequest(server_.Url(u"/redirect"_s), false);
  ASSERT_TRUE(WaitForFinished(get_reply));
  EXPECT_EQ(QNetworkReply::InsecureRedirectError, get_reply->error());

  QNetworkReply *post_reply = request.CreatePostRequest(server_.Url(u"/redirect"_s), "text/plain", QByteArray());
  ASSERT_TRUE(WaitForFinished(post_reply));
  EXPECT_EQ(QNetworkReply::InsecureRedirectError, post_reply->error());

  ASSERT_EQ(2, server_.requests().count());
  EXPECT_TRUE(HasCredentials(server_.requests().value(0)));
  EXPECT_TRUE(HasCredentials(server_.requests().value(1)));
  EXPECT_TRUE(other_server_.requests().isEmpty());

}

TEST_F(HttpBaseRequestTest, RequestWithCredentialsIsRedirectedToSameServer) {

  server_.set_redirect_url(server_.Url(u"/target"_s));
  TestRequest request(true);

  QNetworkReply *reply = request.CreateGetRequest(server_.Url(u"/redirect"_s), false);
  ASSERT_TRUE(WaitForFinished(reply));
  EXPECT_EQ(QNetworkReply::NoError, reply->error());
  ASSERT_EQ(2, server_.requests().count());
  EXPECT_TRUE(HasCredentials(server_.requests().value(1)));

}

TEST_F(HttpBaseRequestTest, RequestWithoutLoginIsRedirectedToOtherServer) {

  server_.set_redirect_url(other_server_.Url(u"/target"_s));
  TestRequest request(false);

  QNetworkReply *reply = request.CreateGetRequest(server_.Url(u"/redirect"_s), false);
  ASSERT_TRUE(WaitForFinished(reply));
  EXPECT_EQ(QNetworkReply::NoError, reply->error());
  EXPECT_EQ(1, other_server_.requests().count());

}

// Regression test: the credentials were sent to the servers of the album covers.
TEST_F(HttpBaseRequestTest, RequestWithoutCredentialsDoesNotSendThem) {

  server_.set_redirect_url(other_server_.Url(u"/target"_s));
  TestRequest request(true);

  QNetworkReply *reply = request.CreateGetRequestWithoutCredentials(server_.Url(u"/redirect"_s));
  ASSERT_TRUE(WaitForFinished(reply));
  EXPECT_EQ(QNetworkReply::NoError, reply->error());
  ASSERT_EQ(1, server_.requests().count());
  EXPECT_FALSE(HasCredentials(server_.requests().value(0)));
  ASSERT_EQ(1, other_server_.requests().count());
  EXPECT_FALSE(HasCredentials(other_server_.requests().value(0)));

}

}  // namespace
