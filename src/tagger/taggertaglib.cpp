/*
 * Strawberry Music Player
 * Copyright 2013, David Sansome <me@davidsansome.com>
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

#include "config.h"

#include "taggertaglib.h"
#include "taglibfilereffactory.h"
#include "taggerfilestream.h"

#ifdef HAVE_STREAMTAGREADER
#  include "streamtagreader.h"
#endif

#include <cmath>
#include <memory>
#include <optional>
#include <algorithm>
#include <utility>
#include <sys/stat.h>

#include <taglib/taglib.h>
#include <taglib/fileref.h>
#include <taglib/tbytevector.h>
#include <taglib/tfile.h>
#include <taglib/tlist.h>
#include <taglib/tstring.h>
#include <taglib/tstringlist.h>
#include <taglib/tpropertymap.h>
#include <taglib/audioproperties.h>
#include <taglib/xiphcomment.h>
#include <taglib/tag.h>
#include <taglib/apetag.h>
#include <taglib/apeitem.h>
#include <taglib/apeproperties.h>
#include <taglib/id3v1tag.h>
#include <taglib/id3v2tag.h>
#include <taglib/id3v2frame.h>
#include <taglib/id3v2header.h>
#include <taglib/attachedpictureframe.h>
#include <taglib/textidentificationframe.h>
#include <taglib/unsynchronizedlyricsframe.h>
#include <taglib/synchronizedlyricsframe.h>
#include <taglib/popularimeterframe.h>
#include <taglib/uniquefileidentifierframe.h>
#include <taglib/commentsframe.h>
#include <taglib/flacfile.h>
#include <taglib/oggflacfile.h>
#include <taglib/flacproperties.h>
#include <taglib/flacpicture.h>
#include <taglib/vorbisfile.h>
#include <taglib/speexfile.h>
#include <taglib/wavfile.h>
#include <taglib/infotag.h>
#include <taglib/wavpackfile.h>
#include <taglib/wavpackproperties.h>
#include <taglib/aifffile.h>
#include <taglib/asffile.h>
#include <taglib/asftag.h>
#include <taglib/asfattribute.h>
#include <taglib/asfproperties.h>
#include <taglib/mp4file.h>
#include <taglib/mp4tag.h>
#include <taglib/mp4item.h>
#include <taglib/mp4coverart.h>
#include <taglib/mp4properties.h>
#include <taglib/mpcfile.h>
#include <taglib/mpegfile.h>
#include <taglib/opusfile.h>
#include <taglib/trueaudiofile.h>
#include <taglib/apefile.h>
#include <taglib/modfile.h>
#include <taglib/s3mfile.h>
#include <taglib/xmfile.h>
#include <taglib/itfile.h>
#ifdef HAVE_TAGLIB_DSFFILE
#  include <taglib/dsffile.h>
#endif
#ifdef HAVE_TAGLIB_DSDIFFFILE
#  include <taglib/dsdifffile.h>
#endif

#include <QtGlobal>
#include <QList>
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QRegularExpression>
#include <QRegularExpressionMatch>
#include <QFile>
#include <QFileInfo>
#include <QUrl>
#include <QDateTime>
#include <QtDebug>

#include "includes/scoped_ptr.h"
#include "core/logging.h"
#include "core/song.h"
#include "core/filewriteguard.h"
#include "utilities/lrcutils.h"
#include "constants/timeconstants.h"

#include "albumcovertagdata.h"
#include "tagid3v2version.h"

using std::make_unique;
using namespace Qt::Literals::StringLiterals;

#undef TStringToQString
#undef QStringToTString

namespace {

constexpr char kID3v2_AlbumArtist[] = "TPE2";
constexpr char kID3v2_AlbumArtistSort[] = "TSO2";
constexpr char kID3v2_AlbumSort[] = "TSOA";
constexpr char kID3v2_ArtistSort[] = "TSOP";
constexpr char kID3v2_TitleSort[] = "TSOT";
constexpr char kID3v2_Track[] = "TRCK";
constexpr char kID3v2_Disc[] = "TPOS";
constexpr char kID3v2_Composer[] = "TCOM";
constexpr char kID3v2_ComposerSort[] = "TSOC";
constexpr char kID3v2_Performer[] = "TOPE";
constexpr char kID3v2_Grouping[] = "TIT1";
constexpr char kID3v2_Compilation[] = "TCMP";
constexpr char kID3v2_OriginalReleaseTime[] = "TDOR";
constexpr char kID3v2_OriginalReleaseYear[] = "TORY";
constexpr char kID3v2_UnsychronizedLyrics[] = "USLT";
constexpr char kID3v2_SynchronizedLyrics[] = "SYLT";
constexpr char kID3v2_CoverArt[] = "APIC";
constexpr char kID3v2_FMPS_Playcount[] = "FMPS_Playcount";
constexpr char kID3v2_FMPS_Rating[] = "FMPS_Rating";
constexpr char kID3v2_LyricsTranslation[] = "LYRICS_TRANSLATION";
constexpr char kID3v2_Unique_File_Identifier[] = "UFID";
constexpr char kID3v2_MusicBrainz_UFID_Owner[] = "http://musicbrainz.org";
constexpr char kID3v2_UserDefinedTextInformationFrame[] = "TXXX";
constexpr char kID3v2_Popularimeter[] = "POPM";
constexpr char kID3v2_BPM[] = "TBPM";
constexpr char kID3v2_Mood[] = "TMOO";
constexpr char kID3v2_Initial_Key[] = "TKEY";
constexpr char kID3v2_AcoustId[] = "Acoustid Id";
constexpr char kID3v2_AcoustId_Fingerprint[] = "Acoustid Fingerprint";
constexpr char kID3v2_MusicBrainz_AlbumArtistId[] = "MusicBrainz Album Artist Id";
constexpr char kID3v2_MusicBrainz_ArtistId[] = "MusicBrainz Artist Id";
constexpr char kID3v2_MusicBrainz_OriginalArtistId[] = "MusicBrainz Original Artist Id";
constexpr char kID3v2_MusicBrainz_AlbumId[] = "MusicBrainz Album Id";
constexpr char kID3v2_MusicBrainz_OriginalAlbumId[] = "MusicBrainz Original Album Id";
constexpr char kID3v2_MusicBrainz_RecordingId[] = "MUSICBRAINZ_TRACKID";
constexpr char kID3v2_MusicBrainz_TrackId[] = "MusicBrainz Release Track Id";
constexpr char kID3v2_MusicBrainz_DiscId[] = "MusicBrainz Disc Id";
constexpr char kID3v2_MusicBrainz_ReleaseGroupId[] = "MusicBrainz Release Group Id";
constexpr char kID3v2_MusicBrainz_WorkId[] = "MusicBrainz Work Id";

constexpr char kVorbisComment_AlbumArtist1[] = "ALBUMARTIST";
constexpr char kVorbisComment_AlbumArtist2[] = "ALBUM ARTIST";
constexpr char kVorbisComment_AlbumArtistSort[] = "ALBUMARTISTSORT";
constexpr char kVorbisComment_AlbumSort[] = "ALBUMSORT";
constexpr char kVorbisComment_ArtistSort[] = "ARTISTSORT";
constexpr char kVorbisComment_TitleSort[] = "TITLESORT";
constexpr char kVorbisComment_Composer[] = "COMPOSER";
constexpr char kVorbisComment_ComposerSort[] = "COMPOSERSORT";
constexpr char kVorbisComment_Performer[] = "PERFORMER";
constexpr char kVorbisComment_PerformerSort[] = "PERFORMERSORT";
constexpr char kVorbisComment_Grouping1[] = "GROUPING";
constexpr char kVorbisComment_Grouping2[] = "CONTENT GROUP";
constexpr char kVorbisComment_OriginalYear1[] = "ORIGINALDATE";
constexpr char kVorbisComment_OriginalYear2[] = "ORIGINALYEAR";
constexpr char kVorbisComment_Track[] = "TRACKNUMBER";
constexpr char kVorbisComment_Disc[] = "DISCNUMBER";
constexpr char kVorbisComment_Compilation[] = "COMPILATION";
constexpr char kVorbisComment_CoverArt[] = "COVERART";
constexpr char kVorbisComment_CoverArtMime[] = "COVERARTMIME";
constexpr char kVorbisComment_FMPS_Playcount[] = "FMPS_PLAYCOUNT";
constexpr char kVorbisComment_FMPS_Rating[] = "FMPS_RATING";
constexpr char kVorbisComment_LyricsTranslation[] = "LYRICS_TRANSLATION";
constexpr char kVorbisComment_Lyrics[] = "LYRICS";
constexpr char kVorbisComment_UnsyncedLyrics[] = "UNSYNCEDLYRICS";
constexpr char kVorbisComment_SyncedLyrics[] = "SYNCEDLYRICS";
constexpr char kVorbisComment_BPM[] = "BPM";
constexpr char kVorbisComment_Mood[] = "MOOD";
constexpr char kVorbisComment_Initial_Key[] = "INITIALKEY";
constexpr char kVorbisComment_AcoustId[] = "ACOUSTID_ID";
constexpr char kVorbisComment_AcoustId_Fingerprint[] = "ACOUSTID_FINGERPRINT";
constexpr char kVorbisComment_MusicBrainz_AlbumArtistId[] = "MUSICBRAINZ_ALBUMARTISTID";
constexpr char kVorbisComment_MusicBrainz_ArtistId[] = "MUSICBRAINZ_ARTISTID";
constexpr char kVorbisComment_MusicBrainz_OriginalArtistId[] = "MUSICBRAINZ_ORIGINALARTISTID";
constexpr char kVorbisComment_MusicBrainz_AlbumId[] = "MUSICBRAINZ_ALBUMID";
constexpr char kVorbisComment_MusicBrainz_OriginalAlbumId[] = "MUSICBRAINZ_ORIGINALALBUMID";
constexpr char kVorbisComment_MusicBrainz_TackId[] = "MUSICBRAINZ_TRACKID";
constexpr char kVorbisComment_MusicBrainz_ReleaseTrackId[] = "MUSICBRAINZ_RELEASETRACKID";
constexpr char kVorbisComment_MusicBrainz_DiscId[] = "MUSICBRAINZ_DISCID";
constexpr char kVorbisComment_MusicBrainz_ReleaseGroupId[] = "MUSICBRAINZ_RELEASEGROUPID";
constexpr char kVorbisComment_MusicBrainz_WorkId[] = "MUSICBRAINZ_WORKID";
constexpr char kVorbisComment_R128_Track_Gain[] = "R128_TRACK_GAIN";

constexpr char kMP4_AlbumArtist[] = "aART";
constexpr char kMP4_Composer[] = "\251wrt";
constexpr char kMP4_Grouping[] = "\251grp";
constexpr char kMP4_Lyrics[] = "\251lyr";
constexpr char kMP4_Track[] = "trkn";
constexpr char kMP4_Disc[] = "disk";
constexpr char kMP4_Compilation[] = "cpil";
constexpr char kMP4_CoverArt[] = "covr";
constexpr char kMP4_OriginalYear[] = "----:com.apple.iTunes:ORIGINAL YEAR";
constexpr char kMP4_FMPS_Playcount[] = "----:com.apple.iTunes:FMPS_Playcount";
constexpr char kMP4_FMPS_Rating[] = "----:com.apple.iTunes:FMPS_Rating";
constexpr char kMP4_LyricsTranslation[] = "----:com.apple.iTunes:LYRICS_TRANSLATION";
constexpr char kMP4_BPM[] = "tmpo";
constexpr char kMP4_AcoustId[] = "----:com.apple.iTunes:Acoustid Id";
constexpr char kMP4_AcoustId_Fingerprint[] = "----:com.apple.iTunes:Acoustid Fingerprint";
constexpr char kMP4_MusicBrainz_AlbumArtistId[] = "----:com.apple.iTunes:MusicBrainz Album Artist Id";
constexpr char kMP4_MusicBrainz_ArtistId[] = "----:com.apple.iTunes:MusicBrainz Artist Id";
constexpr char kMP4_MusicBrainz_OriginalArtistId[] = "----:com.apple.iTunes:MusicBrainz Original Artist Id";
constexpr char kMP4_MusicBrainz_AlbumId[] = "----:com.apple.iTunes:MusicBrainz Album Id";
constexpr char kMP4_MusicBrainz_OriginalAlbumId[] = "----:com.apple.iTunes:MusicBrainz Original Album Id";
constexpr char kMP4_MusicBrainz_RecordingId[] = "----:com.apple.iTunes:MusicBrainz Track Id";
constexpr char kMP4_MusicBrainz_TrackId[] = "----:com.apple.iTunes:MusicBrainz Release Track Id";
constexpr char kMP4_MusicBrainz_DiscId[] = "----:com.apple.iTunes:MusicBrainz Disc Id";
constexpr char kMP4_MusicBrainz_ReleaseGroupId[] = "----:com.apple.iTunes:MusicBrainz Release Group Id";
constexpr char kMP4_MusicBrainz_WorkId[] = "----:com.apple.iTunes:MusicBrainz Work Id";

constexpr char kAPE_AlbumArtist[] = "ALBUM ARTIST";
constexpr char kAPE_Composer[] = "COMPOSER";
constexpr char kAPE_Performer[] = "PERFORMER";
constexpr char kAPE_Grouping[] = "GROUPING";
constexpr char kAPE_Track[] = "TRACK";
constexpr char kAPE_Disc[] = "DISC";
constexpr char kAPE_Compilation[] = "COMPILATION";
constexpr char kAPE_CoverArt[] = "COVER ART (FRONT)";
constexpr char kAPE_FMPS_Playcount[] = "FMPS_PLAYCOUNT";
constexpr char kAPE_FMPS_Rating[] = "FMPS_RATING";
constexpr char kAPE_LyricsTranslation[] = "LYRICS_TRANSLATION";
constexpr char kAPE_Lyrics[] = "LYRICS";
constexpr char kAPE_SyncedLyrics[] = "SYNCEDLYRICS";
constexpr char kAPE_BPM[] = "BPM";
constexpr char kAPE_AcoustId[] = "ACOUSTID_ID";
constexpr char kAPE_AcoustId_Fingerprint[] = "ACOUSTID_FINGERPRINT";
constexpr char kAPE_MusicBrainz_AlbumArtistId[] = "MUSICBRAINZ_ALBUMARTISTID";
constexpr char kAPE_MusicBrainz_ArtistId[] = "MUSICBRAINZ_ARTISTID";
constexpr char kAPE_MusicBrainz_OriginalArtistId[] = "MUSICBRAINZ_ORIGINALARTISTID";
constexpr char kAPE_MusicBrainz_AlbumId[] = "MUSICBRAINZ_ALBUMID";
constexpr char kAPE_MusicBrainz_OriginalAlbumId[] = "MUSICBRAINZ_ORIGINALALBUMID";
constexpr char kAPE_MusicBrainz_TackId[] = "MUSICBRAINZ_TRACKID";
constexpr char kAPE_MusicBrainz_ReleaseTrackId[] = "MUSICBRAINZ_RELEASETRACKID";
constexpr char kAPE_MusicBrainz_DiscId[] = "MUSICBRAINZ_DISCID";
constexpr char kAPE_MusicBrainz_ReleaseGroupId[] = "MUSICBRAINZ_RELEASEGROUPID";
constexpr char kAPE_MusicBrainz_WorkId[] = "MUSICBRAINZ_WORKID";

constexpr char kASF_AlbumArtist[] = "WM/AlbumArtist";
constexpr char kASF_Composer[] = "WM/Composer";
constexpr char kASF_Lyrics[] = "WM/Lyrics";
constexpr char kASF_Disc[] = "WM/PartOfSet";
constexpr char kASF_OriginalDate[] = "WM/OriginalReleaseTime";
constexpr char kASF_OriginalYear[] = "WM/OriginalReleaseYear";
constexpr char kASF_FMPS_Playcount[] = "FMPS/Playcount";
constexpr char kASF_FMPS_Rating[] = "FMPS/Rating";
constexpr char kASF_LyricsTranslation[] = "LYRICS_TRANSLATION";
constexpr char kASF_AcoustId[] = "Acoustid/Id";
constexpr char kASF_AcoustId_Fingerprint[] = "Acoustid/Fingerprint";
constexpr char kASF_MusicBrainz_AlbumArtistId[] = "MusicBrainz/Album Artist Id";
constexpr char kASF_MusicBrainz_ArtistId[] = "MusicBrainz/Artist Id";
constexpr char kASF_MusicBrainz_OriginalArtistId[] = "MusicBrainz/Original Artist Id";
constexpr char kASF_MusicBrainz_AlbumId[] = "MusicBrainz/Album Id";
constexpr char kASF_MusicBrainz_OriginalAlbumId[] = "MusicBrainz/Original Album Id";
constexpr char kASF_MusicBrainz_RecordingId[] = "MusicBrainz/Track Id";
constexpr char kASF_MusicBrainz_TrackId[] = "MusicBrainz/Release Track Id";
constexpr char kASF_MusicBrainz_DiscId[] = "MusicBrainz/Disc Id";
constexpr char kASF_MusicBrainz_ReleaseGroupId[] = "MusicBrainz/Release Group Id";
constexpr char kASF_MusicBrainz_WorkId[] = "MusicBrainz/Work Id";

}  // namespace

void TaggerTagLib::ClearTags(Song &song) {

  song.set_title(QString());
  song.set_titlesort(QString());
  song.set_artist(QString());
  song.set_artistsort(QString());
  song.set_album(QString());
  song.set_albumsort(QString());
  song.set_albumartist(QString());
  song.set_albumartistsort(QString());
  song.set_composer(QString());
  song.set_composersort(QString());
  song.set_performer(QString());
  song.set_performersort(QString());
  song.set_grouping(QString());
  song.set_genre(QString());
  song.set_comment(QString());
  song.set_track(-1);
  song.set_disc(-1);
  song.set_year(-1);
  song.set_originalyear(-1);
  song.set_compilation(false);
  song.set_bpm(-1);
  song.set_mood(QString());
  song.set_initial_key(QString());
  song.set_art_embedded(false);
  song.set_id3v2_version(0);

  song.set_acoustid_id(QString());
  song.set_acoustid_fingerprint(QString());
  song.set_musicbrainz_album_artist_id(QString());
  song.set_musicbrainz_artist_id(QString());
  song.set_musicbrainz_original_artist_id(QString());
  song.set_musicbrainz_album_id(QString());
  song.set_musicbrainz_original_album_id(QString());
  song.set_musicbrainz_recording_id(QString());
  song.set_musicbrainz_track_id(QString());
  song.set_musicbrainz_disc_id(QString());
  song.set_musicbrainz_release_group_id(QString());
  song.set_musicbrainz_work_id(QString());

  if (song.lyrics_storage_type() == Song::StorageType::Tag) {
    song.set_lyrics(QString());
    song.set_lyrics_storage_type(Song::StorageType::None);
  }
  if (song.synced_lyrics_storage_type() == Song::StorageType::Tag) {
    song.set_synced_lyrics(QString());
    song.set_synced_lyrics_storage_type(Song::StorageType::None);
  }

}

// A song without a compilation tag is a compilation when the artist or album artist is various artists.
bool TaggerTagLib::IsVariousArtists(const Song &song) {

  return song.artist().compare("various artists"_L1, Qt::CaseInsensitive) == 0 || song.albumartist().compare("various artists"_L1, Qt::CaseInsensitive) == 0;

}

// Returns the compilation value to write, or an empty string to remove it.
// A song which is not a compilation gets "0" when the file already has a compilation value, or when the song would be read as a compilation without it because of the artist.
QString TaggerTagLib::CompilationValue(const Song &song, const bool has_compilation) {

  if (song.compilation()) return u"1"_s;
  if (has_compilation || IsVariousArtists(song)) return u"0"_s;
  return QString();

}

// Returns the total of a track or disc number with a total, like "12" for "3/12", or an empty string when there's no total.
QString TaggerTagLib::NumberTotal(const QString &value) {

  const qsizetype separator = value.indexOf(u'/');
  if (separator == -1) return QString();

  return value.mid(separator + 1).trimmed();

}

// Returns the track or disc number with the total of the previous value, since the total is not stored in the song, so saving the tags doesn't remove it.
QString TaggerTagLib::NumberWithTotal(const int number, const QString &previous_value) {

  if (number <= 0) return QString();

  const QString total = NumberTotal(previous_value);
  if (total.isEmpty()) return QString::number(number);

  return QString::number(number) + u'/' + total;

}

// Returns whether the ratings are the same, a rating of 0 or less is no rating.
bool TaggerTagLib::IsSameRating(const float rating1, const float rating2) {
  return (rating1 <= 0.0F && rating2 <= 0.0F) || std::abs(rating1 - rating2) < 0.001F;
}

// Returns whether the FMPS rating read from a file is used, FMPS ratings are between 0 and 1, where 0 is not rated.
// Ratings out of range, like from another scale, or not a number, are ignored.
bool TaggerTagLib::IsValidFMPSRating(const float rating) {
  return rating > 0.0F && rating <= 1.0F;
}

// Returns whether the comments frame has a description, which is not the comment, like the gapless and normalization info of iTunes, and the custom fields of other taggers.
bool TaggerTagLib::IsOtherCommentsFrame(const TagLib::ID3v2::Frame *frame) {

  const TagLib::ID3v2::CommentsFrame *comments_frame = dynamic_cast<const TagLib::ID3v2::CommentsFrame*>(frame);
  return comments_frame && !comments_frame->description().isEmpty();

}

// Returns the comment of the ID3v2 tag, which is the text of the first comments frame without a description.
// Unlike ID3v2::Tag::comment(), the comment is not read from the first comments frame when none is without a description, which has another description, like the frames of iTunes.
TagLib::String TaggerTagLib::ID3v2Comment(const TagLib::ID3v2::Tag *tag) {

  const TagLib::ID3v2::FrameList comments_frames = tag->frameList("COMM");
  for (const TagLib::ID3v2::Frame *frame : comments_frames) {
    const TagLib::ID3v2::CommentsFrame *comments_frame = dynamic_cast<const TagLib::ID3v2::CommentsFrame*>(frame);
    if (comments_frame && comments_frame->description().isEmpty()) return frame->toString();
  }

  return TagLib::String();

}

// Takes the comments frames with a description out of the ID3v2 tag, without deleting them, so they are not removed or changed when the comment is set, TagLib removes all comments frames for an empty comment, and sets the text of the first one when none is without a description.
TagLib::ID3v2::FrameList TaggerTagLib::TakeOtherCommentsFrames(TagLib::ID3v2::Tag *tag) {

  TagLib::ID3v2::FrameList other_comments_frames;
  const TagLib::ID3v2::FrameList comments_frames = tag->frameList("COMM");
  for (TagLib::ID3v2::Frame *frame : comments_frames) {
    if (!IsOtherCommentsFrame(frame)) continue;
    tag->removeFrame(frame, false);
    other_comments_frames.append(frame);
  }

  return other_comments_frames;

}

// Takes all the comments frames out of the ID3v2 tag, without deleting them, so they are not removed or changed when the tags are copied, TagLib removes all comments frames for an empty comment.
TagLib::ID3v2::FrameList TaggerTagLib::TakeCommentsFrames(TagLib::ID3v2::Tag *tag) {

  const TagLib::ID3v2::FrameList comments_frames = tag->frameList("COMM");
  for (TagLib::ID3v2::Frame *frame : comments_frames) {
    tag->removeFrame(frame, false);
  }

  return comments_frames;

}

// Adds the comments frames taken out with TakeOtherCommentsFrames() or TakeCommentsFrames() back to the ID3v2 tag.
void TaggerTagLib::RestoreCommentsFrames(TagLib::ID3v2::Tag *tag, const TagLib::ID3v2::FrameList &comments_frames) {

  for (TagLib::ID3v2::Frame *frame : comments_frames) {
    tag->addFrame(frame);
  }

}

// Returns whether the ID3v1 comment is the data of a comments frame with a description, like the frames of iTunes, TagLib copies the text of the first comments frame to an empty ID3v1 comment when saving.
// TagLib writes the first 28 characters of the text, other taggers can write 30, and the ID3v1 comment is read without the spaces around it, and can have null characters after it, so it's compared with the first 28 and 30 characters without the spaces, not with any start of the text, which would also match a short comment.
bool TaggerTagLib::IsOtherCommentsData(const TagLib::ID3v2::FrameList &comments_frames, const TagLib::String &comment) {

  QString id3v1_comment = TaggerTagLib::TagLibStringToQString(comment);
  const qsizetype null_index = id3v1_comment.indexOf(QChar(u'\0'));
  if (null_index != -1) id3v1_comment.truncate(null_index);
  id3v1_comment = id3v1_comment.trimmed();
  if (id3v1_comment.isEmpty()) return false;

  return std::any_of(comments_frames.begin(), comments_frames.end(), [&id3v1_comment](const TagLib::ID3v2::Frame *frame) {
    if (!IsOtherCommentsFrame(frame)) return false;
    const QString text = TaggerTagLib::TagLibStringToQString(frame->toString());
    return text.left(28).trimmed() == id3v1_comment || text.left(30).trimmed() == id3v1_comment;
  });

}

// Returns the ID3v2 tag of the file, when it has one.
TagLib::ID3v2::Tag *TaggerTagLib::ExistingID3v2Tag(TagLib::File *file) {

  if (TagLib::MPEG::File *file_mpeg = dynamic_cast<TagLib::MPEG::File*>(file)) {
    return file_mpeg->hasID3v2Tag() ? file_mpeg->ID3v2Tag() : nullptr;
  }
  if (TagLib::RIFF::WAV::File *file_wav = dynamic_cast<TagLib::RIFF::WAV::File*>(file)) {
    return file_wav->hasID3v2Tag() ? file_wav->ID3v2Tag() : nullptr;
  }
  if (TagLib::RIFF::AIFF::File *file_aiff = dynamic_cast<TagLib::RIFF::AIFF::File*>(file)) {
    return file_aiff->hasID3v2Tag() ? file_aiff->tag() : nullptr;
  }

  return ID3v2FileTag(file, false);

}

// Returns the ID3v2 tag of DSF, DSDIFF and TrueAudio files, which store the tags in an ID3v2 tag, or nullptr for other files.
// When create is false, nullptr is also returned when the file doesn't have an ID3v2 tag, the tag of a DSF file always exists.
TagLib::ID3v2::Tag *TaggerTagLib::ID3v2FileTag(TagLib::File *file, const bool create) {

#ifdef HAVE_TAGLIB_DSFFILE
  if (TagLib::DSF::File *file_dsf = dynamic_cast<TagLib::DSF::File*>(file)) {
    return file_dsf->tag();
  }
#endif

#ifdef HAVE_TAGLIB_DSDIFFFILE
  if (TagLib::DSDIFF::File *file_dsdiff = dynamic_cast<TagLib::DSDIFF::File*>(file)) {
    return create || file_dsdiff->hasID3v2Tag() ? file_dsdiff->ID3v2Tag(true) : nullptr;
  }
#endif

  if (TagLib::TrueAudio::File *file_trueaudio = dynamic_cast<TagLib::TrueAudio::File*>(file)) {
    return create || file_trueaudio->hasID3v2Tag() ? file_trueaudio->ID3v2Tag(true) : nullptr;
  }

  return nullptr;

}

// Removes all the TXXX frames with the description, like UserTextIdentificationFrame::find() the description is compared case sensitive.
// Only removing the first frame would leave a duplicate frame from another tagger, which is then the first frame and is read instead of the new frame.
void TaggerTagLib::RemoveUserTextFrames(TagLib::ID3v2::Tag *tag, const TagLib::String &description) {

  // The frame list is copied, removeFrame() removes the frame from the list of the tag and deletes it.
  const TagLib::ID3v2::FrameList frames = tag->frameList(kID3v2_UserDefinedTextInformationFrame);
  for (TagLib::ID3v2::Frame *frame : frames) {
    const TagLib::ID3v2::UserTextIdentificationFrame *user_text_frame = dynamic_cast<const TagLib::ID3v2::UserTextIdentificationFrame*>(frame);
    if (user_text_frame && user_text_frame->description() == description) {
      tag->removeFrame(frame);
    }
  }

}

// Sets the MusicBrainz recording ID in the UFID frame, where MusicBrainz Picard and TagLib store it, and where other tools read it.
void TaggerTagLib::SetMusicBrainzRecordingIdUFIDFrame(const QString &recording_id, TagLib::ID3v2::Tag *tag) {

  const TagLib::String owner(kID3v2_MusicBrainz_UFID_Owner);
  const QByteArray identifier = recording_id.toUtf8();
  const TagLib::ByteVector t_identifier(identifier.constData(), static_cast<uint>(identifier.size()));
  if (TagLib::ID3v2::UniqueFileIdentifierFrame *frame = TagLib::ID3v2::UniqueFileIdentifierFrame::findByOwner(tag, owner)) {
    frame->setIdentifier(t_identifier);
  }
  else {
    tag->addFrame(new TagLib::ID3v2::UniqueFileIdentifierFrame(owner, t_identifier));
  }

}

bool TaggerTagLib::IsCoverPicture(const TagLib::ID3v2::AttachedPictureFrame::Type type) {
  return type == TagLib::ID3v2::AttachedPictureFrame::FrontCover || type == TagLib::ID3v2::AttachedPictureFrame::Other;
}

// The pictures which are used as the cover, the other pictures, like the back cover, are kept when the cover is changed or removed.
bool TaggerTagLib::IsCoverPicture(const TagLib::FLAC::Picture::Type type) {
  return type == TagLib::FLAC::Picture::FrontCover || type == TagLib::FLAC::Picture::Other;
}

// Returns copies of the pictures which are not the cover, to add them again after all pictures are removed.
// Single pictures are not removed with XiphComment::removePicture(), its picture list already deletes the picture, so it's deleted twice.
TagLib::List<TagLib::FLAC::Picture*> TaggerTagLib::CopyOtherPictures(const TagLib::List<TagLib::FLAC::Picture*> &pictures) {

  TagLib::List<TagLib::FLAC::Picture*> other_pictures;
  for (const TagLib::FLAC::Picture *picture : pictures) {
    if (!IsCoverPicture(picture->type())) {
      other_pictures.append(new TagLib::FLAC::Picture(picture->render()));
    }
  }

  return other_pictures;

}

// Returns the front cover, or the first picture of type other when there is no front cover, pictures without data are skipped.
const TagLib::FLAC::Picture *TaggerTagLib::CoverPicture(const TagLib::List<TagLib::FLAC::Picture*> &pictures) {

  const TagLib::FLAC::Picture *other_picture = nullptr;
  for (const TagLib::FLAC::Picture *picture : pictures) {
    if (picture->data().isEmpty()) {
      continue;
    }
    if (picture->type() == TagLib::FLAC::Picture::FrontCover) {
      return picture;
    }
    if (picture->type() == TagLib::FLAC::Picture::Other && !other_picture) {
      other_picture = picture;
    }
  }

  return other_picture;

}

// Sets the text of an MP4 item, or removes the item when the text is empty, since an empty item is written as an empty atom.
void TaggerTagLib::SetMP4TextItem(TagLib::MP4::Tag *tag, const char *key, const QString &text) {

  if (text.isEmpty()) {
    tag->removeItem(key);
  }
  else {
    tag->setItem(key, TagLib::StringList(TaggerTagLib::QStringToTagLibString(text)));
  }

}

// Returns the text of the ASF disc, which can include the number of discs, like "1/2".
// It's normally text, but some taggers write it as a number.
// Returns the first value of the attribute as a string, or nothing when the file doesn't have the attribute.
std::optional<TagLib::String> TaggerTagLib::ASFAttribute(const TagLib::ASF::AttributeListMap &attributes_map, const char *attribute) {

  if (!attributes_map.contains(attribute)) return std::nullopt;

  const TagLib::ASF::AttributeList &attributes = attributes_map[attribute];
  if (attributes.isEmpty()) return std::nullopt;

  return attributes.front().toString();

}

QString TaggerTagLib::ASFDiscText(const TagLib::ASF::AttributeListMap &attributes_map) {

  if (!attributes_map.contains(kASF_Disc)) return QString();

  const TagLib::ASF::AttributeList &attributes = attributes_map[kASF_Disc];
  if (attributes.isEmpty()) return QString();

  const TagLib::ASF::Attribute &attribute = attributes.front();
  if (attribute.type() == TagLib::ASF::Attribute::UnicodeType) {
    return TaggerTagLib::TagLibStringToQString(attribute.toString()).trimmed();
  }
  if (attribute.type() == TagLib::ASF::Attribute::DWordType) {
    return QString::number(attribute.toUInt());
  }

  return QString();

}

// Returns the ASF original year, from the original release time, which can be a date, or the original release year, or no value when neither is set.
std::optional<int> TaggerTagLib::ASFOriginalYear(const TagLib::ASF::AttributeListMap &attributes_map) {

  const char *attribute_name = attributes_map.contains(kASF_OriginalDate) ? kASF_OriginalDate : kASF_OriginalYear;
  if (!attributes_map.contains(attribute_name)) return std::nullopt;

  const TagLib::ASF::AttributeList &attributes = attributes_map[attribute_name];
  if (attributes.isEmpty()) return std::nullopt;

  return TaggerTagLib::TagLibStringToQString(attributes.front().toString()).left(4).toInt();

}

TaggerTagLib::TaggerTagLib() : factory_(new TagLibFileRefFactory) {}

TaggerTagLib::~TaggerTagLib() {
  delete factory_;
}

TaggerResult TaggerTagLib::IsMediaFile(const QString &filename) const {

  qLog(Debug) << "Checking for valid file" << filename;

  ScopedPtr<TagLib::IOStream> stream(factory_->GetReadOnlyStream(filename));
  ScopedPtr<TagLib::FileRef> fileref(factory_->GetFileRef(&*stream));
  return fileref &&
         !fileref->isNull() &&
         fileref->file() &&
         fileref->tag() ? TaggerResult::ErrorCode::Success : TaggerResult::ErrorCode::Unsupported;

}

Song::FileType TaggerTagLib::GuessFileType(TagLib::FileRef *fileref) {

  if (dynamic_cast<TagLib::RIFF::WAV::File*>(fileref->file())) return Song::FileType::WAV;
  if (dynamic_cast<TagLib::FLAC::File*>(fileref->file())) return Song::FileType::FLAC;
  if (dynamic_cast<TagLib::WavPack::File*>(fileref->file())) return Song::FileType::WavPack;
  if (dynamic_cast<TagLib::Ogg::FLAC::File*>(fileref->file())) return Song::FileType::OggFlac;
  if (dynamic_cast<TagLib::Ogg::Vorbis::File*>(fileref->file())) return Song::FileType::OggVorbis;
  if (dynamic_cast<TagLib::Ogg::Opus::File*>(fileref->file())) return Song::FileType::OggOpus;
  if (dynamic_cast<TagLib::Ogg::Speex::File*>(fileref->file())) return Song::FileType::OggSpeex;
  if (dynamic_cast<TagLib::MPEG::File*>(fileref->file())) return Song::FileType::MPEG;
  if (dynamic_cast<TagLib::MP4::File*>(fileref->file())) return Song::FileType::MP4;
  if (dynamic_cast<TagLib::ASF::File*>(fileref->file())) return Song::FileType::ASF;
  if (dynamic_cast<TagLib::RIFF::AIFF::File*>(fileref->file())) return Song::FileType::AIFF;
  if (dynamic_cast<TagLib::MPC::File*>(fileref->file())) return Song::FileType::MPC;
  if (dynamic_cast<TagLib::TrueAudio::File*>(fileref->file())) return Song::FileType::TrueAudio;
  if (dynamic_cast<TagLib::APE::File*>(fileref->file())) return Song::FileType::APE;
  if (dynamic_cast<TagLib::Mod::File*>(fileref->file())) return Song::FileType::MOD;
  if (dynamic_cast<TagLib::S3M::File*>(fileref->file())) return Song::FileType::S3M;
  if (dynamic_cast<TagLib::XM::File*>(fileref->file())) return Song::FileType::XM;
  if (dynamic_cast<TagLib::IT::File*>(fileref->file())) return Song::FileType::IT;
#ifdef HAVE_TAGLIB_DSFFILE
  if (dynamic_cast<TagLib::DSF::File*>(fileref->file())) return Song::FileType::DSF;
#endif
#ifdef HAVE_TAGLIB_DSDIFFFILE
  if (dynamic_cast<TagLib::DSDIFF::File*>(fileref->file())) return Song::FileType::DSDIFF;
#endif

  return Song::FileType::Unknown;

}

// Returns the ID3v2 version to save, by default the version of the existing tag, so saving a tag doesn't convert ID3v2.3 tags to ID3v2.4, which older players can't read.
TagLib::ID3v2::Version TaggerTagLib::ID3v2VersionToSave(const TagLib::ID3v2::Tag *tag, const TagID3v2Version tag_id3v2_version) {

  switch (tag_id3v2_version) {
    case TagID3v2Version::V3:
      return TagLib::ID3v2::v3;
    case TagID3v2Version::V4:
      return TagLib::ID3v2::v4;
    case TagID3v2Version::Default:
      break;
  }

  // TagLib can't write ID3v2.2, so those are saved as ID3v2.4.
  if (tag && tag->header() && tag->header()->majorVersion() == 3) {
    return TagLib::ID3v2::v3;
  }

  return TagLib::ID3v2::v4;

}

// Saves the file, with the given ID3v2 version for files with ID3v2 tags.
bool TaggerTagLib::SaveFile(TagLib::FileRef *fileref, const TagID3v2Version tag_id3v2_version) {

  if (TagLib::MPEG::File *file_mpeg = dynamic_cast<TagLib::MPEG::File*>(fileref->file())) {
    // The tags are duplicated here like TagLib does when saving, except for the comment, which TagLib reads from the comments frames with a description, like the frames of iTunes, when the ID3v2 tag has no comment.
    // The comments frames are taken out while the ID3v1 tag is copied, TagLib would remove all of them for an empty comment, and the comment it copies is not kept.
    if (TagLib::ID3v1::Tag *id3v1_tag = file_mpeg->ID3v1Tag()) {
      TagLib::ID3v2::Tag *id3v2_tag = file_mpeg->ID3v2Tag(true);
      const TagLib::ID3v2::FrameList comments_frames = TakeCommentsFrames(id3v2_tag);
      TagLib::Tag::duplicate(id3v1_tag, id3v2_tag, false);
      id3v2_tag->removeFrames("COMM");
      RestoreCommentsFrames(id3v2_tag, comments_frames);
      // The ID3v1 comment is copied when the ID3v2 tag has no comment other than the frames with a description, and the APE tag has no comment, which is read before the ID3v1 comment.
      // The ID3v1 comment is not copied when it's the data of a frame with a description, which TagLib copied to it when saving.
      const bool ape_comment = file_mpeg->hasAPETag() && !file_mpeg->APETag()->comment().isEmpty();
      if (ID3v2Comment(id3v2_tag).isEmpty() && !ape_comment && !id3v1_tag->comment().isEmpty() && !IsOtherCommentsData(comments_frames, id3v1_tag->comment())) {
        const TagLib::ID3v2::FrameList other_comments_frames = TakeOtherCommentsFrames(id3v2_tag);
        id3v2_tag->setComment(id3v1_tag->comment());
        RestoreCommentsFrames(id3v2_tag, other_comments_frames);
      }
    }
    if (TagLib::ID3v2::Tag *id3v2_tag = file_mpeg->ID3v2Tag()) {
      TagLib::ID3v1::Tag *id3v1_tag = file_mpeg->ID3v1Tag(true);
      const bool id3v1_comment_empty = id3v1_tag->comment().isEmpty();
      TagLib::Tag::duplicate(id3v2_tag, id3v1_tag, false);
      if (id3v1_comment_empty) {
        id3v1_tag->setComment(ID3v2Comment(id3v2_tag));
      }
    }
    return file_mpeg->save(TagLib::MPEG::File::AllTags, TagLib::File::StripOthers, ID3v2VersionToSave(file_mpeg->hasID3v2Tag() ? file_mpeg->ID3v2Tag() : nullptr, tag_id3v2_version), TagLib::File::DoNotDuplicate);
  }

  if (TagLib::RIFF::WAV::File *file_wav = dynamic_cast<TagLib::RIFF::WAV::File*>(fileref->file())) {
    return file_wav->save(TagLib::RIFF::WAV::File::AllTags, TagLib::File::StripOthers, ID3v2VersionToSave(file_wav->hasID3v2Tag() ? file_wav->ID3v2Tag() : nullptr, tag_id3v2_version));
  }

  if (TagLib::RIFF::AIFF::File *file_aiff = dynamic_cast<TagLib::RIFF::AIFF::File*>(fileref->file())) {
    return file_aiff->save(ID3v2VersionToSave(file_aiff->hasID3v2Tag() ? file_aiff->tag() : nullptr, tag_id3v2_version));
  }

#ifdef HAVE_TAGLIB_DSFFILE
  if (TagLib::DSF::File *file_dsf = dynamic_cast<TagLib::DSF::File*>(fileref->file())) {
    // The tag of a DSF file is always an ID3v2 tag, a new tag has the header of an ID3v2.4 tag.
    return file_dsf->save(ID3v2VersionToSave(file_dsf->tag(), tag_id3v2_version));
  }
#endif

#ifdef HAVE_TAGLIB_DSDIFFFILE
  if (TagLib::DSDIFF::File *file_dsdiff = dynamic_cast<TagLib::DSDIFF::File*>(fileref->file())) {
    return file_dsdiff->save(TagLib::DSDIFF::File::AllTags, TagLib::File::StripOthers, ID3v2VersionToSave(file_dsdiff->hasID3v2Tag() ? file_dsdiff->ID3v2Tag() : nullptr, tag_id3v2_version));
  }
#endif

  // TagLib can't save TrueAudio files with ID3v2.3 tags, they are saved with ID3v2.4.
  return fileref->save();

}

// Closes the stream after the file is saved, returns false when writing the file failed, TagLib returns success when saving even when the writes failed.
bool TaggerTagLib::CloseWriteStream(TagLib::IOStream *stream) {

  if (TaggerFileStream *file_stream = dynamic_cast<TaggerFileStream*>(stream)) {
    return file_stream->Close();
  }

  return true;

}

TaggerResult TaggerTagLib::Read(const SharedPtr<TagLib::FileRef> &fileref, Song &song) const {

  song.set_filetype(GuessFileType(&*fileref));

  if (fileref->audioProperties()) {
    song.set_bitrate(fileref->audioProperties()->bitrate());
    song.set_samplerate(fileref->audioProperties()->sampleRate());
    song.set_length_nanosec(fileref->audioProperties()->lengthInMilliseconds() * kNsecPerMsec);
  }

  TagLib::Tag *tag = fileref->tag();
  if (tag) {
    song.set_title(tag->title());
    song.set_artist(tag->artist());  // TPE1
    song.set_album(tag->album());
    song.set_genre(tag->genre());
    song.set_year(static_cast<int>(tag->year()));
    song.set_track(static_cast<int>(tag->track()));
    song.set_comment(tag->comment());
    song.set_valid(true);
  }

  QString disc;
  QString compilation;

  // Handle all the files which have VorbisComments (Ogg, OPUS, ...) in the same way;
  // apart, so we keep specific behavior for some formats by adding another "else if" block below.
  if (TagLib::Ogg::XiphComment *vorbis_comment = dynamic_cast<TagLib::Ogg::XiphComment*>(fileref->file()->tag())) {
    ParseVorbisComments(vorbis_comment->fieldListMap(), disc, compilation, song);
    if (song.url().isLocalFile() && CoverPicture(vorbis_comment->pictureList())) {
      song.set_art_embedded(true);
    }
  }

  if (TagLib::FLAC::File *file_flac = dynamic_cast<TagLib::FLAC::File*>(fileref->file())) {
    song.set_bitdepth(file_flac->audioProperties()->bitsPerSample());
    if (file_flac->xiphComment()) {
      ParseVorbisComments(file_flac->xiphComment()->fieldListMap(), disc, compilation, song);
    }
    // The cover can be a picture of the FLAC file, or a picture in the Vorbis comment, which TagLib reads from METADATA_BLOCK_PICTURE and COVERART fields.
    if (song.url().isLocalFile() && (CoverPicture(file_flac->pictureList()) || (file_flac->xiphComment() && CoverPicture(file_flac->xiphComment()->pictureList())))) {
      song.set_art_embedded(true);
    }
    if (tag) {
      song.set_comment(tag->comment());
    }
  }

  else if (TagLib::WavPack::File *file_wavpack = dynamic_cast<TagLib::WavPack::File*>(fileref->file())) {
    song.set_bitdepth(file_wavpack->audioProperties()->bitsPerSample());
    if (file_wavpack->APETag()) {
      ParseAPETags(file_wavpack->APETag()->itemListMap(), disc, compilation, song);
    }
    if (tag) {
      song.set_comment(tag->comment());
    }
  }

  else if (TagLib::APE::File *file_ape = dynamic_cast<TagLib::APE::File*>(fileref->file())) {
    song.set_bitdepth(file_ape->audioProperties()->bitsPerSample());
    if (file_ape->APETag()) {
      ParseAPETags(file_ape->APETag()->itemListMap(), disc, compilation, song);
    }
    if (tag) {
      song.set_comment(tag->comment());
    }
  }

  else if (TagLib::MPEG::File *file_mpeg = dynamic_cast<TagLib::MPEG::File*>(fileref->file())) {
    if (file_mpeg->hasID3v2Tag()) {
      ParseID3v2Tags(file_mpeg->ID3v2Tag(), disc, compilation, song);
    }
    // The comment is read from the APE tag and then the ID3v1 tag when the ID3v2 tag only has comments frames with a description, like TagLib does when the ID3v2 tag has no comment.
    if (song.comment().isEmpty() && file_mpeg->hasAPETag()) {
      song.set_comment(file_mpeg->APETag()->comment());
    }
    // An ID3v1 comment which is the data of a frame with a description, copied by TagLib when saving, is not used, TagLib already read it as the comment when the first frame with a description is empty.
    if (TagLib::ID3v1::Tag *id3v1_tag = file_mpeg->ID3v1Tag()) {
      const QString id3v1_comment = TagLibStringToQString(id3v1_tag->comment());
      if (file_mpeg->hasID3v2Tag() && IsOtherCommentsData(file_mpeg->ID3v2Tag()->frameList("COMM"), id3v1_tag->comment())) {
        if (song.comment() == id3v1_comment && ID3v2Comment(file_mpeg->ID3v2Tag()).isEmpty()) {
          song.set_comment(QString());
        }
      }
      else if (song.comment().isEmpty()) {
        song.set_comment(id3v1_comment);
      }
    }
  }

  else if (TagLib::MP4::File *file_mp4 = dynamic_cast<TagLib::MP4::File*>(fileref->file())) {
    song.set_bitdepth(file_mp4->audioProperties()->bitsPerSample());
    if (file_mp4->tag()) {
      ParseMP4Tags(file_mp4->tag(), disc, compilation, song);
    }
  }

  else if (TagLib::ASF::File *file_asf = dynamic_cast<TagLib::ASF::File*>(fileref->file())) {
    song.set_bitdepth(file_asf->audioProperties()->bitsPerSample());
    if (file_asf->tag()) {
      song.set_comment(file_asf->tag()->comment());
      ParseASFTags(file_asf->tag(), disc, compilation, song);
    }
  }

  else if (TagLib::MPC::File *file_mpc = dynamic_cast<TagLib::MPC::File*>(fileref->file())) {
    if (file_mpc->APETag()) {
      ParseAPETags(file_mpc->APETag()->itemListMap(), disc, compilation, song);
    }
    if (tag) {
      song.set_comment(tag->comment());
    }
  }

  else if (TagLib::RIFF::WAV::File *file_wav = dynamic_cast<TagLib::RIFF::WAV::File*>(fileref->file())) {
    if (file_wav->hasID3v2Tag()) {
      ParseID3v2Tags(file_wav->ID3v2Tag(), disc, compilation, song);
    }
    // The comment is read from the INFO tag when the ID3v2 tag only has comments frames with a description, like TagLib does when the ID3v2 tag has no comment.
    if (song.comment().isEmpty() && file_wav->hasInfoTag()) {
      song.set_comment(file_wav->InfoTag()->comment());
    }
  }

  else if (TagLib::RIFF::AIFF::File *file_aiff = dynamic_cast<TagLib::RIFF::AIFF::File*>(fileref->file())) {
    if (file_aiff->hasID3v2Tag()) {
      ParseID3v2Tags(file_aiff->tag(), disc, compilation, song);
    }
  }

  else if (TagLib::ID3v2::Tag *file_id3v2_tag = ID3v2FileTag(fileref->file(), false)) {
    ParseID3v2Tags(file_id3v2_tag, disc, compilation, song);
  }

  else if (tag) {
    song.set_comment(tag->comment());
  }

  if (!disc.isEmpty()) {
    const qint64 i = disc.indexOf(u'/');
    if (i != -1) {
      // disc.right( i ).toInt() is total number of discs, we don't use this at the moment
      song.set_disc(disc.left(i).toInt());
    }
    else {
      song.set_disc(disc.toInt());
    }
  }

  if (compilation.isEmpty()) {
    // Compilation wasn't set, but if the artist is VA assume it's a compilation
    if (IsVariousArtists(song)) {
      song.set_compilation(true);
    }
  }
  else {
    song.set_compilation(compilation.toInt() == 1);
  }


  // Set integer fields to -1 if they're not valid

  if (song.track() <= 0) { song.set_track(-1); }
  if (song.disc() <= 0) { song.set_disc(-1); }
  if (song.year() <= 0) { song.set_year(-1); }
  if (song.originalyear() <= 0) { song.set_originalyear(-1); }
  if (song.samplerate() <= 0) { song.set_samplerate(-1); }
  if (song.bitdepth() <= 0) { song.set_bitdepth(-1); }
  if (song.bitrate() <= 0) { song.set_bitrate(-1); }
  if (song.lastplayed() <= 0) { song.set_lastplayed(-1); }

  if (song.filetype() == Song::FileType::Unknown) {
    return TaggerResult::ErrorCode::Unsupported;
  }

  return TaggerResult::ErrorCode::Success;

}

TaggerResult TaggerTagLib::ReadFile(const QString &filename, Song &song) const {

  if (filename.isEmpty()) {
    return TaggerResult::ErrorCode::FilenameMissing;
  }

  qLog(Debug) << "Reading tags from file" << filename;

  const QFileInfo fileinfo(filename);
  if (!fileinfo.exists()) {
    qLog(Error) << "File" << filename << "does not exist";
    return TaggerResult::ErrorCode::FileDoesNotExist;
  }

  if (song.source() == Song::Source::Unknown) song.set_source(Song::Source::LocalFile);

  ClearTags(song);

  const QUrl url = QUrl::fromLocalFile(filename);
  song.set_basefilename(fileinfo.fileName());
  song.set_url(url);
  song.set_filesize(fileinfo.size());
  song.set_mtime(fileinfo.lastModified().isValid() ? std::max(fileinfo.lastModified().toSecsSinceEpoch(), 0LL) : 0LL);
  song.set_ctime(fileinfo.birthTime().isValid() ? std::max(fileinfo.birthTime().toSecsSinceEpoch(), 0LL) : fileinfo.lastModified().isValid() ? std::max(fileinfo.lastModified().toSecsSinceEpoch(), 0LL) : 0LL);
  if (song.ctime() <= 0) {
    song.set_ctime(song.mtime());
  }
  song.set_lastseen(QDateTime::currentSecsSinceEpoch());
  song.set_init_from_file(true);

  ScopedPtr<TagLib::IOStream> stream(factory_->GetReadOnlyStream(filename));
  SharedPtr<TagLib::FileRef> fileref(factory_->GetFileRef(&*stream));
  if (!fileref || fileref->isNull()) {
    qLog(Error) << "TagLib could not open file" << filename;
    return TaggerResult::ErrorCode::FileOpenError;
  }

  const TaggerResult result = Read(fileref, song);
  if (result.error_code == TaggerResult::ErrorCode::Unsupported) {
    qLog(Error) << "Unknown audio filetype reading file" << filename;
    return TaggerResult::ErrorCode::Unsupported;
  }

  qLog(Debug) << "Got tags for" << filename;

  return result;

}

#ifdef HAVE_STREAMTAGREADER

TaggerResult TaggerTagLib::ReadStream(const QUrl &url,
                                            const QString &filename,
                                            const quint64 size,
                                            const quint64 mtime,
                                            const QString &token_type,
                                            const QString &access_token,
                                            Song &song) const {

  qLog(Debug) << "Loading tags from stream" << url << filename;

  song.set_url(url);
  song.set_basefilename(QFileInfo(filename).baseName());
  song.set_filesize(static_cast<qint64>(size));
  song.set_ctime(static_cast<qint64>(mtime));
  song.set_mtime(static_cast<qint64>(mtime));

  ScopedPtr<StreamTagReader> stream = make_unique<StreamTagReader>(url, filename, size, token_type, access_token);
  stream->PreCache();

  if (stream->num_requests() > 2) {
    qLog(Warning) << "Total requests for file" << filename << stream->num_requests() << stream->cached_bytes();
  }

  SharedPtr<TagLib::FileRef> fileref(factory_->GetFileRef(&*stream));
  if (!fileref || fileref->isNull()) {
    qLog(Error) << "TagLib could not open stream" << filename << url;
    return TaggerResult(TaggerResult::ErrorCode::FileOpenError, stream->error_string());
  }

  const TaggerResult result = Read(fileref, song);
  if (result.error_code == TaggerResult::ErrorCode::Unsupported) {
    qLog(Error) << "Unknown audio filetype reading stream" << filename << url;
    return result;
  }

  if (stream->has_error()) {
    return TaggerResult(TaggerResult::ErrorCode::FileOpenError, stream->error_string());
  }

  qLog(Debug) << "Got tags for stream" << filename << url;

  return result;

}

#endif  // HAVE_STREAMTAGREADER

void TaggerTagLib::ParseID3v2Tags(TagLib::ID3v2::Tag *tag, QString &disc, QString &compilation, Song &song) const {

  if (!tag) return;

  TagLib::ID3v2::FrameListMap map = tag->frameListMap();

  if (tag->header()) {
    song.set_id3v2_version(static_cast<int>(tag->header()->majorVersion()));
  }

  // TagLib reads the comment from the first comments frame when none is without a description, which can be the gapless or normalization info of iTunes, or a custom field of another tagger.
  // The map can have an empty list for a frame ID when the frames were removed.
  if (map.contains("COMM") && !map["COMM"].isEmpty()) {
    const TagLib::ID3v2::FrameList &comments_frames = map["COMM"];
    const bool has_comment_without_description = std::any_of(comments_frames.begin(), comments_frames.end(), [](const TagLib::ID3v2::Frame *frame) {
      const TagLib::ID3v2::CommentsFrame *comments_frame = dynamic_cast<const TagLib::ID3v2::CommentsFrame*>(frame);
      return comments_frame && comments_frame->description().isEmpty();
    });
    // The comment is only cleared when it was read from the frame with a description, not when it was read from another tag, like ID3v1, which TagLib reads when that frame is empty.
    if (!has_comment_without_description && song.comment() == TagLibStringToQString(tag->comment())) {
      song.set_comment(QString());
    }
  }

  if (map.contains(kID3v2_Disc)) disc = TagLibStringToQString(map[kID3v2_Disc].front()->toString()).trimmed();
  if (map.contains(kID3v2_Composer)) song.set_composer(map[kID3v2_Composer].front()->toString());
  if (map.contains(kID3v2_ComposerSort)) song.set_composersort(map[kID3v2_ComposerSort].front()->toString());

  // content group
  if (map.contains(kID3v2_Grouping)) song.set_grouping(map[kID3v2_Grouping].front()->toString());

  // original artist/performer
  if (map.contains(kID3v2_Performer)) song.set_performer(map[kID3v2_Performer].front()->toString());

  // Skip TPE1 (which is the artist) here because we already fetched it

  // non-standard: Apple, Microsoft
  if (map.contains(kID3v2_AlbumArtist)) song.set_albumartist(map[kID3v2_AlbumArtist].front()->toString());

  if (map.contains(kID3v2_AlbumArtistSort)) song.set_albumartistsort(map[kID3v2_AlbumArtistSort].front()->toString());
  if (map.contains(kID3v2_AlbumSort)) song.set_albumsort(map[kID3v2_AlbumSort].front()->toString());
  if (map.contains(kID3v2_ArtistSort)) song.set_artistsort(map[kID3v2_ArtistSort].front()->toString());
  if (map.contains(kID3v2_TitleSort)) song.set_titlesort(map[kID3v2_TitleSort].front()->toString());

  if (map.contains(kID3v2_Compilation)) compilation = TagLibStringToQString(map[kID3v2_Compilation].front()->toString()).trimmed();

  if (map.contains(kID3v2_OriginalReleaseTime)) {
    song.set_originalyear(map[kID3v2_OriginalReleaseTime].front()->toString().substr(0, 4).toInt());
  }
  else if (map.contains(kID3v2_OriginalReleaseYear)) {
    song.set_originalyear(map[kID3v2_OriginalReleaseYear].front()->toString().substr(0, 4).toInt());
  }

  if (map.contains(kID3v2_UnsychronizedLyrics)) {
    SetLyricsFromTag(song, TagLibStringToQString(map[kID3v2_UnsychronizedLyrics].front()->toString()));
  }

  if (map.contains(kID3v2_SynchronizedLyrics)) {
    for (TagLib::ID3v2::Frame *frame : std::as_const(map[kID3v2_SynchronizedLyrics])) {
      const TagLib::ID3v2::SynchronizedLyricsFrame *frame_sylt = dynamic_cast<const TagLib::ID3v2::SynchronizedLyricsFrame*>(frame);
      if (IsSupportedSyncLyricsFrame(frame_sylt)) {
        SetSyncedLyricsFromTag(song, SynchedTextToLRC(frame_sylt->synchedText()));
        break;
      }
    }
  }

  if (map.contains(kID3v2_CoverArt) && song.url().isLocalFile()) {
    for (TagLib::ID3v2::Frame *frame : std::as_const(map[kID3v2_CoverArt])) {
      const TagLib::ID3v2::AttachedPictureFrame *picture = dynamic_cast<const TagLib::ID3v2::AttachedPictureFrame*>(frame);
      if (picture && IsCoverPicture(picture->type()) && !picture->picture().isEmpty()) {
        song.set_art_embedded(true);
        break;
      }
    }
  }

  if (map.contains(kID3v2_BPM)) song.set_bpm(TagLibStringToQString(map[kID3v2_BPM].front()->toString()).trimmed().toFloat());
  if (map.contains(kID3v2_Mood)) song.set_mood(map[kID3v2_Mood].front()->toString());
  if (map.contains(kID3v2_Initial_Key)) song.set_initial_key(map[kID3v2_Initial_Key].front()->toString());

  if (TagLib::ID3v2::UserTextIdentificationFrame *frame_fmps_playcount = TagLib::ID3v2::UserTextIdentificationFrame::find(tag, kID3v2_FMPS_Playcount)) {
    TagLib::StringList frame_field_list = frame_fmps_playcount->fieldList();
    if (frame_field_list.size() > 1) {
      const int playcount = TagLibStringToQString(frame_field_list[1]).toInt();
      if (song.playcount() <= 0 && playcount > 0) {
        song.set_playcount(static_cast<uint>(playcount));
      }
    }
  }

  if (TagLib::ID3v2::UserTextIdentificationFrame *frame_fmps_rating = TagLib::ID3v2::UserTextIdentificationFrame::find(tag, kID3v2_FMPS_Rating)) {
    TagLib::StringList frame_field_list = frame_fmps_rating->fieldList();
    if (frame_field_list.size() > 1) {
      const float rating = TagLibStringToQString(frame_field_list[1]).toFloat();
      if (song.rating() <= 0 && IsValidFMPSRating(rating)) {
        song.set_rating(rating);
      }
    }
  }

  if (map.contains(kID3v2_Popularimeter)) {
    const TagLib::ID3v2::PopularimeterFrame *frame = dynamic_cast<const TagLib::ID3v2::PopularimeterFrame*>(map[kID3v2_Popularimeter].front());
    if (frame) {
      if (song.playcount() <= 0 && frame->counter() > 0) {
        song.set_playcount(frame->counter());
      }
      if (song.rating() <= 0 && frame->rating() > 0) {
        song.set_rating(ConvertPOPMRating(frame->rating()));
      }
    }
  }

  if (map.contains(kID3v2_Unique_File_Identifier)) {
    for (uint i = 0; i < map[kID3v2_Unique_File_Identifier].size(); ++i) {
      if (TagLib::ID3v2::UniqueFileIdentifierFrame *frame = dynamic_cast<TagLib::ID3v2::UniqueFileIdentifierFrame*>(map[kID3v2_Unique_File_Identifier][i])) {
        const TagLib::PropertyMap property_map = frame->asProperties();
        if (property_map.contains(kID3v2_MusicBrainz_RecordingId)) {
          song.set_musicbrainz_recording_id(TagLibStringToQString(property_map[kID3v2_MusicBrainz_RecordingId].toString()));
        }
      }
    }
  }

  if (map.contains(kID3v2_UserDefinedTextInformationFrame)) {
    for (uint i = 0; i < map[kID3v2_UserDefinedTextInformationFrame].size(); ++i) {
      if (TagLib::ID3v2::UserTextIdentificationFrame *frame = dynamic_cast<TagLib::ID3v2::UserTextIdentificationFrame*>(map[kID3v2_UserDefinedTextInformationFrame][i])) {
        const TagLib::StringList frame_field_list = frame->fieldList();
        if (frame_field_list.size() < 2) continue;
        if (frame->description() == kID3v2_AcoustId) {
          song.set_acoustid_id(frame_field_list.back());
        }
        if (frame->description() == kID3v2_AcoustId_Fingerprint) {
          song.set_acoustid_fingerprint(frame_field_list.back());
        }
        if (frame->description() == kID3v2_MusicBrainz_RecordingId) {
          song.set_musicbrainz_recording_id(frame_field_list.back());
        }
        if (frame->description() == kID3v2_MusicBrainz_AlbumArtistId) {
          song.set_musicbrainz_album_artist_id(TagLibStringListToSlashSeparatedString(frame_field_list, 1));
        }
        if (frame->description() == kID3v2_MusicBrainz_ArtistId) {
          song.set_musicbrainz_artist_id(TagLibStringListToSlashSeparatedString(frame_field_list, 1));
        }
        if (frame->description() == kID3v2_MusicBrainz_OriginalArtistId) {
          song.set_musicbrainz_original_artist_id(TagLibStringListToSlashSeparatedString(frame_field_list, 1));
        }
        if (frame->description() == kID3v2_MusicBrainz_AlbumId) {
          song.set_musicbrainz_album_id(frame_field_list.back());
        }
        if (frame->description() == kID3v2_MusicBrainz_OriginalAlbumId) {
          song.set_musicbrainz_original_album_id(frame_field_list.back());
        }
        if (frame->description() == kID3v2_MusicBrainz_TrackId) {
          song.set_musicbrainz_track_id(frame_field_list.back());
        }
        if (frame->description() == kID3v2_MusicBrainz_DiscId) {
          song.set_musicbrainz_disc_id(frame_field_list.back());
        }
        if (frame->description() == kID3v2_MusicBrainz_ReleaseGroupId) {
          song.set_musicbrainz_release_group_id(frame_field_list.back());
        }
        if (frame->description() == kID3v2_MusicBrainz_WorkId) {
          song.set_musicbrainz_work_id(TagLibStringListToSlashSeparatedString(frame_field_list, 1));
        }
      }
    }
  }

}

void TaggerTagLib::ParseVorbisComments(const TagLib::Ogg::FieldListMap &map, QString &disc, QString &compilation, Song &song) const {

  if (map.contains(kVorbisComment_Composer)) song.set_composer(map[kVorbisComment_Composer].front());
  if (map.contains(kVorbisComment_ComposerSort)) song.set_composersort(map[kVorbisComment_ComposerSort].front());
  if (map.contains(kVorbisComment_Performer)) song.set_performer(map[kVorbisComment_Performer].front());
  if (map.contains(kVorbisComment_PerformerSort)) song.set_performersort(map[kVorbisComment_PerformerSort].front());
  if (map.contains(kVorbisComment_Grouping2)) song.set_grouping(map[kVorbisComment_Grouping2].front());
  if (map.contains(kVorbisComment_Grouping1)) song.set_grouping(map[kVorbisComment_Grouping1].front());

  if (map.contains(kVorbisComment_AlbumArtist1)) song.set_albumartist(map[kVorbisComment_AlbumArtist1].front());
  else if (map.contains(kVorbisComment_AlbumArtist2)) song.set_albumartist(map[kVorbisComment_AlbumArtist2].front());

  if (map.contains(kVorbisComment_AlbumArtistSort)) song.set_albumartistsort(map[kVorbisComment_AlbumArtistSort].front());
  if (map.contains(kVorbisComment_AlbumSort)) song.set_albumsort(map[kVorbisComment_AlbumSort].front());
  if (map.contains(kVorbisComment_ArtistSort)) song.set_artistsort(map[kVorbisComment_ArtistSort].front());
  if (map.contains(kVorbisComment_TitleSort)) song.set_titlesort(map[kVorbisComment_TitleSort].front());

  if (map.contains(kVorbisComment_OriginalYear1)) song.set_originalyear(TagLibStringToQString(map[kVorbisComment_OriginalYear1].front()).left(4).toInt());
  else if (map.contains(kVorbisComment_OriginalYear2)) song.set_originalyear(TagLibStringToQString(map[kVorbisComment_OriginalYear2].front()).toInt());

  if (map.contains(kVorbisComment_Disc)) disc = TagLibStringToQString(map[kVorbisComment_Disc].front()).trimmed();
  if (map.contains(kVorbisComment_Compilation)) compilation = TagLibStringToQString(map[kVorbisComment_Compilation].front()).trimmed();

  if (map.contains(kVorbisComment_FMPS_Playcount) && song.playcount() <= 0) {
    const int playcount = TagLibStringToQString(map[kVorbisComment_FMPS_Playcount].front()).trimmed().toInt();
    if (playcount > 0) {
      song.set_playcount(static_cast<uint>(playcount));
    }
  }
  if (map.contains(kVorbisComment_FMPS_Rating) && song.rating() <= 0) {
    const float rating = TagLibStringToQString(map[kVorbisComment_FMPS_Rating].front()).trimmed().toFloat();
    if (IsValidFMPSRating(rating)) {
      song.set_rating(rating);
    }
  }

  // LYRICS can contain either synchronized or plain lyrics, synchronized lyrics in it take precedence over SYNCEDLYRICS and UNSYNCEDLYRICS takes precedence over plain lyrics in it.
  // SYNCEDLYRICS which is not valid LRC is read as plain lyrics, with the lowest precedence, since it can't be saved back as synchronized lyrics.
  if (map.contains(kVorbisComment_SyncedLyrics)) {
    const QString synced_lyrics = TagLibStringToQString(map[kVorbisComment_SyncedLyrics].front());
    if (IsSyncedLyrics(synced_lyrics)) {
      SetSyncedLyricsFromTag(song, synced_lyrics);
    }
    else {
      SetLyricsFromTag(song, synced_lyrics);
    }
  }
  if (map.contains(kVorbisComment_Lyrics)) {
    const QString lyrics = TagLibStringToQString(map[kVorbisComment_Lyrics].front());
    if (IsSyncedLyrics(lyrics)) {
      SetSyncedLyricsFromTag(song, lyrics);
    }
    else {
      SetLyricsFromTag(song, lyrics);
    }
  }
  if (map.contains(kVorbisComment_UnsyncedLyrics)) SetLyricsFromTag(song, TagLibStringToQString(map[kVorbisComment_UnsyncedLyrics].front()));

  if (map.contains(kVorbisComment_BPM)) song.set_bpm(TagLibStringToQString(map[kVorbisComment_BPM].front()).toFloat());
  if (map.contains(kVorbisComment_Mood)) song.set_mood(map[kVorbisComment_Mood].front());
  if (map.contains(kVorbisComment_Initial_Key)) song.set_initial_key(map[kVorbisComment_Initial_Key].front());

  if (map.contains(kVorbisComment_AcoustId)) song.set_acoustid_id(map[kVorbisComment_AcoustId].front());
  if (map.contains(kVorbisComment_AcoustId_Fingerprint)) song.set_acoustid_fingerprint(map[kVorbisComment_AcoustId_Fingerprint].front());

  if (map.contains(kVorbisComment_MusicBrainz_AlbumArtistId)) song.set_musicbrainz_album_artist_id(map[kVorbisComment_MusicBrainz_AlbumArtistId].front());
  if (map.contains(kVorbisComment_MusicBrainz_ArtistId)) song.set_musicbrainz_artist_id(map[kVorbisComment_MusicBrainz_ArtistId].front());
  if (map.contains(kVorbisComment_MusicBrainz_OriginalArtistId)) song.set_musicbrainz_original_artist_id(map[kVorbisComment_MusicBrainz_OriginalArtistId].front());
  if (map.contains(kVorbisComment_MusicBrainz_AlbumId)) song.set_musicbrainz_album_id(map[kVorbisComment_MusicBrainz_AlbumId].front());
  if (map.contains(kVorbisComment_MusicBrainz_OriginalAlbumId)) song.set_musicbrainz_original_album_id(map[kVorbisComment_MusicBrainz_OriginalAlbumId].front());
  if (map.contains(kVorbisComment_MusicBrainz_TackId)) song.set_musicbrainz_recording_id(map[kVorbisComment_MusicBrainz_TackId].front());
  if (map.contains(kVorbisComment_MusicBrainz_ReleaseTrackId)) song.set_musicbrainz_track_id(map[kVorbisComment_MusicBrainz_ReleaseTrackId].front());
  if (map.contains(kVorbisComment_MusicBrainz_DiscId)) song.set_musicbrainz_disc_id(map[kVorbisComment_MusicBrainz_DiscId].front());
  if (map.contains(kVorbisComment_MusicBrainz_ReleaseGroupId)) song.set_musicbrainz_release_group_id(map[kVorbisComment_MusicBrainz_ReleaseGroupId].front());
  if (map.contains(kVorbisComment_MusicBrainz_WorkId)) song.set_musicbrainz_work_id(map[kVorbisComment_MusicBrainz_WorkId].front());

  if (map.contains(kVorbisComment_R128_Track_Gain)) song.set_ebur128_integrated_loudness_lufs(-23.0 - (TagLibStringToQString(map[kVorbisComment_R128_Track_Gain].front()).toDouble() / 256.0));

}

void TaggerTagLib::ParseAPETags(const TagLib::APE::ItemListMap &map, QString &disc, QString &compilation, Song &song) const {

  TagLib::APE::ItemListMap::ConstIterator it = map.find(kAPE_AlbumArtist);
  if (it != map.end()) {
    TagLib::StringList album_artists = it->second.values();
    if (!album_artists.isEmpty()) {
      song.set_albumartist(album_artists.front());
    }
  }

  if (map.find(kAPE_CoverArt) != map.end() && song.url().isLocalFile()) song.set_art_embedded(true);
  if (map.contains(kAPE_Compilation)) {
    compilation = TagLibStringToQString(TagLib::String::number(map[kAPE_Compilation].toString().toInt()));
  }

  if (map.contains(kAPE_Disc)) {
    disc = TagLibStringToQString(TagLib::String::number(map[kAPE_Disc].toString().toInt()));
  }

  if (map.contains(kAPE_Performer)) {
    song.set_performer(map[kAPE_Performer].values().toString(", "));
  }

  if (map.contains(kAPE_Composer)) {
    song.set_composer(map[kAPE_Composer].values().toString(", "));
  }

  if (map.contains(kAPE_Grouping)) {
    song.set_grouping(map[kAPE_Grouping].values().toString(" "));
  }

  if (map.contains(kAPE_Lyrics)) {
    SetLyricsFromTag(song, TagLibStringToQString(map[kAPE_Lyrics].toString()));
  }

  if (map.contains(kAPE_SyncedLyrics)) {
    SetSyncedLyricsFromTag(song, TagLibStringToQString(map[kAPE_SyncedLyrics].toString()));
  }

  if (map.contains(kAPE_FMPS_Playcount)) {
    const int playcount = TagLibStringToQString(map[kAPE_FMPS_Playcount].toString()).toInt();
    if (song.playcount() <= 0 && playcount > 0) {
      song.set_playcount(static_cast<uint>(playcount));
    }
  }

  if (map.contains(kAPE_FMPS_Rating)) {
    const float rating = TagLibStringToQString(map[kAPE_FMPS_Rating].toString()).toFloat();
    if (song.rating() <= 0 && IsValidFMPSRating(rating)) {
      song.set_rating(rating);
    }
  }

  if (map.contains(kAPE_BPM)) {
    song.set_bpm(TagLibStringToQString(map[kAPE_BPM].toString()).toFloat());
  }

  if (map.contains(kAPE_AcoustId)) song.set_acoustid_id(map[kAPE_AcoustId].toString());
  if (map.contains(kAPE_AcoustId_Fingerprint)) song.set_acoustid_fingerprint(map[kAPE_AcoustId_Fingerprint].toString());

  if (map.contains(kAPE_MusicBrainz_AlbumArtistId)) song.set_musicbrainz_album_artist_id(map[kAPE_MusicBrainz_AlbumArtistId].toString());
  if (map.contains(kAPE_MusicBrainz_ArtistId)) song.set_musicbrainz_artist_id(map[kAPE_MusicBrainz_ArtistId].toString());
  if (map.contains(kAPE_MusicBrainz_OriginalArtistId)) song.set_musicbrainz_original_artist_id(map[kAPE_MusicBrainz_OriginalArtistId].toString());
  if (map.contains(kAPE_MusicBrainz_AlbumId)) song.set_musicbrainz_album_id(map[kAPE_MusicBrainz_AlbumId].toString());
  if (map.contains(kAPE_MusicBrainz_OriginalAlbumId)) song.set_musicbrainz_original_album_id(map[kAPE_MusicBrainz_OriginalAlbumId].toString());
  if (map.contains(kAPE_MusicBrainz_TackId)) song.set_musicbrainz_recording_id(map[kAPE_MusicBrainz_TackId].toString());
  if (map.contains(kAPE_MusicBrainz_ReleaseTrackId)) song.set_musicbrainz_track_id(map[kAPE_MusicBrainz_ReleaseTrackId].toString());
  if (map.contains(kAPE_MusicBrainz_DiscId)) song.set_musicbrainz_disc_id(map[kAPE_MusicBrainz_DiscId].toString());
  if (map.contains(kAPE_MusicBrainz_ReleaseGroupId)) song.set_musicbrainz_release_group_id(map[kAPE_MusicBrainz_ReleaseGroupId].toString());
  if (map.contains(kAPE_MusicBrainz_WorkId)) song.set_musicbrainz_work_id(map[kAPE_MusicBrainz_WorkId].toString());

}

void TaggerTagLib::ParseMP4Tags(TagLib::MP4::Tag *tag, QString &disc, QString &compilation, Song &song) const {

  // Find album artists
  if (tag->item(kMP4_AlbumArtist).isValid()) {
    const TagLib::StringList album_artists = tag->item(kMP4_AlbumArtist).toStringList();
    if (!album_artists.isEmpty()) {
      song.set_albumartist(album_artists.front());
    }
  }

  // Find album cover art
  if (tag->item(kMP4_CoverArt).isValid() && song.url().isLocalFile()) {
    song.set_art_embedded(true);
  }

  if (tag->item(kMP4_Disc).isValid()) {
    disc = TagLibStringToQString(TagLib::String::number(tag->item(kMP4_Disc).toIntPair().first));
  }

  if (tag->item(kMP4_Composer).isValid()) {
    song.set_composer(tag->item(kMP4_Composer).toStringList().toString(", "));
  }
  if (tag->item(kMP4_Grouping).isValid()) {
    song.set_grouping(tag->item(kMP4_Grouping).toStringList().toString(" "));
  }
  if (tag->item(kMP4_Lyrics).isValid()) {
    SetLyricsFromTag(song, TagLibStringToQString(tag->item(kMP4_Lyrics).toStringList().toString(" ")));
  }

  if (tag->item(kMP4_OriginalYear).isValid()) {
    song.set_originalyear(TagLibStringToQString(tag->item(kMP4_OriginalYear).toStringList().toString('\n')).left(4).toInt());
  }

  // The compilation is handled with the compilation of the other tag types, so a song which is explicitly not a compilation is not made a compilation because of the artist.
  if (tag->item(kMP4_Compilation).isValid()) {
    compilation = tag->item(kMP4_Compilation).toBool() ? u"1"_s : u"0"_s;
  }

  {
    const TagLib::MP4::Item item = tag->item(kMP4_FMPS_Playcount);
    if (item.isValid()) {
      const int playcount = TagLibStringToQString(item.toStringList().toString('\n')).toInt();
      if (song.playcount() <= 0 && playcount > 0) {
        song.set_playcount(static_cast<uint>(playcount));
      }
    }
  }

  {
    const TagLib::MP4::Item item = tag->item(kMP4_FMPS_Rating);
    if (item.isValid()) {
      const float rating = TagLibStringToQString(item.toStringList().toString('\n')).toFloat();
      if (song.rating() <= 0 && IsValidFMPSRating(rating)) {
        song.set_rating(rating);
      }
    }
  }

  song.set_comment(tag->comment());

  // The BPM is an integer item, TagLib always reads it as an integer, so the string list is empty.
  if (tag->item(kMP4_BPM).isValid()) {
    const int bpm = tag->item(kMP4_BPM).toInt();
    if (bpm > 0) {
      song.set_bpm(static_cast<float>(bpm));
    }
  }

  if (tag->contains(kMP4_AcoustId)) {
    song.set_acoustid_id(tag->item(kMP4_AcoustId).toStringList().toString());
  }
  if (tag->contains(kMP4_AcoustId_Fingerprint)) {
    song.set_acoustid_fingerprint(tag->item(kMP4_AcoustId_Fingerprint).toStringList().toString());
  }

  if (tag->contains(kMP4_MusicBrainz_AlbumArtistId)) {
    song.set_musicbrainz_album_artist_id(TagLibStringListToSlashSeparatedString(tag->item(kMP4_MusicBrainz_AlbumArtistId).toStringList()));
  }
  if (tag->contains(kMP4_MusicBrainz_ArtistId)) {
    song.set_musicbrainz_artist_id(TagLibStringListToSlashSeparatedString(tag->item(kMP4_MusicBrainz_ArtistId).toStringList()));
  }
  if (tag->contains(kMP4_MusicBrainz_OriginalArtistId)) {
    song.set_musicbrainz_original_artist_id(TagLibStringListToSlashSeparatedString(tag->item(kMP4_MusicBrainz_OriginalArtistId).toStringList()));
  }
  if (tag->contains(kMP4_MusicBrainz_AlbumId)) {
    song.set_musicbrainz_album_id(tag->item(kMP4_MusicBrainz_AlbumId).toStringList().toString());
  }
  if (tag->contains(kMP4_MusicBrainz_OriginalAlbumId)) {
    song.set_musicbrainz_original_album_id(tag->item(kMP4_MusicBrainz_OriginalAlbumId).toStringList().toString());
  }
  if (tag->contains(kMP4_MusicBrainz_RecordingId)) {
    song.set_musicbrainz_recording_id(tag->item(kMP4_MusicBrainz_RecordingId).toStringList().toString());
  }
  if (tag->contains(kMP4_MusicBrainz_TrackId)) {
    song.set_musicbrainz_track_id(tag->item(kMP4_MusicBrainz_TrackId).toStringList().toString());
  }
  if (tag->contains(kMP4_MusicBrainz_DiscId)) {
    song.set_musicbrainz_disc_id(tag->item(kMP4_MusicBrainz_DiscId).toStringList().toString());
  }
  if (tag->contains(kMP4_MusicBrainz_ReleaseGroupId)) {
    song.set_musicbrainz_release_group_id(tag->item(kMP4_MusicBrainz_ReleaseGroupId).toStringList().toString());
  }
  if (tag->contains(kMP4_MusicBrainz_WorkId)) {
    song.set_musicbrainz_work_id(TagLibStringListToSlashSeparatedString(tag->item(kMP4_MusicBrainz_WorkId).toStringList()));
  }

}

void TaggerTagLib::ParseASFTags(TagLib::ASF::Tag *tag, QString &disc, QString &compilation, Song &song) const {

  Q_UNUSED(compilation);

  const TagLib::ASF::AttributeListMap &attributes_map = tag->attributeListMap();
  if (attributes_map.isEmpty()) return;

  if (const std::optional<TagLib::String> value = ASFAttribute(attributes_map, kASF_AlbumArtist)) song.set_albumartist(*value);
  if (const std::optional<TagLib::String> value = ASFAttribute(attributes_map, kASF_Composer)) song.set_composer(*value);
  if (const std::optional<TagLib::String> lyrics = ASFAttribute(attributes_map, kASF_Lyrics); lyrics && !lyrics->isEmpty()) {
    SetLyricsFromTag(song, TagLibStringToQString(*lyrics));
  }
  if (const std::optional<TagLib::String> value = ASFAttribute(attributes_map, kASF_AcoustId)) song.set_acoustid_id(*value);
  if (const std::optional<TagLib::String> value = ASFAttribute(attributes_map, kASF_AcoustId_Fingerprint)) song.set_acoustid_fingerprint(*value);
  if (const std::optional<TagLib::String> value = ASFAttribute(attributes_map, kASF_MusicBrainz_AlbumArtistId)) song.set_musicbrainz_album_artist_id(*value);
  if (const std::optional<TagLib::String> value = ASFAttribute(attributes_map, kASF_MusicBrainz_ArtistId)) song.set_musicbrainz_artist_id(*value);
  if (const std::optional<TagLib::String> value = ASFAttribute(attributes_map, kASF_MusicBrainz_OriginalArtistId)) song.set_musicbrainz_original_artist_id(*value);
  if (const std::optional<TagLib::String> value = ASFAttribute(attributes_map, kASF_MusicBrainz_AlbumId)) song.set_musicbrainz_album_id(*value);
  if (const std::optional<TagLib::String> value = ASFAttribute(attributes_map, kASF_MusicBrainz_OriginalAlbumId)) song.set_musicbrainz_original_album_id(*value);
  if (const std::optional<TagLib::String> value = ASFAttribute(attributes_map, kASF_MusicBrainz_RecordingId)) song.set_musicbrainz_recording_id(*value);
  if (const std::optional<TagLib::String> value = ASFAttribute(attributes_map, kASF_MusicBrainz_TrackId)) song.set_musicbrainz_track_id(*value);
  if (const std::optional<TagLib::String> value = ASFAttribute(attributes_map, kASF_MusicBrainz_DiscId)) song.set_musicbrainz_disc_id(*value);
  if (const std::optional<TagLib::String> value = ASFAttribute(attributes_map, kASF_MusicBrainz_ReleaseGroupId)) song.set_musicbrainz_release_group_id(*value);
  if (const std::optional<TagLib::String> value = ASFAttribute(attributes_map, kASF_MusicBrainz_WorkId)) song.set_musicbrainz_work_id(*value);

  // The disc can include the number of discs, like "1/2", which is handled with the disc of the other tag types, so only set the text here.
  if (attributes_map.contains(kASF_Disc)) {
    disc = ASFDiscText(attributes_map);
  }

  if (const std::optional<int> originalyear = ASFOriginalYear(attributes_map)) {
    song.set_originalyear(*originalyear);
  }

  if (attributes_map.contains(kASF_FMPS_Playcount)) {
    const TagLib::ASF::AttributeList &attributes = attributes_map[kASF_FMPS_Playcount];
    if (!attributes.isEmpty()) {
      // Older versions added a new value on every save instead of replacing it, and TagLib does not keep the order of the values, so use the highest play count, which is the most recent.
      int playcount = 0;
      for (const TagLib::ASF::Attribute &attribute : attributes) {
        playcount = std::max(playcount, TagLibStringToQString(attribute.toString()).toInt());
      }
      if (song.playcount() <= 0 && playcount > 0) {
        song.set_playcount(static_cast<uint>(playcount));
      }
    }
  }

  if (attributes_map.contains(kASF_FMPS_Rating)) {
    const TagLib::ASF::AttributeList &attributes = attributes_map[kASF_FMPS_Rating];
    if (!attributes.isEmpty()) {
      // Older versions added a new value on every save instead of replacing it, and TagLib does not keep the order of the values, so which one is the most recent is not known.
      // Saving the rating again replaces all of them.
      float rating = TagLibStringToQString(attributes.front().toString()).toFloat();
      if (song.rating() <= 0 && IsValidFMPSRating(rating)) {
        song.set_rating(rating);
      }
    }
  }

}

TaggerResult TaggerTagLib::WriteFile(const QString &filename, const Song &song, const SaveTagsOptions save_tags_options, const SaveTagCoverData &save_tag_cover_data, const TagID3v2Version tag_id3v2_version) const {

  if (filename.isEmpty()) {
    return TaggerResult::ErrorCode::FilenameMissing;
  }

  if (!QFile::exists(filename)) {
    qLog(Error) << "File" << filename << "does not exist";
    return TaggerResult::ErrorCode::FileDoesNotExist;
  }

  const bool save_tags = save_tags_options.testFlag(SaveTagsOption::Tags);
  const bool save_playcount = save_tags_options.testFlag(SaveTagsOption::Playcount);
  const bool save_rating = save_tags_options.testFlag(SaveTagsOption::Rating);
  const bool save_cover = save_tags_options.testFlag(SaveTagsOption::Cover);

  QStringList save_tags_options_list;
  if (save_tags) {
    save_tags_options_list << u"tags"_s;
  }
  if (save_playcount) {
    save_tags_options_list << u"playcount"_s;
  }
  if (save_rating) {
    save_tags_options_list << u"rating"_s;
  }
  if (save_cover) {
    save_tags_options_list << u"embedded cover"_s;
  }

  qLog(Debug) << "Saving" << save_tags_options_list.join(", "_L1) << "to" << filename;

  // When only the play count and the rating are saved, like when they are saved to all the files in the collection, the file is only written when they are different, so the files are not changed when they already have them.
  // The file is read, not opened for writing, so files on GVFS mounts are not copied.
  if ((save_playcount || save_rating) && !save_tags && !save_cover) {
    Song file_song;
    if (ReadFile(filename, file_song).success() && (!save_playcount || file_song.playcount() == song.playcount()) && (!save_rating || IsSameRating(file_song.rating(), song.rating()))) {
      qLog(Debug) << "The file" << filename << "already has the play count and rating";
      return TaggerResult::ErrorCode::Success;
    }
  }

  AlbumCoverTagData cover;
  if (save_cover) {
    const TaggerResult cover_result = LoadAlbumCoverTagData(filename, save_tag_cover_data, cover);
    if (!cover_result.success()) {
      return cover_result;
    }
  }

  FileWriteGuard write_guard(filename);
  if (!write_guard.Init()) {
    return TaggerResult::ErrorCode::FileOpenError;
  }

  ScopedPtr<TagLib::IOStream> stream(factory_->GetReadWriteStream(write_guard.working_filename()));
  ScopedPtr<TagLib::FileRef> fileref(factory_->GetFileRef(&*stream));
  if (!fileref || fileref->isNull()) {
    qLog(Error) << "TagLib could not open file" << write_guard.working_filename();
    return TaggerResult::ErrorCode::FileOpenError;
  }

  // The track number with the total, which Tag::setTrack() removes, the total is written again with the track number for the tags which have it.
  QString previous_track;
  if (save_tags) {
    // FileRef::tag() can return nullptr for files that open but have no tag container.
    if (TagLib::Tag *tag = fileref->tag()) {
      // The properties of the file, not of the tag, which with TagLib 1 is not format aware for the tag of FileRef and only has the track number without the total.
      const TagLib::PropertyMap properties = fileref->file()->properties();
      if (properties.contains("TRACKNUMBER") && !properties["TRACKNUMBER"].isEmpty()) {
        previous_track = TagLibStringToQString(properties["TRACKNUMBER"].front());
      }
      tag->setTitle(song.title().isEmpty() ? TagLib::String() : QStringToTagLibString(song.title()));
      tag->setArtist(song.artist().isEmpty() ? TagLib::String() : QStringToTagLibString(song.artist()));
      tag->setAlbum(song.album().isEmpty() ? TagLib::String() : QStringToTagLibString(song.album()));
      tag->setGenre(song.genre().isEmpty() ? TagLib::String() : QStringToTagLibString(song.genre()));
      // The comments frames with a description, like the gapless and normalization info of iTunes, and custom fields of other taggers, are taken out while the comment is set, so only the comment is changed or removed.
      TagLib::ID3v2::Tag *id3v2_tag = ExistingID3v2Tag(fileref->file());
      const TagLib::ID3v2::FrameList other_comments_frames = id3v2_tag ? TakeOtherCommentsFrames(id3v2_tag) : TagLib::ID3v2::FrameList();
      tag->setComment(song.comment().isEmpty() ? TagLib::String() : QStringToTagLibString(song.comment()));
      if (id3v2_tag) {
        RestoreCommentsFrames(id3v2_tag, other_comments_frames);
      }
      // Only the year of the date is read, so it's only written when the year changed, otherwise the date would be replaced by the year.
      const uint year = song.year() <= 0 ? 0 : static_cast<uint>(song.year());
      if (year != tag->year()) {
        tag->setYear(year);
      }
      tag->setTrack(song.track() <= 0 ? 0 : static_cast<uint>(song.track()));
    }
  }

  bool is_flac = false;
  if (TagLib::FLAC::File *file_flac = dynamic_cast<TagLib::FLAC::File*>(fileref->file())) {
    is_flac = true;
    TagLib::Ogg::XiphComment *vorbis_comment = file_flac->xiphComment(true);
    if (vorbis_comment) {
      if (save_tags && !SetVorbisComments(vorbis_comment, song, previous_track)) {
        return TaggerResult(TaggerResult::ErrorCode::CustomError, QObject::tr("Synchronized lyrics are not valid LRC"));
      }
      if (save_playcount) {
        SetPlaycount(vorbis_comment, song.playcount());
      }
      if (save_rating) {
        SetRating(vorbis_comment, song.rating());
      }
      if (save_cover) {
        SetEmbeddedCover(file_flac, vorbis_comment, cover.data, cover.mimetype);
      }
    }
  }

  else if (TagLib::WavPack::File *file_wavpack = dynamic_cast<TagLib::WavPack::File*>(fileref->file())) {
    TagLib::APE::Tag *tag = file_wavpack->APETag(true);
    if (tag) {
      if (save_tags) {
        SetAPETag(tag, song, previous_track);
      }
      if (save_playcount) {
        SetPlaycount(tag, song.playcount());
      }
      if (save_rating) {
        SetRating(tag, song.rating());
      }
    }
  }

  else if (TagLib::APE::File *file_ape = dynamic_cast<TagLib::APE::File*>(fileref->file())) {
    TagLib::APE::Tag *tag = file_ape->APETag(true);
    if (tag) {
      if (save_tags) {
        SetAPETag(tag, song, previous_track);
      }
      if (save_playcount) {
        SetPlaycount(tag, song.playcount());
      }
      if (save_rating) {
        SetRating(tag, song.rating());
      }
    }
  }

  else if (TagLib::MPC::File *file_mpc = dynamic_cast<TagLib::MPC::File*>(fileref->file())) {
    TagLib::APE::Tag *tag = file_mpc->APETag(true);
    if (tag) {
      if (save_tags) {
        SetAPETag(tag, song, previous_track);
      }
      if (save_playcount) {
        SetPlaycount(tag, song.playcount());
      }
      if (save_rating) {
        SetRating(tag, song.rating());
      }
    }
  }

  else if (TagLib::MPEG::File *file_mpeg = dynamic_cast<TagLib::MPEG::File*>(fileref->file())) {
    TagLib::ID3v2::Tag *tag = file_mpeg->ID3v2Tag(true);
    if (tag) {
      if (save_tags && !SetID3v2Tag(tag, song, previous_track)) {
        return TaggerResult(TaggerResult::ErrorCode::CustomError, QObject::tr("Synchronized lyrics are not valid LRC"));
      }
      if (save_playcount) {
        SetPlaycount(tag, song.playcount());
      }
      if (save_rating) {
        SetRating(tag, song.rating());
      }
      if (save_cover) {
        SetEmbeddedCover(tag, cover.data, cover.mimetype);
      }
    }
  }

  else if (TagLib::MP4::File *file_mp4 = dynamic_cast<TagLib::MP4::File*>(fileref->file())) {
    TagLib::MP4::Tag *tag = file_mp4->tag();
    if (tag) {
      if (save_tags) {
        if (song.track() > 0) {
          tag->setItem(kMP4_Track, TagLib::MP4::Item(song.track(), NumberTotal(previous_track).toInt()));
        }
        // Items without a value are removed, an empty item is written as an empty atom, which other players read as an empty value, and a disc of 0.
        if (song.disc() > 0) {
          tag->setItem(kMP4_Disc, TagLib::MP4::Item(song.disc(), tag->item(kMP4_Disc).isValid() ? tag->item(kMP4_Disc).toIntPair().second : 0));
        }
        else {
          tag->removeItem(kMP4_Disc);
        }
        SetMP4TextItem(tag, kMP4_Composer, song.composer());
        SetMP4TextItem(tag, kMP4_Grouping, song.grouping());
        // Lyrics stored elsewhere are not written to the tags.
        if (WriteLyricsToTags(song.lyrics_storage_type())) {
          SetLyrics(tag, song.lyrics());
        }
        SetMP4TextItem(tag, kMP4_AlbumArtist, song.albumartist());
        tag->setItem(kMP4_Compilation, TagLib::MP4::Item(song.compilation()));
        if (!song.musicbrainz_recording_id().isEmpty()) {
          tag->setItem(kMP4_MusicBrainz_RecordingId, TagLib::StringList(QStringToTagLibString(song.musicbrainz_recording_id())));
        }
      }
      if (save_playcount) {
        SetPlaycount(tag, song.playcount());
      }
      if (save_rating) {
        SetRating(tag, song.rating());
      }
      if (save_cover) {
        SetEmbeddedCover(file_mp4, tag, cover.data, cover.mimetype);
      }
    }
  }

  else if (TagLib::RIFF::WAV::File *file_wav = dynamic_cast<TagLib::RIFF::WAV::File*>(fileref->file())) {
    TagLib::ID3v2::Tag *tag = file_wav->ID3v2Tag();
    if (tag) {
      if (save_tags && !SetID3v2Tag(tag, song, previous_track)) {
        return TaggerResult(TaggerResult::ErrorCode::CustomError, QObject::tr("Synchronized lyrics are not valid LRC"));
      }
      if (save_playcount) {
        SetPlaycount(tag, song.playcount());
      }
      if (save_rating) {
        SetRating(tag, song.rating());
      }
      if (save_cover) {
        SetEmbeddedCover(tag, cover.data, cover.mimetype);
      }
    }
  }

  else if (TagLib::RIFF::AIFF::File *file_aiff = dynamic_cast<TagLib::RIFF::AIFF::File*>(fileref->file())) {
    TagLib::ID3v2::Tag *tag = file_aiff->tag();
    if (tag) {
      if (save_tags && !SetID3v2Tag(tag, song, previous_track)) {
        return TaggerResult(TaggerResult::ErrorCode::CustomError, QObject::tr("Synchronized lyrics are not valid LRC"));
      }
      if (save_playcount) {
        SetPlaycount(tag, song.playcount());
      }
      if (save_rating) {
        SetRating(tag, song.rating());
      }
      if (save_cover) {
        SetEmbeddedCover(tag, cover.data, cover.mimetype);
      }
    }
  }

  else if (TagLib::ID3v2::Tag *file_id3v2_tag = ID3v2FileTag(fileref->file(), true)) {
    if (save_tags && !SetID3v2Tag(file_id3v2_tag, song, previous_track)) {
      return TaggerResult(TaggerResult::ErrorCode::CustomError, QObject::tr("Synchronized lyrics are not valid LRC"));
    }
    if (save_playcount) {
      SetPlaycount(file_id3v2_tag, song.playcount());
    }
    if (save_rating) {
      SetRating(file_id3v2_tag, song.rating());
    }
    if (save_cover) {
      SetEmbeddedCover(file_id3v2_tag, cover.data, cover.mimetype);
    }
  }

  else if (TagLib::ASF::File *file_asf = dynamic_cast<TagLib::ASF::File*>(fileref->file())) {
    TagLib::ASF::Tag *tag = file_asf->tag();
    if (tag) {
      if (save_tags) {
        SetASFTag(tag, song);
      }
      if (save_playcount) {
        SetPlaycount(tag, song.playcount());
      }
      if (save_rating) {
        SetRating(tag, song.rating());
      }
    }
  }

  // Handle all the files which have VorbisComments (Ogg, OPUS, ...) in the same way;
  // apart, so we keep specific behavior for some formats by adding another "else if" block above.
  if (!is_flac) {
    if (TagLib::Ogg::XiphComment *vorbis_comment = dynamic_cast<TagLib::Ogg::XiphComment*>(fileref->file()->tag())) {
      if (vorbis_comment) {
        if (save_tags && !SetVorbisComments(vorbis_comment, song, previous_track)) {
          return TaggerResult(TaggerResult::ErrorCode::CustomError, QObject::tr("Synchronized lyrics are not valid LRC"));
        }
        if (save_playcount) {
          SetPlaycount(vorbis_comment, song.playcount());
        }
        if (save_rating) {
          SetRating(vorbis_comment, song.rating());
        }
        if (save_cover) {
          SetEmbeddedCover(vorbis_comment, cover.data, cover.mimetype);
        }
      }
    }
  }

  const bool saved = SaveFile(&*fileref, tag_id3v2_version);

  // Tear down the TagLib stream first so all writes are flushed and the temporary file is closed before it is copied back.
  fileref.reset();
  const bool success = CloseWriteStream(&*stream) && saved;
  stream.reset();
  if (success && !write_guard.Commit()) {
    qLog(Error) << "Failed to write edited file back to" << filename;
    return TaggerResult::ErrorCode::FileSaveError;
  }

  return success ? TaggerResult(TaggerResult::ErrorCode::Success) : TaggerResult(TaggerResult::ErrorCode::FileSaveError);

}

bool TaggerTagLib::SetID3v2Tag(TagLib::ID3v2::Tag *tag, const Song &song, const QString &previous_track) const {

  SetTextFrame(kID3v2_Track, NumberWithTotal(song.track(), previous_track), tag);
  const TagLib::ID3v2::FrameList disc_frames = tag->frameList(kID3v2_Disc);
  SetTextFrame(kID3v2_Disc, NumberWithTotal(song.disc(), disc_frames.isEmpty() ? QString() : TagLibStringToQString(disc_frames.front()->toString())), tag);
  SetTextFrame(kID3v2_Composer, song.composer().isEmpty() ? QString() : song.composer(), tag);
  SetTextFrame(kID3v2_ComposerSort, song.composersort().isEmpty() ? QString() : song.composersort(), tag);
  SetTextFrame(kID3v2_Grouping, song.grouping().isEmpty() ? QString() : song.grouping(), tag);
  SetTextFrame(kID3v2_Performer, song.performer().isEmpty() ? QString() : song.performer(), tag);
  // Skip TPE1 (which is the artist) here because we already set it
  SetTextFrame(kID3v2_AlbumArtist, song.albumartist().isEmpty() ? QString() : song.albumartist(), tag);
  SetTextFrame(kID3v2_AlbumArtistSort, song.albumartistsort().isEmpty() ? QString() : song.albumartistsort(), tag);
  SetTextFrame(kID3v2_AlbumSort, song.albumsort().isEmpty() ? QString() : song.albumsort(), tag);
  SetTextFrame(kID3v2_ArtistSort, song.artistsort().isEmpty() ? QString() : song.artistsort(), tag);
  SetTextFrame(kID3v2_TitleSort, song.titlesort().isEmpty() ? QString() : song.titlesort(), tag);
  SetTextFrame(kID3v2_Compilation, CompilationValue(song, !tag->frameList(kID3v2_Compilation).isEmpty()), tag);
  // Lyrics stored elsewhere, in the database only or in an LRC file next to the media file, are not written to the tags.
  if (WriteLyricsToTags(song.lyrics_storage_type())) {
    SetUnsyncLyricsFrame(song.lyrics().isEmpty() ? QString() : song.lyrics(), tag);
  }
  if (WriteLyricsToTags(song.synced_lyrics_storage_type()) && !SetSyncLyricsFrame(song.synced_lyrics(), tag)) {
    return false;
  }
  if (!song.musicbrainz_recording_id().isEmpty()) {
    SetUserTextFrame(QLatin1String(kID3v2_MusicBrainz_RecordingId), song.musicbrainz_recording_id(), tag);
    SetMusicBrainzRecordingIdUFIDFrame(song.musicbrainz_recording_id(), tag);
  }

  return true;

}

void TaggerTagLib::SetTextFrame(const char *id, const QString &value, TagLib::ID3v2::Tag *tag) const {

  const TagLib::ByteVector id_vector(id);

  if (value.isEmpty()) {
    tag->removeFrames(id_vector);
    return;
  }

  // The text of the first frame is replaced, and the other frames are kept as they are.
  // The frames are not rendered and parsed again, since the frames of an ID3v2.3 tag are rendered with the ID3v2.3 frame size, which is parsed as an ID3v2.4 frame size, so the text of longer frames was truncated.
  const TagLib::ID3v2::FrameList frames = tag->frameList(id_vector);
  if (!frames.isEmpty()) {
    if (TagLib::ID3v2::TextIdentificationFrame *frame = dynamic_cast<TagLib::ID3v2::TextIdentificationFrame*>(frames.front())) {
      frame->setText(QStringToTagLibString(value));
      return;
    }
    // A frame which could not be parsed as a text frame is replaced.
    tag->removeFrame(frames.front());
  }

  TagLib::ID3v2::TextIdentificationFrame *frame = new TagLib::ID3v2::TextIdentificationFrame(id_vector, TagLib::String::UTF8);
  frame->setText(QStringToTagLibString(value));
  // The tag takes ownership of the frame.
  tag->addFrame(frame);

}

void TaggerTagLib::SetUserTextFrame(const QString &description, const QString &value, TagLib::ID3v2::Tag *tag) const {

  const TagLib::String t_description = QStringToTagLibString(description);
  RemoveUserTextFrames(tag, t_description);

  // Create and add a new frame
  TagLib::ID3v2::UserTextIdentificationFrame *frame = new TagLib::ID3v2::UserTextIdentificationFrame(TagLib::String::UTF8);
  frame->setDescription(t_description);
  frame->setText(QStringToTagLibString(value));
  tag->addFrame(frame);

}

void TaggerTagLib::SetUnsyncLyricsFrame(const QString &value, TagLib::ID3v2::Tag *tag) const {

  const TagLib::ByteVector id_vector(kID3v2_UnsychronizedLyrics);

  if (value.isEmpty()) {
    tag->removeFrames(id_vector);
    return;
  }

  // The lyrics of the first frame are replaced, and the other frames are kept as they are, see SetTextFrame().
  const TagLib::ID3v2::FrameList frames = tag->frameList(id_vector);
  if (!frames.isEmpty()) {
    if (TagLib::ID3v2::UnsynchronizedLyricsFrame *frame = dynamic_cast<TagLib::ID3v2::UnsynchronizedLyricsFrame*>(frames.front())) {
      frame->setText(QStringToTagLibString(value));
      return;
    }
    // A frame which could not be parsed as a lyrics frame is replaced.
    tag->removeFrame(frames.front());
  }

  TagLib::ID3v2::UnsynchronizedLyricsFrame *frame = new TagLib::ID3v2::UnsynchronizedLyricsFrame(TagLib::String::UTF8);
  frame->setDescription("Strawberry editor");
  frame->setText(QStringToTagLibString(value));
  // The tag takes ownership of the frame.
  tag->addFrame(frame);

}

bool TaggerTagLib::SetSyncLyricsFrame(const QString &value, TagLib::ID3v2::Tag *tag) const {

  // Parse before touching the tag, so invalid LRC fails the write and leaves the existing frame alone.
  const std::optional<TagLib::ID3v2::SynchronizedLyricsFrame::SynchedTextList> synched_text = LRCToSynchedText(value);
  if (!synched_text.has_value()) {
    qLog(Error) << "Synchronized lyrics are not valid LRC, not saving tags";
    return false;
  }

  // Leave frames with MPEG frame timestamps or content types other than lyrics and unspecified ("Other") alone, since we are not able to represent them as LRC.
  QList<TagLib::ID3v2::SynchronizedLyricsFrame*> supported_frames;
  const TagLib::ID3v2::FrameList frames = tag->frameList(kID3v2_SynchronizedLyrics);
  for (TagLib::ID3v2::Frame *f : frames) {
    TagLib::ID3v2::SynchronizedLyricsFrame *frame_sylt = dynamic_cast<TagLib::ID3v2::SynchronizedLyricsFrame*>(f);
    if (IsSupportedSyncLyricsFrame(frame_sylt)) {
      supported_frames << frame_sylt;
    }
  }

  // An empty list is only returned for empty input, which means the lyrics were explicitly cleared.
  // Remove all supported frames, otherwise the next one would be read back as the synchronized lyrics.
  if (synched_text->isEmpty()) {
    for (TagLib::ID3v2::SynchronizedLyricsFrame *frame_sylt : std::as_const(supported_frames)) {
      tag->removeFrame(frame_sylt);
    }
    return true;
  }

  // Only update the first supported frame, which is the one read back, and leave frames for other languages or descriptions alone.
  TagLib::ID3v2::SynchronizedLyricsFrame *frame = supported_frames.isEmpty() ? nullptr : supported_frames.first();

  if (!frame) {
    frame = new TagLib::ID3v2::SynchronizedLyricsFrame(TagLib::String::UTF8);
    frame->setDescription("Strawberry editor");
    frame->setType(TagLib::ID3v2::SynchronizedLyricsFrame::Lyrics);
    frame->setTimestampFormat(TagLib::ID3v2::SynchronizedLyricsFrame::AbsoluteMilliseconds);
    // Add frame takes ownership and clears the memory
    tag->addFrame(frame);
  }

  frame->setSynchedText(*synched_text);

  return true;

}

bool TaggerTagLib::WriteLyricsToTags(const Song::StorageType storage_type) {

  // Lyrics stored in the database only or in an LRC file are left alone.
  // Lyrics not stored anywhere are written too, so the tags have no lyrics either, the same as when the song was read.
  return storage_type == Song::StorageType::Tag || storage_type == Song::StorageType::None;

}

void TaggerTagLib::SetLyricsFromTag(Song &song, const QString &lyrics) {

  // When reading into an existing song, for example when reloading a playlist item, lyrics stored in the database take precedence over lyrics left in the tags.
  if (song.lyrics_storage_type() == Song::StorageType::Database) return;

  song.set_lyrics(lyrics);
  if (!lyrics.isEmpty()) {
    song.set_lyrics_storage_type(Song::StorageType::Tag);
  }

}

void TaggerTagLib::SetSyncedLyricsFromTag(Song &song, const QString &synced_lyrics) {

  // When reading into an existing song, synchronized lyrics stored in the database or an LRC file take precedence over synchronized lyrics left in the tags.
  if (song.synced_lyrics_storage_type() == Song::StorageType::Database || song.synced_lyrics_storage_type() == Song::StorageType::File) return;

  song.set_synced_lyrics(synced_lyrics);
  if (!synced_lyrics.isEmpty()) {
    song.set_synced_lyrics_storage_type(Song::StorageType::Tag);
  }

}

bool TaggerTagLib::IsSyncedLyrics(const QString &lyrics) {

  const std::optional<Utilities::LRCLines> lrc_lines = Utilities::ParseLRC(lyrics);
  return lrc_lines.has_value() && !lrc_lines->isEmpty();

}

bool TaggerTagLib::HasPlainLyrics(const TagLib::Ogg::XiphComment *vorbis_comment, const char *field) {

  const TagLib::Ogg::FieldListMap &map = vorbis_comment->fieldListMap();
  const TagLib::Ogg::FieldListMap::ConstIterator it = map.find(field);
  return it != map.end() && !it->second.isEmpty() && !IsSyncedLyrics(TagLibStringToQString(it->second.front()));

}

bool TaggerTagLib::IsSupportedSyncLyricsFrame(const TagLib::ID3v2::SynchronizedLyricsFrame *frame) {

  return frame && frame->timestampFormat() == TagLib::ID3v2::SynchronizedLyricsFrame::AbsoluteMilliseconds && (frame->type() == TagLib::ID3v2::SynchronizedLyricsFrame::Lyrics || frame->type() == TagLib::ID3v2::SynchronizedLyricsFrame::Other);

}

QString TaggerTagLib::SynchedTextToLRC(const TagLib::ID3v2::SynchronizedLyricsFrame::SynchedTextList &synched_text) {

  static const QRegularExpression regex_line_break(u"\\r\\n|\\r|\\n"_s);

  QStringList lines;
  lines.reserve(static_cast<qsizetype>(synched_text.size()));
  for (const TagLib::ID3v2::SynchronizedLyricsFrame::SynchedText &line : synched_text) {
    QString text = TagLibStringToQString(line.text);
    // Some taggers prefix each line with a line break, strip those since LRC is line based.
    while (text.startsWith(u'\n') || text.startsWith(u'\r')) text.remove(0, 1);
    while (text.endsWith(u'\n') || text.endsWith(u'\r')) text.chop(1);
    const uint minutes = line.time / 60000U;
    const uint seconds = (line.time / 1000U) % 60U;
    const uint milliseconds = line.time % 1000U;
    // Use the common hundredths format unless that would lose precision.
    const QString fraction = milliseconds % 10U == 0 ? u"%1"_s.arg(milliseconds / 10U, 2, 10, QLatin1Char('0')) : u"%1"_s.arg(milliseconds, 3, 10, QLatin1Char('0'));
    const QString timestamp = u"[%1:%2.%3]"_s.arg(minutes, 2, 10, QLatin1Char('0')).arg(seconds, 2, 10, QLatin1Char('0')).arg(fraction);
    // Line breaks inside an entry would produce LRC lines without a timestamp, so give each of them the timestamp of the entry.
    const QStringList text_lines = text.split(regex_line_break);
    for (const QString &text_line : text_lines) {
      lines << timestamp + text_line;
    }
  }

  return lines.join(u'\n');

}

std::optional<TagLib::ID3v2::SynchronizedLyricsFrame::SynchedTextList> TaggerTagLib::LRCToSynchedText(const QString &lrc) {

  const std::optional<Utilities::LRCLines> lrc_lines = Utilities::ParseLRC(lrc);
  if (!lrc_lines.has_value()) {
    return std::nullopt;
  }

  TagLib::ID3v2::SynchronizedLyricsFrame::SynchedTextList synched_text;
  for (const Utilities::LRCLine &lrc_line : *lrc_lines) {
    synched_text.append(TagLib::ID3v2::SynchronizedLyricsFrame::SynchedText(lrc_line.time, QStringToTagLibString(lrc_line.text)));
  }

  return synched_text;

}

bool TaggerTagLib::SetVorbisComments(TagLib::Ogg::XiphComment *vorbis_comment, const Song &song, const QString &previous_track) const {

  const TagLib::Ogg::FieldListMap fields = vorbis_comment->fieldListMap();
  const QString previous_disc = fields.contains(kVorbisComment_Disc) && !fields[kVorbisComment_Disc].isEmpty() ? TagLibStringToQString(fields[kVorbisComment_Disc].front()) : QString();

  vorbis_comment->addField(kVorbisComment_Composer, QStringToTagLibString(song.composer()), true);
  vorbis_comment->addField(kVorbisComment_ComposerSort, QStringToTagLibString(song.composersort()), true);
  vorbis_comment->addField(kVorbisComment_Performer, QStringToTagLibString(song.performer()), true);
  vorbis_comment->addField(kVorbisComment_PerformerSort, QStringToTagLibString(song.performersort()), true);
  vorbis_comment->addField(kVorbisComment_Grouping1, QStringToTagLibString(song.grouping()), true);
  vorbis_comment->removeFields(kVorbisComment_Grouping2);
  vorbis_comment->addField(kVorbisComment_Track, QStringToTagLibString(NumberWithTotal(song.track(), previous_track)), true);
  vorbis_comment->addField(kVorbisComment_Disc, QStringToTagLibString(NumberWithTotal(song.disc(), previous_disc)), true);
  vorbis_comment->addField(kVorbisComment_Compilation, QStringToTagLibString(CompilationValue(song, fields.contains(kVorbisComment_Compilation))), true);

  // Try to be coherent, the two forms are used but the first one is preferred

  vorbis_comment->addField(kVorbisComment_AlbumArtist1, QStringToTagLibString(song.albumartist()), true);
  vorbis_comment->removeFields(kVorbisComment_AlbumArtist2);
  vorbis_comment->addField(kVorbisComment_AlbumArtistSort, QStringToTagLibString(song.albumartistsort()), true);
  vorbis_comment->addField(kVorbisComment_AlbumSort, QStringToTagLibString(song.albumsort()), true);
  vorbis_comment->addField(kVorbisComment_ArtistSort, QStringToTagLibString(song.artistsort()), true);
  vorbis_comment->addField(kVorbisComment_TitleSort, QStringToTagLibString(song.titlesort()), true);

  // Lyrics stored elsewhere, in the database only or in an LRC file next to the media file, are not written to the tags.
  if (WriteLyricsToTags(song.lyrics_storage_type())) {
    SetLyrics(vorbis_comment, song.lyrics());
  }
  if (WriteLyricsToTags(song.synced_lyrics_storage_type()) && !SetSyncedLyrics(vorbis_comment, song.synced_lyrics())) {
    return false;
  }
  if (!song.musicbrainz_recording_id().isEmpty()) {
    vorbis_comment->addField(kVorbisComment_MusicBrainz_TackId, QStringToTagLibString(song.musicbrainz_recording_id()), true);
  }

  return true;

}

void TaggerTagLib::SetAPETag(TagLib::APE::Tag *tag, const Song &song, const QString &previous_track) const {

  const TagLib::APE::ItemListMap items = tag->itemListMap();
  const QString previous_disc = items.contains(kAPE_Disc) ? TagLibStringToQString(items[kAPE_Disc].toString()) : QString();

  tag->addValue(kAPE_AlbumArtist, QStringToTagLibString(song.albumartist()), true);
  tag->addValue(kAPE_Track, QStringToTagLibString(NumberWithTotal(song.track(), previous_track)), true);
  tag->addValue(kAPE_Disc, QStringToTagLibString(NumberWithTotal(song.disc(), previous_disc)), true);
  tag->addValue(kAPE_Composer, QStringToTagLibString(song.composer()), true);
  tag->addValue(kAPE_Grouping, QStringToTagLibString(song.grouping()), true);
  tag->addValue(kAPE_Performer, QStringToTagLibString(song.performer()), true);
  // Lyrics stored elsewhere, in the database only or in an LRC file next to the media file, are not written to the tags.
  if (WriteLyricsToTags(song.lyrics_storage_type())) {
    SetLyrics(tag, song.lyrics());
  }
  if (WriteLyricsToTags(song.synced_lyrics_storage_type())) {
    SetSyncedLyrics(tag, song.synced_lyrics());
  }
  tag->addValue(kAPE_Compilation, QStringToTagLibString(CompilationValue(song, items.contains(kAPE_Compilation))), true);
  if (!song.musicbrainz_recording_id().isEmpty()) {
    tag->setItem(kAPE_MusicBrainz_TackId, TagLib::APE::Item(kAPE_MusicBrainz_TackId, TagLib::StringList(QStringToTagLibString(song.musicbrainz_recording_id()))));
  }

}

void TaggerTagLib::SetASFTag(TagLib::ASF::Tag *tag, const Song &song) const {

  SetAsfAttribute(tag, kASF_AlbumArtist, song.albumartist());
  SetAsfAttribute(tag, kASF_Composer, song.composer());
  // Lyrics stored elsewhere are not written to the tags.
  if (WriteLyricsToTags(song.lyrics_storage_type())) {
    SetLyrics(tag, song.lyrics());
  }
  // The number of discs is not stored in the song, so it's kept from the previous disc, like for the other tag types, and the disc is removed when it's not set.
  SetAsfAttribute(tag, kASF_Disc, NumberWithTotal(song.disc(), ASFDiscText(tag->attributeListMap())));
  // Only the year of the original release time is read, which can be a date, so it's only written when the year changed, otherwise the date would be replaced by the year.
  const std::optional<int> previous_originalyear = ASFOriginalYear(tag->attributeListMap());
  if (song.originalyear() != previous_originalyear.value_or(-1)) {
    SetAsfAttribute(tag, kASF_OriginalDate, song.originalyear());
    SetAsfAttribute(tag, kASF_OriginalYear, song.originalyear());
  }
  SetAsfAttribute(tag, kASF_MusicBrainz_RecordingId, song.musicbrainz_recording_id());

}

void TaggerTagLib::SetAsfAttribute(TagLib::ASF::Tag *tag, const char *attribute, const QString &value) const {

  if (value.isEmpty()) {
    if (tag->contains(attribute)) {
      tag->removeItem(attribute);
    }
  }
  else {
    // Replace any existing values, adding would keep the old value first, which is the one read back.
    tag->setAttribute(attribute, QStringToTagLibString(value));
  }

}

void TaggerTagLib::SetAsfAttribute(TagLib::ASF::Tag *tag, const char *attribute, const int value) const {

  if (value == -1) {
    if (tag->contains(attribute)) {
      tag->removeItem(attribute);
    }
  }
  else {
    tag->setAttribute(attribute, QStringToTagLibString(QString::number(value)));
  }

}

TaggerResult TaggerTagLib::LoadEmbeddedCover(const QString &filename, QByteArray &data) const {

  if (filename.isEmpty()) {
    return TaggerResult::ErrorCode::FilenameMissing;
  }

  if (!QFile::exists(filename)) {
    qLog(Error) << "File" << filename << "does not exist";
    return TaggerResult::ErrorCode::FileDoesNotExist;
  }

  qLog(Debug) << "Loading cover from" << filename;

  ScopedPtr<TagLib::IOStream> stream(factory_->GetReadOnlyStream(filename));
  ScopedPtr<TagLib::FileRef> fileref(factory_->GetFileRef(&*stream));
  if (!fileref || fileref->isNull()) {
    qLog(Error) << "TagLib could not open file" << filename;
    return TaggerResult::ErrorCode::FileOpenError;
  }

  // FLAC
  if (TagLib::FLAC::File *file_flac = dynamic_cast<TagLib::FLAC::File*>(fileref->file())) {
    // The pictures of the FLAC file are used first, then the pictures in the Vorbis comment.
    const TagLib::FLAC::Picture *picture = CoverPicture(file_flac->pictureList());
    if (!picture && file_flac->xiphComment()) {
      picture = CoverPicture(file_flac->xiphComment()->pictureList());
    }
    if (picture) {
      data = QByteArray(picture->data().data(), static_cast<qsizetype>(picture->data().size()));
      return TaggerResult::ErrorCode::Success;
    }
  }

  // WavPack
  if (TagLib::WavPack::File *file_wavpack = dynamic_cast<TagLib::WavPack::File*>(fileref->file())) {
    if (file_wavpack->APETag()) {
      data = LoadEmbeddedCover(file_wavpack->APETag());
      if (!data.isEmpty()) {
        return TaggerResult::ErrorCode::Success;
      }
    }
  }

  // APE
  if (TagLib::APE::File *file_ape = dynamic_cast<TagLib::APE::File*>(fileref->file())) {
    if (file_ape->APETag()) {
      data = LoadEmbeddedCover(file_ape->APETag());
      if (!data.isEmpty()) {
        return TaggerResult::ErrorCode::Success;
      }
    }
  }

  // MPC
  if (TagLib::MPC::File *file_mpc = dynamic_cast<TagLib::MPC::File*>(fileref->file())) {
    if (file_mpc->APETag()) {
      data = LoadEmbeddedCover(file_mpc->APETag());
      if (!data.isEmpty()) {
        return TaggerResult::ErrorCode::Success;
      }
    }
  }

  // Ogg Vorbis / Opus / Speex
  // TagLib reads the cover in METADATA_BLOCK_PICTURE fields, and in the old COVERART field, as pictures of the Vorbis comment.
  if (TagLib::Ogg::XiphComment *vorbis_comment = dynamic_cast<TagLib::Ogg::XiphComment*>(fileref->file()->tag())) {
    if (const TagLib::FLAC::Picture *picture = CoverPicture(vorbis_comment->pictureList())) {
      data = QByteArray(picture->data().data(), static_cast<qsizetype>(picture->data().size()));
      return TaggerResult::ErrorCode::Success;
    }
  }

  // MP3
  if (TagLib::MPEG::File *file_mp3 = dynamic_cast<TagLib::MPEG::File*>(fileref->file())) {
    if (file_mp3->ID3v2Tag()) {
      data = LoadEmbeddedCover(file_mp3->ID3v2Tag());
      if (!data.isEmpty()) {
        return TaggerResult::ErrorCode::Success;
      }
    }
  }

  // MP4/AAC
  if (TagLib::MP4::File *file_aac = dynamic_cast<TagLib::MP4::File*>(fileref->file())) {
    TagLib::MP4::Tag *tag = file_aac->tag();
    if (tag && tag->item(kMP4_CoverArt).isValid()) {
      const TagLib::MP4::CoverArtList &art_list = tag->item(kMP4_CoverArt).toCoverArtList();

      if (!art_list.isEmpty()) {
        // Just take the first one for now
        const TagLib::MP4::CoverArt &art = art_list.front();
        data = QByteArray(art.data().data(), art.data().size());
        if (!data.isEmpty()) {
          return TaggerResult::ErrorCode::Success;
        }
      }
    }
  }

  // WAV
  if (TagLib::RIFF::WAV::File *file_wav = dynamic_cast<TagLib::RIFF::WAV::File*>(fileref->file())) {
    if (file_wav->hasID3v2Tag()) {
      data = LoadEmbeddedCover(file_wav->ID3v2Tag());
      if (!data.isEmpty()) {
        return TaggerResult::ErrorCode::Success;
      }
    }
  }

  // AIFF
  if (TagLib::RIFF::AIFF::File *file_aiff = dynamic_cast<TagLib::RIFF::AIFF::File*>(fileref->file())) {
    if (file_aiff->hasID3v2Tag()) {
      data = LoadEmbeddedCover(file_aiff->tag());
      if (!data.isEmpty()) {
        return TaggerResult::ErrorCode::Success;
      }
    }
  }

  // DSF, DSDIFF and TrueAudio
  if (TagLib::ID3v2::Tag *file_id3v2_tag = ID3v2FileTag(fileref->file(), false)) {
    data = LoadEmbeddedCover(file_id3v2_tag);
    if (!data.isEmpty()) {
      return TaggerResult::ErrorCode::Success;
    }
  }

  return TaggerResult::ErrorCode::Success;

}

QByteArray TaggerTagLib::LoadEmbeddedCover(TagLib::ID3v2::Tag *tag) const {

  // The front cover is preferred, like for FLAC pictures, other pictures, like the back cover, are not the cover.
  const TagLib::ID3v2::FrameList apic_frames = tag->frameListMap()[kID3v2_CoverArt];
  const TagLib::ID3v2::AttachedPictureFrame *cover_picture = nullptr;
  for (TagLib::ID3v2::Frame *frame : apic_frames) {
    const TagLib::ID3v2::AttachedPictureFrame *picture = dynamic_cast<const TagLib::ID3v2::AttachedPictureFrame*>(frame);
    if (!picture || picture->picture().isEmpty() || !IsCoverPicture(picture->type())) continue;
    if (picture->type() == TagLib::ID3v2::AttachedPictureFrame::FrontCover) {
      cover_picture = picture;
      break;
    }
    if (!cover_picture) cover_picture = picture;
  }
  if (!cover_picture) {
    return QByteArray();
  }
  return QByteArray(reinterpret_cast<const char*>(cover_picture->picture().data()), cover_picture->picture().size());

}

QByteArray TaggerTagLib::LoadEmbeddedCover(TagLib::APE::Tag *tag) const {

  TagLib::APE::ItemListMap::ConstIterator it = tag->itemListMap().find(kAPE_CoverArt);
  if (it != tag->itemListMap().end()) {
    TagLib::ByteVector data = it->second.binaryData();
    const int pos = data.find('\0') + 1;
    if ((pos > 0) && (static_cast<uint>(pos) < data.size())) {
      return QByteArray(data.data() + pos, data.size() - pos);
    }
  }

  return QByteArray();

}

void TaggerTagLib::SetEmbeddedCover(TagLib::FLAC::File *flac_file, TagLib::Ogg::XiphComment *vorbis_comment, const QByteArray &data, const QString &mimetype) const {

  // TagLib reads the cover in the old COVERART field, and in METADATA_BLOCK_PICTURE fields, as pictures of the Vorbis comment, which other players show as the cover too.
  // Those covers are removed, the cover is saved as a picture of the FLAC file.
  if (vorbis_comment) {
    SetEmbeddedCover(vorbis_comment, QByteArray(), QString());
  }

  const TagLib::List<TagLib::FLAC::Picture*> other_pictures = CopyOtherPictures(flac_file->pictureList());
  flac_file->removePictures();
  for (TagLib::FLAC::Picture *picture : other_pictures) {
    flac_file->addPicture(picture);
  }

  if (!data.isEmpty()) {
    TagLib::FLAC::Picture *picture = new TagLib::FLAC::Picture();
    picture->setType(TagLib::FLAC::Picture::FrontCover);
    picture->setMimeType(QStringToTagLibString(mimetype));
    picture->setData(TagLib::ByteVector(data.constData(), static_cast<uint>(data.size())));
    flac_file->addPicture(picture);
  }

}

void TaggerTagLib::SetEmbeddedCover(TagLib::Ogg::XiphComment *vorbis_comment, const QByteArray &data, const QString &mimetype) const {

  // TagLib reads the cover in the old COVERART field as a picture, which is removed below, the field with its MIME type is removed too.
  RemoveLegacyCoverArt(vorbis_comment);

  const TagLib::List<TagLib::FLAC::Picture*> other_pictures = CopyOtherPictures(vorbis_comment->pictureList());
  vorbis_comment->removeAllPictures();
  for (TagLib::FLAC::Picture *picture : other_pictures) {
    vorbis_comment->addPicture(picture);
  }

  if (!data.isEmpty()) {
    TagLib::FLAC::Picture *picture = new TagLib::FLAC::Picture();
    picture->setType(TagLib::FLAC::Picture::FrontCover);
    picture->setMimeType(QStringToTagLibString(mimetype));
    picture->setData(TagLib::ByteVector(data.constData(), static_cast<uint>(data.size())));
    vorbis_comment->addPicture(picture);
  }

}

void TaggerTagLib::RemoveLegacyCoverArt(TagLib::Ogg::XiphComment *vorbis_comment) {

  vorbis_comment->removeFields(kVorbisComment_CoverArt);
  vorbis_comment->removeFields(kVorbisComment_CoverArtMime);

}

void TaggerTagLib::SetEmbeddedCover(TagLib::ID3v2::Tag *tag, const QByteArray &data, const QString &mimetype) const {

  // Remove the existing covers, other pictures, like the back cover, are kept.
  const TagLib::ID3v2::FrameList apiclist = tag->frameListMap()[kID3v2_CoverArt];
  for (TagLib::ID3v2::Frame *frame : apiclist) {
    const TagLib::ID3v2::AttachedPictureFrame *picture = dynamic_cast<const TagLib::ID3v2::AttachedPictureFrame*>(frame);
    if (!picture || IsCoverPicture(picture->type())) {
      tag->removeFrame(frame, true);
    }
  }

  if (!data.isEmpty()) {
    // Add new cover
    TagLib::ID3v2::AttachedPictureFrame *frontcover = nullptr;
    frontcover = new TagLib::ID3v2::AttachedPictureFrame(kID3v2_CoverArt);
    frontcover->setType(TagLib::ID3v2::AttachedPictureFrame::FrontCover);
    frontcover->setMimeType(QStringToTagLibString(mimetype));
    frontcover->setPicture(TagLib::ByteVector(data.constData(), static_cast<uint>(data.size())));
    tag->addFrame(frontcover);
  }

}

void TaggerTagLib::SetEmbeddedCover(TagLib::MP4::File *aac_file, TagLib::MP4::Tag *tag, const QByteArray &data, const QString &mimetype) const {

  (void)aac_file;

  TagLib::MP4::CoverArtList covers;
  if (data.isEmpty()) {
    if (tag->contains(kMP4_CoverArt)) tag->removeItem(kMP4_CoverArt);
  }
  else {
    TagLib::MP4::CoverArt::Format cover_format = TagLib::MP4::CoverArt::Format::JPEG;
    if (mimetype == "image/jpeg"_L1) {
      cover_format = TagLib::MP4::CoverArt::Format::JPEG;
    }
    else if (mimetype == "image/png"_L1) {
      cover_format = TagLib::MP4::CoverArt::Format::PNG;
    }
    else {
      return;
    }
    covers.append(TagLib::MP4::CoverArt(cover_format, TagLib::ByteVector(data.constData(), static_cast<uint>(data.size()))));
    tag->setItem(kMP4_CoverArt, covers);
  }

}

TaggerResult TaggerTagLib::SaveEmbeddedCover(const QString &filename, const SaveTagCoverData &save_tag_cover_data) const {

  if (filename.isEmpty()) {
    return TaggerResult::ErrorCode::FilenameMissing;
  }

  qLog(Debug) << "Saving cover to" << filename;

  if (!QFile::exists(filename)) {
    qLog(Error) << "File" << filename << "does not exist";
    return TaggerResult::ErrorCode::FileDoesNotExist;
  }

  AlbumCoverTagData cover;
  const TaggerResult cover_result = LoadAlbumCoverTagData(filename, save_tag_cover_data, cover);
  if (!cover_result.success()) {
    return cover_result;
  }

  FileWriteGuard write_guard(filename);
  if (!write_guard.Init()) {
    return TaggerResult::ErrorCode::FileOpenError;
  }

  ScopedPtr<TagLib::IOStream> stream(factory_->GetReadWriteStream(write_guard.working_filename()));
  ScopedPtr<TagLib::FileRef> fileref(factory_->GetFileRef(&*stream));
  if (!fileref || fileref->isNull()) {
    qLog(Error) << "TagLib could not open file" << write_guard.working_filename();
    return TaggerResult::ErrorCode::FileOpenError;
  }

  // FLAC
  if (TagLib::FLAC::File *file_flac = dynamic_cast<TagLib::FLAC::File*>(fileref->file())) {
    TagLib::Ogg::XiphComment *vorbis_comment = file_flac->xiphComment(true);
    if (vorbis_comment) {
      SetEmbeddedCover(file_flac, vorbis_comment, cover.data, cover.mimetype);
    }
  }

  // Ogg Vorbis / Opus / Speex
  else if (TagLib::Ogg::XiphComment *vorbis_comment = dynamic_cast<TagLib::Ogg::XiphComment*>(fileref->file()->tag())) {
    SetEmbeddedCover(vorbis_comment, cover.data, cover.mimetype);
  }

  // MP3
  else if (TagLib::MPEG::File *file_mp3 = dynamic_cast<TagLib::MPEG::File*>(fileref->file())) {
    TagLib::ID3v2::Tag *tag = file_mp3->ID3v2Tag(true);
    if (tag) {
      SetEmbeddedCover(tag, cover.data, cover.mimetype);
    }
  }

  // MP4/AAC
  else if (TagLib::MP4::File *file_aac = dynamic_cast<TagLib::MP4::File*>(fileref->file())) {
    TagLib::MP4::Tag *tag = file_aac->tag();
    if (tag) {
      SetEmbeddedCover(file_aac, tag, cover.data, cover.mimetype);
    }
  }

  // WAV
  else if (TagLib::RIFF::WAV::File *file_wav = dynamic_cast<TagLib::RIFF::WAV::File*>(fileref->file())) {
    if (file_wav->ID3v2Tag()) {
      SetEmbeddedCover(file_wav->ID3v2Tag(), cover.data, cover.mimetype);
    }
  }

  // AIFF
  else if (TagLib::RIFF::AIFF::File *file_aiff = dynamic_cast<TagLib::RIFF::AIFF::File*>(fileref->file())) {
    if (file_aiff->tag()) {
      SetEmbeddedCover(file_aiff->tag(), cover.data, cover.mimetype);
    }
  }

  // DSF, DSDIFF and TrueAudio
  else if (TagLib::ID3v2::Tag *file_id3v2_tag = ID3v2FileTag(fileref->file(), true)) {
    SetEmbeddedCover(file_id3v2_tag, cover.data, cover.mimetype);
  }

  // Not supported.
  else {
    qLog(Error) << "Saving embedded art is not supported for %1" << filename;
    return TaggerResult::ErrorCode::Unsupported;
  }

  const bool saved = SaveFile(&*fileref);

  fileref.reset();
  const bool success = CloseWriteStream(&*stream) && saved;
  stream.reset();
  if (success && !write_guard.Commit()) {
    qLog(Error) << "Failed to write edited file back to" << filename;
    return TaggerResult::ErrorCode::FileSaveError;
  }

  return success ? TaggerResult::ErrorCode::Success : TaggerResult::ErrorCode::FileSaveError;

}

TagLib::ID3v2::PopularimeterFrame *TaggerTagLib::GetPOPMFrameFromTag(TagLib::ID3v2::Tag *tag) {

  TagLib::ID3v2::PopularimeterFrame *frame = nullptr;

  // The list is checked for frames, since getting the frames of an ID, like when clearing the play count or the rating, adds an empty list for the ID to the map.
  const TagLib::ID3v2::FrameList &popm_frames = tag->frameList(kID3v2_Popularimeter);
  if (!popm_frames.isEmpty()) {
    frame = dynamic_cast<TagLib::ID3v2::PopularimeterFrame*>(popm_frames.front());
  }

  if (!frame) {
    frame = new TagLib::ID3v2::PopularimeterFrame();
    tag->addFrame(frame);
  }

  return frame;

}

void TaggerTagLib::SetPlaycount(TagLib::ID3v2::Tag *tag, const uint playcount) const {

  if (playcount > 0) {
    SetUserTextFrame(QLatin1String(kID3v2_FMPS_Playcount), QString::number(playcount), tag);
    TagLib::ID3v2::PopularimeterFrame *frame = GetPOPMFrameFromTag(tag);
    if (frame) {
      frame->setCounter(playcount);
    }
  }
  else {
    RemoveUserTextFrames(tag, kID3v2_FMPS_Playcount);
    // The POPM frame also has the rating, so only the play count is cleared, and a frame is not added.
    const TagLib::ID3v2::FrameList popm_frames = tag->frameList(kID3v2_Popularimeter);
    if (!popm_frames.isEmpty()) {
      if (TagLib::ID3v2::PopularimeterFrame *frame = dynamic_cast<TagLib::ID3v2::PopularimeterFrame*>(popm_frames.front())) {
        frame->setCounter(0);
      }
    }
  }

}

void TaggerTagLib::SetPlaycount(TagLib::Ogg::XiphComment *vorbis_comment, const uint playcount) const {

  if (playcount > 0) {
    vorbis_comment->addField(kVorbisComment_FMPS_Playcount, TagLib::String::number(static_cast<int>(playcount)), true);
  }
  else {
    vorbis_comment->removeFields(kVorbisComment_FMPS_Playcount);
  }

}

void TaggerTagLib::SetPlaycount(TagLib::APE::Tag *tag, const uint playcount) const {

  if (playcount > 0) {
    tag->setItem(kAPE_FMPS_Playcount, TagLib::APE::Item(kAPE_FMPS_Playcount, TagLib::String::number(static_cast<int>(playcount))));
  }
  else {
    tag->removeItem(kAPE_FMPS_Playcount);
  }

}

void TaggerTagLib::SetPlaycount(TagLib::MP4::Tag *tag, const uint playcount) const {

  if (playcount > 0) {
    tag->setItem(kMP4_FMPS_Playcount, TagLib::MP4::Item(TagLib::String::number(static_cast<int>(playcount))));
  }
  else {
    tag->removeItem(kMP4_FMPS_Playcount);
  }

}

void TaggerTagLib::SetPlaycount(TagLib::ASF::Tag *tag, const uint playcount) const {

  if (playcount > 0) {
    tag->setAttribute(kASF_FMPS_Playcount, TagLib::ASF::Attribute(QStringToTagLibString(QString::number(playcount))));
  }
  else {
    tag->removeItem(kASF_FMPS_Playcount);
  }

}

TaggerResult TaggerTagLib::SaveSongPlaycount(const QString &filename, const uint playcount) const {

  if (filename.isEmpty()) {
    return TaggerResult::ErrorCode::FilenameMissing;
  }

  qLog(Debug) << "Saving song playcount to" << filename;

  if (!QFile::exists(filename)) {
    qLog(Error) << "File" << filename << "does not exist";
    return TaggerResult::ErrorCode::FileDoesNotExist;
  }

  FileWriteGuard write_guard(filename);
  if (!write_guard.Init()) {
    return TaggerResult::ErrorCode::FileOpenError;
  }

  ScopedPtr<TagLib::IOStream> stream(factory_->GetReadWriteStream(write_guard.working_filename()));
  ScopedPtr<TagLib::FileRef> fileref(factory_->GetFileRef(&*stream));
  if (!fileref || fileref->isNull()) {
    qLog(Error) << "TagLib could not open file" << write_guard.working_filename();
    return TaggerResult::ErrorCode::FileOpenError;
  }

  if (TagLib::FLAC::File *flac_file = dynamic_cast<TagLib::FLAC::File*>(fileref->file())) {
    TagLib::Ogg::XiphComment *vorbis_comment = flac_file->xiphComment(true);
    if (vorbis_comment) {
      SetPlaycount(vorbis_comment, playcount);
    }
  }
  else if (TagLib::WavPack::File *wavpack_file = dynamic_cast<TagLib::WavPack::File*>(fileref->file())) {
    TagLib::APE::Tag *tag = wavpack_file->APETag(true);
    if (tag) {
      SetPlaycount(tag, playcount);
    }
  }
  else if (TagLib::APE::File *ape_file = dynamic_cast<TagLib::APE::File*>(fileref->file())) {
    TagLib::APE::Tag *tag = ape_file->APETag(true);
    if (tag) {
      SetPlaycount(tag, playcount);
    }
  }
  else if (TagLib::Ogg::XiphComment *vorbis_comment = dynamic_cast<TagLib::Ogg::XiphComment*>(fileref->file()->tag())) {
    if (vorbis_comment) {
      SetPlaycount(vorbis_comment, playcount);
    }
  }
  else if (TagLib::MPEG::File *mpeg_file = dynamic_cast<TagLib::MPEG::File*>(fileref->file())) {
    TagLib::ID3v2::Tag *tag = mpeg_file->ID3v2Tag(true);
    if (tag) {
      SetPlaycount(tag, playcount);
    }
  }
  else if (TagLib::RIFF::WAV::File *wav_file = dynamic_cast<TagLib::RIFF::WAV::File*>(fileref->file())) {
    TagLib::ID3v2::Tag *tag = wav_file->ID3v2Tag();
    if (tag) {
      SetPlaycount(tag, playcount);
    }
  }
  else if (TagLib::RIFF::AIFF::File *aiff_file = dynamic_cast<TagLib::RIFF::AIFF::File*>(fileref->file())) {
    TagLib::ID3v2::Tag *tag = aiff_file->tag();
    if (tag) {
      SetPlaycount(tag, playcount);
    }
  }
  else if (TagLib::ID3v2::Tag *file_id3v2_tag = ID3v2FileTag(fileref->file(), true)) {
    SetPlaycount(file_id3v2_tag, playcount);
  }
  else if (TagLib::MP4::File *mp4_file = dynamic_cast<TagLib::MP4::File*>(fileref->file())) {
    TagLib::MP4::Tag *tag = mp4_file->tag();
    if (tag) {
      SetPlaycount(tag, playcount);
    }
  }
  else if (TagLib::MPC::File *mpc_file = dynamic_cast<TagLib::MPC::File*>(fileref->file())) {
    TagLib::APE::Tag *tag = mpc_file->APETag(true);
    if (tag) {
      SetPlaycount(tag, playcount);
    }
  }
  else if (TagLib::ASF::File *asf_file = dynamic_cast<TagLib::ASF::File*>(fileref->file())) {
    TagLib::ASF::Tag *tag = asf_file->tag();
    if (tag) {
      SetPlaycount(tag, playcount);
    }
  }
  else {
    return TaggerResult::ErrorCode::Unsupported;
  }

  const bool saved = SaveFile(&*fileref);

  fileref.reset();
  const bool success = CloseWriteStream(&*stream) && saved;
  stream.reset();
  if (success && !write_guard.Commit()) {
    qLog(Error) << "Failed to write edited file back to" << filename;
    return TaggerResult::ErrorCode::FileSaveError;
  }

  return success ? TaggerResult::ErrorCode::Success : TaggerResult::ErrorCode::FileSaveError;

}

void TaggerTagLib::SetRating(TagLib::ID3v2::Tag *tag, const float rating) const {

  if (rating > 0.0F) {
    SetUserTextFrame(QLatin1String(kID3v2_FMPS_Rating), QString::number(rating), tag);
    TagLib::ID3v2::PopularimeterFrame *frame = GetPOPMFrameFromTag(tag);
    if (frame) {
      frame->setRating(ConvertToPOPMRating(rating));
    }
  }
  else {
    RemoveUserTextFrames(tag, kID3v2_FMPS_Rating);
    // The POPM frame also has the play count, so only the rating is cleared, and a frame is not added.
    const TagLib::ID3v2::FrameList popm_frames = tag->frameList(kID3v2_Popularimeter);
    if (!popm_frames.isEmpty()) {
      if (TagLib::ID3v2::PopularimeterFrame *frame = dynamic_cast<TagLib::ID3v2::PopularimeterFrame*>(popm_frames.front())) {
        frame->setRating(0);
      }
    }
  }

}

void TaggerTagLib::SetRating(TagLib::Ogg::XiphComment *vorbis_comment, const float rating) const {

  if (rating > 0.0F) {
    vorbis_comment->addField(kVorbisComment_FMPS_Rating, QStringToTagLibString(QString::number(rating)), true);
  }
  else {
    vorbis_comment->removeFields(kVorbisComment_FMPS_Rating);
  }

}

void TaggerTagLib::SetRating(TagLib::APE::Tag *tag, const float rating) const {

  if (rating > 0.0F) {
    tag->setItem(kAPE_FMPS_Rating, TagLib::APE::Item(kAPE_FMPS_Rating, TagLib::StringList(QStringToTagLibString(QString::number(rating)))));
  }
  else {
    tag->removeItem(kAPE_FMPS_Rating);
  }

}

void TaggerTagLib::SetRating(TagLib::MP4::Tag *tag, const float rating) const {

  if (rating > 0.0F) {
    tag->setItem(kMP4_FMPS_Rating, TagLib::StringList(QStringToTagLibString(QString::number(rating))));
  }
  else {
    tag->removeItem(kMP4_FMPS_Rating);
  }

}

void TaggerTagLib::SetRating(TagLib::ASF::Tag *tag, const float rating) const {

  // Replace any existing values, adding would keep the old value first.
  if (rating > 0.0F) {
    tag->setAttribute(kASF_FMPS_Rating, TagLib::ASF::Attribute(QStringToTagLibString(QString::number(rating))));
  }
  else {
    tag->removeItem(kASF_FMPS_Rating);
  }

}

TaggerResult TaggerTagLib::SaveSongRating(const QString &filename, const float rating) const {

  if (filename.isEmpty()) {
    return TaggerResult::ErrorCode::FilenameMissing;
  }

  qLog(Debug) << "Saving song rating to" << filename;

  if (!QFile::exists(filename)) {
    qLog(Error) << "File" << filename << "does not exist";
    return TaggerResult::ErrorCode::FileDoesNotExist;
  }

  // A rating of 0 or less clears the rating, the file is only written when it has a rating, so clearing the rating of songs without a rating, like when the ratings of all songs are saved to the files, doesn't write the files.
  if (rating <= 0.0F) {
    Song song;
    const TaggerResult result = ReadFile(filename, song);
    if (!result.success()) {
      return result;
    }
    if (song.rating() <= 0.0F) {
      return TaggerResult::ErrorCode::Success;
    }
  }

  FileWriteGuard write_guard(filename);
  if (!write_guard.Init()) {
    return TaggerResult::ErrorCode::FileOpenError;
  }

  ScopedPtr<TagLib::IOStream> stream(factory_->GetReadWriteStream(write_guard.working_filename()));
  ScopedPtr<TagLib::FileRef> fileref(factory_->GetFileRef(&*stream));
  if (!fileref || fileref->isNull()) {
    qLog(Error) << "TagLib could not open file" << write_guard.working_filename();
    return TaggerResult::ErrorCode::FileOpenError;
  }

  if (TagLib::FLAC::File *flac_file = dynamic_cast<TagLib::FLAC::File*>(fileref->file())) {
    TagLib::Ogg::XiphComment *vorbis_comment = flac_file->xiphComment(true);
    if (vorbis_comment) {
      SetRating(vorbis_comment, rating);
    }
  }
  else if (TagLib::WavPack::File *wavpack_file = dynamic_cast<TagLib::WavPack::File*>(fileref->file())) {
    TagLib::APE::Tag *tag = wavpack_file->APETag(true);
    if (tag) {
      SetRating(tag, rating);
    }
  }
  else if (TagLib::APE::File *ape_file = dynamic_cast<TagLib::APE::File*>(fileref->file())) {
    TagLib::APE::Tag *tag = ape_file->APETag(true);
    if (tag) {
      SetRating(tag, rating);
    }
  }
  else if (TagLib::Ogg::XiphComment *vorbis_comment = dynamic_cast<TagLib::Ogg::XiphComment*>(fileref->file()->tag())) {
    SetRating(vorbis_comment, rating);
  }
  else if (TagLib::MPEG::File *mpeg_file = dynamic_cast<TagLib::MPEG::File*>(fileref->file())) {
    TagLib::ID3v2::Tag *tag = mpeg_file->ID3v2Tag(true);
    if (tag) {
      SetRating(tag, rating);
    }
  }
  else if (TagLib::RIFF::WAV::File *wav_file = dynamic_cast<TagLib::RIFF::WAV::File*>(fileref->file())) {
    TagLib::ID3v2::Tag *tag = wav_file->ID3v2Tag();
    if (tag) {
      SetRating(tag, rating);
    }
  }
  else if (TagLib::RIFF::AIFF::File *aiff_file = dynamic_cast<TagLib::RIFF::AIFF::File*>(fileref->file())) {
    TagLib::ID3v2::Tag *tag = aiff_file->tag();
    if (tag) {
      SetRating(tag, rating);
    }
  }
  else if (TagLib::ID3v2::Tag *file_id3v2_tag = ID3v2FileTag(fileref->file(), true)) {
    SetRating(file_id3v2_tag, rating);
  }
  else if (TagLib::MP4::File *mp4_file = dynamic_cast<TagLib::MP4::File*>(fileref->file())) {
    TagLib::MP4::Tag *tag = mp4_file->tag();
    if (tag) {
      SetRating(tag, rating);
    }
  }
  else if (TagLib::ASF::File *asf_file = dynamic_cast<TagLib::ASF::File*>(fileref->file())) {
    TagLib::ASF::Tag *tag = asf_file->tag();
    if (tag) {
      SetRating(tag, rating);
    }
  }
  else if (TagLib::MPC::File *mpc_file = dynamic_cast<TagLib::MPC::File*>(fileref->file())) {
    TagLib::APE::Tag *tag = mpc_file->APETag(true);
    if (tag) {
      SetRating(tag, rating);
    }
  }
  else {
    qLog(Error) << "Unsupported file for saving rating for" << filename;
    return TaggerResult::ErrorCode::Unsupported;
  }

  const bool saved = SaveFile(&*fileref);
  if (!saved) {
    qLog(Error) << "TagLib hasn't been able to save file" << write_guard.working_filename();
  }

  fileref.reset();
  const bool success = CloseWriteStream(&*stream) && saved;
  stream.reset();
  if (success && !write_guard.Commit()) {
    qLog(Error) << "Failed to write edited file back to" << filename;
    return TaggerResult::ErrorCode::FileSaveError;
  }

  return success ? TaggerResult::ErrorCode::Success : TaggerResult::ErrorCode::FileSaveError;

}

void TaggerTagLib::SetLyrics(TagLib::Ogg::XiphComment *vorbis_comment, const QString &lyrics) const {

  vorbis_comment->addField(kVorbisComment_UnsyncedLyrics, QStringToTagLibString(lyrics), true);

  // Plain lyrics in LYRICS and SYNCEDLYRICS are replaced by UNSYNCEDLYRICS, synchronized lyrics in them are left alone.
  if (HasPlainLyrics(vorbis_comment, kVorbisComment_Lyrics)) {
    vorbis_comment->removeFields(kVorbisComment_Lyrics);
  }
  if (HasPlainLyrics(vorbis_comment, kVorbisComment_SyncedLyrics)) {
    vorbis_comment->removeFields(kVorbisComment_SyncedLyrics);
  }

}

void TaggerTagLib::SetLyrics(TagLib::APE::Tag *tag, const QString &lyrics) const {

  tag->addValue(kAPE_Lyrics, QStringToTagLibString(lyrics), true);

}

void TaggerTagLib::SetLyrics(TagLib::MP4::Tag *tag, const QString &lyrics) const {

  SetMP4TextItem(tag, kMP4_Lyrics, lyrics);

}

void TaggerTagLib::SetLyrics(TagLib::ASF::Tag *tag, const QString &lyrics) const {

  SetAsfAttribute(tag, kASF_Lyrics, lyrics);

}

bool TaggerTagLib::SetSyncedLyrics(TagLib::Ogg::XiphComment *vorbis_comment, const QString &synced_lyrics) const {

  // LYRICS which is not valid LRC is read back as plain lyrics, so do not save it.
  const std::optional<Utilities::LRCLines> lrc_lines = Utilities::ParseLRC(synced_lyrics);
  if (!lrc_lines.has_value()) {
    qLog(Error) << "Synchronized lyrics are not valid LRC, not saving tags";
    return false;
  }

  // Synchronized lyrics are written to LYRICS, so move plain lyrics in it to UNSYNCEDLYRICS instead of overwriting them, unless UNSYNCEDLYRICS already has the lyrics which are read.
  // Plain lyrics in SYNCEDLYRICS, which is removed, are moved the same way, after LYRICS, since plain lyrics in LYRICS are read first.
  for (const char *field : {kVorbisComment_Lyrics, kVorbisComment_SyncedLyrics}) {
    if (HasPlainLyrics(vorbis_comment, field) && !vorbis_comment->contains(kVorbisComment_UnsyncedLyrics)) {
      vorbis_comment->addField(kVorbisComment_UnsyncedLyrics, vorbis_comment->fieldListMap()[field].front(), true);
    }
  }
  vorbis_comment->removeFields(kVorbisComment_SyncedLyrics);
  // LRC without lines, such as only whitespace, clears the synchronized lyrics.
  vorbis_comment->addField(kVorbisComment_Lyrics, lrc_lines->isEmpty() ? TagLib::String() : QStringToTagLibString(synced_lyrics), true);

  return true;

}

void TaggerTagLib::SetSyncedLyrics(TagLib::APE::Tag *tag, const QString &synced_lyrics) const {

  if (synced_lyrics.isEmpty()) {
    tag->removeItem(kAPE_SyncedLyrics);
  }
  else {
    tag->setItem(kAPE_SyncedLyrics, TagLib::APE::Item(kAPE_SyncedLyrics, QStringToTagLibString(synced_lyrics)));
  }

}

TaggerResult TaggerTagLib::SaveSongLyrics(const QString &filename, const QString &lyrics) const {

  return SaveLyricsToFile(filename, lyrics, false);

}

TaggerResult TaggerTagLib::SaveSongSyncedLyrics(const QString &filename, const QString &synced_lyrics) const {

  return SaveLyricsToFile(filename, synced_lyrics, true);

}

TaggerResult TaggerTagLib::SaveLyricsToFile(const QString &filename, const QString &lyrics, const bool synced) const {

  if (filename.isEmpty()) {
    return TaggerResult::ErrorCode::FilenameMissing;
  }

  qLog(Debug) << "Saving song" << (synced ? "synchronized lyrics" : "lyrics") << "to" << filename;

  if (!QFile::exists(filename)) {
    qLog(Error) << "File" << filename << "does not exist";
    return TaggerResult::ErrorCode::FileDoesNotExist;
  }

  FileWriteGuard write_guard(filename);
  if (!write_guard.Init()) {
    return TaggerResult::ErrorCode::FileOpenError;
  }

  ScopedPtr<TagLib::IOStream> stream(factory_->GetReadWriteStream(write_guard.working_filename()));
  ScopedPtr<TagLib::FileRef> fileref(factory_->GetFileRef(&*stream));
  if (!fileref || fileref->isNull()) {
    qLog(Error) << "TagLib could not open file" << write_guard.working_filename();
    return TaggerResult::ErrorCode::FileOpenError;
  }

  // Synchronized lyrics are only supported in Vorbis comments, APE and ID3v2 tags.
  bool id3v2 = false;
  TagLib::ID3v2::Tag *id3v2_tag = nullptr;
  if (TagLib::FLAC::File *flac_file = dynamic_cast<TagLib::FLAC::File*>(fileref->file())) {
    if (TagLib::Ogg::XiphComment *vorbis_comment = flac_file->xiphComment(true)) {
      if (synced) {
        if (!SetSyncedLyrics(vorbis_comment, lyrics)) {
          return TaggerResult(TaggerResult::ErrorCode::CustomError, QObject::tr("Synchronized lyrics are not valid LRC"));
        }
      }
      else {
        SetLyrics(vorbis_comment, lyrics);
      }
    }
  }
  else if (TagLib::WavPack::File *wavpack_file = dynamic_cast<TagLib::WavPack::File*>(fileref->file())) {
    if (TagLib::APE::Tag *tag = wavpack_file->APETag(true)) {
      if (synced) SetSyncedLyrics(tag, lyrics);
      else SetLyrics(tag, lyrics);
    }
  }
  else if (TagLib::APE::File *ape_file = dynamic_cast<TagLib::APE::File*>(fileref->file())) {
    if (TagLib::APE::Tag *tag = ape_file->APETag(true)) {
      if (synced) SetSyncedLyrics(tag, lyrics);
      else SetLyrics(tag, lyrics);
    }
  }
  else if (TagLib::MPC::File *mpc_file = dynamic_cast<TagLib::MPC::File*>(fileref->file())) {
    if (TagLib::APE::Tag *tag = mpc_file->APETag(true)) {
      if (synced) SetSyncedLyrics(tag, lyrics);
      else SetLyrics(tag, lyrics);
    }
  }
  else if (TagLib::Ogg::XiphComment *vorbis_comment = dynamic_cast<TagLib::Ogg::XiphComment*>(fileref->file()->tag())) {
    if (synced) {
      if (!SetSyncedLyrics(vorbis_comment, lyrics)) {
        return TaggerResult(TaggerResult::ErrorCode::CustomError, QObject::tr("Synchronized lyrics are not valid LRC"));
      }
    }
    else {
      SetLyrics(vorbis_comment, lyrics);
    }
  }
  else if (TagLib::MPEG::File *mpeg_file = dynamic_cast<TagLib::MPEG::File*>(fileref->file())) {
    id3v2 = true;
    id3v2_tag = mpeg_file->ID3v2Tag(true);
  }
  else if (TagLib::RIFF::WAV::File *wav_file = dynamic_cast<TagLib::RIFF::WAV::File*>(fileref->file())) {
    id3v2 = true;
    id3v2_tag = wav_file->ID3v2Tag();
  }
  else if (TagLib::RIFF::AIFF::File *aiff_file = dynamic_cast<TagLib::RIFF::AIFF::File*>(fileref->file())) {
    id3v2 = true;
    id3v2_tag = aiff_file->tag();
  }
  else if (TagLib::ID3v2::Tag *file_id3v2_tag = ID3v2FileTag(fileref->file(), true)) {
    id3v2 = true;
    id3v2_tag = file_id3v2_tag;
  }
  else if (TagLib::MP4::File *mp4_file = dynamic_cast<TagLib::MP4::File*>(fileref->file())) {
    if (synced) {
      qLog(Error) << "Saving synchronized lyrics is not supported for" << filename;
      return TaggerResult::ErrorCode::Unsupported;
    }
    if (TagLib::MP4::Tag *tag = mp4_file->tag()) {
      SetLyrics(tag, lyrics);
    }
  }
  else if (TagLib::ASF::File *asf_file = dynamic_cast<TagLib::ASF::File*>(fileref->file())) {
    if (synced) {
      qLog(Error) << "Saving synchronized lyrics is not supported for" << filename;
      return TaggerResult::ErrorCode::Unsupported;
    }
    if (TagLib::ASF::Tag *tag = asf_file->tag()) {
      SetLyrics(tag, lyrics);
    }
  }
  else {
    qLog(Error) << "Unsupported file for saving" << (synced ? "synchronized lyrics" : "lyrics") << "for" << filename;
    return TaggerResult::ErrorCode::Unsupported;
  }

  // TagLib always returns an ID3v2 tag for these files, but do not report success if nothing could be written.
  if (id3v2 && !id3v2_tag) {
    qLog(Error) << "No ID3v2 tag available for saving" << (synced ? "synchronized lyrics" : "lyrics") << "to" << filename;
    return TaggerResult::ErrorCode::FileSaveError;
  }

  if (id3v2_tag) {
    if (synced) {
      if (!SetSyncLyricsFrame(lyrics, id3v2_tag)) {
        return TaggerResult(TaggerResult::ErrorCode::CustomError, QObject::tr("Synchronized lyrics are not valid LRC"));
      }
    }
    else {
      SetUnsyncLyricsFrame(lyrics, id3v2_tag);
    }
  }

  const bool saved = SaveFile(&*fileref);
  if (!saved) {
    qLog(Error) << "TagLib hasn't been able to save file" << write_guard.working_filename();
  }

  fileref.reset();
  const bool success = CloseWriteStream(&*stream) && saved;
  stream.reset();
  if (success && !write_guard.Commit()) {
    qLog(Error) << "Failed to write edited file back to" << filename;
    return TaggerResult::ErrorCode::FileSaveError;
  }

  return success ? TaggerResult::ErrorCode::Success : TaggerResult::ErrorCode::FileSaveError;

}

TaggerTagLib::LyricsTranslationTag TaggerTagLib::FindLyricsTranslationTag(TagLib::File *file, const bool create) {

  LyricsTranslationTag tag;
  if (TagLib::FLAC::File *flac_file = dynamic_cast<TagLib::FLAC::File*>(file)) {
    if (create || flac_file->hasXiphComment()) tag.vorbis_comment = flac_file->xiphComment(create);
  }
  else if (TagLib::WavPack::File *wavpack_file = dynamic_cast<TagLib::WavPack::File*>(file)) {
    if (create || wavpack_file->hasAPETag()) tag.ape = wavpack_file->APETag(create);
  }
  else if (TagLib::APE::File *ape_file = dynamic_cast<TagLib::APE::File*>(file)) {
    if (create || ape_file->hasAPETag()) tag.ape = ape_file->APETag(create);
  }
  else if (TagLib::MPC::File *mpc_file = dynamic_cast<TagLib::MPC::File*>(file)) {
    if (create || mpc_file->hasAPETag()) tag.ape = mpc_file->APETag(create);
  }
  else if (TagLib::Ogg::XiphComment *vorbis_comment = dynamic_cast<TagLib::Ogg::XiphComment*>(file->tag())) {
    tag.vorbis_comment = vorbis_comment;
  }
  else if (TagLib::MPEG::File *mpeg_file = dynamic_cast<TagLib::MPEG::File*>(file)) {
    if (create || mpeg_file->hasID3v2Tag()) tag.id3v2 = mpeg_file->ID3v2Tag(create);
  }
  else if (TagLib::RIFF::WAV::File *wav_file = dynamic_cast<TagLib::RIFF::WAV::File*>(file)) {
    tag.id3v2 = wav_file->ID3v2Tag();
  }
  else if (TagLib::RIFF::AIFF::File *aiff_file = dynamic_cast<TagLib::RIFF::AIFF::File*>(file)) {
    tag.id3v2 = aiff_file->tag();
  }
  else if (TagLib::ID3v2::Tag *file_id3v2_tag = ID3v2FileTag(file, create)) {
    tag.id3v2 = file_id3v2_tag;
  }
  else if (TagLib::MP4::File *mp4_file = dynamic_cast<TagLib::MP4::File*>(file)) {
    tag.mp4 = mp4_file->tag();
  }
  else if (TagLib::ASF::File *asf_file = dynamic_cast<TagLib::ASF::File*>(file)) {
    tag.asf = asf_file->tag();
  }

  return tag;

}

QString TaggerTagLib::LyricsTranslation(const LyricsTranslationTag &tag) {

  if (tag.id3v2) {
    const TagLib::ID3v2::UserTextIdentificationFrame *frame = TagLib::ID3v2::UserTextIdentificationFrame::find(tag.id3v2, kID3v2_LyricsTranslation);
    // The first field is the description.
    if (frame && frame->fieldList().size() > 1) return TagLibStringToQString(frame->fieldList()[1]);
  }
  else if (tag.vorbis_comment) {
    const TagLib::Ogg::FieldListMap &map = tag.vorbis_comment->fieldListMap();
    if (map.contains(kVorbisComment_LyricsTranslation) && !map[kVorbisComment_LyricsTranslation].isEmpty()) return TagLibStringToQString(map[kVorbisComment_LyricsTranslation].front());
  }
  else if (tag.ape) {
    const TagLib::APE::ItemListMap &map = tag.ape->itemListMap();
    if (map.contains(kAPE_LyricsTranslation)) return TagLibStringToQString(map[kAPE_LyricsTranslation].toString());
  }
  else if (tag.mp4) {
    const TagLib::MP4::Item item = tag.mp4->item(kMP4_LyricsTranslation);
    if (item.isValid() && !item.toStringList().isEmpty()) return TagLibStringToQString(item.toStringList().front());
  }
  else if (tag.asf) {
    const TagLib::ASF::AttributeList attributes = tag.asf->attribute(kASF_LyricsTranslation);
    if (!attributes.isEmpty()) return TagLibStringToQString(attributes.front().toString());
  }

  return QString();

}

void TaggerTagLib::SetLyricsTranslation(const LyricsTranslationTag &tag, const QString &translation) const {

  const TagLib::String value = QStringToTagLibString(translation);
  if (tag.id3v2) SetUserTextFrame(QLatin1String(kID3v2_LyricsTranslation), translation, tag.id3v2);
  else if (tag.vorbis_comment) tag.vorbis_comment->addField(kVorbisComment_LyricsTranslation, value, true);
  else if (tag.ape) tag.ape->setItem(kAPE_LyricsTranslation, TagLib::APE::Item(kAPE_LyricsTranslation, TagLib::StringList(value)));
  else if (tag.mp4) tag.mp4->setItem(kMP4_LyricsTranslation, TagLib::StringList(value));
  else if (tag.asf) tag.asf->setAttribute(kASF_LyricsTranslation, TagLib::ASF::Attribute(value));

}

TaggerResult TaggerTagLib::LoadSongLyricsTranslation(const QString &filename, QString &translation) const {

  translation.clear();

  if (filename.isEmpty()) {
    return TaggerResult::ErrorCode::FilenameMissing;
  }

  if (!QFile::exists(filename)) {
    return TaggerResult::ErrorCode::FileDoesNotExist;
  }

  ScopedPtr<TagLib::IOStream> stream(factory_->GetReadOnlyStream(filename));
  ScopedPtr<TagLib::FileRef> fileref(factory_->GetFileRef(&*stream));
  if (!fileref || fileref->isNull()) {
    qLog(Error) << "TagLib could not open file" << filename;
    return TaggerResult::ErrorCode::FileOpenError;
  }

  translation = LyricsTranslation(FindLyricsTranslationTag(fileref->file(), false));

  return TaggerResult::ErrorCode::Success;

}

TaggerResult TaggerTagLib::SaveSongLyricsTranslation(const QString &filename, const QString &translation) const {

  // The file is not written when it already has the translation.
  QString file_translation;
  const TaggerResult load_result = LoadSongLyricsTranslation(filename, file_translation);
  if (!load_result.success() || file_translation == translation) {
    return load_result;
  }

  qLog(Debug) << "Saving lyrics translation to" << filename;

  FileWriteGuard write_guard(filename);
  if (!write_guard.Init()) {
    return TaggerResult::ErrorCode::FileOpenError;
  }

  ScopedPtr<TagLib::IOStream> stream(factory_->GetReadWriteStream(write_guard.working_filename()));
  ScopedPtr<TagLib::FileRef> fileref(factory_->GetFileRef(&*stream));
  if (!fileref || fileref->isNull()) {
    qLog(Error) << "TagLib could not open file" << write_guard.working_filename();
    return TaggerResult::ErrorCode::FileOpenError;
  }

  const LyricsTranslationTag tag = FindLyricsTranslationTag(fileref->file(), true);
  if (!tag.valid()) {
    qLog(Error) << "Unsupported file for saving lyrics translation for" << filename;
    return TaggerResult::ErrorCode::Unsupported;
  }
  SetLyricsTranslation(tag, translation);

  const bool saved = SaveFile(&*fileref);
  if (!saved) {
    qLog(Error) << "TagLib hasn't been able to save file" << write_guard.working_filename();
  }

  fileref.reset();
  const bool success = CloseWriteStream(&*stream) && saved;
  stream.reset();
  if (success && !write_guard.Commit()) {
    qLog(Error) << "Failed to write edited file back to" << filename;
    return TaggerResult::ErrorCode::FileSaveError;
  }

  return success ? TaggerResult::ErrorCode::Success : TaggerResult::ErrorCode::FileSaveError;

}

TagLib::String TaggerTagLib::TagLibStringListToSlashSeparatedString(const TagLib::StringList &taglib_string_list, const uint begin_index) {

  TagLib::String result_string;
  for (uint i = begin_index; i < taglib_string_list.size(); ++i) {
    const TagLib::String &taglib_string = taglib_string_list[i];
    if (!result_string.isEmpty()) {
      result_string += '/';
    }
    result_string += taglib_string;
  }

  return result_string;

}
