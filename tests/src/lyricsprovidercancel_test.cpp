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

#include <algorithm>
#include <cstring>

#include "gtest_include.h"

#include <QObject>
#include <QIODevice>
#include <QList>
#include <QPointer>
#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QSignalSpy>
#include <QScopeGuard>
#include <QTest>
#include <QNetworkRequest>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "constants/geniussettings.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "lyrics/azlyricscomlyricsprovider.h"
#include "lyrics/geniuslyricsprovider.h"
#include "lyrics/letraslyricsprovider.h"
#include "lyrics/lrcliblyricsprovider.h"
#include "lyrics/lyricsfetcher.h"
#include "lyrics/lyricsprovider.h"
#include "lyrics/lyricsproviders.h"
#include "lyrics/lyricssearchrequest.h"
#include "lyrics/lyricssearchresult.h"
#include "lyrics/ovhlyricsprovider.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {

// A reply which is finished by the test.
class ControlledNetworkReply : public QNetworkReply {
 public:
  explicit ControlledNetworkReply(const QNetworkRequest &network_request, int *aborted, QObject *parent = nullptr) : QNetworkReply(parent), aborted_(aborted), pos_(0) {
    setRequest(network_request);
    setUrl(network_request.url());
    setOperation(QNetworkAccessManager::GetOperation);
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
  }

  void abort() override {
    if (isFinished()) return;
    ++*aborted_;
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

  qint64 bytesAvailable() const override { return data_.size() - pos_ + QNetworkReply::bytesAvailable(); }

 protected:
  qint64 readData(char *data, const qint64 maxlen) override {
    const qint64 len = std::min(maxlen, static_cast<qint64>(data_.size()) - pos_);
    if (len <= 0) return -1;
    memcpy(data, data_.constData() + pos_, static_cast<size_t>(len));
    pos_ += len;
    return len;
  }

 private:
  int *aborted_;
  QByteArray data_;
  qint64 pos_;
};

// Keeps the replies open until the test finishes them.
class ControlledNetworkAccessManager : public NetworkAccessManager {
 public:
  QList<QPointer<ControlledNetworkReply>> replies;
  int aborted = 0;

  bool WaitForRequests(const int count) const {
    return QTest::qWaitFor([this, count]() { return replies.count() >= count; }, 5000) && replies.count() == count;
  }

  void FinishReply(const int i, const QByteArray &data) {
    if (replies.value(i)) replies.value(i)->Finish(data);
  }

 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {
    Q_UNUSED(op)
    Q_UNUSED(outgoing_data)
    ControlledNetworkReply *reply = new ControlledNetworkReply(network_request, &aborted, this);
    replies << reply;
    return reply;
  }
};

LyricsSearchRequest Request() {

  LyricsSearchRequest request;
  request.albumartist = u"Artist"_s;
  request.artist = u"Artist"_s;
  request.album = u"Album"_s;
  request.title = u"Title"_s;
  return request;

}

template <typename T>
class LyricsProviderCancelTest : public ::testing::Test {};

using Providers = ::testing::Types<AzLyricsComLyricsProvider, LetrasLyricsProvider, LrcLibLyricsProvider, OVHLyricsProvider>;
TYPED_TEST_SUITE(LyricsProviderCancelTest, Providers);

// Regression test: canceling a search did nothing, so its requests were still sent and downloaded.
TYPED_TEST(LyricsProviderCancelTest, OnlyCanceledSearchIsAborted) {

  const SharedPtr<ControlledNetworkAccessManager> network = make_shared<ControlledNetworkAccessManager>();
  TypeParam provider(network);
  QSignalSpy spy(&provider, &LyricsProvider::SearchFinished);

  ASSERT_TRUE(provider.StartSearchAsync(1, Request()));
  ASSERT_TRUE(provider.StartSearchAsync(2, Request()));
  ASSERT_TRUE(network->WaitForRequests(2));

  provider.CancelSearch(1);
  EXPECT_EQ(1, network->aborted);
  ASSERT_TRUE(network->replies.at(0));
  EXPECT_TRUE(network->replies.at(0)->isFinished());
  ASSERT_TRUE(network->replies.at(1));
  EXPECT_FALSE(network->replies.at(1)->isFinished());

  // The other search still finishes, and canceling finished and unknown searches does nothing.
  network->FinishReply(1, "{}");
  ASSERT_TRUE(QTest::qWaitFor([&spy]() { return !spy.isEmpty(); }, 5000));
  provider.CancelSearch(1);
  provider.CancelSearch(2);
  provider.CancelSearch(3);
  QTest::qWait(10);
  ASSERT_EQ(1, spy.count());
  EXPECT_EQ(2, spy.at(0).at(0).toInt());
  EXPECT_EQ(1, network->aborted);

}

// The search is started from the event loop, so it can be canceled before the request is sent.
TYPED_TEST(LyricsProviderCancelTest, CanceledBeforeStart) {

  const SharedPtr<ControlledNetworkAccessManager> network = make_shared<ControlledNetworkAccessManager>();
  TypeParam provider(network);

  ASSERT_TRUE(provider.StartSearchAsync(1, Request()));
  ASSERT_TRUE(provider.StartSearchAsync(2, Request()));
  provider.CancelSearch(1);
  QTest::qWait(10);

  EXPECT_EQ(1, network->replies.count());
  EXPECT_EQ(0, network->aborted);

}

// Genius sends a request for each of the songs found, all of them are aborted.
TEST(GeniusLyricsProviderCancelTest, AllRequestsAreAborted) {

  // The session is cleared without client credentials, so custom credentials are set, then the test doesn't depend on the credentials compiled in.
  {
    Settings s;
    s.beginGroup(u"GeniusLyrics"_s);
    s.setValue(QLatin1String(GeniusSettings::kUseCustomApiCredentials), true);
    s.setValue(QLatin1String(GeniusSettings::kClientId), u"client_id"_s);
    s.setValue(QLatin1String(GeniusSettings::kClientSecret), u"client_secret"_s);
    s.setValue(u"token_type"_s, u"Bearer"_s);
    s.setValue(u"access_token"_s, u"token"_s);
    s.endGroup();
  }
  const QScopeGuard remove_settings = qScopeGuard([]() {
    Settings s;
    s.remove(u"GeniusLyrics"_s);
  });

  const SharedPtr<ControlledNetworkAccessManager> network = make_shared<ControlledNetworkAccessManager>();
  GeniusLyricsProvider provider(network);
  ASSERT_TRUE(provider.authenticated());
  QSignalSpy spy(&provider, &LyricsProvider::SearchFinished);

  // Canceled while searching for the songs.
  ASSERT_TRUE(provider.StartSearchAsync(1, Request()));
  ASSERT_TRUE(network->WaitForRequests(1));
  provider.CancelSearch(1);
  EXPECT_EQ(1, network->aborted);

  // Canceled while getting the lyrics of two songs.
  ASSERT_TRUE(provider.StartSearchAsync(2, Request()));
  ASSERT_TRUE(network->WaitForRequests(2));
  network->FinishReply(1, R"json({"meta": {"status": 200}, "response": {"hits": [
    {"result": {"title": "Title (Live)", "url": "https://genius.com/1", "primary_artist": {"name": "Artist"}}},
    {"result": {"title": "Title (Demo)", "url": "https://genius.com/2", "primary_artist": {"name": "Artist"}}}]}})json");
  ASSERT_TRUE(network->WaitForRequests(4));
  provider.CancelSearch(2);
  EXPECT_EQ(3, network->aborted);

  QTest::qWait(10);
  EXPECT_EQ(0, spy.count());

}

// Without lyrics, the search is repeated with the short title, but not when it was canceled while the page was parsed.
TEST(HtmlLyricsProviderCancelTest, CanceledWhileParsing) {

  const SharedPtr<ControlledNetworkAccessManager> network = make_shared<ControlledNetworkAccessManager>();
  AzLyricsComLyricsProvider provider(network);
  QSignalSpy spy(&provider, &LyricsProvider::SearchFinished);

  LyricsSearchRequest request = Request();
  request.title = u"Title (Live)"_s;
  ASSERT_TRUE(provider.StartSearchAsync(1, request));
  ASSERT_TRUE(network->WaitForRequests(1));
  network->FinishReply(0, "<html></html>");
  provider.CancelSearch(1);

  QTest::qWait(200);
  EXPECT_EQ(1, network->replies.count());
  EXPECT_EQ(0, spy.count());

  // Canceled while getting the page for the short title.
  ASSERT_TRUE(provider.StartSearchAsync(2, request));
  ASSERT_TRUE(network->WaitForRequests(2));
  network->FinishReply(1, "<html></html>");
  ASSERT_TRUE(network->WaitForRequests(3));
  provider.CancelSearch(2);
  EXPECT_EQ(1, network->aborted);
  EXPECT_EQ(0, spy.count());

}

// Skipping to another song clears the searches.
TEST(LyricsFetcherCancelTest, ClearAbortsRequests) {

  const SharedPtr<ControlledNetworkAccessManager> network = make_shared<ControlledNetworkAccessManager>();
  const SharedPtr<LyricsProviders> lyrics_providers = make_shared<LyricsProviders>();
  lyrics_providers->AddProvider(new LrcLibLyricsProvider(network, &*lyrics_providers));
  lyrics_providers->AddProvider(new OVHLyricsProvider(network, &*lyrics_providers));
  LyricsFetcher fetcher(lyrics_providers);
  QSignalSpy spy(&fetcher, &LyricsFetcher::LyricsFetched);

  fetcher.Search(u"Artist"_s, u"Artist"_s, u"Album"_s, u"Title"_s, 100);
  ASSERT_TRUE(network->WaitForRequests(2));
  fetcher.Clear();
  EXPECT_EQ(2, network->aborted);

  QTest::qWait(10);
  EXPECT_EQ(0, spy.count());

}

}  // namespace
