/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QIODevice>
#include <QList>
#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QUrlQuery>
#include <QTimer>
#include <QSignalSpy>
#include <QTest>
#include <QNetworkRequest>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "network/networkaccessmanager.h"
#include "lyrics/lyricsprovider.h"
#include "lyrics/lyricssearchrequest.h"
#include "lyrics/lyricssearchresult.h"
#include "lyrics/lrcliblyricsprovider.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {

// A reply which finishes from the event loop.
class FakeNetworkReply : public QNetworkReply {
 public:
  explicit FakeNetworkReply(const QNetworkRequest &network_request, const int http_status_code, const QByteArray &data, QObject *parent) : QNetworkReply(parent), data_(data), pos_(0) {
    setRequest(network_request);
    setUrl(network_request.url());
    setOperation(QNetworkAccessManager::GetOperation);
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, http_status_code);
    if (http_status_code == 404) setError(QNetworkReply::ContentNotFoundError, u"Not found"_s);
    else if (http_status_code != 200) setError(QNetworkReply::UnknownServerError, u"Server error"_s);
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    QTimer::singleShot(0, this, &FakeNetworkReply::Finish);
  }

  void abort() override { Finish(); }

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
  void Finish() {
    if (isFinished()) return;
    setFinished(true);
    Q_EMIT finished();
  }

  const QByteArray data_;
  qint64 pos_;
};

// Only has the lyrics for one album, which are also returned without an album, like LrcLib.
class FakeLrcLibNetwork : public NetworkAccessManager {
 public:
  explicit FakeLrcLibNetwork(const QString &album, const int error_code = 404) : album_(album), error_code_(error_code) {}

  QList<QUrlQuery> queries;

 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {
    Q_UNUSED(op)
    Q_UNUSED(outgoing_data)
    const QUrlQuery url_query(network_request.url());
    queries << url_query;
    const QString album = url_query.queryItemValue(u"album_name"_s);
    if (!album_.isEmpty() && (album.isEmpty() || album == album_)) {
      return new FakeNetworkReply(network_request, 200, R"({"trackName": "Title", "artistName": "Artist", "albumName": "Album", "plainLyrics": "Lyrics", "syncedLyrics": "[00:01.00] Lyrics"})", this);
    }
    return new FakeNetworkReply(network_request, error_code_, "{\"statusCode\": " + QByteArray::number(error_code_) + ", \"name\": \"Error\", \"message\": \"Error\"}", this);
  }

 private:
  const QString album_;
  const int error_code_;
};

LyricsSearchRequest SearchRequest(const qint64 duration) {

  LyricsSearchRequest request;
  request.artist = u"Artist"_s;
  request.album = u"Album"_s;
  request.title = u"Title"_s;
  request.duration = duration;
  return request;

}

TEST(LrcLibLyricsProviderTest, SearchQueryHasDuration) {

  const QUrlQuery url_query = LrcLibLyricsProvider::SearchQuery(SearchRequest(215));
  EXPECT_EQ(u"Title"_s, url_query.queryItemValue(u"track_name"_s));
  EXPECT_EQ(u"Artist"_s, url_query.queryItemValue(u"artist_name"_s));
  EXPECT_EQ(u"Album"_s, url_query.queryItemValue(u"album_name"_s));
  EXPECT_EQ(u"215"_s, url_query.queryItemValue(u"duration"_s));

}

// Regression test: songs with an unknown length, like radio streams, were searched with the duration 0, so LrcLib, which only returns lyrics for a track with the same duration, didn't find any lyrics.
TEST(LrcLibLyricsProviderTest, SearchQueryWithoutUnknownDuration) {

  for (const qint64 duration : {-1LL, 0LL}) {
    const QUrlQuery url_query = LrcLibLyricsProvider::SearchQuery(SearchRequest(duration));
    EXPECT_FALSE(url_query.hasQueryItem(u"duration"_s)) << duration;
    EXPECT_EQ(u"Title"_s, url_query.queryItemValue(u"track_name"_s));
  }

}

// The album is optional.
TEST(LrcLibLyricsProviderTest, SearchQueryWithoutEmptyAlbum) {

  LyricsSearchRequest request = SearchRequest(215);
  request.album.clear();
  const QUrlQuery url_query = LrcLibLyricsProvider::SearchQuery(request);
  EXPECT_FALSE(url_query.hasQueryItem(u"album_name"_s));
  EXPECT_EQ(u"Title"_s, url_query.queryItemValue(u"track_name"_s));

}

// LrcLib only accepts a duration up to an hour.
TEST(LrcLibLyricsProviderTest, SearchQueryWithoutDurationLongerThanAnHour) {

  EXPECT_EQ(u"3600"_s, LrcLibLyricsProvider::SearchQuery(SearchRequest(3600)).queryItemValue(u"duration"_s));
  EXPECT_FALSE(LrcLibLyricsProvider::SearchQuery(SearchRequest(3601)).hasQueryItem(u"duration"_s));

}

// Regression test: no lyrics were found for a song on an album which LrcLib doesn't have, like a compilation.
TEST(LrcLibLyricsProviderTest, UnknownAlbumIsSearchedWithoutAlbum) {

  const SharedPtr<FakeLrcLibNetwork> network = make_shared<FakeLrcLibNetwork>(u"Other"_s);
  LrcLibLyricsProvider provider(network);
  QSignalSpy spy(&provider, &LyricsProvider::SearchFinished);

  ASSERT_TRUE(provider.StartSearchAsync(1, SearchRequest(215)));
  ASSERT_TRUE(spy.wait(5000));
  ASSERT_EQ(1, spy.count());
  EXPECT_EQ(1, spy.at(0).at(0).toInt());
  const LyricsSearchResults results = spy.at(0).at(1).value<LyricsSearchResults>();
  ASSERT_EQ(1, results.count());
  EXPECT_EQ(u"[00:01.00] Lyrics"_s, results.first().synced_lyrics);

  ASSERT_EQ(2, network->queries.count());
  EXPECT_EQ(u"Album"_s, network->queries.at(0).queryItemValue(u"album_name"_s));
  EXPECT_FALSE(network->queries.at(1).hasQueryItem(u"album_name"_s));
  // The synchronized lyrics must be for a song with the same duration.
  EXPECT_EQ(u"215"_s, network->queries.at(1).queryItemValue(u"duration"_s));

}

// The search is only repeated when it can find other lyrics.
TEST(LrcLibLyricsProviderTest, SearchIsNotRepeatedMoreThanNeeded) {

  const auto requests = [](const QString &lrclib_album, const int error_code, const QString &album) {
    const SharedPtr<FakeLrcLibNetwork> network = make_shared<FakeLrcLibNetwork>(lrclib_album, error_code);
    LrcLibLyricsProvider provider(network);
    QSignalSpy spy(&provider, &LyricsProvider::SearchFinished);
    LyricsSearchRequest request = SearchRequest(215);
    request.album = album;
    provider.StartSearchAsync(1, request);
    spy.wait(5000);
    QTest::qWait(10);
    EXPECT_EQ(1, spy.count());
    return network->queries.count();
  };

  // Found with the album.
  EXPECT_EQ(1, requests(u"Album"_s, 404, u"Album"_s));
  // Not found at all.
  EXPECT_EQ(2, requests(QString(), 404, u"Album"_s));
  EXPECT_EQ(1, requests(QString(), 404, QString()));
  // Too many requests.
  EXPECT_EQ(1, requests(QString(), 429, u"Album"_s));

}

// The search can be canceled after it was repeated.
TEST(LrcLibLyricsProviderTest, RepeatedSearchIsCanceled) {

  const SharedPtr<FakeLrcLibNetwork> network = make_shared<FakeLrcLibNetwork>(u"Other"_s);
  LrcLibLyricsProvider provider(network);
  QSignalSpy spy(&provider, &LyricsProvider::SearchFinished);

  provider.StartSearchAsync(1, SearchRequest(215));
  ASSERT_TRUE(QTest::qWaitFor([&network]() { return network->queries.count() == 2; }, 5000));
  provider.CancelSearch(1);
  QTest::qWait(20);
  EXPECT_EQ(0, spy.count());

}

}  // namespace
