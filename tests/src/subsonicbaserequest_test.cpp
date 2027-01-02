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

#include <algorithm>
#include <cstring>

#include "gtest_include.h"

#include <QtGlobal>
#include <QByteArray>
#include <QString>
#include <QVariant>
#include <QUrl>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QNetworkAccessManager>

#include "includes/shared_ptr.h"
#include "network/networkaccessmanager.h"
#include "subsonic/subsonicbaserequest.h"

using namespace Qt::Literals::StringLiterals;

namespace {

// A finished reply with the given HTTP status and data, the error string has the URL decoded like Qt writes it.
class FinishedNetworkReply : public QNetworkReply {
 public:
  explicit FinishedNetworkReply(const QByteArray &data, const int http_status_code = 200, const QUrl &url = QUrl(u"https://subsonic.example.org/rest/getAlbumList2.view"_s), QObject *parent = nullptr) : QNetworkReply(parent), data_(data), pos_(0) {
    const QNetworkRequest network_request(url);
    setRequest(network_request);
    setUrl(network_request.url());
    setOperation(QNetworkAccessManager::GetOperation);
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, http_status_code);
    // Opening the reply clears the error string, so the error is set after.
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    if (http_status_code >= 400) {
      setError(QNetworkReply::ContentNotFoundError, u"Error transferring %1 - server replied: Not Found"_s.arg(url.toDisplayString()));
    }
    setFinished(true);
  }

  void abort() override {}
  qint64 bytesAvailable() const override { return data_.size() - pos_ + QNetworkReply::bytesAvailable(); }

 protected:
  qint64 readData(char *data, const qint64 maxlen) override {
    const qint64 len = std::min(maxlen, data_.size() - pos_);
    if (len <= 0) return -1;
    memcpy(data, data_.constData() + pos_, static_cast<size_t>(len));
    pos_ += len;
    return len;
  }

 private:
  const QByteArray data_;
  qint64 pos_;
};

// Parses replies like the Subsonic requests, ParseJsonObject() doesn't use the service.
class TestSubsonicRequest : public SubsonicBaseRequest {
 public:
  TestSubsonicRequest() : SubsonicBaseRequest(nullptr, SharedPtr<NetworkAccessManager>()) {}

  JsonObjectResult Parse(const QByteArray &data, const int http_status_code = 200, const QUrl &url = QUrl(u"https://subsonic.example.org/rest/getAlbumList2.view"_s)) {
    FinishedNetworkReply reply(data, http_status_code, url);
    return ParseJsonObject(&reply);
  }

 protected:
  void Error(const QString &error, const QVariant &debug = QVariant()) override {
    Q_UNUSED(error)
    Q_UNUSED(debug)
  }
};

// Regression test: Subsonic servers send API errors with HTTP status 200 in "subsonic-response", which was returned as a successful reply, so a wrong password was shown as "Json reply is missing albumList.".
TEST(SubsonicBaseRequestTest, FailedResponseIsAPIError) {

  TestSubsonicRequest request;
  const SubsonicBaseRequest::JsonObjectResult result = request.Parse(R"({"subsonic-response": {"status": "failed", "version": "1.16.1", "error": {"code": 40, "message": "Wrong username or password"}}})");

  EXPECT_FALSE(result.success());
  EXPECT_EQ(SubsonicBaseRequest::ErrorCode::APIError, result.error_code);
  EXPECT_EQ(u"Wrong username or password (40)"_s, result.error_message);
  EXPECT_TRUE(result.json_object.isEmpty());

}

// A failed status is an error also when the server doesn't send an error object.
TEST(SubsonicBaseRequestTest, FailedResponseWithoutErrorIsAPIError) {

  TestSubsonicRequest request;
  const SubsonicBaseRequest::JsonObjectResult result = request.Parse(R"({"subsonic-response": {"status": "failed", "version": "1.16.1"}})");

  EXPECT_FALSE(result.success());
  EXPECT_EQ(SubsonicBaseRequest::ErrorCode::APIError, result.error_code);
  EXPECT_FALSE(result.error_message.isEmpty());

}

// An error without a message still shows the code.
TEST(SubsonicBaseRequestTest, FailedResponseWithoutMessageShowsCode) {

  TestSubsonicRequest request;
  const SubsonicBaseRequest::JsonObjectResult result = request.Parse(R"({"subsonic-response": {"status": "failed", "error": {"code": 70}}})");

  EXPECT_EQ(SubsonicBaseRequest::ErrorCode::APIError, result.error_code);
  EXPECT_TRUE(result.error_message.endsWith(u"(70)"_s)) << result.error_message.toStdString();

}

// A successful reply returns the response object.
TEST(SubsonicBaseRequestTest, OkResponseReturnsResponseObject) {

  TestSubsonicRequest request;
  const SubsonicBaseRequest::JsonObjectResult result = request.Parse(R"({"subsonic-response": {"status": "ok", "version": "1.16.1", "albumList2": {"album": []}}})");

  EXPECT_TRUE(result.success()) << result.error_message.toStdString();
  EXPECT_TRUE(result.json_object.contains("albumList2"_L1));

}

// An error object outside "subsonic-response" is still an API error.
TEST(SubsonicBaseRequestTest, TopLevelErrorIsAPIError) {

  TestSubsonicRequest request;
  const SubsonicBaseRequest::JsonObjectResult result = request.Parse(R"({"error": {"code": 10, "message": "Required parameter is missing"}})");

  EXPECT_EQ(SubsonicBaseRequest::ErrorCode::APIError, result.error_code);
  EXPECT_EQ(u"Required parameter is missing (10)"_s, result.error_message);

}

// A failed response sent with an HTTP error keeps the server's message instead of the HTTP error.
TEST(SubsonicBaseRequestTest, FailedResponseWithHttpErrorShowsServerMessage) {

  TestSubsonicRequest request;
  const SubsonicBaseRequest::JsonObjectResult result = request.Parse(R"({"subsonic-response": {"status": "failed", "error": {"code": 70, "message": "Album not found"}}})", 404);

  EXPECT_EQ(SubsonicBaseRequest::ErrorCode::APIError, result.error_code);
  EXPECT_EQ(u"Album not found (70)"_s, result.error_message);

}

// Regression test: the URL in the error string is decoded, so a username with a space ended the URL, and the password after it was kept in the error message.
TEST(SubsonicBaseRequestTest, HttpErrorDoesNotShowCredentials) {

  TestSubsonicRequest request;
  const QUrl url(u"https://subsonic.example.org/rest/getAlbumList2.view?c=Strawberry&v=1.11.0&f=json&u=John%20Doe&p=enc:736563726574"_s);
  const SubsonicBaseRequest::JsonObjectResult result = request.Parse("Not Found", 404, url);

  EXPECT_EQ(SubsonicBaseRequest::ErrorCode::NetworkError, result.error_code);
  EXPECT_FALSE(result.error_message.contains(u"736563726574"_s)) << result.error_message.toStdString();
  EXPECT_FALSE(result.error_message.contains(u"Doe"_s)) << result.error_message.toStdString();
  EXPECT_TRUE(result.error_message.contains(u"https://subsonic.example.org/rest/getAlbumList2.view"_s)) << result.error_message.toStdString();

}

}  // namespace
