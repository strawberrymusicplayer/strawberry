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

#include <memory>

#include "gtest_include.h"

#include <QCoreApplication>
#include <QString>
#include <QUrl>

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
#include "constants/jellyfinsettings.h"
#include "jellyfin/jellyfinservice.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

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
