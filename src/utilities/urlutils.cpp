/*
 * Strawberry Music Player
 * Copyright 2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QRegularExpression>
#include <QRegularExpressionMatch>

#include "urlutils.h"

using namespace Qt::Literals::StringLiterals;

namespace Utilities {

// A URL without its user info, query and fragment, which can contain credentials, for example an access token in a stream URL, or in the fragment of an OAuth redirect.
QString UrlForLog(const QUrl &url) {

  return url.adjusted(QUrl::RemoveUserInfo | QUrl::RemoveQuery | QUrl::RemoveFragment).toString();

}

QString UrlForLog(const QByteArray &url) {

  // Local file URLs from the engine are not always encoded, and don't contain credentials.
  if (url.startsWith("file:")) return QString::fromUtf8(url);

  return UrlForLog(QUrl::fromEncoded(url));

}

// A file on a network share is a file:// URL with a hostname, QUrl::fromLocalFile() creates it for a \\host\share\file path on Windows.
// GStreamer needs the hostname as part of the path instead.
// The path must stay encoded, otherwise files with % or # in the path can't be opened.
QByteArray UrlForGStreamer(const QUrl &url) {

  if (url.isLocalFile() && !url.host().isEmpty()) {
    return "file:////" + QUrl::toPercentEncoding(url.host()) + url.path(QUrl::FullyEncoded).toUtf8();
  }

  return url.toEncoded();

}

// Text with the URLs in it without their user info, query and fragment, for example an error message from GStreamer.
QString RedactUrls(const QString &text) {

  // A URL ends at whitespace or quotes, or where another URL follows after a separator.
  static const QRegularExpression regex_url(u"[A-Za-z][A-Za-z0-9+.-]*://(?:(?![;,][A-Za-z][A-Za-z0-9+.-]*://)[^\\s\"'<>])*"_s);

  QString result = text;
  qsizetype offset = 0;
  QRegularExpressionMatch match;
  while ((match = regex_url.match(result, offset)).hasMatch()) {

    QString url_text = match.captured();

    // Punctuation at the end usually belongs to the text, not the URL.
    while (!url_text.isEmpty() && u".,;:!?)]"_s.contains(url_text.back())) {
      url_text.chop(1);
    }

    // Local file URLs don't contain credentials.
    if (url_text.startsWith("file:"_L1, Qt::CaseInsensitive)) {
      offset = match.capturedStart() + url_text.length();
      continue;
    }

    QString redacted_url;
    const QUrl url(url_text);
    if (url.isValid()) {
      redacted_url = UrlForLog(url);
    }
    else {
      // Remove the query, fragment and user info from the text when it can't be parsed as a URL.
      redacted_url = url_text;
      static const QRegularExpression regex_query_or_fragment(u"[?#]"_s);
      const qsizetype query_start = redacted_url.indexOf(regex_query_or_fragment);
      if (query_start >= 0) redacted_url.truncate(query_start);
      const qsizetype authority_start = redacted_url.indexOf("://"_L1) + 3;
      const qsizetype path_start = redacted_url.indexOf(u'/', authority_start);
      const qsizetype userinfo_end = redacted_url.lastIndexOf(u'@', path_start < 0 ? -1 : path_start);
      if (userinfo_end >= authority_start) redacted_url.remove(authority_start, userinfo_end + 1 - authority_start);
    }

    result.replace(match.capturedStart(), url_text.length(), redacted_url);
    offset = match.capturedStart() + redacted_url.length();

  }

  return result;

}

// Text with the given URL in it without its user info, query and fragment, also when the query has spaces, for example the error string of a network reply, then also with other URLs redacted.
QString RedactUrls(const QString &text, const QUrl &url) {

  QString result = text;

  // Qt writes the URL decoded in the error string of a network reply, so a value in the query can have spaces, and the URL can't be found by looking for the end of it.
  if (!url.isEmpty()) {
    const QString redacted_url = UrlForLog(url);
    const QStringList url_texts = QStringList() << url.toDisplayString() << url.toString() << url.toString(QUrl::FullyEncoded);
    for (const QString &url_text : url_texts) {
      if (!url_text.isEmpty() && url_text != redacted_url) {
        result.replace(url_text, redacted_url);
      }
    }
  }

  return RedactUrls(result);

}

// Returns the cdda URL of a CD device, the device is the path of the URL.
// Windows devices, like \\.\D: from libcdio, would be the host of the URL, which can't contain them, so the drive is put in the path as /D:.
QUrl CDDAUrlFromDevice(const QString &device) {

  // Windows drives from libcdio are like \\.\D:, libcdio also accepts the drive as D:.
  static const QRegularExpression regex_windows_drive(u"^(?:\\\\\\\\\\.\\\\)?([A-Za-z]:)$"_s);
  const QRegularExpressionMatch match = regex_windows_drive.match(device);
  if (match.hasMatch()) {
    return QUrl(u"cdda:///"_s + match.captured(1));
  }

  return QUrl(u"cdda://"_s + device);

}

// Returns the CD device from the path of a cdda URL, the path of a track URL without the track number.
QString CDDADeviceFromUrlPath(const QString &path) {

  // A Windows drive is the path without the leading slash, like /D:.
  static const QRegularExpression regex_windows_drive(u"^/([A-Za-z]:)$"_s);
  const QRegularExpressionMatch match = regex_windows_drive.match(path);
  if (match.hasMatch()) {
    return match.captured(1);
  }

  return path;

}

}  // namespace Utilities
