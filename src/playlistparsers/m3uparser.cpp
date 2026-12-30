/*
 * Strawberry Music Player
 * This file was part of Clementine.
 * Copyright 2010, David Sansome <me@davidsansome.com>
 * Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#include <QObject>
#include <QIODevice>
#include <QDir>
#include <QBuffer>
#include <QByteArray>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QSet>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QStringDecoder>
#include <QUrl>
#include <QSettings>

#include "includes/shared_ptr.h"
#include "core/logging.h"
#include "core/settings.h"
#include "constants/timeconstants.h"
#include "constants/playlistsettings.h"
#include "utilities/textencodingutils.h"
#include "parserbase.h"
#include "m3uparser.h"

using namespace Qt::Literals::StringLiterals;

class CollectionBackendInterface;

namespace {
// Players ignore extended tags they don't know.
constexpr char kCueTrackTag[] = "#EXTSTRAWBERRYTRACK:";
}  // namespace

M3UParser::M3UParser(const SharedPtr<TaggerClient> tagger_client, const SharedPtr<CollectionBackendInterface> collection_backend, QObject *parent)
    : ParserBase(tagger_client, collection_backend, parent) {}

ParserBase::LoadResult M3UParser::Load(QIODevice *device, const QString &playlist_path, const QDir &dir, const bool collection_lookup) const {

  // Seed the active-path set with the parent playlist's own canonical path so that a child referencing the parent is detected as a cycle.
  QSet<QString> ancestors;
  if (!playlist_path.isEmpty()) {
    const QString canonical = QFileInfo(playlist_path).canonicalFilePath();
    if (!canonical.isEmpty()) {
      ancestors.insert(canonical);
    }
  }

  // Cache each nested file's fully-expanded tracks by canonical path so a playlist referenced more than once is parsed only once.
  QHash<QString, SongList> expanded;

  SongList songs;
  ParsePlaylistData(device, dir, ancestors, expanded, 0, collection_lookup, songs);

  return songs;

}

// Returns the percent decoded location if the location was saved percent encoded, because the playlist's encoding can't represent it.
// A file name can contain a percent sign as well, so it's only decoded when the file is found that way, and not without decoding.
QString M3UParser::DecodeLocation(const QString &location, const QDir &dir) {

  // URLs are decoded when they are loaded.
  if (!location.contains(u'%') || HasUrlScheme(location)) return location;

  const QString decoded_location = QUrl::fromPercentEncoding(location.toUtf8());
  if (decoded_location == location || QFileInfo::exists(AbsoluteFilename(location, dir)) || !QFileInfo::exists(AbsoluteFilename(decoded_location, dir))) {
    return location;
  }

  return decoded_location;

}

// Returns true when a playlist entry is a local (non-URL) reference to another .m3u/.m3u8 file, which must be expanded rather than loaded as a track.
// Remote or stream URLs (those carrying a URL scheme, such as an HLS http .m3u8) are left for LoadSong to turn into a stream, matching its own URL-scheme detection.
bool M3UParser::IsNestedPlaylistReference(const QString &line, const QDir &dir) {

  // A URL scheme (http, https, file, and so on) marks a stream or remote entry that LoadSong handles as a track, so only local paths are expanded as nested playlists.
  // Reuse the same scheme detection LoadSong applies so the two stay in agreement.
  if (IsUrl(line, dir)) {
    return false;
  }

  const QString suffix = QFileInfo(line).suffix();
  return suffix.compare("m3u"_L1, Qt::CaseInsensitive) == 0 || suffix.compare("m3u8"_L1, Qt::CaseInsensitive) == 0;

}

// Parses playlist data read from device, appending resolved tracks to ret.
// Local nested .m3u/.m3u8 references are expanded via LoadNested while every other entry loads as a track.
// Shared by the top-level Load and each nested descent so entry detection lives in one place.
void M3UParser::ParsePlaylistData(QIODevice *device, const QDir &dir, QSet<QString> &ancestors, QHash<QString, SongList> &expanded, const int depth, const bool collection_lookup, SongList &ret) const {

  M3UType type = M3UType::STANDARD;
  Metadata current_metadata;

  QString data = Utilities::TextFromData(device->readAll());
  data.replace(u'\r', u'\n');
  data.replace("\n\n"_L1, "\n"_L1);
  QByteArray bytes = data.toUtf8();
  QBuffer buffer(&bytes);
  if (!buffer.open(QIODevice::ReadOnly)) return;

  QString line = QString::fromUtf8(buffer.readLine()).trimmed();
  if (line.startsWith("#EXTM3U"_L1)) {
    // This is in extended M3U format.
    type = M3UType::EXTENDED;
    line = QString::fromUtf8(buffer.readLine()).trimmed();
  }

  Q_FOREVER {
    if (line.startsWith(u'#')) {
      // Extended info or comment.
      if (type == M3UType::EXTENDED && line.startsWith(QLatin1String(kCueTrackTag))) {
        current_metadata.track = line.mid(static_cast<qsizetype>(strlen(kCueTrackTag))).toInt();
      }
      // Only #EXTINF has the length, artist and title, the other tags, like #EXTBYT with the size of the file, are not the length.
      else if (type == M3UType::EXTENDED && line.startsWith("#EXTINF:"_L1)) {
        if (!ParseMetadata(line, current_metadata)) {
          qLog(Warning) << "Failed to parse metadata: " << line;
        }
      }
    }
    else if (!line.isEmpty()) {
      const QString location = DecodeLocation(ResolveLocation(line), dir);
      if (IsNestedPlaylistReference(location, dir)) {
        // Nested playlist reference — expand recursively instead of treating as a track.
        // Discard any preceding #EXTINF because metadata describes tracks, not playlists.
        current_metadata = Metadata();
        LoadNested(location, dir, ancestors, expanded, depth, collection_lookup, ret);
      }
      else {
        Song song = LoadSongOrMissingFile(location, current_metadata.track, dir, collection_lookup);
        // The collection has the metadata of the song, like with the other playlist formats.
        if (song.source() != Song::Source::Collection) {
          if (!current_metadata.title.isEmpty()) {
            song.set_title(current_metadata.title);
          }
          if (!current_metadata.artist.isEmpty()) {
            song.set_artist(current_metadata.artist);
          }
          if (current_metadata.length > 0) {
            song.set_length_nanosec(current_metadata.length);
          }
        }
        // A URL which can't be handled has no URL in the song.
        if (!song.url().isEmpty()) ret << song;

        current_metadata = Metadata();
      }
    }
    if (buffer.atEnd()) {
      break;
    }
    line = QString::fromUtf8(buffer.readLine()).trimmed();
  }

  buffer.close();

}

// Expands a single nested .m3u/.m3u8 reference into ret.
// ancestors holds the canonical paths currently on the recursion path and detects true cycles, while expanded memoizes each file's parsed tracks keyed by remaining depth budget so a repeated or diamond reference is not parsed again.
// Recursion depth is bounded by kMaxNestingDepth.
void M3UParser::LoadNested(const QString &filename, const QDir &dir, QSet<QString> &ancestors, QHash<QString, SongList> &expanded, const int depth, const bool collection_lookup, SongList &ret) const {

  if (depth >= kMaxNestingDepth) {
    qLog(Warning) << "Nested playlist depth cap reached, skipping:" << filename;
    return;
  }

  // Resolve the reference path against the current directory.
  const QString abs_path = AbsoluteFilename(QDir::cleanPath(filename), dir);

  // Identify the file by its canonical path when it resolves on disk, otherwise by the cleaned absolute path.
  const QString key = QFileInfo(abs_path).canonicalFilePath();
  const QString file_key = key.isEmpty() ? abs_path : key;

  // A reference back to a file already on the active recursion path is a genuine cycle, so skip it.
  if (ancestors.contains(file_key)) {
    qLog(Warning) << "Nested playlist cycle detected, skipping:" << abs_path;
    return;
  }

  // A file already expanded on another branch is a repeated or diamond reference, not a cycle, so reuse its tracks instead of parsing it again.
  // The remaining depth budget bounds how deep this expansion may go, so it is part of the cache key: a result truncated under a tighter budget must not be reused where more budget remains.
  const QString cache_key = file_key + u':' + QString::number(kMaxNestingDepth - depth);
  const QHash<QString, SongList>::const_iterator cached = expanded.constFind(cache_key);
  if (cached != expanded.constEnd()) {
    ret.append(cached.value());
    return;
  }

  // Missing or unreadable references are skipped with a warning so sibling entries still load.
  QFile nested_file(abs_path);
  if (!nested_file.open(QIODevice::ReadOnly)) {
    qLog(Warning) << "Could not open nested playlist, skipping:" << abs_path;
    return;
  }

  // Mark the file as active on the recursion path before descending so a cycle within its subtree is detected.
  ancestors.insert(file_key);

  // A nested file's relative entries resolve against its own directory, and references found inside it descend one level deeper against the depth cap.
  const QDir nested_dir = QFileInfo(abs_path).dir();
  SongList nested_songs;
  ParsePlaylistData(&nested_file, nested_dir, ancestors, expanded, depth + 1, collection_lookup, nested_songs);

  nested_file.close();

  // Leaving the active path and caching the result lets a later sibling or diamond reference reuse it without being mistaken for a cycle.
  ancestors.remove(file_key);
  expanded.insert(cache_key, nested_songs);
  ret.append(nested_songs);

}

// The track info of #EXTINF, which ParseMetadata() reads back as the same artist and title.
QString M3UParser::ExtInfTrackInfo(const QString &artist, const QString &title) {

  if (!artist.isEmpty()) {
    return artist + " - "_L1 + title;
  }

  // Without an artist, only the title, unless it would be read as an artist and a title.
  if (title.contains(" - "_L1) || title.endsWith(" -"_L1)) {
    return " - "_L1 + title;
  }

  return title;

}

bool M3UParser::ParseMetadata(const QString &line, M3UParser::Metadata &metadata) {

  // Extended info, eg.
  // #EXTINF:123,Sample Artist - Sample title
  // The length can have decimals, like in HLS playlists, and can be followed by attributes, like in IPTV playlists, e.g. #EXTINF:-1 tvg-logo="logo.png" group-title="Pop, Rock",Station
  // The track info is after the first comma which is not in the quoted value of an attribute.
  const QString info = line.section(u':', 1);
  qsizetype comma = -1;
  bool quoted = false;
  for (qsizetype i = 0; i < info.size(); ++i) {
    if (info[i] == u'"') {
      quoted = !quoted;
    }
    else if (info[i] == u',' && !quoted) {
      comma = i;
      break;
    }
  }
  const QString duration_and_attributes = comma >= 0 ? info.left(comma) : info;

  bool ok = false;
  const double length = duration_and_attributes.section(u' ', 0, 0, QString::SectionSkipEmpty).toDouble(&ok);
  if (!ok) {
    return false;
  }
  // A stream has the length -1, a length which doesn't fit in nanoseconds is not used either.
  if (std::isfinite(length) && length > 0 && length < static_cast<double>(std::numeric_limits<qint64>::max() / kNsecPerSec)) {
    metadata.length = static_cast<qint64>(std::llround(length * static_cast<double>(kNsecPerSec)));
  }

  // Split at the first " - " only, the title can contain " - " too, e.g. "Artist - Title - Remastered".
  const QString track_info = comma >= 0 ? info.mid(comma + 1) : QString();
  const qsizetype separator = track_info.indexOf(u" - "_s);
  if (separator >= 0) {
    metadata.artist = track_info.left(separator).trimmed();
    metadata.title = track_info.mid(separator + 3).trimmed();
    return true;
  }

  // The line is trimmed, so "Artist - " without a title is "Artist -", and " - " without an artist and a title is " -".
  if (track_info.endsWith(" -"_L1)) {
    metadata.artist = track_info.chopped(2).trimmed();
    return true;
  }

  metadata.title = track_info;
  return true;

}

namespace {

bool IsLatin1(const QString &text) {

  return std::all_of(text.cbegin(), text.cend(), [](const QChar c) { return c.unicode() <= 0xFF; });

}

// Whether the text encoded as Latin-1 is read back as UTF-8, because the bytes are also valid UTF-8, for example "Ã©" which is read as "é".
// Utilities::TextFromData() reads data that is valid UTF-8 as UTF-8, before detecting other encodings.
bool Latin1IsReadAsUtf8(const QString &text) {

  const QByteArray latin1 = text.toLatin1();
  if (std::all_of(latin1.cbegin(), latin1.cend(), [](const char c) { return static_cast<unsigned char>(c) < 0x80; })) {
    // ASCII is the same in both.
    return false;
  }

  QStringDecoder utf8_decoder(QStringConverter::Encoding::Utf8);
  const QString utf8_text = utf8_decoder.decode(latin1);
  return !utf8_decoder.hasError();

}

}  // namespace

void M3UParser::Save(const QString &playlist_name, const SongList &songs, QIODevice *device, const QDir &dir, const PlaylistSettings::PathType path_type) const {

  Q_UNUSED(playlist_name)

  // M3U8 playlists are UTF-8, M3U playlists use the legacy Latin-1 encoding.
  // Other devices than files are written as UTF-8.
  const QFileDevice *file = qobject_cast<QFileDevice*>(device);
  const bool utf8 = !file || QFileInfo(file->fileName()).suffix().compare("m3u"_L1, Qt::CaseInsensitive) != 0;
  const auto encode = [utf8](const QString &text) { return utf8 ? text.toUtf8() : text.toLatin1(); };

  device->write("#EXTM3U\n");

  Settings s;
  s.beginGroup(PlaylistSettings::kSettingsGroup);
  bool write_metadata = s.value(PlaylistSettings::kWriteMetadata, PlaylistSettings::kDefaultWriteMetadata).toBool();
  s.endGroup();

  for (const Song &song : songs) {
    if (song.url().isEmpty()) {
      continue;
    }
    if (write_metadata || (song.is_stream() && !song.is_radio())) {
      // A line break would end the line, the rest of the title would be read as the location of the song.
      const QString meta = QStringLiteral("#EXTINF:%1,%2\n").arg(song.length_nanosec() / kNsecPerSec).arg(ExtInfTrackInfo(WithoutLineBreaks(song.artist()), WithoutLineBreaks(song.title())));
      // The metadata replaces the song's metadata when loading, so skip metadata that would be loaded changed, because Latin-1 can't represent it, or it's read back as UTF-8.
      if (utf8 || (IsLatin1(meta) && !Latin1IsReadAsUtf8(meta))) {
        device->write(encode(meta));
      }
    }
    if (CueTrack(song) > 0) {
      device->write(kCueTrackTag);
      device->write(QByteArray::number(CueTrack(song)));
      device->write("\n");
    }
    QString location = URLOrFilename(song.url(), dir, path_type);
    // Latin-1 can't represent every character, and Latin-1 that is also valid UTF-8 is read back as UTF-8, so percent encode those locations, so they can still be found.
    // A file name can also have a line break, which would end the line, so percent encode it, so it's on one line.
    if (HasLineBreak(location) || (!utf8 && (!IsLatin1(location) || Latin1IsReadAsUtf8(location)))) {
      if (song.url().isLocalFile() && !QDir::isAbsolutePath(location)) {
        // Keep a relative path relative, as a relative URL, it's decoded by DecodeLocation() when loading.
        // DecodeLocation() prefers a file named like the encoded location, so then use the URL of the file.
        const QString encoded_location = QString::fromLatin1(QUrl::toPercentEncoding(location, "/"));
        location = QFileInfo::exists(dir.absoluteFilePath(encoded_location)) ? QString::fromLatin1(song.url().toEncoded()) : encoded_location;
      }
      else {
        location = QString::fromLatin1(song.url().toEncoded());
      }
    }
    // A line starting with # is a comment, so a relative file name starting with # needs a path in front of it.
    if (location.startsWith(u'#')) {
      location.prepend("./"_L1);
    }
    device->write(encode(location));
    device->write("\n");
  }

}

bool M3UParser::TryMagic(const QByteArray &data) const {
  return data.contains("#EXTM3U") || data.contains("#EXTINF");
}
