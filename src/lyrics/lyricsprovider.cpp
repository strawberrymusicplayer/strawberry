/*
 * Strawberry Music Player
 * Copyright 2018-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QObject>
#include <QList>
#include <QString>
#include <QRegularExpression>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "network/networkaccessmanager.h"
#include "utilities/transliterate.h"
#include "lyricsprovider.h"

using namespace Qt::Literals::StringLiterals;

// synced_lyrics is whether the provider can return synchronized lyrics, only those providers are used when searching for synchronized lyrics.
LyricsProvider::LyricsProvider(const QString &name, const bool enabled, const bool authentication_required, const bool synced_lyrics, const SharedPtr<NetworkAccessManager> network, QObject *parent)
    : HttpBaseRequest(network, parent), network_(network), name_(name), enabled_(enabled), order_(0), authentication_required_(authentication_required), synced_lyrics_(synced_lyrics) {}

// The search is started from the event loop, unless it's canceled before that.
bool LyricsProvider::StartSearchAsync(const int id, const LyricsSearchRequest &request) {

  queued_searches_.insert(id);
  QMetaObject::invokeMethod(this, [this, id, request]() {
    if (queued_searches_.remove(id)) StartSearch(id, request);
  }, Qt::QueuedConnection);

  return true;

}

// Aborts the requests of the search, SearchFinished isn't emitted for them.
void LyricsProvider::CancelSearch(const int id) {

  queued_searches_.remove(id);

  const QList<QNetworkReply*> replies = search_replies_.values(id);
  search_replies_.remove(id);
  for (QNetworkReply *reply : replies) {
    if (!replies_.removeOne(reply)) continue;
    QObject::disconnect(reply, nullptr, this, nullptr);
    reply->abort();
    reply->deleteLater();
  }

}

// Providers must add the replies of a search, so they are aborted when the search is canceled.
void LyricsProvider::AddSearchReply(const int id, QNetworkReply *reply) {

  search_replies_.insert(id, reply);
  QObject::connect(reply, &QNetworkReply::finished, this, [this, id, reply]() { search_replies_.remove(id, reply); });

}

// Returns true when the texts are the same without accents and punctuation, like "Don't" and "Don’t", or with "&" instead of "and".
// Without letters or digits, like "???", the texts must be the same.
bool LyricsProvider::TextMatches(const QString &a, const QString &b) {

  const QString slug = TextSlug(QString(a).replace(u'&', " and "_L1));
  if (slug.isEmpty()) return a.trimmed().compare(b.trimmed(), Qt::CaseInsensitive) == 0;

  return slug == TextSlug(QString(b).replace(u'&', " and "_L1));

}

// Returns true when the title found is the requested title, the title found can have qualifiers in brackets like " (feat. ...)" or " (Live)" after it.
// The titles are compared without accents and punctuation, so a title written with different accents or punctuation, or a different Unicode normalization, still matches.
bool LyricsProvider::TitleMatches(const QString &requested_title, const QString &title) {

  if (TextMatches(requested_title, title)) return true;

  // Only the qualifiers in brackets are removed from the end of the title, so a different title which starts with the same words, like "Love Story" for "Love?", doesn't match.
  QString title_without_qualifiers = title;
  while (RemoveTrailingQualifier(title_without_qualifiers)) {
    if (TextMatches(requested_title, title_without_qualifiers)) return true;
  }

  return false;

}

// Removes the qualifier in brackets at the end of the title, the qualifier can have brackets in it, like " (Live (1974))".
// Returns false when the title doesn't end with a complete qualifier.
bool LyricsProvider::RemoveTrailingQualifier(QString &title) {

  const QString trimmed_title = title.trimmed();
  if (!trimmed_title.endsWith(u')') && !trimmed_title.endsWith(u']')) return false;

  int depth = 0;
  for (qsizetype i = trimmed_title.size() - 1; i >= 0; --i) {
    const QChar c = trimmed_title.at(i);
    if (c == u')' || c == u']') {
      ++depth;
    }
    else if (c == u'(' || c == u'[') {
      --depth;
      if (depth == 0) {
        title = trimmed_title.left(i).trimmed();
        return true;
      }
    }
  }

  return false;

}

// Removes guest artists and everything after them, like " feat. Other" or " (feat. Other)".
QString LyricsProvider::RemoveGuestArtists(const QString &text) {

  static const QRegularExpression regex_guest_artists(u"[\\s(\\[]+(?:feat\\.?|ft\\.|featuring)\\s.*$"_s, QRegularExpression::CaseInsensitiveOption);

  const QString result = QString(text).remove(regex_guest_artists);
  return result.isEmpty() ? text : result;

}

// Returns the title without guest artists, and without qualifiers after the title like " (Live)" or " - Remastered 2015".
// The number of a part like " (Part 2)" is kept, since the other parts are different songs.
QString LyricsProvider::ShortTitle(const QString &title) {

  static const QRegularExpression regex_part(u"\\b(?:part|pt\\.?)\\s*(?:[0-9]+|[ivx]+)\\b"_s, QRegularExpression::CaseInsensitiveOption);

  QString result = RemoveGuestArtists(title).trimmed();
  while (true) {
    QString short_title = result;
    if (!RemoveTrailingQualifier(short_title)) {
      short_title = result.left(std::max<qsizetype>(result.lastIndexOf(" - "_L1), 0)).trimmed();
    }
    if (short_title.isEmpty() || result.mid(short_title.size()).contains(regex_part)) break;
    result = short_title;
  }

  return result;

}

// Returns the text in lowercase with only ASCII letters and digits, and hyphens between the words, other punctuation is left out.
QString LyricsProvider::TextSlug(const QString &text) {

  static const QRegularExpression regex_illegal_characters(u"[^A-Za-z0-9 -]"_s);
  static const QRegularExpression regex_multiple_whitespaces(u" {2,}"_s);

  return Utilities::Transliterate(text)
    .remove(regex_illegal_characters)
    .replace(regex_multiple_whitespaces, u" "_s)
    .simplified()
    .replace(u' ', u'-')
    .toLower();

}
