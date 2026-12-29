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

#include "config.h"

#include "gtest_include.h"

#include <cstring>

#include <libmtp.h>

#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QUrl>

#include "includes/scoped_ptr.h"
#include "constants/timeconstants.h"
#include "core/song.h"

using namespace Qt::Literals::StringLiterals;

namespace {

using MtpTrackPtr = ScopedPtr<LIBMTP_track_t, decltype(&LIBMTP_destroy_track_t)>;

MtpTrackPtr TrackWithFile(const LIBMTP_filetype_t filetype, const QString &filename) {

  MtpTrackPtr track(LIBMTP_new_track_t(), &LIBMTP_destroy_track_t);
  track->title = strdup("Title");
  track->filename = strdup(filename.toUtf8().constData());
  track->filetype = filetype;
  return track;

}

// Regression test: ASF files and files without an own MTP type were not recognized when they were read back from the device, so they were missing in the device collection, and FLAC files were read as Ogg FLAC.
TEST(SongMTPTest, FiletypeIsKept) {

  using FiletypeAndFilename = QPair<Song::FileType, QString>;
  const QList<FiletypeAndFilename> files = QList<FiletypeAndFilename>() << FiletypeAndFilename(Song::FileType::WAV, u"song.wav"_s)
                                                                        << FiletypeAndFilename(Song::FileType::FLAC, u"song.flac"_s)
                                                                        << FiletypeAndFilename(Song::FileType::OggVorbis, u"song.ogg"_s)
                                                                        << FiletypeAndFilename(Song::FileType::OggOpus, u"song.opus"_s)
                                                                        << FiletypeAndFilename(Song::FileType::WavPack, u"song.wv"_s)
                                                                        << FiletypeAndFilename(Song::FileType::AIFF, u"song.aiff"_s)
                                                                        << FiletypeAndFilename(Song::FileType::MPEG, u"song.mp3"_s)
                                                                        << FiletypeAndFilename(Song::FileType::MP4, u"song.m4a"_s)
                                                                        << FiletypeAndFilename(Song::FileType::ASF, u"song.wma"_s);

  for (const FiletypeAndFilename &file : files) {
    SCOPED_TRACE(file.second.toStdString());

    Song song(Song::Source::Collection);
    song.set_title(u"Title"_s);
    song.set_url(QUrl::fromLocalFile(u"/music/"_s + file.second));
    song.set_basefilename(file.second);
    song.set_filetype(file.first);

    MtpTrackPtr track(LIBMTP_new_track_t(), &LIBMTP_destroy_track_t);
    ASSERT_TRUE(track);
    song.ToMTP(&*track);

    Song song_on_device(Song::Source::Device);
    song_on_device.InitFromMTP(&*track, u"device"_s);
    EXPECT_TRUE(song_on_device.is_valid());
    EXPECT_EQ(file.first, song_on_device.filetype());
  }

}

// Windows Media Audio has its own MTP type, ASF is also used for videos.
TEST(SongMTPTest, WindowsMediaIsSentAsWMA) {

  Song song(Song::Source::Collection);
  song.set_filetype(Song::FileType::ASF);

  MtpTrackPtr track(LIBMTP_new_track_t(), &LIBMTP_destroy_track_t);
  ASSERT_TRUE(track);
  song.ToMTP(&*track);
  EXPECT_EQ(LIBMTP_FILETYPE_WMA, track->filetype);

}

TEST(SongMTPTest, UnknownFilesAreNotValid) {

  // Songs which were sent as ASF before are still recognized.
  Song asf_song(Song::Source::Device);
  asf_song.InitFromMTP(&*TrackWithFile(LIBMTP_FILETYPE_ASF, u"song.wma"_s), u"device"_s);
  EXPECT_TRUE(asf_song.is_valid());
  EXPECT_EQ(Song::FileType::ASF, asf_song.filetype());

  for (const QString &filename : QStringList{QString(), u"song"_s, u"notes.txt"_s}) {
    SCOPED_TRACE(filename.toStdString());
    Song song(Song::Source::Device);
    song.InitFromMTP(&*TrackWithFile(LIBMTP_FILETYPE_UNDEF_AUDIO, filename), u"device"_s);
    EXPECT_FALSE(song.is_valid());
  }

  Song video(Song::Source::Device);
  video.InitFromMTP(&*TrackWithFile(LIBMTP_FILETYPE_WMV, u"video.wmv"_s), u"device"_s);
  EXPECT_FALSE(video.is_valid());

}

// Regression test: the bitrate was sent in kbps instead of bits per second, and bitrates in bits per second were read as kbps.
TEST(SongMTPTest, TrackNumberBitrateAndSampleRate) {

  Song song(Song::Source::Collection);
  song.set_filetype(Song::FileType::MPEG);
  song.set_track(5);
  song.set_bitrate(320);
  song.set_samplerate(44100);

  MtpTrackPtr track(LIBMTP_new_track_t(), &LIBMTP_destroy_track_t);
  ASSERT_TRUE(track);
  song.ToMTP(&*track);
  EXPECT_EQ(5, track->tracknumber);
  EXPECT_EQ(320000U, track->bitrate);
  EXPECT_EQ(44100U, track->samplerate);

  Song song_on_device(Song::Source::Device);
  song_on_device.InitFromMTP(&*track, u"device"_s);
  EXPECT_EQ(5, song_on_device.track());
  EXPECT_EQ(320, song_on_device.bitrate());
  EXPECT_EQ(44100, song_on_device.samplerate());

}

// Regression test: an unset track number was sent as track 65535, and an unset bitrate and sample rate as 4294967295.
TEST(SongMTPTest, UnsetTrackNumberBitrateAndSampleRate) {

  Song song(Song::Source::Collection);
  song.set_filetype(Song::FileType::MPEG);

  MtpTrackPtr track(LIBMTP_new_track_t(), &LIBMTP_destroy_track_t);
  ASSERT_TRUE(track);
  song.ToMTP(&*track);
  EXPECT_EQ(0, track->tracknumber);
  EXPECT_EQ(0U, track->bitrate);
  EXPECT_EQ(0U, track->samplerate);

  Song song_on_device(Song::Source::Device);
  song_on_device.InitFromMTP(&*track, u"device"_s);
  EXPECT_EQ(-1, song_on_device.track());
  EXPECT_EQ(-1, song_on_device.bitrate());
  EXPECT_EQ(-1, song_on_device.samplerate());

}

// The values which were sent before are still on the devices.
TEST(SongMTPTest, TracksSentBefore) {

  MtpTrackPtr track = TrackWithFile(LIBMTP_FILETYPE_MP3, u"song.mp3"_s);
  track->tracknumber = 65535;
  track->bitrate = 320;

  Song song(Song::Source::Device);
  song.InitFromMTP(&*track, u"device"_s);
  EXPECT_EQ(-1, song.track());
  EXPECT_EQ(320, song.bitrate());

}

// Regression test: bitrates below 8 kbps were read as kbps, and bitrates in kbps above 8000 kbps, which were sent before, were read as bits per second.
TEST(SongMTPTest, BitrateIsReadWithTheAverageBitrate) {

  // A one hour audio book at 6 kbps with a cover.
  Song song(Song::Source::Collection);
  song.set_filetype(Song::FileType::OggOpus);
  song.set_bitrate(6);
  song.set_length_nanosec(3600LL * kNsecPerSec);
  song.set_filesize(3600LL * 6000 / 8 + 500000);

  MtpTrackPtr track(LIBMTP_new_track_t(), &LIBMTP_destroy_track_t);
  ASSERT_TRUE(track);
  song.ToMTP(&*track);
  EXPECT_EQ(6000U, track->bitrate);

  Song song_on_device(Song::Source::Device);
  song_on_device.InitFromMTP(&*track, u"device"_s);
  EXPECT_EQ(6, song_on_device.bitrate());

  // A 24 bit 192 kHz WAV file of 3 minutes sent before, with the bitrate in kbps.
  MtpTrackPtr wav_track = TrackWithFile(LIBMTP_FILETYPE_WAV, u"song.wav"_s);
  wav_track->bitrate = 9216;
  wav_track->duration = 180000;
  wav_track->filesize = 180ULL * 9216000 / 8;

  Song wav_song(Song::Source::Device);
  wav_song.InitFromMTP(&*wav_track, u"device"_s);
  EXPECT_EQ(9216, wav_song.bitrate());

  // The same in bits per second.
  wav_track->bitrate = 9216000;
  Song wav_song_in_bits_per_second(Song::Source::Device);
  wav_song_in_bits_per_second.InitFromMTP(&*wav_track, u"device"_s);
  EXPECT_EQ(9216, wav_song_in_bits_per_second.bitrate());

}

}  // namespace
