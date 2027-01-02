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

#include <algorithm>

#include <QList>
#include <QPointer>
#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QUrl>
#include <QUrlQuery>
#include <QSignalSpy>
#include <QTest>
#include <QNetworkRequest>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "constants/discogssettings.h"
#include "constants/opentidalsettings.h"
#include "covermanager/discogscoverprovider.h"
#include "covermanager/musicbrainzcoverprovider.h"
#include "covermanager/opentidalcoverprovider.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

// A reply which is finished by the test.
class ControlledNetworkReply : public QNetworkReply {
 public:
  explicit ControlledNetworkReply(const QNetworkRequest &network_request, QObject *parent = nullptr) : QNetworkReply(parent), pos_(0) {
    setRequest(network_request);
    setUrl(network_request.url());
    setOperation(QNetworkAccessManager::GetOperation);
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
  }

  void abort() override {
    if (isFinished()) return;
    setError(QNetworkReply::OperationCanceledError, u"Operation canceled"_s);
    setFinished(true);
    Q_EMIT finished();
  }

  void Finish(const QByteArray &data) {
    if (isFinished()) return;
    data_ = data;
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
    setFinished(true);
    Q_EMIT finished();
  }

  void FinishUnauthorized() {
    if (isFinished()) return;
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 401);
    setError(QNetworkReply::AuthenticationRequiredError, u"Host requires authentication"_s);
    setFinished(true);
    Q_EMIT finished();
  }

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
};

// Keeps the replies open until the test finishes them.
class ControlledNetworkAccessManager : public NetworkAccessManager {
 public:
  QList<QPointer<ControlledNetworkReply>> replies;
  // The URLs are kept, the replies are deleted when they're handled.
  QList<QUrl> urls;

  // The paths of the requests sent, to tell which kind of request it is.
  QStringList Paths() const {
    QStringList paths;
    for (const QUrl &url : urls) {
      paths << url.path();
    }
    return paths;
  }

  bool WaitForRequests(const int count) const {
    return QTest::qWaitFor([this, count]() { return replies.count() >= count; }, 5000) && replies.count() == count;
  }

  void FinishReply(const int i, const QByteArray &data) {
    if (replies.value(i)) replies.value(i)->Finish(data);
  }

  void FinishReplyUnauthorized(const int i) {
    if (replies.value(i)) replies.value(i)->FinishUnauthorized();
  }

  // The decoded queries of the requests sent, to tell which search a request is for.
  QStringList Queries() const {
    QStringList queries;
    for (const QUrl &url : urls) {
      queries << QUrlQuery(url).toString(QUrl::FullyDecoded);
    }
    return queries;
  }

 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {
    Q_UNUSED(op)
    Q_UNUSED(outgoing_data)
    ControlledNetworkReply *reply = new ControlledNetworkReply(network_request, this);
    replies << reply;
    urls << network_request.url();
    return reply;
  }
};

constexpr char kMusicbrainzReleases[] = R"({"releases": [{"id": "100", "title": "Album", "artist-credit": [{"artist": {"name": "Artist"}}]}]})";

// The settings are cleared, and custom credentials are set, so the tests don't depend on the credentials compiled in.
void SetCustomApiCredentials(const QString &settings_group, const QString &use_custom_api_credentials_key, const QString &client_id_key, const QString &client_secret_key) {

  Settings s;
  s.remove(settings_group);
  s.beginGroup(settings_group);
  s.setValue(use_custom_api_credentials_key, true);
  s.setValue(client_id_key, u"client_id"_s);
  s.setValue(client_secret_key, u"client_secret"_s);
  s.endGroup();

}

// Regression test: canceling a search left its requests in the queue, they were still sent, one each second, before the requests for the next searches.
TEST(CoverProviderCancelTest, DiscogsCanceledSearchIsNotSent) {

  SetCustomApiCredentials(u"Discogs"_s, QLatin1String(DiscogsSettings::kUseCustomApiCredentials), QLatin1String(DiscogsSettings::kClientId), QLatin1String(DiscogsSettings::kClientSecret));

  SharedPtr<ControlledNetworkAccessManager> network = make_shared<ControlledNetworkAccessManager>();
  DiscogsCoverProvider provider(network);
  QSignalSpy spy(&provider, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider.StartSearch(u"Canceled Artist"_s, u"Canceled Album"_s, QString(), 1));
  ASSERT_TRUE(provider.StartSearch(u"Next Artist"_s, u"Next Album"_s, QString(), 2));
  provider.CancelSearch(1);

  ASSERT_TRUE(QTest::qWaitFor([&network]() { return !network->replies.isEmpty(); }, 5000));
  QTest::qWait(1500);

  const QStringList queries = network->Queries();
  ASSERT_EQ(1, queries.count()) << queries.join(u", "_s).toStdString();
  EXPECT_TRUE(queries.first().contains(u"next artist"_s)) << queries.first().toStdString();
  EXPECT_EQ(0, spy.count());

}

// Regression test: canceling a search left its release requests in the queue, they were sent before the requests for the next searches.
TEST(CoverProviderCancelTest, DiscogsCanceledReleasesAreNotSent) {

  SetCustomApiCredentials(u"Discogs"_s, QLatin1String(DiscogsSettings::kUseCustomApiCredentials), QLatin1String(DiscogsSettings::kClientId), QLatin1String(DiscogsSettings::kClientSecret));

  SharedPtr<ControlledNetworkAccessManager> network = make_shared<ControlledNetworkAccessManager>();
  DiscogsCoverProvider provider(network);
  QSignalSpy spy(&provider, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider.StartSearch(u"Canceled Artist"_s, u"Canceled Album"_s, QString(), 1));
  ASSERT_TRUE(network->WaitForRequests(1));
  ASSERT_TRUE(provider.StartSearch(u"Next Artist"_s, u"Next Album"_s, QString(), 2));

  // The search reply queues a release request for each release.
  network->FinishReply(0, R"({"results": [{"id": 101, "title": "Canceled Album", "resource_url": "https://api.discogs.com/masters/101"}, {"id": 102, "title": "Canceled Album", "resource_url": "https://api.discogs.com/masters/102"}]})");
  provider.CancelSearch(1);

  ASSERT_TRUE(QTest::qWaitFor([&network]() { return network->replies.count() >= 2; }, 5000));
  QTest::qWait(1500);

  const QStringList queries = network->Queries();
  ASSERT_EQ(2, queries.count()) << network->Paths().join(u", "_s).toStdString();
  EXPECT_TRUE(queries.last().contains(u"next artist"_s)) << queries.last().toStdString();
  EXPECT_EQ(0, spy.count());

}

// Regression test: all releases of a search were requested before the next searches were sent, so when several covers were fetched, the other searches reached the time limit before they were sent.
TEST(CoverProviderCancelTest, DiscogsSearchesTakeTurns) {

  SetCustomApiCredentials(u"Discogs"_s, QLatin1String(DiscogsSettings::kUseCustomApiCredentials), QLatin1String(DiscogsSettings::kClientId), QLatin1String(DiscogsSettings::kClientSecret));

  SharedPtr<ControlledNetworkAccessManager> network = make_shared<ControlledNetworkAccessManager>();
  DiscogsCoverProvider provider(network);

  ASSERT_TRUE(provider.StartSearch(u"Artist"_s, u"First"_s, QString(), 1));
  ASSERT_TRUE(provider.StartSearch(u"Artist"_s, u"Second"_s, QString(), 2));
  ASSERT_TRUE(network->WaitForRequests(1));
  network->FinishReply(0, R"({"results": [{"id": 101, "title": "First", "resource_url": "https://api.discogs.com/masters/101"}, {"id": 102, "title": "First", "resource_url": "https://api.discogs.com/masters/102"}]})");
  ASSERT_TRUE(network->WaitForRequests(2));
  network->FinishReply(1, R"({"results": [{"id": 201, "title": "Second", "resource_url": "https://api.discogs.com/masters/201"}, {"id": 202, "title": "Second", "resource_url": "https://api.discogs.com/masters/202"}]})");
  ASSERT_TRUE(QTest::qWaitFor([&network]() { return network->replies.count() == 6; }, 10000)) << network->Paths().join(u", "_s).toStdString();

  const QStringList expected_paths = QStringList() << u"/database/search"_s << u"/database/search"_s << u"/masters/101"_s << u"/masters/201"_s << u"/masters/102"_s << u"/masters/202"_s;
  EXPECT_EQ(expected_paths, network->Paths()) << network->Paths().join(u", "_s).toStdString();

}

// Regression test: the artist and album of a release were compared case sensitively, so a cover was dropped when both had different case, and a release by several artists was handled as a release by various artists.
TEST(CoverProviderCancelTest, DiscogsReleaseWithDifferentCaseIsReported) {

  SetCustomApiCredentials(u"Discogs"_s, QLatin1String(DiscogsSettings::kUseCustomApiCredentials), QLatin1String(DiscogsSettings::kClientId), QLatin1String(DiscogsSettings::kClientSecret));

  SharedPtr<ControlledNetworkAccessManager> network = make_shared<ControlledNetworkAccessManager>();
  DiscogsCoverProvider provider(network);
  QSignalSpy results_spy(&provider, &CoverProvider::SearchResults);
  QSignalSpy finished_spy(&provider, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider.StartSearch(u"the artist"_s, u"the album"_s, QString(), 1));
  ASSERT_TRUE(network->WaitForRequests(1));
  network->FinishReply(0, R"({"results": [{"id": 101, "title": "The Artist - The Album", "resource_url": "https://api.discogs.com/masters/101"}, {"id": 102, "title": "The Artist - The Album", "resource_url": "https://api.discogs.com/masters/102"}, {"id": 103, "title": "The Album", "resource_url": "https://api.discogs.com/masters/103"}]})");

  // A release by the artist, a release by the artist and another artist, and another release by another artist, which is not reported.
  const QByteArray images = R"("images": [{"type": "primary", "resource_url": "https://localhost/1.jpg", "width": 600, "height": 600}])";
  ASSERT_TRUE(network->WaitForRequests(2));
  network->FinishReply(1, R"({"title": "The Album", "artists": [{"name": "The Artist"}], )" + images + "}");
  ASSERT_TRUE(network->WaitForRequests(3));
  network->FinishReply(2, R"({"title": "The Album", "artists": [{"name": "Another Artist"}, {"name": "The Artist"}], )" + images + "}");
  ASSERT_TRUE(network->WaitForRequests(4));
  network->FinishReply(3, R"({"title": "Another Album", "artists": [{"name": "Another Artist"}], )" + images + "}");

  EXPECT_EQ(1, finished_spy.count());
  ASSERT_EQ(2, results_spy.count());
  for (const QList<QVariant> &arguments : std::as_const(results_spy)) {
    const CoverProviderSearchResults results = arguments.value(1).value<CoverProviderSearchResults>();
    ASSERT_EQ(1, results.count());
    EXPECT_EQ(u"The Artist"_s, results.first().artist);
    EXPECT_EQ(u"The Album"_s, results.first().album);
  }

}

// Regression test: canceling a search did nothing, its request was still sent before the requests for the next searches.
TEST(CoverProviderCancelTest, MusicbrainzCanceledSearchIsNotSent) {

  SharedPtr<ControlledNetworkAccessManager> network = make_shared<ControlledNetworkAccessManager>();
  MusicbrainzCoverProvider provider(network);
  QSignalSpy spy(&provider, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider.StartSearch(u"Canceled Artist"_s, u"Canceled Album"_s, QString(), 1));
  ASSERT_TRUE(provider.StartSearch(u"Next Artist"_s, u"Next Album"_s, QString(), 2));
  provider.CancelSearch(1);

  ASSERT_TRUE(QTest::qWaitFor([&network]() { return !network->replies.isEmpty(); }, 5000));
  QTest::qWait(1500);

  const QStringList queries = network->Queries();
  ASSERT_EQ(1, queries.count()) << queries.join(u", "_s).toStdString();
  EXPECT_TRUE(queries.first().contains(u"Next Artist"_s)) << queries.first().toStdString();
  EXPECT_EQ(0, spy.count());

}

// Regression test: a plus sign was sent as it is, which the server reads as a space, and a backslash wasn't escaped, so it could escape the quote after the text.
TEST(CoverProviderCancelTest, MusicbrainzSearchIsEscaped) {

  SharedPtr<ControlledNetworkAccessManager> network = make_shared<ControlledNetworkAccessManager>();
  MusicbrainzCoverProvider provider(network);

  ASSERT_TRUE(provider.StartSearch(u"A & \"B\""_s, u" + 100%25 \\ "_s, QString(), 1));
  ASSERT_TRUE(network->WaitForRequests(1));

  // The text is decoded like the server does, where a plus sign is a space.
  const QString query = QUrlQuery(network->urls.first()).queryItemValue(u"query"_s, QUrl::FullyEncoded).replace(u'+', u' ');
  EXPECT_EQ(u"release:\"+ 100%25 \\\\\" AND artist:\"A & \\\"B\\\"\""_s, QUrl::fromPercentEncoding(query.toLatin1()));

}

// Regression test: the reply for a canceled search was still handled, and the search reported its results.
TEST(CoverProviderCancelTest, MusicbrainzReplyAfterCancelIsNotReported) {

  SharedPtr<ControlledNetworkAccessManager> network = make_shared<ControlledNetworkAccessManager>();
  MusicbrainzCoverProvider provider(network);
  QSignalSpy spy(&provider, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider.StartSearch(u"Artist"_s, u"Album"_s, QString(), 1));
  ASSERT_TRUE(network->WaitForRequests(1));

  provider.CancelSearch(1);
  network->FinishReply(0, kMusicbrainzReleases);
  QTest::qWait(200);

  EXPECT_EQ(0, spy.count());

}

// A search which is not canceled reports its results.
TEST(CoverProviderCancelTest, MusicbrainzSearchWithoutCancelIsFinished) {

  SharedPtr<ControlledNetworkAccessManager> network = make_shared<ControlledNetworkAccessManager>();
  MusicbrainzCoverProvider provider(network);
  QSignalSpy spy(&provider, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider.StartSearch(u"Artist"_s, u"Album"_s, QString(), 1));
  ASSERT_TRUE(network->WaitForRequests(1));
  network->FinishReply(0, kMusicbrainzReleases);

  ASSERT_TRUE(QTest::qWaitFor([&spy]() { return !spy.isEmpty(); }, 5000));
  ASSERT_EQ(1, spy.count());
  EXPECT_EQ(1, spy.first().value(0).toInt());
  EXPECT_EQ(1, spy.first().value(1).value<CoverProviderSearchResults>().count());

}

class OpenTidalCoverProviderCancelTest : public ::testing::Test {
 protected:
  void SetUp() override {

    SetCustomApiCredentials(u"OpenTidal"_s, QLatin1String(OpenTidalSettings::kUseCustomApiCredentials), QLatin1String(OpenTidalSettings::kClientId), QLatin1String(OpenTidalSettings::kClientSecret));
    Settings s;
    s.beginGroup(u"OpenTidal"_s);
    s.setValue(u"token_type"_s, u"Bearer"_s);
    s.setValue(u"access_token"_s, u"token"_s);
    s.endGroup();

    network_ = make_shared<ControlledNetworkAccessManager>();
    provider_ = std::make_unique<OpenTidalCoverProvider>(network_);

  }

  void TearDown() override {
    provider_.reset();
    Settings s;
    s.remove(u"OpenTidal"_s);
  }

  SharedPtr<ControlledNetworkAccessManager> network_;
  std::unique_ptr<OpenTidalCoverProvider> provider_;
};

constexpr char kOpenTidalAccessToken[] = R"({"token_type": "Bearer", "access_token": "new_token", "expires_in": 3600})";

// Regression test: when two requests were rejected with the same access token, the second one stopped the login the first one started, and the provider never logged in again.
TEST_F(OpenTidalCoverProviderCancelTest, SecondRejectedRequestKeepsLogin) {

  ASSERT_TRUE(provider_->StartSearch(u"First Artist"_s, u"First Album"_s, QString(), 1));
  ASSERT_TRUE(provider_->StartSearch(u"Second Artist"_s, u"Second Album"_s, QString(), 2));
  ASSERT_TRUE(network_->WaitForRequests(2));

  network_->FinishReplyUnauthorized(0);
  ASSERT_TRUE(provider_->StartSearch(u"Third Artist"_s, u"Third Album"_s, QString(), 3));
  ASSERT_TRUE(network_->WaitForRequests(3));
  ASSERT_TRUE(network_->Paths().last().endsWith(u"/oauth2/token"_s)) << network_->Paths().last().toStdString();

  network_->FinishReplyUnauthorized(1);
  network_->FinishReply(2, kOpenTidalAccessToken);

  // The rejected searches are sent again, and the third search is sent.
  ASSERT_TRUE(network_->WaitForRequests(6)) << network_->Paths().join(u", "_s).toStdString();
  EXPECT_TRUE(network_->Queries().at(3).contains(u"Second Artist"_s)) << network_->Queries().at(3).toStdString();
  EXPECT_TRUE(network_->Queries().at(4).contains(u"First Artist"_s)) << network_->Queries().at(4).toStdString();
  EXPECT_TRUE(network_->Queries().at(5).contains(u"Third Artist"_s)) << network_->Queries().at(5).toStdString();

}

// Regression test: a request rejected with the old access token after logging in again cleared the new access token.
TEST_F(OpenTidalCoverProviderCancelTest, RejectedRequestAfterLoginKeepsNewAccessToken) {

  ASSERT_TRUE(provider_->StartSearch(u"First Artist"_s, u"First Album"_s, QString(), 1));
  ASSERT_TRUE(provider_->StartSearch(u"Second Artist"_s, u"Second Album"_s, QString(), 2));
  ASSERT_TRUE(network_->WaitForRequests(2));

  network_->FinishReplyUnauthorized(0);
  ASSERT_TRUE(network_->WaitForRequests(3));
  network_->FinishReply(2, kOpenTidalAccessToken);
  network_->FinishReplyUnauthorized(1);

  // Both searches are sent again.
  ASSERT_TRUE(network_->WaitForRequests(5));
  EXPECT_TRUE(network_->Queries().at(3).contains(u"Second Artist"_s)) << network_->Paths().at(3).toStdString();
  EXPECT_TRUE(network_->Queries().at(4).contains(u"First Artist"_s)) << network_->Paths().at(4).toStdString();
  ASSERT_TRUE(network_->replies.last());
  EXPECT_EQ("Bearer new_token", network_->replies.last()->request().rawHeader("Authorization").toStdString());

}

// Regression test: changing the API credentials while logging in stopped the login, and the provider never logged in again.
TEST_F(OpenTidalCoverProviderCancelTest, ChangedApiCredentialsWhileLoggingInLogsInAgain) {

  ASSERT_TRUE(provider_->StartSearch(u"First Artist"_s, u"First Album"_s, QString(), 1));
  ASSERT_TRUE(network_->WaitForRequests(1));
  network_->FinishReplyUnauthorized(0);
  ASSERT_TRUE(provider_->StartSearch(u"Second Artist"_s, u"Second Album"_s, QString(), 2));
  ASSERT_TRUE(network_->WaitForRequests(2));
  ASSERT_TRUE(network_->Paths().last().endsWith(u"/oauth2/token"_s)) << network_->Paths().last().toStdString();

  Settings s;
  s.beginGroup(u"OpenTidal"_s);
  s.setValue(QLatin1String(OpenTidalSettings::kClientId), u"new_client_id"_s);
  s.endGroup();
  provider_->ReloadSettings();

  ASSERT_TRUE(network_->WaitForRequests(3));
  EXPECT_TRUE(network_->Paths().last().endsWith(u"/oauth2/token"_s)) << network_->Paths().last().toStdString();
  network_->FinishReply(2, kOpenTidalAccessToken);
  ASSERT_TRUE(network_->WaitForRequests(5));
  EXPECT_TRUE(network_->Queries().last().contains(u"Second Artist"_s)) << network_->Queries().last().toStdString();

}

// Regression test: the saved access token was used after it expired, so the first search was rejected and finished without results.
TEST_F(OpenTidalCoverProviderCancelTest, ExpiredAccessTokenLogsInBeforeSearching) {

  Settings s;
  s.beginGroup(u"OpenTidal"_s);
  s.setValue(u"login_time"_s, QDateTime::currentSecsSinceEpoch() - 7200);
  s.setValue(u"expires_in"_s, 3600);
  s.endGroup();
  provider_ = std::make_unique<OpenTidalCoverProvider>(network_);

  ASSERT_TRUE(provider_->StartSearch(u"Artist"_s, u"Album"_s, QString(), 1));
  ASSERT_TRUE(network_->WaitForRequests(1));
  EXPECT_TRUE(network_->Paths().last().endsWith(u"/oauth2/token"_s)) << network_->Paths().last().toStdString();
  network_->FinishReply(0, kOpenTidalAccessToken);

  ASSERT_TRUE(network_->WaitForRequests(2));
  ASSERT_TRUE(network_->replies.last());
  EXPECT_EQ("Bearer new_token", network_->replies.last()->request().rawHeader("Authorization").toStdString());

}

// Regression test: the request which was rejected first was not sent again after logging in, so its search was finished without results.
TEST_F(OpenTidalCoverProviderCancelTest, RejectedRequestIsSentAgainOnce) {

  QSignalSpy spy(&*provider_, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider_->StartSearch(u"Artist"_s, u"Album"_s, QString(), 1));
  ASSERT_TRUE(network_->WaitForRequests(1));
  network_->FinishReplyUnauthorized(0);
  EXPECT_EQ(0, spy.count());

  ASSERT_TRUE(network_->WaitForRequests(2));
  network_->FinishReply(1, kOpenTidalAccessToken);
  ASSERT_TRUE(network_->WaitForRequests(3));
  EXPECT_TRUE(network_->Queries().last().contains(u"Artist"_s)) << network_->Paths().last().toStdString();

  // When the new access token is rejected too, the search is finished.
  network_->FinishReplyUnauthorized(2);
  EXPECT_EQ(1, spy.count());
  QTest::qWait(1000);
  EXPECT_EQ(2, network_->Paths().filter(u"/searchResults"_s).count()) << network_->Paths().join(u", "_s).toStdString();
  EXPECT_EQ(1, spy.count());

}

// When logging in failed, a request which is rejected later finishes its search, instead of waiting until logging in is tried again.
TEST_F(OpenTidalCoverProviderCancelTest, RejectedRequestAfterFailedLoginFinishesSearch) {

  QSignalSpy spy(&*provider_, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider_->StartSearch(u"First Artist"_s, u"First Album"_s, QString(), 1));
  ASSERT_TRUE(provider_->StartSearch(u"Second Artist"_s, u"Second Album"_s, QString(), 2));
  ASSERT_TRUE(network_->WaitForRequests(2));

  network_->FinishReplyUnauthorized(0);
  ASSERT_TRUE(network_->WaitForRequests(3));
  network_->FinishReplyUnauthorized(2);
  EXPECT_EQ(1, spy.count());

  network_->FinishReplyUnauthorized(1);
  EXPECT_EQ(2, spy.count());

}

// Regression test: canceling a search did nothing, its requests were still sent before the requests for the next searches.
TEST_F(OpenTidalCoverProviderCancelTest, CanceledSearchIsNotSent) {

  QSignalSpy spy(&*provider_, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider_->StartSearch(u"Canceled Artist"_s, u"Canceled Album"_s, QString(), 1));
  ASSERT_TRUE(provider_->StartSearch(u"Next Artist"_s, u"Next Album"_s, QString(), 2));
  provider_->CancelSearch(1);

  ASSERT_TRUE(QTest::qWaitFor([this]() { return !network_->replies.isEmpty(); }, 5000));
  QTest::qWait(700);

  const QStringList queries = network_->Queries();
  ASSERT_EQ(1, queries.count()) << queries.join(u", "_s).toStdString();
  EXPECT_TRUE(queries.first().contains(u"Next Artist"_s)) << queries.first().toStdString();
  EXPECT_EQ(0, spy.count());

}

// Regression test: the reply for a canceled search was still handled, it queued a request for each album found, and the search reported its results.
TEST_F(OpenTidalCoverProviderCancelTest, ReplyAfterCancelAddsNoRequests) {

  QSignalSpy spy(&*provider_, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider_->StartSearch(u"Artist"_s, u"Album"_s, QString(), 1));
  ASSERT_TRUE(QTest::qWaitFor([this]() { return network_->replies.count() == 1; }, 5000));

  provider_->CancelSearch(1);
  ASSERT_TRUE(network_->replies.first());
  network_->replies.first()->Finish(R"({"included": [{"id": "100", "type": "albums", "attributes": {"title": "Album"}}, {"id": "101", "type": "albums", "attributes": {"title": "Album"}}]})");
  QTest::qWait(1000);

  EXPECT_EQ(1, network_->replies.count()) << network_->Queries().join(u", "_s).toStdString();
  EXPECT_EQ(0, spy.count());

}

// Regression test: canceling a search left its album cover requests in the queue, they were sent before the requests for the next searches.
TEST_F(OpenTidalCoverProviderCancelTest, CanceledAlbumCoverRequestsAreNotSent) {

  QSignalSpy spy(&*provider_, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider_->StartSearch(u"Canceled Artist"_s, u"Canceled Album"_s, QString(), 1));
  ASSERT_TRUE(network_->WaitForRequests(1));
  ASSERT_TRUE(provider_->StartSearch(u"Next Artist"_s, u"Next Album"_s, QString(), 2));

  network_->FinishReply(0, R"({"included": [{"id": "100", "type": "albums", "attributes": {"title": "Album"}}, {"id": "101", "type": "albums", "attributes": {"title": "Album"}}]})");
  provider_->CancelSearch(1);

  ASSERT_TRUE(QTest::qWaitFor([this]() { return network_->replies.count() >= 2; }, 5000));
  QTest::qWait(700);

  const QStringList paths = network_->Paths();
  ASSERT_EQ(2, paths.count()) << paths.join(u", "_s).toStdString();
  EXPECT_TRUE(paths.last().endsWith(u"/searchResults"_s)) << paths.last().toStdString();
  EXPECT_TRUE(network_->Queries().last().contains(u"Next Artist"_s)) << network_->Queries().last().toStdString();
  EXPECT_EQ(0, spy.count());

}

// Regression test: canceling a search left its artwork requests in the queue, they were sent before the requests for the next searches.
TEST_F(OpenTidalCoverProviderCancelTest, CanceledArtworkRequestsAreNotSent) {

  QSignalSpy spy(&*provider_, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider_->StartSearch(u"Canceled Artist"_s, u"Canceled Album"_s, QString(), 1));
  ASSERT_TRUE(network_->WaitForRequests(1));
  network_->FinishReply(0, R"({"included": [{"id": "100", "type": "albums", "attributes": {"title": "Album"}}]})");
  ASSERT_TRUE(network_->WaitForRequests(2));
  ASSERT_TRUE(provider_->StartSearch(u"Next Artist"_s, u"Next Album"_s, QString(), 2));

  network_->FinishReply(1, R"({"data": [{"id": "200", "type": "artworks"}, {"id": "201", "type": "artworks"}]})");
  provider_->CancelSearch(1);

  ASSERT_TRUE(QTest::qWaitFor([this]() { return network_->replies.count() >= 3; }, 5000));
  QTest::qWait(700);

  const QStringList paths = network_->Paths();
  ASSERT_EQ(3, paths.count()) << paths.join(u", "_s).toStdString();
  EXPECT_TRUE(paths.last().endsWith(u"/searchResults"_s)) << paths.last().toStdString();
  EXPECT_TRUE(network_->Queries().last().contains(u"Next Artist"_s)) << network_->Queries().last().toStdString();
  EXPECT_EQ(0, spy.count());

}

// Regression test: the album cover reply for a canceled search was still handled, it queued a request for each artwork.
TEST_F(OpenTidalCoverProviderCancelTest, AlbumCoverReplyAfterCancelAddsNoRequests) {

  QSignalSpy spy(&*provider_, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider_->StartSearch(u"Artist"_s, u"Album"_s, QString(), 1));
  ASSERT_TRUE(network_->WaitForRequests(1));
  network_->FinishReply(0, R"({"included": [{"id": "100", "type": "albums", "attributes": {"title": "Album"}}]})");
  ASSERT_TRUE(network_->WaitForRequests(2));

  provider_->CancelSearch(1);
  network_->FinishReply(1, R"({"data": [{"id": "200", "type": "artworks"}, {"id": "201", "type": "artworks"}]})");
  QTest::qWait(1000);

  EXPECT_EQ(2, network_->replies.count()) << network_->Paths().join(u", "_s).toStdString();
  EXPECT_EQ(0, spy.count());

}

// Regression test: the results were only reported when the search finished, so they were lost when the search reached the time limit.
TEST_F(OpenTidalCoverProviderCancelTest, ResultsAreReportedBeforeSearchIsFinished) {

  QSignalSpy results_spy(&*provider_, &CoverProvider::SearchResults);
  QSignalSpy finished_spy(&*provider_, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider_->StartSearch(u"Artist"_s, u"Album"_s, QString(), 1));
  ASSERT_TRUE(network_->WaitForRequests(1));
  network_->FinishReply(0, R"({"included": [{"id": "100", "type": "albums", "attributes": {"title": "Album"}}, {"id": "101", "type": "albums", "attributes": {"title": "Other"}}]})");
  ASSERT_TRUE(network_->WaitForRequests(2));
  network_->FinishReply(1, R"({"data": [{"id": "200", "type": "artworks"}]})");
  ASSERT_TRUE(network_->WaitForRequests(3));
  network_->FinishReply(2, R"({"data": {"attributes": {"files": [{"href": "https://localhost/1.jpg", "meta": {"width": 1280, "height": 1280}}]}}})");

  EXPECT_EQ(0, finished_spy.count());
  ASSERT_EQ(1, results_spy.count());
  EXPECT_EQ(1, results_spy.first().first().toInt());
  const CoverProviderSearchResults results = results_spy.first().last().value<CoverProviderSearchResults>();
  ASSERT_EQ(1, results.count());
  EXPECT_EQ(u"Album"_s, results.first().album);

  // The last album has no artwork, the results already reported are not reported again.
  ASSERT_TRUE(network_->WaitForRequests(4));
  network_->FinishReply(3, R"({"data": []})");
  EXPECT_EQ(1, results_spy.count());
  ASSERT_EQ(1, finished_spy.count());
  EXPECT_TRUE(finished_spy.first().last().value<CoverProviderSearchResults>().isEmpty());

}

// Regression test: all the requests of a search were sent before the requests of the next search, so the last searches could reach the time limit before any cover was found.
TEST_F(OpenTidalCoverProviderCancelTest, SearchesTakeTurns) {

  ASSERT_TRUE(provider_->StartSearch(u"First Artist"_s, u"First Album"_s, QString(), 1));
  ASSERT_TRUE(provider_->StartSearch(u"Second Artist"_s, u"Second Album"_s, QString(), 2));
  ASSERT_TRUE(network_->WaitForRequests(2));
  network_->FinishReply(0, R"({"included": [{"id": "100", "type": "albums"}, {"id": "101", "type": "albums"}, {"id": "102", "type": "albums"}]})");
  network_->FinishReply(1, R"({"included": [{"id": "200", "type": "albums"}, {"id": "201", "type": "albums"}, {"id": "202", "type": "albums"}]})");
  ASSERT_TRUE(network_->WaitForRequests(3));

  // A new search is sent before the remaining albums of the other searches.
  ASSERT_TRUE(provider_->StartSearch(u"Third Artist"_s, u"Third Album"_s, QString(), 3));
  ASSERT_TRUE(network_->WaitForRequests(8));

  QStringList requests;
  const QStringList paths = network_->Paths();
  for (const QString &path : paths) {
    requests << (path.contains(u"/albums/"_s) ? path.section(u'/', -3, -3) : path.section(u'/', -1));
  }
  EXPECT_EQ(u"searchResults searchResults 100 searchResults 200 101 201 102"_s, requests.join(u' ')) << requests.join(u' ').toStdString();

}

// The artwork reply for a canceled search doesn't report the results.
TEST_F(OpenTidalCoverProviderCancelTest, ArtworkReplyAfterCancelIsNotReported) {

  QSignalSpy spy(&*provider_, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider_->StartSearch(u"Artist"_s, u"Album"_s, QString(), 1));
  ASSERT_TRUE(network_->WaitForRequests(1));
  network_->FinishReply(0, R"({"included": [{"id": "100", "type": "albums", "attributes": {"title": "Album"}}]})");
  ASSERT_TRUE(network_->WaitForRequests(2));
  network_->FinishReply(1, R"({"data": [{"id": "200", "type": "artworks"}]})");
  ASSERT_TRUE(network_->WaitForRequests(3));

  provider_->CancelSearch(1);
  network_->FinishReply(2, R"({"data": {"attributes": {"files": [{"href": "https://example.com/cover.jpg", "meta": {"width": 1280, "height": 1280}}]}}})");
  QTest::qWait(700);

  EXPECT_EQ(3, network_->replies.count()) << network_->Paths().join(u", "_s).toStdString();
  EXPECT_EQ(0, spy.count());

}

// A search which is not canceled still requests the album covers and artwork, and reports its results when they're received.
TEST_F(OpenTidalCoverProviderCancelTest, SearchWithoutCancelIsFinished) {

  QSignalSpy results_spy(&*provider_, &CoverProvider::SearchResults);
  QSignalSpy spy(&*provider_, &CoverProvider::SearchFinished);

  ASSERT_TRUE(provider_->StartSearch(u"Artist"_s, u"Album"_s, QString(), 1));
  ASSERT_TRUE(QTest::qWaitFor([this]() { return network_->replies.count() == 1; }, 5000));
  network_->replies.first()->Finish(R"({"included": [{"id": "100", "type": "albums", "attributes": {"title": "Album"}}]})");

  ASSERT_TRUE(network_->WaitForRequests(2));
  network_->FinishReply(1, R"({"data": [{"id": "200", "type": "artworks"}]})");
  ASSERT_TRUE(network_->WaitForRequests(3));
  network_->FinishReply(2, R"({"data": {"attributes": {"files": [{"href": "https://example.com/cover.jpg", "meta": {"width": 1280, "height": 1280}}]}}})");

  ASSERT_TRUE(QTest::qWaitFor([&spy]() { return !spy.isEmpty(); }, 5000));
  ASSERT_EQ(1, spy.count());
  EXPECT_EQ(1, spy.first().value(0).toInt());
  ASSERT_EQ(1, results_spy.count());
  EXPECT_EQ(1, results_spy.first().value(0).toInt());
  EXPECT_EQ(1, results_spy.first().value(1).value<CoverProviderSearchResults>().count());

}

}  // namespace
