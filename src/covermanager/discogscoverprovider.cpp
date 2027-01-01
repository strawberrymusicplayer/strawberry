/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2012, Martin Björklund <mbj4668@gmail.com>
 * Copyright 2016-2026, Jonas Kvinge <jonas@jkvinge.net>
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
#include <algorithm>
#include <iterator>

#include <QByteArray>
#include <QVariant>
#include <QQueue>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QUrlQuery>
#include <QTimer>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QJsonArray>
#include <QScopeGuard>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "constants/discogssettings.h"
#include "utilities/credentialsutils.h"
#include "albumcoverfetcher.h"
#include "jsoncoverprovider.h"
#include "discogscoverprovider.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {
constexpr char kSettingsGroup[] = "Discogs";
constexpr char kUrlSearch[] = "https://api.discogs.com/database/search";
constexpr int kRequestsDelay = 1000;

QString CompiledClientId() {
#ifdef DISCOGS_CLIENT_ID
  return Utilities::MaybeDecryptApiCredential(QStringLiteral(DISCOGS_CLIENT_ID));
#else
  return QString();
#endif
}

QString CompiledClientSecret() {
#ifdef DISCOGS_CLIENT_SECRET
  return Utilities::MaybeDecryptApiCredential(QStringLiteral(DISCOGS_CLIENT_SECRET));
#else
  return QString();
#endif
}
}  // namespace

DiscogsCoverProvider::DiscogsCoverProvider(const SharedPtr<NetworkAccessManager> network, QObject *parent)
    : JsonCoverProvider(u"Discogs"_s, false, false, 0.0, false, false, network, parent),
      timer_flush_requests_(new QTimer(this)) {

  timer_flush_requests_->setInterval(kRequestsDelay);
  timer_flush_requests_->setSingleShot(false);
  QObject::connect(timer_flush_requests_, &QTimer::timeout, this, &DiscogsCoverProvider::FlushRequests);

  DiscogsCoverProvider::ReloadSettings();

}

bool DiscogsCoverProvider::has_compiled_api_credentials() const {
#if defined(DISCOGS_CLIENT_ID) && defined(DISCOGS_CLIENT_SECRET)
  return true;
#else
  return false;
#endif
}

QString DiscogsCoverProvider::api_credentials_settings_group() const {
  return QLatin1String(kSettingsGroup);
}

QString DiscogsCoverProvider::api_credentials_use_custom_key() const {
  return QLatin1String(DiscogsSettings::kUseCustomApiCredentials);
}

QString DiscogsCoverProvider::api_credentials_id_key() const {
  return QLatin1String(DiscogsSettings::kClientId);
}

QString DiscogsCoverProvider::api_credentials_secret_key() const {
  return QLatin1String(DiscogsSettings::kClientSecret);
}

void DiscogsCoverProvider::ReloadSettings() {

  Settings s;
  s.beginGroup(QLatin1String(kSettingsGroup));
  const bool use_custom_api_credentials = !has_compiled_api_credentials() || s.value(DiscogsSettings::kUseCustomApiCredentials, false).toBool();
  client_id_ = use_custom_api_credentials ? s.value(DiscogsSettings::kClientId).toString() : CompiledClientId();
  client_secret_ = use_custom_api_credentials ? s.value(DiscogsSettings::kClientSecret).toString() : CompiledClientSecret();
  s.endGroup();

}

DiscogsCoverProvider::~DiscogsCoverProvider() {

  while (!replies_.isEmpty()) {
    QNetworkReply *reply = replies_.takeFirst();
    QObject::disconnect(reply, nullptr, this, nullptr);
    reply->abort();
    reply->deleteLater();
  }

  timer_flush_requests_->stop();
  queue_search_requests_.clear();
  queue_release_requests_.clear();
  requests_search_.clear();

}

bool DiscogsCoverProvider::StartSearch(const QString &artist, const QString &album, const QString &title, const int id) {

  Q_UNUSED(title);

  if (artist.isEmpty() || album.isEmpty()) return false;

  if (client_id_.isEmpty() || client_secret_.isEmpty()) {
    Error(tr("Missing Discogs client ID and/or client secret"));
    return false;
  }

  SharedPtr<DiscogsCoverSearchContext> search = make_shared<DiscogsCoverSearchContext>(id, artist, album);

  requests_search_.insert(search->id, search);
  queue_search_requests_.enqueue(search);

  if (!timer_flush_requests_->isActive()) {
    timer_flush_requests_->start();
  }

  return true;

}

void DiscogsCoverProvider::CancelSearch(const int id) {

  if (requests_search_.contains(id)) requests_search_.remove(id);

  // The requests are sent one at a time, the requests for the canceled search would otherwise still be sent before the requests for the next searches.
  queue_search_requests_.removeIf([id](const SharedPtr<DiscogsCoverSearchContext> &search) { return search->id == id; });
  queue_release_requests_.removeIf([id](const DiscogsCoverReleaseContext &release) { return release.search_id == id; });

  if (queue_release_requests_.isEmpty() && queue_search_requests_.isEmpty()) {
    timer_flush_requests_->stop();
  }

}

// Only one request is sent each second, and the searches have a time limit, so all searches are sent before the releases, and the searches take turns sending the requests for their releases.
void DiscogsCoverProvider::FlushRequests() {

  if (!queue_search_requests_.isEmpty()) {
    SendSearchRequest(queue_search_requests_.dequeue());
    return;
  }

  if (!queue_release_requests_.isEmpty()) {
    SendReleaseRequest(TakeNextReleaseRequest());
    return;
  }

  timer_flush_requests_->stop();

}

void DiscogsCoverProvider::SendSearchRequest(SharedPtr<DiscogsCoverSearchContext> search) {

  ParamList params = ParamList() << Param(u"format"_s, u"album"_s)
                                 << Param(u"artist"_s, search->artist.toLower())
                                 << Param(u"release_title"_s, search->album.toLower());

  switch (search->type) {
    case DiscogsCoverType::Master:
      params << Param(u"type"_s, u"master"_s);
      break;
    case DiscogsCoverType::Release:
      params << Param(u"type"_s, u"release"_s);
      break;
  }

  QNetworkReply *reply = CreateRequest(QUrl(QString::fromLatin1(kUrlSearch)), params);
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, search]() { HandleSearchReply(reply, search->id); });

}

QNetworkReply *DiscogsCoverProvider::CreateRequest(const QUrl &url, const ParamList &params) {

  const ParamList request_params = ParamList() << Param(u"key"_s, client_id_)
                                               << Param(u"secret"_s, client_secret_)
                                               << params;

  QUrlQuery url_query;
  for (const Param &param : request_params) {
    url_query.addQueryItem(QString::fromLatin1(QUrl::toPercentEncoding(param.first)), QString::fromLatin1(QUrl::toPercentEncoding(param.second)));
  }

  QUrl request_url(url);
  request_url.setQuery(url_query);

  QNetworkRequest network_request(request_url);
  network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
  QNetworkReply *reply = network_->get(network_request);
  replies_ << reply;

  return reply;

}

JsonBaseRequest::JsonObjectResult DiscogsCoverProvider::ParseJsonObject(QNetworkReply *reply) {

  if (reply->error() != QNetworkReply::NoError && reply->error() < 200) {
    return ReplyDataResult(ErrorCode::NetworkError, QStringLiteral("%1 (%2)").arg(reply->errorString(), QString::number(reply->error())));
  }

  JsonObjectResult result(ErrorCode::Success);
  result.network_error = reply->error();
  if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).isValid()) {
    result.http_status_code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  }

  const QByteArray data = reply->readAll();
  if (!data.isEmpty()) {
    QJsonParseError json_parse_error;
    const QJsonDocument json_document = QJsonDocument::fromJson(data, &json_parse_error);
    if (json_parse_error.error == QJsonParseError::NoError) {
      const QJsonObject json_object = json_document.object();
      if (json_object.contains("message"_L1)) {
        result.error_code = ErrorCode::APIError;
        result.error_message = json_object["message"_L1].toString();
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

  return result;

}

void DiscogsCoverProvider::HandleSearchReply(QNetworkReply *reply, const int id) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  if (!requests_search_.contains(id)) return;
  SharedPtr<DiscogsCoverSearchContext> search = requests_search_.value(id);

  QScopeGuard end_search = qScopeGuard([this, search]() { EndSearch(search); });

  const JsonObjectResult json_object_result = ParseJsonObject(reply);
  if (!json_object_result.success()) {
    Error(json_object_result.error_message);
    return;
  }

  const QJsonObject &json_object = json_object_result.json_object;
  if (json_object.isEmpty()) {
    return;
  }

  QJsonValue value_results;
  if (json_object.contains("results"_L1)) {
    value_results = json_object["results"_L1];
  }
  else if (json_object.contains("message"_L1)) {
    Error(json_object["message"_L1].toString());
    return;
  }
  else {
    Error(u"Json object is missing results."_s, json_object);
    return;
  }

  if (!value_results.isArray()) {
    Error(u"Missing results array."_s, value_results);
    return;
  }

  const QJsonArray array_results = value_results.toArray();
  for (const QJsonValue &value_result : array_results) {

    if (!value_result.isObject()) {
      Error(u"Invalid Json reply, results value is not a object."_s);
      continue;
    }
    const QJsonObject object_result = value_result.toObject();
    if (!object_result.contains("id"_L1) || !object_result.contains("title"_L1) || !object_result.contains("resource_url"_L1)) {
      Error(QStringLiteral("Invalid Json reply, results value object is missing ID, title or resource_url."), object_result);
      continue;
    }
    const quint64 release_id = static_cast<quint64>(object_result["id"_L1].toInt());
    const QUrl resource_url(object_result["resource_url"_L1].toString());
    QString title = object_result["title"_L1].toString();

    if (title.contains(" - "_L1)) {
      QStringList title_splitted = title.split(u" - "_s);
      if (title_splitted.count() == 2) {
        const QString artist = title_splitted.first();
        title = title_splitted.last();
        if (artist.compare(search->artist, Qt::CaseInsensitive) != 0 && title.compare(search->album, Qt::CaseInsensitive) != 0) continue;
      }
    }

    if (!resource_url.isValid()) continue;
    if (search->requests_release_.contains(release_id)) {
      continue;
    }
    StartReleaseRequest(search, release_id, resource_url);
  }

  // No master releases were found, so search the releases instead, the search is not finished until that one is.
  if (search->requests_release_.count() == 0 && search->type == DiscogsCoverType::Master) {
    end_search.dismiss();
    search->type = DiscogsCoverType::Release;
    queue_search_requests_.enqueue(search);
    if (!timer_flush_requests_->isActive()) {
      timer_flush_requests_->start();
    }
  }

}

void DiscogsCoverProvider::StartReleaseRequest(SharedPtr<DiscogsCoverSearchContext> search, const quint64 release_id, const QUrl &url) {

  DiscogsCoverReleaseContext release(search->id, release_id, url);
  search->requests_release_.insert(release_id, release);
  queue_release_requests_.enqueue(release);

  if (!timer_flush_requests_->isActive()) {
    timer_flush_requests_->start();
  }

}

// Takes the request for the search which has sent the fewest release requests, the first releases are the best matches.
DiscogsCoverProvider::DiscogsCoverReleaseContext DiscogsCoverProvider::TakeNextReleaseRequest() {

  const QQueue<DiscogsCoverReleaseContext>::const_iterator it = std::min_element(queue_release_requests_.constBegin(), queue_release_requests_.constEnd(), [this](const DiscogsCoverReleaseContext &a, const DiscogsCoverReleaseContext &b) { return requests_search_.value(a.search_id)->release_requests_sent < requests_search_.value(b.search_id)->release_requests_sent; });
  const DiscogsCoverReleaseContext release = queue_release_requests_.takeAt(std::distance(queue_release_requests_.constBegin(), it));
  ++requests_search_.value(release.search_id)->release_requests_sent;

  return release;

}

void DiscogsCoverProvider::SendReleaseRequest(const DiscogsCoverReleaseContext &release) {

  QNetworkReply *reply = CreateRequest(release.url);
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, release]() { HandleReleaseReply(reply, release.search_id, release.id); });

}

void DiscogsCoverProvider::HandleReleaseReply(QNetworkReply *reply, const int search_id, const quint64 release_id) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  if (!requests_search_.contains(search_id)) return;
  SharedPtr<DiscogsCoverSearchContext> search = requests_search_.value(search_id);

  if (!search->requests_release_.contains(release_id)) return;
  const DiscogsCoverReleaseContext &release = search->requests_release_.value(release_id);

  const QScopeGuard end_search = qScopeGuard([this, search, release]() { EndSearch(search, release.id); });

  const JsonObjectResult json_object_result = ParseJsonObject(reply);
  if (!json_object_result.success()) {
    Error(json_object_result.error_message);
    return;
  }

  const QJsonObject &json_object = json_object_result.json_object;
  if (json_object.isEmpty()) {
    return;
  }

  if (!json_object.contains("artists"_L1) || !json_object.contains("title"_L1)) {
    Error(u"Json reply object is missing artists or title."_s, json_object);
    return;
  }

  if (!json_object.contains("images"_L1)) {
    return;
  }

  const QJsonValue value_artists = json_object["artists"_L1];
  if (!value_artists.isArray()) {
    Error(u"Json reply object artists is not a array."_s, value_artists);
    return;
  }
  const QJsonArray array_artists = value_artists.toArray();
  int i = 0;
  QString artist;
  for (const QJsonValue &value_artist : array_artists) {
    if (!value_artist.isObject()) {
      Error(u"Invalid Json reply, atists array value is not a object."_s);
      continue;
    }
    const QJsonObject object_artist = value_artist.toObject();
    if (!object_artist.contains("name"_L1)) {
      Error(u"Invalid Json reply, artists array value object is missing name."_s, object_artist);
      continue;
    }
    artist = object_artist["name"_L1].toString();
    ++i;
    if (artist.compare(search->artist, Qt::CaseInsensitive) == 0) break;
  }

  if (artist.isEmpty()) {
    return;
  }
  if (i > 1 && artist.compare(search->artist, Qt::CaseInsensitive) != 0) artist = "Various artists"_L1;

  const QString album = json_object["title"_L1].toString();
  if (artist.compare(search->artist, Qt::CaseInsensitive) != 0 && album.compare(search->album, Qt::CaseInsensitive) != 0) {
    return;
  }

  const QJsonValue value_images = json_object["images"_L1];
  if (!value_images.isArray()) {
    Error(u"Json images is not an array."_s);
    return;
  }
  const QJsonArray array_images = value_images.toArray();

  if (array_images.isEmpty()) {
    Error(u"Invalid Json reply, images array is empty."_s);
    return;
  }

  for (const QJsonValue &value_image : array_images) {

    if (!value_image.isObject()) {
      Error(u"Invalid Json reply, images array value is not an object."_s);
      continue;
    }
    const QJsonObject obj_image = value_image.toObject();
    if (!obj_image.contains("type"_L1) || !obj_image.contains("resource_url"_L1) || !obj_image.contains("width"_L1) || !obj_image.contains("height"_L1)) {
      Error(u"Invalid Json reply, images array value object is missing type, resource_url, width or height."_s, obj_image);
      continue;
    }
    const QString type = obj_image["type"_L1].toString();
    if (type != "primary"_L1) {
      continue;
    }
    const int width = obj_image["width"_L1].toInt();
    const int height = obj_image["height"_L1].toInt();
    if (width < 300 || height < 300) continue;
    const float aspect_score = static_cast<float>(1.0) - static_cast<float>(std::max(width, height) - std::min(width, height)) / static_cast<float>(std::max(height, width));
    if (aspect_score < 0.85) continue;
    CoverProviderSearchResult result;
    result.artist = artist;
    result.album = album;
    result.image_url = QUrl(obj_image["resource_url"_L1].toString());
    if (result.image_url.isEmpty()) continue;
    search->results.append(result);
  }

  Q_EMIT SearchResults(search->id, search->results);
  search->results.clear();

}

void DiscogsCoverProvider::EndSearch(SharedPtr<DiscogsCoverSearchContext> search, const quint64 release_id) {

  if (search->requests_release_.contains(release_id)) {
    search->requests_release_.remove(release_id);
  }
  if (search->requests_release_.count() <= 0) {
    requests_search_.remove(search->id);
    Q_EMIT SearchFinished(search->id, search->results);
  }

  if (queue_release_requests_.isEmpty() && queue_search_requests_.isEmpty()) {
    timer_flush_requests_->stop();
  }

}

void DiscogsCoverProvider::Error(const QString &error, const QVariant &debug) {

  qLog(Error) << "Discogs:" << error;
  if (debug.isValid()) qLog(Debug) << debug;

}
