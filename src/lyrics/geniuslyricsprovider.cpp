/*
 * Strawberry Music Player
 * Copyright 2020-2027, Jonas Kvinge <jonas@jkvinge.net>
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
#include <memory>

#include <QtConcurrentRun>
#include <QFuture>
#include <QFutureWatcher>
#include <QList>
#include <QByteArray>
#include <QVariant>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QUrlQuery>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonValue>
#include <QJsonParseError>
#include <QMessageBox>

#include "includes/shared_ptr.h"
#include "utilities/credentialsutils.h"
#include "core/logging.h"
#include "settings/settings.h"
#include "network/networkaccessmanager.h"
#include "network/oauthenticator.h"
#include "constants/geniussettings.h"
#include "jsonlyricsprovider.h"
#include "htmllyricsprovider.h"
#include "geniuslyricsprovider.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

namespace {
constexpr char kSettingsGroup[] = "GeniusLyrics";
constexpr char kOAuthAuthorizeUrl[] = "https://api.genius.com/oauth/authorize";
constexpr char kOAuthAccessTokenUrl[] = "https://api.genius.com/oauth/token";
constexpr char kOAuthRedirectUrl[] = "https://oauth.strawberrymusicplayer.org/";
constexpr char kOAuthScope[] = "me";
constexpr char kUrlSearch[] = "https://api.genius.com/search/";

QString CompiledClientId() {
#ifdef GENIUS_CLIENT_ID
  return Utilities::MaybeDecryptApiCredential(QStringLiteral(GENIUS_CLIENT_ID));
#else
  return QString();
#endif
}

QString CompiledClientSecret() {
#ifdef GENIUS_CLIENT_SECRET
  return Utilities::MaybeDecryptApiCredential(QStringLiteral(GENIUS_CLIENT_SECRET));
#else
  return QString();
#endif
}
}  // namespace

GeniusLyricsProvider::GeniusLyricsProvider(const SharedPtr<NetworkAccessManager> network, QObject *parent)
    : JsonLyricsProvider(u"Genius"_s, true, true, false, network, parent),
      oauth_(new OAuthenticator(network, this)) {

  oauth_->set_settings_group(QLatin1String(kSettingsGroup));
  oauth_->set_type(OAuthenticator::Type::Authorization_Code);
  oauth_->set_authorize_url(QUrl(QLatin1String(kOAuthAuthorizeUrl)));
  oauth_->set_redirect_url(QUrl(QLatin1String(kOAuthRedirectUrl)));
  oauth_->set_access_token_url(QUrl(QLatin1String(kOAuthAccessTokenUrl)));
  oauth_->set_scope(QLatin1String(kOAuthScope));
  oauth_->set_use_local_redirect_server(true);
  oauth_->set_port_type(OAuthenticator::PortType::PassInState);
  oauth_->set_use_pkce(true);

  QObject::connect(oauth_, &OAuthenticator::AuthenticationFinished, this, &GeniusLyricsProvider::OAuthFinished);

  GeniusLyricsProvider::ReloadSettings();
  oauth_->LoadSession();

}

bool GeniusLyricsProvider::has_compiled_api_credentials() const {
#if defined(GENIUS_CLIENT_ID) && defined(GENIUS_CLIENT_SECRET)
  return true;
#else
  return false;
#endif
}

bool GeniusLyricsProvider::supports_custom_api_credentials() const {
  return true;
}

QString GeniusLyricsProvider::api_credentials_settings_group() const {
  return QLatin1String(kSettingsGroup);
}

QString GeniusLyricsProvider::api_credentials_use_custom_key() const {
  return QLatin1String(GeniusSettings::kUseCustomApiCredentials);
}

QString GeniusLyricsProvider::api_credentials_id_key() const {
  return QLatin1String(GeniusSettings::kClientId);
}

QString GeniusLyricsProvider::api_credentials_secret_key() const {
  return QLatin1String(GeniusSettings::kClientSecret);
}

void GeniusLyricsProvider::ReloadSettings() {

  Settings s;
  s.beginGroup(QLatin1String(kSettingsGroup));
  const bool use_custom_api_credentials = !has_compiled_api_credentials() || s.value(GeniusSettings::kUseCustomApiCredentials, false).toBool();
  const QString client_id = use_custom_api_credentials ? s.value(GeniusSettings::kClientId).toString() : CompiledClientId();
  const QString client_secret = use_custom_api_credentials ? s.value(GeniusSettings::kClientSecret).toString() : CompiledClientSecret();
  s.endGroup();

  const bool api_credentials_changed = api_credentials_initialized_ && (client_id != client_id_ || client_secret != client_secret_);
  client_id_ = client_id;
  client_secret_ = client_secret;
  oauth_->set_client_id(client_id_);
  oauth_->set_client_secret(client_secret_);
  if (api_credentials_changed || client_id_.isEmpty() || client_secret_.isEmpty()) {
    oauth_->ClearSession();
  }
  api_credentials_initialized_ = true;

}

bool GeniusLyricsProvider::authenticated() const {

  return oauth_->authenticated();

}

bool GeniusLyricsProvider::use_authorization_header() const {

  return true;

}

void GeniusLyricsProvider::Authenticate() {

  if (client_id_.isEmpty() || client_secret_.isEmpty()) {
    const QString error = tr("Missing Genius client ID and/or client secret");
    qLog(Error) << error;
    Q_EMIT AuthenticationFailure(error);
    Q_EMIT AuthenticationComplete(false, error);
    return;
  }

  oauth_->Authenticate();

}

void GeniusLyricsProvider::ClearSession() {

  oauth_->ClearSession();

}

QByteArray GeniusLyricsProvider::authorization_header() const {

  return oauth_->authorization_header();

}

void GeniusLyricsProvider::OAuthFinished(const bool success, const QString &error, const bool invalid_grant) {

  Q_UNUSED(invalid_grant);

  if (success) {
    qLog(Debug) << "Genius: Authentication was successful.";
    Q_EMIT AuthenticationComplete(true);
    Q_EMIT AuthenticationSuccess();
  }
  else {
    qLog(Debug) << "Genius: Authentication failed.";
    Q_EMIT AuthenticationFailure(error);
    Q_EMIT AuthenticationComplete(false, error);
  }

}

void GeniusLyricsProvider::StartSearch(const int id, const LyricsSearchRequest &request) {

  if (client_id_.isEmpty() || client_secret_.isEmpty()) {
    Error(tr("Missing Genius client ID and/or client secret"));
    EndSearch(id, request);
    return;
  }

  if (!authenticated()) {
    EndSearch(id, request);
    return;
  }

  GeniusLyricsSearchContextPtr search = make_shared<GeniusLyricsSearchContext>();
  search->id = id;
  search->request = request;
  requests_search_.insert(id, search);

  QUrlQuery url_query;
  url_query.addQueryItem(u"q"_s, QString::fromLatin1(QUrl::toPercentEncoding(SearchText(request.artist, request.title))));

  QNetworkReply *reply = CreateGetRequest(QUrl(QLatin1String(kUrlSearch)), url_query);
  AddSearchReply(id, reply);
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, id]() { HandleSearchReply(reply, id); });

  qLog(Debug) << name_ << "Sending request for" << url_query.query();

}

void GeniusLyricsProvider::CancelSearch(const int id) {

  requests_search_.remove(id);
  LyricsProvider::CancelSearch(id);

}

GeniusLyricsProvider::JsonObjectResult GeniusLyricsProvider::ParseJsonObject(QNetworkReply *reply) {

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

  if (reply->error() == QNetworkReply::AuthenticationRequiredError) {
    oauth_->ClearSession();
  }

  return result;

}

void GeniusLyricsProvider::HandleSearchReply(QNetworkReply *reply, const int id) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  if (!requests_search_.contains(id)) return;
  GeniusLyricsSearchContextPtr search = requests_search_.value(id);

  const QScopeGuard end_search = qScopeGuard([this, search]() { EndSearch(search); });

  const JsonObjectResult json_object_result = ParseJsonObject(reply);
  if (!json_object_result.success()) {
    Error(json_object_result.error_message);
    return;
  }

  const QJsonObject &json_object = json_object_result.json_object;
  if (json_object.isEmpty()) {
    return;
  }

  if (!json_object.contains("meta"_L1)) {
    Error(u"Json reply is missing meta object."_s, json_object);
    return;
  }
  if (!json_object["meta"_L1].isObject()) {
    Error(u"Json reply meta is not an object."_s, json_object);
    return;
  }
  const QJsonObject object_meta = json_object["meta"_L1].toObject();
  if (!object_meta.contains("status"_L1)) {
    Error(u"Json reply meta object is missing status."_s, object_meta);
    return;
  }
  const int status = object_meta["status"_L1].toInt();
  if (status != 200) {
    if (object_meta.contains("message"_L1)) {
      Error(QStringLiteral("Received error %1: %2.").arg(status).arg(object_meta["message"_L1].toString()));
    }
    else {
      Error(QStringLiteral("Received error %1.").arg(status));
    }
    return;
  }

  if (!json_object.contains("response"_L1)) {
    Error(u"Json reply is missing response."_s, json_object);
    return;
  }
  if (!json_object["response"_L1].isObject()) {
    Error(u"Json response is not an object."_s, json_object);
    return;
  }
  const QJsonObject obj_response = json_object["response"_L1].toObject();
  if (!obj_response.contains("hits"_L1)) {
    Error(u"Json response is missing hits."_s, obj_response);
    return;
  }
  if (!obj_response["hits"_L1].isArray()) {
    Error(u"Json hits is not an array."_s, obj_response);
    return;
  }
  const QJsonArray array_hits = obj_response["hits"_L1].toArray();

  QList<GeniusLyricsLyricContext> lyrics;
  for (const QJsonValue &value_hit : array_hits) {
    if (!value_hit.isObject()) {
      continue;
    }
    const QJsonObject object_hit = value_hit.toObject();
    if (!object_hit.contains("result"_L1)) {
      continue;
    }
    if (!object_hit["result"_L1].isObject()) {
      continue;
    }
    const QJsonObject object_result = object_hit["result"_L1].toObject();
    if (!object_result.contains("title"_L1) || !object_result.contains("primary_artist"_L1) || !object_result.contains("url"_L1) || !object_result["primary_artist"_L1].isObject()) {
      Error(u"Missing one or more values in result object"_s, object_result);
      continue;
    }
    const QJsonObject primary_artist = object_result["primary_artist"_L1].toObject();
    if (!primary_artist.contains("name"_L1)) continue;

    const QString artist = primary_artist["name"_L1].toString();
    const QString title = object_result["title"_L1].toString();

    // The search also returns other songs.
    if (!ArtistMatches(search->request.artist, artist) || !SongTitleMatches(search->request.title, title)) {
      continue;
    }

    const QUrl url(object_result["url"_L1].toString());
    if (!url.isValid()) continue;
    if (std::any_of(lyrics.cbegin(), lyrics.cend(), [&url](const GeniusLyricsLyricContext &lyric) { return lyric.url == url; })) continue;

    GeniusLyricsLyricContext lyric;
    lyric.artist = artist;
    lyric.title = title;
    lyric.url = url;
    lyrics << lyric;

    // If full match, don't bother iterating further
    if (TextMatches(search->request.artist, artist) && TextMatches(search->request.title, title)) {
      break;
    }
  }

  // The best version first, since versions with the same score are used in this order.
  std::stable_sort(lyrics.begin(), lyrics.end(), [&search](const GeniusLyricsLyricContext &a, const GeniusLyricsLyricContext &b) {
    return VersionRank(search->request.title, a.title) < VersionRank(search->request.title, b.title);
  });

  for (qsizetype i = 0; i < lyrics.count(); ++i) {
    GeniusLyricsLyricContext lyric = lyrics.at(i);
    lyric.index = i;
    search->requests_lyric_.insert(lyric.url, lyric);

    QNetworkReply *new_reply = CreateGetRequestWithoutCredentials(lyric.url);
    AddSearchReply(id, new_reply);
    QObject::connect(new_reply, &QNetworkReply::finished, this, [this, new_reply, search, url = lyric.url]() { HandleLyricReply(new_reply, search->id, url); });

    qLog(Debug) << name_ << "Sending request for" << lyric.url;
  }

}

void GeniusLyricsProvider::HandleLyricReply(QNetworkReply *reply, const int search_id, const QUrl &url) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  if (!requests_search_.contains(search_id)) return;
  GeniusLyricsSearchContextPtr search = requests_search_.value(search_id);

  if (!search->requests_lyric_.contains(url)) {
    EndSearch(search);
    return;
  }
  const GeniusLyricsLyricContext lyric = search->requests_lyric_.value(url);

  if (reply->error() != QNetworkReply::NoError) {
    Error(QStringLiteral("%1 (%2)").arg(reply->errorString(), QString::number(reply->error())));
    reply->readAll();  // QTBUG-135641
    EndSearch(search, lyric);
    return;
  }
  if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
    Error(QStringLiteral("Received HTTP code %1").arg(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()));
    reply->readAll();  // QTBUG-135641
    EndSearch(search, lyric);
    return;
  }

  const QByteArray data = reply->readAll();
  if (data.isEmpty()) {
    Error(u"Empty reply received from server."_s);
    EndSearch(search, lyric);
    return;
  }

  static const QRegularExpression start_tag(u"<div[^>]*>"_s);
  static const QRegularExpression end_tag(u"<\\/div>"_s);
  static const QRegularExpression lyrics_start(u"<div data-lyrics-container=[^>]+>"_s);
  static const QRegularExpression regex_html_lyrics_header(uR"((?(DEFINE)(?<balanced><div\b[^>]*>(?:[^<]++|<(?!/?div\b)|(?&balanced))*</div>))<div\b[^>]*class="LyricsHeader__Container[^"]*"[^>]*>(?:[^<]++|<(?!/?div\b)|(?&balanced))*</div>)"_s);
  static const QRegularExpression regex_html_tag_h2(u"<h2 [^>]*>[^<]*</h2>"_s);
  static const QList<QRegularExpression> regex_removes{ regex_html_lyrics_header, regex_html_tag_h2 };

   QFutureWatcher<QString> *watcher = new QFutureWatcher<QString>(this);
  QObject::connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, search, lyric]() {
    ParseLyricsFromHTMLFinished(watcher, search, lyric);
  });
  watcher->setFuture(QtConcurrent::run([content = QString::fromUtf8(data)]() {
    return HtmlLyricsProvider::ParseLyricsFromHTML(content, start_tag, end_tag, lyrics_start, true, regex_removes);
  }));

}

void GeniusLyricsProvider::ParseLyricsFromHTMLFinished(QFutureWatcher<QString> *watcher, GeniusLyricsSearchContextPtr search, const GeniusLyricsLyricContext &lyric) {

  watcher->deleteLater();
  const QString lyrics = watcher->result();
  if (!lyrics.isEmpty()) {
    LyricsSearchResult result(lyrics);
    result.artist = lyric.artist;
    result.title = lyric.title;
    search->results.insert(lyric.index, result);
  }
  EndSearch(search, lyric);

}

void GeniusLyricsProvider::EndSearch(GeniusLyricsSearchContextPtr search, const GeniusLyricsLyricContext &lyric) {

  if (search->requests_lyric_.contains(lyric.url)) {
    search->requests_lyric_.remove(lyric.url);
  }
  if (search->requests_lyric_.size() == 0) {
    requests_search_.remove(search->id);
    EndSearch(search->id, search->request, search->results.values());
  }

}

void GeniusLyricsProvider::EndSearch(const int id, const LyricsSearchRequest &request, const LyricsSearchResults &results) {

  if (results.isEmpty()) {
    qLog(Debug) << "GeniusLyrics: No lyrics for" << request.artist << request.title;
  }
  else {
    qLog(Debug) << "GeniusLyrics: Got lyrics for" << request.artist << request.title;
  }

  Q_EMIT SearchFinished(id, results);

}

// Returns the text to search for, Genius often doesn't find the song with guest artists or qualifiers after the title.
QString GeniusLyricsProvider::SearchText(const QString &artist, const QString &title) {
  return RemoveGuestArtists(artist) + u' ' + ShortTitle(title);
}

// Removes the brackets at the start of the title, like "(I Can't Get No) " in "(I Can't Get No) Satisfaction", unless the whole title is in brackets.
QString GeniusLyricsProvider::RemoveLeadingQualifier(const QString &title) {

  static const QRegularExpression regex_leading_qualifier(u"^\\s*(?:\\([^()]*\\)|\\[[^\\[\\]]*\\])\\s*(?=[^\\s(\\[])"_s);
  return QString(title).remove(regex_leading_qualifier);

}

// Returns true when the title on Genius is the requested title, either of them can have qualifiers in brackets after it, or brackets at the start.
// The requested title can also have a qualifier like " - Radio Edit" or guest artists like " feat. Other", which Genius doesn't have.
// Titles with different part numbers never match, since the other parts are different songs.
bool GeniusLyricsProvider::SongTitleMatches(const QString &requested_title, const QString &title) {

  const QString requested_part_number = PartNumber(requested_title);
  const QString part_number = PartNumber(title);
  if (!requested_part_number.isEmpty() && !part_number.isEmpty() && requested_part_number != part_number) return false;

  const QString normalized_requested_title = NormalizePart(requested_title);
  const QString normalized_title = NormalizePart(title);
  if (TitleMatches(normalized_title, normalized_requested_title)) return true;

  const QString requested_title_without_guests = RemoveGuestArtists(normalized_requested_title);
  QStringList requested_titles = QStringList() << normalized_requested_title << requested_title_without_guests;
  const qsizetype idx = requested_title_without_guests.lastIndexOf(" - "_L1);
  if (idx > 0) requested_titles << requested_title_without_guests.left(idx);

  const QString title_without_leading_qualifier = RemoveLeadingQualifier(normalized_title);
  return std::any_of(requested_titles.cbegin(), requested_titles.cend(), [&normalized_title, &title_without_leading_qualifier](const QString &requested) {
    return TitleMatches(requested, normalized_title) || TitleMatches(requested, title_without_leading_qualifier) || TitleMatches(RemoveLeadingQualifier(requested), normalized_title);
  });

}

// Returns 0 for the requested version of the song, like "Home (Live)" for "Home - Live", and otherwise a higher number the more qualifiers in brackets the title on Genius has.
int GeniusLyricsProvider::VersionRank(const QString &requested_title, const QString &title) {

  QString version_title = NormalizePart(title);
  if (TextMatches(NormalizePart(requested_title).replace(" - "_L1, " "_L1), QString(version_title).replace(" - "_L1, " "_L1))) return 0;

  int rank = 1;
  while (RemoveTrailingQualifier(version_title)) ++rank;

  return rank;

}

// Returns true when the artists are the same, or the artists of one of them are among the artists of the other, like "Queen" in "Queen & David Bowie".
bool GeniusLyricsProvider::ArtistMatches(const QString &requested_artist, const QString &artist) {

  if (TextMatches(requested_artist, artist)) return true;

  const QStringList requested_names = ArtistNames(requested_artist);
  const QStringList names = ArtistNames(artist);
  if (requested_names.isEmpty() || names.isEmpty()) return false;

  return std::all_of(requested_names.cbegin(), requested_names.cend(), [&names](const QString &name) { return names.contains(name); }) ||
         std::all_of(names.cbegin(), names.cend(), [&requested_names](const QString &name) { return requested_names.contains(name); });

}

// Splits several artists like "Queen & David Bowie" or "Artist feat. Other", and leaves out "The" at the start of the names.
QStringList GeniusLyricsProvider::ArtistNames(const QString &artist) {

  static const QRegularExpression regex_separator(u"[,;/&+()\\[\\]]|(?<=[\\s(\\[])(?:feat\\.?|ft\\.?|featuring|with|and|vs\\.?|x)(?=\\s)"_s, QRegularExpression::CaseInsensitiveOption);

  QStringList names;
  const QStringList parts = artist.split(regex_separator);
  for (const QString &part : parts) {
    QString name = TextSlug(part);
    if (name.startsWith("the-"_L1)) name.remove(0, 4);
    if (!name.isEmpty()) names << name;
  }

  return names;

}
