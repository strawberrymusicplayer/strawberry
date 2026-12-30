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

#include <limits>

#include "gtest_include.h"

#include <QtGlobal>
#include <QList>
#include <QVariantMap>
#include <QString>
#include <QDateTime>

#include "constants/timeconstants.h"
#include "core/song.h"
#include "engine/enginebase.h"
#include "mpris2/mpris2.h"

using namespace Qt::Literals::StringLiterals;

namespace {

constexpr qint64 kLengthNanosec = 180 * kNsecPerSec;

// Regression test: the position was rounded down to whole seconds, so at 10.9 seconds, seeking forward by half a second went to 10 seconds.
TEST(Mpris2Test, SeekPositionIsNotRoundedToSeconds) {

  EXPECT_EQ(10'400'000'000ULL, Mpris2::SeekPositionNanosec(10'900'000'000LL, kLengthNanosec, -500'000LL));
  EXPECT_EQ(11'400'000'000ULL, Mpris2::SeekPositionNanosec(10'900'000'000LL, kLengthNanosec, 500'000LL));
  EXPECT_EQ(10'900'001'000ULL, Mpris2::SeekPositionNanosec(10'900'000'000LL, kLengthNanosec, 1LL));

}

TEST(Mpris2Test, SeekPositionIsLimitedToTheSong) {

  // Seeking back before the start seeks to the start, and seeking forward past the end seeks to the end.
  EXPECT_EQ(0ULL, Mpris2::SeekPositionNanosec(10'900'000'000LL, kLengthNanosec, -11 * kUsecPerSec));
  EXPECT_EQ(static_cast<quint64>(kLengthNanosec), Mpris2::SeekPositionNanosec(10'900'000'000LL, kLengthNanosec, 200 * kUsecPerSec));

  // The offset comes from a D-Bus client, the largest offsets don't overflow.
  EXPECT_EQ(static_cast<quint64>(kLengthNanosec), Mpris2::SeekPositionNanosec(10'900'000'000LL, kLengthNanosec, std::numeric_limits<qint64>::max()));
  EXPECT_EQ(0ULL, Mpris2::SeekPositionNanosec(10'900'000'000LL, kLengthNanosec, std::numeric_limits<qint64>::min()));

}

// Regression test: seeking was reported as possible when playback was stopped, but the engine has no song to seek in then, and the change wasn't notified.
TEST(Mpris2Test, CanOnlySeekWhilePlayingOrPaused) {

  EXPECT_TRUE(Mpris2::CanSeek(EngineBase::State::Playing, true, kLengthNanosec));
  EXPECT_TRUE(Mpris2::CanSeek(EngineBase::State::Paused, true, kLengthNanosec));
  EXPECT_FALSE(Mpris2::CanSeek(EngineBase::State::Idle, true, kLengthNanosec));
  EXPECT_FALSE(Mpris2::CanSeek(EngineBase::State::Empty, true, kLengthNanosec));
  EXPECT_FALSE(Mpris2::CanSeek(EngineBase::State::Error, true, kLengthNanosec));

}

// Regression test: seeking was reported as not possible for the songs of streaming services, like Tidal and Qobuz, which have a length and can be seeked, like with the seek slider.
// Radio streams have no length, the player doesn't seek in them.
TEST(Mpris2Test, CanSeekInSongsWithLength) {

  EXPECT_TRUE(Mpris2::CanSeek(EngineBase::State::Playing, true, kLengthNanosec));
  EXPECT_FALSE(Mpris2::CanSeek(EngineBase::State::Playing, true, 0));
  EXPECT_FALSE(Mpris2::CanSeek(EngineBase::State::Playing, true, -1));

  // Seeking can be disabled for the playlist item.
  EXPECT_FALSE(Mpris2::CanSeek(EngineBase::State::Playing, false, kLengthNanosec));

}

// Regression test: a song without a creation date, like the songs of Tidal and radio streams, was reported as created in 1970.
TEST(Mpris2Test, UnknownDatesAreNotInMetadata) {

  const QList<qint64> unknown_dates = QList<qint64>() << -1 << 0;
  for (const qint64 unknown_date : unknown_dates) {
    Song song(Song::Source::Tidal);
    song.set_ctime(unknown_date);
    song.set_lastplayed(unknown_date);
    QVariantMap metadata;
    song.ToXesam(metadata);
    EXPECT_FALSE(metadata.contains(u"xesam:contentCreated"_s));
    EXPECT_FALSE(metadata.contains(u"xesam:lastUsed"_s));
  }

  constexpr qint64 kDate = 1700000000;
  Song song(Song::Source::Collection);
  song.set_ctime(kDate);
  QVariantMap metadata;
  song.ToXesam(metadata);
  EXPECT_EQ(QDateTime::fromSecsSinceEpoch(kDate).toString(Qt::ISODate), metadata.value(u"xesam:contentCreated"_s).toString());

}

}  // namespace
