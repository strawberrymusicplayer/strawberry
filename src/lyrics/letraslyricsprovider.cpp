/*
 * Strawberry Music Player
 * Copyright 2024-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QFuture>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QRegularExpression>
#include <QJsonDocument>
#include <QJsonArray>
#include <QNetworkRequest>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "network/networkaccessmanager.h"
#include "lyricssearchrequest.h"
#include "letraslyricsprovider.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr char kUrl[] = "https://www.letras.mus.br/";
constexpr char kStartTag[] = "<div[^>]*>";
constexpr char kEndTag[] = "<\\/div>";
constexpr char kLyricsStart[] = "<div class=\"lyric-original\">";

// letras.mus.br is behind Akamai, which blocks the Strawberry user agent, and a browser user agent unless the request has the headers a browser sends with it.
constexpr char kUserAgent[] = "Mozilla/5.0 (X11; Linux x86_64; rv:140.0) Gecko/20100101 Firefox/140.0";
constexpr char kAccept[] = "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8";
constexpr char kAcceptLanguage[] = "en-US,en;q=0.5";
}  // namespace

LetrasLyricsProvider::LetrasLyricsProvider(const SharedPtr<NetworkAccessManager> network, QObject *parent)
    : HtmlLyricsProvider(u"letras.mus.br"_s, true, QLatin1String(kStartTag), QLatin1String(kEndTag), QLatin1String(kLyricsStart), false, network, parent) {}

// The URL has a hyphen instead of a slash, like "ac-dc" for "AC/DC".
// Returns an empty URL when nothing is left of the artist or title, like for "???".
QUrl LetrasLyricsProvider::Url(const LyricsSearchRequest &request) {

  const QString artist = TextSlug(QString(request.artist).replace(u'/', u' '));
  const QString title = TextSlug(QString(request.title).replace(u'/', u' '));
  if (artist.isEmpty() || title.isEmpty()) return QUrl();

  return QUrl(QLatin1String(kUrl) + artist + u'/' + title + u'/');

}

// The "&" of an artist is different in the URL for each artist, like "mumford-sons", "kool-and-the-gang" and "simon-e-garfunkel", without it is used first.
QString LetrasLyricsProvider::AlternativeArtist(const QString &artist) const {

  static const QRegularExpression regex_and(u"\\band\\b"_s, QRegularExpression::CaseInsensitiveOption);

  if (artist.contains(u'&')) return QString(artist).replace(u'&', " and "_L1);
  if (artist.contains(regex_and)) return QString(artist).replace(regex_and, u"e"_s);

  return QString();

}

void LetrasLyricsProvider::StartSearch(const int id, const LyricsSearchRequest &request) {

  const QUrl url = Url(request);
  if (url.isEmpty()) {
    SearchFailed(id);
    return;
  }

  active_searches_.insert(id);

  QNetworkRequest network_request(url);
  network_request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
  network_request.setHeader(QNetworkRequest::UserAgentHeader, QLatin1String(kUserAgent));
  network_request.setRawHeader("Accept", kAccept);
  network_request.setRawHeader("Accept-Language", kAcceptLanguage);
  network_request.setRawHeader("Upgrade-Insecure-Requests", "1");
  network_request.setRawHeader("Sec-Fetch-Dest", "document");
  network_request.setRawHeader("Sec-Fetch-Mode", "navigate");
  network_request.setRawHeader("Sec-Fetch-Site", "none");
  network_request.setRawHeader("Sec-Fetch-User", "?1");
  QNetworkReply *reply = network_->get(network_request);
  QObject::connect(reply, &QNetworkReply::sslErrors, this, &HttpBaseRequest::HandleSSLErrors);
  replies_ << reply;
  AddSearchReply(id, reply);
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, id, request]() { HandleLyricsReply(reply, id, request); });

  qLog(Debug) << name_ << "Sending request for" << url;

}

void LetrasLyricsProvider::HandleLyricsReply(QNetworkReply *reply, const int id, const LyricsSearchRequest &request) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  if (reply->error() != QNetworkReply::NoError) {
    if (reply->error() >= 200) {
      reply->readAll();  // QTBUG-135641
    }
    if (reply->error() == QNetworkReply::ContentNotFoundError) {
      qLog(Debug) << name_ << "No lyrics for" << request.artist << request.album << request.title;
      EndSearch(id, request);
    }
    else {
      qLog(Error) << name_ << reply->errorString() << reply->error();
      SearchFailed(id);
    }
    return;
  }

  if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).isValid()) {
    const int http_status_code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (http_status_code < 200 || http_status_code > 207) {
      qLog(Error) << name_ << "Received HTTP code" << http_status_code;
      reply->readAll();  // QTBUG-135641
      SearchFailed(id);
      return;
    }
  }

  const QByteArray data = reply->readAll();
  if (data.isEmpty()) {
    qLog(Error) << name_ << "Empty reply received from server.";
    SearchFailed(id);
    return;
  }

  const QString content = QString::fromUtf8(data);

  // Letras's slug router ambiguously resolves common titles -- e.g.
  // /pink-floyd/time/ redirects to the Pink Floyd song "Biding My Time" rather than the Dark Side track.
  // The page embeds the resolved identifiers in window.__pageArgs; verify track_name matches what was requested so we don't surface lyrics from a different song.
  const QString resolved_title = PageTrackName(content);
  if (!resolved_title.isNull() && !TitleMatches(request.title, resolved_title)) {
    qLog(Debug) << name_ << "Slug resolved to a different track" << resolved_title << "for requested" << request.title;
    EndSearch(id, request);
    return;
  }

  auto *watcher = new QFutureWatcher<QString>(this);
  QObject::connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, id, request]() {
    ParseLyricsFromHTMLFinished(watcher, id, request);
  });
  watcher->setFuture(QtConcurrent::run([content, start_re = start_tag_re_, end_re = end_tag_re_, lyrics_re = lyrics_start_re_, multiple = multiple_]() {
    return ParseLyricsFromHTML(content, start_re, end_re, lyrics_re, multiple);
  }));

}

// Returns the title of the track of the page, which can be a different track than requested, or a null string when the page doesn't have it.
QString LetrasLyricsProvider::PageTrackName(const QString &content) {

  // The value is a JSON string, which can have escapes like \" and \/, so it's decoded as JSON.
  static const QRegularExpression regex_track_name(u"\"track_name\"\\s*:\\s*\"((?:[^\"\\\\]|\\\\.)*)\""_s);
  const QRegularExpressionMatch track_match = regex_track_name.match(content);
  if (!track_match.hasMatch()) return QString();

  const QJsonDocument json_document = QJsonDocument::fromJson("[\"" + track_match.captured(1).toUtf8() + "\"]");
  if (!json_document.isArray() || json_document.array().count() != 1 || !json_document.array().at(0).isString()) return QString();

  return json_document.array().at(0).toString();

}
