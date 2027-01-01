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
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QTimer>
#include <QSignalSpy>
#include <QNetworkRequest>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "constants/geniussettings.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "lyrics/geniuslyricsprovider.h"
#include "lyrics/lyricssearchrequest.h"
#include "lyrics/lyricssearchresult.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {

// A finished reply with the given data, finished() is emitted from the event loop like for a real reply.
class FakeNetworkReply : public QNetworkReply {
 public:
  explicit FakeNetworkReply(const QNetworkRequest &network_request, const QByteArray &data, const int delay, QObject *parent = nullptr) : QNetworkReply(parent), data_(data), pos_(0) {
    setRequest(network_request);
    setUrl(network_request.url());
    setOperation(QNetworkAccessManager::GetOperation);
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    setFinished(true);
    QTimer::singleShot(delay, this, &QNetworkReply::finished);
  }

  void abort() override {}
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
  const QByteArray data_;
  qint64 pos_;
};

// Answers the search on the API server with the songs in hits, by default one song, and everything else with the lyrics page of the song, the page for slow_url later than the others.
class FakeGeniusNetworkAccessManager : public NetworkAccessManager {
 public:
  QList<QNetworkRequest> requests;
  QByteArray hits = R"({"result": {"title": "Title", "url": "https://genius.com/Artist-title-lyrics", "primary_artist": {"name": "Artist"}}})";
  QUrl slow_url;

 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {

    Q_UNUSED(op)
    Q_UNUSED(outgoing_data)

    requests << network_request;

    QByteArray data = "<html><div data-lyrics-container=\"true\">Line 1<br>Line 2</div></html>";
    if (network_request.url().host() == "api.genius.com"_L1) {
      data = R"({"meta": {"status": 200}, "response": {"hits": [)" + hits + "]}}";
    }

    return new FakeNetworkReply(network_request, data, network_request.url() == slow_url ? 200 : 0, this);

  }
};

// The session is cleared without client credentials, so custom credentials are set, then the tests don't depend on the credentials compiled in.
class FakeGeniusSession {
 public:
  explicit FakeGeniusSession() {
    Settings s;
    s.beginGroup(u"GeniusLyrics"_s);
    s.setValue(QLatin1String(GeniusSettings::kUseCustomApiCredentials), true);
    s.setValue(QLatin1String(GeniusSettings::kClientId), u"client_id"_s);
    s.setValue(QLatin1String(GeniusSettings::kClientSecret), u"client_secret"_s);
    s.setValue(u"token_type"_s, u"Bearer"_s);
    s.setValue(u"access_token"_s, u"token"_s);
    s.endGroup();
  }

  ~FakeGeniusSession() {
    Settings s;
    s.remove(u"GeniusLyrics"_s);
  }

 private:
  Q_DISABLE_COPY_MOVE(FakeGeniusSession)
};

// Regression test: the access token was also sent with the request for the lyrics page, which is not on the API server.
TEST(GeniusLyricsProviderTest, AccessTokenIsOnlySentToApiServer) {

  const FakeGeniusSession session;

  const SharedPtr<FakeGeniusNetworkAccessManager> network = make_shared<FakeGeniusNetworkAccessManager>();
  GeniusLyricsProvider provider(network);
  ASSERT_TRUE(provider.authenticated());

  LyricsSearchRequest request;
  request.albumartist = u"Artist"_s;
  request.artist = u"Artist"_s;
  request.title = u"Title"_s;
  QSignalSpy spy_finished(&provider, &GeniusLyricsProvider::SearchFinished);
  ASSERT_TRUE(provider.StartSearchAsync(1, request));
  ASSERT_TRUE(spy_finished.count() > 0 || spy_finished.wait(10000));

  ASSERT_EQ(2, network->requests.count());
  EXPECT_EQ(u"api.genius.com"_s, network->requests.at(0).url().host());
  EXPECT_EQ(QByteArray("Bearer token"), network->requests.at(0).rawHeader("Authorization"));
  EXPECT_EQ(QUrl(u"https://genius.com/Artist-title-lyrics"_s), network->requests.at(1).url());
  EXPECT_FALSE(network->requests.at(1).hasRawHeader("Authorization"));

  // The lyrics are still found.
  const LyricsSearchResults results = spy_finished.at(0).at(1).value<LyricsSearchResults>();
  ASSERT_EQ(1, results.count());
  EXPECT_EQ(u"Line 1\nLine 2"_s, results.at(0).lyrics);

}

// Regression test: titles and artists only had to start or end the same, so the lyrics of another song were returned, and saved to the song.
TEST(GeniusLyricsProviderTest, OtherSongIsIgnored) {

  const FakeGeniusSession session;

  const SharedPtr<FakeGeniusNetworkAccessManager> network = make_shared<FakeGeniusNetworkAccessManager>();
  GeniusLyricsProvider provider(network);

  // The song on Genius is "Title" by "Artist".
  LyricsSearchRequest request;
  request.albumartist = u"Artist"_s;
  request.artist = u"Artist"_s;
  request.title = u"Other Title"_s;
  QSignalSpy spy_finished(&provider, &GeniusLyricsProvider::SearchFinished);
  ASSERT_TRUE(provider.StartSearchAsync(1, request));
  ASSERT_TRUE(spy_finished.count() > 0 || spy_finished.wait(10000));

  EXPECT_EQ(1, network->requests.count());
  EXPECT_TRUE(spy_finished.at(0).at(1).value<LyricsSearchResults>().isEmpty());

}

// Regression test: a title with another apostrophe or case was not taken as a full match, so the pages of all versions of the song were downloaded.
TEST(GeniusLyricsProviderTest, FullMatchStopsSearch) {

  const FakeGeniusSession session;

  const SharedPtr<FakeGeniusNetworkAccessManager> network = make_shared<FakeGeniusNetworkAccessManager>();
  network->hits = R"json({"result": {"title": "Don’t Title", "url": "https://genius.com/1", "primary_artist": {"name": "Artist"}}},
                         {"result": {"title": "Don’t Title (Remix)", "url": "https://genius.com/2", "primary_artist": {"name": "Artist"}}})json";
  GeniusLyricsProvider provider(network);

  LyricsSearchRequest request;
  request.albumartist = u"Various Artists"_s;
  request.artist = u"Artist"_s;
  request.title = u"don't title"_s;
  QSignalSpy spy_finished(&provider, &GeniusLyricsProvider::SearchFinished);
  ASSERT_TRUE(provider.StartSearchAsync(1, request));
  ASSERT_TRUE(spy_finished.count() > 0 || spy_finished.wait(10000));

  ASSERT_EQ(2, network->requests.count());
  EXPECT_EQ(QUrl(u"https://genius.com/1"_s), network->requests.at(1).url());
  EXPECT_EQ(1, spy_finished.at(0).at(1).value<LyricsSearchResults>().count());

}

// Regression test: the versions of the song were in the order the pages were received, so the lyrics of a demo could be used instead of the song.
TEST(GeniusLyricsProviderTest, BestVersionIsFirst) {

  const FakeGeniusSession session;

  const SharedPtr<FakeGeniusNetworkAccessManager> network = make_shared<FakeGeniusNetworkAccessManager>();
  GeniusLyricsProvider provider(network);

  const auto search_titles = [&provider](const QString &title) {
    LyricsSearchRequest request;
    request.albumartist = u"Artist"_s;
    request.artist = u"Artist"_s;
    request.title = title;
    QSignalSpy spy_finished(&provider, &GeniusLyricsProvider::SearchFinished);
    provider.StartSearchAsync(1, request);
    if (spy_finished.isEmpty()) spy_finished.wait(10000);
    QStringList titles;
    if (!spy_finished.isEmpty()) {
      const LyricsSearchResults results = spy_finished.at(0).at(1).value<LyricsSearchResults>();
      for (const LyricsSearchResult &result : results) {
        titles << result.title;
      }
    }
    return titles;
  };

  network->hits = R"json({"result": {"title": "Title (Demo) (Remix)", "url": "https://genius.com/1", "primary_artist": {"name": "Artist"}}},
                         {"result": {"title": "Title (Demo)", "url": "https://genius.com/2", "primary_artist": {"name": "Artist"}}},
                         {"result": {"title": "Title", "url": "https://genius.com/3", "primary_artist": {"name": "Artist"}}},
                         {"result": {"title": "Title (Live)", "url": "https://genius.com/4", "primary_artist": {"name": "Artist"}}})json";
  network->slow_url = QUrl(u"https://genius.com/3"_s);
  EXPECT_EQ(QStringList() << u"Title"_s << u"Title (Demo)"_s << u"Title (Live)"_s << u"Title (Demo) (Remix)"_s, search_titles(u"Title - Remastered 2015"_s));

  // The requested version is before the song without qualifiers.
  network->slow_url = QUrl(u"https://genius.com/4"_s);
  EXPECT_EQ(QStringList() << u"Title (Live)"_s << u"Title"_s << u"Title (Demo)"_s << u"Title (Demo) (Remix)"_s, search_titles(u"Title - Live"_s));

  network->hits = R"json({"result": {"title": "Title (Part 2) (1982 Remix)", "url": "https://genius.com/1", "primary_artist": {"name": "Artist"}}},
                         {"result": {"title": "Title, Pt. 2", "url": "https://genius.com/2", "primary_artist": {"name": "Artist"}}})json";
  network->slow_url = QUrl(u"https://genius.com/2"_s);
  EXPECT_EQ(QStringList() << u"Title, Pt. 2"_s << u"Title (Part 2) (1982 Remix)"_s, search_titles(u"Title - Part 2"_s));

}

// Regression test: guest artists and qualifiers were in the search, so Genius didn't find the song.
TEST(GeniusLyricsProviderTest, SearchText) {

  EXPECT_EQ(u"Artist Title"_s, GeniusLyricsProvider::SearchText(u"Artist"_s, u"Title"_s));
  EXPECT_EQ(u"Beyoncé Crazy in Love"_s, GeniusLyricsProvider::SearchText(u"Beyoncé feat. Jay-Z"_s, u"Crazy in Love"_s));
  EXPECT_EQ(u"Beyoncé Crazy in Love"_s, GeniusLyricsProvider::SearchText(u"Beyoncé (ft. Jay-Z)"_s, u"Crazy in Love (feat. Jay-Z)"_s));
  EXPECT_EQ(u"Beyoncé Crazy in Love"_s, GeniusLyricsProvider::SearchText(u"Beyoncé"_s, u"Crazy in Love featuring Jay-Z [Remix]"_s));
  EXPECT_EQ(u"Artist Title"_s, GeniusLyricsProvider::SearchText(u"Artist"_s, u"Title - Remastered 2015"_s));
  EXPECT_EQ(u"Artist Title"_s, GeniusLyricsProvider::SearchText(u"Artist"_s, u"Title (Live) - Remastered 2015"_s));
  EXPECT_EQ(u"Artist Title"_s, GeniusLyricsProvider::SearchText(u"Artist"_s, u"Title (Live - 2015) [Remix]"_s));
  EXPECT_EQ(u"Artist Title"_s, GeniusLyricsProvider::SearchText(u"Artist"_s, u"Title (Parts I-V)"_s));
  // The number of a part is kept.
  EXPECT_EQ(u"Artist Title (Part 2)"_s, GeniusLyricsProvider::SearchText(u"Artist"_s, u"Title (Part 2) [Live]"_s));
  EXPECT_EQ(u"Artist Title - Pt. II"_s, GeniusLyricsProvider::SearchText(u"Artist"_s, u"Title - Pt. II (Remastered 2015)"_s));
  // Other artists, brackets at the start, and the whole title are kept.
  EXPECT_EQ(u"Queen & David Bowie Under Pressure"_s, GeniusLyricsProvider::SearchText(u"Queen & David Bowie"_s, u"Under Pressure"_s));
  EXPECT_EQ(u"Artist (Start) Title"_s, GeniusLyricsProvider::SearchText(u"Artist"_s, u"(Start) Title"_s));
  EXPECT_EQ(u"Artist (Title)"_s, GeniusLyricsProvider::SearchText(u"Artist"_s, u"(Title)"_s));
  EXPECT_EQ(u"Artist Six ft Under"_s, GeniusLyricsProvider::SearchText(u"Artist"_s, u"Six ft Under"_s));
  EXPECT_EQ(u"Artist Defeat the Giant"_s, GeniusLyricsProvider::SearchText(u"Artist"_s, u"Defeat the Giant"_s));

}

TEST(GeniusLyricsProviderTest, SongTitleMatches) {

  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Home"_s, u"Home"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"don't stop me now"_s, u"Don’t Stop Me Now"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Home"_s, u"Home (Live)"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Home (feat. Someone)"_s, u"Home"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Home - Radio Edit"_s, u"Home"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Home feat. Someone"_s, u"Home"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Home feat. Someone - Radio Edit"_s, u"Home (Live)"_s));
  // Brackets at the start, and "&" instead of "and".
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Satisfaction"_s, u"(I Can’t Get No) Satisfaction"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Satisfaction - Live"_s, u"(I Can’t Get No) Satisfaction (Live 1966)"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"(I Can't Get No) Satisfaction"_s, u"Satisfaction"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Rock & Roll"_s, u"Rock and Roll"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Me and Bobby McGee"_s, u"Me & Bobby McGee (Demo)"_s));

  EXPECT_FALSE(GeniusLyricsProvider::SongTitleMatches(u"Home"_s, u"Coming Home"_s));
  EXPECT_FALSE(GeniusLyricsProvider::SongTitleMatches(u"Home"_s, u"Homesick"_s));
  EXPECT_FALSE(GeniusLyricsProvider::SongTitleMatches(u"Time"_s, u"Biding My Time"_s));
  EXPECT_FALSE(GeniusLyricsProvider::SongTitleMatches(u"Biding My Time"_s, u"Time"_s));
  EXPECT_FALSE(GeniusLyricsProvider::SongTitleMatches(u"Home (Part 1)"_s, u"Home (Part 2)"_s));
  EXPECT_FALSE(GeniusLyricsProvider::SongTitleMatches(u"???"_s, u"Home"_s));
  EXPECT_FALSE(GeniusLyricsProvider::SongTitleMatches(u"Home"_s, u"???"_s));
  EXPECT_FALSE(GeniusLyricsProvider::SongTitleMatches(u"Home"_s, u"(Sweet) Home Alabama"_s));
  // Another part is a different song, also when the part is after a hyphen.
  EXPECT_FALSE(GeniusLyricsProvider::SongTitleMatches(u"Home - Part 1"_s, u"Home (Part 2)"_s));
  EXPECT_FALSE(GeniusLyricsProvider::SongTitleMatches(u"Home - Pt. I"_s, u"Home (Pt. II)"_s));
  EXPECT_FALSE(GeniusLyricsProvider::SongTitleMatches(u"Home - Part One"_s, u"Home (Part Two)"_s));
  EXPECT_FALSE(GeniusLyricsProvider::SongTitleMatches(u"Home - Part 1 - Live"_s, u"Home (Part 2)"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Home - Part 1"_s, u"Home (Part 1)"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Home - Pt. 2"_s, u"Home (Part II)"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Home - Part Two"_s, u"Home, Pt. 2"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Home - Part 2 - Remastered"_s, u"Home, Pt. 2 (Live)"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Home - Part 1"_s, u"Home"_s));
  EXPECT_TRUE(GeniusLyricsProvider::SongTitleMatches(u"Home"_s, u"Home (Live, Part 2)"_s));
  EXPECT_FALSE(GeniusLyricsProvider::SongTitleMatches(u"(Going) Home"_s, u"(Coming) Home"_s));
  EXPECT_FALSE(GeniusLyricsProvider::SongTitleMatches(u"Live"_s, u"(Home) (Live)"_s));

}

TEST(GeniusLyricsProviderTest, ArtistMatches) {

  EXPECT_TRUE(GeniusLyricsProvider::ArtistMatches(u"Queen"_s, u"Queen"_s));
  EXPECT_TRUE(GeniusLyricsProvider::ArtistMatches(u"Björk"_s, u"bjork"_s));
  EXPECT_TRUE(GeniusLyricsProvider::ArtistMatches(u"!!!"_s, u"!!!"_s));
  EXPECT_TRUE(GeniusLyricsProvider::ArtistMatches(u"Beatles"_s, u"The Beatles"_s));
  EXPECT_TRUE(GeniusLyricsProvider::ArtistMatches(u"ACDC"_s, u"AC/DC"_s));
  EXPECT_TRUE(GeniusLyricsProvider::ArtistMatches(u"Simon and Garfunkel"_s, u"Simon & Garfunkel"_s));
  EXPECT_TRUE(GeniusLyricsProvider::ArtistMatches(u"Queen"_s, u"Queen & David Bowie"_s));
  EXPECT_TRUE(GeniusLyricsProvider::ArtistMatches(u"Artist feat. Someone"_s, u"Artist"_s));
  EXPECT_TRUE(GeniusLyricsProvider::ArtistMatches(u"Artist (feat. Someone)"_s, u"Artist"_s));
  EXPECT_TRUE(GeniusLyricsProvider::ArtistMatches(u"Hikaru Utada"_s, u"宇多田ヒカル (Hikaru Utada)"_s));
  // Several artists in both.
  EXPECT_TRUE(GeniusLyricsProvider::ArtistMatches(u"Simon & Garfunkel"_s, u"Simon and Garfunkel feat. Someone"_s));

  EXPECT_FALSE(GeniusLyricsProvider::ArtistMatches(u"Yes"_s, u"Yesterday People"_s));
  EXPECT_FALSE(GeniusLyricsProvider::ArtistMatches(u"Queen"_s, u"Queen Latifah"_s));
  EXPECT_FALSE(GeniusLyricsProvider::ArtistMatches(u"!!!"_s, u"Queen"_s));
  EXPECT_FALSE(GeniusLyricsProvider::ArtistMatches(u"Queen"_s, u"!!!"_s));

}

}  // namespace
