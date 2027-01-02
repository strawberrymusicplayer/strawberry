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

#include <algorithm>
#include <memory>
#include <utility>

#include <QtGlobal>
#include <QObject>
#include <QByteArray>
#include <QList>
#include <QString>
#include <QDateTime>
#include <QVariant>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>
#include <QHostAddress>
#include <QNetworkInterface>
#include <QDesktopServices>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QSslError>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonValue>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/database.h"
#include "core/song.h"
#include "core/urlhandlers.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "utilities/urlutils.h"
#include "utilities/strutils.h"
#include "collection/collectionbackend.h"
#include "collection/collectionmodel.h"
#include "plexservice.h"
#include "plexurlhandler.h"
#include "plexrequest.h"
#include "plexbaserequest.h"
#include "constants/plexsettings.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

const Song::Source PlexService::kSource = Song::Source::Plex;

namespace {
constexpr char kSongsTable[] = "plex_songs";
constexpr char kPlexTvUrl[] = "https://plex.tv";
constexpr char kClientProduct[] = "Strawberry";
constexpr char kRedirectRefusedProperty[] = "plex_redirect_refused";
constexpr int kPinPollIntervalMsec = 2000;
constexpr int kPinMaxPolls = 150;  // 5 minutes
constexpr int kConnectionTestTimeoutMsec = 3000;  // Keep this short: we may need to try several candidates in sequence.
constexpr qint64 kFullSyncIntervalSecs = 7LL * 24 * 60 * 60;  // Incremental syncs can't always detect deleted songs, so do a full sync regularly.

// Tailscale (and other CGNAT-based overlay networks) use 100.64.0.0/10.
bool IsTailscaleAddress(const QHostAddress &address) {
  static const QHostAddress kCgnatBase(u"100.64.0.0"_s);
  return address.protocol() == QAbstractSocket::IPv4Protocol && address.isInSubnet(kCgnatBase, 10);
}

// RFC1918 private address ranges.
bool IsPrivateAddress(const QHostAddress &address) {
  if (address.protocol() != QAbstractSocket::IPv4Protocol) return false;
  static const QHostAddress k10(u"10.0.0.0"_s);
  static const QHostAddress k172_16(u"172.16.0.0"_s);
  static const QHostAddress k192_168(u"192.168.0.0"_s);
  return address.isInSubnet(k10, 8) || address.isInSubnet(k172_16, 12) || address.isInSubnet(k192_168, 16);
}
}  // namespace

PlexService::PlexService(const SharedPtr<TaskManager> task_manager,
                         const SharedPtr<Database> database,
                         const SharedPtr<NetworkAccessManager> network,
                         const SharedPtr<UrlHandlers> url_handlers,
                         const SharedPtr<AlbumCoverLoader> albumcover_loader,
                         QObject *parent)
    : StreamingService(Song::Source::Plex, u"Plex"_s, u"plex"_s, QLatin1String(PlexSettings::kSettingsGroup), parent),
      network_(network),
      url_handler_(new PlexUrlHandler(this)),
      collection_backend_(nullptr),
      collection_model_(nullptr),
      verify_certificate_(PlexSettings::kDefaultVerifyCertificate),
      download_album_covers_(PlexSettings::kDefaultDownloadAlbumCovers),
      last_update_(0),
      last_full_sync_(0),
      pin_id_(0),
      pin_polls_remaining_(0),
      pin_poll_reply_(nullptr),
      connection_test_index_(-1),
      connection_test_reply_(nullptr) {

  url_handlers->Register(url_handler_);

  collection_backend_ = make_shared<CollectionBackend>();
  collection_backend_->moveToThread(database->thread());
  collection_backend_->Init(database, task_manager, Song::Source::Plex, QLatin1String(kSongsTable));
  collection_model_ = new CollectionModel(collection_backend_, albumcover_loader, this);

  timer_pin_poll_.setInterval(kPinPollIntervalMsec);
  QObject::connect(&timer_pin_poll_, &QTimer::timeout, this, &PlexService::PollPin);

  PlexService::ReloadSettings();

}

PlexService::~PlexService() {

  AbortReplies();

}

void PlexService::AbortReplies() {

  while (!replies_.isEmpty()) {
    QNetworkReply *reply = replies_.takeFirst();
    QObject::disconnect(reply, nullptr, this, nullptr);
    if (reply->isRunning()) reply->abort();
    reply->deleteLater();
  }

}

SharedPtr<CollectionBackend> PlexService::collection_backend() const {
  return collection_backend_;
}

CollectionModel *PlexService::collection_model() const {
  return collection_model_;
}

SharedPtr<CollectionBackend> PlexService::songs_collection_backend() {
  return collection_backend_;
}

CollectionModel *PlexService::songs_collection_model() {
  return collection_model_;
}

CollectionFilter *PlexService::songs_collection_filter_model() {
  return collection_model_->filter();
}

void PlexService::Exit() {

  // The service can be kept by its songs in the playlists, the login and the server selection would save the token and server to the settings, which the service which replaces it uses.
  timer_pin_poll_.stop();
  CancelConnectionSelection();
  AbortReplies();

  QObject::connect(&*collection_backend_, &CollectionBackend::ExitFinished, this, &PlexService::ExitFinished);
  collection_backend_->ExitAsync();

}

void PlexService::ReloadSettings() {

  Settings s;
  s.beginGroup(PlexSettings::kSettingsGroup);

  const QString previous_server_id = ServerId(server_machine_identifier_, server_url_);
  server_url_ = s.value(PlexSettings::kServerUrl).toUrl();
  const QString server_machine_identifier = s.value(PlexSettings::kServerMachineIdentifier).toString();
  const QByteArray token = s.value(PlexSettings::kToken).toByteArray();
  if (token.isEmpty()) token_.clear();
  else token_ = QString::fromUtf8(QByteArray::fromBase64(token));
  const QByteArray server_token = s.value(PlexSettings::kServerToken).toByteArray();
  if (server_token.isEmpty()) server_token_.clear();
  else server_token_ = QString::fromUtf8(QByteArray::fromBase64(server_token));
  client_id_ = s.value(PlexSettings::kClientId).toString();
  verify_certificate_ = s.value(PlexSettings::kVerifyCertificate, PlexSettings::kDefaultVerifyCertificate).toBool();
  download_album_covers_ = s.value(PlexSettings::kDownloadAlbumCovers, PlexSettings::kDefaultDownloadAlbumCovers).toBool();
  last_update_ = s.value(PlexSettings::kLastUpdate, 0).toLongLong();
  last_full_sync_ = s.value(PlexSettings::kLastFullSync, 0).toLongLong();
  rejected_song_ids_ = s.value(PlexSettings::kRejectedSongIds).toStringList();

  if (client_id_.isEmpty()) {
    client_id_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    s.setValue(PlexSettings::kClientId, client_id_);
  }

  s.endGroup();

  // A connection selected for the server configured before is not used when another server was configured since, like a server added manually, otherwise it would replace that server, and delete its songs.
  const QString server_id = ServerId(server_machine_identifier, server_url_);
  if (server_id != previous_server_id) {
    CancelConnectionSelection();
  }

  // The URL of a server added manually is another server ID than the machine identifier, also when it's the URL of the same server, since it's not known which server the URL was when the songs were received, it can have been another server, like a private address in another network, so the songs are also deleted then.
  CheckServerOfSongs(server_id);

  // A different server was selected in the settings page, which only saves the server and leaves the URL empty, so select a reachable connection for it.
  const bool server_changed = server_machine_identifier != server_machine_identifier_;
  server_machine_identifier_ = server_machine_identifier;
  bool select_connection = server_changed && !server_machine_identifier_.isEmpty() && server_url_.isEmpty();

  // An unencrypted connection selected automatically for an owned server (no server token) would send the account token unencrypted, select a new connection.
  // Manually configured URLs don't have a machine identifier, and can still use HTTP.
  if (server_url_.scheme() == "http"_L1 && !server_machine_identifier_.isEmpty() && server_token_.isEmpty()) {
    qLog(Warning) << "Plex: Not using unencrypted connection" << server_url_.toString() << "for owned server, selecting a new connection.";
    server_url_.clear();
    select_connection = true;
  }

  if (select_connection && authenticated()) {
    CancelConnectionSelection();
    GetServers();
  }

}

// Requests use QNetworkRequest::UserVerifiedRedirectPolicy, this only follows redirects to the same server, since the X-Plex-Token header would be sent to the new location too.
void PlexService::HandleRedirects(QNetworkReply *reply) {

  QObject::connect(reply, &QNetworkReply::redirected, reply, [reply](const QUrl &redirect_url) {
    // Compare with the URL of the request, reply->url() is already the redirect URL here, the request URL is not changed by redirects.
    const QUrl url = reply->request().url();
    if (NetworkAccessManager::IsRedirectToSameServer(url, redirect_url)) {
      Q_EMIT reply->redirectAllowed();
    }
    else {
      qLog(Error) << "Plex:" << "Not following redirect from" << Utilities::UrlForLog(url) << "to another server" << Utilities::UrlForLog(redirect_url);
      // The request fails with an operation canceled error, keep the reason to report it.
      reply->setProperty(kRedirectRefusedProperty, redirect_url.host());
      reply->abort();
    }
  });

}

QString PlexService::NetworkErrorString(const QNetworkReply *reply) {

  const QVariant host = reply->property(kRedirectRefusedProperty);
  if (host.isValid()) {
    return tr("The server redirected to another server %1, which is not followed, since the credentials would be sent to it.").arg(host.toString());
  }

  return QStringLiteral("%1 (%2)").arg(reply->errorString(), QString::number(reply->error()));

}

QNetworkRequest PlexService::CreatePlexTvRequest(const QUrl &url) const {

  QNetworkRequest network_request(url);
  network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
  network_request.setTransferTimeout(QNetworkRequest::DefaultTransferTimeoutConstant);
  network_request.setRawHeader("Accept", "application/json");
  network_request.setRawHeader("X-Plex-Product", kClientProduct);
  network_request.setRawHeader("X-Plex-Client-Identifier", client_id_.toUtf8());
  // The replies are about the account, like the token when logging in, which is polled with the same URL, so they're neither loaded from nor saved in the disk cache, also before the token is known.
  network_request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
  network_request.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
  if (!token_.isEmpty()) {
    network_request.setRawHeader("X-Plex-Token", token_.toUtf8());
  }

  return network_request;

}

void PlexService::Authenticate() {

  timer_pin_poll_.stop();
  pin_id_ = 0;
  pin_code_.clear();
  errors_.clear();

  QUrl url(QLatin1String(kPlexTvUrl) + "/api/v2/pins"_L1);
  QUrlQuery url_query;
  url_query.addQueryItem(u"strong"_s, u"true"_s);
  url.setQuery(url_query);

  QNetworkRequest network_request = CreatePlexTvRequest(url);
  network_request.setHeader(QNetworkRequest::ContentTypeHeader, u"application/x-www-form-urlencoded"_s);
  QNetworkReply *reply = network_->post(network_request, QByteArray());
  HandleRedirects(reply);
  replies_ << reply;
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply]() { HandlePinReply(reply); });

}

void PlexService::CancelAuthentication() {

  timer_pin_poll_.stop();
  pin_id_ = 0;
  pin_code_.clear();

}

void PlexService::Deauthenticate() {

  CancelAuthentication();
  // A running connection test would save the server token again when it finishes.
  CancelConnectionSelection();

  token_.clear();
  server_token_.clear();

  Settings s;
  s.beginGroup(PlexSettings::kSettingsGroup);
  s.remove(PlexSettings::kToken);
  s.remove(PlexSettings::kServerToken);
  s.endGroup();

}

void PlexService::HandlePinReply(QNetworkReply *reply) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  if (reply->error() != QNetworkReply::NoError) {
    AuthenticationError(NetworkErrorString(reply));
    return;
  }

  const QJsonDocument json_doc = QJsonDocument::fromJson(reply->readAll());
  const QJsonObject json_obj = json_doc.object();
  if (!json_obj.contains("id"_L1) || !json_obj.contains("code"_L1)) {
    AuthenticationError(u"Pin reply from plex.tv is missing id or code."_s);
    return;
  }

  pin_id_ = json_obj["id"_L1].toVariant().toLongLong();
  pin_code_ = json_obj["code"_L1].toString();
  pin_polls_remaining_ = kPinMaxPolls;

  QUrl auth_url(u"https://app.plex.tv/auth"_s);
  QUrlQuery auth_url_query;
  auth_url_query.addQueryItem(u"clientID"_s, client_id_);
  auth_url_query.addQueryItem(u"code"_s, pin_code_);
  auth_url_query.addQueryItem(QString::fromLatin1(QUrl::toPercentEncoding(u"context[device][product]"_s)), QLatin1String(kClientProduct));
  auth_url.setFragment(u"?"_s + auth_url_query.toString(QUrl::FullyEncoded));

  if (!QDesktopServices::openUrl(auth_url)) {
    Q_EMIT LoginFailure(u"Could not open a browser. Open this URL manually to log in:\n"_s + auth_url.toString());
  }

  timer_pin_poll_.start();

}

void PlexService::PollPin() {

  if (pin_id_ == 0) {
    timer_pin_poll_.stop();
    return;
  }

  if (--pin_polls_remaining_ <= 0) {
    CancelAuthentication();
    AuthenticationError(u"Plex login timed out."_s);
    return;
  }

  if (pin_poll_reply_) return;  // The previous poll is still in flight.

  const QUrl url(QLatin1String(kPlexTvUrl) + "/api/v2/pins/"_L1 + QString::number(pin_id_));
  QNetworkReply *reply = network_->get(CreatePlexTvRequest(url));
  HandleRedirects(reply);
  replies_ << reply;
  pin_poll_reply_ = reply;
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply]() { HandlePollPinReply(reply); });

}

void PlexService::HandlePollPinReply(QNetworkReply *reply) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  if (reply == pin_poll_reply_) pin_poll_reply_ = nullptr;
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  if (pin_id_ == 0) return;

  if (reply->error() != QNetworkReply::NoError) {
    CancelAuthentication();
    AuthenticationError(NetworkErrorString(reply));
    return;
  }

  const QJsonDocument json_doc = QJsonDocument::fromJson(reply->readAll());
  const QJsonObject json_obj = json_doc.object();
  const QString token = json_obj["authToken"_L1].toString();
  if (token.isEmpty()) return;  // Not authorized yet, keep polling.

  CancelAuthentication();
  FinishAuthentication(token);

}

void PlexService::FinishAuthentication(const QString &token) {

  token_ = token;

  Settings s;
  s.beginGroup(PlexSettings::kSettingsGroup);
  s.setValue(PlexSettings::kToken, token_.toUtf8().toBase64());
  s.endGroup();

  qLog(Debug) << "Plex: Authentication successful";

  Q_EMIT LoginSuccess();
  Q_EMIT LoginFinished(true);

  GetServers();

}

void PlexService::AuthenticationError(const QString &error) {

  qLog(Error) << "Plex:" << error;

  Q_EMIT LoginFailure(error);
  Q_EMIT LoginFinished(false, error);

}

void PlexService::GetServers() {

  if (token_.isEmpty()) return;

  QUrl url(QLatin1String(kPlexTvUrl) + "/api/v2/resources"_L1);
  QUrlQuery url_query;
  url_query.addQueryItem(u"includeHttps"_s, u"1"_s);
  // Relay is only ever used as a last-resort fallback (see OrderConnectionCandidates), but we still want it available in case no direct connection is reachable.
  url_query.addQueryItem(u"includeRelay"_s, u"1"_s);
  url.setQuery(url_query);

  QNetworkReply *reply = network_->get(CreatePlexTvRequest(url));
  HandleRedirects(reply);
  replies_ << reply;
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply]() { HandleResourcesReply(reply); });

}

void PlexService::HandleResourcesReply(QNetworkReply *reply) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  // Logged out while the request was pending, don't select a server.
  if (token_.isEmpty()) return;

  if (reply->error() != QNetworkReply::NoError) {
    qLog(Error) << "Plex: Could not retrieve servers:" << NetworkErrorString(reply);
    return;
  }

  const QJsonDocument json_doc = QJsonDocument::fromJson(reply->readAll());
  const QJsonArray array_devices = json_doc.array();

  ServerList servers;
  for (const QJsonValue &value_device : array_devices) {
    if (!value_device.isObject()) continue;
    const QJsonObject object_device = value_device.toObject();
    if (!object_device["provides"_L1].toString().split(u',').contains("server"_L1)) continue;
    const QString name = object_device["name"_L1].toString();
    const bool owned = object_device["owned"_L1].toBool();
    const QString access_token = object_device["accessToken"_L1].toString();
    const QString machine_identifier = object_device["clientIdentifier"_L1].toString();
    const QJsonArray array_connections = object_device["connections"_L1].toArray();

    // Parse *all* advertised connections for this server; do not assume the first one returned is reachable or correct.
    ConnectionList connections;
    for (const QJsonValue &value_connection : array_connections) {
      const QJsonObject object_connection = value_connection.toObject();
      const QUrl uri(object_connection["uri"_L1].toString());
      if (!uri.isValid() || uri.host().isEmpty()) continue;
      Connection connection;
      connection.uri = uri;
      connection.protocol = object_connection["protocol"_L1].toString();
      connection.local = object_connection["local"_L1].toBool();
      connection.relay = object_connection["relay"_L1].toBool();
      connections << connection;
    }
    if (connections.isEmpty()) continue;

    Server server;
    server.name = name;
    server.access_token = access_token;
    server.owned = owned;
    server.machine_identifier = machine_identifier;
    server.connections = OrderConnectionCandidates(connections, owned);
    if (server.connections.isEmpty()) {
      qLog(Warning) << "Plex: Server" << name << "has no encrypted (HTTPS) connections, enter the server URL manually to use an unencrypted connection.";
    }
    else {
      server.url = server.connections.first().uri;  // Best guess only, for display purposes (e.g. the settings page server list); see BeginConnectionSelection() for the actual reachability-tested selection.
    }
    servers << server;
  }

  // Figure out which of the returned servers we should (re-)select a working connection for: prefer matching by
  // the machine identifier we last connected to (stable even if all connection URIs changed), then fall back to
  // matching the currently configured URL, and finally default to the first server if nothing is configured yet.
  const Server *target_server = nullptr;

  Settings s;
  s.beginGroup(PlexSettings::kSettingsGroup);
  const QString configured_machine_identifier = s.value(PlexSettings::kServerMachineIdentifier).toString();
  s.endGroup();

  if (!configured_machine_identifier.isEmpty()) {
    for (const Server &server : std::as_const(servers)) {
      if (server.machine_identifier == configured_machine_identifier) {
        target_server = &server;
        break;
      }
    }
  }

  if (!target_server && server_url_.isValid() && !server_url_.host().isEmpty()) {
    const QUrl server_url_normalized = server_url_.adjusted(QUrl::StripTrailingSlash | QUrl::NormalizePathSegments);
    for (const Server &server : std::as_const(servers)) {
      for (const Connection &connection : std::as_const(server.connections)) {
        if (connection.uri.adjusted(QUrl::StripTrailingSlash | QUrl::NormalizePathSegments) == server_url_normalized) {
          target_server = &server;
          break;
        }
      }
      if (target_server) break;
    }
  }

  if (!target_server && (server_url_.isEmpty() || !server_url_.isValid() || server_url_.host().isEmpty()) && !servers.isEmpty()) {
    target_server = &servers.first();
  }

  if (target_server) {
    BeginConnectionSelection(*target_server);
  }

  Q_EMIT ServersFound(servers);

}

bool PlexService::HostLikelyReachableOnLan(const QString &host) {

  const QHostAddress address(host);
  if (address.isNull()) return false;  // Not a literal IP; skip the heuristic rather than triggering a DNS lookup here.

  const QList<QNetworkInterface> interfaces = QNetworkInterface::allInterfaces();
  for (const QNetworkInterface &iface : interfaces) {
    if (!(iface.flags() & QNetworkInterface::IsUp) || (iface.flags() & QNetworkInterface::IsLoopBack)) continue;
    const QList<QNetworkAddressEntry> address_entries = iface.addressEntries();
    for (const QNetworkAddressEntry &entry : address_entries) {
      if (entry.ip().protocol() != QAbstractSocket::IPv4Protocol) continue;
      if (address.isInSubnet(entry.ip(), entry.prefixLength())) return true;
      // Tailscale (and similar overlay networks) often report a /32 prefix on the local interface, so fall back to a broad CGNAT range match.
      if (IsTailscaleAddress(address) && IsTailscaleAddress(entry.ip())) return true;
    }
  }

  return false;

}

// Reachability-based selection among all of a server's advertised connections.
PlexService::ConnectionList PlexService::OrderConnectionCandidates(const ConnectionList &connections, const bool owned) {

  struct ScoredConnection {
    Connection connection;
    int score;
  };

  QList<ScoredConnection> scored;
  scored.reserve(connections.count());

  for (const Connection &connection : connections) {
    // Owned servers use the account token, never send it over an unencrypted connection, HTTP is only used when configured manually.
    const bool https = connection.uri.scheme() == "https"_L1;
    if (owned && !https) {
      qLog(Debug) << "Plex: Skipping unencrypted connection" << connection.uri.toString() << "for owned server.";
      continue;
    }
    const QString host = connection.uri.host();
    const QHostAddress address(host);
    const bool is_private = !address.isNull() && IsPrivateAddress(address);
    const bool is_tailscale = !address.isNull() && IsTailscaleAddress(address);
    const bool on_lan = (is_private || is_tailscale) && HostLikelyReachableOnLan(host);

    int score = 0;
    if (connection.relay) {
      score = 4;  // Relay is only ever a last resort.
    }
    else if (connection.local && on_lan) {
      score = 0;  // Advertised as local, and it matches one of our own interfaces: try this first.
    }
    else if (!is_private && !is_tailscale) {
      score = 1;  // Public/direct address: try before unverified private or Tailscale addresses.
    }
    else if (on_lan) {
      score = 2;  // Private/Tailscale address that matches one of our interfaces even though not flagged "local".
    }
    else {
      score = 3;  // Private, RFC1918 or Tailscale address we have no evidence we can reach: try after the public address, before relay.
    }

    // Prefer HTTPS over HTTP for connections that are equally likely to be reachable.
    score = score * 2 + (https ? 0 : 1);

    scored << ScoredConnection{connection, score};
  }

  std::stable_sort(scored.begin(), scored.end(), [](const ScoredConnection &a, const ScoredConnection &b) { return a.score < b.score; });

  ConnectionList ordered;
  ordered.reserve(scored.count());
  for (const ScoredConnection &scored_connection : std::as_const(scored)) {
    ordered << scored_connection.connection;
  }

  return ordered;

}

void PlexService::CancelConnectionSelection() {

  if (connection_test_reply_) {
    QNetworkReply *old_reply = connection_test_reply_;
    connection_test_reply_ = nullptr;
    replies_.removeAll(old_reply);
    QObject::disconnect(old_reply, nullptr, this, nullptr);
    if (old_reply->isRunning()) old_reply->abort();
    old_reply->deleteLater();
  }

  connection_test_candidates_.clear();
  connection_test_index_ = -1;

}

void PlexService::BeginConnectionSelection(const Server &server) {

  CancelConnectionSelection();

  connection_test_server_ = server;
  connection_test_candidates_ = server.connections;
  connection_test_index_ = -1;

  qLog(Debug) << "Plex: Selecting a reachable connection for server" << server.name << "from" << connection_test_candidates_.count() << "candidate(s):";
  for (const Connection &connection : std::as_const(connection_test_candidates_)) {
    qLog(Debug) << "Plex:  -" << connection.uri.toString()
                << "protocol:" << (connection.protocol.isEmpty() ? connection.uri.scheme() : connection.protocol)
                << "local:" << connection.local
                << "relay:" << connection.relay;
  }

  TryNextConnectionCandidate();

}

void PlexService::TryNextConnectionCandidate() {

  ++connection_test_index_;
  if (connection_test_index_ >= connection_test_candidates_.count()) {
    qLog(Error) << "Plex: Could not reach any advertised connection for server" << connection_test_server_.name << "- keeping previous configuration, if any.";
    connection_test_candidates_.clear();
    connection_test_index_ = -1;
    return;
  }

  const Connection candidate = connection_test_candidates_.at(connection_test_index_);

  // The connection test sends the account token for owned servers, never over an unencrypted connection.
  if (connection_test_server_.owned && candidate.uri.scheme() != "https"_L1) {
    TryNextConnectionCandidate();
    return;
  }

  QUrl identity_url(candidate.uri);
  identity_url.setPath(identity_url.path() + "/identity"_L1);

  QNetworkRequest network_request(identity_url);
  network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
  network_request.setTransferTimeout(kConnectionTestTimeoutMsec);
  network_request.setRawHeader("Accept", "application/json");
  network_request.setRawHeader("X-Plex-Client-Identifier", client_id_.toUtf8());
  const QString test_token = connection_test_server_.owned ? token_ : connection_test_server_.access_token;
  if (!test_token.isEmpty()) {
    network_request.setRawHeader("X-Plex-Token", test_token.toUtf8());
  }

  if (identity_url.scheme() == "https"_L1 && !verify_certificate_) {
    QSslConfiguration sslconfig = QSslConfiguration::defaultConfiguration();
    sslconfig.setPeerVerifyMode(QSslSocket::VerifyNone);
    network_request.setSslConfiguration(sslconfig);
  }

  qLog(Debug) << "Plex: Trying connection" << identity_url.toString();

  QNetworkReply *reply = network_->get(network_request);
  HandleRedirects(reply);
  replies_ << reply;
  connection_test_reply_ = reply;
  const QUrl candidate_uri = candidate.uri;
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, candidate_uri]() { HandleConnectionTestReply(reply, candidate_uri); });

}

void PlexService::HandleConnectionTestReply(QNetworkReply *reply, const QUrl &candidate_uri) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  if (reply == connection_test_reply_) connection_test_reply_ = nullptr;
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  bool reachable = false;

  if (reply->error() == QNetworkReply::NoError && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200) {
    const QJsonDocument json_doc = QJsonDocument::fromJson(reply->readAll());
    const QJsonObject json_object = json_doc.object();
    const QJsonObject media_container = json_object["MediaContainer"_L1].toObject();
    const QString returned_machine_identifier = media_container["machineIdentifier"_L1].toString();
    if (!connection_test_server_.machine_identifier.isEmpty() && !returned_machine_identifier.isEmpty() && returned_machine_identifier != connection_test_server_.machine_identifier) {
      qLog(Warning) << "Plex: Connection" << candidate_uri.toString() << "responded, but machineIdentifier" << returned_machine_identifier << "does not match expected" << connection_test_server_.machine_identifier << "- skipping.";
    }
    else {
      reachable = true;
    }
  }
  else {
    qLog(Debug) << "Plex: Connection" << candidate_uri.toString() << "is not reachable:" << NetworkErrorString(reply);
  }

  if (!reachable) {
    // Do not cache this failed URI; simply move on to the next candidate.
    TryNextConnectionCandidate();
    return;
  }

  qLog(Debug) << "Plex: Selected reachable connection" << candidate_uri.toString() << "for server" << connection_test_server_.name;

  server_url_ = candidate_uri;
  server_token_ = connection_test_server_.owned ? QString() : connection_test_server_.access_token;

  Settings s;
  s.beginGroup(PlexSettings::kSettingsGroup);
  s.setValue(PlexSettings::kServerUrl, server_url_);
  s.setValue(PlexSettings::kServerName, connection_test_server_.name);
  s.setValue(PlexSettings::kServerToken, server_token_.toUtf8().toBase64());
  if (!connection_test_server_.machine_identifier.isEmpty()) {
    server_machine_identifier_ = connection_test_server_.machine_identifier;
    s.setValue(PlexSettings::kServerMachineIdentifier, server_machine_identifier_);
  }
  s.endGroup();

  connection_test_candidates_.clear();
  connection_test_index_ = -1;

  // A server added manually which is found with its URL is also taken as another server, it's not known which server the URL was when the songs were received.
  CheckServerOfSongs(ServerId(server_machine_identifier_, server_url_));

}

void PlexService::SendPing() {
  SendPingWithSettings(server_url_, server_token(), verify_certificate_);
}

void PlexService::SendPingWithSettings(const QUrl &url, const QString &token, const bool verify_certificate) {

  errors_.clear();

  QUrl ping_url(url);
  ping_url.setPath(ping_url.path() + "/identity"_L1);

  QNetworkRequest network_request(ping_url);
  network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
  network_request.setTransferTimeout(QNetworkRequest::DefaultTransferTimeoutConstant);
  network_request.setRawHeader("Accept", "application/json");
  network_request.setRawHeader("X-Plex-Client-Identifier", client_id_.toUtf8());
  network_request.setRawHeader("X-Plex-Token", token.toUtf8());

  if (ping_url.scheme() == "https"_L1 && !verify_certificate) {
    QSslConfiguration sslconfig = QSslConfiguration::defaultConfiguration();
    sslconfig.setPeerVerifyMode(QSslSocket::VerifyNone);
    network_request.setSslConfiguration(sslconfig);
  }

  QNetworkReply *reply = network_->get(network_request);
  HandleRedirects(reply);
  replies_ << reply;
  QObject::connect(reply, &QNetworkReply::sslErrors, this, &PlexService::HandleSSLErrors);
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply]() { HandlePingReply(reply); });

}

void PlexService::HandleSSLErrors(const QList<QSslError> &ssl_errors) {

  for (const QSslError &ssl_error : ssl_errors) {
    errors_ += ssl_error.errorString();
  }

}

void PlexService::HandlePingReply(QNetworkReply *reply) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  if (reply->error() != QNetworkReply::NoError) {
    PingError(NetworkErrorString(reply));
    return;
  }

  if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
    PingError(QStringLiteral("Received HTTP code %1").arg(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()));
    return;
  }

  const QJsonDocument json_doc = QJsonDocument::fromJson(reply->readAll());
  const QJsonObject json_obj = json_doc.object();
  if (!json_obj.contains("MediaContainer"_L1)) {
    PingError(u"Ping reply from server is missing MediaContainer."_s);
    return;
  }

  errors_.clear();

  Q_EMIT TestComplete(true);
  Q_EMIT TestSuccess();

}

void PlexService::PingError(const QString &error) {

  if (!error.isEmpty()) errors_ << error;

  for (const QString &e : std::as_const(errors_)) {
    qLog(Error) << "Plex:" << e;
  }

  const QString error_html = Utilities::StringListToHTML(errors_);
  Q_EMIT TestFailure(error_html);
  Q_EMIT TestComplete(false, error_html);

  errors_.clear();

}

void PlexService::ResetSongsRequest() {

  if (songs_request_) {
    QObject::disconnect(&*songs_request_, nullptr, this, nullptr);
    QObject::disconnect(this, nullptr, &*songs_request_, nullptr);
    songs_request_.reset();
  }

}

void PlexService::GetSongs() {

  if (!server_url_.isValid()) {
    Q_EMIT SongsResults(SongMap(), tr("Server URL is invalid."));
    return;
  }

  if (token_.isEmpty()) {
    Q_EMIT SongsResults(SongMap(), tr("Not authenticated with Plex."));
    return;
  }

  ResetSongsRequest();

  // The songs of another server are deleted first, the sync state is also only valid for that server.
  CheckServerOfSongs(ServerId(server_machine_identifier_, server_url_));

  const bool full_sync = last_update_ <= 0 || QDateTime::currentSecsSinceEpoch() - last_full_sync_ >= kFullSyncIntervalSecs;

  SongMap existing_songs;
  if (!full_sync) {
    const SongList songs = collection_backend_->GetAllSongs();
    for (const Song &song : songs) {
      existing_songs.insert(song.song_id(), song);
    }
  }

  songs_request_server_ = ServerId(server_machine_identifier_, server_url_);
  songs_request_.reset(new PlexRequest(this, network_, url_handler_, existing_songs, rejected_song_ids_, full_sync ? 0 : last_update_), [](PlexRequest *request) { request->deleteLater(); });
  QObject::connect(&*songs_request_, &PlexRequest::Results, this, &PlexService::SongsResultsReceived);
  QObject::connect(&*songs_request_, &PlexRequest::UpdateStatus, this, &PlexService::SongsUpdateStatus);
  QObject::connect(&*songs_request_, &PlexRequest::ProgressSetMaximum, this, &PlexService::SongsProgressSetMaximum);
  QObject::connect(&*songs_request_, &PlexRequest::UpdateProgress, this, &PlexService::SongsUpdateProgress);

  songs_request_->GetLibrarySections();

}

void PlexService::DeleteSongs() {

  collection_backend_->DeleteAllAsync();

  last_update_ = 0;
  last_full_sync_ = 0;
  rejected_song_ids_.clear();
  Settings s;
  s.beginGroup(PlexSettings::kSettingsGroup);
  s.remove(PlexSettings::kLastUpdate);
  s.remove(PlexSettings::kLastFullSync);
  s.remove(PlexSettings::kRejectedSongIds);
  s.remove(PlexSettings::kSongsServer);
  s.endGroup();

}

void PlexService::CheckServerOfSongs(const QString &server_id) {

  // The songs belong to the server they were received from, the paths of the songs and the sync state are only valid for that server, so they're deleted when another server is used.
  // This is checked when the server is changed in the settings, when a server is selected automatically, like when the server was cleared in the settings, and before the songs are requested.

  // A request in progress for another server is stopped, also when the server of the songs is not known, otherwise its results would be saved for this server.
  if (songs_request_ && songs_request_server_ != server_id) {
    qLog(Info) << "Plex: The server changed, stopping the songs request for the previous server.";
    ResetSongsRequest();
    Q_EMIT SongsResults(SongMap(), tr("The Plex server changed."));
  }

  // Without a server, the songs are kept, the same server can be selected again.
  if (server_id.isEmpty()) return;

  Settings s;
  s.beginGroup(PlexSettings::kSettingsGroup);
  const QString songs_server_id = s.value(PlexSettings::kSongsServer).toString();
  s.endGroup();
  if (songs_server_id.isEmpty()) {
    // Older versions didn't save the server of the songs, it's not known which server they're from, it can have been changed, also before, when the songs of the previous server were kept, so they're deleted, otherwise they could be played from another server, the full sync gets them again.
    if (last_update_ > 0 || last_full_sync_ > 0 || !rejected_song_ids_.isEmpty() || HasSongs()) {
      qLog(Info) << "Plex: The server of the songs is not known, deleting the songs.";
      DeleteSongs();
    }
  }
  else if (songs_server_id != server_id) {
    qLog(Info) << "Plex: The server changed, deleting the songs of the previous server.";
    DeleteSongs();
  }

}

// Returns whether songs are saved, also when the sync state was not saved.
bool PlexService::HasSongs() const {

  return !collection_backend_->ExecuteQuery(u"SELECT %1 FROM %2 LIMIT 1"_s.arg(Song::kRowIdColumnSpec, collection_backend_->songs_table())).isEmpty();

}

// Returns the machine identifier of the server, or the URL of a server added manually, which doesn't have one.
QString PlexService::ServerId(const QString &server_machine_identifier, const QUrl &server_url) {

  if (!server_machine_identifier.isEmpty()) return server_machine_identifier;
  if (server_url.isEmpty()) return QString();

  // The query is replaced in the requests, so it's not part of the server, and like the user info, it can have credentials, like the access token, which are not saved with the server.
  // StripTrailingSlash keeps the path when it's only a slash.
  QUrl url = server_url.adjusted(QUrl::RemoveQuery | QUrl::RemoveFragment | QUrl::RemoveUserInfo | QUrl::StripTrailingSlash | QUrl::NormalizePathSegments);
  if (url.path() == u'/') url.setPath(QString());

  return url.toString();

}

void PlexService::SongsResultsReceived(const SongMap &songs, const QString &error) {

  if (error.isEmpty() && songs_request_) {
    Settings s;
    s.beginGroup(PlexSettings::kSettingsGroup);
    const qint64 newest_updated_at = songs_request_->newest_updated_at();
    if (newest_updated_at > last_update_) {
      last_update_ = newest_updated_at;
      s.setValue(PlexSettings::kLastUpdate, last_update_);
    }
    if (!songs_request_->incremental()) {
      last_full_sync_ = QDateTime::currentSecsSinceEpoch();
      s.setValue(PlexSettings::kLastFullSync, last_full_sync_);
    }
    rejected_song_ids_ = songs_request_->rejected_song_ids();
    s.setValue(PlexSettings::kRejectedSongIds, rejected_song_ids_);
    s.endGroup();
  }

  // The songs saved are from this server, results with an error are also saved.
  if (songs_request_ && (error.isEmpty() || !songs.isEmpty()) && !songs_request_server_.isEmpty()) {
    Settings s;
    s.beginGroup(PlexSettings::kSettingsGroup);
    s.setValue(PlexSettings::kSongsServer, songs_request_server_);
    s.endGroup();
  }

  Q_EMIT SongsResults(songs, error);

  ResetSongsRequest();

}
