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

#include "gtest_include.h"

#include <algorithm>

#include <QCoreApplication>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QMetaObject>
#include <QVariant>
#include <QSignalSpy>
#include <QByteArray>
#include <QElapsedTimer>
#include <QTimer>
#include <QTest>
#include <QTextDocument>
#include <QPointer>
#include <QNetworkRequest>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "core/song.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "core/urlhandlers.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "collection/collectionbackend.h"
#include "covermanager/albumcoverloader.h"
#include "constants/plexsettings.h"
#include "plex/plexservice.h"
#include "plex/plexbaserequest.h"
#include "redirectingserver.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {

// A reply with the data, which is finished when the event loop runs, or a pending reply, which is only finished when it's aborted.
class FakeNetworkReply : public QNetworkReply {
 public:
  explicit FakeNetworkReply(const QNetworkRequest &network_request, const QByteArray &data, const bool pending = false, QObject *parent = nullptr) : QNetworkReply(parent), data_(data) {
    setRequest(network_request);
    setUrl(network_request.url());
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    if (pending) return;
    QTimer::singleShot(0, this, &FakeNetworkReply::Finish);
  }

  // Finishes the reply with the data, also a pending reply.
  void Finish() {

    if (isFinished()) return;
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
    setFinished(true);
    Q_EMIT readyRead();
    Q_EMIT finished();

  }

  void abort() override {

    if (isFinished()) return;
    setError(QNetworkReply::OperationCanceledError, u"Operation canceled"_s);
    setFinished(true);
    Q_EMIT errorOccurred(QNetworkReply::OperationCanceledError);
    Q_EMIT finished();

  }
  qint64 bytesAvailable() const override { return data_.size() + QNetworkReply::bytesAvailable(); }

 protected:
  qint64 readData(char *data, const qint64 maxlen) override {
    const qint64 size = std::min(maxlen, static_cast<qint64>(data_.size()));
    memcpy(data, data_.constData(), static_cast<size_t>(size));
    data_.remove(0, static_cast<int>(size));
    return size;
  }

 private:
  QByteArray data_;
};

// Plex.tv returns one server, which is reachable, the reply of its connection test can be delayed until it's finished by the test.
// The other requests, like the requests for the songs, are pending until they're aborted, so they don't finish while the test runs.
class FakeNetworkAccessManager : public NetworkAccessManager {
 public:
  bool delay_identity = false;
  QPointer<FakeNetworkReply> identity_reply;

 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {
    Q_UNUSED(op)
    Q_UNUSED(outgoing_data)
    if (network_request.url().host() == "plex.tv"_L1) {
      return new FakeNetworkReply(network_request, R"([{"name":"Server 2","provides":"server","owned":true,"clientIdentifier":"server2","connections":[{"uri":"https://server2.example.com:32400","protocol":"https","local":false,"relay":false}]}])", false, this);
    }
    if (network_request.url().path().endsWith("/identity"_L1)) {
      FakeNetworkReply *reply = new FakeNetworkReply(network_request, R"({"MediaContainer":{"machineIdentifier":"server2"}})", delay_identity, this);
      if (delay_identity) identity_reply = reply;
      return reply;
    }
    return new FakeNetworkReply(network_request, QByteArray(), true, this);
  }
};

// Sends the requests to plex.tv to the server instead, or replies with the servers when they are set, the other requests are sent unchanged.
class PlexTvNetworkAccessManager : public NetworkAccessManager {
 public:
  QUrl plex_tv_url;
  QByteArray servers;

 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {
    if (network_request.url().host() != "plex.tv"_L1) return NetworkAccessManager::createRequest(op, network_request, outgoing_data);
    if (!servers.isEmpty()) return new FakeNetworkReply(network_request, servers, false, this);
    QNetworkRequest new_network_request(network_request);
    new_network_request.setUrl(plex_tv_url);
    return NetworkAccessManager::createRequest(op, new_network_request, outgoing_data);
  }
};

class TestPlexRequest : public PlexBaseRequest {
 public:
  explicit TestPlexRequest(PlexService *service, const SharedPtr<NetworkAccessManager> network) : PlexBaseRequest(service, network) {}

  using PlexBaseRequest::CreateGetRequest;
  using PlexBaseRequest::CreateImageRequest;
  using PlexBaseRequest::ParseJsonObject;

 protected:
  void Error(const QString &error, const QVariant &debug) override {
    Q_UNUSED(error)
    Q_UNUSED(debug)
  }
};

class PlexServiceTest : public ::testing::Test {
 protected:
  void SetUp() override {

    Settings s;
    s.remove(QLatin1String(PlexSettings::kSettingsGroup));
    database_ = make_shared<MemoryDatabase>(nullptr);

  }

  void TearDown() override {

    Settings s;
    s.remove(QLatin1String(PlexSettings::kSettingsGroup));

  }

  static void SetServer(const QString &server_machine_identifier, const QUrl &server_url) {

    Settings s;
    s.beginGroup(QLatin1String(PlexSettings::kSettingsGroup));
    s.setValue(QLatin1String(PlexSettings::kServerMachineIdentifier), server_machine_identifier);
    s.setValue(QLatin1String(PlexSettings::kServerUrl), server_url);
    // A server token, so the HTTPS URL is used like it is.
    s.setValue(QLatin1String(PlexSettings::kServerToken), QByteArray("server-token").toBase64());
    s.setValue(QLatin1String(PlexSettings::kToken), QByteArray("token").toBase64());
    s.endGroup();

  }

  // Saves the songs and sync state like after songs were received from the server.
  static void SetSongsState(const QString &songs_server) {

    Settings s;
    s.beginGroup(QLatin1String(PlexSettings::kSettingsGroup));
    s.setValue(QLatin1String(PlexSettings::kLastUpdate), 1000);
    s.setValue(QLatin1String(PlexSettings::kLastFullSync), 2000);
    s.setValue(QLatin1String(PlexSettings::kRejectedSongIds), QStringList() << u"5"_s);
    if (!songs_server.isEmpty()) {
      s.setValue(QLatin1String(PlexSettings::kSongsServer), songs_server);
    }
    s.endGroup();

  }

  static void RemoveSetting(const char *key) {

    Settings s;
    s.beginGroup(QLatin1String(PlexSettings::kSettingsGroup));
    s.remove(QLatin1String(key));
    s.endGroup();

  }

  static QVariant Setting(const char *key) {

    Settings s;
    s.beginGroup(QLatin1String(PlexSettings::kSettingsGroup));
    const QVariant value = s.value(QLatin1String(key));
    s.endGroup();
    return value;

  }

  SharedPtr<PlexService> CreateService(const SharedPtr<NetworkAccessManager> &network = make_shared<NetworkAccessManager>()) {

    SharedPtr<PlexService> service = make_shared<PlexService>(make_shared<TaskManager>(), database_, network, make_shared<UrlHandlers>(), make_shared<AlbumCoverLoader>(nullptr));
    QCoreApplication::processEvents();
    return service;

  }

  static void AddSong(const SharedPtr<PlexService> &service) {

    Song song(Song::Source::Plex);
    song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
    song.set_song_id(u"1"_s);
    song.set_url(QUrl(u"plex:/library/parts/1/file.flac"_s));
    song.set_directory_id(0);
    song.set_valid(true);
    service->songs_collection_backend()->AddOrUpdateSongs(SongList() << song);
    ASSERT_EQ(1, service->songs_collection_backend()->GetAllSongs().count());

  }

  // Receives the songs for the songs request, like when the request finished, the songs are also saved in the collection.
  static void ReceiveSongs(const SharedPtr<PlexService> &service, const QString &error) {

    Song song(Song::Source::Plex);
    song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
    song.set_song_id(u"1"_s);
    SongMap songs;
    songs.insert(song.song_id(), song);
    ASSERT_TRUE(QMetaObject::invokeMethod(&*service, "SongsResultsReceived", Q_ARG(SongMap, songs), Q_ARG(QString, error)));
    AddSong(service);

  }

  SharedPtr<MemoryDatabase> database_;
};

}  // namespace

// Regression test: the songs and the sync state of the previous server were kept when another server was selected, so the paths of the songs were played from the new server, and an incremental sync kept them.
TEST_F(PlexServiceTest, SongsAreDeletedWhenServerChanges) {

  SetServer(u"server1"_s, QUrl(u"https://server1.example.com:32400"_s));
  SetSongsState(u"server1"_s);
  SharedPtr<PlexService> service = CreateService();
  AddSong(service);
  if (HasFatalFailure()) return;

  SetServer(u"server2"_s, QUrl(u"https://server2.example.com:32400"_s));
  service->ReloadSettings();
  QCoreApplication::processEvents();

  EXPECT_TRUE(service->songs_collection_backend()->GetAllSongs().isEmpty());
  EXPECT_FALSE(Setting(PlexSettings::kLastUpdate).isValid());
  EXPECT_FALSE(Setting(PlexSettings::kLastFullSync).isValid());
  EXPECT_FALSE(Setting(PlexSettings::kRejectedSongIds).isValid());
  EXPECT_FALSE(Setting(PlexSettings::kSongsServer).isValid());

}

// The server can also be changed while Plex is disabled, then the songs are deleted when the service is created.
TEST_F(PlexServiceTest, SongsAreDeletedWhenServerChangedBeforeStart) {

  SetServer(u"server1"_s, QUrl(u"https://server1.example.com:32400"_s));
  SetSongsState(u"server1"_s);
  {
    SharedPtr<PlexService> service = CreateService();
    AddSong(service);
    if (HasFatalFailure()) return;
  }

  SetServer(u"server2"_s, QUrl(u"https://server2.example.com:32400"_s));
  SharedPtr<PlexService> service = CreateService();

  EXPECT_TRUE(service->songs_collection_backend()->GetAllSongs().isEmpty());
  EXPECT_FALSE(Setting(PlexSettings::kLastUpdate).isValid());

}

// A server added manually has no machine identifier, its URL is used.
TEST_F(PlexServiceTest, SongsAreDeletedWhenManualServerUrlChanges) {

  SetServer(QString(), QUrl(u"https://server1.example.com:32400/"_s));
  SetSongsState(PlexService::ServerId(QString(), QUrl(u"https://server1.example.com:32400"_s)));
  SharedPtr<PlexService> service = CreateService();
  AddSong(service);
  if (HasFatalFailure()) return;

  // The same URL with a trailing slash is the same server.
  service->ReloadSettings();
  QCoreApplication::processEvents();
  EXPECT_EQ(1, service->songs_collection_backend()->GetAllSongs().count());

  SetServer(QString(), QUrl(u"https://server2.example.com:32400"_s));
  service->ReloadSettings();
  QCoreApplication::processEvents();
  EXPECT_TRUE(service->songs_collection_backend()->GetAllSongs().isEmpty());

}

TEST(PlexServiceServerIdTest, ServerId) {

  EXPECT_EQ(u"server1"_s, PlexService::ServerId(u"server1"_s, QUrl(u"https://server1.example.com:32400"_s)));
  EXPECT_EQ(u"https://server1.example.com:32400"_s, PlexService::ServerId(QString(), QUrl(u"https://server1.example.com:32400/"_s)));
  EXPECT_EQ(u"https://server1.example.com:32400"_s, PlexService::ServerId(QString(), QUrl(u"https://server1.example.com:32400"_s)));
  EXPECT_EQ(u"https://server1.example.com/plex"_s, PlexService::ServerId(QString(), QUrl(u"https://server1.example.com/plex/"_s)));
  EXPECT_TRUE(PlexService::ServerId(QString(), QUrl()).isEmpty());
  // The query, the fragment and the user info are not part of the server.
  EXPECT_EQ(u"https://server1.example.com:32400"_s, PlexService::ServerId(QString(), QUrl(u"https://server1.example.com:32400/?X-Plex-Token=token"_s)));
  EXPECT_EQ(u"https://server1.example.com/plex"_s, PlexService::ServerId(QString(), QUrl(u"https://user:password@server1.example.com/plex/#fragment"_s)));
  EXPECT_NE(PlexService::ServerId(QString(), QUrl(u"https://server1.example.com:32400"_s)), PlexService::ServerId(QString(), QUrl(u"https://server1.example.com:32401"_s)));

}

// Another connection to the same server keeps the songs.
TEST_F(PlexServiceTest, SongsAreKeptWhenServerUrlOfSameServerChanges) {

  SetServer(u"server1"_s, QUrl(u"https://server1.example.com:32400"_s));
  SetSongsState(u"server1"_s);
  SharedPtr<PlexService> service = CreateService();
  AddSong(service);
  if (HasFatalFailure()) return;

  SetServer(u"server1"_s, QUrl(u"https://192-168-1-2.server1.plex.direct:32400"_s));
  service->ReloadSettings();
  QCoreApplication::processEvents();

  EXPECT_EQ(1, service->songs_collection_backend()->GetAllSongs().count());
  EXPECT_EQ(1000, Setting(PlexSettings::kLastUpdate).toLongLong());
  EXPECT_EQ(u"server1"_s, Setting(PlexSettings::kSongsServer).toString());

}

// Regression test: older versions didn't save the server of the songs, they were kept until a full sync replaced them, but they could be from another server, so they could be played from another server until then.
TEST_F(PlexServiceTest, SongsAreDeletedWhenServerOfSongsIsUnknown) {

  SetServer(u"server1"_s, QUrl(u"https://server1.example.com:32400"_s));
  SetSongsState(QString());
  SharedPtr<PlexService> service = CreateService();
  AddSong(service);
  if (HasFatalFailure()) return;

  service->ReloadSettings();
  QCoreApplication::processEvents();

  EXPECT_TRUE(service->songs_collection_backend()->GetAllSongs().isEmpty());
  EXPECT_FALSE(Setting(PlexSettings::kLastUpdate).isValid());
  EXPECT_FALSE(Setting(PlexSettings::kLastFullSync).isValid());

}

// Songs without the sync state, like songs saved with an error by older versions, are also deleted when their server is not known.
TEST_F(PlexServiceTest, SongsWithoutSyncStateAreDeletedWhenServerOfSongsIsUnknown) {

  SetServer(u"server1"_s, QUrl(u"https://server1.example.com:32400"_s));
  SharedPtr<PlexService> service = CreateService();
  AddSong(service);
  if (HasFatalFailure()) return;

  service->ReloadSettings();
  QCoreApplication::processEvents();

  EXPECT_TRUE(service->songs_collection_backend()->GetAllSongs().isEmpty());

}

// Regression test: the results of a songs request to the previous server were saved after the server changed.
TEST_F(PlexServiceTest, SongsRequestIsStoppedWhenServerChanges) {

  SetServer(u"server1"_s, QUrl(u"https://server1.example.com:32400"_s));
  SetSongsState(u"server1"_s);
  SharedPtr<PlexService> service = CreateService(make_shared<FakeNetworkAccessManager>());
  QSignalSpy songs_results_spy(&*service, &PlexService::SongsResults);

  service->GetSongs();
  ASSERT_TRUE(songs_results_spy.isEmpty());

  SetServer(u"server2"_s, QUrl(u"https://server2.example.com:32400"_s));
  service->ReloadSettings();

  ASSERT_EQ(1, songs_results_spy.count());
  EXPECT_TRUE(songs_results_spy.at(0).at(0).value<SongMap>().isEmpty());
  EXPECT_FALSE(songs_results_spy.at(0).at(1).toString().isEmpty());

}

// Regression test: when the server of the songs was not known, like before the first songs were received, a songs request to the previous server was not stopped when the server changed, so its results were saved for the new server.
TEST_F(PlexServiceTest, SongsRequestIsStoppedWhenServerChangesBeforeFirstSongs) {

  SetServer(u"server1"_s, QUrl(u"https://server1.example.com:32400"_s));
  SharedPtr<PlexService> service = CreateService(make_shared<FakeNetworkAccessManager>());
  QSignalSpy songs_results_spy(&*service, &PlexService::SongsResults);

  service->GetSongs();
  ASSERT_TRUE(songs_results_spy.isEmpty());

  // The same server keeps the request.
  SetServer(u"server1"_s, QUrl(u"https://192-168-1-2.server1.plex.direct:32400"_s));
  service->ReloadSettings();
  EXPECT_TRUE(songs_results_spy.isEmpty());

  SetServer(u"server2"_s, QUrl(u"https://server2.example.com:32400"_s));
  service->ReloadSettings();

  ASSERT_EQ(1, songs_results_spy.count());
  EXPECT_TRUE(songs_results_spy.at(0).at(0).value<SongMap>().isEmpty());
  EXPECT_FALSE(songs_results_spy.at(0).at(1).toString().isEmpty());

}

// Regression test: the query of the URL of a server added manually was part of the server, so removing the access token from it deleted the songs.
TEST_F(PlexServiceTest, SongsAreKeptWhenQueryOfManualServerUrlChanges) {

  SetServer(QString(), QUrl(u"https://server1.example.com:32400/?X-Plex-Token=token"_s));
  SetSongsState(PlexService::ServerId(QString(), QUrl(u"https://server1.example.com:32400/?X-Plex-Token=token"_s)));
  SharedPtr<PlexService> service = CreateService();
  AddSong(service);
  if (HasFatalFailure()) return;

  SetServer(QString(), QUrl(u"https://server1.example.com:32400"_s));
  service->ReloadSettings();
  QCoreApplication::processEvents();

  EXPECT_EQ(1, service->songs_collection_backend()->GetAllSongs().count());
  EXPECT_FALSE(Setting(PlexSettings::kSongsServer).toString().contains(u"token"_s));

}

// The URL of the server entered manually is another server, it's not known which server the URL was when the songs were received, it can have been another server, like a private address in another network.
TEST_F(PlexServiceTest, SongsAreDeletedWhenUrlOfServerIsEnteredManually) {

  SetServer(u"server1"_s, QUrl(u"https://server1.example.com:32400"_s));
  SetSongsState(u"server1"_s);
  SharedPtr<PlexService> service = CreateService(make_shared<FakeNetworkAccessManager>());
  AddSong(service);
  if (HasFatalFailure()) return;
  QSignalSpy songs_results_spy(&*service, &PlexService::SongsResults);
  service->GetSongs();
  ASSERT_TRUE(songs_results_spy.isEmpty());

  // Like the settings page, which removes the machine identifier for a URL entered manually.
  SetServer(QString(), QUrl(u"https://server1.example.com:32400/"_s));
  RemoveSetting(PlexSettings::kServerMachineIdentifier);
  service->ReloadSettings();
  QCoreApplication::processEvents();

  EXPECT_TRUE(service->songs_collection_backend()->GetAllSongs().isEmpty());
  EXPECT_FALSE(Setting(PlexSettings::kLastUpdate).isValid());
  EXPECT_FALSE(Setting(PlexSettings::kSongsServer).isValid());
  // The songs request for the previous server is stopped.
  EXPECT_EQ(1, songs_results_spy.count());

}

// The URL of another server entered manually is another server.
TEST_F(PlexServiceTest, SongsAreDeletedWhenUrlOfOtherServerIsEnteredManually) {

  SetServer(u"server1"_s, QUrl(u"https://server1.example.com:32400"_s));
  SetSongsState(u"server1"_s);
  SharedPtr<PlexService> service = CreateService();
  AddSong(service);
  if (HasFatalFailure()) return;

  SetServer(QString(), QUrl(u"https://server2.example.com:32400"_s));
  RemoveSetting(PlexSettings::kServerMachineIdentifier);
  service->ReloadSettings();
  QCoreApplication::processEvents();

  EXPECT_TRUE(service->songs_collection_backend()->GetAllSongs().isEmpty());
  EXPECT_FALSE(Setting(PlexSettings::kSongsServer).isValid());

}

// Regression test: when the server was cleared in the settings, the songs were kept, and when another server was selected automatically, its connection was saved without deleting the songs of the previous server, so they were saved as the songs of the new server.
TEST_F(PlexServiceTest, SongsAreDeletedWhenOtherServerIsSelectedAutomatically) {

  SetServer(QString(), QUrl());
  SetSongsState(u"server1"_s);
  SharedPtr<PlexService> service = CreateService(make_shared<FakeNetworkAccessManager>());
  AddSong(service);
  if (HasFatalFailure()) return;
  // Without a server, the songs are kept.
  EXPECT_EQ(1000, Setting(PlexSettings::kLastUpdate).toLongLong());

  service->GetServers();
  QElapsedTimer timer;
  timer.start();
  while (Setting(PlexSettings::kServerMachineIdentifier).toString() != "server2"_L1 && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(u"server2"_s, Setting(PlexSettings::kServerMachineIdentifier).toString());
  QCoreApplication::processEvents();

  EXPECT_TRUE(service->songs_collection_backend()->GetAllSongs().isEmpty());
  EXPECT_FALSE(Setting(PlexSettings::kLastUpdate).isValid());
  EXPECT_FALSE(Setting(PlexSettings::kSongsServer).isValid());

}

// Regression test: the songs of a server added manually were kept as the songs of the server found with its URL, but it's not known which server the URL was when the songs were received, it can have been another server, like a private address in another network, so the songs could be played from another server.
TEST_F(PlexServiceTest, SongsAreDeletedWhenManualServerIsFoundWithMachineIdentifier) {

  SetServer(QString(), QUrl(u"https://server2.example.com:32400"_s));
  SetSongsState(PlexService::ServerId(QString(), QUrl(u"https://server2.example.com:32400"_s)));
  SharedPtr<PlexService> service = CreateService(make_shared<FakeNetworkAccessManager>());
  AddSong(service);
  if (HasFatalFailure()) return;

  service->GetServers();
  QElapsedTimer timer;
  timer.start();
  while (Setting(PlexSettings::kServerMachineIdentifier).toString() != "server2"_L1 && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(u"server2"_s, Setting(PlexSettings::kServerMachineIdentifier).toString());
  QCoreApplication::processEvents();

  EXPECT_TRUE(service->songs_collection_backend()->GetAllSongs().isEmpty());
  EXPECT_FALSE(Setting(PlexSettings::kLastUpdate).isValid());
  EXPECT_FALSE(Setting(PlexSettings::kSongsServer).isValid());

}

// Regression test: when a server was added manually while a connection of a server found automatically was tested, the connection was still selected when the test finished, so the server added manually was replaced, and its songs were deleted.
TEST_F(PlexServiceTest, SongsOfManualServerAreKeptWhenConnectionTestFinishesLater) {

  SetServer(QString(), QUrl());
  SharedPtr<FakeNetworkAccessManager> network = make_shared<FakeNetworkAccessManager>();
  network->delay_identity = true;
  SharedPtr<PlexService> service = CreateService(network);

  service->GetServers();
  QElapsedTimer timer;
  timer.start();
  while (!network->identity_reply && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_TRUE(network->identity_reply);

  // A server is added manually, and songs are received from it, before the connection test finishes.
  const QUrl manual_server_url(u"https://server1.example.com:32400"_s);
  SetServer(QString(), manual_server_url);
  RemoveSetting(PlexSettings::kServerMachineIdentifier);
  SetSongsState(PlexService::ServerId(QString(), manual_server_url));
  service->ReloadSettings();
  AddSong(service);
  if (HasFatalFailure()) return;

  if (network->identity_reply) network->identity_reply->Finish();
  QCoreApplication::processEvents();
  QCoreApplication::processEvents();

  EXPECT_EQ(manual_server_url, Setting(PlexSettings::kServerUrl).toUrl());
  EXPECT_FALSE(Setting(PlexSettings::kServerMachineIdentifier).isValid());
  EXPECT_EQ(1, service->songs_collection_backend()->GetAllSongs().count());
  EXPECT_EQ(PlexService::ServerId(QString(), manual_server_url), Setting(PlexSettings::kSongsServer).toString());

}

// The server of the songs is saved when the songs are received, so the songs are kept when the settings are loaded again.
TEST_F(PlexServiceTest, SongsServerIsSavedWhenSongsAreReceived) {

  SetServer(u"server1"_s, QUrl(u"https://server1.example.com:32400"_s));
  SharedPtr<PlexService> service = CreateService(make_shared<FakeNetworkAccessManager>());
  service->GetSongs();
  ReceiveSongs(service, QString());
  if (HasFatalFailure()) return;

  EXPECT_EQ(u"server1"_s, Setting(PlexSettings::kSongsServer).toString());

  SetServer(u"server1"_s, QUrl(u"https://192-168-1-2.server1.plex.direct:32400"_s));
  service->ReloadSettings();
  QCoreApplication::processEvents();

  EXPECT_EQ(1, service->songs_collection_backend()->GetAllSongs().count());
  EXPECT_EQ(u"server1"_s, Setting(PlexSettings::kSongsServer).toString());

}

// The songs received with an error are also saved, so the server of the songs is also saved then.
TEST_F(PlexServiceTest, SongsServerIsSavedWhenSongsAreReceivedWithError) {

  SetServer(u"server1"_s, QUrl(u"https://server1.example.com:32400"_s));
  SharedPtr<PlexService> service = CreateService(make_shared<FakeNetworkAccessManager>());
  service->GetSongs();
  ReceiveSongs(service, u"Error"_s);
  if (HasFatalFailure()) return;

  EXPECT_EQ(u"server1"_s, Setting(PlexSettings::kSongsServer).toString());
  // The sync state is only saved without an error.
  EXPECT_FALSE(Setting(PlexSettings::kLastFullSync).isValid());

  SetServer(u"server1"_s, QUrl(u"https://192-168-1-2.server1.plex.direct:32400"_s));
  service->ReloadSettings();
  QCoreApplication::processEvents();

  EXPECT_EQ(1, service->songs_collection_backend()->GetAllSongs().count());
  EXPECT_EQ(u"server1"_s, Setting(PlexSettings::kSongsServer).toString());

}

// Regression test: the token was sent to other servers when the server redirected to them.
TEST_F(PlexServiceTest, RequestsAreNotRedirectedToOtherServer) {

  RedirectingServer server;
  RedirectingServer other_server;
  ASSERT_TRUE(server.Listen());
  ASSERT_TRUE(other_server.Listen());
  server.set_redirect_url(other_server.Url(u"/target"_s));

  SetServer(QString(), server.Url(QString()));
  const SharedPtr<NetworkAccessManager> network = make_shared<NetworkAccessManager>();
  SharedPtr<PlexService> service = CreateService(network);
  TestPlexRequest request(&*service, network);

  QNetworkReply *reply = request.CreateGetRequest(u"/library/sections"_s, {});
  ASSERT_TRUE(QTest::qWaitFor([reply]() { return reply->isFinished(); }, 5000));
  EXPECT_NE(QNetworkReply::NoError, reply->error());
  EXPECT_TRUE(request.ParseJsonObject(reply).error_message.contains(u"another server 127.0.0.1"_s));

  QNetworkReply *image_reply = request.CreateImageRequest(server.Url(u"/library/metadata/1/thumb/2"_s));
  ASSERT_TRUE(QTest::qWaitFor([image_reply]() { return image_reply->isFinished(); }, 5000));
  EXPECT_NE(QNetworkReply::NoError, image_reply->error());

  QSignalSpy spy_test_failure(&*service, &PlexService::TestFailure);
  service->SendPing();
  ASSERT_TRUE(QTest::qWaitFor([&spy_test_failure]() { return !spy_test_failure.isEmpty(); }, 5000));
  EXPECT_TRUE(spy_test_failure.first().first().toString().contains(u"another server 127.0.0.1"_s));

  ASSERT_EQ(3, server.requests().count());
  for (const QByteArray &server_request : server.requests()) {
    EXPECT_TRUE(server_request.toLower().contains("x-plex-token: server-token"));
  }
  EXPECT_TRUE(other_server.requests().isEmpty());

}

TEST_F(PlexServiceTest, RequestsAreRedirectedToSameServer) {

  RedirectingServer server;
  ASSERT_TRUE(server.Listen());
  server.set_redirect_url(server.Url(u"/target"_s));
  server.set_reply(R"({"MediaContainer":{}})");

  SetServer(QString(), server.Url(QString()));
  SharedPtr<PlexService> service = CreateService();
  QSignalSpy spy_test_success(&*service, &PlexService::TestSuccess);
  service->SendPing();
  ASSERT_TRUE(QTest::qWaitFor([&spy_test_success]() { return !spy_test_success.isEmpty(); }, 5000));

  ASSERT_EQ(2, server.requests().count());
  EXPECT_TRUE(server.requests().value(1).toLower().contains("x-plex-token: server-token"));

}

// Regression test: the token of the account was sent to another server when plex.tv redirected to it.
TEST_F(PlexServiceTest, PlexTvRequestsAreNotRedirectedToOtherServer) {

  RedirectingServer server;
  RedirectingServer other_server;
  ASSERT_TRUE(server.Listen());
  ASSERT_TRUE(other_server.Listen());
  server.set_redirect_url(other_server.Url(u"/target"_s));
  other_server.set_reply("[]");

  SetServer(QString(), QUrl(u"https://server1.example.com:32400"_s));
  const SharedPtr<PlexTvNetworkAccessManager> network = make_shared<PlexTvNetworkAccessManager>();
  network->plex_tv_url = server.Url(u"/redirect"_s);
  SharedPtr<PlexService> service = CreateService(network);

  // The login fails after the redirect, the request for the servers is sent first.
  service->GetServers();
  ASSERT_TRUE(QTest::qWaitFor([&server]() { return server.requests().count() == 1; }, 5000));
  EXPECT_TRUE(server.requests().value(0).toLower().contains("x-plex-token: token"));
  QSignalSpy spy_login_failure(&*service, &PlexService::LoginFailure);
  service->Authenticate();
  ASSERT_TRUE(QTest::qWaitFor([&spy_login_failure]() { return !spy_login_failure.isEmpty(); }, 5000));
  EXPECT_TRUE(spy_login_failure.first().first().toString().contains(u"another server 127.0.0.1"_s));
  EXPECT_TRUE(other_server.requests().isEmpty());

}

// Regression test: the token was sent to another server when the server redirected the connection test to it, and the connection was selected.
TEST_F(PlexServiceTest, ConnectionTestIsNotRedirectedToOtherServer) {

  RedirectingServer server;
  RedirectingServer other_server;
  RedirectingServer second_server;
  ASSERT_TRUE(server.Listen());
  ASSERT_TRUE(other_server.Listen());
  ASSERT_TRUE(second_server.Listen());
  server.set_redirect_url(other_server.Url(u"/target"_s));
  other_server.set_reply(R"({"MediaContainer":{"machineIdentifier":"server1"}})");
  second_server.set_redirect_url(second_server.Url(u"/target"_s));
  second_server.set_reply(R"({"MediaContainer":{"machineIdentifier":"server1"}})");

  SetServer(QString(), QUrl());
  const SharedPtr<PlexTvNetworkAccessManager> network = make_shared<PlexTvNetworkAccessManager>();
  network->servers = R"([{"name":"Server 1","provides":"server","owned":false,"accessToken":"server-token","clientIdentifier":"server1","connections":[{"uri":")" + server.Url(QString()).toEncoded() + R"(","local":false,"relay":false},{"uri":")" + second_server.Url(QString()).toEncoded() + R"(","local":false,"relay":false}]}])";
  SharedPtr<PlexService> service = CreateService(network);
  service->GetServers();
  ASSERT_TRUE(QTest::qWaitFor([&service]() { return !service->server_url().isEmpty(); }, 5000));

  EXPECT_EQ(second_server.Url(QString()), service->server_url());
  ASSERT_EQ(1, server.requests().count());
  EXPECT_TRUE(server.requests().value(0).toLower().contains("x-plex-token: server-token"));
  EXPECT_TRUE(other_server.requests().isEmpty());

}

// Regression test: the error message of the server was shown as HTML when the connection test failed, so parts of it could be missing or shown as links.
TEST_F(PlexServiceTest, ConnectionTestErrorFromServerIsEscaped) {

  RedirectingServer server;
  ASSERT_TRUE(server.Listen());
  server.set_raw_response("HTTP/1.1 404 No <server> here\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");

  SharedPtr<PlexService> service = CreateService();
  QSignalSpy spy_test_failure(&*service, &PlexService::TestFailure);
  service->SendPingWithSettings(server.Url(QString()), u"token"_s, true);
  ASSERT_TRUE(QTest::qWaitFor([&spy_test_failure]() { return !spy_test_failure.isEmpty(); }, 5000));

  QTextDocument document;
  document.setHtml(spy_test_failure.at(0).at(0).toString());
  EXPECT_TRUE(document.toPlainText().contains(u"No <server> here"_s)) << document.toPlainText().toStdString();

}
