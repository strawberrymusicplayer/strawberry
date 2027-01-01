/*
 * Strawberry Music Player
 * Copyright 2026-2027, Jonas Kvinge <jonas@jkvinge.net>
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

#include <utility>

#include "gtest_include.h"

#include <QList>
#include <QString>
#include <QStringList>
#include <QRegularExpression>
#include <QRegularExpressionMatch>

#include "includes/scoped_ptr.h"
#include "core/song.h"
#include "constants/timeconstants.h"
#include "filterparser/filterparser.h"
#include "filterparser/filtertree.h"

using namespace Qt::Literals::StringLiterals;

// clazy:excludeall=non-pod-global-static

namespace {

Song SongWithTitle(const QString &title) {

  Song song;
  song.set_title(title);
  return song;

}

bool Accepts(const QString &filter, const Song &song) {

  const ScopedPtr<FilterTree> tree(FilterParser(filter).parse());
  return tree->accept(song);

}

// Regression test: the fields in the tooltip were a separate list, which did not have the sort fields, and the example value was not italic.
TEST(FilterParserTest, ToolTipListsAllFields) {

  const QString tooltip = FilterParser::ToolTip();

  static const QRegularExpression fields_regex(u"Available fields: </span><span style=\"font-style:italic;\">([^<]*)</span>"_s);
  const QRegularExpressionMatch fields_match = fields_regex.match(tooltip);
  ASSERT_TRUE(fields_match.hasMatch());
  const QStringList fields = fields_match.captured(1).split(u", "_s);
  const QStringList expected_fields = QStringList() << u"album"_s << u"albumartist"_s << u"albumartistsort"_s << u"albumsort"_s << u"artist"_s << u"artistsort"_s << u"bitdepth"_s << u"bitrate"_s << u"comment"_s << u"compilation"_s << u"composer"_s << u"composersort"_s << u"disc"_s << u"filename"_s << u"filetype"_s << u"genre"_s << u"grouping"_s << u"length"_s << u"originalyear"_s << u"performer"_s << u"performersort"_s << u"playcount"_s << u"rating"_s << u"samplerate"_s << u"skipcount"_s << u"title"_s << u"titlesort"_s << u"track"_s << u"url"_s << u"year"_s;
  EXPECT_EQ(expected_fields, fields);

  EXPECT_FALSE(tooltip.contains("font-weight:italic"_L1));
  EXPECT_TRUE(tooltip.contains("<span style=\"font-style:italic;\">4</span>"_L1));

}

TEST(FilterParserTest, QuoteValueEscapesBackslashesAndQuotes) {

  EXPECT_EQ(u"\"Title\""_s, FilterParser::QuoteValue(u"Title"_s));
  EXPECT_EQ(u"\"12\\\" Mix\""_s, FilterParser::QuoteValue(u"12\" Mix"_s));
  EXPECT_EQ(u"\"AC\\\\DC\""_s, FilterParser::QuoteValue(u"AC\\DC"_s));

}

TEST(FilterParserTest, QuotedValueWithEscapedQuote) {

  // title:"12\" Mix"
  EXPECT_TRUE(Accepts(u"title:\"12\\\" Mix\""_s, SongWithTitle(u"12\" Mix"_s)));
  EXPECT_FALSE(Accepts(u"title:\"12\\\" Mix\""_s, SongWithTitle(u"12 Mix"_s)));

}

TEST(FilterParserTest, QuotedValueWithEscapedBackslash) {

  // title:"AC\\DC"
  EXPECT_TRUE(Accepts(u"title:\"AC\\\\DC\""_s, SongWithTitle(u"AC\\DC"_s)));

}

TEST(FilterParserTest, QuotedValueKeepsUnescapedBackslash) {

  // title:"AC\DC", a backslash that doesn't escape a quote or backslash is kept as it is.
  EXPECT_TRUE(Accepts(u"title:\"AC\\DC\""_s, SongWithTitle(u"AC\\DC"_s)));

}

TEST(FilterParserTest, QuoteValueRoundTrip) {

  const QString title = u"A \"quoted\" \\ title\\"_s;
  EXPECT_TRUE(Accepts(u"title:"_s + FilterParser::QuoteValue(title), SongWithTitle(title)));
  EXPECT_FALSE(Accepts(u"title:"_s + FilterParser::QuoteValue(title), SongWithTitle(u"A quoted title"_s)));

}

// The search for an artist and album, like when showing a song from the playlist in the collection.
TEST(FilterParserTest, QuoteValueArtistAndAlbum) {

  const auto song = [](const QString &artist, const QString &album) {
    Song artist_album_song;
    artist_album_song.set_artist(artist);
    artist_album_song.set_album(album);
    return artist_album_song;
  };
  const auto filter = [](const QString &artist, const QString &album) {
    return QString(u"artist:"_s + FilterParser::QuoteValue(artist) + u" album:"_s + FilterParser::QuoteValue(album));
  };

  EXPECT_TRUE(Accepts(filter(u"Simon (and) Garfunkel"_s, u"Live - OR \"Not\""_s), song(u"Simon (and) Garfunkel"_s, u"Live - OR \"Not\""_s)));
  // All the words have to be in the same field.
  EXPECT_FALSE(Accepts(filter(u"Pink Floyd"_s, u"The Wall"_s), song(u"Pink"_s, u"The Wall Floyd"_s)));
  // An empty value is ignored, the other field is still searched.
  EXPECT_TRUE(Accepts(filter(QString(), u"The Wall"_s), song(u"Pink Floyd"_s, u"The Wall"_s)));
  EXPECT_FALSE(Accepts(filter(QString(), u"The Wall"_s), song(u"Pink Floyd"_s, u"Animals"_s)));
  EXPECT_TRUE(Accepts(filter(u"Pink Floyd"_s, QString()), song(u"Pink Floyd"_s, u"Animals"_s)));

  // Without quotes, only the first word is searched for in the field, and the album is searched for as the artist when the artist is empty.
  EXPECT_TRUE(Accepts(u"artist:Pink Floyd album:The Wall"_s, song(u"Pink"_s, u"The Wall Floyd"_s)));
  EXPECT_FALSE(Accepts(u"artist: album:Animals"_s, song(u"Pink Floyd"_s, u"Animals"_s)));

}

TEST(FilterParserTest, QuotedValueWithoutEscapes) {

  EXPECT_TRUE(Accepts(u"title:\"foo bar\""_s, SongWithTitle(u"Foo Bar"_s)));
  EXPECT_FALSE(Accepts(u"title:\"foo bar\""_s, SongWithTitle(u"Foo"_s)));

}

Song SongWithArtist(const QString &artist) {
  Song song;
  song.set_artist(artist);
  return song;
}

TEST(FilterParserTest, HyphenInsideTermIsPartOfValue) {
  EXPECT_TRUE(Accepts(u"blink-182"_s, SongWithArtist(u"blink-182"_s)));
  EXPECT_TRUE(Accepts(u"artist:blink-182"_s, SongWithArtist(u"blink-182"_s)));
  EXPECT_FALSE(Accepts(u"blink-182"_s, SongWithArtist(u"blink"_s)));
  EXPECT_FALSE(Accepts(u"artist:blink-182"_s, SongWithArtist(u"blink"_s)));
}

TEST(FilterParserTest, HyphenAtStartOfTermNegates) {
  EXPECT_TRUE(Accepts(u"-foo"_s, SongWithTitle(u"Bar"_s)));
  EXPECT_FALSE(Accepts(u"-foo"_s, SongWithTitle(u"Foo"_s)));
  EXPECT_TRUE(Accepts(u"bar -foo"_s, SongWithTitle(u"Bar"_s)));
  EXPECT_FALSE(Accepts(u"bar -foo"_s, SongWithTitle(u"Bar Foo"_s)));
  EXPECT_FALSE(Accepts(u"bar (-foo)"_s, SongWithTitle(u"Bar Foo"_s)));
  EXPECT_FALSE(Accepts(u"bar OR-foo"_s, SongWithTitle(u"Foo"_s)));
  EXPECT_TRUE(Accepts(u"bar OR-foo"_s, SongWithTitle(u"Baz"_s)));
}

// Regression test: a word with a colon was taken as a column and the value, and when the column was unknown, only the value was searched for, so "12:30" found every song with "30".
TEST(FilterParserTest, UnknownColumnIsPartOfValue) {
  EXPECT_TRUE(Accepts(u"12:30"_s, SongWithTitle(u"Live at 12:30"_s)));
  EXPECT_FALSE(Accepts(u"12:30"_s, SongWithTitle(u"30 Seconds"_s)));
  EXPECT_TRUE(Accepts(u"re:zero"_s, SongWithTitle(u"Re:Zero Theme"_s)));
  EXPECT_FALSE(Accepts(u"re:zero"_s, SongWithTitle(u"Zero"_s)));
  // With a space after the colon, the words are searched for, like other words.
  EXPECT_TRUE(Accepts(u"re: zero"_s, SongWithTitle(u"Re: Zero"_s)));
  EXPECT_FALSE(Accepts(u"re: zero"_s, SongWithTitle(u"Zero"_s)));
  // A word ending with a colon is searched for too.
  EXPECT_FALSE(Accepts(u"foo:"_s, SongWithTitle(u"Bar"_s)));
  // Known columns are still columns, also in upper case, and with a space after the colon.
  EXPECT_TRUE(Accepts(u"TITLE:zero"_s, SongWithTitle(u"Zero"_s)));
  EXPECT_TRUE(Accepts(u"title: zero"_s, SongWithTitle(u"Zero"_s)));
  EXPECT_FALSE(Accepts(u"artist:zero"_s, SongWithTitle(u"Zero"_s)));
}

Song SongWithYears(const int year, const int originalyear) {
  Song song;
  song.set_year(year);
  song.set_originalyear(originalyear);
  return song;
}

TEST(FilterParserTest, OriginalYear) {
  EXPECT_TRUE(Accepts(u"originalyear:1971"_s, SongWithYears(2011, 1971)));
  EXPECT_FALSE(Accepts(u"originalyear:2011"_s, SongWithYears(2011, 1971)));
  EXPECT_FALSE(Accepts(u"year:1971"_s, SongWithYears(2011, 1971)));
  // Without an original year, it's the year.
  EXPECT_TRUE(Accepts(u"originalyear:2011"_s, SongWithYears(2011, -1)));
}

TEST(FilterParserTest, UnknownYear) {
  // "Search for this" uses this for the songs without a year, which have year -1 or 0.
  EXPECT_TRUE(Accepts(u"year:<=0"_s, SongWithYears(-1, -1)));
  EXPECT_TRUE(Accepts(u"year:<=0"_s, SongWithYears(0, -1)));
  EXPECT_FALSE(Accepts(u"year:<=0"_s, SongWithYears(2011, -1)));
  EXPECT_TRUE(Accepts(u"originalyear:<=0"_s, SongWithYears(-1, -1)));
  EXPECT_FALSE(Accepts(u"originalyear:<=0"_s, SongWithYears(-1, 1971)));
}

Song SongWithRating(const float rating) {
  Song song;
  song.set_rating(rating);
  return song;
}

TEST(FilterParserTest, Rating) {
  EXPECT_TRUE(Accepts(u"rating:4"_s, SongWithRating(0.8F)));
  EXPECT_FALSE(Accepts(u"rating:4"_s, SongWithRating(0.9F)));
  EXPECT_TRUE(Accepts(u"rating:>=4"_s, SongWithRating(0.9F)));
  EXPECT_FALSE(Accepts(u"rating:>=4"_s, SongWithRating(0.6F)));
}

// Regression test: clearing the rating saves it as 0 instead of -1, which "rating:0" didn't match, and "rating:>0" matched.
TEST(FilterParserTest, ClearedRatingIsNotRated) {

  for (const float rating : {-1.0F, 0.0F}) {
    SCOPED_TRACE(rating);
    EXPECT_TRUE(Accepts(u"rating:0"_s, SongWithRating(rating)));
    EXPECT_TRUE(Accepts(u"rating:=0"_s, SongWithRating(rating)));
    EXPECT_TRUE(Accepts(u"rating:f0"_s, SongWithRating(rating)));
    EXPECT_TRUE(Accepts(u"rating:<=0"_s, SongWithRating(rating)));
    EXPECT_TRUE(Accepts(u"rating:<1"_s, SongWithRating(rating)));
    EXPECT_FALSE(Accepts(u"rating:>0"_s, SongWithRating(rating)));
    EXPECT_FALSE(Accepts(u"rating:!=0"_s, SongWithRating(rating)));
  }

  EXPECT_FALSE(Accepts(u"rating:0"_s, SongWithRating(0.1F)));
  EXPECT_TRUE(Accepts(u"rating:>0"_s, SongWithRating(0.1F)));
  EXPECT_TRUE(Accepts(u"rating:!=0"_s, SongWithRating(0.1F)));

}

// Regression test: only the equal and not equal operators rounded the rating to half stars, so "rating:>=4" didn't match a rating of 0.78, which is shown with 4 stars and matched by "rating:4".
TEST(FilterParserTest, RatingIsComparedInHalfStars) {

  for (int song_half_stars = 0; song_half_stars <= 10; ++song_half_stars) {
    for (const float offset : {-0.02F, 0.0F, 0.02F, 0.04F}) {
      const float rating = static_cast<float>(song_half_stars) / 10.0F + offset;
      if (rating > 1.0F) continue;
      SCOPED_TRACE(rating);
      const Song song = SongWithRating(rating);
      for (int half_stars = 0; half_stars <= 10; ++half_stars) {
        const QString stars = QString::number(half_stars / 2.0);
        SCOPED_TRACE(stars.toStdString());
        EXPECT_EQ(song_half_stars == half_stars, Accepts(u"rating:"_s + stars, song));
        EXPECT_EQ(song_half_stars == half_stars, Accepts(u"rating:="_s + stars, song));
        EXPECT_EQ(song_half_stars != half_stars, Accepts(u"rating:!="_s + stars, song));
        EXPECT_EQ(song_half_stars > half_stars, Accepts(u"rating:>"_s + stars, song));
        EXPECT_EQ(song_half_stars >= half_stars, Accepts(u"rating:>="_s + stars, song));
        EXPECT_EQ(song_half_stars < half_stars, Accepts(u"rating:<"_s + stars, song));
        EXPECT_EQ(song_half_stars <= half_stars, Accepts(u"rating:<="_s + stars, song));
      }
    }
  }

}

// Regression test: the value was converted to lower case, which makes two characters of "İ", so it didn't match itself.
TEST(FilterParserTest, ValueMatchesInAnyCase) {

  for (const QString &filter : {u"İstanbul"_s, u"İSTANBUL"_s, u"title:İstanbul"_s, u"title:=\"İstanbul\""_s}) {
    SCOPED_TRACE(filter.toStdString());
    EXPECT_TRUE(Accepts(filter, SongWithTitle(u"İstanbul"_s)));
    EXPECT_FALSE(Accepts(filter, SongWithTitle(u"Ankara"_s)));
  }
  EXPECT_FALSE(Accepts(u"title:!=İstanbul"_s, SongWithTitle(u"İstanbul"_s)));
  EXPECT_FALSE(Accepts(u"-İstanbul"_s, SongWithTitle(u"İstanbul"_s)));

  for (const QString &filter : {u"ÆRLIG"_s, u"ærlig"_s, u"title:Ærlig"_s, u"TITLE:=ÆRLIG"_s}) {
    SCOPED_TRACE(filter.toStdString());
    EXPECT_TRUE(Accepts(filter, SongWithTitle(u"Ærlig"_s)));
    EXPECT_TRUE(Accepts(filter, SongWithTitle(u"ÆRLIG"_s)));
  }

  EXPECT_TRUE(Accepts(u"rating:>F0.5"_s, SongWithRating(0.8F)));
  EXPECT_FALSE(Accepts(u"rating:>F0.9"_s, SongWithRating(0.8F)));

}

TEST(FilterParserTest, HalfStarRating) {
  EXPECT_TRUE(Accepts(u"rating:4.5"_s, SongWithRating(0.9F)));
  EXPECT_FALSE(Accepts(u"rating:4.5"_s, SongWithRating(0.8F)));
  // A half star rating isn't the rating of songs which aren't rated.
  EXPECT_FALSE(Accepts(u"rating:4.5"_s, SongWithRating(-1.0F)));
  EXPECT_TRUE(Accepts(u"rating:>=4.5"_s, SongWithRating(0.9F)));
  EXPECT_TRUE(Accepts(u"rating:>=4.5"_s, SongWithRating(1.0F)));
  EXPECT_FALSE(Accepts(u"rating:>=4.5"_s, SongWithRating(0.8F)));
  EXPECT_FALSE(Accepts(u"rating:>=4.5"_s, SongWithRating(-1.0F)));
  EXPECT_TRUE(Accepts(u"rating:<0.5"_s, SongWithRating(-1.0F)));
  EXPECT_FALSE(Accepts(u"rating:<0.5"_s, SongWithRating(0.2F)));
}

Song SongWithLength(const qint64 length_nanosec) {
  Song song;
  song.set_length_nanosec(length_nanosec);
  return song;
}

TEST(FilterParserTest, LengthMatchesShownLength) {

  // 3:45.6 is shown as 3:45.
  const Song song = SongWithLength((225 * kNsecPerSec) + (600 * kNsecPerMsec));
  EXPECT_TRUE(Accepts(u"length:3:45"_s, song));
  EXPECT_TRUE(Accepts(u"length:=225"_s, song));
  EXPECT_FALSE(Accepts(u"length:3:46"_s, song));
  EXPECT_FALSE(Accepts(u"length:!=3:45"_s, song));

}

TEST(FilterParserTest, LengthComparisons) {

  const Song song = SongWithLength((225 * kNsecPerSec) + (600 * kNsecPerMsec));
  EXPECT_TRUE(Accepts(u"length:>=3:45"_s, song));
  EXPECT_TRUE(Accepts(u"length:<=3:45"_s, song));
  EXPECT_FALSE(Accepts(u"length:>3:45"_s, song));
  EXPECT_FALSE(Accepts(u"length:<3:45"_s, song));
  EXPECT_TRUE(Accepts(u"length:<3:46"_s, song));
  EXPECT_TRUE(Accepts(u"length:>3:44"_s, song));
  EXPECT_TRUE(Accepts(u"length:<1:00:00"_s, song));

}

TEST(FilterParserTest, UnknownLength) {

  // An unknown length is -1, which is shown as an empty length, it's not 0.
  const Song song = SongWithLength(-1);
  EXPECT_FALSE(Accepts(u"length:0"_s, song));
  EXPECT_FALSE(Accepts(u"length:0:00"_s, song));
  EXPECT_TRUE(Accepts(u"length:<0"_s, song));
  EXPECT_TRUE(Accepts(u"length:0"_s, SongWithLength(500 * kNsecPerMsec)));

}

// Regression test: a '!' without '=' had no operator, so "year:!2000" matched the songs from 2000 instead of leaving them out.
TEST(FilterParserTest, ExclamationMarkIsNotEqual) {

  EXPECT_FALSE(Accepts(u"year:!2000"_s, SongWithYears(2000, -1)));
  EXPECT_TRUE(Accepts(u"year:!2000"_s, SongWithYears(2011, -1)));
  EXPECT_FALSE(Accepts(u"length:!3:45"_s, SongWithLength(225 * kNsecPerSec)));
  EXPECT_FALSE(Accepts(u"rating:!4"_s, SongWithRating(0.8F)));
  EXPECT_FALSE(Accepts(u"title:!live"_s, SongWithTitle(u"Live"_s)));
  EXPECT_TRUE(Accepts(u"title:!live"_s, SongWithTitle(u"Studio"_s)));

  // The other operators starting with '!' and '=' are unchanged.
  EXPECT_FALSE(Accepts(u"year:!=2000"_s, SongWithYears(2000, -1)));
  EXPECT_TRUE(Accepts(u"year:=2000"_s, SongWithYears(2000, -1)));

}

// Regression test: "nan" and floats which are too large were compared as ratings, and converting them to an integer is undefined.
TEST(FilterParserTest, RatingOutOfRangeIsNotCompared) {

  for (const QString &value : {u"nan"_s, u"fnan"_s, u"nanf"_s, u"inf"_s, u"f1e30"_s, u"f-1e30"_s, u"f1.1"_s, u"f-1.1"_s, u"5.1"_s}) {
    SCOPED_TRACE(value.toStdString());
    for (const QString &filter_operator : {QString(), u"="_s, u"!="_s, u">"_s, u"<"_s}) {
      SCOPED_TRACE(filter_operator.toStdString());
      const QString filter = u"rating:"_s + filter_operator + value;
      EXPECT_FALSE(Accepts(filter, SongWithRating(0.8F)));
      EXPECT_FALSE(Accepts(filter, SongWithRating(-1.0F)));
      // It's searched for as text instead.
      EXPECT_TRUE(Accepts(filter, SongWithTitle(value)));
    }
  }

  EXPECT_TRUE(Accepts(u"rating:f1"_s, SongWithRating(1.0F)));
  EXPECT_TRUE(Accepts(u"rating:5"_s, SongWithRating(1.0F)));
  EXPECT_TRUE(Accepts(u"rating:f-1"_s, SongWithRating(-1.0F)));

}

// Regression test: a rating which is not a rating was compared as not rated, so "rating:6" and "rating:abc" matched the songs which are not rated, and "rating:>7" matched all rated songs.
TEST(FilterParserTest, InvalidRatingIsNotCompared) {

  EXPECT_FALSE(Accepts(u"rating:6"_s, SongWithRating(-1.0F)));
  EXPECT_FALSE(Accepts(u"rating:abc"_s, SongWithRating(-1.0F)));
  EXPECT_FALSE(Accepts(u"rating:-1"_s, SongWithRating(-1.0F)));
  EXPECT_FALSE(Accepts(u"rating:fabc"_s, SongWithRating(-1.0F)));
  EXPECT_FALSE(Accepts(u"rating:>7"_s, SongWithRating(0.8F)));
  EXPECT_FALSE(Accepts(u"rating:>abc"_s, SongWithRating(0.8F)));

  // A rating of 0 is still the songs which are not rated, and a float is still compared as it is.
  EXPECT_TRUE(Accepts(u"rating:0"_s, SongWithRating(-1.0F)));
  EXPECT_TRUE(Accepts(u"rating:>f0.5"_s, SongWithRating(0.8F)));
  EXPECT_FALSE(Accepts(u"rating:>f0.9"_s, SongWithRating(0.8F)));

  // It's searched for as text instead, like a value which is not a number for the other number columns.
  Song song_with_title = SongWithTitle(u"Top 10"_s);
  song_with_title.set_rating(-1.0F);
  EXPECT_TRUE(Accepts(u"rating:10"_s, song_with_title));

}

// Regression test: a length which is not a time was compared as 0 seconds, so "length:>3m" matched all songs, and "length:<abc" matched the songs with an unknown length.
TEST(FilterParserTest, InvalidLengthIsNotCompared) {

  const Song song = SongWithLength(225 * kNsecPerSec);
  EXPECT_FALSE(Accepts(u"length:>3m"_s, song));
  EXPECT_FALSE(Accepts(u"length:!=abc"_s, song));
  EXPECT_FALSE(Accepts(u"length:<abc"_s, SongWithLength(-1)));
  EXPECT_FALSE(Accepts(u"length:1:2:3:4"_s, SongWithLength(0)));

  // It's searched for as text instead, like a value which is not a number for the other number columns.
  Song song_with_title = SongWithTitle(u"3m Remix"_s);
  song_with_title.set_length_nanosec(225 * kNsecPerSec);
  EXPECT_TRUE(Accepts(u"length:3m"_s, song_with_title));

}

// Regression test: a length with too many digits overflowed when it was parsed.
TEST(FilterParserTest, TooLargeLengthIsNotCompared) {

  const Song song = SongWithLength(225 * kNsecPerSec);
  EXPECT_FALSE(Accepts(u"length:<99999999999999999999"_s, song));
  EXPECT_FALSE(Accepts(u"length:<999999999999999999:00"_s, song));
  EXPECT_TRUE(Accepts(u"length:<9999999999"_s, song));
  EXPECT_TRUE(Accepts(u"length:<99999999:00:00"_s, song));

}

// Regression test: a column before a group in parentheses was ignored, so "artist:(foo OR bar)" searched all columns.
// Each filter is the same as the one without the group.
TEST(FilterParserTest, ColumnBeforeParentheses) {

  SongList songs;
  const QStringList texts = QStringList() << QString() << u"foo"_s << u"bar"_s << u"foo bar"_s << u"baz"_s << u"2001"_s;
  for (const QString &title : texts) {
    for (const QString &artist : texts) {
      for (const int year : {-1, 2000, 2001, 2005}) {
        Song song = SongWithTitle(title);
        song.set_artist(artist);
        song.set_year(year);
        song.set_length_nanosec((year - 1900) * 1000000000LL);
        songs << song;
      }
    }
  }

  const QList<std::pair<QString, QString>> filters = QList<std::pair<QString, QString>>()
    << std::make_pair(u"artist:(foo OR bar)"_s, u"artist:foo OR artist:bar"_s)
    << std::make_pair(u"artist:(foo bar)"_s, u"artist:foo artist:bar"_s)
    << std::make_pair(u"artist: (foo OR bar"_s, u"artist:foo OR artist:bar"_s)
    << std::make_pair(u"ARTIST:(\"foo bar\" OR baz) title:foo"_s, u"(artist:\"foo bar\" OR artist:baz) title:foo"_s)
    << std::make_pair(u"artist:(foo OR bar) baz"_s, u"(artist:foo OR artist:bar) baz"_s)
    << std::make_pair(u"artist:=(foo OR bar)"_s, u"artist:=foo OR artist:=bar"_s)
    << std::make_pair(u"artist:!=(foo OR bar)"_s, u"artist:!=foo artist:!=bar"_s)
    << std::make_pair(u"artist:!(foo)"_s, u"artist:!=foo"_s)
    << std::make_pair(u"-artist:(foo OR bar)"_s, u"-artist:foo -artist:bar"_s)
    << std::make_pair(u"artist:(foo -bar)"_s, u"artist:foo -artist:bar"_s)
    << std::make_pair(u"artist:(foo OR =bar)"_s, u"artist:foo OR artist:=bar"_s)
    << std::make_pair(u"artist:((foo OR bar) AND (baz OR foo))"_s, u"(artist:foo OR artist:bar) AND (artist:baz OR artist:foo)"_s)
    << std::make_pair(u"artist:=(foo OR title:bar)"_s, u"artist:=foo OR title:bar"_s)
    << std::make_pair(u"artist:(foo title:(bar OR baz) bar)"_s, u"artist:foo (title:bar OR title:baz) artist:bar"_s)
    << std::make_pair(u"artist:=(\"\" OR foo)"_s, u"artist:=\"\" OR artist:=foo"_s)
    << std::make_pair(u"year:(2000 OR 2001)"_s, u"year:2000 OR year:2001"_s)
    << std::make_pair(u"year:(>2000 <2005)"_s, u"year:>2000 year:<2005"_s)
    << std::make_pair(u"year:>=(2001)"_s, u"year:>=2001"_s)
    << std::make_pair(u"length:(1:40 OR 101)"_s, u"length:1:40 OR length:101"_s)
    << std::make_pair(u"artist:() foo"_s, u"foo"_s)
    << std::make_pair(u"title:=()"_s, QString())
    << std::make_pair(u"title:=(foo OR )"_s, u"title:=foo"_s);

  for (const std::pair<QString, QString> &filter : filters) {
    SCOPED_TRACE(filter.first.toStdString());
    for (const Song &song : std::as_const(songs)) {
      EXPECT_EQ(Accepts(filter.second, song), Accepts(filter.first, song)) << song.title().toStdString() << ", " << song.artist().toStdString() << ", " << song.year();
    }
  }

}

// Regression test: each opening parenthesis and '-' was parsed recursively, so a filter with a lot of them overflowed the stack.
TEST(FilterParserTest, DeeplyNestedFilter) {

  const Song foo = SongWithTitle(u"foo"_s);
  const Song bar = SongWithTitle(u"bar"_s);

  for (const int depth : {1, 50, 99, 100, 101, 1000, 100000}) {
    SCOPED_TRACE(depth);
    const QString opening = QString(depth, u'(');
    const QString closing = QString(depth, u')');
    for (const QString &filter : {QString(opening + u"foo"_s), QString(opening + u"foo"_s + closing), QString(opening + u"foo"_s + closing + u" -bar"_s), QString(u"-"_s + opening + u"-foo"_s + closing)}) {
      EXPECT_TRUE(Accepts(filter, foo));
      EXPECT_FALSE(Accepts(filter, bar));
    }
    for (const QString &filter : {QString(QString(depth, u'-') + u"foo"_s), QString(u"(-"_s.repeated(depth) + u"foo"_s + closing), QString(u"-("_s.repeated(depth) + u"foo"_s)}) {
      EXPECT_EQ(depth % 2 == 0, Accepts(filter, foo));
      EXPECT_EQ(depth % 2 != 0, Accepts(filter, bar));
    }
    EXPECT_TRUE(Accepts(QString(u"title:("_s.repeated(depth) + u"foo"_s), foo));
    EXPECT_FALSE(Accepts(QString(u"title:("_s.repeated(depth) + u"foo"_s), bar));
    EXPECT_TRUE(Accepts(opening, foo));
    EXPECT_TRUE(Accepts(opening + closing, foo));
  }

}

// Regression test: an AND at the end of the filter or of a group in parentheses, and repeated operators, were searched for as words, like while typing "foo AND bar".
TEST(FilterParserTest, AndWithoutSearchTermIsIgnored) {

  for (const QString &filter : {u"foo AND"_s, u"foo AND "_s, u"foo AND AND"_s, u"(foo AND)"_s, u"foo AND)"_s, u"foo AND -"_s, u"foo - AND"_s, u"- AND foo"_s, u"foo OR AND"_s, u"foo AND OR"_s, u"foo AND year:== AND"_s, u"year:> AND foo"_s}) {
    SCOPED_TRACE(filter.toStdString());
    EXPECT_TRUE(Accepts(filter, SongWithTitle(u"foo"_s)));
    EXPECT_FALSE(Accepts(filter, SongWithTitle(u"and or"_s)));
  }

  for (const QString &filter : {u"foo AND bar"_s, u"foo AND AND bar"_s, u"(foo AND) bar"_s, u"(foo AND) AND bar"_s}) {
    SCOPED_TRACE(filter.toStdString());
    EXPECT_TRUE(Accepts(filter, SongWithTitle(u"foo bar"_s)));
    EXPECT_FALSE(Accepts(filter, SongWithTitle(u"foo and"_s)));
    EXPECT_FALSE(Accepts(filter, SongWithTitle(u"bar and"_s)));
  }

  for (const QString &filter : {u"foo AND OR bar"_s, u"foo OR AND bar"_s, u"foo - OR AND bar"_s, u"(foo AND) OR bar"_s}) {
    SCOPED_TRACE(filter.toStdString());
    EXPECT_TRUE(Accepts(filter, SongWithTitle(u"foo"_s)));
    EXPECT_TRUE(Accepts(filter, SongWithTitle(u"bar"_s)));
    EXPECT_FALSE(Accepts(filter, SongWithTitle(u"and or"_s)));
  }

  // Inside a word, in quotes, in lower case or at the start it's still searched for.
  for (const QString &filter : {u"foo ANDY"_s, u"foo \"AND\""_s, u"foo and"_s, u"AND foo"_s, u"title:AND foo"_s}) {
    SCOPED_TRACE(filter.toStdString());
    EXPECT_TRUE(Accepts(filter, SongWithTitle(u"foo andy"_s)));
    EXPECT_FALSE(Accepts(filter, SongWithTitle(u"foo"_s)));
  }

}

// Regression test: an OR without a search term after it, like while typing "foo OR -live", matched all songs.
TEST(FilterParserTest, OrWithoutSearchTermIsIgnored) {

  EXPECT_TRUE(Accepts(u"foo OR -"_s, SongWithTitle(u"foo"_s)));
  EXPECT_FALSE(Accepts(u"foo OR -"_s, SongWithTitle(u"bar"_s)));
  EXPECT_FALSE(Accepts(u"foo OR "_s, SongWithTitle(u"bar"_s)));
  EXPECT_FALSE(Accepts(u"foo OR ()"_s, SongWithTitle(u"bar"_s)));
  EXPECT_FALSE(Accepts(u"- OR foo"_s, SongWithTitle(u"bar"_s)));
  // The OR after the '-' is not the search term to leave out.
  EXPECT_TRUE(Accepts(u"- OR foo"_s, SongWithTitle(u"foo"_s)));
  EXPECT_TRUE(Accepts(u"- OR foo"_s, SongWithTitle(u"foo or"_s)));
  EXPECT_TRUE(Accepts(u"-OR foo"_s, SongWithTitle(u"foo or"_s)));
  // Only empty search terms are still all songs.
  EXPECT_TRUE(Accepts(u"- OR -"_s, SongWithTitle(u"bar"_s)));
  EXPECT_TRUE(Accepts(u"- OR -"_s, SongWithTitle(u"or"_s)));
  // A '-' before other search terms still leaves them out.
  EXPECT_FALSE(Accepts(u"-foo OR bar"_s, SongWithTitle(u"foo"_s)));
  EXPECT_TRUE(Accepts(u"-foo OR bar"_s, SongWithTitle(u"baz"_s)));
  EXPECT_FALSE(Accepts(u"- foo"_s, SongWithTitle(u"foo"_s)));
  // An OR at the end of the filter or before a closing parenthesis is the operator, not a search term.
  EXPECT_TRUE(Accepts(u"foo OR"_s, SongWithTitle(u"foo"_s)));
  EXPECT_FALSE(Accepts(u"foo OR"_s, SongWithTitle(u"bar"_s)));
  EXPECT_FALSE(Accepts(u"foo OR - OR"_s, SongWithTitle(u"bar"_s)));
  EXPECT_TRUE(Accepts(u"foo OR - OR"_s, SongWithTitle(u"foo"_s)));
  EXPECT_FALSE(Accepts(u"(foo OR - OR)"_s, SongWithTitle(u"bar"_s)));
  EXPECT_TRUE(Accepts(u"(foo OR)"_s, SongWithTitle(u"foo"_s)));
  EXPECT_TRUE(Accepts(u"(foo OR) bar"_s, SongWithTitle(u"foo bar"_s)));
  EXPECT_FALSE(Accepts(u"(foo OR) bar"_s, SongWithTitle(u"foo"_s)));
  // Consecutive ORs have empty search terms between them.
  EXPECT_FALSE(Accepts(u"foo OR OR"_s, SongWithTitle(u"or"_s)));
  EXPECT_TRUE(Accepts(u"foo OR OR"_s, SongWithTitle(u"foo"_s)));
  EXPECT_TRUE(Accepts(u"foo OR OR bar"_s, SongWithTitle(u"bar"_s)));
  EXPECT_TRUE(Accepts(u"foo OR OR bar"_s, SongWithTitle(u"foo"_s)));
  EXPECT_FALSE(Accepts(u"foo OR OR bar"_s, SongWithTitle(u"or"_s)));
  EXPECT_TRUE(Accepts(u"foo OR OR OR bar"_s, SongWithTitle(u"bar"_s)));
  EXPECT_TRUE(Accepts(u"(foo OR OR) bar"_s, SongWithTitle(u"foo bar"_s)));
  EXPECT_FALSE(Accepts(u"(foo OR OR) bar"_s, SongWithTitle(u"or bar"_s)));
  // A word starting with OR is still a search term.
  EXPECT_TRUE(Accepts(u"foo ORANGE"_s, SongWithTitle(u"foo orange"_s)));
  EXPECT_FALSE(Accepts(u"foo ORANGE"_s, SongWithTitle(u"foo"_s)));

}

// Regression test: a closing parenthesis without an opening parenthesis ended the filter, so the rest of the filter was ignored.
TEST(FilterParserTest, ClosingParenthesisWithoutOpeningParenthesisIsIgnored) {

  EXPECT_TRUE(Accepts(u"foo ) bar"_s, SongWithTitle(u"foo bar"_s)));
  EXPECT_FALSE(Accepts(u"foo ) bar"_s, SongWithTitle(u"foo"_s)));
  EXPECT_TRUE(Accepts(u") foo"_s, SongWithTitle(u"foo"_s)));
  EXPECT_FALSE(Accepts(u") foo"_s, SongWithTitle(u"bar"_s)));
  EXPECT_FALSE(Accepts(u"(foo) ) bar"_s, SongWithTitle(u"foo"_s)));
  // After a '-', the search term after the closing parenthesis is still left out.
  EXPECT_FALSE(Accepts(u"foo OR -)bar"_s, SongWithTitle(u"bar"_s)));
  EXPECT_TRUE(Accepts(u"foo OR -)bar"_s, SongWithTitle(u"baz"_s)));
  EXPECT_FALSE(Accepts(u"-) bar"_s, SongWithTitle(u"bar"_s)));
  EXPECT_TRUE(Accepts(u"-) bar"_s, SongWithTitle(u"baz"_s)));
  // After a column or a comparison operator, the value after the closing parenthesis is still compared.
  EXPECT_TRUE(Accepts(u"title:=)foo"_s, SongWithTitle(u"foo"_s)));
  EXPECT_FALSE(Accepts(u"title:=)foo"_s, SongWithTitle(QString())));
  EXPECT_TRUE(Accepts(u"title:)foo"_s, SongWithTitle(u"foobar"_s)));
  EXPECT_TRUE(Accepts(u"year:=)2011"_s, SongWithYears(2011, -1)));
  EXPECT_FALSE(Accepts(u"year:=)2011"_s, SongWithYears(2010, -1)));
  EXPECT_TRUE(Accepts(u"year:>)2010"_s, SongWithYears(2011, -1)));
  EXPECT_FALSE(Accepts(u"year:>)2010"_s, SongWithYears(2010, -1)));
  EXPECT_TRUE(Accepts(u"title:=)OR"_s, SongWithTitle(u"or"_s)));
  EXPECT_TRUE(Accepts(u"title:=) OR foo"_s, SongWithTitle(u"foo"_s)));
  // In parentheses, the closing parenthesis ends the group, the '-' without a search term is left out.
  EXPECT_TRUE(Accepts(u"(foo -) bar"_s, SongWithTitle(u"foo bar"_s)));
  EXPECT_FALSE(Accepts(u"(foo -) bar"_s, SongWithTitle(u"bar"_s)));
  // A closing parenthesis in quotes is part of the value.
  EXPECT_TRUE(Accepts(u"\"foo)\""_s, SongWithTitle(u"foo)"_s)));
  EXPECT_FALSE(Accepts(u"\"foo)\""_s, SongWithTitle(u"foo"_s)));

}

// "Search for this" in the collection searches a container with the equal operator and a quoted value, which finds the songs without the tag for an unknown container, and not the songs which only contain the text.
TEST(FilterParserTest, EqualOperatorWithQuotedValue) {

  EXPECT_TRUE(Accepts(u"title:=\"\""_s, SongWithTitle(QString())));
  EXPECT_FALSE(Accepts(u"title:=\"\""_s, SongWithTitle(u"Live"_s)));
  EXPECT_TRUE(Accepts(u"title:=\"Live\""_s, SongWithTitle(u"live"_s)));
  EXPECT_FALSE(Accepts(u"title:=\"Live\""_s, SongWithTitle(u"Alive"_s)));
  EXPECT_TRUE(Accepts(u"title:=\"12\\\" Mix\""_s, SongWithTitle(u"12\" Mix"_s)));

}

// Regression test: the title of a song without a title is the filename, so "title:=" didn't match songs without a title.
TEST(FilterParserTest, EmptyTitleMatchesSongWithFilename) {

  Song song_without_title = SongWithTitle(QString());
  song_without_title.set_basefilename(u"track01.flac"_s);
  Song song_with_title = SongWithTitle(u"Live"_s);
  song_with_title.set_basefilename(u"track02.flac"_s);

  for (const QString &filter : {u"title:="_s, u"title:=="_s, u"title:=\"\""_s}) {
    SCOPED_TRACE(filter.toStdString());
    EXPECT_TRUE(Accepts(filter, song_without_title));
    EXPECT_FALSE(Accepts(filter, song_with_title));
  }
  EXPECT_FALSE(Accepts(u"-title:="_s, song_without_title));
  EXPECT_TRUE(Accepts(u"-title:="_s, song_with_title));

  // The filename is still searched for like a title.
  EXPECT_TRUE(Accepts(u"title:track01"_s, song_without_title));
  EXPECT_TRUE(Accepts(u"title:=track01.flac"_s, song_without_title));
  EXPECT_FALSE(Accepts(u"title:track02"_s, song_with_title));

}

// Regression test: "Search for this" in the collection searched the disc, file type and format containers as free text, there were no fields for the disc and the file type.
TEST(FilterParserTest, DiscAndFileTypeFields) {

  Song song;
  song.set_disc(2);
  song.set_filetype(Song::FileType::FLAC);
  song.set_samplerate(44100);
  song.set_bitdepth(16);

  EXPECT_TRUE(Accepts(u"disc:2"_s, song));
  EXPECT_FALSE(Accepts(u"disc:<=1"_s, song));
  EXPECT_TRUE(Accepts(u"filetype:=\"FLAC\""_s, song));
  EXPECT_FALSE(Accepts(u"filetype:=\"MP3\""_s, song));
  EXPECT_TRUE(Accepts(u"filetype:=\"FLAC\" samplerate:44100 bitdepth:16"_s, song));
  EXPECT_FALSE(Accepts(u"filetype:=\"FLAC\" samplerate:44100 bitdepth:<=0"_s, song));

  // A song without a disc number is shown as the first disc.
  song.set_disc(-1);
  EXPECT_TRUE(Accepts(u"disc:<=1"_s, song));

  // The file type isn't searched as free text.
  EXPECT_FALSE(Accepts(u"FLAC"_s, song));

}

// Regression test: "Search for this" on "Various artists" in the collection searched the album artist of one of its songs, there was no field for compilations.
TEST(FilterParserTest, CompilationField) {

  Song song;
  song.set_albumartist(u"Some artist"_s);
  EXPECT_FALSE(Accepts(u"compilation:1"_s, song));
  EXPECT_TRUE(Accepts(u"compilation:0"_s, song));

  song.set_compilation(true);
  EXPECT_TRUE(Accepts(u"compilation:1"_s, song));
  EXPECT_FALSE(Accepts(u"compilation:0"_s, song));

  // Detected compilations are shown under "Various artists" too, unless the compilation is turned off.
  song.set_compilation(false);
  song.set_compilation_detected(true);
  EXPECT_TRUE(Accepts(u"compilation:1"_s, song));
  song.set_compilation_off(true);
  EXPECT_FALSE(Accepts(u"compilation:1"_s, song));

}

// Regression test: the <> and == operators were taken for < and = followed by the value.
TEST(FilterParserTest, TwoCharacterOperators) {

  EXPECT_FALSE(Accepts(u"year:<>2011"_s, SongWithYears(2011, -1)));
  EXPECT_TRUE(Accepts(u"year:<>2011"_s, SongWithYears(2010, -1)));
  EXPECT_TRUE(Accepts(u"year:==2011"_s, SongWithYears(2011, -1)));
  EXPECT_FALSE(Accepts(u"year:==2011"_s, SongWithYears(2010, -1)));
  EXPECT_FALSE(Accepts(u"title:<>foo"_s, SongWithTitle(u"foo"_s)));
  EXPECT_TRUE(Accepts(u"title:<>foo"_s, SongWithTitle(u"bar"_s)));
  EXPECT_TRUE(Accepts(u"title:==foo"_s, SongWithTitle(u"foo"_s)));
  EXPECT_FALSE(Accepts(u"title:==foo"_s, SongWithTitle(u"foobar"_s)));
  // The other operators are still parsed.
  EXPECT_TRUE(Accepts(u"year:>=2011"_s, SongWithYears(2011, -1)));
  EXPECT_FALSE(Accepts(u"year:>=2011"_s, SongWithYears(2010, -1)));
  EXPECT_TRUE(Accepts(u"year:!=2011"_s, SongWithYears(2010, -1)));
  EXPECT_FALSE(Accepts(u"year:!=2011"_s, SongWithYears(2011, -1)));
  EXPECT_TRUE(Accepts(u"year:<=2011"_s, SongWithYears(2011, -1)));
  EXPECT_TRUE(Accepts(u"title:=foo"_s, SongWithTitle(u"foo"_s)));
  // Like =, == without a value searches for songs where the field is empty.
  EXPECT_TRUE(Accepts(u"title:=="_s, SongWithTitle(QString())));
  EXPECT_FALSE(Accepts(u"title:=="_s, SongWithTitle(u"foo"_s)));
  EXPECT_TRUE(Accepts(u"title:="_s, SongWithTitle(QString())));
  EXPECT_FALSE(Accepts(u"title:="_s, SongWithTitle(u"foo"_s)));

}

// Regression test: an equal operator without a value for a column which is not text, like "year:==", was searched for as an empty text, which matched all songs, so in an OR all songs were shown.
TEST(FilterParserTest, EmptyValueForNumberColumnIsIgnoredInOr) {

  EXPECT_FALSE(Accepts(u"foo OR year:=="_s, SongWithTitle(u"bar"_s)));
  EXPECT_FALSE(Accepts(u"foo OR year:="_s, SongWithTitle(u"bar"_s)));
  EXPECT_TRUE(Accepts(u"foo OR year:=="_s, SongWithTitle(u"foo"_s)));
  // The length and the rating are also not compared without a value, the empty value was taken as a length of 0 and as no rating.
  EXPECT_FALSE(Accepts(u"length:= OR foo"_s, SongWithLength(0)));
  EXPECT_FALSE(Accepts(u"length:== OR foo"_s, SongWithLength(0)));
  EXPECT_FALSE(Accepts(u"rating:= OR foo"_s, SongWithRating(-1)));
  EXPECT_FALSE(Accepts(u"rating:== OR foo"_s, SongWithRating(-1)));
  EXPECT_TRUE(Accepts(u"length:= OR foo"_s, SongWithTitle(u"foo"_s)));
  EXPECT_TRUE(Accepts(u"rating:= OR foo"_s, SongWithTitle(u"foo"_s)));
  // An OR after the comparison without a value is the operator, not the value.
  EXPECT_TRUE(Accepts(u"year:== OR foo"_s, SongWithTitle(u"foo"_s)));
  EXPECT_FALSE(Accepts(u"year:== OR foo"_s, SongWithTitle(u"or"_s)));
  EXPECT_TRUE(Accepts(u"year:= OR foo"_s, SongWithTitle(u"foo"_s)));
  EXPECT_TRUE(Accepts(u"year: OR foo"_s, SongWithTitle(u"foo"_s)));
  EXPECT_TRUE(Accepts(u"foo OR year:== OR bar"_s, SongWithTitle(u"bar"_s)));
  EXPECT_FALSE(Accepts(u"foo OR year:== OR bar"_s, SongWithTitle(u"or"_s)));
  // For a text column, the comparison without a value is still searched for.
  EXPECT_TRUE(Accepts(u"title:== OR foo"_s, SongWithTitle(QString())));
  EXPECT_TRUE(Accepts(u"title:== OR foo"_s, SongWithTitle(u"foo"_s)));
  EXPECT_FALSE(Accepts(u"title:== OR foo"_s, SongWithTitle(u"bar"_s)));
  // A value after a space is still the value, also when it starts with OR.
  EXPECT_TRUE(Accepts(u"year:> 2010"_s, SongWithYears(2011, -1)));
  EXPECT_FALSE(Accepts(u"year:> 2010"_s, SongWithYears(2010, -1)));
  EXPECT_TRUE(Accepts(u"title:= ORANGE"_s, SongWithTitle(u"orange"_s)));
  // Only a space after the last operator makes an OR the operator, a space before it doesn't.
  EXPECT_TRUE(Accepts(u"title: =OR"_s, SongWithTitle(u"or"_s)));
  EXPECT_FALSE(Accepts(u"title: =OR"_s, SongWithTitle(QString())));
  EXPECT_TRUE(Accepts(u"title: ==OR"_s, SongWithTitle(u"or"_s)));
  EXPECT_TRUE(Accepts(u"year: =OR foo"_s, SongWithTitle(u"or foo"_s)));
  EXPECT_FALSE(Accepts(u"year: =OR foo"_s, SongWithTitle(u"foo"_s)));
  EXPECT_TRUE(Accepts(u"title: = OR foo"_s, SongWithTitle(u"foo"_s)));
  // With a value, the column is still compared.
  EXPECT_FALSE(Accepts(u"foo OR year:==2011"_s, SongWithYears(2010, -1)));
  EXPECT_TRUE(Accepts(u"foo OR year:==2011"_s, SongWithYears(2011, -1)));

}

}  // namespace
