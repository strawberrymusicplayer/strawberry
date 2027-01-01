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

#include "gtest_include.h"

#include <QString>
#include <QRegularExpression>
#include <QUrl>

#include "includes/shared_ptr.h"
#include "network/networkaccessmanager.h"
#include "lyrics/azlyricscomlyricsprovider.h"
#include "lyrics/elyricsnetlyricsprovider.h"
#include "lyrics/htmllyricsprovider.h"
#include "lyrics/lyricssearchrequest.h"

using namespace Qt::Literals::StringLiterals;
using std::make_shared;

// clazy:excludeall=non-pod-global-static

namespace {

class HtmlLyricsProviderTest : public ::testing::Test {
 protected:
  static QString Parse(const QString &content, const bool multiple) {
    // The same tags as most of the HTML lyrics providers use.
    static const QRegularExpression start_tag(u"<div[^>]*>"_s);
    static const QRegularExpression end_tag(u"</div>"_s);
    static const QRegularExpression lyrics_start(u"<div class=\"lyrics\">"_s);
    return HtmlLyricsProvider::ParseLyricsFromHTML(content, start_tag, end_tag, lyrics_start, multiple);
  }
};

// Makes the URL of a provider accessible.
template <typename T>
class TestProvider : public T {
 public:
  TestProvider() : T(make_shared<NetworkAccessManager>()) {}

  QString UrlString(const QString &artist, const QString &title) {
    LyricsSearchRequest request;
    request.artist = artist;
    request.title = title;
    return this->Url(request).toString();
  }
};

TEST_F(HtmlLyricsProviderTest, ParsesNestedTags) {

  EXPECT_EQ(u"Line 1\nLine 2"_s, Parse(u"<html><div class=\"lyrics\">Line 1<br><div>Line 2</div></div></html>"_s, false));

}

TEST_F(HtmlLyricsProviderTest, ParsesMultipleBlocks) {

  EXPECT_EQ(u"One\nTwo"_s, Parse(u"<div class=\"lyrics\">One</div><p>Ad</p><div class=\"lyrics\">Two</div>"_s, true));

}

TEST_F(HtmlLyricsProviderTest, UnclosedStartTagAfterLyrics) {

  // A start tag after the lyrics with no end tag left used to loop forever.
  EXPECT_TRUE(Parse(u"<div class=\"lyrics\">Line 1<div>Line 2"_s, false).isEmpty());
  EXPECT_TRUE(Parse(u"<div class=\"lyrics\">Line 1<div>Line 2"_s, true).isEmpty());

}

TEST_F(HtmlLyricsProviderTest, UnclosedSecondBlock) {

  // An unclosed second block used to be searched again forever when parsing multiple blocks.
  EXPECT_EQ(u"One"_s, Parse(u"<div class=\"lyrics\">One</div><div class=\"lyrics\">Two"_s, true));
  EXPECT_EQ(u"One"_s, Parse(u"<div class=\"lyrics\">One</div><div class=\"lyrics\">Two<div>Three"_s, true));

}

// Regression test: lyrics with more than 6000 characters were dropped, like for long rap songs.
TEST_F(HtmlLyricsProviderTest, LongLyrics) {

  const QString line = u"This is a line of the lyrics"_s;
  const QString page = u"<div class=\"lyrics\">%1</div>"_s;

  QString lyrics = line;
  for (int i = 1; i < 600; ++i) {
    lyrics += u'\n' + line;
  }
  ASSERT_GT(lyrics.size(), 15000);
  EXPECT_EQ(lyrics, Parse(page.arg(QString(lyrics).replace(u'\n', u"<br>"_s)), false));

  // Text which is far too long is a page which was not parsed correctly.
  EXPECT_TRUE(Parse(page.arg(QString(line + u"<br>"_s).repeated(5000)), false).isEmpty());

}

// Regression test: the URL had hyphens, and "The" or "A" at the start of the artist, which AZLyrics leaves out, so the lyrics were not found.
TEST_F(HtmlLyricsProviderTest, AzLyricsUrl) {

  TestProvider<AzLyricsComLyricsProvider> provider;

  EXPECT_EQ(u"https://www.azlyrics.com/lyrics/jayz/99problems.html"_s, provider.UrlString(u"Jay-Z"_s, u"99 Problems"_s));
  EXPECT_EQ(u"https://www.azlyrics.com/lyrics/taylorswift/antihero.html"_s, provider.UrlString(u"Taylor Swift"_s, u"Anti-Hero"_s));
  EXPECT_EQ(u"https://www.azlyrics.com/lyrics/beatles/letitbe.html"_s, provider.UrlString(u"The Beatles"_s, u"Let It Be"_s));
  EXPECT_EQ(u"https://www.azlyrics.com/lyrics/beatles/letitbe.html"_s, provider.UrlString(u"the beatles"_s, u"Let It Be"_s));
  EXPECT_EQ(u"https://www.azlyrics.com/lyrics/perfectcircle/judith.html"_s, provider.UrlString(u"A Perfect Circle"_s, u"Judith"_s));
  EXPECT_EQ(u"https://www.azlyrics.com/lyrics/bjork/armyofme.html"_s, provider.UrlString(u"Björk"_s, u"Army of Me"_s));
  // Only the whole word at the start of the artist is left out, and not the whole artist.
  EXPECT_EQ(u"https://www.azlyrics.com/lyrics/thethe/thisistheday.html"_s, provider.UrlString(u"The The"_s, u"This Is The Day"_s));
  EXPECT_EQ(u"https://www.azlyrics.com/lyrics/therapy/nowhere.html"_s, provider.UrlString(u"Therapy?"_s, u"Nowhere"_s));
  EXPECT_EQ(u"https://www.azlyrics.com/lyrics/aha/takeonme.html"_s, provider.UrlString(u"a-ha"_s, u"Take On Me"_s));
  EXPECT_EQ(u"https://www.azlyrics.com/lyrics/hoobastank/thereason.html"_s, provider.UrlString(u"Hoobastank"_s, u"The Reason"_s));

}

// Regression test: the URL had "The" at the start of the artist, which eLyrics.net leaves out, and the wrong folder for artists starting with a digit or an accented letter, so the lyrics were not found.
TEST_F(HtmlLyricsProviderTest, ElyricsUrl) {

  TestProvider<ElyricsNetLyricsProvider> provider;

  EXPECT_EQ(u"https://www.elyrics.net/read/b/beatles-lyrics/let-it-be-lyrics.html"_s, provider.UrlString(u"The Beatles"_s, u"Let It Be"_s));
  EXPECT_EQ(u"https://www.elyrics.net/read/b/beatles-lyrics/let-it-be-lyrics.html"_s, provider.UrlString(u"the beatles"_s, u"Let It Be"_s));
  EXPECT_EQ(u"https://www.elyrics.net/read/0-9/50-cent-lyrics/in-da-club-lyrics.html"_s, provider.UrlString(u"50 Cent"_s, u"In Da Club"_s));
  EXPECT_EQ(u"https://www.elyrics.net/read/e/edith-piaf-lyrics/milord-lyrics.html"_s, provider.UrlString(u"Édith Piaf"_s, u"Milord"_s));
  EXPECT_EQ(u"https://www.elyrics.net/read/t/the-lyrics/this-is-the-day-lyrics.html"_s, provider.UrlString(u"The The"_s, u"This Is The Day"_s));
  // Unlike on AZLyrics, "A" is not left out.
  EXPECT_EQ(u"https://www.elyrics.net/read/a/a-perfect-circle-lyrics/judith-lyrics.html"_s, provider.UrlString(u"A Perfect Circle"_s, u"Judith"_s));
  EXPECT_EQ(u"https://www.elyrics.net/read/h/hoobastank-lyrics/the-reason-lyrics.html"_s, provider.UrlString(u"Hoobastank"_s, u"The Reason"_s));
  EXPECT_EQ(u"https://www.elyrics.net/read/t/therapy_-lyrics/nowhere-lyrics.html"_s, provider.UrlString(u"Therapy?"_s, u"Nowhere"_s));
  // Exclamation marks, periods and colons are kept, they used to be replaced with an underscore.
  EXPECT_EQ(u"https://www.elyrics.net/read/b/beatles-lyrics/oh!-darling-lyrics.html"_s, provider.UrlString(u"The Beatles"_s, u"Oh! Darling"_s));
  EXPECT_EQ(u"https://www.elyrics.net/read/b/beatles-lyrics/sgt.-pepper_s-lonely-hearts-club-band-lyrics.html"_s, provider.UrlString(u"The Beatles"_s, u"Sgt. Pepper's Lonely Hearts Club Band"_s));
  EXPECT_EQ(u"https://www.elyrics.net/read/b/beatles-lyrics/speech:-eric-morecambe-and-ernie-wise-lyrics.html"_s, provider.UrlString(u"The Beatles"_s, u"Speech: Eric Morecambe and Ernie Wise"_s));
  EXPECT_EQ(u"https://www.elyrics.net/read/r/r.e.m.-lyrics/losing-my-religion-lyrics.html"_s, provider.UrlString(u"R.E.M."_s, u"Losing My Religion"_s));
  // Must not crash.
  provider.UrlString(u" "_s, u"Title"_s);

}

}  // namespace
