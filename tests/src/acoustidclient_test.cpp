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

#include "gtest_include.h"

#include <algorithm>
#include <cstring>

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QIODevice>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QPointer>
#include <QSignalSpy>
#include <QTest>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "constants/acoustidsettings.h"
#include "tagfetcher/acoustidclient.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static,returning-void-expression

namespace {

// A reply which is finished by the test, no network is used and the keys in the requests are synthetic.
class ControlledNetworkReply : public QNetworkReply {
 public:
  explicit ControlledNetworkReply(const QNetworkRequest &network_request, QObject *parent = nullptr) : QNetworkReply(parent), pos_(0), redirect_allowed_count_(0) {
    setRequest(network_request);
    setUrl(network_request.url());
    setOperation(QNetworkAccessManager::PostOperation);
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    QObject::connect(this, &QNetworkReply::redirectAllowed, this, [this]() { ++redirect_allowed_count_; });
  }

  void abort() override {
    if (isFinished()) return;
    setError(QNetworkReply::OperationCanceledError, u"Operation canceled"_s);
    setFinished(true);
    Q_EMIT finished();
  }

  void Finish(const int http_status_code, const QByteArray &data) {
    if (isFinished()) return;
    data_ = data;
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, http_status_code);
    if (http_status_code >= 400) {
      setError(QNetworkReply::ContentOperationNotPermittedError, u"HTTP error"_s);
    }
    setFinished(true);
    Q_EMIT finished();
  }

  // Simulates Qt asking whether a redirect may be followed, as it does with UserVerifiedRedirectPolicy.
  void EmitRedirected(const QUrl &redirect_url) { Q_EMIT redirected(redirect_url); }

  int redirect_allowed_count() const { return redirect_allowed_count_; }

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
  QByteArray data_;
  qint64 pos_;
  int redirect_allowed_count_;
};

// Records the requests and keeps the replies open until the test finishes them.
class RecordingNetworkAccessManager : public NetworkAccessManager {
 public:
  explicit RecordingNetworkAccessManager() { elapsed_timer_.start(); }

  QList<qint64> request_times_;
  QList<QNetworkAccessManager::Operation> request_operations_;
  QList<QNetworkRequest> requests_;
  QList<QByteArray> request_bodies_;
  QList<QPointer<ControlledNetworkReply>> replies_;

  void FinishReply(const qsizetype i, const int http_status_code, const QByteArray &data) {
    if (replies_.value(i)) replies_.value(i)->Finish(http_status_code, data);
  }

 protected:
  QNetworkReply *createRequest(Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {
    request_times_ << elapsed_timer_.elapsed();
    request_operations_ << op;
    requests_ << network_request;
    if (outgoing_data) request_bodies_ << outgoing_data->peek(outgoing_data->bytesAvailable());
    ControlledNetworkReply *reply = new ControlledNetworkReply(network_request, this);
    replies_ << reply;
    return reply;
  }

 private:
  QElapsedTimer elapsed_timer_;
};

QStringList *sCapturedMessages = nullptr;

void CaptureMessage(QtMsgType type, const QMessageLogContext &context, const QString &message) {
  Q_UNUSED(type)
  Q_UNUSED(context)
  if (sCapturedMessages) *sCapturedMessages << message;
}

constexpr char kOkReply[] = R"({"status":"ok","results":[]})";

class AcoustidClientTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Settings s;
    s.beginGroup(QLatin1String(AcoustidSettings::kSettingsGroup));
    s.setValue(AcoustidSettings::kUseCustomAppApiKey, true);
    s.setValue(AcoustidSettings::kAppApiKey, u"testkey"_s);
    s.setValue(AcoustidSettings::kUserApiKey, u"testuserkey"_s);
    s.endGroup();
    network_ = make_shared<RecordingNetworkAccessManager>();
  }

  void TearDown() override {
    Settings s;
    s.remove(QLatin1String(AcoustidSettings::kSettingsGroup));
  }

  static bool WaitForFinished(QSignalSpy *spy, const int count) {
    QElapsedTimer timer;
    timer.start();
    while (spy->count() < count) {
      if (timer.elapsed() > 10000) return false;
      spy->wait(100);
    }
    return true;
  }

  SharedPtr<RecordingNetworkAccessManager> network_;
};

TEST_F(AcoustidClientTest, RequestsAreRateLimited) {

  AcoustidClient client(network_);
  QSignalSpy spy(&client, &AcoustidClient::Finished);

  for (int i = 0; i < 4; ++i) {
    QString error;
    ASSERT_TRUE(client.Start(i, u"fingerprint"_s, 180000, error)) << error.toStdString();
  }

  // Only the first request is sent right away.
  ASSERT_EQ(1, network_->request_times_.count());

  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(QTest::qWaitFor([this, i]() { return network_->replies_.count() > i; }, 5000));
    network_->FinishReply(i, 200, kOkReply);
  }
  ASSERT_TRUE(WaitForFinished(&spy, 4));
  ASSERT_EQ(4, network_->request_times_.count());

  // AcoustID allows 3 requests per second, timers can fire a little early.
  for (qsizetype i = 1; i < network_->request_times_.count(); ++i) {
    EXPECT_GE(network_->request_times_.at(i) - network_->request_times_.at(i - 1), 330) << "request " << i;
  }

}

TEST_F(AcoustidClientTest, LookupSendsClientAndUserApiKeys) {

  AcoustidClient client(network_);
  QSignalSpy spy(&client, &AcoustidClient::Finished);

  QString error;
  ASSERT_TRUE(client.Start(0, u"fingerprint"_s, 180000, error)) << error.toStdString();
  ASSERT_EQ(1, network_->requests_.count());
  network_->FinishReply(0, 200, kOkReply);
  ASSERT_TRUE(WaitForFinished(&spy, 1));

  ASSERT_EQ(1, network_->request_bodies_.count());
  const QByteArray body = network_->request_bodies_.at(0);
  EXPECT_TRUE(body.contains("client=testkey")) << body.toStdString();
  EXPECT_TRUE(body.contains("user=testuserkey")) << body.toStdString();

  // The keys are in the body of a POST to AcoustID only, they are not in the URL.
  EXPECT_EQ(QNetworkAccessManager::PostOperation, network_->request_operations_.at(0));
  const QNetworkRequest request = network_->requests_.at(0);
  EXPECT_EQ(u"https"_s, request.url().scheme());
  EXPECT_EQ(u"api.acoustid.org"_s, request.url().host());
  EXPECT_FALSE(request.url().toString().contains(u"testkey"_s));
  EXPECT_FALSE(request.url().toString().contains(u"testuserkey"_s));

  // A redirect to another server must not be followed with the keys in the body, and the reply is not cached.
  EXPECT_EQ(static_cast<int>(QNetworkRequest::UserVerifiedRedirectPolicy), request.attribute(QNetworkRequest::RedirectPolicyAttribute).toInt());
  EXPECT_EQ(static_cast<int>(QNetworkRequest::AlwaysNetwork), request.attribute(QNetworkRequest::CacheLoadControlAttribute).toInt());
  EXPECT_FALSE(request.attribute(QNetworkRequest::CacheSaveControlAttribute).toBool());

}

TEST_F(AcoustidClientTest, MissingUserApiKeyFailsWithoutRequest) {

  Settings s;
  s.beginGroup(QLatin1String(AcoustidSettings::kSettingsGroup));
  s.remove(AcoustidSettings::kUserApiKey);
  s.endGroup();

  AcoustidClient client(network_);

  QString error;
  EXPECT_FALSE(client.Start(0, u"fingerprint"_s, 180000, error));
  EXPECT_TRUE(error.contains(u"user API key"_s)) << error.toStdString();
  EXPECT_EQ(0, network_->request_times_.count());

}

TEST_F(AcoustidClientTest, CancelRemovesQueuedRequest) {

  AcoustidClient client(network_);
  QSignalSpy spy(&client, &AcoustidClient::Finished);

  for (int i = 0; i < 3; ++i) {
    QString error;
    ASSERT_TRUE(client.Start(i, u"fingerprint"_s, 180000, error)) << error.toStdString();
  }
  client.Cancel(1);
  network_->FinishReply(0, 200, kOkReply);
  ASSERT_TRUE(QTest::qWaitFor([this]() { return network_->replies_.count() >= 2; }, 5000));
  network_->FinishReply(1, 200, kOkReply);

  ASSERT_TRUE(WaitForFinished(&spy, 2));
  // Wait for the time the cancelled request would have been sent.
  spy.wait(1000);

  EXPECT_EQ(2, network_->request_times_.count());
  ASSERT_EQ(2, spy.count());
  EXPECT_EQ(0, spy.at(0).at(0).toInt());
  EXPECT_EQ(2, spy.at(1).at(0).toInt());

}

TEST_F(AcoustidClientTest, RedirectToAnotherServerIsNotFollowed) {

  AcoustidClient client(network_);
  QSignalSpy spy(&client, &AcoustidClient::Finished);

  QString error;
  ASSERT_TRUE(client.Start(0, u"fingerprint"_s, 180000, error)) << error.toStdString();
  ASSERT_EQ(1, network_->replies_.count());
  ControlledNetworkReply *reply = network_->replies_.at(0);
  ASSERT_TRUE(reply);

  // The body with the API keys must not be sent to another server.
  reply->EmitRedirected(QUrl(u"https://example.com/v2/lookup"_s));
  EXPECT_EQ(0, reply->redirect_allowed_count());
  ASSERT_TRUE(WaitForFinished(&spy, 1));
  EXPECT_TRUE(spy.at(0).at(2).toString().contains(u"another server example.com"_s)) << spy.at(0).at(2).toString().toStdString();
  EXPECT_FALSE(spy.at(0).at(2).toString().contains(u"testuserkey"_s));

}

TEST_F(AcoustidClientTest, RedirectToSameServerIsFollowed) {

  AcoustidClient client(network_);
  QSignalSpy spy(&client, &AcoustidClient::Finished);

  QString error;
  ASSERT_TRUE(client.Start(0, u"fingerprint"_s, 180000, error)) << error.toStdString();
  ASSERT_EQ(1, network_->replies_.count());
  ControlledNetworkReply *reply = network_->replies_.at(0);
  ASSERT_TRUE(reply);

  reply->EmitRedirected(QUrl(u"https://api.acoustid.org/v2/lookup"_s));
  EXPECT_EQ(1, reply->redirect_allowed_count());
  network_->FinishReply(0, 200, kOkReply);
  ASSERT_TRUE(WaitForFinished(&spy, 1));
  EXPECT_TRUE(spy.at(0).at(2).toString().isEmpty());

}

TEST_F(AcoustidClientTest, UserKeyRequiredErrorIsMappedByCode) {

  AcoustidClient client(network_);
  QSignalSpy spy(&client, &AcoustidClient::Finished);

  QString error;
  ASSERT_TRUE(client.Start(0, u"fingerprint"_s, 180000, error)) << error.toStdString();
  // No "user" in the message, the code alone says the user key is required.
  network_->FinishReply(0, 400, R"({"status":"error","error":{"code":21,"message":"Missing required parameter"}})");
  ASSERT_TRUE(WaitForFinished(&spy, 1));
  EXPECT_TRUE(spy.at(0).at(2).toString().contains(u"user API key"_s)) << spy.at(0).at(2).toString().toStdString();

}

TEST_F(AcoustidClientTest, InvalidUserKeyErrorIsMapped) {

  AcoustidClient client(network_);
  QSignalSpy spy(&client, &AcoustidClient::Finished);

  QString error;
  ASSERT_TRUE(client.Start(0, u"fingerprint"_s, 180000, error)) << error.toStdString();
  network_->FinishReply(0, 400, R"json({"status":"error","error":{"code":6,"message":"invalid user API key (\"User with the API key does not exist\")"}})json");
  ASSERT_TRUE(WaitForFinished(&spy, 1));
  EXPECT_TRUE(spy.at(0).at(2).toString().contains(u"in the AcoustID settings"_s)) << spy.at(0).at(2).toString().toStdString();

}

TEST_F(AcoustidClientTest, UserKeyRequiredErrorIsMappedByName) {

  AcoustidClient client(network_);
  QSignalSpy spy(&client, &AcoustidClient::Finished);

  QString error;
  ASSERT_TRUE(client.Start(0, u"fingerprint"_s, 180000, error)) << error.toStdString();
  network_->FinishReply(0, 400, R"({"status":"error","error":{"code":0,"name":"USER_KEY_REQUIRED","message":"Connect an account"}})");
  ASSERT_TRUE(WaitForFinished(&spy, 1));
  EXPECT_TRUE(spy.at(0).at(2).toString().contains(u"user API key"_s)) << spy.at(0).at(2).toString().toStdString();

}

TEST_F(AcoustidClientTest, ApiKeysAndFingerprintAreNotLoggedOrShownInErrorsAfterKeyRotation) {

  QStringList messages;
  sCapturedMessages = &messages;
  // The log messages are debug messages in the default category, which Qt drops before the message handler when debug messages are disabled by the logging rules of the system, like on Fedora.
  QLoggingCategory *default_category = QLoggingCategory::defaultCategory();
  const bool debug_enabled = default_category->isDebugEnabled();
  default_category->setEnabled(QtDebugMsg, true);
  const QtMessageHandler original_message_handler = qInstallMessageHandler(&CaptureMessage);

  // Mixed-case keys, so the lowercased echo below only stays hidden if the redaction ignores case.
  {
    Settings s;
    s.beginGroup(QLatin1String(AcoustidSettings::kSettingsGroup));
    s.setValue(AcoustidSettings::kAppApiKey, u"TestKey"_s);
    s.setValue(AcoustidSettings::kUserApiKey, u"TestUserKey"_s);
    s.endGroup();
  }

  AcoustidClient client(network_);
  QSignalSpy spy(&client, &AcoustidClient::Finished);

  QString error;
  const bool started = client.Start(0, u"synthetic+fingerprint/value="_s, 180000, error);
  if (started && network_->replies_.count() == 1) {
    // The keys are rotated in the settings while the request is running, so redacting only the keys now in the settings would miss the ones this request was sent with.
    Settings s;
    s.beginGroup(QLatin1String(AcoustidSettings::kSettingsGroup));
    s.setValue(AcoustidSettings::kAppApiKey, u"rotatedclientkey"_s);
    s.setValue(AcoustidSettings::kUserApiKey, u"rotateduserkey"_s);
    s.endGroup();
    // A server which echoes back the keys lowercased (as a hostname would) and the fingerprint it was sent, the fingerprint also in the percent-encoded form it was sent in.
    network_->FinishReply(0, 400, R"({"status":"error","error":{"code":3,"message":"Bad testkey testuserkey synthetic+fingerprint/value= synthetic%2Bfingerprint%2Fvalue%3D"}})");
    WaitForFinished(&spy, 1);
  }

  qInstallMessageHandler(original_message_handler);
  default_category->setEnabled(QtDebugMsg, debug_enabled);
  sCapturedMessages = nullptr;

  ASSERT_TRUE(started) << error.toStdString();
  ASSERT_EQ(1, spy.count());
  const QStringList secrets = {u"TestKey"_s, u"TestUserKey"_s, u"testkey"_s, u"testuserkey"_s, u"rotatedclientkey"_s, u"rotateduserkey"_s, u"synthetic+fingerprint/value="_s, u"synthetic%2Bfingerprint%2Fvalue%3D"_s};
  EXPECT_TRUE(spy.at(0).at(2).toString().contains(u"[redacted]"_s)) << spy.at(0).at(2).toString().toStdString();
  for (const QString &secret : secrets) {
    EXPECT_FALSE(spy.at(0).at(2).toString().contains(secret)) << spy.at(0).at(2).toString().toStdString();
    for (const QString &message : messages) {
      EXPECT_FALSE(message.contains(secret)) << message.toStdString();
    }
  }
  for (const QString &message : messages) {
    EXPECT_FALSE(message.contains(u"response body preview"_s)) << message.toStdString();
  }

}

TEST_F(AcoustidClientTest, RefusedRedirectErrorRedactsKeysAfterKeyRotation) {

  QStringList messages;
  sCapturedMessages = &messages;
  QLoggingCategory *default_category = QLoggingCategory::defaultCategory();
  const bool debug_enabled = default_category->isDebugEnabled();
  default_category->setEnabled(QtDebugMsg, true);
  const QtMessageHandler original_message_handler = qInstallMessageHandler(&CaptureMessage);

  AcoustidClient client(network_);
  QSignalSpy spy(&client, &AcoustidClient::Finished);

  QString error;
  const bool started = client.Start(0, u"syntheticfingerprintvalue"_s, 180000, error);
  if (started && network_->replies_.count() == 1) {
    // The keys are rotated in the settings while the request is running.
    Settings s;
    s.beginGroup(QLatin1String(AcoustidSettings::kSettingsGroup));
    s.setValue(AcoustidSettings::kAppApiKey, u"rotatedclientkey"_s);
    s.setValue(AcoustidSettings::kUserApiKey, u"rotateduserkey"_s);
    s.endGroup();
    // A refused redirect to a URL with the keys the request was sent with, the keys now in the settings and the fingerprint in its host, path and query.
    network_->replies_.at(0)->EmitRedirected(QUrl(u"https://testuserkey.example.com/testkey/rotatedclientkey/rotateduserkey/syntheticfingerprintvalue?user=testuserkey&fingerprint=syntheticfingerprintvalue"_s));
    WaitForFinished(&spy, 1);
  }

  qInstallMessageHandler(original_message_handler);
  default_category->setEnabled(QtDebugMsg, debug_enabled);
  sCapturedMessages = nullptr;

  ASSERT_TRUE(started) << error.toStdString();
  ASSERT_EQ(1, spy.count());
  EXPECT_TRUE(spy.at(0).at(2).toString().contains(u"another server"_s)) << spy.at(0).at(2).toString().toStdString();
  const QStringList secrets = {u"testkey"_s, u"testuserkey"_s, u"rotatedclientkey"_s, u"rotateduserkey"_s, u"syntheticfingerprintvalue"_s};
  for (const QString &secret : secrets) {
    EXPECT_FALSE(spy.at(0).at(2).toString().contains(secret)) << spy.at(0).at(2).toString().toStdString();
    for (const QString &message : messages) {
      EXPECT_FALSE(message.contains(secret)) << message.toStdString();
    }
  }
  // The refused redirect is still logged, with the values above redacted and without the query.
  bool redirect_logged = false;
  for (const QString &message : messages) {
    EXPECT_FALSE(message.contains(u"user=testuserkey"_s)) << message.toStdString();
    if (message.contains(u"Not following redirect from"_s)) {
      redirect_logged = true;
      EXPECT_TRUE(message.contains(u"[redacted]"_s)) << message.toStdString();
    }
  }
  EXPECT_TRUE(redirect_logged);

}

}  // namespace
