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
#include "songlyricscomlyricsprovider.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr char kUrl[] = "https://www.songlyrics.com/";
constexpr char kStartTag[] = "<div[^>]*>";
constexpr char kEndTag[] = "<\\/div>";
constexpr char kLyricsStart[] = "<div id=\"songLyricsDiv\"[^>]+>";
}  // namespace

SongLyricsComLyricsProvider::SongLyricsComLyricsProvider(const SharedPtr<NetworkAccessManager> network, QObject *parent)
    : HtmlLyricsProvider(u"songlyrics.com"_s, true, QLatin1String(kStartTag), QLatin1String(kEndTag), QLatin1String(kLyricsStart), false, network, parent) {}

// Returns an empty URL when nothing is left of the artist or title, like for "???".
QUrl SongLyricsComLyricsProvider::Url(const LyricsSearchRequest &request) {

  const QString artist = StringFixup(request.artist);
  const QString title = StringFixup(request.title);
  if (artist.isEmpty() || title.isEmpty()) return QUrl();

  return QUrl(QLatin1String(kUrl) + artist + QLatin1Char('/') + title + "-lyrics/"_L1);

}

// The URL has hyphens instead of apostrophes, but not at the start or end, like "don-t-stop-believin" for "Don't Stop Believin'".
// Other punctuation is left out, like "acdc" for "AC/DC".
QString SongLyricsComLyricsProvider::StringFixup(const QString &text) {

  static const QRegularExpression regex_illegal_characters(u"[^\\w0-9\\- ]"_s);
  static const QRegularExpression regex_multiple_whitespaces(u" {2,}"_s);
  static const QRegularExpression regex_multiple_dashes(u"(-)\\1+"_s);
  static const QRegularExpression regex_outer_dashes(u"^-|-$"_s);

  return Utilities::Transliterate(text)
             .replace(u'\'', u'-')
             .remove(regex_illegal_characters)
             .replace(regex_multiple_whitespaces, u" "_s)
             .simplified()
             .replace(u' ', u'-')
             .replace(regex_multiple_dashes, u"-"_s)
             .remove(regex_outer_dashes)
             .toLower();

}
