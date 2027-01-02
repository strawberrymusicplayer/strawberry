/*
 * Strawberry Music Player
 * Copyright 2024-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <algorithm>
#include <iterator>

#include <QVariant>
#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QUrlQuery>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonValue>
#include <QJsonObject>
#include <QJsonArray>
#include <QTimer>
#include <QScopeGuard>

#include "includes/shared_ptr.h"
#include "utilities/credentialsutils.h"
#include "core/logging.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "network/oauthenticator.h"
#include "constants/opentidalsettings.h"
#include "albumcoverfetcher.h"
#include "jsoncoverprovider.h"
#include "opentidalcoverprovider.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr char kSettingsGroup[] = "OpenTidal";
constexpr char kOAuthAccessTokenUrl[] = "https://auth.tidal.com/v1/oauth2/token";
constexpr char kApiUrl[] = "https://openapi.tidal.com/v2";
constexpr char kContentTypeHeader[] = "application/vnd.api+json";
constexpr int kSearchLimit = 6;
constexpr const int kRequestsDelay = 300;

QString CompiledClientId() {
#ifdef OPENTIDAL_CLIENT_ID
  return Utilities::MaybeDecryptApiCredential(QStringLiteral(OPENTIDAL_CLIENT_ID));
#else
  return QString();
#endif
}

QString CompiledClientSecret() {
#ifdef OPENTIDAL_CLIENT_SECRET
  return Utilities::MaybeDecryptApiCredential(QStringLiteral(OPENTIDAL_CLIENT_SECRET));
#else
  return QString();
#endif
}
}  // namespace

using std::make_shared;

OpenTidalCoverProvider::OpenTidalCoverProvider(const SharedPtr<NetworkAccessManager> network, QObject *parent)
    : JsonCoverProvider(u"OpenTidal"_s, true, false, 2.5, true, false, network, parent),
      oauth_(new OAuthenticator(network, this)),
      timer_flush_requests_(new QTimer(this)),
      api_credentials_initialized_(false),
      login_in_progress_(false) {

  oauth_->set_settings_group(QLatin1String(kSettingsGroup));
  oauth_->set_type(OAuthenticator::Type::Client_Credentials);
  oauth_->set_access_token_url(QUrl(QLatin1String(kOAuthAccessTokenUrl)));
  oauth_->set_use_local_redirect_server(false);
  oauth_->set_port_type(OAuthenticator::PortType::SetToRedirectURL);
  oauth_->set_use_pkce(true);

  QObject::connect(oauth_, &OAuthenticator::AuthenticationFinished, this, &OpenTidalCoverProvider::OAuthFinished);

  timer_flush_requests_->setInterval(kRequestsDelay);
  timer_flush_requests_->setSingleShot(false);
  QObject::connect(timer_flush_requests_, &QTimer::timeout, this, &OpenTidalCoverProvider::FlushRequests);

  OpenTidalCoverProvider::ReloadSettings();
  oauth_->LoadSession();

}

bool OpenTidalCoverProvider::has_compiled_api_credentials() const {
#if defined(OPENTIDAL_CLIENT_ID) && defined(OPENTIDAL_CLIENT_SECRET)
  return true;
#else
  return false;
#endif
}

QString OpenTidalCoverProvider::api_credentials_settings_group() const {
  return QLatin1String(kSettingsGroup);
}

QString OpenTidalCoverProvider::api_credentials_use_custom_key() const {
  return QLatin1String(OpenTidalSettings::kUseCustomApiCredentials);
}

QString OpenTidalCoverProvider::api_credentials_id_key() const {
  return QLatin1String(OpenTidalSettings::kClientId);
}

QString OpenTidalCoverProvider::api_credentials_secret_key() const {
  return QLatin1String(OpenTidalSettings::kClientSecret);
}

void OpenTidalCoverProvider::ReloadSettings() {

  Settings s;
  s.beginGroup(QLatin1String(kSettingsGroup));
  const bool use_custom_api_credentials = !has_compiled_api_credentials() || s.value(OpenTidalSettings::kUseCustomApiCredentials, false).toBool();
  const QString client_id = use_custom_api_credentials ? s.value(OpenTidalSettings::kClientId).toString() : CompiledClientId();
  const QString client_secret = use_custom_api_credentials ? s.value(OpenTidalSettings::kClientSecret).toString() : CompiledClientSecret();
  s.endGroup();

  // Only clear a previously granted token (belonging to the old client id/secret) on an actual change after initialization - not on the very first ReloadSettings() call from the constructor, which would otherwise wipe a persisted session before LoadSession() reads it.
  const bool api_credentials_changed = api_credentials_initialized_ && (client_id != client_id_ || client_secret != client_secret_);
  client_id_ = client_id;
  client_secret_ = client_secret;
  oauth_->set_client_id(client_id_);
  oauth_->set_client_secret(client_secret_);
  if (api_credentials_changed) {
    oauth_->ClearSession();
    // Clearing the session also stops a login without reporting that it finished, the searches log in with the new credentials.
    login_in_progress_ = false;
  }
  api_credentials_initialized_ = true;

}

bool OpenTidalCoverProvider::StartSearch(const QString &artist, const QString &album, const QString &title, const int id) {

  if (artist.isEmpty() || album.isEmpty()) return false;

  if (client_id_.isEmpty() || client_secret_.isEmpty()) {
    Error(tr("Missing OpenTidal client ID and/or client secret."));
    return false;
  }

  if (!oauth_->authenticated() && !login_in_progress_ && !LoginAllowed()) {
    return false;
  }

  SearchRequestPtr search_request = make_shared<SearchRequest>(id, artist, album, title);
  search_requests_.insert(id, search_request);
  search_requests_queue_.enqueue(make_shared<QueuedSearchRequest>(search_request));

  if (!timer_flush_requests_->isActive()) {
    timer_flush_requests_->start();
  }

  return true;

}

void OpenTidalCoverProvider::CancelSearch(const int id) {

  if (!search_requests_.contains(id)) return;

  // The search is finished without reporting the results, so replies received later are ignored, and don't add more requests.
  SearchRequestPtr search_request = search_requests_.take(id);
  search_request->finished = true;
  search_request->albumcover_requests.clear();

  // The requests are sent one at a time, the requests for the canceled search would otherwise still be sent before the requests for the next searches.
  search_requests_queue_.removeIf([search_request](const QueuedSearchRequestPtr &queued_request) { return queued_request->search == search_request; });
  albumcover_requests_queue_.removeIf([search_request](const QueuedAlbumCoverRequestPtr &queued_request) { return queued_request->search == search_request; });
  artwork_requests_queue_.removeIf([search_request](const QueuedArtworkRequestPtr &queued_request) { return queued_request->search == search_request; });

  if (search_requests_queue_.isEmpty() && albumcover_requests_queue_.isEmpty() && artwork_requests_queue_.isEmpty()) {
    timer_flush_requests_->stop();
  }

}

void OpenTidalCoverProvider::FinishSearch(SearchRequestPtr search_request) {

  if (search_request->finished) return;

  search_request->finished = true;
  search_requests_.remove(search_request->id);
  Q_EMIT SearchFinished(search_request->id, CoverProviderSearchResults());

}

// The requests are sent one at a time, and each search has a time limit, so the searches are sent first, and then take turns, otherwise the last searches could reach the time limit before any cover was found.
void OpenTidalCoverProvider::FlushRequests() {

  if (!oauth_->authenticated()) {
    LoginCheck();
    return;
  }

  if (!artwork_requests_queue_.isEmpty()) {
    QueuedArtworkRequestPtr queued_artwork_request = artwork_requests_queue_.dequeue();
    SendArtworkRequest(queued_artwork_request->search, queued_artwork_request->albumcover, queued_artwork_request->artwork);
    return;
  }

  if (!search_requests_queue_.isEmpty()) {
    QueuedSearchRequestPtr queued_search_request = search_requests_queue_.dequeue();
    SendSearchRequest(queued_search_request->search);
    return;
  }

  if (!albumcover_requests_queue_.isEmpty()) {
    QueuedAlbumCoverRequestPtr queued_albumcover_request = TakeNextAlbumCoverRequest();
    SendAlbumCoverRequest(queued_albumcover_request->search, queued_albumcover_request->albumcover);
    return;
  }

  timer_flush_requests_->stop();

}

bool OpenTidalCoverProvider::LoginAllowed() const {

  // Wait before trying again when logging in failed.
  return !last_login_attempt_.isValid() || QDateTime::currentSecsSinceEpoch() - last_login_attempt_.toSecsSinceEpoch() >= 120;

}

void OpenTidalCoverProvider::LoginCheck() {

  if (!oauth_->authenticated() && !login_in_progress_ && LoginAllowed()) {
    Login();
  }

}

void OpenTidalCoverProvider::Login() {

  qLog(Debug) << "Authenticating...";

  login_in_progress_ = true;

  oauth_->Authenticate();

}

void OpenTidalCoverProvider::OAuthFinished(const bool success, const QString &error, const bool invalid_grant) {

  Q_UNUSED(invalid_grant);

  login_in_progress_ = false;

  if (success) {
    qLog(Debug) << "OpenTidal: Authentication successful";
    last_login_attempt_ = QDateTime();
    if (!timer_flush_requests_->isActive()) {
      timer_flush_requests_->start();
    }
  }
  else {
    Error(tr("Authentication failed: %1").arg(error));
    last_login_attempt_ = QDateTime::currentDateTime();
    FinishAllSearches();
  }

}

JsonBaseRequest::JsonObjectResult OpenTidalCoverProvider::ParseJsonObject(QNetworkReply *reply) {

  if (reply->error() != QNetworkReply::NoError && reply->error() < 200) {
    return ReplyDataResult(ErrorCode::NetworkError, QStringLiteral("%1 (%2)").arg(reply->errorString(), QString::number(reply->error())));
  }

  JsonObjectResult result(ErrorCode::Success);
  result.network_error = reply->error();
  if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).isValid()) {
    result.http_status_code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  }

  const QByteArray data = reply->readAll();
  bool clear_session = false;
  if (!data.isEmpty()) {
    QJsonParseError json_parse_error;
    const QJsonDocument json_document = QJsonDocument::fromJson(data, &json_parse_error);
    if (json_parse_error.error == QJsonParseError::NoError) {
      const QJsonObject json_object = json_document.object();
      if (json_object.contains("errors"_L1) && json_object["errors"_L1].isArray()) {
        const QJsonArray array_errors = json_object["errors"_L1].toArray();
        for (const QJsonValueConstRef &value : array_errors) {
          if (!value.isObject()) continue;
          const QJsonObject object_error = value.toObject();
          if (!object_error.contains("category"_L1) || !object_error.contains("code"_L1) || !object_error.contains("detail"_L1)) {
            continue;
          }
          const QString category = object_error["category"_L1].toString();
          const QString code = object_error["code"_L1].toString();
          const QString detail = object_error["detail"_L1].toString();
          result.error_code = ErrorCode::APIError;
          result.error_message = QStringLiteral("%1 (%2) (%3)").arg(category, code, detail);
          if (category == "AUTHENTICATION_ERROR"_L1) {
            clear_session = true;
          }
        }
      }
      else {
        result.json_object = json_document.object();
      }
    }
    else {
      result.error_code = ErrorCode::ParseError;
      result.error_message = json_parse_error.errorString();
    }
  }

  if (result.error_code != ErrorCode::APIError) {
    if (reply->error() != QNetworkReply::NoError) {
      result.error_code = ErrorCode::NetworkError;
      result.error_message = QStringLiteral("%1 (%2)").arg(reply->errorString(), QString::number(reply->error()));
    }
    else if (result.http_status_code != 200) {
      result.error_code = ErrorCode::HttpError;
      result.error_message = QStringLiteral("Received HTTP code %1").arg(result.http_status_code);
    }
  }

  // Several requests can be rejected with the same access token, only the first one clears the session, otherwise the next ones would stop the login it started, or clear the new access token.
  if ((reply->error() == QNetworkReply::AuthenticationRequiredError || clear_session) && reply->request().rawHeader("Authorization") == oauth_->authorization_header()) {
    oauth_->ClearSession();
  }

  return result;

}

// Returns true if a failed request should be sent again with a new access token, retried is set so it's only done once for each request.
bool OpenTidalCoverProvider::RetryWithNewAccessToken(const QNetworkReply *reply, bool &retried) const {

  // The access token is cleared when a request is rejected, so the request was sent with the current one when it failed for another reason.
  if (retried || reply->request().rawHeader("Authorization") == oauth_->authorization_header()) return false;

  // The request would wait in the queue when logging in failed.
  if (!oauth_->authenticated() && !login_in_progress_ && !LoginAllowed()) return false;

  retried = true;

  return true;

}

void OpenTidalCoverProvider::SendSearchRequest(SearchRequestPtr search_request) {

  QString query = search_request->artist;
  if (!search_request->album.isEmpty()) {
    if (!query.isEmpty()) query.append(u' ');
    query.append(search_request->album);
  }
  else if (!search_request->title.isEmpty()) {
    if (!query.isEmpty()) query.append(u' ');
    query.append(search_request->title);
  }

  QUrlQuery url_query;
  url_query.addQueryItem(u"countryCode"_s, u"US"_s);
  url_query.addQueryItem(u"limit"_s, QString::number(kSearchLimit));
  url_query.addQueryItem(u"include"_s, u"albums"_s);
  url_query.addQueryItem(u"filter[query]"_s, QString::fromUtf8(QUrl::toPercentEncoding(u'"' + query + u'"')));
  QUrl url(QLatin1String(kApiUrl) + "/searchResults"_L1);
  url.setQuery(url_query);
  QNetworkRequest network_request(url);
  network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
  network_request.setHeader(QNetworkRequest::ContentTypeHeader, QLatin1String(kContentTypeHeader));
  if (oauth_->authenticated()) {
    network_request.setRawHeader("Authorization", oauth_->authorization_header());
  }

  QNetworkReply *reply = network_->get(network_request);
  replies_ << reply;
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, search_request]() { HandleSearchReply(reply, search_request); });

}

void OpenTidalCoverProvider::HandleSearchReply(QNetworkReply *reply, SearchRequestPtr search_request) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  // The search was canceled, or finished when logging in failed.
  if (search_request->finished) return;

  QScopeGuard search_finished = qScopeGuard([this, search_request]() {
    if (search_request->albumcover_requests.isEmpty()) {
      FinishSearch(search_request);
    }
  });

  const JsonObjectResult json_object_result = ParseJsonObject(reply);
  if (!json_object_result.success()) {
    Error(json_object_result.error_message);
    // Try again after logging in, the search is not finished then.
    if (RetryWithNewAccessToken(reply, search_request->retried)) {
      search_finished.dismiss();
      search_requests_queue_.prepend(make_shared<QueuedSearchRequest>(search_request));
      if (!timer_flush_requests_->isActive()) {
        timer_flush_requests_->start();
      }
    }
    return;
  }
  const QJsonObject &json_object = json_object_result.json_object;
  if (!json_object.contains("included"_L1) || !json_object["included"_L1].isArray()) {
    return;
  }
  const QJsonArray array_included = json_object["included"_L1].toArray();
  if (array_included.isEmpty()) {
    return;
  }
  for (const QJsonValueConstRef &value : array_included) {
    if (!value.isObject()) {
      continue;
    }
    const QJsonObject object = value.toObject();
    const QString id = object["id"_L1].toString();
    const QString type = object["type"_L1].toString();
    if (type == "albums"_L1) {
      QString title;
      if (object.contains("attributes"_L1)) {
        const QJsonObject attributes = object["attributes"_L1].toObject();
        if (attributes.contains("title"_L1)) {
          title = attributes["title"_L1].toString();
        }
      }
      AddAlbumCoverRequest(search_request, id, title);
    }
  }

}

void OpenTidalCoverProvider::AddAlbumCoverRequest(SearchRequestPtr search_request, const QString &album_id, const QString &album_title) {

  AlbumCoverRequestPtr albumcover_request = make_shared<AlbumCoverRequest>(album_id, album_title);
  search_request->albumcover_requests << albumcover_request;
  albumcover_requests_queue_.enqueue(make_shared<QueuedAlbumCoverRequest>(search_request, albumcover_request));

  if (!timer_flush_requests_->isActive()) {
    timer_flush_requests_->start();
  }

}

// Takes the request for the search which has sent the fewest album cover requests, the first albums are the best matches.
OpenTidalCoverProvider::QueuedAlbumCoverRequestPtr OpenTidalCoverProvider::TakeNextAlbumCoverRequest() {

  const QQueue<QueuedAlbumCoverRequestPtr>::const_iterator it = std::min_element(albumcover_requests_queue_.constBegin(), albumcover_requests_queue_.constEnd(), [](const QueuedAlbumCoverRequestPtr &a, const QueuedAlbumCoverRequestPtr &b) { return a->search->albumcover_requests_sent < b->search->albumcover_requests_sent; });
  const QueuedAlbumCoverRequestPtr queued_albumcover_request = albumcover_requests_queue_.takeAt(std::distance(albumcover_requests_queue_.constBegin(), it));
  ++queued_albumcover_request->search->albumcover_requests_sent;

  return queued_albumcover_request;

}

void OpenTidalCoverProvider::SendAlbumCoverRequest(SearchRequestPtr search_request, AlbumCoverRequestPtr albumcover_request) {

  QUrlQuery url_query;
  url_query.addQueryItem(u"countryCode"_s, u"US"_s);
  QUrl url(QLatin1String(kApiUrl) + QStringLiteral("/albums/%1/relationships/coverArt").arg(albumcover_request->album_id));
  url.setQuery(url_query);
  QNetworkRequest network_request(url);
  network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
  network_request.setHeader(QNetworkRequest::ContentTypeHeader, QLatin1String(kContentTypeHeader));
  if (oauth_->authenticated()) {
    network_request.setRawHeader("Authorization", oauth_->authorization_header());
  }

  QNetworkReply *reply = network_->get(network_request);
  replies_ << reply;
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, search_request, albumcover_request]() { HandleAlbumCoverReply(reply, search_request, albumcover_request); });

}

void OpenTidalCoverProvider::HandleAlbumCoverReply(QNetworkReply *reply, SearchRequestPtr search_request, AlbumCoverRequestPtr albumcover_request) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  // The search was canceled, or finished when logging in failed.
  if (search_request->finished) return;

  QScopeGuard search_finished = qScopeGuard([this, search_request, albumcover_request]() {
    if (albumcover_request->artwork_requests.isEmpty()) {
      search_request->albumcover_requests.removeAll(albumcover_request);
    }
    if (search_request->albumcover_requests.isEmpty()) {
      FinishSearch(search_request);
    }
  });

  const JsonObjectResult json_object_result = ParseJsonObject(reply);
  if (!json_object_result.success()) {
    Error(json_object_result.error_message);
    // Try again after logging in, keep the request in the search, so the search is not finished before it.
    if (RetryWithNewAccessToken(reply, albumcover_request->retried)) {
      search_finished.dismiss();
      albumcover_requests_queue_.prepend(make_shared<QueuedAlbumCoverRequest>(search_request, albumcover_request));
      if (!timer_flush_requests_->isActive()) {
        timer_flush_requests_->start();
      }
    }
    return;
  }
  const QJsonObject &json_object = json_object_result.json_object;
  if (!json_object.contains("data"_L1) || !json_object["data"_L1].isArray()) {
    return;
  }
  const QJsonArray array_data = json_object["data"_L1].toArray();
  if (array_data.isEmpty()) {
    return;
  }
  for (const QJsonValueConstRef &value : array_data) {
    if (!value.isObject()) {
      continue;
    }
    const QJsonObject object = value.toObject();
    if (!object.contains("id"_L1) || !object.contains("type"_L1)) {
      continue;
    }
    const QString id = object["id"_L1].toString();
    const QString type = object["type"_L1].toString();
    if (type == "artworks"_L1) {
      AddArtworkRequest(search_request, albumcover_request, id);
    }
  }

}

void OpenTidalCoverProvider::AddArtworkRequest(SearchRequestPtr search_request, AlbumCoverRequestPtr albumcover_request, const QString &artwork_id) {

  ArtworkRequestPtr artwork_request = make_shared<ArtworkRequest>(artwork_id);
  albumcover_request->artwork_requests << artwork_request;
  artwork_requests_queue_.enqueue(make_shared<QueuedArtworkRequest>(search_request, albumcover_request, artwork_request));

  if (!timer_flush_requests_->isActive()) {
    timer_flush_requests_->start();
  }

}

void OpenTidalCoverProvider::SendArtworkRequest(SearchRequestPtr search_request, AlbumCoverRequestPtr albumcover_request, ArtworkRequestPtr artwork_request) {

  QUrlQuery url_query;
  url_query.addQueryItem(u"countryCode"_s, u"US"_s);
  QUrl url(QLatin1String(kApiUrl) + QLatin1String("/artworks/%1").arg(artwork_request->artwork_id));
  url.setQuery(url_query);
  QNetworkRequest network_request(url);
  network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
  network_request.setHeader(QNetworkRequest::ContentTypeHeader, QLatin1String(kContentTypeHeader));
  if (oauth_->authenticated()) {
    network_request.setRawHeader("Authorization", oauth_->authorization_header());
  }

  QNetworkReply *reply = network_->get(network_request);
  replies_ << reply;
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, search_request, albumcover_request, artwork_request]() { HandleArtworkReply(reply, search_request, albumcover_request, artwork_request); });

}

void OpenTidalCoverProvider::HandleArtworkReply(QNetworkReply *reply, SearchRequestPtr search_request, AlbumCoverRequestPtr albumcover_request, ArtworkRequestPtr artwork_request) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  // The search was canceled, or finished when logging in failed.
  if (search_request->finished) return;

  QScopeGuard search_finished = qScopeGuard([this, search_request, albumcover_request, artwork_request]() {
    albumcover_request->artwork_requests.removeAll(artwork_request);
    if (albumcover_request->artwork_requests.isEmpty()) {
      search_request->albumcover_requests.removeAll(albumcover_request);
    }
    if (search_request->albumcover_requests.isEmpty()) {
      FinishSearch(search_request);
    }
  });

  const JsonObjectResult json_object_result = ParseJsonObject(reply);
  if (!json_object_result.success()) {
    Error(json_object_result.error_message);
    // Try again after logging in, keep the request in the album cover request, so the search is not finished before it.
    if (RetryWithNewAccessToken(reply, artwork_request->retried)) {
      search_finished.dismiss();
      artwork_requests_queue_.prepend(make_shared<QueuedArtworkRequest>(search_request, albumcover_request, artwork_request));
      if (!timer_flush_requests_->isActive()) {
        timer_flush_requests_->start();
      }
    }
    return;
  }
  const QJsonObject &json_object = json_object_result.json_object;
  if (!json_object.contains("data"_L1) || !json_object["data"_L1].isObject()) {
    return;
  }
  const QJsonObject object_data = json_object["data"_L1].toObject();
  if (!object_data.contains("attributes"_L1) || !object_data["attributes"_L1].isObject()) {
    return;
  }
  const QJsonObject object_attributes = object_data["attributes"_L1].toObject();
  if (!object_attributes.contains("files"_L1) || !object_attributes["files"_L1].isArray()) {
    return;
  }
  const QJsonArray array_files = object_attributes["files"_L1].toArray();
  CoverProviderSearchResults results;
  int i = 0;
  for (const QJsonValueConstRef &value_file : array_files) {
    if (!value_file.isObject()) {
      continue;
    }
    const QJsonObject object_file = value_file.toObject();
    if (!object_file.contains("href"_L1) || !object_file["href"_L1].isString()) {
      continue;
    }
    if (!object_file.contains("meta"_L1) || !object_file["meta"_L1].isObject()) {
      continue;
    }
    const QString href = object_file["href"_L1].toString();
    const QJsonObject object_meta = object_file["meta"_L1].toObject();
    if (!object_meta.contains("width"_L1) || !object_meta.contains("height"_L1)) {
      continue;
    }
    const int width = object_meta["width"_L1].toInt();
    const int height = object_meta["height"_L1].toInt();
    const QUrl url(href);
    if (!url.isValid() || width < 640 || height < 640) continue;
    CoverProviderSearchResult cover_result;
    cover_result.artist = search_request->artist;
    cover_result.album = albumcover_request->album_title;
    cover_result.image_url = url;
    cover_result.image_size = QSize(width, height);
    cover_result.number = ++i;
    results << cover_result;
  }

  // The results are reported for each artwork, so the covers found are still used when the search reaches the time limit.
  if (!results.isEmpty()) {
    Q_EMIT SearchResults(search_request->id, results);
  }

}

void OpenTidalCoverProvider::FinishAllSearches() {

  // The album cover and artwork requests that are waiting to be sent, also the ones to try again after logging in, can't be sent either, so finish their searches.
  QList<SearchRequestPtr> search_requests;
  while (!search_requests_queue_.isEmpty()) {
    search_requests << search_requests_queue_.dequeue()->search;
  }
  while (!albumcover_requests_queue_.isEmpty()) {
    search_requests << albumcover_requests_queue_.dequeue()->search;
  }
  while (!artwork_requests_queue_.isEmpty()) {
    search_requests << artwork_requests_queue_.dequeue()->search;
  }

  for (const SearchRequestPtr &search_request : std::as_const(search_requests)) {
    search_request->albumcover_requests.clear();
    FinishSearch(search_request);
  }

  timer_flush_requests_->stop();

}

void OpenTidalCoverProvider::Error(const QString &error, const QVariant &debug) {

  qLog(Error) << "OpenTidal:" << error;
  if (debug.isValid()) qLog(Debug) << debug;

}
