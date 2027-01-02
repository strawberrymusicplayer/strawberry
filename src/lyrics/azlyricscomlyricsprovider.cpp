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
#include "azlyricscomlyricsprovider.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr char kUrl[] = "https://www.azlyrics.com/lyrics/";
constexpr char kStartTag[] = "<div>";
constexpr char kEndTag[] = "</div>";
constexpr char kLyricsStart[] = "<!-- Usage of azlyrics.com content by any third-party lyrics provider is prohibited by our licensing agreement. Sorry about that. -->";
}  // namespace

AzLyricsComLyricsProvider::AzLyricsComLyricsProvider(const SharedPtr<NetworkAccessManager> network, QObject *parent)
    : HtmlLyricsProvider(u"azlyrics.com"_s, true, QLatin1String(kStartTag), QLatin1String(kEndTag), QLatin1String(kLyricsStart), false, network, parent) {}

// Returns an empty URL when nothing is left of the artist or title, like for "???".
QUrl AzLyricsComLyricsProvider::Url(const LyricsSearchRequest &request) {

  const QString artist = ArtistFixup(request.artist);
  const QString title = StringFixup(request.title);
  if (artist.isEmpty() || title.isEmpty()) return QUrl();

  return QUrl(QLatin1String(kUrl) + artist + QLatin1Char('/') + title + u".html"_s);

}

// The URL doesn't have "The" or "A" at the start of the artist, like "beatles" for "The Beatles", except for the band "The The".
QString AzLyricsComLyricsProvider::ArtistFixup(const QString &artist) {

  static const QRegularExpression regex_article(u"^\\s*(the|a)\\s+(?!the\\s*$)"_s, QRegularExpression::CaseInsensitiveOption);
  return StringFixup(QString(artist).remove(regex_article));

}

// The URL only has letters and digits, like "jayz" for "Jay-Z".
QString AzLyricsComLyricsProvider::StringFixup(const QString &text) {

  static const QRegularExpression regex_illegal_characters(u"[^A-Za-z0-9]"_s);
  return Utilities::Transliterate(text).remove(regex_illegal_characters).toLower();

}
