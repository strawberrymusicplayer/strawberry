/*
 * Strawberry Music Player
 * Copyright 2019-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <utility>

#include <QtGlobal>
#include <QObject>
#include <QByteArray>
#include <QList>
#include <QString>
#include <QVariant>
#include <QUrl>
#include <QUrlQuery>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QSslError>
#include <QCryptographicHash>
#include <QJsonValue>
#include <QJsonDocument>
#include <QJsonObject>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/database.h"
#include "core/song.h"
#include "core/urlhandlers.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "utilities/urlutils.h"
#include "credentialsmanager/credentialsmanager.h"
#include "utilities/randutils.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmodel.h"
#include "subsonicservice.h"
#include "subsonicurlhandler.h"
#include "subsonicrequest.h"
#include "subsonicscrobblerequest.h"
#include "constants/subsonicsettings.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

const Song::Source SubsonicService::kSource = Song::Source::Subsonic;
const char *SubsonicService::kClientName = "Strawberry";
const char *SubsonicService::kApiVersion = "1.11.0";

namespace {
constexpr char kSongsTable[] = "subsonic_songs";
constexpr int kMaxRedirects = 3;
}  // namespace

SubsonicService::SubsonicService(const SharedPtr<TaskManager> task_manager,
                                 const SharedPtr<Database> database,
                                 const SharedPtr<NetworkAccessManager> network,
                                 const SharedPtr<CredentialsManager> credentials_manager,
                                 const SharedPtr<UrlHandlers> url_handlers,
                                 const SharedPtr<AlbumCoverLoader> albumcover_loader,
                                 QObject *parent)
    : StreamingService(Song::Source::Subsonic, u"Subsonic"_s, u"subsonic"_s, QLatin1String(SubsonicSettings::kSettingsGroup), parent),
      network_(network),
      credentials_manager_(credentials_manager),
      url_handler_(new SubsonicUrlHandler(this)),
      collection_backend_(nullptr),
      collection_model_(nullptr),
      http2_(false),
      verify_certificate_(true),
      download_album_covers_(true),
      use_album_id_for_album_covers_(false),
      auth_method_(SubsonicSettings::AuthMethod::MD5),
      ping_redirects_(0),
      pending_get_songs_(false),
      pending_ping_(false) {

  url_handlers->Register(url_handler_);

  collection_backend_ = make_shared<CollectionBackend>();
  collection_backend_->moveToThread(database->thread());
  collection_backend_->Init(database, task_manager, Song::Source::Subsonic, QLatin1String(kSongsTable));
  collection_model_ = new CollectionModel(collection_backend_, albumcover_loader, this);

  SubsonicService::ReloadSettings();

}

SubsonicService::~SubsonicService() {

  while (!replies_.isEmpty()) {
    QNetworkReply *reply = replies_.takeFirst();
    QObject::disconnect(reply, nullptr, this, nullptr);
    if (reply->isRunning()) reply->abort();
    reply->deleteLater();
  }

}

SharedPtr<CollectionBackend> SubsonicService::collection_backend() const {
  return collection_backend_;
}

CollectionModel *SubsonicService::collection_model() const {
  return collection_model_;
}

CollectionFilter *SubsonicService::collection_filter_model() const {
  return collection_model_->filter();
}

SharedPtr<CollectionBackend> SubsonicService::songs_collection_backend() {
  return collection_backend_;
}

CollectionModel *SubsonicService::songs_collection_model() {
  return collection_model_;
}

CollectionFilter *SubsonicService::songs_collection_filter_model() {
  return collection_model_->filter();
}

void SubsonicService::Exit() {

  QObject::connect(&*collection_backend_, &CollectionBackend::ExitFinished, this, &SubsonicService::ExitFinished);
  collection_backend_->ExitAsync();

}

void SubsonicService::ReloadSettings() {

  Settings s;
  s.beginGroup(SubsonicSettings::kSettingsGroup);

  const QUrl previous_server_url = server_url_;
  const QString previous_username = username_;
  server_url_ = s.value(SubsonicSettings::kUrl).toUrl();
  username_ = s.value(SubsonicSettings::kUsername).toString();
  const bool enabled = s.value(SubsonicSettings::kEnabled, SubsonicSettings::kDefaultEnabled).toBool();
  const bool configured = enabled && server_url_.isValid() && !username_.isEmpty();
  const bool account_changed = server_url_ != previous_server_url || username_ != previous_username;

  // A running collection refresh can't continue with another server or user, or without a password, it's stopped instead of sending the next requests with the cleared password.
  if (songs_request_ && (account_changed || !configured)) {
    StopSongsRequest(tr("The Subsonic settings were changed while the collection was refreshed."));
  }

  // Ignore replies from a previous reload.
  if (migrate_password_reply_) {
    QObject::disconnect(&*migrate_password_reply_, nullptr, this, nullptr);
    migrate_password_reply_.reset();
  }
  const bool password_was_loading = password_loading();
  if (read_password_reply_) {
    QObject::disconnect(&*read_password_reply_, nullptr, this, nullptr);
    read_password_reply_.reset();
  }

  // Migrate the password from the settings file to the credentials manager.
  // The old password is removed from the settings file when it is saved, if saving fails it is kept and migrated next time.
  QString settings_password;
  if (s.contains(SubsonicSettings::kPassword)) {
    settings_password = QString::fromUtf8(QByteArray::fromBase64(s.value(SubsonicSettings::kPassword).toByteArray()));
    if (settings_password.isEmpty()) {
      s.remove(SubsonicSettings::kPassword);
    }
    else {
      migrate_password_reply_ = credentials_manager_->SavePasswordAsync(QLatin1String(SubsonicSettings::kCredentialsService), settings_password);
      QObject::connect(&*migrate_password_reply_, &CredentialsReply::Finished, this, &SubsonicService::MigratePasswordFinished);
    }
  }

  if (!configured) {
    password_.clear();
  }
  else if (!settings_password.isEmpty()) {
    password_ = settings_password;
  }
  // Only read the password when Subsonic is configured, since reading it can show a keyring password prompt.
  else {
    // The current password is kept until the password is read, requests which are already running, like a collection refresh, would otherwise send an empty password when the settings are applied.
    // It's only kept for the same server and user, since requests with the new server URL would send the password for the previous server to it.
    if (account_changed) {
      password_.clear();
    }
    read_password_reply_ = credentials_manager_->ReadPasswordAsync(QLatin1String(SubsonicSettings::kCredentialsService));
    QObject::connect(&*read_password_reply_, &CredentialsReply::Finished, this, &SubsonicService::ReadPasswordFinished);
  }

  // Held requests were waiting for the previous read, release them if the password is not read again.
  if (password_was_loading && !password_loading()) {
    PasswordLoadFinished();
  }

  http2_ = s.value(SubsonicSettings::kHTTP2, SubsonicSettings::kDefaultHTTP2).toBool();
  verify_certificate_ = s.value(SubsonicSettings::kVerifyCertificate, SubsonicSettings::kDefaultVerifyCertificate).toBool();
  download_album_covers_ = s.value(SubsonicSettings::kDownloadAlbumCovers, SubsonicSettings::kDefaultDownloadAlbumCovers).toBool();
  use_album_id_for_album_covers_ = s.value(SubsonicSettings::kUseAlbumIdForAlbumCovers, SubsonicSettings::kDefaultUseAlbumIdForAlbumCovers).toBool();
  auth_method_ = static_cast<SubsonicSettings::AuthMethod>(s.value(SubsonicSettings::kAuthMethod, static_cast<int>(SubsonicSettings::kDefaultAuthMethod)).toInt());

  s.endGroup();

}

void SubsonicService::MigratePasswordFinished() {

  if (!migrate_password_reply_ || sender() != &*migrate_password_reply_) return;

  if (migrate_password_reply_->success()) {
    Settings s;
    s.beginGroup(SubsonicSettings::kSettingsGroup);
    s.remove(SubsonicSettings::kPassword);
    s.endGroup();
  }

  migrate_password_reply_.reset();

}

void SubsonicService::ReadPasswordFinished() {

  if (!read_password_reply_ || sender() != &*read_password_reply_) return;

  if (read_password_reply_->success()) {
    password_ = read_password_reply_->password();
  }
  else {
    password_.clear();
  }

  read_password_reply_.reset();

  // A collection refresh which was kept running while the password was read again can't continue without a password.
  if (songs_request_ && password_.isEmpty()) {
    StopSongsRequest(tr("Missing username or password."));
  }

  PasswordLoadFinished();

}

void SubsonicService::PasswordLoadFinished() {

  // Run the requests that were held while the password was loading.
  if (pending_ping_) {
    pending_ping_ = false;
    SendPing();
  }

  if (pending_get_songs_) {
    pending_get_songs_ = false;
    GetSongs();
  }

  const QList<PendingScrobble> pending_scrobbles = pending_scrobbles_;
  pending_scrobbles_.clear();
  for (const PendingScrobble &pending_scrobble : pending_scrobbles) {
    Scrobble(pending_scrobble.song_id, pending_scrobble.submission, pending_scrobble.time);
  }

  Q_EMIT PasswordLoaded();

}

void SubsonicService::SendPing() {

  if (password_loading()) {
    pending_ping_ = true;
    return;
  }

  SendPingWithCredentials(server_url_, username_, password_, auth_method_, http2_, verify_certificate_);

}

void SubsonicService::SendPingWithCredentials(QUrl url, const QString &username, const QString &password, const SubsonicSettings::AuthMethod auth_method, const bool http2, const bool verify_certificate, const bool redirect) {

  if (!redirect) {
    ping_redirects_ = 0;
  }

  using Param = QPair<QString, QString>;
  using ParamList = QList<Param>;

  ParamList params = ParamList() << Param(u"c"_s, QLatin1String(kClientName))
                                 << Param(u"v"_s, QLatin1String(kApiVersion))
                                 << Param(u"f"_s, u"json"_s)
                                 << Param(u"u"_s, username);

  if (auth_method == SubsonicSettings::AuthMethod::Hex) {
    params << Param(u"p"_s, u"enc:"_s + QString::fromLatin1(password.toUtf8().toHex()));
  }
  else {
    const QString salt = Utilities::CryptographicRandomString(20);
    QCryptographicHash md5(QCryptographicHash::Md5);
    md5.addData(password.toUtf8());
    md5.addData(salt.toUtf8());
    params << Param(u"s"_s, salt);
    params << Param(u"t"_s, QString::fromLatin1(md5.result().toHex()));
  }

  QUrlQuery url_query(url.query());
  for (const Param &param : std::as_const(params)) {
    url_query.addQueryItem(QString::fromLatin1(QUrl::toPercentEncoding(param.first)), QString::fromLatin1(QUrl::toPercentEncoding(param.second)));
  }

  if (!redirect) {
    if (!url.path().isEmpty() && url.path().right(1) == u'/') {
      url.setPath(url.path() + "rest/ping.view"_L1);
    }
    else {
      url.setPath(url.path() + "/rest/ping.view"_L1);
    }
  }

  url.setQuery(url_query);

  QNetworkRequest network_request(url);

  if (url.scheme() == "https"_L1 && !verify_certificate) {
    QSslConfiguration sslconfig = QSslConfiguration::defaultConfiguration();
    sslconfig.setPeerVerifyMode(QSslSocket::VerifyNone);
    network_request.setSslConfiguration(sslconfig);
  }

  network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
  network_request.setHeader(QNetworkRequest::ContentTypeHeader, u"application/x-www-form-urlencoded"_s);
  network_request.setAttribute(QNetworkRequest::Http2AllowedAttribute, http2);
  network_request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
  network_request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);

  errors_.clear();
  QNetworkReply *reply = network_->get(network_request);
  replies_ << reply;
  QObject::connect(reply, &QNetworkReply::sslErrors, this, &SubsonicService::HandlePingSSLErrors);
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, url, username, password, auth_method, http2, verify_certificate]() { HandlePingReply(reply, url, username, password, auth_method, http2, verify_certificate); });

  // qLog(Debug) << "Subsonic: Sending request" << url << url.query();

}

void SubsonicService::HandlePingSSLErrors(const QList<QSslError> &ssl_errors) {

  for (const QSslError &ssl_error : ssl_errors) {
    errors_ += ssl_error.errorString();
  }

}

void SubsonicService::HandlePingReply(QNetworkReply *reply, const QUrl &url, const QString &username, const QString &password, const SubsonicSettings::AuthMethod auth_method, const bool http2, const bool verify_certificate) {

  Q_UNUSED(url);

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  if (reply->error() != QNetworkReply::NoError || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
    if (reply->error() != QNetworkReply::NoError && reply->error() < 200) {
      // This is a network error, there is nothing more to do.
      PingError(QStringLiteral("%1 (%2)").arg(Utilities::RedactUrls(reply->errorString(), reply->url()), QString::number(reply->error())));
      return;
    }
    else {

      // Check for a valid redirect first.
      if (
          (
          reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 301 ||
          reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 302 ||
          reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 307
          )
          &&
          ping_redirects_ <= kMaxRedirects
      )
      {
        QUrl redirect_url = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
        if (!redirect_url.isEmpty()) {
          ++ping_redirects_;
          qLog(Debug) << "Redirecting ping request to" << redirect_url.toString(QUrl::RemoveQuery);
          SendPingWithCredentials(redirect_url, username, password, auth_method, http2, verify_certificate, true);
          return;
        }
      }

      // See if there is Json data containing "error" - then use that instead.
      const QByteArray data = reply->readAll();
      QJsonParseError parse_error;
      QJsonDocument json_doc = QJsonDocument::fromJson(data, &parse_error);
      if (parse_error.error == QJsonParseError::NoError && !json_doc.isEmpty() && json_doc.isObject()) {
        QJsonObject json_obj = json_doc.object();
        if (!json_obj.isEmpty() && json_obj.contains("error"_L1)) {
          QJsonValue json_error = json_obj["error"_L1];
          if (json_error.isObject()) {
            json_obj = json_error.toObject();
            if (!json_obj.isEmpty() && json_obj.contains("code"_L1) && json_obj.contains("message"_L1)) {
              int code = json_obj["code"_L1].toInt();
              QString message = json_obj["message"_L1].toString();
              errors_ << QStringLiteral("%1 (%2)").arg(message, QString::number(code));
            }
          }
        }
      }
      if (errors_.isEmpty()) {
        if (reply->error() != QNetworkReply::NoError) {
          errors_ << QStringLiteral("%1 (%2)").arg(Utilities::RedactUrls(reply->errorString(), reply->url()), QString::number(reply->error()));
        }
        else {
          errors_ << QStringLiteral("Received HTTP code %1").arg(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt());
        }
      }
      PingError();
      return;
    }
  }

  errors_.clear();

  QByteArray data(reply->readAll());

  QJsonParseError json_error;
  QJsonDocument json_doc = QJsonDocument::fromJson(data, &json_error);

  if (json_error.error != QJsonParseError::NoError) {
    PingError(u"Ping reply from server missing Json data."_s);
    return;
  }

  if (json_doc.isEmpty()) {
    PingError(u"Ping reply from server has empty Json document."_s);
    return;
  }

  if (!json_doc.isObject()) {
    PingError(u"Ping reply from server has Json document that is not an object."_s, json_doc);
    return;
  }

  QJsonObject json_obj = json_doc.object();
  if (json_obj.isEmpty()) {
    PingError(u"Ping reply from server has empty Json object."_s, json_doc);
    return;
  }

  if (!json_obj.contains("subsonic-response"_L1)) {
    PingError(u"Ping reply from server is missing subsonic-response"_s, json_obj);
    return;
  }
  QJsonValue value_response = json_obj["subsonic-response"_L1];
  if (!value_response.isObject()) {
    PingError(u"Ping reply from server subsonic-response is not an object"_s, value_response);
    return;
  }
  QJsonObject obj_response = value_response.toObject();

  if (obj_response.contains("error"_L1)) {
    QJsonValue value_error = obj_response["error"_L1];
    if (!value_error.isObject()) {
      PingError(u"Authentication error reply from server is not an object"_s, value_error);
      return;
    }
    QJsonObject obj_error = value_error.toObject();
    if (!obj_error.contains("code"_L1) || !obj_error.contains("message"_L1)) {
      PingError(u"Authentication error reply from server is missing status or message"_s, json_obj);
      return;
    }
    // int status = obj_error["code"].toInt();
    QString message = obj_error["message"_L1].toString();
    Q_EMIT TestComplete(false, message);
    Q_EMIT TestFailure(message);
    return;
  }

  if (!obj_response.contains("status"_L1)) {
    PingError(u"Ping reply from server is missing status"_s, obj_response);
    return;
  }

  QString status = obj_response["status"_L1].toString().toLower();
  QString message = obj_response["message"_L1].toString();

  if (status == "failed"_L1) {
    Q_EMIT TestComplete(false, message);
    Q_EMIT TestFailure(message);
    return;
  }
  if (status == "ok"_L1) {
    Q_EMIT TestComplete(true);
    Q_EMIT TestSuccess();
    return;
  }

  PingError(u"Ping reply status from server is unknown"_s, json_obj);

}

void SubsonicService::CheckConfiguration() {

  if (server_url_.isEmpty()) {
    Q_EMIT TestComplete(false, u"Missing Subsonic server url."_s);
    return;
  }
  if (username_.isEmpty()) {
    Q_EMIT TestComplete(false, u"Missing Subsonic username."_s);
    return;
  }
  if (password_.isEmpty()) {
    Q_EMIT TestComplete(false, u"Missing Subsonic password."_s);
    return;
  }

}

void SubsonicService::Scrobble(const QString &song_id, const bool submission, const QDateTime &time) {

  if (password_loading()) {
    pending_scrobbles_ << PendingScrobble{ song_id, submission, time };
    return;
  }

  if (!server_url().isValid() || username().isEmpty() || password().isEmpty()) {
    return;
  }

  if (!scrobble_request_) {
    // We're doing requests every 30-240s the whole time, so keep reusing this instance
    scrobble_request_.reset(new SubsonicScrobbleRequest(this, url_handler_, network_), [](SubsonicScrobbleRequest *request) { request->deleteLater(); });
  }

  scrobble_request_->CreateScrobbleRequest(song_id, submission, time);

}

void SubsonicService::ResetSongsRequest() {

  // Aborting while the password is loading should not start the request when the password is loaded.
  pending_get_songs_ = false;

  if (songs_request_) {
    QObject::disconnect(&*songs_request_, nullptr, this, nullptr);
    QObject::disconnect(this, nullptr, &*songs_request_, nullptr);
    // The replies are aborted now, the request is deleted later, and a reply which finished before could otherwise send the next requests with changed settings.
    songs_request_->Reset();
    songs_request_.reset();
  }

}

void SubsonicService::StopSongsRequest(const QString &error) {

  ResetSongsRequest();
  Q_EMIT SongsResults(SongMap(), error);

}

void SubsonicService::GetSongs() {

  if (password_loading()) {
    pending_get_songs_ = true;
    return;
  }

  if (!server_url().isValid()) {
    Q_EMIT SongsResults(SongMap(), tr("Server URL is invalid."));
    return;
  }

  if (username().isEmpty() || password().isEmpty()) {
    Q_EMIT SongsResults(SongMap(), tr("Missing username or password."));
    return;
  }

  ResetSongsRequest();
  songs_request_.reset(new SubsonicRequest(this, url_handler_, network_), [](SubsonicRequest *request) { request->deleteLater(); });
  QObject::connect(&*songs_request_, &SubsonicRequest::Results, this, &SubsonicService::SongsResultsReceived);
  QObject::connect(&*songs_request_, &SubsonicRequest::UpdateStatus, this, &SubsonicService::SongsUpdateStatus);
  QObject::connect(&*songs_request_, &SubsonicRequest::ProgressSetMaximum, this, &SubsonicService::SongsProgressSetMaximum);
  QObject::connect(&*songs_request_, &SubsonicRequest::UpdateProgress, this, &SubsonicService::SongsUpdateProgress);

  songs_request_->GetAlbums();

}

void SubsonicService::DeleteSongs() {

  collection_backend_->DeleteAllAsync();

}

void SubsonicService::SongsResultsReceived(const SongMap &songs, const QString &error) {

  Q_EMIT SongsResults(songs, error);

  ResetSongsRequest();

}

void SubsonicService::PingError(const QString &error, const QVariant &debug) {

  if (!error.isEmpty()) errors_ << error;

  QString error_html;
  for (const QString &e : std::as_const(errors_)) {
    qLog(Error) << "Subsonic:" << e;
    error_html += e + "<br />"_L1;
  }
  if (debug.isValid()) qLog(Debug) << debug;

  Q_EMIT TestFailure(error_html);
  Q_EMIT TestComplete(false, error_html);

  errors_.clear();

}
