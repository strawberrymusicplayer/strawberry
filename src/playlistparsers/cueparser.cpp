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

#include <algorithm>

#include <QtGlobal>
#include <QObject>
#include <QIODevice>
#include <QDir>
#include <QFileInfo>
#include <QDateTime>
#include <QList>
#include <QString>
#include <QMap>
#include <QHash>
#include <QStringList>
#include <QRegularExpression>
#include <QTextStream>

#include "includes/shared_ptr.h"
#include "constants/timeconstants.h"
#include "core/logging.h"
#include "utilities/textencodingutils.h"
#include "utilities/strutils.h"
#include "constants/playlistsettings.h"
#include "parserbase.h"
#include "cueparser.h"

using namespace Qt::Literals::StringLiterals;

class CollectionBackendInterface;

namespace {
constexpr char kFileLineRegExp[] = "(\\S+)\\s+(?:\"([^\"]+)\"|(\\S+))\\s*(?:\"([^\"]+)\"|(\\S+))?";
constexpr char kIndexRegExp[] = "(\\d{1,3}):(\\d{2}):(\\d{2})";

constexpr char kPerformer[] = "performer";
constexpr char kTitle[] = "title";
constexpr char kSongWriter[] = "songwriter";
// composer may be in cue file and is synonym for songwriter
constexpr char kComposer[] = "composer";
constexpr char kFile[] = "file";
constexpr char kTrack[] = "track";
constexpr char kIndex[] = "index";
constexpr char kAudioTrackType[] = "audio";
constexpr char kRem[] = "rem";
constexpr char kGenre[] = "genre";
constexpr char kDate[] = "date";
constexpr char kDisc[] = "discnumber";

// The tracks of a data file are ignored.
bool IsDataFile(const QString &file_type) {
  return file_type.compare("BINARY"_L1, Qt::CaseInsensitive) == 0 || file_type.compare("MOTOROLA"_L1, Qt::CaseInsensitive) == 0;
}

}  // namespace

CueParser::CueParser(const SharedPtr<TaggerClient> tagger_client, const SharedPtr<CollectionBackendInterface> collection_backend, QObject *parent)
    : ParserBase(tagger_client, collection_backend, parent) {}

// Parses the tracks of the CUE sheet, without reading the media files.
QList<CueParser::CueEntry> CueParser::ParseEntries(QIODevice *device, const QDir &dir) {

  // Cue files are often not in UTF-8, for example windows-1251 for Cyrillic text.
  QString text = Utilities::TextFromData(device->readAll());
  QTextStream text_stream(&text, QIODevice::ReadOnly);

  QString dir_path = dir.absolutePath();
  // Read the first line already
  QString line = text_stream.readLine();

  QList<CueEntry> entries;

  QString album_artist;
  QString album;
  QString album_composer;
  QString album_genre;
  QString album_date;
  QString disc;

  // -- whole file
  while (!text_stream.atEnd()) {

    QString file;
    QString file_type;

    // -- FILE section
    do {
      QStringList splitted = SplitCueLine(line);

      // Uninteresting or incorrect line
      if (splitted.size() < 2) {
        continue;
      }
      const QString &line_name = splitted[0];
      const QString &line_value = splitted[1];

      if (line_name.compare(QLatin1String(kFile), Qt::CaseInsensitive) == 0) {
        file = AbsoluteFilename(line_value, dir);
        if (splitted.size() > 2) {
          file_type = splitted[2];
        }
      }
      else if (line_name.compare(QLatin1String(kPerformer), Qt::CaseInsensitive) == 0) {
        album_artist = line_value;
      }
      else if (line_name.compare(QLatin1String(kTitle), Qt::CaseInsensitive) == 0) {
        album = line_value;
      }
      else if (line_name.compare(QLatin1String(kSongWriter), Qt::CaseInsensitive) == 0) {
        album_composer = line_value;
      }
      else if (line_name.compare(QLatin1String(kComposer), Qt::CaseInsensitive) == 0) {
        album_composer = line_value;
      }
      else if (line_name.compare(QLatin1String(kRem), Qt::CaseInsensitive) == 0) {
        // A comment without a value, skip it, but stay in the header.
        if (splitted.size() < 3) {
          continue;
        }
        if (line_value.compare(QLatin1String(kGenre), Qt::CaseInsensitive) == 0) {
          album_genre = splitted[2];
        }
        else if (line_value.compare(QLatin1String(kDate), Qt::CaseInsensitive) == 0) {
          album_date = splitted[2];
        }
        else if (line_value.compare(QLatin1String(kDisc), Qt::CaseInsensitive) == 0) {
          disc = splitted[2];
        }
      }
      // End of the header -> go into the track mode
      else if (line_name.compare(QLatin1String(kTrack), Qt::CaseInsensitive) == 0) {
        break;
      }
      // Ignore the rest of possible field types for now...
    } while (!(line = text_stream.readLine()).isNull());

    // A FILE section without tracks at the end, like a FILE line followed by an empty line or a comment, has no tracks, but the tracks of the files before it are kept.
    if (line.isNull()) {
      if (entries.isEmpty()) {
        qLog(Warning) << "The .cue file from" << dir_path << "defines no tracks!";
      }
      return entries;
    }

    // If this is a data file, all of its tracks will be ignored
    bool valid_file = !IsDataFile(file_type);

    QString track_type;
    int track_number = -1;
    QString index;
    bool index_01 = false;
    // A FILE line in a track without INDEX 01, the track continues in this file when an INDEX follows, otherwise the track stays in the previous file, and the file is for the next TRACK.
    bool has_pending_file = false;
    QString pending_file;
    QString pending_file_type;
    QString artist;
    QString composer;
    QString title;
    QString date;
    QString genre;

    // TRACK section
    do {
      QStringList splitted = SplitCueLine(line);

      // Uninteresting or incorrect line
      if (splitted.size() < 2) {
        continue;
      }

      const QString &line_name = splitted[0];
      const QString &line_value = splitted[1];
      QString line_additional = splitted.size() > 2 ? splitted[2].toLower() : ""_L1;

      if (line_name.compare(QLatin1String(kTrack), Qt::CaseInsensitive) == 0) {

        // The beginning of another track's definition - we're saving the current one for later (if it's valid of course)
        // please note that the same code is repeated just after this 'do-while' loop
        if (valid_file && !index.isEmpty() && (track_type.isEmpty() || track_type.compare(QLatin1String(kAudioTrackType), Qt::CaseInsensitive) == 0)) {
          entries.append(CueEntry(file, index, title, artist, album_artist, album, composer, album_composer, (genre.isEmpty() ? album_genre : genre), (date.isEmpty() ? album_date : date), disc, track_number));
        }

        // Clear the state
        track_type = index = artist = composer = title = date = genre = ""_L1;
        index_01 = false;

        if (!line_additional.isEmpty()) {
          track_type = line_additional;
        }

        // The number of the TRACK line is used, the tracks of a data file, like in a mixed mode CD, are not added, so the position of the track would be wrong.
        bool track_number_ok = false;
        track_number = line_value.toInt(&track_number_ok);
        if (!track_number_ok || track_number <= 0) track_number = -1;

      }
      else if (line_name.compare(QLatin1String(kIndex), Qt::CaseInsensitive) == 0) {

        // We need the index's position field
        if (!line_additional.isEmpty()) {

          // When the gaps are appended to the previous track, the TRACK line and the pregap with INDEX 00 are in the previous file, and the track starts with INDEX 01 after the FILE line, so the track continues in the new file.
          // The pregap stays at the end of the previous file, so it's played with the previous track.
          // Otherwise it's the first INDEX of the next TRACK in the new file.
          if (has_pending_file) {
            file = pending_file;
            file_type = pending_file_type;
            valid_file = !IsDataFile(file_type);
            has_pending_file = false;
            // The indices before are in the previous file.
            index.clear();
          }

          // If there's none "01" index, we'll just take the first one also, we'll take the "01" index even if it's the last one
          if (line_value == "01"_L1 || index.isEmpty()) {

            index = line_additional;
          }
          if (line_value == "01"_L1) {
            index_01 = true;
          }
        }
      }
      else if (line_name.compare(QLatin1String(kTitle), Qt::CaseInsensitive) == 0) {
        title = line_value;
      }
      else if (line_name.compare(QLatin1String(kDate), Qt::CaseInsensitive) == 0) {
        date = line_value;
      }
      else if (line_name.compare(QLatin1String(kPerformer), Qt::CaseInsensitive) == 0) {
        artist = line_value;
      }
      else if (line_name.compare(QLatin1String(kSongWriter), Qt::CaseInsensitive) == 0) {
        composer = line_value;
      }
      else if (line_name.compare(QLatin1String(kComposer), Qt::CaseInsensitive) == 0) {
        composer = line_value;
      }
      // End of tracks for the current file -> parse next one
      else if (line_name.compare(QLatin1String(kRem), Qt::CaseInsensitive) == 0 && splitted.size() >= 3) {
        if (line_value.compare(QLatin1String(kGenre), Qt::CaseInsensitive) == 0) {
          genre = splitted[2];
        }
        else if (line_value.compare(QLatin1String(kDate), Qt::CaseInsensitive) == 0) {
          date = splitted[2];
        }
      }
      else if (line_name.compare(QLatin1String(kFile), Qt::CaseInsensitive) == 0) {
        // A track without INDEX 01 can continue in the new file, which is known when an INDEX follows.
        if (!index_01) {
          has_pending_file = true;
          pending_file = AbsoluteFilename(line_value, dir);
          pending_file_type = splitted.size() > 2 ? splitted[2] : QString();
          continue;
        }
        break;
      }

      // Just ignore the rest of possible field types for now...
    } while (!(line = text_stream.readLine()).isNull());

    // We didn't add the last song yet...
    if (valid_file && !index.isEmpty() && (track_type.isEmpty() || track_type.compare(QLatin1String(kAudioTrackType), Qt::CaseInsensitive) == 0)) {
      entries.append(CueEntry(file, index, title, artist, album_artist, album, composer, album_composer, (genre.isEmpty() ? album_genre : genre), (date.isEmpty() ? album_date : date), disc, track_number));
    }
  }

  return entries;

}

// Returns true when the indices of the track are valid, so Load() can return a song for it.
bool CueParser::EntryHasValidIndices(const QList<CueEntry> &entries, const qsizetype i) {

  // Like in Load(), the last track of a media file only needs a valid beginning, the other tracks also need the beginning of the next track as their end.
  if (IndexToMarker(entries.at(i).index) == -1) return false;
  if (i + 1 < entries.size() && entries.at(i).file == entries.at(i + 1).file) {
    return IndexToMarker(entries.at(i + 1).index) != -1;
  }

  return true;

}

ParserBase::LoadResult CueParser::Load(QIODevice *device, const QString &playlist_path, const QDir &dir, const bool collection_lookup) const {

  SongList ret;

  const QList<CueEntry> entries = ParseEntries(device, dir);
  if (entries.isEmpty()) {
    return ret;
  }

  QDateTime cue_mtime = QFileInfo(playlist_path).lastModified();

  // Without the collection lookup, the song only has the metadata read from the media file, which is the same for all its tracks, so only read it once.
  QHash<QString, Song> media_file_songs;

  // Finalize parsing songs
  for (int i = 0; i < entries.length(); i++) {
    CueEntry entry = entries.at(i);

    Song song;
    if (collection_lookup) {
      song = LoadSong(entry.file, IndexToMarker(entry.index), 0, dir, collection_lookup);
    }
    else {
      QHash<QString, Song>::const_iterator it = media_file_songs.constFind(entry.file);
      if (it == media_file_songs.constEnd()) {
        it = media_file_songs.insert(entry.file, LoadSong(entry.file, IndexToMarker(entry.index), 0, dir, collection_lookup));
      }
      song = it.value();
    }

    // The media file doesn't exist, or the track has no FILE, skip it, since the CUE metadata below would make it a valid song without a URL.
    if (song.url().isEmpty()) {
      qLog(Warning) << "Skipping track" << entry.title << "in" << playlist_path << "without a media file";
      continue;
    }

    // Cue song has mtime equal to std::max(media_file_mtime, cue_sheet_mtime)
    if (cue_mtime.isValid()) {
      song.set_mtime(std::max(cue_mtime.toSecsSinceEpoch(), song.mtime()));
    }
    song.set_cue_path(playlist_path);

    // Overwrite the stuff, we may have read from the file or collection, using the current .cue metadata

    // A TRACK line without a valid number gets the position of the track.
    song.set_track(entry.track > 0 ? entry.track : i + 1);

    // The last TRACK for every FILE gets it's 'end' marker from the media file's length
    if (i + 1 < entries.size() && entries.at(i).file == entries.at(i + 1).file) {
      // Incorrect indices?
      if (!UpdateSong(entry, entries.at(i + 1).index, song)) {
        continue;
      }
    }
    else {
      // Incorrect index?
      if (!UpdateLastSong(entry, song)) {
        continue;
      }
    }

    ret << song;
  }

  return ret;
}

// Returns the local filenames of the audio media files in the CUE sheet which have tracks, without reading the media files, which is much faster than loading the songs.
QStringList CueParser::MediaFiles(QIODevice *device, const QDir &dir) const {

  // Only media files with a track which Load() can return a song for, using the same parsing and index validation, so a CUE sheet without valid tracks for a media file doesn't claim it.
  QStringList media_files;
  const QList<CueEntry> entries = ParseEntries(device, dir);
  for (qsizetype i = 0; i < entries.size(); ++i) {
    // A track before any FILE line has no media file.
    if (entries.at(i).file.isEmpty() || !EntryHasValidIndices(entries, i)) continue;
    const QString media_file = QDir::cleanPath(entries.at(i).file);
    if (!media_files.contains(media_file)) {
      media_files << media_file;
    }
  }

  return media_files;

}

// Returns the songs of each media file in the CUE sheet, a CUE sheet can have several FILE sections, mapped by the local filename of the media file.
QMap<QString, SongList> CueParser::LoadByFile(QIODevice *device, const QString &playlist_path, const QDir &dir, const bool collection_lookup) const {

  QMap<QString, SongList> songs_by_file;

  const SongList songs = Load(device, playlist_path, dir, collection_lookup).songs;
  for (const Song &song : songs) {
    songs_by_file[song.url().toLocalFile()] << song;
  }

  return songs_by_file;

}

// This and the kFileLineRegExp do most of the "dirty" work, namely: splitting the raw .cue
// line into logical parts and getting rid of all the unnecessary whitespaces and quoting.
QStringList CueParser::SplitCueLine(const QString &line) {

  QRegularExpression line_regexp(QString::fromLatin1(kFileLineRegExp));
  QRegularExpressionMatch re_match = line_regexp.match(line.trimmed());
  if (!re_match.hasMatch()) {
    return QStringList();
  }

  // Let's remove the empty entries while we're at it
  static const QRegularExpression regex_entry(u".+"_s);
  static const QRegularExpression regex_exclude(u"^\"\"$"_s);
  QStringList str = re_match.capturedTexts().filter(regex_entry).mid(1, -1);
  return str.replaceInStrings(regex_exclude, ""_L1);

}

// Updates the song with data from the .cue entry. This one mustn't be used for the last song in the .cue file.
bool CueParser::UpdateSong(const CueEntry &entry, const QString &next_index, Song &song) {

  qint64 beginning = IndexToMarker(entry.index);
  qint64 end = IndexToMarker(next_index);

  // Incorrect indices (we won't be able to calculate beginning or end)
  if (beginning == -1 || end == -1) {
    return false;
  }

  // Believe the CUE: Init() forces validity
  song.Init(entry.title, entry.PrettyArtist(), entry.album, beginning, end);
  song.set_albumartist(entry.album_artist);
  song.set_composer(entry.PrettyComposer());
  song.set_genre(entry.genre);

  int year = entry.date.toInt();
  if (year > 0) song.set_year(year);
  int disc = entry.disc.toInt();
  if (disc > 0) song.set_disc(disc);

  return true;

}

// Updates the song with data from the .cue entry. This one must be used only for the last song in the .cue file.
bool CueParser::UpdateLastSong(const CueEntry &entry, Song &song) {

  qint64 beginning = IndexToMarker(entry.index);

  // Incorrect index (we won't be able to calculate beginning)
  if (beginning == -1) {
    return false;
  }

  // Believe the CUE and force validity (like UpdateSong() does)
  song.set_valid(true);

  song.set_title(entry.title);
  song.set_artist(entry.PrettyArtist());
  song.set_album(entry.album);
  song.set_albumartist(entry.album_artist);
  song.set_genre(entry.genre);
  song.set_composer(entry.PrettyComposer());

  int year = entry.date.toInt();
  if (year > 0) song.set_year(year);
  int disc = entry.disc.toInt();
  if (disc > 0) song.set_disc(disc);

  // We don't do anything with the end here because it's already set to the end of the media file (if it exists)
  song.set_beginning_nanosec(beginning);

  return true;

}

qint64 CueParser::IndexToMarker(const QString &index) {

  QRegularExpression index_regexp(QString::fromLatin1(kIndexRegExp));
  QRegularExpressionMatch re_match = index_regexp.match(index);
  if (!re_match.hasMatch()) {
    return -1;
  }

  QStringList splitted = re_match.capturedTexts().mid(1, -1);
  qint64 frames = splitted.at(0).toLongLong() * 60 * 75 + splitted.at(1).toLongLong() * 75 + splitted.at(2).toLongLong();
  return (frames * kNsecPerSec) / 75;

}

void CueParser::Save(const QString &playlist_name, const SongList &songs, QIODevice *device, const QDir &dir, const PlaylistSettings::PathType path_type) const {

  Q_UNUSED(playlist_name);
  Q_UNUSED(songs);
  Q_UNUSED(device);
  Q_UNUSED(dir);
  Q_UNUSED(path_type);

  Q_EMIT Error(tr("Saving CUE files is not supported."));

  // TODO

}

// Looks for a track starting with one of the .cue's keywords.
bool CueParser::TryMagic(const QByteArray &data) const {

  // Only lines with the syntax of a CUE sheet, not just the words, a plain list of files without a header, like an M3U playlist, can have lines starting with them, for example "Tracks/01.flac", "Title Fight - Song.mp3" or "file:///music/song.mp3".
  // FILE has the file and its type, TRACK the number and one of the track modes, and PERFORMER and TITLE a quoted value.
  // Real CUE sheets have other file types than the standard ones too, like FLAC, but a file name like "File 01 Introduction" looks like FILE with a file and a type, so an unquoted file is only recognised with one of the standard file types.
  static const QRegularExpression regex_cue_line(uR"(^(FILE\s+"[^"]*"\s+[a-z0-9]+|FILE\s+\S+\s+(BINARY|MOTOROLA|AIFF|WAVE|MP3)|TRACK\s+\d+\s+(AUDIO|CDG|MODE1/2048|MODE1/2352|MODE1_RAW|MODE2/2048|MODE2/2324|MODE2/2336|MODE2/2352|MODE2_RAW|CDI/2336|CDI/2352)|(PERFORMER|TITLE)\s+"[^"]*")$)"_s, QRegularExpression::CaseInsensitiveOption);

  // Only the start of the data is checked, so the last line can be cut off, for example after long REM lines.
  // A file name in a plain list can be cut off to look like a CUE line too, "File 01 Intro.mp3" to "File 01 Intro", so the last line is only recognised with a quoted value, which can be cut off, as FILE with an unquoted file and one of the file types, or as TRACK with a track mode.
  static const QRegularExpression regex_last_cue_line(uR"(^((PERFORMER|TITLE)\s+"[^"]*"?|FILE\s+"[^"]*("(\s+[a-z0-9]+)?)?|FILE\s+\S+\s+(BINARY|MOTOROLA|AIFF|WAVE|MP3)|TRACK\s+\d+\s+(AUDIO|CDG|MODE1/2048|MODE1/2352|MODE1_RAW|MODE2/2048|MODE2/2324|MODE2/2336|MODE2/2352|MODE2_RAW|CDI/2336|CDI/2352))$)"_s, QRegularExpression::CaseInsensitiveOption);

  // A CUE sheet is text, audio files can have a CUE sheet in their tags, for example the CUESHEET tag of FLAC files, near the start.
  if (data.contains('\0')) {
    return false;
  }

  // When the data ends with a complete line, the last line is empty.
  const QStringList lines = QString::fromUtf8(data.constData(), data.size()).split(u'\n');
  for (qsizetype i = 0; i < lines.size() - 1; ++i) {
    if (regex_cue_line.match(lines.at(i).trimmed()).hasMatch()) {
      return true;
    }
  }

  return regex_last_cue_line.match(lines.constLast().trimmed()).hasMatch();

}

QString CueParser::FindCueFilename(const QString &filename) {

  const QStringList cue_files = QStringList() << filename + u".cue"_s
                                              << Utilities::PathWithoutFilenameExtension(filename) + u".cue"_s;

  for (const QString &cuefile : cue_files) {
    if (QFileInfo::exists(cuefile)) return cuefile;
  }

  return QString();

}
