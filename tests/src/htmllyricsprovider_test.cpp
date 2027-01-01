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

#include <algorithm>
#include <cstring>

#include "gtest_include.h"

#include <QObject>
#include <QIODevice>
#include <QList>
#include <QMap>
#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QRegularExpression>
#include <QUrl>
#include <QTimer>
#include <QSignalSpy>
#include <QNetworkRequest>
#include <QNetworkReply>

#include "includes/shared_ptr.h"
#include "network/networkaccessmanager.h"
#include "lyrics/azlyricscomlyricsprovider.h"
#include "lyrics/elyricsnetlyricsprovider.h"
#include "lyrics/htmllyricsprovider.h"
#include "lyrics/letraslyricsprovider.h"
#include "lyrics/lyricssearchrequest.h"
#include "lyrics/lyricssearchresult.h"
#include "lyrics/songlyricscomlyricsprovider.h"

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

// A finished reply with the given data, or an error, finished() is emitted from the event loop like for a real reply.
class FakeNetworkReply : public QNetworkReply {
 public:
  explicit FakeNetworkReply(const QNetworkRequest &network_request, const QByteArray &data, const NetworkError network_error, QObject *parent = nullptr) : QNetworkReply(parent), data_(data), pos_(0) {
    setRequest(network_request);
    setUrl(network_request.url());
    setOperation(QNetworkAccessManager::GetOperation);
    if (network_error != QNetworkReply::NoError) setError(network_error, u"Error"_s);
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    setFinished(true);
    QTimer::singleShot(0, this, &QNetworkReply::finished);
  }

  void abort() override {}
  qint64 bytesAvailable() const override { return data_.size() - pos_ + QNetworkReply::bytesAvailable(); }

 protected:
  qint64 readData(char *data, const qint64 maxlen) override {
    const qint64 len = std::min(maxlen, static_cast<qint64>(data_.size()) - pos_);
    if (len <= 0) return -1;
    memcpy(data, data_.constData() + pos_, static_cast<size_t>(len));
    pos_ += len;
    return len;
  }

 private:
  const QByteArray data_;
  qint64 pos_;
};

// Has a page for the paths in pages, and returns the error for others.
class FakeNetworkAccessManager : public NetworkAccessManager {
 public:
  QMap<QString, QByteArray> pages;
  QNetworkReply::NetworkError network_error = QNetworkReply::ContentNotFoundError;
  QStringList paths;

 protected:
  QNetworkReply *createRequest(const Operation op, const QNetworkRequest &network_request, QIODevice *outgoing_data) override {
    Q_UNUSED(op)
    Q_UNUSED(outgoing_data)
    const QString path = network_request.url().path();
    paths << path;
    return new FakeNetworkReply(network_request, pages.value(path), pages.contains(path) ? QNetworkReply::NoError : network_error, this);
  }
};

LyricsSearchResults Search(LyricsProvider *provider, const QString &artist, const QString &title) {

  LyricsSearchRequest request;
  request.artist = artist;
  request.title = title;
  QSignalSpy spy(provider, &LyricsProvider::SearchFinished);
  provider->StartSearchAsync(1, request);
  if (spy.isEmpty()) spy.wait(10000);
  EXPECT_EQ(1, spy.count());
  return spy.isEmpty() ? LyricsSearchResults() : spy.at(0).at(1).value<LyricsSearchResults>();

}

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

// Regression test: titles with guest artists or qualifiers were only searched for with them, so most sites didn't have the lyrics.
TEST_F(HtmlLyricsProviderTest, SearchIsRepeatedWithShortTitle) {

  const SharedPtr<FakeNetworkAccessManager> network = make_shared<FakeNetworkAccessManager>();
  network->pages.insert(u"/read/b/beyonce-lyrics/crazy-in-love-lyrics.html"_s, "<div id='inlyr'>Lyrics</div>");
  network->pages.insert(u"/read/e/eurythmics-lyrics/sweet-dreams-(are-made-of-this)-lyrics.html"_s, "<div id='inlyr'>Lyrics</div>");
  ElyricsNetLyricsProvider provider(network);

  const LyricsSearchResults results = Search(&provider, u"Beyoncé feat. Jay-Z"_s, u"Crazy in Love (Live) - Remastered 2015"_s);
  ASSERT_EQ(1, results.count());
  EXPECT_EQ(u"Lyrics"_s, results.first().lyrics);
  EXPECT_EQ(2, network->paths.count());

  // The page for the whole title is used when there is one.
  network->paths.clear();
  EXPECT_EQ(1, Search(&provider, u"Eurythmics"_s, u"Sweet Dreams (Are Made of This)"_s).count());
  EXPECT_EQ(1, network->paths.count());

  // The search is only repeated once, and only when the address is different.
  network->paths.clear();
  EXPECT_TRUE(Search(&provider, u"Artist"_s, u"Unknown (Live)"_s).isEmpty());
  EXPECT_EQ(2, network->paths.count());
  network->paths.clear();
  EXPECT_TRUE(Search(&provider, u"Artist"_s, u"Unknown"_s).isEmpty());
  EXPECT_EQ(1, network->paths.count());

  // The search is not repeated when the site can't be reached.
  network->paths.clear();
  network->network_error = QNetworkReply::ConnectionRefusedError;
  EXPECT_TRUE(Search(&provider, u"Artist"_s, u"Unknown (Live)"_s).isEmpty());
  EXPECT_EQ(1, network->paths.count());

}

// Regression test: an apostrophe at the start or end was an extra hyphen in the URL, so the page wasn't found.
TEST_F(HtmlLyricsProviderTest, SongLyricsComUrlHasNoOuterHyphens) {

  const SharedPtr<FakeNetworkAccessManager> network = make_shared<FakeNetworkAccessManager>();
  SongLyricsComLyricsProvider provider(network);

  Search(&provider, u"Journey"_s, u"Don't Stop Believin'"_s);
  Search(&provider, u"Journey"_s, u"Don’t Stop Believin’"_s);
  Search(&provider, u"'Artist'"_s, u"'Til the End -"_s);
  EXPECT_EQ(QStringList() << u"/journey/don-t-stop-believin-lyrics/"_s << u"/journey/don-t-stop-believin-lyrics/"_s << u"/artist/til-the-end-lyrics/"_s, network->paths);

}

// Regression test: only the URL without "&" was used, but Letras has "and" or "e" for some artists.
TEST_F(HtmlLyricsProviderTest, LetrasSearchIsRepeatedWithAlternativeArtist) {

  const SharedPtr<FakeNetworkAccessManager> network = make_shared<FakeNetworkAccessManager>();
  network->pages.insert(u"/mumford-sons/title/"_s, "<div class=\"lyric-original\">Lyrics</div>");
  network->pages.insert(u"/kool-and-the-gang/title/"_s, "<div class=\"lyric-original\">Lyrics</div>");
  network->pages.insert(u"/simon-e-garfunkel/title/"_s, "<div class=\"lyric-original\">Lyrics</div>");
  LetrasLyricsProvider provider(network);

  EXPECT_EQ(1, Search(&provider, u"Mumford & Sons"_s, u"Title"_s).count());
  EXPECT_EQ(1, network->paths.count());

  network->paths.clear();
  EXPECT_EQ(1, Search(&provider, u"Kool & The Gang"_s, u"Title"_s).count());
  EXPECT_EQ(QStringList() << u"/kool-the-gang/title/"_s << u"/kool-and-the-gang/title/"_s, network->paths);

  // The short title is used for the alternative names.
  network->paths.clear();
  EXPECT_EQ(1, Search(&provider, u"Simon & Garfunkel"_s, u"Title (Live)"_s).count());
  EXPECT_EQ(QStringList() << u"/simon-garfunkel/title-live/"_s << u"/simon-garfunkel/title/"_s << u"/simon-and-garfunkel/title/"_s << u"/simon-e-garfunkel/title/"_s, network->paths);

  // The search ends when there are no more names, and is not repeated for other artists.
  network->paths.clear();
  EXPECT_TRUE(Search(&provider, u"Artist & Band"_s, u"Unknown"_s).isEmpty());
  EXPECT_EQ(3, network->paths.count());
  network->paths.clear();
  EXPECT_TRUE(Search(&provider, u"Band"_s, u"Unknown"_s).isEmpty());
  EXPECT_EQ(1, network->paths.count());

}

// Regression test: the lines before and after an advertisement were joined, since it's there instead of the line break.
TEST_F(HtmlLyricsProviderTest, BlockTagsStartNewLine) {

  const QString ad = u"<div class='my-2' id='ilad'><ins class='ad' style='width:300px'></ins>\n<script>(ads = window.ads || []).push({});</script></div>\n"_s;
  const QString page = u"<div class=\"lyrics\">%1</div>"_s;

  EXPECT_EQ(u"Line 1\nLine 2"_s, Parse(page.arg(QString(u"Line 1\n"_s + ad + u"Line 2"_s)), false));
  // There is no extra line when there already is a line break.
  EXPECT_EQ(u"Line 1\nLine 2"_s, Parse(page.arg(QString(u"Line 1<br>\n"_s + ad + u"Line 2"_s)), false));
  EXPECT_EQ(u"Line 1\nLine 2"_s, Parse(page.arg(QString(u"Line 1\n"_s + ad + u"<br>Line 2"_s)), false));
  EXPECT_EQ(u"Line 1\n\nLine 2"_s, Parse(page.arg(QString(u"Line 1<br><br>\n"_s + ad + u"Line 2"_s)), false));
  EXPECT_EQ(u"Line 1\nLine 2"_s, Parse(page.arg(QString(ad + u"<div>Line 1</div> <div>Line 2</div>"_s + ad)), false));
  EXPECT_EQ(u"Title\nLine 1"_s, Parse(page.arg(u"<h3>Title</h3><p>Line 1</p>"_s), false));
  // Other tags don't start a new line.
  EXPECT_EQ(u"Line 1 and more"_s, Parse(page.arg(u"Line <i>1</i> <span>and</span> <b>more</b>"_s), false));

}

// Regression test: only a few HTML entities were decoded.
TEST_F(HtmlLyricsProviderTest, EntitiesAreDecoded) {

  EXPECT_EQ(u"“Déjà vu”\nDon’t"_s, Parse(u"<div class=\"lyrics\">&nbsp;&ldquo;D&eacute;j&agrave;&nbsp;vu&rdquo;<br>Don&#8217;t<br>&nbsp;</div>"_s, false));

}

// Regression test: notes that there are no lyrics were returned as lyrics, and saved to the song.
TEST_F(HtmlLyricsProviderTest, NoLyricsNote) {

  const SharedPtr<FakeNetworkAccessManager> network = make_shared<FakeNetworkAccessManager>();
  SongLyricsComLyricsProvider provider(network);
  const auto search = [&network, &provider](const QString &lyrics) {
    network->pages.insert(u"/artist/title-lyrics/"_s, QString(u"<div id=\"songLyricsDiv\" class=\"x\">"_s + lyrics + u"</div>"_s).toUtf8());
    const LyricsSearchResults results = Search(&provider, u"Artist"_s, u"Title"_s);
    return results.isEmpty() ? QString() : results.first().lyrics;
  };

  const QStringList notes = QStringList() << u"(instrumental)"_s
                                          << u"[Instrumental]"_s
                                          << u"Instrumental"_s
                                          << u"<p>&ldquo;Title&rdquo; by Artist is an instrumental track; it has no lyrics.</p>"_s
                                          << u"<p>Lyrics to &ldquo;Title&rdquo; by Artist are being added; check back soon.</p>"_s
                                          << u"<h3>Música Instrumental</h3><p>Esta música não possui letra</p>"_s;
  for (const QString &note : notes) {
    EXPECT_TRUE(search(note).isEmpty()) << note.toStdString();
  }

  // Lyrics with the same words are kept.
  EXPECT_EQ(u"[Instrumental]\nLine"_s, search(u"[Instrumental]<br>Line"_s));
  EXPECT_EQ(u"Line\n(instrumental)"_s, search(u"Line<br>(instrumental)"_s));
  EXPECT_EQ(u"My love is instrumental"_s, search(u"My love is instrumental"_s));
  EXPECT_EQ(u"Lyrics to a song\nare being added; check back soon"_s, search(u"Lyrics to a song<br>are being added; check back soon"_s));

}

// Regression test: letters other than a-z were left out on songlyrics.com, and without any letters left, the site returned another song of the artist.
TEST_F(HtmlLyricsProviderTest, TitleWithoutLatinLetters) {

  const SharedPtr<FakeNetworkAccessManager> network = make_shared<FakeNetworkAccessManager>();
  network->pages.insert(u"/queen/-lyrics/"_s, "<div id=\"songLyricsDiv\" class=\"x\">Other lyrics</div>");
  SongLyricsComLyricsProvider songlyrics_provider(network);
  Search(&songlyrics_provider, u"Кино"_s, u"Группа крови"_s);
  Search(&songlyrics_provider, u"Björk"_s, u"Jóga"_s);
  EXPECT_EQ(QStringList() << u"/kino/gruppa-krovi-lyrics/"_s << u"/bjork/joga-lyrics/"_s, network->paths);

  // There is no search when nothing is left of the artist or title.
  network->paths.clear();
  LetrasLyricsProvider letras_provider(network);
  AzLyricsComLyricsProvider azlyrics_provider(network);
  const QList<LyricsProvider*> providers = QList<LyricsProvider*>() << &songlyrics_provider << &letras_provider << &azlyrics_provider;
  for (LyricsProvider *provider : providers) {
    EXPECT_TRUE(Search(provider, u"Queen"_s, u"???"_s).isEmpty());
    EXPECT_TRUE(Search(provider, u"!!!"_s, u"Title"_s).isEmpty());
    EXPECT_TRUE(Search(provider, u"Queen"_s, QString()).isEmpty());
  }
  EXPECT_TRUE(network->paths.isEmpty());

}

// Regression test: the sites have different URLs for a slash, and both were wrong.
TEST_F(HtmlLyricsProviderTest, SlashInUrl) {

  const SharedPtr<FakeNetworkAccessManager> network = make_shared<FakeNetworkAccessManager>();
  SongLyricsComLyricsProvider songlyrics_provider(network);
  Search(&songlyrics_provider, u"AC/DC"_s, u"Numb / Encore"_s);
  LetrasLyricsProvider letras_provider(network);
  Search(&letras_provider, u"AC/DC"_s, u"Numb / Encore"_s);
  Search(&letras_provider, u"AC/DC"_s, u"Numb/Encore"_s);
  EXPECT_EQ(QStringList() << u"/acdc/numb-encore-lyrics/"_s << u"/ac-dc/numb-encore/"_s << u"/ac-dc/numb-encore/"_s, network->paths);

}

// The title on the page can have spaces around the slash.
TEST_F(HtmlLyricsProviderTest, SlashInText) {

  EXPECT_TRUE(LyricsProvider::TitleMatches(u"Numb/Encore"_s, u"Numb / Encore (feat. Jay-Z)"_s));
  EXPECT_TRUE(LyricsProvider::TextMatches(u"Numb / Encore"_s, u"Numb Encore"_s));
  EXPECT_TRUE(LyricsProvider::TextMatches(u"AC/DC"_s, u"ACDC"_s));
  EXPECT_TRUE(LyricsProvider::TextMatches(u"AC/DC"_s, u"AC-DC"_s));
  EXPECT_TRUE(LyricsProvider::TextMatches(u"/"_s, u"/"_s));
  EXPECT_FALSE(LyricsProvider::TextMatches(u"/"_s, u"AC/DC"_s));
  EXPECT_FALSE(LyricsProvider::TextMatches(u"AC/DC"_s, u"/"_s));
  EXPECT_FALSE(LyricsProvider::TextMatches(u"Numb/Encore"_s, u"Numb"_s));

}

// Letras can return the page of a different track for the whole title.
TEST_F(HtmlLyricsProviderTest, LetrasSearchIsRepeatedWithShortTitle) {

  const SharedPtr<FakeNetworkAccessManager> network = make_shared<FakeNetworkAccessManager>();
  network->pages.insert(u"/artist/title-live/"_s, "{\"track_name\":\"Other\"}<div class=\"lyric-original\">Other lyrics</div>");
  network->pages.insert(u"/artist/title/"_s, "{\"track_name\":\"Title\"}<div class=\"lyric-original\">Lyrics</div>");
  LetrasLyricsProvider provider(network);

  const LyricsSearchResults results = Search(&provider, u"Artist"_s, u"Title (Live)"_s);
  ASSERT_EQ(1, results.count());
  EXPECT_EQ(u"Lyrics"_s, results.first().lyrics);

}

}  // namespace
