/*
 * Strawberry Music Player
 * Copyright 2022-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QtConcurrentRun>
#include <QFuture>
#include <QFutureWatcher>
#include <QByteArray>
#include <QVariant>
#include <QChar>
#include <QString>
#include <QUrl>
#include <QRegularExpression>
#include <QNetworkRequest>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "network/networkaccessmanager.h"
#include "utilities/htmlutils.h"
#include "htmllyricsprovider.h"
#include "lyricssearchrequest.h"

using namespace Qt::Literals::StringLiterals;

namespace {
// Longer text is not lyrics, but a page which was not parsed correctly. Long rap songs can have more than 8000 characters.
constexpr qsizetype kMaxLyricsLength = 50000;
}  // namespace

HtmlLyricsProvider::HtmlLyricsProvider(const QString &name, const bool enabled, const QString &start_tag, const QString &end_tag, const QString &lyrics_start, const bool multiple, const SharedPtr<NetworkAccessManager> network, QObject *parent)
    : LyricsProvider(name, enabled, false, false, network, parent),
      start_tag_(start_tag),
      end_tag_(end_tag),
      lyrics_start_(lyrics_start),
      multiple_(multiple),
      start_tag_re_(start_tag),
      end_tag_re_(end_tag),
      lyrics_start_re_(lyrics_start) {}

// Without an URL for the song there is no search, since the sites can return the lyrics of another song for an URL without the title.
void HtmlLyricsProvider::StartSearch(const int id, const LyricsSearchRequest &request) {

  const QUrl url = request.artist.isEmpty() || request.title.isEmpty() ? QUrl() : Url(request);
  if (url.isEmpty()) {
    SearchFailed(id);
    return;
  }

  active_searches_.insert(id);

  QNetworkReply *reply = CreateGetRequest(url, UseFakeUserAgent());
  AddSearchReply(id, reply);
  QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, id, request]() { HandleLyricsReply(reply, id, request); });

  qLog(Debug) << name_ << "Sending request for" << url;

}

void HtmlLyricsProvider::HandleLyricsReply(QNetworkReply *reply, const int id, const LyricsSearchRequest &request) {

  if (!replies_.contains(reply)) return;
  replies_.removeAll(reply);
  QObject::disconnect(reply, nullptr, this, nullptr);
  reply->deleteLater();

  if (reply->error() != QNetworkReply::NoError) {
    if (reply->error() >= 200) {
      reply->readAll(); // QTBUG-135641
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
      reply->readAll(); // QTBUG-135641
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

  QFutureWatcher<QString> *watcher = new QFutureWatcher<QString>(this);
  QObject::connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, id, request]() {
    ParseLyricsFromHTMLFinished(watcher, id, request);
  });
  watcher->setFuture(QtConcurrent::run([content = QString::fromUtf8(data), start_re = start_tag_re_, end_re = end_tag_re_, lyrics_re = lyrics_start_re_, multiple = multiple_]() {
    return ParseLyricsFromHTML(content, start_re, end_re, lyrics_re, multiple);
  }));

}

// A "<div>" or heading starts a new line, like the advertisement between two lines on eLyrics.net, unless there already is a line break.
QString HtmlLyricsProvider::ParseLyricsFromHTML(const QString &content, const QRegularExpression &start_tag, const QRegularExpression &end_tag, const QRegularExpression &lyrics_start, const bool multiple, const QList<QRegularExpression> &regex_removes) {

  QString lyrics;
  qint64 start_idx = 0;

  do {

    QRegularExpressionMatch rematch = lyrics_start.match(content, start_idx);
    if (!rematch.hasMatch()) break;

    const qint64 start_lyrics_idx = rematch.capturedEnd();
    qint64 end_lyrics_idx = -1;

    // Find the index of the end tag.
    qint64 idx = start_lyrics_idx;
    QRegularExpressionMatch rematch_start_tag;
    QRegularExpressionMatch rematch_end_tag;
    int tags = 1;
    do {
      rematch_start_tag = start_tag.match(content, idx);
      const qint64 start_tag_idx = rematch_start_tag.hasMatch() ? rematch_start_tag.capturedStart() : -1;
      rematch_end_tag = end_tag.match(content, idx);
      const qint64 end_tag_idx = rematch_end_tag.hasMatch() ? rematch_end_tag.capturedStart() : -1;
      if (rematch_start_tag.hasMatch() && start_tag_idx <= end_tag_idx) {
        ++tags;
        idx = start_tag_idx + rematch_start_tag.capturedLength();
      }
      else if (rematch_end_tag.hasMatch()) {
        --tags;
        idx = end_tag_idx + rematch_end_tag.capturedLength();
        if (tags == 0) {
          end_lyrics_idx = rematch_end_tag.capturedStart();
          start_idx = rematch_end_tag.capturedEnd();
        }
      }
      else {
        // There are more start tags, but no end tags left, so the lyrics are never closed, and idx would not move forward.
        break;
      }
    } while (tags > 0 && (rematch_start_tag.hasMatch() || rematch_end_tag.hasMatch()));

    // Without an end tag, start_idx is not moved forward, so searching again would find the same lyrics forever.
    if (end_lyrics_idx == -1) break;

    if (end_lyrics_idx != -1 && start_lyrics_idx < end_lyrics_idx) {
      if (!lyrics.isEmpty()) {
        lyrics.append(u'\n');
      }
      lyrics.append(content.mid(start_lyrics_idx, end_lyrics_idx - start_lyrics_idx).remove(u'\r').remove(u'\n').remove(u'\t'));
    }

  } while (start_idx > 0 && multiple);

  for (auto it = regex_removes.cbegin(); it != regex_removes.cend(); it++) {
    lyrics.remove(*it);
  }
  static const QRegularExpression regex_html_tag_a(u"<a [^>]*>[^<]*</a>"_s);
  static const QRegularExpression regex_html_tag_script(u"<script>[^>]*</script>"_s);
  static const QRegularExpression regex_html_tag_div(u"<div [^>]*>×</div>"_s);
  static const QRegularExpression regex_html_tag_br(u"<br[^>]*>"_s);
  static const QRegularExpression regex_html_tag_p_close(u"</p>"_s);
  static const QRegularExpression regex_html_tags_block(u"</?(?:div|h[1-6])\\b[^>]*>"_s, QRegularExpression::CaseInsensitiveOption);
  static const QRegularExpression regex_html_tags(u"<[^>]*>"_s);
  static const QRegularExpression regex_block_at_newline(u"(?<=\\n)[\\x{fdd0} ]*\\x{fdd0}|\\x{fdd0}[\\x{fdd0} ]*(?=\\n)"_s);
  static const QRegularExpression regex_block(u"\\x{fdd0}[\\x{fdd0} ]*"_s);
  static const QRegularExpression regex_newlines_squash(u"\\n{3,}"_s);
  lyrics.remove(regex_html_tag_a)
        .remove(regex_html_tag_script)
        .remove(regex_html_tag_div)
        .replace(regex_html_tag_br, u"\n"_s)
        .replace(regex_html_tag_p_close, u"\n\n"_s)
        .replace(regex_html_tags_block, QString(QChar(0xFDD0)))
        .remove(regex_html_tags)
        .remove(regex_block_at_newline)
        .replace(regex_block, u"\n"_s)
        .replace(regex_newlines_squash, u"\n\n"_s);
  lyrics = lyrics.trimmed();

  if (lyrics.size() > kMaxLyricsLength || lyrics.contains("there are no lyrics to"_L1, Qt::CaseInsensitive) || IsNoLyricsNote(lyrics)) {
    return QString();
  }

  return Utilities::DecodeHtmlEntities(lyrics).trimmed();

}

// Returns true when the whole text is a note that the song is an instrumental, or that the lyrics are not added yet.
// Lyrics with the same words in them, like "[Instrumental]" between the verses, are not a note.
bool HtmlLyricsProvider::IsNoLyricsNote(const QString &text) {

  static const QRegularExpression regex_note(
    u"^(?:"
    "[(\\[]?\\s*instrumental\\s*[)\\]]?\\.?|"
    "[^\\n]* is an instrumental track; it has no lyrics\\.?|"
    "lyrics to [^\\n]* are being added; check back soon\\.?|"
    "m\\x{fa}sica instrumental\\s*esta m\\x{fa}sica n\\x{e3}o possui letra\\.?"
    ")$"_s, QRegularExpression::CaseInsensitiveOption);

  return regex_note.match(text).hasMatch();

}

void HtmlLyricsProvider::ParseLyricsFromHTMLFinished(QFutureWatcher<QString> *watcher, const int id, const LyricsSearchRequest &request) {

  watcher->deleteLater();
  const QString lyrics = watcher->result();
  LyricsSearchResults results;
  if (lyrics.isEmpty() || lyrics.contains("we do not have the lyrics for"_L1, Qt::CaseInsensitive)) {
    qLog(Debug) << name_ << "No lyrics for" << request.artist << request.album << request.title;
  }
  else {
    qLog(Debug) << name_ << "Got lyrics for" << request.artist << request.album << request.title;
    results << LyricsSearchResult(lyrics);
  }
  EndSearch(id, request, results);

}

// Without lyrics for a song with guest artists or qualifiers after the title, the search is repeated without them, most sites only have the song without them.
// The whole title is used first, since it can have brackets on the site too.
// After that, the search is repeated with the alternative names of the artist, if the site has any.
void HtmlLyricsProvider::EndSearch(const int id, const LyricsSearchRequest &request, const LyricsSearchResults &results) {

  // The search can be canceled while the page is parsed.
  if (!active_searches_.contains(id)) return;

  if (results.isEmpty()) {
    LyricsSearchRequest short_request = request;
    short_request.artist = RemoveGuestArtists(request.artist);
    short_request.title = ShortTitle(request.title);
    if (Url(short_request) != Url(request)) {
      StartSearch(id, short_request);
      return;
    }
    short_request.artist = AlternativeArtist(short_request.artist);
    if (!short_request.artist.isEmpty()) {
      StartSearch(id, short_request);
      return;
    }
  }

  active_searches_.remove(id);
  Q_EMIT SearchFinished(id, results);

}

// Returns the next name to search for when there are no lyrics for the artist, or an empty string when there are no more names.
QString HtmlLyricsProvider::AlternativeArtist(const QString &artist) const {

  Q_UNUSED(artist)

  return QString();

}

// Ends the search without repeating it, when the site can't be reached or returns an error.
void HtmlLyricsProvider::SearchFailed(const int id) {

  active_searches_.remove(id);
  Q_EMIT SearchFinished(id);

}

void HtmlLyricsProvider::CancelSearch(const int id) {

  active_searches_.remove(id);
  LyricsProvider::CancelSearch(id);

}
