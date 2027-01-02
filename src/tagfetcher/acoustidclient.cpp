/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2019-2026, Jonas Kvinge <jonas@jkvinge.net>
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
#include <utility>

#include <QtGlobal>
#include <QPair>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QUrlQuery>
#include <QtAlgorithms>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QJsonParseError>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTimer>
#include <QJsonObject>
#include <QJsonValue>

#include "includes/shared_ptr.h"
#include "utilities/credentialsutils.h"
#include "core/logging.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "network/networktimeouts.h"
#include "constants/timeconstants.h"
#include "constants/acoustidsettings.h"

#include "acoustidclient.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr char kUrl[] = "https://api.acoustid.org/v2/lookup";
constexpr int kDefaultTimeout = 5000;  // msec
// AcoustID allows 3 requests per second.
constexpr int kRequestsDelay = 400;  // msec
// The error codes of AcoustID, see https://github.com/acoustid/acoustid-server/blob/main/acoustid/api/errors.py
constexpr int kErrorInvalidUserApiKey = 6;
constexpr int kErrorUserKeyRequired = 21;

QString CompiledApiKey() {
#ifdef ACOUSTID_API_KEY
  return Utilities::MaybeDecryptApiCredential(QStringLiteral(ACOUSTID_API_KEY));
#else
  return QString();
#endif
}

QString ApiKey() {

  Settings s;
  s.beginGroup(QLatin1String(AcoustidSettings::kSettingsGroup));
  const bool use_custom_api_key = !AcoustidClient::HasCompiledApiKey() || s.value(AcoustidSettings::kUseCustomAppApiKey, false).toBool();
  const QString api_key = use_custom_api_key ? s.value(AcoustidSettings::kAppApiKey).toString() : CompiledApiKey();
  s.endGroup();

  return api_key;

}

QString UserApiKey() {

  Settings s;
  s.beginGroup(QLatin1String(AcoustidSettings::kSettingsGroup));
  const QString user_api_key = s.value(AcoustidSettings::kUserApiKey).toString().trimmed();
  s.endGroup();

  return user_api_key;

}

// A server error message could echo back what the request sent, so the keys and fingerprint of that request are removed from anything shown or logged.
// The values the request was sent with are passed in, not read from the settings again: after a key is rotated in the settings, the old key in a request which is still running must still be redacted.
// The keys currently in the settings are redacted too, in case a message contains one of those instead.
QString RedactSecrets(QString text, const QStringList &secrets) {

  // Case-insensitive: a server can echo a key back in another case, for example lowercased as part of a hostname, and it is still readable then.
  for (const QString &secret : secrets) {
    if (!secret.isEmpty()) text.replace(secret, u"[redacted]"_s, Qt::CaseInsensitive);
  }
  for (const QString &key : {ApiKey(), UserApiKey()}) {
    if (!key.isEmpty()) text.replace(key, u"[redacted]"_s, Qt::CaseInsensitive);
  }
  return text;

}

// The values to redact for a request, also in the percent-encoded form they are sent in, which a server could echo back as sent.
QStringList SecretsToRedact(const QStringList &values) {

  QStringList secrets;
  for (const QString &value : values) {
    if (value.isEmpty()) continue;
    secrets << value;
    const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(value));
    if (encoded != value) secrets << encoded;
  }
  return secrets;

}

}  // namespace

// Was an API key compiled in (i.e. was ACOUSTID_API_KEY defined)? Used by AcoustidSettingsPage to decide whether to show the "use custom API key" checkbox.
bool AcoustidClient::HasCompiledApiKey() {
#ifdef ACOUSTID_API_KEY
  return true;
#else
  return false;
#endif
}

AcoustidClient::AcoustidClient(SharedPtr<NetworkAccessManager> network, QObject *parent)
    : QObject(parent),
      network_(network),
      timeouts_(new NetworkTimeouts(kDefaultTimeout, this)),
      timer_flush_requests_(new QTimer(this)) {

  timer_flush_requests_->setInterval(kRequestsDelay);
  timer_flush_requests_->setSingleShot(true);
  QObject::connect(timer_flush_requests_, &QTimer::timeout, this, &AcoustidClient::FlushRequests);

}

AcoustidClient::~AcoustidClient() {

  CancelAll();

}

// Network requests will be aborted after this interval.
void AcoustidClient::SetTimeout(const int msec) { timeouts_->SetTimeout(msec); }

// Starts a request and returns immediately.  Finished() will be emitted later with the same ID.
// AcoustID allows 3 requests per second, so the requests are queued and sent one at a time with a delay.
// Returns false (and sets error) without starting anything if no AcoustID client API key or no user API key is configured.
bool AcoustidClient::Start(const int id, const QString &fingerprint, const int duration_msec, QString &error) {

  const QString api_key = ApiKey();
  if (api_key.isEmpty()) {
    error = tr("Missing AcoustID API key");
    return false;
  }

  const QString user_api_key = UserApiKey();
  if (user_api_key.isEmpty()) {
    error = tr("Missing AcoustID user API key. Add your own AcoustID user API key in the AcoustID settings.");
    return false;
  }

  using Param = QPair<QString, QString>;
  using ParamList = QList<Param>;

  const qint64 duration_secs = std::max(1LL, duration_msec / kMsecPerSec);

  const ParamList params = ParamList() << Param(u"format"_s, u"json"_s)
                                       << Param(u"client"_s, api_key)
                                       << Param(u"user"_s, user_api_key)
                                       << Param(u"duration"_s, QString::number(duration_secs))
                                       << Param(u"meta"_s, u"recordingids+sources"_s)
                                       << Param(u"fingerprint"_s, fingerprint);

  QUrlQuery url_query;
  url_query.setQueryItems(params);
  qLog(Debug) << "AcoustID request ID" << id << "duration(s)" << duration_secs << "fingerprint length" << fingerprint.size();

  // A request with the same ID replaces the previous one.
  Cancel(id);
  pending_requests_.enqueue(PendingRequest{id, url_query.toString(QUrl::FullyEncoded).toUtf8(), SecretsToRedact({api_key, user_api_key, fingerprint})});

  // The timer is active for the delay after the last request was sent.
  if (!timer_flush_requests_->isActive()) {
    FlushRequests();
  }

  return true;

}

void AcoustidClient::FlushRequests() {

  if (pending_requests_.isEmpty()) return;

  const PendingRequest pending_request = pending_requests_.dequeue();
  const int id = pending_request.id;

  QNetworkRequest network_request(QUrl(QString::fromLatin1(kUrl)));
  // The body contains the client and user API keys, so only redirects to the same server are followed, the keys are not sent to another server, and the reply is neither loaded from nor saved in the cache.
  network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
  network_request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
  network_request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
  network_request.setHeader(QNetworkRequest::ContentTypeHeader, u"application/x-www-form-urlencoded"_s);
  QNetworkReply *reply = network_->post(network_request, pending_request.data);
  const QStringList secrets = pending_request.secrets;
  NetworkAccessManager::HandleRedirects(reply, [secrets](const QString &text) { return RedactSecrets(text, secrets); });
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, id, secrets]() { RequestFinished(reply, id, secrets); });
  requests_[id] = reply;

  timeouts_->AddReply(reply);

  // Wait before sending the next request, also when it's started later.
  timer_flush_requests_->start();

}

// Cancels the request with the given ID.  Finished() will never be emitted for that ID.  Does nothing if there is no request with the given ID.
void AcoustidClient::Cancel(const int id) {

  pending_requests_.removeIf([id](const PendingRequest &pending_request) { return pending_request.id == id; });

  if (requests_.contains(id)) {
    QNetworkReply *reply = requests_.take(id);
    QObject::disconnect(reply, nullptr, this, nullptr);
    reply->abort();
    reply->deleteLater();
  }

}

// Cancels all requests.  Finished() will never be emitted for any pending requests.
void AcoustidClient::CancelAll() {

  // The timer is kept active, so a new request is still sent after the delay.
  pending_requests_.clear();

  const QList<QNetworkReply*> replies = requests_.values();
  requests_.clear();
  for (QNetworkReply *reply : replies) {
    QObject::disconnect(reply, nullptr, this, nullptr);
    reply->abort();
    reply->deleteLater();
  }

}

namespace {
// Struct used when extracting results in RequestFinished
struct IdSource {
  IdSource(const QString &id, const int source) : id_(id), nb_sources_(source) {}

  bool operator<(const IdSource &other) const {
    // We want the items with more sources to be at the beginning of the list
    return nb_sources_ > other.nb_sources_;
  }

  QString id_;
  int nb_sources_;
};

}  // namespace

void AcoustidClient::RequestFinished(QNetworkReply *reply, const int request_id, const QStringList &secrets) {

  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();
  requests_.remove(request_id);

  const int http_status_code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  const QByteArray data = reply->readAll();

  QString api_error_message;
  int api_error_code = 0;
  QJsonObject json_object;
  // The response body is not logged, it could contain a key echoed back by the server.
  if (!data.isEmpty()) {
    QJsonParseError parse_error;
    const QJsonDocument json_document = QJsonDocument::fromJson(data, &parse_error);
    if (parse_error.error == QJsonParseError::NoError) {
      json_object = json_document.object();
      const QString status = json_object["status"_L1].toString();
      if (status != "ok"_L1) {
        if (json_object["error"_L1].isObject()) {
          const QJsonObject error_object = json_object["error"_L1].toObject();
          api_error_code = error_object["code"_L1].toInt();
          const QString api_error_text = error_object["message"_L1].toString();
          const QString api_error_name = error_object["name"_L1].toString();
          if (api_error_code == kErrorUserKeyRequired || api_error_code == kErrorInvalidUserApiKey || api_error_name.contains(u"user_key_required"_s, Qt::CaseInsensitive) || api_error_text.contains(u"user_key_required"_s, Qt::CaseInsensitive)) {
            // Missing or rejected user API key: say what to fix instead of surfacing the raw API error.
            api_error_message = tr("AcoustID rejected the lookup because the user API key is missing or invalid. Check your AcoustID user API key in the AcoustID settings.");
          }
          else if (!api_error_text.isEmpty()) {
            api_error_message = RedactSecrets(QStringLiteral("%1 (%2)").arg(api_error_text, QString::number(api_error_code)), secrets);
          }
        }
        else if (json_object["error"_L1].isString()) {
          api_error_message = RedactSecrets(json_object["error"_L1].toString(), secrets);
        }
        if (api_error_message.isEmpty()) {
          api_error_message = RedactSecrets(status, secrets);
        }
      }
    }
    else if (reply->error() == QNetworkReply::NoError && http_status_code == 200) {
      Q_EMIT Finished(request_id, QStringList(), RedactSecrets(parse_error.errorString(), secrets));
      return;
    }
  }

  if (reply->error() != QNetworkReply::NoError || http_status_code != 200) {
    QString error_message = api_error_message;
    if (error_message.isEmpty()) {
      if (reply->error() == QNetworkReply::NoError) {
        error_message = QStringLiteral("Received HTTP code %1").arg(http_status_code);
      }
      else {
        error_message = NetworkAccessManager::NetworkErrorString(reply);
      }
    }
    // Redact the final message before it is logged or shown, whatever part of it came from the server or the network error.
    error_message = RedactSecrets(error_message, secrets);
    qLog(Error) << "AcoustID request ID" << request_id << "failed, HTTP" << http_status_code << "API error" << api_error_code << "response bytes" << data.size() << error_message;
    Q_EMIT Finished(request_id, QStringList(), error_message);
    return;
  }

  if (json_object.isEmpty()) {
    Q_EMIT Finished(request_id, QStringList(), u"Empty response from AcoustID"_s);
    return;
  }

  const QString status = json_object["status"_L1].toString();
  if (status != "ok"_L1) {
    const QString status_error = api_error_message.isEmpty() ? RedactSecrets(status, secrets) : api_error_message;
    qLog(Warning) << "AcoustID request ID" << request_id << "status not ok, HTTP" << http_status_code << "API error" << api_error_code << "response bytes" << data.size() << RedactSecrets(status_error, secrets);
    Q_EMIT Finished(request_id, QStringList(), status_error);
    return;
  }

  // Get the results:
  // -in a first step, gather ids and their corresponding number of sources
  // -then sort results by number of sources (the results are originally
  //  unsorted but results with more sources are likely to be more accurate)
  // -keep only the ids, as sources where useful only to sort the results
  const QJsonArray json_results = json_object["results"_L1].toArray();

  // List of <id, nb of sources> pairs
  QList<IdSource> id_source_list;

  for (const QJsonValue &v : json_results) {
    const QJsonObject r = v.toObject();
    if (!r["recordings"_L1].isUndefined()) {
      const QJsonArray json_recordings = r["recordings"_L1].toArray();
      for (const QJsonValue &recording : json_recordings) {
        const QJsonObject o = recording.toObject();
        if (!o["id"_L1].isUndefined()) {
          id_source_list << IdSource(o["id"_L1].toString(), o["sources"_L1].toInt());
        }
      }
    }
  }

  std::stable_sort(id_source_list.begin(), id_source_list.end());

  QStringList id_list;
  id_list.reserve(id_source_list.count());
  for (const IdSource &is : std::as_const(id_source_list)) {
    id_list << is.id_;
  }

  qLog(Debug) << "AcoustID request ID" << request_id << "returned" << id_list.count() << "recording id(s)";

  Q_EMIT Finished(request_id, id_list);

}
