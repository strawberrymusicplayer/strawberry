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

#include <QCoreApplication>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QSignalSpy>
#include <QByteArray>
#include <QMap>
#include <QElapsedTimer>
#include <QTimer>
#include <QNetworkRequest>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "core/settings.h"
#include "core/song.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "core/networkaccessmanager.h"
#include "core/urlhandlers.h"
#include "collection/collectionbackend.h"
#include "covermanager/albumcoverloader.h"
#include "constants/plexsettings.h"
#include "plex/plexservice.h"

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
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, 200);
    QTimer::singleShot(0, this, [this]() {
      setFinished(true);
      Q_EMIT readyRead();
      Q_EMIT finished();
    });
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
    const qint64 size = qMin(maxlen, static_cast<qint64>(data_.size()));
    memcpy(data, data_.constData(), static_cast<size_t>(size));
    data_.remove(0, static_cast<int>(size));
    return size;
  }

 private:
  QByteArray data_;
};

// Plex.tv returns one server, which is reachable, by default, the identity of a connection is server2, unless another machine identifier is given for its host.
// The other requests, like the requests for the songs, are pending until they're aborted, so they don't finish while the test runs.
class FakeNetworkAccessManager : public NetworkAccessManager {
 public:
  explicit FakeNetworkAccessManager(const QByteArray &resources = R"([{"name":"Server 2","provides":"server","owned":true,"clientIdentifier":"server2","connections":[{"uri":"https://server2.example.com:32400","protocol":"https","local":false,"relay":false}]}])", const QMap<QString, QString> &machine_identifiers = QMap<QString, QString>()) : resources_(resources), machine_identifiers_(machine_identifiers) {}

 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {
    Q_UNUSED(op)
    Q_UNUSED(outgoing_data)
    if (network_request.url().host() == "plex.tv"_L1) {
      return new FakeNetworkReply(network_request, resources_, false, this);
    }
    if (network_request.url().path().endsWith("/identity"_L1)) {
      const QString machine_identifier = machine_identifiers_.value(network_request.url().host(), u"server2"_s);
      return new FakeNetworkReply(network_request, u"{\"MediaContainer\":{\"machineIdentifier\":\"%1\"}}"_s.arg(machine_identifier).toUtf8(), false, this);
    }
    return new FakeNetworkReply(network_request, QByteArray(), true, this);
  }

 private:
  const QByteArray resources_;
  const QMap<QString, QString> machine_identifiers_;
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

// Older versions didn't save the server of the songs, the songs are kept, but replaced by a full sync, since the server can have been changed.
TEST_F(PlexServiceTest, FullSyncWhenServerOfSongsIsUnknown) {

  SetServer(u"server1"_s, QUrl(u"https://server1.example.com:32400"_s));
  SetSongsState(QString());
  SharedPtr<PlexService> service = CreateService();
  AddSong(service);
  if (HasFatalFailure()) return;

  EXPECT_EQ(1, service->songs_collection_backend()->GetAllSongs().count());
  EXPECT_FALSE(Setting(PlexSettings::kLastFullSync).isValid());
  EXPECT_EQ(1000, Setting(PlexSettings::kLastUpdate).toLongLong());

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

// Regression test: entering the URL of the connection to the server manually removes the machine identifier, then the URL was taken as another server, so the songs were deleted.
TEST_F(PlexServiceTest, SongsAreKeptWhenUrlOfServerIsEnteredManually) {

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

  EXPECT_EQ(1, service->songs_collection_backend()->GetAllSongs().count());
  EXPECT_EQ(1000, Setting(PlexSettings::kLastUpdate).toLongLong());
  EXPECT_EQ(PlexService::ServerId(QString(), QUrl(u"https://server1.example.com:32400"_s)), Setting(PlexSettings::kSongsServer).toString());
  // The songs request is for the same server.
  EXPECT_TRUE(songs_results_spy.isEmpty());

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

// Regression test: when the server found with the URL of a server added manually was selected, its machine identifier was taken as another server, so the songs from the URL were deleted.
TEST_F(PlexServiceTest, SongsAreKeptWhenManualServerIsFoundWithMachineIdentifier) {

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

  EXPECT_EQ(1, service->songs_collection_backend()->GetAllSongs().count());
  EXPECT_EQ(1000, Setting(PlexSettings::kLastUpdate).toLongLong());
  EXPECT_EQ(u"server2"_s, Setting(PlexSettings::kSongsServer).toString());

  // It's the same server after a restart.
  service.reset();
  service = CreateService();
  EXPECT_EQ(1, service->songs_collection_backend()->GetAllSongs().count());

}

// Regression test: the songs of a server added manually were taken as the songs of a server found later when one of its connections had the URL of the server added manually, also when that URL was another server, like a private address in another network.
TEST_F(PlexServiceTest, SongsAreDeletedWhenUrlOfManualServerIsOtherServer) {

  // The private address of server2 is the address of the server added manually, which is another server.
  const QByteArray resources = R"([{"name":"Server 2","provides":"server","owned":true,"clientIdentifier":"server2","connections":[{"uri":"https://192.168.1.2:32400","protocol":"https","local":true,"relay":false},{"uri":"https://server2.example.com:32400","protocol":"https","local":false,"relay":false}]}])";
  QMap<QString, QString> machine_identifiers;
  machine_identifiers.insert(u"192.168.1.2"_s, u"server1"_s);

  SetServer(QString(), QUrl(u"https://192.168.1.2:32400"_s));
  SetSongsState(PlexService::ServerId(QString(), QUrl(u"https://192.168.1.2:32400"_s)));
  SharedPtr<PlexService> service = CreateService(make_shared<FakeNetworkAccessManager>(resources, machine_identifiers));
  AddSong(service);
  if (HasFatalFailure()) return;

  service->GetServers();
  QElapsedTimer timer;
  timer.start();
  while (Setting(PlexSettings::kServerMachineIdentifier).toString() != "server2"_L1 && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }
  ASSERT_EQ(u"server2"_s, Setting(PlexSettings::kServerMachineIdentifier).toString());
  ASSERT_EQ(QUrl(u"https://server2.example.com:32400"_s), Setting(PlexSettings::kServerUrl).toUrl());
  QCoreApplication::processEvents();

  EXPECT_TRUE(service->songs_collection_backend()->GetAllSongs().isEmpty());
  EXPECT_FALSE(Setting(PlexSettings::kLastUpdate).isValid());
  EXPECT_FALSE(Setting(PlexSettings::kSongsServer).isValid());

}

// The URL of the server added manually is tried first, so the songs are kept when it's the same server, also when another connection is preferred.
TEST_F(PlexServiceTest, SongsAreKeptWhenUrlOfManualServerIsNotFirstConnection) {

  const QByteArray resources = R"([{"name":"Server 2","provides":"server","owned":true,"clientIdentifier":"server2","connections":[{"uri":"https://192.168.1.2:32400","protocol":"https","local":true,"relay":false},{"uri":"https://server2.example.com:32400","protocol":"https","local":false,"relay":false}]}])";

  SetServer(QString(), QUrl(u"https://server2.example.com:32400"_s));
  SetSongsState(PlexService::ServerId(QString(), QUrl(u"https://server2.example.com:32400"_s)));
  SharedPtr<PlexService> service = CreateService(make_shared<FakeNetworkAccessManager>(resources));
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

  EXPECT_EQ(1, service->songs_collection_backend()->GetAllSongs().count());
  EXPECT_EQ(u"server2"_s, Setting(PlexSettings::kSongsServer).toString());

}
