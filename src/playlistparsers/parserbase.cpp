/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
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

#include <QtGlobal>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringView>
#include <QRegularExpression>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "tagger/taggerclient.h"
#include "collection/collectionbackend.h"
#include "constants/playlistsettings.h"
#include "parserbase.h"

using namespace Qt::Literals::StringLiterals;

ParserBase::ParserBase(const SharedPtr<TaggerClient> tagger_client, const SharedPtr<CollectionBackendInterface> collection_backend, QObject *parent)
    : QObject(parent), tagger_client_(tagger_client), collection_backend_(collection_backend), stopped_(false) {}

// Returns the URL of a relative location in a playlist which was downloaded, other locations are returned as they are.
QString ParserBase::ResolveLocation(const QString &location) const {

  if (base_url_.isEmpty() || location.isEmpty() || HasUrlScheme(location)) return location;

  // Windows paths with a drive or a network share are not relative to the URL.
  static const QRegularExpression regex_windows_path(u"^([a-z]:[\\\\/]|\\\\\\\\)"_s, QRegularExpression::CaseInsensitiveOption);
  if (location.contains(regex_windows_path)) return location;

  // The location can be a URL, or a file name which is not encoded, like "100% #1.mp3".
  QString relative_url = location;
  static const QRegularExpression regex_percent_not_encoded(u"%(?![0-9a-f]{2})"_s, QRegularExpression::CaseInsensitiveOption);
  if (relative_url.contains(regex_percent_not_encoded)) {
    relative_url.replace(u'%', "%25"_L1);
  }
  relative_url.replace(u'#', "%23"_L1);
  // A colon in the first part of the path would be read as the end of a URL scheme.
  if (!relative_url.startsWith(u'/') && !relative_url.startsWith(u'?')) {
    relative_url.prepend("./"_L1);
  }

  return QString::fromLatin1(base_url_.resolved(QUrl(relative_url)).toEncoded());

}

// Whether the location starts like a URL, which a relative path like "Tron: Legacy/01.flac" does too.
bool ParserBase::HasUrlScheme(const QString &location) {

  static const QRegularExpression regex_url_schema(u"^[a-z]{2,}:"_s, QRegularExpression::CaseInsensitiveOption);
  return location.contains(regex_url_schema);

}

// Whether the location is a URL, and not a relative path to an existing file which starts like a URL.
bool ParserBase::IsUrl(const QString &location, const QDir &dir) {

  if (!HasUrlScheme(location)) return false;

  return location.contains("://"_L1) || !QFileInfo::exists(dir.absoluteFilePath(location));

}

// Returns the absolute path of a file in a playlist in the directory.
// On Windows, a path without a drive is on the same drive or network share as the playlist.
QString ParserBase::AbsoluteFilename(const QString &filename, const QDir &dir) {

#ifdef Q_OS_WIN
  // QDir::isAbsolutePath() is also true for a path without a drive, like "\Music\01.flac", which would be used on the current drive of the application.
  const QString path = QDir::fromNativeSeparators(filename);
  if (path.startsWith(u'/') && !path.startsWith("//"_L1)) {
    const QString dir_path = dir.absolutePath();
    // QDir::absoluteFilePath() only handles a drive, not a network share like "//server/share".
    if (dir_path.startsWith("//"_L1)) {
      return dir_path.section(u'/', 0, 3) + path;
    }
    if (dir_path.length() >= 2 && dir_path.at(0).isLetter() && dir_path.at(1) == u':') {
      return dir_path.left(2) + path;
    }
    // QDir::absoluteFilePath() returns an empty string when the directory has no drive either, then there is no drive to use.
    return filename;
  }
#endif

  return QDir::isAbsolutePath(filename) ? filename : dir.absoluteFilePath(filename);

}

// Returns the absolute path of a local file, or an empty string if it's a URL of something else.
QString ParserBase::LocalFilename(const QString &filename_or_url, const QDir &dir) {

  QString filename = filename_or_url;
  if (IsUrl(filename_or_url, dir)) {
    const QUrl url(filename_or_url);
    if (Song::SourceFromURL(url) != Song::Source::LocalFile) return QString();
    filename = url.toLocalFile();
  }

  return AbsoluteFilename(QDir::cleanPath(filename), dir);

}

void ParserBase::LoadSong(const QString &location, const qint64 beginning, const int track, const QDir &dir, Song &song, const bool collection_lookup) const {

  if (stopped_ || location.isEmpty()) {
    return;
  }

  const QString filename_or_url = ResolveLocation(location);

  if (IsUrl(filename_or_url, dir)) {
    QUrl url(filename_or_url);
    song.set_source(Song::SourceFromURL(url));
    if (song.is_stream()) {
      // QUrl::fromUserInput() is not used, it reads a location like "subsonic:1234" as host and port, and returns "http://subsonic:1234".
      if (url.host() == "open.spotify.com"_L1 && url.path().startsWith("/track/"_L1)) {
        song.set_source(Song::Source::Spotify);
        url.setScheme("spotify"_L1);
        url.setHost(QString());
        url.setPath(url.path().remove(0, 1).replace(u'/', u':'));
      }
      song.set_url(url);
      song.set_filetype(Song::FileType::Stream);
      song.set_valid(true);
      return;
    }
    if (song.source() != Song::Source::LocalFile) {
      qLog(Error) << "Don't know how to handle" << url;
      Q_EMIT Error(tr("Don't know how to handle %1").arg(filename_or_url));
      return;
    }
  }

  const QString filename = LocalFilename(filename_or_url, dir);
  const QUrl url = QUrl::fromLocalFile(filename);

  // Search the collection
  if (collection_backend_ && collection_lookup) {
    Song collection_song;
    if (track > 0) {
      collection_song = collection_backend_->GetSongByUrlAndTrack(url, track);
    }
    if (!collection_song.is_valid()) {
      collection_song = collection_backend_->GetSongByUrl(url, beginning);
    }
    // Try canonical path
    if (!collection_song.is_valid()) {
      const QString canonical_filepath = QFileInfo(filename).canonicalFilePath();
      if (canonical_filepath != filename) {
        const QUrl canonical_filepath_url = QUrl::fromLocalFile(canonical_filepath);
        if (track > 0) {
          collection_song = collection_backend_->GetSongByUrlAndTrack(canonical_filepath_url, track);
        }
        if (!collection_song.is_valid()) {
          collection_song = collection_backend_->GetSongByUrl(canonical_filepath_url, beginning);
        }
      }
    }
    // If it was found in the collection then use it, otherwise load metadata from disk.
    if (collection_song.is_valid()) {
      song = collection_song;
      return;
    }
  }

  // Check if the file exists before trying to read it
  if (!QFile::exists(filename)) {
    qLog(Error) << "File does not exist:" << filename;
    Q_EMIT Error(tr("File %1 does not exist").arg(filename));
    return;
  }

  if (tagger_client_) {
    const TaggerResult result = tagger_client_->ReadFileBlocking(filename, song);
    if (!result.success()) {
      qLog(Error) << "Could not read file" << filename << result.error_string();
      Q_EMIT Error(tr("Could not read file %1: %2").arg(filename, result.error_string()));
    }
  }

}

// Loads a song.  If filename_or_url is a URL (with a scheme other than "file") then it is set on the song and the song marked as a stream.
// Also sets the song's metadata by searching in the Collection, or loading from the file as a fallback.
// This function should always be used when loading a playlist.
Song ParserBase::LoadSong(const QString &filename_or_url, const qint64 beginning, const int track, const QDir &dir, const bool collection_lookup) const {

  Song song(Song::Source::LocalFile);
  LoadSong(filename_or_url, beginning, track, dir, song, collection_lookup);

  return song;

}

// Like LoadSong(), but a local file which doesn't exist is returned as a song with its path and filename, as it's inserted before the tags are loaded, so it can be played when the file is back.
Song ParserBase::LoadSongOrMissingFile(const QString &location, const int track, const QDir &dir, const bool collection_lookup) const {

  const QString filename_or_url = ResolveLocation(location);
  Song song = LoadSong(filename_or_url, 0, track, dir, collection_lookup);
  if (song.url().isEmpty() && !filename_or_url.isEmpty()) {
    const QString filename = LocalFilename(filename_or_url, dir);
    if (!filename.isEmpty()) song.InitFromFilePartial(filename, QFileInfo(filename));
  }

  return song;

}

// Playlists with an entry per line can't have line breaks in a value, they're read as the end of the line.
bool ParserBase::HasLineBreak(const QString &text) {

  return text.contains(u'\n') || text.contains(u'\r');

}

QString ParserBase::WithoutLineBreaks(const QString &text) {

  if (!HasLineBreak(text)) return text;

  QString single_line = text;
  single_line.replace("\r\n"_L1, " "_L1);
  single_line.replace(u'\r', u' ');
  single_line.replace(u'\n', u' ');

  return single_line;

}

// If the URL is a file:// URL then returns its path, absolute or relative to the directory depending on the path_type option.
// Otherwise, returns the URL as is. This function should always be used when saving a playlist.
QString ParserBase::URLOrFilename(const QUrl &url, const QDir &dir, const PlaylistSettings::PathType path_type) {

  if (!url.isLocalFile()) return url.toString();

  const QString filename = url.toLocalFile();

  if (path_type != PlaylistSettings::PathType::Absolute && QDir::isAbsolutePath(filename)) {
    QString relative = dir.relativeFilePath(filename);
    if (relative.startsWith("../"_L1)) {
      const QFileInfo fileinfo(filename);
      const QString canonical_dir = fileinfo.dir().canonicalPath();
      if (!canonical_dir.isEmpty()) {
        const QString resolved = dir.relativeFilePath(QDir(canonical_dir).filePath(fileinfo.fileName()));
        QStringView original_tail(relative);
        QStringView resolved_tail(resolved);
        while (original_tail.startsWith("../"_L1) && resolved_tail.startsWith("../"_L1)) {
          original_tail = original_tail.sliced(3);
          resolved_tail = resolved_tail.sliced(3);
        }
        if (original_tail.startsWith("../"_L1) && !resolved_tail.startsWith("../"_L1) && !QDir::isAbsolutePath(resolved)) {
          relative = resolved;
        }
      }
    }

    if (!relative.startsWith("../"_L1) || path_type == PlaylistSettings::PathType::Relative) {
      // A path like "Tron: Legacy/01.flac" would be read as a URL, so it needs a path in front of it.
      return HasUrlScheme(relative) ? "./"_L1 + relative : relative;
    }
  }

  return filename;

}
