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
#include <memory>
#include <functional>

#include "gtest_include.h"

#include <QObject>
#include <QList>
#include <QPointer>
#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QUrlQuery>
#include <QTimer>
#include <QSignalSpy>
#include <QTest>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QNetworkRequest>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "core/taskmanager.h"
#include "core/memorydatabase.h"
#include "core/urlhandlers.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "streaming/streamingservice.h"

#ifdef HAVE_TIDAL
#  include "constants/tidalsettings.h"
#  include "tidal/tidalservice.h"
#  include "tidal/tidalurlhandler.h"
#  include "tidal/tidalrequest.h"
#endif

#ifdef HAVE_QOBUZ
#  include "constants/qobuzsettings.h"
#  include "qobuz/qobuzservice.h"
#  include "qobuz/qobuzurlhandler.h"
#  include "qobuz/qobuzrequest.h"
#  include "covermanager/qobuzcoverprovider.h"
#  include "streaming/streamingservices.h"
#endif

#ifdef HAVE_SPOTIFY
#  include "constants/spotifysettings.h"
#  include "spotify/spotifyservice.h"
#endif

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

// A finished reply with the given data, finished() is emitted from the event loop like for a real reply.
class FakeNetworkReply : public QNetworkReply {
 public:
  explicit FakeNetworkReply(const QNetworkRequest &network_request, const QByteArray &data, QObject *parent = nullptr) : QNetworkReply(parent), data_(data), pos_(0) {
    setRequest(network_request);
    setUrl(network_request.url());
    setOperation(QNetworkAccessManager::GetOperation);
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    setFinished(true);
    QTimer::singleShot(0, this, &QNetworkReply::finished);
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

// Answers the favourite songs requests with a total of 5 songs, but only the first page has songs, the next pages are empty, like when the total counts songs which are not available.
class FakeEmptyPageNetworkAccessManager : public NetworkAccessManager {
 public:
  static constexpr int kTotal = 5;
  static constexpr int kFirstPageCount = 2;

  // The path the songs are requested from, and a function which makes the reply for an offset and the songs.
  QString songs_path;
  std::function<QByteArray(const int offset, const QJsonArray &items)> make_reply;
  // The item for a song in the reply.
  QJsonValue song_item;
  // The offsets the songs were requested with.
  QList<int> requested_offsets;

 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {

    Q_UNUSED(op)
    Q_UNUSED(outgoing_data)

    const QUrl url = network_request.url();
    if (!url.path().endsWith(songs_path)) {
      return new FakeNetworkReply(network_request, "{}", this);
    }

    const int offset = QUrlQuery(url).queryItemValue(u"offset"_s).toInt();
    requested_offsets << offset;

    QJsonArray items;
    if (offset == 0) {
      for (int i = 0; i < kFirstPageCount; ++i) items << song_item;
    }

    return new FakeNetworkReply(network_request, make_reply(offset, items), this);

  }
};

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

// Keeps the favourite songs requests open until the test finishes them.
class FakeRefreshNetworkAccessManager : public NetworkAccessManager {
 public:
  QString songs_path;
  QByteArray empty_page;
  QList<QPointer<ControlledNetworkReply>> songs_replies;

 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {

    Q_UNUSED(op)
    Q_UNUSED(outgoing_data)

    if (!network_request.url().path().endsWith(songs_path)) {
      return new FakeNetworkReply(network_request, "{}", this);
    }

    ControlledNetworkReply *reply = new ControlledNetworkReply(network_request, this);
    songs_replies << reply;
    return reply;

  }
};

// Starts a favourite songs refresh, and when its request is sent, aborts it if abort is set, and starts a new refresh.
// The reply of the first refresh is received before the event loop deletes the first request, like when it's received together with pressing abort and refresh.
// Returns the errors of the results reported, the first reply is missing values, so its results have an error with "missing".
template<typename T>
QStringList RefreshAgain(T *service, const FakeRefreshNetworkAccessManager *network, const bool abort) {

  QSignalSpy spy(service, &T::SongsResults);
  service->GetSongs();
  EXPECT_TRUE(QTest::qWaitFor([network]() { return network->songs_replies.count() == 1; }, 5000));
  if (network->songs_replies.count() != 1) return QStringList();

  if (abort) service->ResetSongsRequest();
  service->GetSongs();
  if (network->songs_replies.first()) network->songs_replies.first()->Finish(R"({"unexpected": true})");

  // The new refresh sends its request and gets an empty page.
  if (QTest::qWaitFor([network]() { return network->songs_replies.count() == 2; }, 3000)) {
    if (network->songs_replies.last()) network->songs_replies.last()->Finish(network->empty_page);
  }
  spy.wait(3000);
  // Results reported after the first are also received.
  QTest::qWait(300);

  QStringList errors;
  for (const QList<QVariant> &arguments : std::as_const(spy)) {
    errors << arguments.value(1).toString();
  }
  return errors;

}

// Searches with a service which is not logged in, the search fails when the search delay timer started it, returns whether it finished.
// The removed service can be kept by its songs in the playlists, so the search is canceled when it's removed.
bool SearchFinished(StreamingService *service, const bool cancel) {

  QSignalSpy spy(service, &StreamingService::SearchResults);
  service->Search(u"text"_s, StreamingService::SearchType::Songs);
  if (cancel) service->CancelSearch();
  return spy.wait(1000);

}

#ifdef HAVE_TIDAL

void SetFakeTidalSession() {

  Settings s;
  s.remove(QLatin1String(TidalSettings::kSettingsGroup));
  s.beginGroup(QLatin1String(TidalSettings::kSettingsGroup));
  s.setValue(QLatin1String(TidalSettings::kUseCustomClientId), true);
  s.setValue(QLatin1String(TidalSettings::kClientId), u"client_id"_s);
  s.setValue(u"token_type"_s, u"Bearer"_s);
  s.setValue(u"access_token"_s, u"token"_s);
  s.setValue(u"user_id"_s, 1);
  s.endGroup();

}

// Regression test: an empty page didn't move the offset, so the same page was requested again, forever when the total counts songs which are not returned.
TEST(StreamingRequestTest, TidalEmptyPageIsNotRequestedAgain) {

  SetFakeTidalSession();

  SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
  SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(task_manager);
  SharedPtr<FakeEmptyPageNetworkAccessManager> network = make_shared<FakeEmptyPageNetworkAccessManager>();
  network->songs_path = u"/favorites/tracks"_s;
  network->song_item = QJsonObject{ { u"item"_s, QJsonObject() } };
  network->make_reply = [](const int offset, const QJsonArray &items) {
    QJsonObject object;
    object["limit"_L1] = 100;
    object["offset"_L1] = offset;
    object["totalNumberOfItems"_L1] = FakeEmptyPageNetworkAccessManager::kTotal;
    object["items"_L1] = items;
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
  };

  TidalService service(task_manager, database, network, make_shared<UrlHandlers>(), nullptr);
  ASSERT_TRUE(service.authenticated());
  TidalUrlHandler url_handler(task_manager, &service);

  TidalRequest request(&service, &url_handler, network, TidalRequest::Type::FavouriteSongs, nullptr);
  QSignalSpy spy(&request, &TidalRequest::Results);
  request.Process();

  EXPECT_TRUE(spy.wait(5000));
  EXPECT_EQ(QList<int>() << 0 << FakeEmptyPageNetworkAccessManager::kFirstPageCount, network->requested_offsets);

}

// The songs are marked as explicit when the track is, also when the album isn't.
TEST(StreamingRequestTest, TidalExplicitSongs) {

  SetFakeTidalSession();

  SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
  SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(task_manager);
  SharedPtr<FakeEmptyPageNetworkAccessManager> network = make_shared<FakeEmptyPageNetworkAccessManager>();
  network->songs_path = u"/favorites/tracks"_s;
  network->make_reply = [](const int offset, const QJsonArray &items) {
    Q_UNUSED(items)
    QJsonArray tracks;
    for (int i = 1; i <= 2; ++i) {
      const QJsonObject artist{ { u"id"_s, 1 }, { u"name"_s, u"Artist"_s } };
      const QJsonObject track{ { u"id"_s, i }, { u"title"_s, u"Title"_s }, { u"artist"_s, artist }, { u"artists"_s, QJsonArray() << artist }, { u"album"_s, QJsonObject{ { u"id"_s, 1 }, { u"title"_s, u"Album"_s } } }, { u"allowStreaming"_s, true }, { u"streamReady"_s, true }, { u"audioQuality"_s, u"LOSSLESS"_s }, { u"duration"_s, 1 }, { u"trackNumber"_s, i }, { u"volumeNumber"_s, 1 }, { u"url"_s, QString() }, { u"copyright"_s, QString() }, { u"explicit"_s, i == 2 } };
      tracks << QJsonObject{ { u"item"_s, track } };
    }
    return QJsonDocument(QJsonObject{ { u"limit"_s, 100 }, { u"offset"_s, offset }, { u"totalNumberOfItems"_s, 2 }, { u"items"_s, tracks } }).toJson(QJsonDocument::Compact);
  };

  TidalService service(task_manager, database, network, make_shared<UrlHandlers>(), nullptr);
  ASSERT_TRUE(service.authenticated());
  TidalUrlHandler url_handler(task_manager, &service);

  TidalRequest request(&service, &url_handler, network, TidalRequest::Type::FavouriteSongs, nullptr);
  QSignalSpy spy(&request, &TidalRequest::Results);
  request.Process();
  ASSERT_TRUE(spy.wait(5000));

  const SongMap songs = spy.first().value(1).value<SongMap>();
  ASSERT_EQ(2, songs.count());
  EXPECT_FALSE(songs.value(u"1"_s).is_explicit());
  EXPECT_TRUE(songs.value(u"2"_s).is_explicit());

}

// Regression test: the aborted refresh was deleted later, but not disconnected, so its results were reported when its reply was received, and the new refresh was reset.
TEST(StreamingRequestTest, TidalAbortedRefreshIsNotReported) {

  SetFakeTidalSession();

  SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
  SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(task_manager);
  SharedPtr<FakeRefreshNetworkAccessManager> network = make_shared<FakeRefreshNetworkAccessManager>();
  network->songs_path = u"/favorites/tracks"_s;
  network->empty_page = R"({"limit": 100, "offset": 0, "totalNumberOfItems": 0, "items": []})";

  TidalService service(task_manager, database, network, make_shared<UrlHandlers>(), nullptr);
  ASSERT_TRUE(service.authenticated());

  const QStringList errors = RefreshAgain(&service, &*network, true);
  ASSERT_EQ(1, errors.count()) << errors.join(u", "_s).toStdString();
  EXPECT_FALSE(errors.first().contains(u"missing"_s)) << errors.first().toStdString();

}

// Regression test: canceling a search did nothing, so the search was started by the search delay timer, also after the service was removed.
TEST(StreamingRequestTest, TidalSearchIsCanceled) {

  Settings s;
  s.remove(QLatin1String(TidalSettings::kSettingsGroup));
  s.beginGroup(QLatin1String(TidalSettings::kSettingsGroup));
  s.setValue(QLatin1String(TidalSettings::kSearchDelay), 10);
  s.endGroup();

  TidalService service(make_shared<TaskManager>(), make_shared<MemoryDatabase>(nullptr), make_shared<NetworkAccessManager>(), make_shared<UrlHandlers>(), nullptr);
  EXPECT_TRUE(SearchFinished(&service, false));
  EXPECT_FALSE(SearchFinished(&service, true));

}

// Searches with Tidal and receives the reply of the search request after it was sent, the search is canceled before the reply is received if cancel is set, returns whether the search finished.
bool TidalSearchRequestFinished(const bool cancel) {

  SetFakeTidalSession();
  Settings s;
  s.beginGroup(QLatin1String(TidalSettings::kSettingsGroup));
  s.setValue(QLatin1String(TidalSettings::kSearchDelay), 10);
  // Only the songs are searched, without their albums.
  s.setValue(QLatin1String(TidalSettings::kFetchAlbums), false);
  s.endGroup();

  SharedPtr<FakeRefreshNetworkAccessManager> network = make_shared<FakeRefreshNetworkAccessManager>();
  network->songs_path = u"/search/tracks"_s;
  network->empty_page = R"({"limit": 100, "offset": 0, "totalNumberOfItems": 0, "items": []})";
  TidalService service(make_shared<TaskManager>(), make_shared<MemoryDatabase>(nullptr), network, make_shared<UrlHandlers>(), nullptr);
  EXPECT_TRUE(service.authenticated());

  QSignalSpy spy(&service, &StreamingService::SearchResults);
  service.Search(u"text"_s, StreamingService::SearchType::Songs);
  EXPECT_TRUE(QTest::qWaitFor([&network]() { return network->songs_replies.count() == 1; }, 5000));
  if (network->songs_replies.count() != 1) return false;

  if (cancel) service.CancelSearch();
  // The reply is received before the event loop deletes the canceled request.
  if (network->songs_replies.first()) network->songs_replies.first()->Finish(network->empty_page);

  // The results can be reported while the reply is finished.
  return !spy.isEmpty() || spy.wait(1000);

}

// Regression test: a search request which was sent was not stopped when the search was canceled, so its results were reported after the service was removed.
TEST(StreamingRequestTest, TidalSentSearchRequestIsCanceled) {

  EXPECT_TRUE(TidalSearchRequestFinished(false));
  EXPECT_FALSE(TidalSearchRequestFinished(true));

}

#endif  // HAVE_TIDAL

#ifdef HAVE_QOBUZ

void SetFakeQobuzSession() {

  Settings s;
  s.remove(QLatin1String(QobuzSettings::kSettingsGroup));
  s.beginGroup(QLatin1String(QobuzSettings::kSettingsGroup));
  s.setValue(QLatin1String(QobuzSettings::kAppId), u"app_id"_s);
  s.setValue(QLatin1String(QobuzSettings::kAppSecret), u"app_secret"_s);
  s.setValue(QLatin1String(QobuzSettings::kUserAuthToken), u"token"_s);
  s.endGroup();

}

// Regression test: an empty page didn't move the offset, so the same page was requested again, forever when the total counts songs which are not returned.
TEST(StreamingRequestTest, QobuzEmptyPageIsNotRequestedAgain) {

  SetFakeQobuzSession();

  SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
  SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(task_manager);
  SharedPtr<FakeEmptyPageNetworkAccessManager> network = make_shared<FakeEmptyPageNetworkAccessManager>();
  network->songs_path = u"/favorite/getUserFavorites"_s;
  network->song_item = QJsonObject();
  network->make_reply = [](const int offset, const QJsonArray &items) {
    QJsonObject tracks;
    tracks["limit"_L1] = 100;
    tracks["offset"_L1] = offset;
    tracks["total"_L1] = FakeEmptyPageNetworkAccessManager::kTotal;
    tracks["items"_L1] = items;
    QJsonObject object;
    object["tracks"_L1] = tracks;
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
  };

  QobuzService service(task_manager, database, network, make_shared<UrlHandlers>(), nullptr);
  ASSERT_TRUE(service.authenticated());
  QobuzUrlHandler url_handler(task_manager, &service);

  QobuzRequest request(&service, &url_handler, network, QobuzRequest::Type::FavouriteSongs, nullptr);
  QSignalSpy spy(&request, &QobuzRequest::Results);
  request.Process();

  EXPECT_TRUE(spy.wait(5000));
  EXPECT_EQ(QList<int>() << 0 << FakeEmptyPageNetworkAccessManager::kFirstPageCount, network->requested_offsets);

}

// Regression test: the aborted refresh was not disconnected when a new refresh replaced it, so its results were reported when its reply was received, and the new refresh was reset.
TEST(StreamingRequestTest, QobuzAbortedRefreshIsNotReported) {

  SetFakeQobuzSession();

  SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
  SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(task_manager);
  SharedPtr<FakeRefreshNetworkAccessManager> network = make_shared<FakeRefreshNetworkAccessManager>();
  network->songs_path = u"/favorite/getUserFavorites"_s;
  network->empty_page = R"({"tracks": {"limit": 100, "offset": 0, "total": 0, "items": []}})";

  QobuzService service(task_manager, database, network, make_shared<UrlHandlers>(), nullptr);
  ASSERT_TRUE(service.authenticated());

  // Starting a new refresh while the first is running replaces it, without aborting it first.
  const QStringList errors = RefreshAgain(&service, &*network, false);
  ASSERT_EQ(1, errors.count()) << errors.join(u", "_s).toStdString();
  EXPECT_FALSE(errors.first().contains(u"missing"_s)) << errors.first().toStdString();

}

// Answers every request with HTTP 401, like when the token was rejected.
class FakeUnauthorizedNetworkAccessManager : public NetworkAccessManager {
 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {
    Q_UNUSED(op)
    Q_UNUSED(outgoing_data)
    return new FakeUnauthorizedNetworkReply(network_request, this);
  }

 private:
  class FakeUnauthorizedNetworkReply : public FakeNetworkReply {
   public:
    explicit FakeUnauthorizedNetworkReply(const QNetworkRequest &network_request, QObject *parent = nullptr) : FakeNetworkReply(network_request, QByteArray(), parent) {
      setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 401);
      setError(QNetworkReply::AuthenticationRequiredError, u"Unauthorized"_s);
    }
  };
};

// Searches for a cover with Qobuz, which rejects the token, the function is called before the reply is received.
bool QobuzCoverSearchRejected(const std::function<void(QobuzService *service)> &before_reply) {

  SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
  SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(task_manager);
  SharedPtr<FakeUnauthorizedNetworkAccessManager> network = make_shared<FakeUnauthorizedNetworkAccessManager>();
  SharedPtr<StreamingServices> streaming_services = make_shared<StreamingServices>();
  SharedPtr<QobuzService> service = make_shared<QobuzService>(task_manager, database, network, make_shared<UrlHandlers>(), nullptr);
  streaming_services->AddService(service);
  EXPECT_TRUE(service->authenticated());

  QobuzCoverProvider provider(streaming_services, network);
  QSignalSpy spy(&provider, &CoverProvider::SearchFinished);
  EXPECT_TRUE(provider.StartSearch(u"Artist"_s, u"Album"_s, QString(), 1));
  before_reply(&*service);
  EXPECT_TRUE(spy.wait(5000));

  return service->authenticated();

}

TEST(StreamingRequestTest, QobuzCoverProviderClearsRejectedSession) {

  SetFakeQobuzSession();

  EXPECT_FALSE(QobuzCoverSearchRejected([](QobuzService *service) { Q_UNUSED(service) }));

}

// Regression test: a rejected token cleared the session, also when the user logged in again with another token while the request was running.
TEST(StreamingRequestTest, QobuzCoverProviderKeepsSessionOfNewToken) {

  SetFakeQobuzSession();

  EXPECT_TRUE(QobuzCoverSearchRejected([](QobuzService *service) {
    Settings s;
    s.beginGroup(QLatin1String(QobuzSettings::kSettingsGroup));
    s.setValue(QLatin1String(QobuzSettings::kUserAuthToken), u"new_token"_s);
    s.endGroup();
    service->ReloadSettings();
  }));

}

// Regression test: a request of a removed service which was rejected after the service exited cleared the session in the settings, which the service which replaces it uses.
TEST(StreamingRequestTest, QobuzExitedServiceKeepsSessionInSettings) {

  SetFakeQobuzSession();

  EXPECT_FALSE(QobuzCoverSearchRejected([](QobuzService *service) { service->Exit(); }));

  Settings s;
  s.beginGroup(QLatin1String(QobuzSettings::kSettingsGroup));
  EXPECT_EQ(u"token"_s, s.value(QLatin1String(QobuzSettings::kUserAuthToken)).toString());
  s.endGroup();

}

TEST(StreamingRequestTest, QobuzSearchIsCanceled) {

  Settings s;
  s.remove(QLatin1String(QobuzSettings::kSettingsGroup));
  s.beginGroup(QLatin1String(QobuzSettings::kSettingsGroup));
  s.setValue(QLatin1String(QobuzSettings::kSearchDelay), 10);
  s.endGroup();

  QobuzService service(make_shared<TaskManager>(), make_shared<MemoryDatabase>(nullptr), make_shared<NetworkAccessManager>(), make_shared<UrlHandlers>(), nullptr);
  EXPECT_TRUE(SearchFinished(&service, false));
  EXPECT_FALSE(SearchFinished(&service, true));

}

#endif  // HAVE_QOBUZ

#ifdef HAVE_SPOTIFY

// The session is cleared without client credentials, so custom credentials are set, then the test doesn't depend on the credentials compiled in.
void SetFakeSpotifySession() {

  Settings s;
  s.remove(QLatin1String(SpotifySettings::kSettingsGroup));
  s.beginGroup(QLatin1String(SpotifySettings::kSettingsGroup));
  s.setValue(QLatin1String(SpotifySettings::kUseCustomApiCredentials), true);
  s.setValue(QLatin1String(SpotifySettings::kClientId), u"client_id"_s);
  s.setValue(QLatin1String(SpotifySettings::kClientSecret), u"client_secret"_s);
  s.setValue(u"token_type"_s, u"Bearer"_s);
  s.setValue(u"access_token"_s, u"token"_s);
  s.endGroup();

}

// Regression test: the aborted refresh was deleted later, but not disconnected, so its results were reported when its reply was received, and the new refresh was reset.
TEST(StreamingRequestTest, SpotifyAbortedRefreshIsNotReported) {

  SetFakeSpotifySession();

  SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
  SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(task_manager);
  SharedPtr<FakeRefreshNetworkAccessManager> network = make_shared<FakeRefreshNetworkAccessManager>();
  network->songs_path = u"/me/tracks"_s;
  network->empty_page = R"({"limit": 50, "offset": 0, "total": 0, "items": []})";

  SpotifyService service(task_manager, database, network, nullptr);
  ASSERT_TRUE(service.authenticated());

  const QStringList errors = RefreshAgain(&service, &*network, true);
  ASSERT_EQ(1, errors.count()) << errors.join(u", "_s).toStdString();
  EXPECT_FALSE(errors.first().contains(u"missing"_s)) << errors.first().toStdString();

}

// Regression test: the service is created again when Spotify is enabled again, and the session of the previous client credentials was kept when the credentials were changed while it was disabled.
TEST(StreamingRequestTest, SpotifySessionIsClearedWhenCredentialsChangedWhileServiceWasNotRunning) {

  SetFakeSpotifySession();

  SharedPtr<TaskManager> task_manager = make_shared<TaskManager>();
  SharedPtr<MemoryDatabase> database = make_shared<MemoryDatabase>(task_manager);
  SharedPtr<NetworkAccessManager> network = make_shared<NetworkAccessManager>();

  {
    SpotifyService service(task_manager, database, network, nullptr);
    ASSERT_TRUE(service.authenticated());
  }

  // The session is kept by a new service with the same credentials.
  {
    SpotifyService service(task_manager, database, network, nullptr);
    EXPECT_TRUE(service.authenticated());
  }

  Settings s;
  s.beginGroup(QLatin1String(SpotifySettings::kSettingsGroup));
  s.setValue(QLatin1String(SpotifySettings::kClientId), u"other_client_id"_s);
  s.endGroup();

  {
    SpotifyService service(task_manager, database, network, nullptr);
    EXPECT_FALSE(service.authenticated());
  }

}

// Regression test: a session from before the hash of the API credentials was saved was kept when the credentials were changed while Spotify was disabled.
TEST(StreamingRequestTest, SpotifySessionWithoutCredentialsHashIsClearedWhenCredentialsChanged) {

  // The session has no hash of the API credentials, like after upgrading.
  SetFakeSpotifySession();

  // The settings page saves the hash before it saves the new credentials.
  SpotifyService::SaveSessionApiCredentialsHash();
  Settings s;
  s.beginGroup(QLatin1String(SpotifySettings::kSettingsGroup));
  s.setValue(QLatin1String(SpotifySettings::kClientId), u"other_client_id"_s);
  s.endGroup();

  SpotifyService service(make_shared<TaskManager>(), make_shared<MemoryDatabase>(nullptr), make_shared<NetworkAccessManager>(), nullptr);
  EXPECT_FALSE(service.authenticated());

}

// Regression test: the engine kept the access token of a session which was cleared when the API credentials were changed, since it reads the access token from the settings before the service reloads them.
TEST(StreamingRequestTest, SpotifyAccessTokenIsUpdatedWhenSessionIsCleared) {

  SetFakeSpotifySession();

  SpotifyService service(make_shared<TaskManager>(), make_shared<MemoryDatabase>(nullptr), make_shared<NetworkAccessManager>(), nullptr);
  ASSERT_TRUE(service.authenticated());

  Settings s;
  s.beginGroup(QLatin1String(SpotifySettings::kSettingsGroup));
  s.setValue(QLatin1String(SpotifySettings::kClientId), u"other_client_id"_s);
  s.endGroup();

  QSignalSpy spy(&service, &SpotifyService::UpdateSpotifyAccessToken);
  service.ReloadSettings();

  ASSERT_EQ(1, spy.count());
  EXPECT_TRUE(spy.first().value(0).toString().isEmpty());

}

TEST(StreamingRequestTest, SpotifySearchIsCanceled) {

  Settings s;
  s.remove(QLatin1String(SpotifySettings::kSettingsGroup));
  s.beginGroup(QLatin1String(SpotifySettings::kSettingsGroup));
  // The shortest search delay of Spotify.
  s.setValue(QLatin1String(SpotifySettings::kSearchDelay), 500);
  s.endGroup();

  SpotifyService service(make_shared<TaskManager>(), make_shared<MemoryDatabase>(nullptr), make_shared<NetworkAccessManager>(), nullptr);
  EXPECT_TRUE(SearchFinished(&service, false));
  EXPECT_FALSE(SearchFinished(&service, true));

}

#endif  // HAVE_SPOTIFY

}  // namespace
