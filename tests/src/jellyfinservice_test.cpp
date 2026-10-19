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

#include <functional>
#include <memory>

#include "gtest_include.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QList>
#include <QString>
#include <QUrl>

#include "includes/scoped_ptr.h"
#include "includes/shared_ptr.h"
#include "core/settings.h"
#include "core/song.h"
#include "core/memorydatabase.h"
#include "core/taskmanager.h"
#include "core/networkaccessmanager.h"
#include "core/urlhandlers.h"
#include "collection/collectionbackend.h"
#include "covermanager/albumcoverloader.h"
#include "credentialsmanager/credentialsmanager.h"
#include "credentialsmanager/credentialsbackendinterface.h"
#include "credentialsmanager/credentialsresult.h"
#include "constants/jellyfinsettings.h"
#include "jellyfin/jellyfinservice.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

using BackendType = CredentialsManager::BackendType;

// Only KWallet has a password, the backends the password was read from are added to a list.
class FakeCredentialsBackend : public CredentialsBackendInterface {
 public:
  FakeCredentialsBackend(const BackendType backend_type, QList<BackendType> *reads) : backend_type_(backend_type), reads_(reads) {}

  QString name() const override { return CredentialsManager::BackendToString(backend_type_); }

  void CheckAvailable(const AvailableCallback &available_callback) override { available_callback(true); }

  void ReadPassword(const QString &service, const ResultCallback &callback) override {
    Q_UNUSED(service)
    reads_->append(backend_type_);
    callback(backend_type_ == BackendType::KWallet ? CredentialsResult::Success(u"secret"_s) : CredentialsResult::NotFound());
  }

  void SavePassword(const QString &service, const QString &password, const ResultCallback &callback) override {
    Q_UNUSED(service)
    Q_UNUSED(password)
    callback(CredentialsResult::Success());
  }

  void DeletePassword(const QString &service, const ResultCallback &callback) override {
    Q_UNUSED(service)
    callback(CredentialsResult::Success());
  }

 private:
  const BackendType backend_type_;
  QList<BackendType> *reads_;
};

class TestCredentialsManager : public CredentialsManager {
 public:
  explicit TestCredentialsManager(QList<BackendType> *reads) : reads_(reads) {}

 protected:
  ScopedPtr<CredentialsBackendInterface> CreateBackend(const BackendType backend_type) override {
    return ScopedPtr<CredentialsBackendInterface>(new FakeCredentialsBackend(backend_type, reads_));
  }

 private:
  QList<BackendType> *reads_;
};

void WaitFor(const std::function<bool()> &condition) {

  QElapsedTimer timer;
  timer.start();
  while (!condition() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents();
  }

}

class JellyfinServiceTest : public ::testing::Test {
 protected:
  void SetUp() override {

    Settings s;
    s.beginGroup(CredentialsManager::kSettingsGroup);
    s.setValue(CredentialsManager::kBackend, CredentialsManager::BackendToString(CredentialsManager::BackendType::Settings));
    s.endGroup();
    // Jellyfin is disabled, so the service doesn't log in, the stored favorites are checked anyway.
    s.remove(QLatin1String(JellyfinSettings::kSettingsGroup));
    SetAccount(u"https://jellyfin.example.com"_s, u"user"_s);

    database_ = make_shared<MemoryDatabase>(nullptr);
    credentials_manager_ = make_shared<CredentialsManager>();

  }

  void TearDown() override {

    Settings s;
    s.remove(QLatin1String(JellyfinSettings::kSettingsGroup));

  }

  static void SetAccount(const QString &url, const QString &username) {

    Settings s;
    s.beginGroup(QLatin1String(JellyfinSettings::kSettingsGroup));
    s.setValue(QLatin1String(JellyfinSettings::kEnabled), false);
    s.setValue(QLatin1String(JellyfinSettings::kUrl), QUrl(url));
    s.setValue(QLatin1String(JellyfinSettings::kUsername), username);
    s.endGroup();

  }

  // Creates the service like when Jellyfin is enabled, it loads the settings.
  SharedPtr<JellyfinService> CreateService() {

    SharedPtr<JellyfinService> service = make_shared<JellyfinService>(make_shared<TaskManager>(), database_, make_shared<NetworkAccessManager>(), credentials_manager_, make_shared<UrlHandlers>(), make_shared<AlbumCoverLoader>(nullptr));
    service->ReloadSettings();
    // Deleting the stored favorites is queued.
    QCoreApplication::processEvents();
    return service;

  }

  static void AddFavoriteSong(const SharedPtr<JellyfinService> &service) {

    Song song(Song::Source::Jellyfin);
    song.Init(u"Title"_s, u"Artist"_s, u"Album"_s, 123);
    song.set_song_id(u"1"_s);
    song.set_url(QUrl(u"jellyfin:1"_s));
    song.set_directory_id(0);
    song.set_valid(true);
    service->songs_collection_backend()->AddOrUpdateSongs(SongList() << song);
    ASSERT_EQ(1, service->songs_collection_backend()->GetAllSongs().count());

  }

  SharedPtr<MemoryDatabase> database_;
  SharedPtr<CredentialsManager> credentials_manager_;
};

}  // namespace

TEST_F(JellyfinServiceTest, FavoritesAreKeptForSameAccount) {

  AddFavoriteSong(CreateService());

  // The service is created again when Jellyfin is enabled again.
  const SharedPtr<JellyfinService> service = CreateService();
  EXPECT_EQ(1, service->songs_collection_backend()->GetAllSongs().count());

}

// Regression test: the service is created again when Jellyfin is enabled again, and the favorites of the previous user were kept when the user was changed while Jellyfin was disabled.
TEST_F(JellyfinServiceTest, FavoritesAreDeletedWhenUserChangedWhileServiceWasNotRunning) {

  AddFavoriteSong(CreateService());

  SetAccount(u"https://jellyfin.example.com"_s, u"other_user"_s);
  const SharedPtr<JellyfinService> service = CreateService();
  EXPECT_TRUE(service->songs_collection_backend()->GetAllSongs().isEmpty());

}

// Regression test: favorites from before the server and user of the favorites were saved were kept when the user was changed while Jellyfin was disabled.
TEST_F(JellyfinServiceTest, FavoritesWithoutSavedAccountAreDeletedWhenUserChanged) {

  AddFavoriteSong(CreateService());

  // Like after upgrading.
  {
    Settings s;
    s.beginGroup(QLatin1String(JellyfinSettings::kSettingsGroup));
    s.remove(QLatin1String(JellyfinSettings::kFavoritesUrl));
    s.remove(QLatin1String(JellyfinSettings::kFavoritesUsername));
    s.endGroup();
  }

  // The settings page saves the account of the favorites before it saves the new user.
  JellyfinService::SaveFavoritesAccount();
  SetAccount(u"https://jellyfin.example.com"_s, u"other_user"_s);
  const SharedPtr<JellyfinService> service = CreateService();
  EXPECT_TRUE(service->songs_collection_backend()->GetAllSongs().isEmpty());

}

TEST_F(JellyfinServiceTest, FavoritesAreDeletedWhenServerChangedWhileServiceWasNotRunning) {

  AddFavoriteSong(CreateService());

  SetAccount(u"https://other.example.com"_s, u"user"_s);
  const SharedPtr<JellyfinService> service = CreateService();
  EXPECT_TRUE(service->songs_collection_backend()->GetAllSongs().isEmpty());

}

TEST_F(JellyfinServiceTest, FavoritesAreDeletedWhenUserChangedWhileServiceIsRunning) {

  const SharedPtr<JellyfinService> service = CreateService();
  AddFavoriteSong(service);

  SetAccount(u"https://jellyfin.example.com"_s, u"other_user"_s);
  service->ReloadSettings();
  QCoreApplication::processEvents();
  EXPECT_TRUE(service->songs_collection_backend()->GetAllSongs().isEmpty());

}

// Regression test: the password of the previous credentials backend was still used when another backend was selected, unless the settings page saved the password.
TEST_F(JellyfinServiceTest, PasswordIsReadAgainWhenCredentialsBackendChanged) {

  // Nothing listens on the port, so logging in fails.
  SetAccount(u"https://127.0.0.1:1"_s, u"user"_s);
  {
    Settings s;
    s.beginGroup(QLatin1String(JellyfinSettings::kSettingsGroup));
    s.setValue(QLatin1String(JellyfinSettings::kEnabled), true);
    s.endGroup();
  }
  CredentialsManager::SaveBackend(BackendType::KWallet);

  QList<BackendType> reads;
  credentials_manager_ = make_shared<TestCredentialsManager>(&reads);
  const SharedPtr<JellyfinService> service = CreateService();
  WaitFor([&reads]() { return reads.contains(BackendType::KWallet); });
  for (int i = 0; i < 20; ++i) QCoreApplication::processEvents();
  EXPECT_TRUE(reads.contains(BackendType::KWallet));

  // The password is not read again when other settings are changed.
  reads.clear();
  service->ReloadSettings();
  for (int i = 0; i < 20; ++i) QCoreApplication::processEvents();
  EXPECT_TRUE(reads.isEmpty());

  CredentialsManager::SaveBackend(BackendType::Settings);
  credentials_manager_->ReloadSettings();
  service->ReloadSettings();
  WaitFor([&reads]() { return reads.contains(BackendType::Settings); });
  EXPECT_TRUE(reads.contains(BackendType::Settings));

}
