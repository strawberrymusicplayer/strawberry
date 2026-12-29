/*
 * Strawberry Music Player
 * Copyright 2025-2026, Strawberry Music Player contributors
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

#include <QtGlobal>
#include <QObject>
#include <QByteArray>
#include <QList>
#include <QString>
#include <QUrl>
#include <QUrlQuery>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QSslError>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>

#include "includes/shared_ptr.h"
#include "core/networkaccessmanager.h"
#include "plexservice.h"
#include "plexbaserequest.h"

using namespace Qt::Literals::StringLiterals;

PlexBaseRequest::PlexBaseRequest(PlexService *service, const SharedPtr<NetworkAccessManager> network, QObject *parent)
    : QObject(parent),
      service_(service),
      network_(network),
      server_url_(service->server_url()),
      server_machine_identifier_(service->server_machine_identifier()),
      token_(service->server_token()) {}

QUrl PlexBaseRequest::CreateUrl(const QString &ressource_path, const ParamList &params_provided) const {

  QUrlQuery url_query;
  for (const Param &param : params_provided) {
    url_query.addQueryItem(QString::fromLatin1(QUrl::toPercentEncoding(param.first)), QString::fromLatin1(QUrl::toPercentEncoding(param.second)));
  }

  QUrl url(server_url());
  url.setPath(url.path() + ressource_path);
  url.setQuery(url_query);

  return url;

}

QNetworkRequest PlexBaseRequest::CreateNetworkRequest(const QUrl &url) const {

  QNetworkRequest network_request(url);

  if (url.scheme() == "https"_L1 && !verify_certificate()) {
    QSslConfiguration sslconfig = QSslConfiguration::defaultConfiguration();
    sslconfig.setPeerVerifyMode(QSslSocket::VerifyNone);
    network_request.setSslConfiguration(sslconfig);
  }

  network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
  network_request.setTransferTimeout(QNetworkRequest::DefaultTransferTimeoutConstant);
  network_request.setRawHeader("X-Plex-Client-Identifier", client_id().toUtf8());
  network_request.setRawHeader("X-Plex-Token", token().toUtf8());

  return network_request;

}

QNetworkReply *PlexBaseRequest::CreateGetRequest(const QString &ressource_path, const ParamList &params_provided) const {

  QNetworkRequest network_request = CreateNetworkRequest(CreateUrl(ressource_path, params_provided));
  network_request.setRawHeader("Accept", "application/json");

  QNetworkReply *reply = network_->get(network_request);
  QObject::connect(reply, &QNetworkReply::sslErrors, this, &PlexBaseRequest::HandleSSLErrors);

  return reply;

}

// Requests an image from the server, the token is sent in a header, so it's not part of the URL.
QNetworkReply *PlexBaseRequest::CreateImageRequest(const QUrl &url) const {

  QNetworkRequest network_request = CreateNetworkRequest(url);
  // The token is sent in a header, don't send it to another server.
  network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);

  // SSL errors are not reported as errors of the request, covers are optional, the failed reply is only logged, the certificate is still verified.
  return network_->get(network_request);

}

void PlexBaseRequest::HandleSSLErrors(const QList<QSslError> &ssl_errors) {

  for (const QSslError &ssl_error : ssl_errors) {
    Error(ssl_error.errorString());
  }

}

JsonBaseRequest::JsonObjectResult PlexBaseRequest::ParseJsonObject(QNetworkReply *reply) {

  if (reply->error() != QNetworkReply::NoError && reply->error() < 200) {
    return JsonObjectResult(ErrorCode::NetworkError, QStringLiteral("%1 (%2)").arg(reply->errorString(), QString::number(reply->error())));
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
      if (json_object.contains("MediaContainer"_L1) && json_object["MediaContainer"_L1].isObject()) {
        result.json_object = json_object["MediaContainer"_L1].toObject();
      }
      else {
        result.json_object = json_object;
      }
    }
    else {
      result.error_code = ErrorCode::ParseError;
      result.error_message = json_parse_error.errorString();
    }
  }

  if (result.error_code == ErrorCode::Success) {
    if (reply->error() != QNetworkReply::NoError) {
      result.error_code = ErrorCode::NetworkError;
      result.error_message = QStringLiteral("%1 (%2)").arg(reply->errorString(), QString::number(reply->error()));
    }
    else if (result.http_status_code < 200 || result.http_status_code > 299) {
      result.error_code = ErrorCode::HttpError;
      result.error_message = QStringLiteral("Received HTTP code %1").arg(result.http_status_code);
    }
  }

  return result;

}
