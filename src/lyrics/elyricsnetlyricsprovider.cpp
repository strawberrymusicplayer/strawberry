/*
 * Strawberry Music Player
 * Copyright 2023-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QString>
#include <QUrl>
#include <QRegularExpression>

#include "includes/shared_ptr.h"
#include "network/networkaccessmanager.h"
#include "utilities/transliterate.h"
#include "lyricssearchrequest.h"
#include "elyricsnetlyricsprovider.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr char kUrl[] = "https://www.elyrics.net/read/";
constexpr char kStartTag[] = "<div[^>]*>";
constexpr char kEndTag[] = "<\\/div>";
constexpr char kLyricsStart[] = "<div id='inlyr'[^>]*>";
}  // namespace

ElyricsNetLyricsProvider::ElyricsNetLyricsProvider(const SharedPtr<NetworkAccessManager> network, QObject *parent)
    : HtmlLyricsProvider(u"elyrics.net"_s, true, QLatin1String(kStartTag), QLatin1String(kEndTag), QLatin1String(kLyricsStart), false, network, parent) {}

// Artists are in a folder with the first character of the artist in the URL, and all artists starting with a digit are in the folder "0-9".
QUrl ElyricsNetLyricsProvider::Url(const LyricsSearchRequest &request) {

  const QString artist = ArtistFixup(request.artist);
  const QString folder = !artist.isEmpty() && artist.at(0).isDigit() ? u"0-9"_s : artist.left(1);

  return QUrl(QLatin1String(kUrl) + folder + QLatin1Char('/') + artist + "-lyrics/"_L1 + StringFixup(request.title) + "-lyrics.html"_L1);

}

// The URL doesn't have "The" at the start of the artist, like "beatles" for "The Beatles".
QString ElyricsNetLyricsProvider::ArtistFixup(const QString &artist) {

  static const QRegularExpression regex_article(u"^\\s*the\\s+(?=\\S)"_s, QRegularExpression::CaseInsensitiveOption);
  return StringFixup(QString(artist).remove(regex_article));

}

QString ElyricsNetLyricsProvider::StringFixup(const QString &text) {

  static const QRegularExpression regex_illegal_characters(u"[^\\w0-9_,&!.:\\-\\(\\) ]"_s);
  static const QRegularExpression regex_duplicate_whitespaces(u" {2,}"_s);

  return Utilities::Transliterate(text)
    .replace(regex_illegal_characters, u"_"_s)
    .replace(regex_duplicate_whitespaces, u" "_s)
    .simplified()
    .replace(u' ', u'-')
    .toLower();

}
