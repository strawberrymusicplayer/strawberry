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

#ifndef TAGGERGME_H
#define TAGGERGME_H

#include <QByteArray>
#include <QString>
#include <QFileInfo>

#include "taggerbase.h"
#include "tagid3v2version.h"

namespace GME {
bool IsSupportedFormat(const QFileInfo &fileinfo);
TaggerResult ReadFile(const QFileInfo &fileinfo, Song &song);

uint32_t UnpackBytes32(const char *const bytes, size_t length);

namespace SPC {
constexpr int HAS_ID666_OFFSET = 0x23;
constexpr int SONG_TITLE_OFFSET = 0x2E;
constexpr int GAME_TITLE_OFFSET = 0x4E;
constexpr int DUMPER_OFFSET = 0x6E;
constexpr int COMMENTS_OFFSET = 0x7E;
constexpr int INTRO_LENGTH_OFFSET = 0xA9;
constexpr int INTRO_LENGTH_SIZE = 3;
constexpr int FADE_LENGTH_OFFSET = 0xAC;
constexpr int FADE_LENGTH_SIZE = 4;
constexpr int ARTIST_OFFSET = 0xB1;
constexpr int XID6_OFFSET = (0x101C0 + 64);

constexpr int NANO_PER_MS = 1000000;

enum class ID666_STATUS {
  HasID666 = 26,
  NoID666 = 27,
};

enum class xID6_ID {
  SongName = 0x01,
  GameName = 0x02,
  ArtistName = 0x03
};

enum class xID6_TYPE {
  Length = 0x0,
  String = 0x1,
  Integer = 0x4
};

TaggerResult Read(const QFileInfo &fileinfo, Song &song);
QString ReadFixedString(const QByteArray &data);
int GetNextMemAddressAlign32bit(const int input);
quint64 ConvertSPCStringToNum(const QByteArray &arr);
}  // namespace SPC

namespace VGM {
constexpr int GD3_TAG_PTR = 0x14;
constexpr int SAMPLE_COUNT = 0x18;
constexpr int LOOP_SAMPLE_COUNT = 0x20;
constexpr int SAMPLE_TIMEBASE = 44100;
constexpr int GST_GME_LOOP_TIME_MS = 8000;

TaggerResult Read(const QFileInfo &fileinfo, Song &song);
bool GetPlaybackLength(const QByteArray &sample_count_bytes, const QByteArray &loop_count_bytes, quint64 &out_length);

}  // namespace VGM

}  // namespace GME

class TaggerGME : public TaggerBase {

 public:
  explicit TaggerGME();

  TaggerResult IsMediaFile(const QString &filename) const override;

  TaggerResult ReadFile(const QString &filename, Song &song) const override;

#ifdef HAVE_STREAMTAGREADER
  TaggerResult ReadStream(const QUrl &url, const QString &filename, const quint64 size, const quint64 mtime, const QString &token_type, const QString &access_token, Song &song) const override;
#endif

  TaggerResult WriteFile(const QString &filename, const Song &song, const SaveTagsOptions save_tags_options, const SaveTagCoverData &save_tag_cover_data, const TagID3v2Version id3v2_version) const override;

  TaggerResult LoadEmbeddedCover(const QString &filename, QByteArray &data) const override;
  TaggerResult SaveEmbeddedCover(const QString &filename, const SaveTagCoverData &save_tag_cover_data) const override;

  TaggerResult SaveSongPlaycount(const QString &filename, const uint playcount) const override;
  TaggerResult SaveSongRating(const QString &filename, const float rating) const override;
  TaggerResult SaveSongLyrics(const QString &filename, const QString &lyrics) const override;
  TaggerResult SaveSongSyncedLyrics(const QString &filename, const QString &synced_lyrics) const override;
};

#endif  // TAGGERGME_H
