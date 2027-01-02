/*
 * Strawberry Music Player
 * Copyright 2019-2026, Jonas Kvinge <jonas@jkvinge.net>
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
#include <QByteArrayView>
#include <QString>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>
#include <QFileInfo>
#include <QDir>
#include <QCryptographicHash>

#include "constants/filenameconstants.h"
#include "core/logging.h"
#include "transliterate.h"
#include "fileutils.h"
#include "coverutils.h"

using namespace Qt::Literals::StringLiterals;

QByteArray CoverUtils::Sha1CoverHash(const QString &artist, const QString &album, const int disc) {

  // The artist, album and disc are separated, otherwise artist "AB" with album "C" had the same hash as artist "A" with album "BC".
  // The separator is a null character, which can't be in the tags.
  QCryptographicHash hash(QCryptographicHash::Sha1);
  hash.addData(artist.toLower().toUtf8());
  hash.addData(QByteArrayView("\0", 1));
  hash.addData(album.toLower().toUtf8());
  // The discs of an album can have different covers.
  if (disc > 0) {
    hash.addData(QByteArrayView("\0", 1));
    hash.addData(QByteArray::number(disc));
  }

  return hash.result();

}

// Returns a filename of the artist and album, without path separators, and with only characters which are valid on FAT file systems.
QString CoverUtils::AlbumCoverFilename(const QString &artist, const QString &album, const QString &extension) {

  static const QRegularExpression regex_invalid_fat_characters(QLatin1String(kInvalidFatCharactersRegex), QRegularExpression::CaseInsensitiveOption);
  QString filename = Utilities::Transliterate(artist.toLower() + QLatin1Char('-') + album.toLower());
  // The path separators are removed after transliterating, which can add them, like "1/2" for "½", so the filename is never in a subdirectory.
  filename = filename.remove(u'/')
               .remove(u'\\')
               .replace(u' ', u'-')
               .replace("--"_L1, "-"_L1)
               .remove(regex_invalid_fat_characters)
               .simplified();

  if (!extension.isEmpty()) {
    filename.append(u'.');
    filename.append(extension);
  }

  return filename;

}

QString CoverUtils::CoverFilePath(const CoverOptions &options, const Song::Source source, const QString &artist, const QString &album, const int disc, const QString &album_id, const QString &album_dir, const QUrl &cover_url, const QString &extension) {

  QString path;
  if (source == Song::Source::Collection && options.cover_type == CoverOptions::CoverType::Album && !album_dir.isEmpty()) {
    path = album_dir;
  }
  else {
    path = Song::ImageCacheDir(source);
  }

  if (path.right(1) == QDir::separator() || path.right(1) == u'/') {
    path.chop(1);
  }

  QDir dir;
  if (!QFileInfo::exists(path) && !dir.mkpath(path)) {
    qLog(Error) << "Unable to create directory" << path;
    return QString();
  }

  QString filename;
  if (source == Song::Source::Collection &&
      options.cover_type == CoverOptions::CoverType::Album &&
      options.cover_filename == CoverOptions::CoverFilename::Pattern &&
      !options.cover_pattern.isEmpty()) {
    filename = CoverFilenameFromVariable(options, artist, album);
    filename = Utilities::Transliterate(filename);
    static const QRegularExpression regex_invalid_fat_characters(QLatin1String(kInvalidFatCharactersRegex), QRegularExpression::CaseInsensitiveOption);
    filename.remove(regex_invalid_fat_characters).remove(u'/').remove(u'\\');
    if (options.cover_lowercase) filename = filename.toLower();
    if (options.cover_replace_spaces) {
      static const QRegularExpression regex_whitespaces(u"\\s"_s);
      filename.replace(regex_whitespaces, u"-"_s);
    }
    // Leading dots and spaces are removed like for the song filenames, a filename starting with a dot is a hidden file, which the collection scan doesn't find.
    filename = Utilities::RemoveInvalidFilenamePrefix(filename);
    // When nothing but separators is left, like "-" for "%albumartist-%album", the filename would be the same for other albums, so the filename from the source is used instead, also for the names reserved on Windows.
    static const QRegularExpression regex_separators_only(u"^[\\s\\-_.]*\\z"_s);
    if (regex_separators_only.match(filename).hasMatch() || Utilities::IsWindowsReservedFilename(filename)) {
      filename.clear();
    }
    else {
      filename = ShortenFilename(filename);
      if (!extension.isEmpty()) {
        filename.append(u'.');
        filename.append(extension);
      }
    }
  }

  if (filename.isEmpty()) {
    filename = CoverFilenameFromSource(source, cover_url, artist, album, disc, album_id, extension);
  }

  QString filepath(path + QLatin1Char('/') + filename);

  return filepath;

}

// Returns a filename without extension which is short enough to be saved, a longer filename is cut, and gets a hash of the whole filename at the end, so it's not the same for other albums starting with the same text.
// The filename must be ASCII only, so the length is the same in bytes.
QString CoverUtils::ShortenFilename(const QString &filename) {

  // Most file systems have a limit of 255 bytes, this leaves room for the extension, the characters QSaveFile adds while writing, and the zeros put in front when the file already exists.
  constexpr qsizetype kMaxFilenameLength = 236;
  constexpr qsizetype kHashLength = 16;

  if (filename.length() <= kMaxFilenameLength) return filename;

  const QString hash = QString::fromLatin1(QCryptographicHash::hash(filename.toUtf8(), QCryptographicHash::Sha1).toHex().left(kHashLength));

  return filename.left(kMaxFilenameLength - kHashLength - 1) + QLatin1Char('-') + hash;

}

// Returns the ID unchanged if it is safe to use in a filename, otherwise a hash of it, for IDs from streaming servers.
QString CoverUtils::FilenameFromId(const QString &id) {

  if (id.isEmpty()) return id;

  // Longer IDs are hashed, so filenames combining several IDs stay well below the filename length limit of 255 bytes.
  // The IDs used by the servers are much shorter.
  constexpr qsizetype kMaxIdLength = 64;

  // The ID comes from the server, so only use it as it is when it can't contain path separators or start with a dot, which could write outside the cache directory.
  // \z instead of $, since $ also matches before a newline at the end.
  static const QRegularExpression regex_id(u"^[A-Za-z0-9_\\-][A-Za-z0-9_.\\-]*\\z"_s);
  // Windows reserves device names, and removes trailing dots, so such IDs can't be used as filenames there either.
  // They are hashed on all platforms, so the filenames are the same everywhere.
  if (id.length() <= kMaxIdLength && regex_id.match(id).hasMatch() && !id.endsWith(u'.') && !Utilities::IsWindowsReservedFilename(id)) return id;

  // Prefixed with a character that is not allowed in the IDs used as they are, so a hash can't be the same as another ID.
  return u"+"_s + QString::fromLatin1(QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha1).toHex());

}

QString CoverUtils::CoverFilenameFromSource(const Song::Source source, const QUrl &cover_url, const QString &artist, const QString &album, const int disc, const QString &album_id_in, const QString &extension) {

  // The album ID and the cover URL come from the server.
  const QString album_id = FilenameFromId(album_id_in);
  const QString cover_url_filename = FilenameFromId(cover_url.fileName());

  QString filename;

  switch (source) {
    case Song::Source::Jellyfin:
      if (!album_id.isEmpty()) {
        filename = album_id + QLatin1Char('-') + cover_url_filename;
        const QUrlQuery url_query(cover_url);
        // The tag comes from the server too.
        const QString image_tag = FilenameFromId(url_query.queryItemValue(u"tag"_s));
        if (!image_tag.isEmpty()) {
          filename.append(QLatin1Char('-'));
          filename.append(image_tag);
        }
        break;
      }
      [[fallthrough]];
    case Song::Source::Tidal:
      if (!album_id.isEmpty()) {
        filename = album_id + QLatin1Char('-') + cover_url_filename;
        break;
      }
      [[fallthrough]];
    case Song::Source::Subsonic:
    case Song::Source::Plex:
    case Song::Source::Spotify:
    case Song::Source::Qobuz:
      if (!album_id.isEmpty()) {
        filename = album_id;
        break;
      }
      [[fallthrough]];
    case Song::Source::Collection:
    case Song::Source::LocalFile:
    case Song::Source::CDDA:
    case Song::Source::Device:
    case Song::Source::Stream:
    case Song::Source::SomaFM:
    case Song::Source::RadioParadise:
    case Song::Source::RadioBrowser:
    case Song::Source::Unknown:
      filename = QString::fromLatin1(Sha1CoverHash(artist, album, disc).toHex());
      break;
  }

  if (!extension.isEmpty()) {
    filename.append(u'.');
    filename.append(extension);
  }

  return filename;

}

// Returns the cover pattern with the variables replaced, CoverFilePath() makes a filename of it, and adds the extension.
QString CoverUtils::CoverFilenameFromVariable(const CoverOptions &options, const QString &artist, QString album) {

  album = Song::AlbumRemoveDisc(album);

  // The variables are replaced in one pass, so variable names in the tags, like an artist named "%album", are not replaced too.
  // "%albumartist" is matched before "%album", since it starts with it.
  static const QRegularExpression regex_variables(u"%(albumartist|artist|album)"_s);
  QString filename;
  qsizetype position = 0;
  QRegularExpressionMatchIterator it = regex_variables.globalMatch(options.cover_pattern);
  while (it.hasNext()) {
    const QRegularExpressionMatch match = it.next();
    filename.append(QStringView(options.cover_pattern).mid(position, match.capturedStart() - position));
    filename.append(match.capturedView(1) == "album"_L1 ? album : artist);
    position = match.capturedEnd();
  }
  filename.append(QStringView(options.cover_pattern).mid(position));

  return filename;

}
