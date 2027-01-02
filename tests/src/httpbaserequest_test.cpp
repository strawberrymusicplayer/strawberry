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
#include <QNetworkReply>
#include <QString>
#include <QTest>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "network/httpbaserequest.h"
#include "network/networkaccessmanager.h"
#include "redirectingserver.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

// clazy:excludeall=non-pod-global-static

namespace {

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
