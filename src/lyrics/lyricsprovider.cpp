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
#include <QStringList>
#include <QRegularExpression>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "network/networkaccessmanager.h"
#include "utilities/transliterate.h"
#include "lyricsprovider.h"

using namespace Qt::Literals::StringLiterals;

namespace {
constexpr char16_t kPartPattern[] = u"\\b(?:part|pt\\.?)\\s*([0-9]+|[ivx]+|one|two|three|four|five|six|seven|eight|nine|ten)\\b";
}  // namespace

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
// A slash can be left out or be between words, so "AC/DC" is the same as "ACDC", and "Numb/Encore" the same as "Numb / Encore".
// Without letters or digits, like "???", the texts must be the same.
bool LyricsProvider::TextMatches(const QString &a, const QString &b) {

  const QString text_a = QString(a).replace(u'&', " and "_L1);
  const QString text_b = QString(b).replace(u'&', " and "_L1);

  const QString slug = TextSlug(text_a);
  if (slug.isEmpty()) return a.trimmed().compare(b.trimmed(), Qt::CaseInsensitive) == 0;

  return slug == TextSlug(text_b) || TextSlug(QString(text_a).replace(u'/', u' ')) == TextSlug(QString(text_b).replace(u'/', u' '));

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

  QString result = RemoveGuestArtists(title).trimmed();
  while (true) {
    QString short_title = result;
    if (!RemoveTrailingQualifier(short_title)) {
      short_title = result.left(std::max<qsizetype>(result.lastIndexOf(" - "_L1), 0)).trimmed();
    }
    if (short_title.isEmpty() || !PartNumber(result.mid(short_title.size())).isEmpty()) break;
    result = short_title;
  }

  return result;

}

// Returns the number of the part in the title, like "2" for "Home (Part 2)", "Home - Pt. II" and "Home, Part Two", or an empty string without one.
QString LyricsProvider::PartNumber(const QString &title) {

  static const QRegularExpression regex_part(QString::fromUtf16(kPartPattern), QRegularExpression::CaseInsensitiveOption);
  static const QStringList roman_numbers = QStringList() << u"i"_s << u"ii"_s << u"iii"_s << u"iv"_s << u"v"_s << u"vi"_s << u"vii"_s << u"viii"_s << u"ix"_s << u"x"_s;
  static const QStringList number_words = QStringList() << u"one"_s << u"two"_s << u"three"_s << u"four"_s << u"five"_s << u"six"_s << u"seven"_s << u"eight"_s << u"nine"_s << u"ten"_s;

  const QString number = regex_part.match(title).captured(1).toLower();
  const qsizetype idx = std::max(roman_numbers.indexOf(number), number_words.indexOf(number));
  return idx >= 0 ? QString::number(idx + 1) : number;

}

// Returns the title with the part written as "Part 2", in brackets when it's after a comma, colon or hyphen, so "Home - Part Two" and "Home, Pt. 2" are both "Home (Part 2)".
QString LyricsProvider::NormalizePart(const QString &title) {

  // A separator inside brackets, like in "Home (Live, Part 2)", is kept.
  static const QRegularExpression regex_part(u"(\\s*[,:\\-\\x{2013}]\\s*(?![^(\\[]*[)\\]]))?"_s + QString::fromUtf16(kPartPattern), QRegularExpression::CaseInsensitiveOption);

  const QRegularExpressionMatch match = regex_part.match(title);
  if (!match.hasMatch()) return title;

  const QString part = u"Part "_s + PartNumber(title);
  return QString(title).replace(match.capturedStart(), match.capturedLength(), match.captured(1).isEmpty() ? part : QString(u" ("_s + part + u')'));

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
