/*
 * Strawberry Music Player
 * Copyright 2022-2026, Jonas Kvinge <jonas@jkvinge.net>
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
#include "apicredentials.h"

#include <memory>

#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QTimer>
#include <QCryptographicHash>

#include "includes/shared_ptr.h"
#include "constants/spotifysettings.h"
#include "utilities/credentialsutils.h"
#include "core/logging.h"
#include "core/song.h"
#include "core/taskmanager.h"
#include "core/database.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "network/oauthenticator.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmodel.h"
#include "spotifyservice.h"
#include "spotifybaserequest.h"
#include "spotifyrequest.h"
#include "spotifyfavoriterequest.h"

using namespace Qt::Literals::StringLiterals;

const Song::Source SpotifyService::kSource = Song::Source::Spotify;
const char SpotifyService::kApiUrl[] = "https://api.spotify.com/v1";

namespace {

constexpr char kOAuthAuthorizeUrl[] = "https://accounts.spotify.com/authorize";
constexpr char kOAuthAccessTokenUrl[] = "https://accounts.spotify.com/api/token";
constexpr char kOAuthRedirectUrl[] = "https://oauth.strawberrymusicplayer.org/";
constexpr char kOAuthScope[] = "user-follow-read user-follow-modify user-library-read user-library-modify streaming";
constexpr char kArtistsSongsTable[] = "spotify_artists_songs";
constexpr char kAlbumsSongsTable[] = "spotify_albums_songs";
constexpr char kSongsTable[] = "spotify_songs";

QString CompiledClientId() {
#ifdef SPOTIFY_CLIENT_ID
  return Utilities::MaybeDecryptApiCredential(QStringLiteral(SPOTIFY_CLIENT_ID));
#else
  return QString();
#endif
}

QString CompiledClientSecret() {
#ifdef SPOTIFY_CLIENT_SECRET
  return Utilities::MaybeDecryptApiCredential(QStringLiteral(SPOTIFY_CLIENT_SECRET));
#else
  return QString();
#endif
}

}  // namespace

namespace {

// The API credentials in the settings, or the compiled credentials, the settings must be in the Spotify group.
void ApiCredentialsFromSettings(const Settings &s, QString &client_id, QString &client_secret) {

  const bool use_custom_api_credentials = !SpotifyService::HasCompiledCredentials() || s.value(SpotifySettings::kUseCustomApiCredentials, false).toBool();
  client_id = use_custom_api_credentials ? s.value(SpotifySettings::kClientId).toString() : CompiledClientId();
  client_secret = use_custom_api_credentials ? s.value(SpotifySettings::kClientSecret).toString() : CompiledClientSecret();

}

QString ApiCredentialsHash(const QString &client_id, const QString &client_secret) {

  return QString::fromLatin1(QCryptographicHash::hash(QByteArray(client_id.toUtf8() + '\n' + client_secret.toUtf8()), QCryptographicHash::Sha256).toHex());

}

}  // namespace

// Saves the hash of the API credentials in the settings as the credentials the session belongs to, when it's not saved yet.
// Called before the API credentials are changed in the settings, since a session from before the hash was saved would otherwise be kept when they're changed while Spotify is disabled.
void SpotifyService::SaveSessionApiCredentialsHash() {

  Settings s;
  s.beginGroup(SpotifySettings::kSettingsGroup);
  if (!s.contains(SpotifySettings::kSessionApiCredentialsHash)) {
    QString client_id;
    QString client_secret;
    ApiCredentialsFromSettings(s, client_id, client_secret);
    s.setValue(SpotifySettings::kSessionApiCredentialsHash, ApiCredentialsHash(client_id, client_secret));
  }
  s.endGroup();

}

bool SpotifyService::HasCompiledCredentials() {
#if defined(SPOTIFY_CLIENT_ID) && defined(SPOTIFY_CLIENT_SECRET)
  return true;
#else
  return false;
#endif
}

using std::make_shared;
using namespace std::chrono_literals;

SpotifyService::SpotifyService(const SharedPtr<TaskManager> task_manager,
                               const SharedPtr<Database> database,
                               const SharedPtr<NetworkAccessManager> network,
                               const SharedPtr<AlbumCoverLoader> albumcover_loader,
                               QObject *parent)
    : StreamingService(Song::Source::Spotify, u"Spotify"_s, u"spotify"_s, QLatin1String(SpotifySettings::kSettingsGroup), parent),
      network_(network),
      oauth_(new OAuthenticator(network, this)),
      artists_collection_backend_(nullptr),
      albums_collection_backend_(nullptr),
      songs_collection_backend_(nullptr),
      artists_collection_model_(nullptr),
      albums_collection_model_(nullptr),
      songs_collection_model_(nullptr),
      timer_search_delay_(new QTimer(this)),
      favorite_request_(new SpotifyFavoriteRequest(this, network_, this)),
      enabled_(false),
      api_credentials_initialized_(false),
      artistssearchlimit_(1),
      albumssearchlimit_(1),
      songssearchlimit_(1),
      fetchalbums_(true),
      download_album_covers_(true),
      remove_remastered_(true),
      pending_search_id_(0),
      next_pending_search_id_(1),
      pending_search_type_(SearchType::Artists),
      search_id_(0) {

  oauth_->set_settings_group(QLatin1String(SpotifySettings::kSettingsGroup));
  oauth_->set_type(OAuthenticator::Type::Authorization_Code);
  oauth_->set_authorize_url(QUrl(QLatin1String(kOAuthAuthorizeUrl)));
  oauth_->set_redirect_url(QUrl(QLatin1String(kOAuthRedirectUrl)));
  oauth_->set_access_token_url(QUrl(QLatin1String(kOAuthAccessTokenUrl)));
  oauth_->set_scope(QLatin1String(kOAuthScope));
  oauth_->set_use_local_redirect_server(true);
  oauth_->set_port_type(OAuthenticator::PortType::PassInState);
  oauth_->set_use_pkce(true);

  QObject::connect(oauth_, &OAuthenticator::AuthenticationFinished, this, &SpotifyService::OAuthFinished);

  // Backends

  artists_collection_backend_ = make_shared<CollectionBackend>();
  artists_collection_backend_->moveToThread(database->thread());
  artists_collection_backend_->Init(database, task_manager, Song::Source::Spotify, QLatin1String(kArtistsSongsTable));

  albums_collection_backend_ = make_shared<CollectionBackend>();
  albums_collection_backend_->moveToThread(database->thread());
  albums_collection_backend_->Init(database, task_manager, Song::Source::Spotify, QLatin1String(kAlbumsSongsTable));

  songs_collection_backend_ = make_shared<CollectionBackend>();
  songs_collection_backend_->moveToThread(database->thread());
  songs_collection_backend_->Init(database, task_manager, Song::Source::Spotify, QLatin1String(kSongsTable));

  // Models
  artists_collection_model_ = new CollectionModel(artists_collection_backend_, albumcover_loader, this);
  albums_collection_model_ = new CollectionModel(albums_collection_backend_, albumcover_loader, this);
  songs_collection_model_ = new CollectionModel(songs_collection_backend_, albumcover_loader, this);

  timer_search_delay_->setSingleShot(true);
  QObject::connect(timer_search_delay_, &QTimer::timeout, this, &SpotifyService::StartSearch);

  QObject::connect(this, &SpotifyService::AddArtists, favorite_request_, &SpotifyFavoriteRequest::AddArtists);
  QObject::connect(this, &SpotifyService::AddAlbums, favorite_request_, &SpotifyFavoriteRequest::AddAlbums);
  QObject::connect(this, &SpotifyService::AddSongs, favorite_request_, QOverload<const SongList&>::of(&SpotifyFavoriteRequest::AddSongs));

  QObject::connect(this, &SpotifyService::RemoveArtists, favorite_request_, &SpotifyFavoriteRequest::RemoveArtists);
  QObject::connect(this, &SpotifyService::RemoveAlbums, favorite_request_, &SpotifyFavoriteRequest::RemoveAlbums);
  QObject::connect(this, &SpotifyService::RemoveSongsByList, favorite_request_, QOverload<const SongList&>::of(&SpotifyFavoriteRequest::RemoveSongs));
  QObject::connect(this, &SpotifyService::RemoveSongsByMap, favorite_request_, QOverload<const SongMap&>::of(&SpotifyFavoriteRequest::RemoveSongs));

  QObject::connect(favorite_request_, &SpotifyFavoriteRequest::ArtistsAdded, &*artists_collection_backend_, &CollectionBackend::AddOrUpdateSongs);
  QObject::connect(favorite_request_, &SpotifyFavoriteRequest::AlbumsAdded, &*albums_collection_backend_, &CollectionBackend::AddOrUpdateSongs);
  QObject::connect(favorite_request_, &SpotifyFavoriteRequest::SongsAdded, &*songs_collection_backend_, &CollectionBackend::AddOrUpdateSongs);

  QObject::connect(favorite_request_, &SpotifyFavoriteRequest::ArtistsRemoved, &*artists_collection_backend_, &CollectionBackend::DeleteSongsOfArtists);
  QObject::connect(favorite_request_, &SpotifyFavoriteRequest::AlbumsRemoved, &*albums_collection_backend_, &CollectionBackend::DeleteSongsOfAlbums);
  QObject::connect(favorite_request_, &SpotifyFavoriteRequest::SongsRemoved, &*songs_collection_backend_, &CollectionBackend::DeleteSongs);

  SpotifyService::ReloadSettings();
  oauth_->LoadSession();

}

SpotifyService::~SpotifyService() = default;

SharedPtr<CollectionBackend> SpotifyService::artists_collection_backend() {
  return artists_collection_backend_;
}

SharedPtr<CollectionBackend> SpotifyService::albums_collection_backend() {
  return albums_collection_backend_;
}

SharedPtr<CollectionBackend> SpotifyService::songs_collection_backend() {
  return songs_collection_backend_;
}

CollectionModel *SpotifyService::artists_collection_model() {
  return artists_collection_model_;
}

CollectionModel *SpotifyService::albums_collection_model() {
  return albums_collection_model_;
}

CollectionModel *SpotifyService::songs_collection_model() {
  return songs_collection_model_;
}

CollectionFilter *SpotifyService::artists_collection_filter_model() {
  return artists_collection_model_->filter();
}

CollectionFilter *SpotifyService::albums_collection_filter_model() {
  return albums_collection_model_->filter();
}

CollectionFilter *SpotifyService::songs_collection_filter_model() {
  return songs_collection_model_->filter();
}

void SpotifyService::Exit() {

  // The login and token requests would save the session to the settings, which a new service for the same settings uses.
  oauth_->Stop();

  // Changing the favorites can still finish, the collection backends are not used anymore.
  QObject::disconnect(favorite_request_, nullptr, &*artists_collection_backend_, nullptr);
  QObject::disconnect(favorite_request_, nullptr, &*albums_collection_backend_, nullptr);
  QObject::disconnect(favorite_request_, nullptr, &*songs_collection_backend_, nullptr);

  wait_for_exit_ << &*artists_collection_backend_ << &*albums_collection_backend_ << &*songs_collection_backend_;

  QObject::connect(&*artists_collection_backend_, &CollectionBackend::ExitFinished, this, &SpotifyService::ExitReceived);
  QObject::connect(&*albums_collection_backend_, &CollectionBackend::ExitFinished, this, &SpotifyService::ExitReceived);
  QObject::connect(&*songs_collection_backend_, &CollectionBackend::ExitFinished, this, &SpotifyService::ExitReceived);

  artists_collection_backend_->ExitAsync();
  albums_collection_backend_->ExitAsync();
  songs_collection_backend_->ExitAsync();

}

void SpotifyService::ExitReceived() {

  QObject *obj = sender();
  QObject::disconnect(obj, nullptr, this, nullptr);
  qLog(Debug) << obj << "successfully exited.";
  wait_for_exit_.removeAll(obj);
  if (wait_for_exit_.isEmpty()) Q_EMIT ExitFinished();

}

bool SpotifyService::authenticated() const {

  return oauth_->authenticated();

}

QByteArray SpotifyService::authorization_header() const {

  return oauth_->authorization_header();

}

void SpotifyService::ReloadSettings() {

  Settings s;
  s.beginGroup(SpotifySettings::kSettingsGroup);

  enabled_ = s.value(SpotifySettings::kEnabled, SpotifySettings::kDefaultEnabled).toBool();

  QString client_id;
  QString client_secret;
  ApiCredentialsFromSettings(s, client_id, client_secret);
  // The API credentials the session belongs to are also kept in the settings as a hash, since they can be changed while Spotify is disabled, and the service is created again when it's enabled.
  const QString api_credentials_hash = ApiCredentialsHash(client_id, client_secret);
  const QString session_api_credentials_hash = s.value(SpotifySettings::kSessionApiCredentialsHash).toString();
  const bool api_credentials_changed = (api_credentials_initialized_ && (client_id != client_id_ || client_secret != client_secret_)) || (!session_api_credentials_hash.isEmpty() && session_api_credentials_hash != api_credentials_hash);
  s.setValue(SpotifySettings::kSessionApiCredentialsHash, api_credentials_hash);
  client_id_ = client_id;
  client_secret_ = client_secret;
  oauth_->set_client_id(client_id_);
  oauth_->set_client_secret(client_secret_);
  // A session granted under a since-changed client id must not survive, and an empty client id can never have a valid session of its own - clear unconditionally in that case (including on the very first call from the constructor, before oauth_->LoadSession() below has a chance to read a leftover persisted session back in).
  if (api_credentials_changed || client_id_.isEmpty() || client_secret_.isEmpty()) {
    oauth_->ClearSession();
  }
  api_credentials_initialized_ = true;

  quint64 search_delay = std::max(s.value(SpotifySettings::kSearchDelay, SpotifySettings::kDefaultSearchDelay).toULongLong(), 500ULL);
  artistssearchlimit_ = s.value(SpotifySettings::kArtistsSearchLimit, SpotifySettings::kDefaultArtistsSearchLimit).toInt();
  albumssearchlimit_ = s.value(SpotifySettings::kAlbumsSearchLimit, SpotifySettings::kDefaultAlbumsSearchLimit).toInt();
  songssearchlimit_ = s.value(SpotifySettings::kSongsSearchLimit, SpotifySettings::kDefaultSongsSearchLimit).toInt();
  fetchalbums_ = s.value(SpotifySettings::kFetchAlbums, SpotifySettings::kDefaultFetchAlbums).toBool();
  download_album_covers_ = s.value(SpotifySettings::kDownloadAlbumCovers, SpotifySettings::kDefaultDownloadAlbumCovers).toBool();
  remove_remastered_ = s.value(SpotifySettings::kRemoveRemastered, SpotifySettings::kDefaultRemoveRemastered).toBool();

  s.endGroup();

  timer_search_delay_->setInterval(static_cast<int>(search_delay));

  // The engine reads the access token from the settings before the service is created or reloads the settings, and the session can be cleared above.
  Q_EMIT UpdateSpotifyAccessToken(oauth_->access_token());

}

void SpotifyService::Authenticate() {

  if (client_id_.isEmpty() || client_secret_.isEmpty()) {
    const QString error = tr("Missing Spotify client ID and/or client secret");
    qLog(Error) << error;
    Q_EMIT LoginFailure(error);
    Q_EMIT LoginFinished(false, error);
    return;
  }

  oauth_->Authenticate();

}

void SpotifyService::ClearSession() {

  oauth_->ClearSession();

}

void SpotifyService::AccessTokenRejected(const QByteArray &authorization_header) {

  // A request sent with the previous access token can be rejected after it was refreshed, the current access token is fine then.
  if (authorization_header != oauth_->authorization_header()) return;

  // The access token can expire before it is refreshed, for example while the system is suspended, so refresh it instead of clearing the session, which would lose the refresh token too.
  // The session is cleared when refreshing fails because the refresh token is no longer valid.
  if (!oauth_->RefreshAccessToken()) {
    oauth_->ClearSession();
  }

}

void SpotifyService::OAuthFinished(const bool success, const QString &error, const bool invalid_grant) {

  Q_UNUSED(invalid_grant);

  if (success) {
    Q_EMIT LoginSuccess();
    Q_EMIT UpdateSpotifyAccessToken(oauth_->access_token());
  }
  else {
    Q_EMIT LoginFailure(error);
  }

  Q_EMIT LoginFinished(success);

}

void SpotifyService::GetArtists() {

  if (!authenticated()) {
    Q_EMIT ArtistsResults(SongMap(), tr("Not authenticated with Spotify."));
    Q_EMIT OpenSettingsDialog(kSource);
    return;
  }

  ResetArtistsRequest();
  artists_request_.reset(new SpotifyRequest(this, network_, SpotifyBaseRequest::Type::FavouriteArtists, this));
  QObject::connect(&*artists_request_, &SpotifyRequest::Results, this, &SpotifyService::ArtistsResultsReceived);
  QObject::connect(&*artists_request_, &SpotifyRequest::UpdateStatus, this, &SpotifyService::ArtistsUpdateStatusReceived);
  QObject::connect(&*artists_request_, &SpotifyRequest::ProgressSetMaximum, this, &SpotifyService::ArtistsProgressSetMaximumReceived);
  QObject::connect(&*artists_request_, &SpotifyRequest::UpdateProgress, this, &SpotifyService::ArtistsUpdateProgressReceived);

  artists_request_->Process();

}

void SpotifyService::ResetArtistsRequest() {

  // The request is deleted later, it's disconnected first, so a reply which finishes before it's deleted can't report its results, and reset the next request.
  if (artists_request_) {
    QObject::disconnect(&*artists_request_, nullptr, this, nullptr);
    QObject::disconnect(this, nullptr, &*artists_request_, nullptr);
    artists_request_.reset();
  }

}

void SpotifyService::ArtistsResultsReceived(const int id, const SongMap &songs, const QString &error) {

  Q_UNUSED(id);
  Q_EMIT ArtistsResults(songs, error);
  ResetArtistsRequest();

}

void SpotifyService::ArtistsUpdateStatusReceived(const int id, const QString &text) {
  Q_UNUSED(id);
  Q_EMIT ArtistsUpdateStatus(text);
}

void SpotifyService::ArtistsProgressSetMaximumReceived(const int id, const int max) {
  Q_UNUSED(id);
  Q_EMIT ArtistsProgressSetMaximum(max);
}

void SpotifyService::ArtistsUpdateProgressReceived(const int id, const int progress) {
  Q_UNUSED(id);
  Q_EMIT ArtistsUpdateProgress(progress);
}

void SpotifyService::GetAlbums() {

  if (!authenticated()) {
    Q_EMIT AlbumsResults(SongMap(), tr("Not authenticated with Spotify."));
    Q_EMIT OpenSettingsDialog(kSource);
    return;
  }

  ResetAlbumsRequest();
  albums_request_.reset(new SpotifyRequest(this, network_, SpotifyBaseRequest::Type::FavouriteAlbums, this));
  QObject::connect(&*albums_request_, &SpotifyRequest::Results, this, &SpotifyService::AlbumsResultsReceived);
  QObject::connect(&*albums_request_, &SpotifyRequest::UpdateStatus, this, &SpotifyService::AlbumsUpdateStatusReceived);
  QObject::connect(&*albums_request_, &SpotifyRequest::ProgressSetMaximum, this, &SpotifyService::AlbumsProgressSetMaximumReceived);
  QObject::connect(&*albums_request_, &SpotifyRequest::UpdateProgress, this, &SpotifyService::AlbumsUpdateProgressReceived);

  albums_request_->Process();

}

void SpotifyService::ResetAlbumsRequest() {

  // The request is deleted later, it's disconnected first, so a reply which finishes before it's deleted can't report its results, and reset the next request.
  if (albums_request_) {
    QObject::disconnect(&*albums_request_, nullptr, this, nullptr);
    QObject::disconnect(this, nullptr, &*albums_request_, nullptr);
    albums_request_.reset();
  }

}

void SpotifyService::AlbumsResultsReceived(const int id, const SongMap &songs, const QString &error) {

  Q_UNUSED(id);
  Q_EMIT AlbumsResults(songs, error);
  ResetAlbumsRequest();

}

void SpotifyService::AlbumsUpdateStatusReceived(const int id, const QString &text) {
  Q_UNUSED(id);
  Q_EMIT AlbumsUpdateStatus(text);
}

void SpotifyService::AlbumsProgressSetMaximumReceived(const int id, const int max) {
  Q_UNUSED(id);
  Q_EMIT AlbumsProgressSetMaximum(max);
}

void SpotifyService::AlbumsUpdateProgressReceived(const int id, const int progress) {
  Q_UNUSED(id);
  Q_EMIT AlbumsUpdateProgress(progress);
}

void SpotifyService::GetSongs() {

  if (!authenticated()) {
    Q_EMIT SongsResults(SongMap(), tr("Not authenticated with Spotify."));
    Q_EMIT OpenSettingsDialog(kSource);
    return;
  }

  ResetSongsRequest();
  songs_request_.reset(new SpotifyRequest(this, network_, SpotifyBaseRequest::Type::FavouriteSongs, this));
  QObject::connect(&*songs_request_, &SpotifyRequest::Results, this, &SpotifyService::SongsResultsReceived);
  QObject::connect(&*songs_request_, &SpotifyRequest::UpdateStatus, this, &SpotifyService::SongsUpdateStatusReceived);
  QObject::connect(&*songs_request_, &SpotifyRequest::ProgressSetMaximum, this, &SpotifyService::SongsProgressSetMaximumReceived);
  QObject::connect(&*songs_request_, &SpotifyRequest::UpdateProgress, this, &SpotifyService::SongsUpdateProgressReceived);

  songs_request_->Process();

}

void SpotifyService::ResetSongsRequest() {

  // The request is deleted later, it's disconnected first, so a reply which finishes before it's deleted can't report its results, and reset the next request.
  if (songs_request_) {
    QObject::disconnect(&*songs_request_, nullptr, this, nullptr);
    QObject::disconnect(this, nullptr, &*songs_request_, nullptr);
    songs_request_.reset();
  }

}

void SpotifyService::SongsResultsReceived(const int id, const SongMap &songs, const QString &error) {

  Q_UNUSED(id);
  Q_EMIT SongsResults(songs, error);
  ResetSongsRequest();

}

void SpotifyService::SongsUpdateStatusReceived(const int id, const QString &text) {
  Q_UNUSED(id);
  Q_EMIT SongsUpdateStatus(text);
}

void SpotifyService::SongsProgressSetMaximumReceived(const int id, const int max) {
  Q_UNUSED(id);
  Q_EMIT SongsProgressSetMaximum(max);
}

void SpotifyService::SongsUpdateProgressReceived(const int id, const int progress) {
  Q_UNUSED(id);
  Q_EMIT SongsUpdateProgress(progress);
}

int SpotifyService::Search(const QString &text, const SearchType type) {

  pending_search_id_ = next_pending_search_id_;
  pending_search_text_ = text;
  pending_search_type_ = type;

  next_pending_search_id_++;

  if (text.isEmpty()) {
    timer_search_delay_->stop();
    return pending_search_id_;
  }
  timer_search_delay_->start();

  return pending_search_id_;

}

void SpotifyService::StartSearch() {

  if (!authenticated()) {
    Q_EMIT SearchResults(pending_search_id_, SongMap(), tr("Not authenticated with Spotify."));
    Q_EMIT OpenSettingsDialog(kSource);
    return;
  }

  search_id_ = pending_search_id_;
  search_text_ = pending_search_text_;

  SendSearch();

}

void SpotifyService::CancelSearch() {

  timer_search_delay_->stop();

  if (search_request_) {
    QObject::disconnect(&*search_request_, nullptr, this, nullptr);
    QObject::disconnect(this, nullptr, &*search_request_, nullptr);
    search_request_.reset();
  }

}

void SpotifyService::SendSearch() {

  SpotifyBaseRequest::Type type = SpotifyBaseRequest::Type::None;

  switch (pending_search_type_) {
    case SearchType::Artists:
      type = SpotifyBaseRequest::Type::SearchArtists;
      break;
    case SearchType::Albums:
      type = SpotifyBaseRequest::Type::SearchAlbums;
      break;
    case SearchType::Songs:
      type = SpotifyBaseRequest::Type::SearchSongs;
      break;
    default:
      // Error("Invalid search type.");
      return;
  }

  // The previous search request is deleted later, so disconnect it, otherwise its results can still arrive and end the new search.
  if (search_request_) {
    QObject::disconnect(&*search_request_, nullptr, this, nullptr);
  }
  search_request_.reset(new SpotifyRequest(this, network_, type, this));
  QObject::connect(&*search_request_, &SpotifyRequest::Results, this, &SpotifyService::SearchResultsReceived);
  QObject::connect(&*search_request_, &SpotifyRequest::SongsAvailable, this, &SpotifyService::SearchSongsAvailable);
  QObject::connect(&*search_request_, &SpotifyRequest::UpdateStatus, this, &SpotifyService::SearchUpdateStatus);
  QObject::connect(&*search_request_, &SpotifyRequest::ProgressSetMaximum, this, &SpotifyService::SearchProgressSetMaximum);
  QObject::connect(&*search_request_, &SpotifyRequest::UpdateProgress, this, &SpotifyService::SearchUpdateProgress);

  search_request_->Search(search_id_, search_text_);
  search_request_->Process();

}

void SpotifyService::SearchResultsReceived(const int id, const SongMap &songs, const QString &error) {

  Q_EMIT SearchResults(id, songs, error);
  // Only the current search request is finished, not one started after these results.
  if (id == search_id_) {
    search_request_.reset();
  }

}
