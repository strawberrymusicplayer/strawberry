/*
 * Strawberry Music Player
 * Copyright 2022, Eoin O'Neill <eoinoneill1991@gmail.com>
 * Copyright 2022-2026, Jonas Kvinge <jonas@jkvinge.net>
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

#include "taggergme.h"

#include <algorithm>
#include <string>

#include <taglib/apefile.h>

#include <QByteArray>
#include <QString>
#include <QChar>
#include <QFileInfo>
#include <QFile>
#include <QTextStream>

#include "constants/timeconstants.h"
#include "core/logging.h"
#include "taggerbase.h"
#include "taggertaglib.h"
#include "tagid3v2version.h"

using namespace Qt::Literals::StringLiterals;

#undef TStringToQString
#undef QStringToTString

bool GME::IsSupportedFormat(const QFileInfo &fileinfo) {
  return fileinfo.exists() && (fileinfo.completeSuffix().endsWith("spc"_L1, Qt::CaseInsensitive) || fileinfo.completeSuffix().endsWith("vgm"_L1, Qt::CaseInsensitive));
}

TaggerResult GME::ReadFile(const QFileInfo &fileinfo, Song &song) {

  if (fileinfo.completeSuffix().endsWith("spc"_L1, Qt::CaseInsensitive)) {
    return SPC::Read(fileinfo, song);
  }
  if (fileinfo.completeSuffix().endsWith("vgm"_L1, Qt::CaseInsensitive)) {
    return VGM::Read(fileinfo, song);
  }

  return TaggerResult::ErrorCode::Unsupported;

}

quint32 GME::UnpackBytes32(const char *const bytes, size_t length) {

  Q_ASSERT(length <= 4 && length > 0);

  quint32 value = 0;
  for (size_t i = 0; i < length; i++) {
    value |= static_cast<quint32>(static_cast<unsigned char>(bytes[i])) << (8 * i);
  }

  return value;

}

TaggerResult GME::SPC::Read(const QFileInfo &fileinfo, Song &song) {

  QFile file(fileinfo.filePath());
  if (!file.open(QIODevice::ReadOnly)) {
    return TaggerResult(TaggerResult::ErrorCode::FileOpenError, file.errorString());
  }

  qLog(Debug) << "Reading tags from SPC file" << fileinfo.fileName();

  // Check for header -- more reliable than file name alone.
  if (!file.read(33).startsWith("SNES-SPC700")) {
    return TaggerResult::ErrorCode::Unsupported;
  }

  // First order of business -- get any tag values that exist within the core file information.
  // These only allow for a certain number of bytes per field,
  // so they will likely be overwritten either by the id666 standard or the APETAG format (as used by other players, such as foobar and winamp)
  //
  //  Make sure to check id6 documentation before changing the read values!

  // The ID666 data in the header, the title, game, artist and lengths, is only read when the header has it.
  // Files which don't set the status byte to either value are read as having it, since older dumpers didn't always set it.
  file.seek(HAS_ID666_OFFSET);
  const QByteArray id666_status = file.read(1);
  const bool has_id666 = id666_status.isEmpty() || id666_status[0] != static_cast<char>(ID666_STATUS::NoID666);
  if (has_id666) {
    // The strings are decoded to QString and set as QString, a std::string would be decoded as Latin-1 again by the TagLib::String setters, which garbles non-ASCII characters.
    file.seek(SONG_TITLE_OFFSET);
    song.set_title(ReadFixedString(file.read(32)));

    file.seek(GAME_TITLE_OFFSET);
    song.set_album(ReadFixedString(file.read(32)));

    file.seek(ARTIST_OFFSET);
    song.set_artist(ReadFixedString(file.read(32)));

    file.seek(INTRO_LENGTH_OFFSET);
    QByteArray length_bytes = file.read(INTRO_LENGTH_SIZE);
    if (length_bytes.size() >= INTRO_LENGTH_SIZE) {
      quint64 length_in_sec = ConvertSPCStringToNum(length_bytes);
      if (length_in_sec == 0 || length_in_sec >= 0x1FFF) {
        // This means that parsing the length as a string failed, so get value LE.
        length_in_sec = static_cast<quint64>(static_cast<quint8>(length_bytes[0])) | (static_cast<quint64>(static_cast<quint8>(length_bytes[1])) << 8) | (static_cast<quint64>(static_cast<quint8>(length_bytes[2])) << 16);
      }
      if (length_in_sec < 0x1FFF) {
        song.set_length_nanosec(static_cast<qint64>(length_in_sec * kNsecPerSec));
      }
    }

    file.seek(FADE_LENGTH_OFFSET);
    QByteArray fade_bytes = file.read(FADE_LENGTH_SIZE);
    if (fade_bytes.size() >= FADE_LENGTH_SIZE) {
      quint64 fade_length_in_ms = ConvertSPCStringToNum(fade_bytes);

      if (fade_length_in_ms > 0x7FFF) {
        fade_length_in_ms = static_cast<quint64>(fade_bytes[0] | (fade_bytes[1] << 8) | (fade_bytes[2] << 16) | (fade_bytes[3] << 24));
      }
      Q_UNUSED(fade_length_in_ms)
    }
  }

  // Check for XID6 data -- this is infrequently used, but being able to fill in data from this is ideal before trying to rely on APETAG values.
  // XID6 format follows EA's binary file format standard named "IFF"
  // The extended data is found by its chunk ID after the SPC data, it does not depend on the ID666 status byte of the header.
  file.seek(XID6_OFFSET);
  if (file.read(4) == "xid6") {
    QByteArray xid6_head_data = file.read(4);
    if (xid6_head_data.size() >= 4) {
      // Little-endian 32-bit size. Cast each byte through quint8 to avoid signed-char sign-extension, and shift byte 3 by 24.
      const qint64 xid6_size = static_cast<quint32>(static_cast<quint8>(xid6_head_data[0]))
                             | (static_cast<quint32>(static_cast<quint8>(xid6_head_data[1])) << 8)
                             | (static_cast<quint32>(static_cast<quint8>(xid6_head_data[2])) << 16)
                             | (static_cast<quint32>(static_cast<quint8>(xid6_head_data[3])) << 24);
      // This should be the size remaining for entire ID6 block, but it seems that most files treat this as the size of the remaining header space...

      qLog(Debug) << fileinfo.fileName() << "has ID6 tag.";

      while ((file.pos()) + 4 < XID6_OFFSET + xid6_size) {
        QByteArray arr = file.read(4);
        if (arr.size() < 4) break;

        const quint8 id = static_cast<quint8>(arr[0]);
        const quint8 type = static_cast<quint8>(arr[1]);
        Q_UNUSED(id);
        const int length = static_cast<quint8>(arr[2]) | (static_cast<quint8>(arr[3]) << 8);

        // An item of type 0 has its data in the length field, the other items are followed by their data, padded to 32 bits.
        if (type != 0 && file.skip(GetNextMemAddressAlign32bit(length)) < GetNextMemAddressAlign32bit(length)) break;
      }
    }
  }

  // Music Players that support SPC tend to support additional tagging data as
  // an APETAG entry at the bottom of the file instead of writing into the xid6 tagging space.
  // This is where a lot of the extra data for a file is stored, such as genre or replaygain data.
  // This data is currently supported by TagLib, so we will simply use that for the remaining values.
  // The filename is encoded like for the other files read with TagLib, a UTF-8 filename can't be opened on Windows, where it's read as Latin-1.
  // Only the APE tag is used, so the audio properties are not read.
#ifdef Q_OS_WIN32
  const std::wstring ape_filename = fileinfo.filePath().toStdWString();
  TagLib::APE::File ape(ape_filename.c_str(), false);
#else
  const QByteArray ape_filename = QFile::encodeName(fileinfo.filePath());
  TagLib::APE::File ape(ape_filename.constData(), false);
#endif
  if (ape.hasAPETag()) {
    TagLib::Tag *tag = ape.tag();
    if (!tag) {
      return TaggerResult::ErrorCode::FileParseError;
    }

    // The APE tag can have only some of the values, like only ReplayGain, so only the values which are set replace the values from the header.
    if (!tag->artist().isEmpty()) song.set_artist(tag->artist());
    if (!tag->album().isEmpty()) song.set_album(tag->album());
    if (!tag->title().isEmpty()) song.set_title(tag->title());
    if (!tag->genre().isEmpty()) song.set_genre(tag->genre());
    if (tag->track() > 0) song.set_track(static_cast<std::int32_t>(tag->track()));
    if (tag->year() > 0) song.set_year(static_cast<std::int32_t>(tag->year()));
  }

  song.set_valid(true);
  song.set_filetype(Song::FileType::SPC);

  return TaggerResult::ErrorCode::Success;

}

QString GME::SPC::ReadFixedString(const QByteArray &data) {

  // The fields have a fixed size, and are padded with null characters.
  const qsizetype null_pos = data.indexOf('\0');
  return QString::fromLatin1(null_pos == -1 ? data : data.left(null_pos));

}

int GME::SPC::GetNextMemAddressAlign32bit(const int input) {
  return (input + 0x3) & ~0x3;
  // Plus 0x3 for rounding up (not down), AND NOT to flatten out on a 32 bit level.
}

quint64 GME::SPC::ConvertSPCStringToNum(const QByteArray &arr) {

  quint64 result = 0;
  for (auto it = arr.begin(); it != arr.end(); it++) {
    const uint num = static_cast<uint>(*it - '0');
    if (num > 9) break;
    result = (result * 10) + num;  // Shift Left and add.
  }

  return result;

}

TaggerResult GME::VGM::Read(const QFileInfo &fileinfo, Song &song) {

  QFile file(fileinfo.filePath());
  if (!file.open(QIODevice::ReadOnly)) {
    return TaggerResult(TaggerResult::ErrorCode::FileOpenError, file.errorString());
  }

  qLog(Debug) << "Reading tags from VGM file" << fileinfo.filePath();

  if (!file.read(4).startsWith("Vgm ")) {
    return TaggerResult::ErrorCode::Unsupported;
  }

  file.seek(GD3_TAG_PTR);
  QByteArray gd3_head = file.read(4);
  if (gd3_head.size() < 4) {
    return TaggerResult::ErrorCode::FileParseError;
  }

  quint64 pt = GME::UnpackBytes32(gd3_head.constData(), static_cast<size_t>(gd3_head.size()));

  file.seek(SAMPLE_COUNT);
  QByteArray sample_count_bytes = file.read(4);
  file.seek(LOOP_SAMPLE_COUNT);
  QByteArray loop_count_bytes = file.read(4);
  quint64 length = 0;

  if (!GetPlaybackLength(sample_count_bytes, loop_count_bytes, length)) {
    return TaggerResult::ErrorCode::FileParseError;
  }

  song.set_length_nanosec(static_cast<qint64>(length * kNsecPerMsec));
  song.set_valid(true);
  song.set_filetype(Song::FileType::VGM);

  // The GD3 tag is optional, the offset is relative to the offset field, and 0 means that there is no GD3 tag.
  if (pt == 0) {
    return TaggerResult::ErrorCode::Success;
  }

  // The GD3 tag starts with the "Gd3 " identifier, the version and the length of the data.
  // A file with an invalid GD3 tag can still be played, so it's read without tags.
  file.seek(static_cast<qint64>(GD3_TAG_PTR + pt));
  const QByteArray gd3_header = file.read(12);
  if (gd3_header.size() != 12 || !gd3_header.startsWith("Gd3 ")) {
    qLog(Warning) << "VGM file" << fileinfo.filePath() << "has an invalid GD3 tag";
    return TaggerResult::ErrorCode::Success;
  }
  const quint32 gd3_length = GME::UnpackBytes32(gd3_header.constData() + 8, 4);

  // Cap to the bytes actually remaining in the file so a crafted length can't trigger a huge allocation.
  QByteArray gd3Data = file.read(std::min(static_cast<qint64>(gd3_length), file.size() - file.pos()));
  QTextStream fileTagStream(gd3Data, QIODevice::ReadOnly);
  // Stored as little endian UTF-16, without a byte order mark.
  fileTagStream.setEncoding(QStringConverter::Utf16LE);
  QStringList strings = fileTagStream.readLine(0).split(u'\0');
  if (strings.count() < 10) {
    qLog(Warning) << "VGM file" << fileinfo.filePath() << "has an invalid GD3 tag";
    return TaggerResult::ErrorCode::Success;
  }

  // VGM standard dictates string tag data exist in specific order.
  // Order alternates between English and Japanese version of data.
  // Read GD3 tag standard for more details.
  song.set_title(strings[0]);
  song.set_album(strings[2]);
  song.set_artist(strings[6]);
  song.set_year(strings[8].left(4).toInt());

  return TaggerResult::ErrorCode::Success;

}

// Takes two QByteArrays, which are expected to be 4 bytes long, and returns false on error.
bool GME::VGM::GetPlaybackLength(const QByteArray &sample_count_bytes, const QByteArray &loop_count_bytes, quint64 &out_length) {

  if (sample_count_bytes.size() != 4) return false;
  if (loop_count_bytes.size() != 4) return false;

  quint64 sample_count = GME::UnpackBytes32(sample_count_bytes.constData(), static_cast<size_t>(sample_count_bytes.size()));

  if (sample_count == 0) return false;

  quint64 loop_sample_count = GME::UnpackBytes32(loop_count_bytes.constData(), static_cast<size_t>(loop_count_bytes.size()));

  // The loop is part of the samples, a longer loop is invalid, and would make the intro length underflow, so ignore the loop then.
  if (loop_sample_count == 0 || loop_sample_count > sample_count) {
    out_length = sample_count * 1000 / SAMPLE_TIMEBASE;
    return true;
  }

  quint64 intro_length_ms = (sample_count - loop_sample_count) * 1000 / SAMPLE_TIMEBASE;
  quint64 loop_length_ms = (loop_sample_count) * 1000 / SAMPLE_TIMEBASE;
  out_length = intro_length_ms + (loop_length_ms * 2) + GST_GME_LOOP_TIME_MS;

  return true;

}

TaggerGME::TaggerGME() = default;


TaggerResult TaggerGME::IsMediaFile(const QString &filename) const {

  QFileInfo fileinfo(filename);
  return GME::IsSupportedFormat(fileinfo) ? TaggerResult::ErrorCode::Success : TaggerResult::ErrorCode::Unsupported;

}

TaggerResult TaggerGME::ReadFile(const QString &filename, Song &song) const {

  QFileInfo fileinfo(filename);
  return GME::ReadFile(fileinfo, song);

}

#ifdef HAVE_STREAMTAGREADER
TaggerResult TaggerGME::ReadStream(const QUrl &url, const QString &filename, const quint64 size, const quint64 mtime, const QString &token_type, const QString &access_token, Song &song) const {

  Q_UNUSED(url);
  Q_UNUSED(filename);
  Q_UNUSED(size);
  Q_UNUSED(mtime);
  Q_UNUSED(token_type);
  Q_UNUSED(access_token);
  Q_UNUSED(song);

  return TaggerResult::ErrorCode::Unsupported;

}
#endif

TaggerResult TaggerGME::WriteFile(const QString &filename, const Song &song, const SaveTagsOptions save_tags_options, const SaveTagCoverData &save_tag_cover_data, const TagID3v2Version id3v2_version) const {

  Q_UNUSED(filename);
  Q_UNUSED(song);
  Q_UNUSED(save_tags_options);
  Q_UNUSED(save_tag_cover_data);
  Q_UNUSED(id3v2_version);

  return TaggerResult::ErrorCode::Unsupported;

}

TaggerResult TaggerGME::LoadEmbeddedCover(const QString &filename, QByteArray &data) const {

  Q_UNUSED(filename);
  Q_UNUSED(data);

  return TaggerResult::ErrorCode::Unsupported;

}

TaggerResult TaggerGME::SaveEmbeddedCover(const QString &filename, const SaveTagCoverData &save_tag_cover_data) const {

  Q_UNUSED(filename);
  Q_UNUSED(save_tag_cover_data);

  return TaggerResult::ErrorCode::Unsupported;

}

TaggerResult TaggerGME::SaveSongPlaycount(const QString &filename, const uint playcount) const {

  Q_UNUSED(filename);
  Q_UNUSED(playcount);

  return TaggerResult::ErrorCode::Unsupported;

}

TaggerResult TaggerGME::SaveSongRating(const QString &filename, const float rating) const {

  Q_UNUSED(filename);
  Q_UNUSED(rating);

  return TaggerResult::ErrorCode::Unsupported;

}

TaggerResult TaggerGME::SaveSongLyrics(const QString &filename, const QString &lyrics) const {

  Q_UNUSED(filename);
  Q_UNUSED(lyrics);

  return TaggerResult::ErrorCode::Unsupported;

}

TaggerResult TaggerGME::SaveSongSyncedLyrics(const QString &filename, const QString &synced_lyrics) const {

  Q_UNUSED(filename);
  Q_UNUSED(synced_lyrics);

  return TaggerResult::ErrorCode::Unsupported;

}
