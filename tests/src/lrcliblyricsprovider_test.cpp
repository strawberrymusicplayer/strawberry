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

#include <QString>
#include <QUrlQuery>

#include "lyrics/lyricssearchrequest.h"
#include "lyrics/lrcliblyricsprovider.h"

using namespace Qt::Literals::StringLiterals;

namespace {

LyricsSearchRequest SearchRequest(const qint64 duration) {

  LyricsSearchRequest request;
  request.artist = u"Artist"_s;
  request.album = u"Album"_s;
  request.title = u"Title"_s;
  request.duration = duration;
  return request;

}

TEST(LrcLibLyricsProviderTest, SearchQueryHasDuration) {

  const QUrlQuery url_query = LrcLibLyricsProvider::SearchQuery(SearchRequest(215));
  EXPECT_EQ(u"Title"_s, url_query.queryItemValue(u"track_name"_s));
  EXPECT_EQ(u"Artist"_s, url_query.queryItemValue(u"artist_name"_s));
  EXPECT_EQ(u"Album"_s, url_query.queryItemValue(u"album_name"_s));
  EXPECT_EQ(u"215"_s, url_query.queryItemValue(u"duration"_s));

}

// Regression test: songs with an unknown length, like radio streams, were searched with the duration 0, so LrcLib, which only returns lyrics for a track with the same duration, didn't find any lyrics.
TEST(LrcLibLyricsProviderTest, SearchQueryWithoutUnknownDuration) {

  for (const qint64 duration : {-1LL, 0LL}) {
    const QUrlQuery url_query = LrcLibLyricsProvider::SearchQuery(SearchRequest(duration));
    EXPECT_FALSE(url_query.hasQueryItem(u"duration"_s)) << duration;
    EXPECT_EQ(u"Title"_s, url_query.queryItemValue(u"track_name"_s));
  }

}

// LrcLib only accepts a duration up to an hour.
TEST(LrcLibLyricsProviderTest, SearchQueryWithoutDurationLongerThanAnHour) {

  EXPECT_EQ(u"3600"_s, LrcLibLyricsProvider::SearchQuery(SearchRequest(3600)).queryItemValue(u"duration"_s));
  EXPECT_FALSE(LrcLibLyricsProvider::SearchQuery(SearchRequest(3601)).hasQueryItem(u"duration"_s));

}

}  // namespace
