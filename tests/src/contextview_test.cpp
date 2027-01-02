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

#include "gtest_include.h"

#include <algorithm>
#include <functional>
#include <utility>

#include <QString>
#include <QUrl>
#include <QImage>
#include <QColor>
#include <QStackedWidget>
#include <QLabel>
#include <QTextEdit>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFragment>
#include <QFont>
#include <QList>
#include <QStringList>
#include <QTranslator>
#include <QCoreApplication>
#include <QPixmap>
#include <QScreen>
#include <QGuiApplication>
#include <QJsonObject>
#include <QJsonArray>
#include <QScopeGuard>
#include <QEvent>
#include <QTimeLine>
#include <QTest>
#include <QSignalSpy>


#include "includes/shared_ptr.h"
#include "core/song.h"
#include "collection/collectionview.h"
#include "covermanager/albumcoverchoicecontroller.h"
#include "lyrics/lyricsprovider.h"
#include "lyrics/lyricsproviders.h"
#include "settings/settings.h"
#include "lyrics/lyricsfetcher.h"
#include "lyrics/lyricssearchrequest.h"
#include "lyrics/lyricssearchresult.h"
#include "constants/contextsettings.h"
#include "constants/timeconstants.h"
#include "context/contextview.h"
#include "context/contextalbum.h"

#include "offscreenscreens.h"

using std::make_shared;
using namespace Qt::Literals::StringLiterals;

namespace {

class ContextViewTest : public ::testing::Test {
 protected:
  void SetUp() override {
    context_view_.Init(&collectionview_, &album_cover_choice_controller_, SharedPtr<Player>(), make_shared<LyricsProviders>());
    widget_stacked_ = context_view_.findChild<QStackedWidget*>();
  }

  CollectionView collectionview_;
  AlbumCoverChoiceController album_cover_choice_controller_;
  ContextView context_view_;
  QStackedWidget *widget_stacked_ = nullptr;
};

// Counts the searches, without using the network.
class FakeLyricsProvider : public LyricsProvider {
 public:
  explicit FakeLyricsProvider(const QString &name, const bool synced_lyrics, QObject *parent) : LyricsProvider(name, true, false, synced_lyrics, nullptr, parent), searches_(0) {}

  int searches() const { return searches_; }

 protected:
  void StartSearch(const int id, const LyricsSearchRequest &request) override {
    Q_UNUSED(request)
    ++searches_;
    Q_EMIT SearchFinished(id);
  }

 private:
  int searches_;
};

Song SongWithUrl(const QString &url) {

  Song song(Song::Source::LocalFile);
  song.set_url(QUrl(url));
  song.set_valid(true);
  return song;

}

QImage Cover() {

  QImage image(100, 100, QImage::Format_RGB32);
  image.fill(QColor(Qt::red));
  return image;

}

// Translates the counts in the collection with plural forms like the Polish translation, which has one form for 1, one for 2 to 4, and one for 5 and more.
class PluralTranslator : public QTranslator {
 public:
  QString translate(const char *context, const char *source_text, const char *disambiguation, const int n) const override {

    Q_UNUSED(disambiguation)

    if (qstrcmp(context, "ContextView") != 0 || qstrcmp(source_text, "%n song(s)") != 0) return QString();
    if (n == 1) return u"%n utwór"_s;
    if (n % 10 >= 2 && n % 10 <= 4 && (n % 100 < 10 || n % 100 >= 20)) return u"%n utwory"_s;
    return u"%n utworów"_s;

  }

  bool isEmpty() const override { return false; }
};

// Returns the summary of the collection shown when no song is playing.
QString StoppedSummary(const ContextView &context_view) {

  const QList<QLabel*> labels = context_view.findChildren<QLabel*>();
  for (QLabel *label : labels) {
    if (label->text().contains("<br />"_L1)) return label->text();
  }
  return QString();

}

// Regression test: the counts in the collection were translated with one text for 1 and one for other counts, so they could not be translated for languages with more plural forms.
TEST_F(ContextViewTest, CollectionCountsUsePluralForms) {

  collectionview_.TotalSongCountUpdated(1);
  collectionview_.TotalArtistCountUpdated(1);
  collectionview_.TotalAlbumCountUpdated(1);
  EXPECT_EQ(u"1 song<br />1 artist<br />1 album<br />"_s, StoppedSummary(context_view_));

  collectionview_.TotalSongCountUpdated(5);
  collectionview_.TotalArtistCountUpdated(0);
  collectionview_.TotalAlbumCountUpdated(2);
  EXPECT_EQ(u"5 songs<br />0 artists<br />2 albums<br />"_s, StoppedSummary(context_view_));

  PluralTranslator translator;
  QCoreApplication::installTranslator(&translator);
  const QScopeGuard remove_translator([&translator]() { QCoreApplication::removeTranslator(&translator); });

  collectionview_.TotalSongCountUpdated(1);
  EXPECT_TRUE(StoppedSummary(context_view_).startsWith(u"1 utwór<br />"_s));
  collectionview_.TotalSongCountUpdated(2);
  EXPECT_TRUE(StoppedSummary(context_view_).startsWith(u"2 utwory<br />"_s));
  collectionview_.TotalSongCountUpdated(5);
  EXPECT_TRUE(StoppedSummary(context_view_).startsWith(u"5 utworów<br />"_s));

}

// Translates the texts shown with the lyrics and the technical data.
class LyricsTranslator : public QTranslator {
 public:
  QString translate(const char *context, const char *source_text, const char *disambiguation, const int n) const override {

    Q_UNUSED(disambiguation)
    Q_UNUSED(n)

    if (qstrcmp(context, "ContextView") != 0) return QString();
    if (qstrcmp(source_text, "No lyrics found.") == 0) return u"Keine Liedtexte gefunden."_s;
    if (qstrcmp(source_text, "(Lyrics from %1)") == 0) return u"(Liedtext von %1)"_s;
    if (qstrcmp(source_text, "Hz") == 0) return u"Гц"_s;
    if (qstrcmp(source_text, "Bit") == 0) return u"бит"_s;
    return QString();

  }

  bool isEmpty() const override { return false; }
};

Song SongWithLyricsSearch(const QString &url) {

  Song song = SongWithUrl(url);
  song.set_artist(u"Artist"_s);
  song.set_title(u"Title"_s);
  song.set_samplerate(44100);
  song.set_bitdepth(16);
  return song;

}

bool HasLabelWithText(const ContextView &context_view, const QString &text) {

  const QList<QLabel*> labels = context_view.findChildren<QLabel*>();
  return std::any_of(labels.cbegin(), labels.cend(), [&text](QLabel *label) { return label->text() == text; });

}

// Only the lyrics have their own context menu.
QTextEdit *LyricsTextEdit(const ContextView &context_view) {

  const QList<QTextEdit*> textedits = context_view.findChildren<QTextEdit*>();
  const QList<QTextEdit*>::const_iterator it = std::find_if(textedits.cbegin(), textedits.cend(), [](const QTextEdit *textedit) { return textedit->contextMenuPolicy() == Qt::CustomContextMenu; });
  return it == textedits.cend() ? nullptr : *it;

}

QString LyricsText(const ContextView &context_view) {

  const QTextEdit *textedit = LyricsTextEdit(context_view);
  return textedit ? textedit->toPlainText() : QString();

}

// Regression test: the texts shown with the lyrics, and the units of the sample rate and bit depth, were not translated.
TEST_F(ContextViewTest, LyricsAndTechnicalDataTextsAreTranslated) {

  LyricsTranslator translator;
  QCoreApplication::installTranslator(&translator);
  const QScopeGuard cleanup([&translator]() {
    QCoreApplication::removeTranslator(&translator);
    Settings s;
    s.beginGroup(ContextSettings::kSettingsGroup);
    s.remove(ContextSettings::kTechnicalData);
    s.endGroup();
  });
  {
    Settings s;
    s.beginGroup(ContextSettings::kSettingsGroup);
    s.setValue(ContextSettings::kTechnicalData, true);
    s.endGroup();
  }
  context_view_.ReloadSettings();

  LyricsFetcher *lyrics_fetcher = context_view_.findChild<LyricsFetcher*>();
  ASSERT_NE(nullptr, lyrics_fetcher);

  // Each song starts a lyrics search, the searches are numbered from 1.
  context_view_.SongChanged(SongWithLyricsSearch(u"file:///first.flac"_s));
  EXPECT_TRUE(HasLabelWithText(context_view_, u"44100 Гц"_s));
  EXPECT_TRUE(HasLabelWithText(context_view_, u"16 бит"_s));
  Q_EMIT lyrics_fetcher->LyricsFetched(1, LyricsSearchResult());
  EXPECT_EQ(u"Keine Liedtexte gefunden.\n"_s, LyricsText(context_view_));

  context_view_.SongChanged(SongWithLyricsSearch(u"file:///second.flac"_s));
  LyricsSearchResult plain_result;
  plain_result.provider = u"Provider"_s;
  plain_result.lyrics = u"La la"_s;
  Q_EMIT lyrics_fetcher->LyricsFetched(2, plain_result);
  EXPECT_EQ(u"La la\n\n(Liedtext von Provider)\n"_s, LyricsText(context_view_));

  context_view_.SongChanged(SongWithLyricsSearch(u"file:///third.flac"_s));
  LyricsSearchResult synced_result;
  synced_result.provider = u"Provider"_s;
  synced_result.synced_lyrics = u"[00:01.00]La la"_s;
  Q_EMIT lyrics_fetcher->LyricsFetched(3, synced_result);
  EXPECT_EQ(u"La la\n\n(Liedtext von Provider)"_s, LyricsText(context_view_));

}

// Regression test: the fetched lyrics and synchronized lyrics are saved one at a time, and when the lyrics were saved, they were shown instead of the synchronized lyrics until those were saved too.
TEST_F(ContextViewTest, FetchedLyricsAreKeptWhenSaved) {

  LyricsFetcher *lyrics_fetcher = context_view_.findChild<LyricsFetcher*>();
  ASSERT_NE(nullptr, lyrics_fetcher);

  Song song = SongWithLyricsSearch(u"file:///first.flac"_s);
  context_view_.SongChanged(song);
  LyricsSearchResult result;
  result.provider = u"Provider"_s;
  result.lyrics = u"Plain"_s;
  result.synced_lyrics = u"[00:01.00]Synced one\n[00:02.00]Synced two"_s;
  Q_EMIT lyrics_fetcher->LyricsFetched(1, result);
  const QString fetched_text = LyricsText(context_view_);
  ASSERT_TRUE(fetched_text.startsWith(u"Synced one\nSynced two"_s));

  QTextEdit *textedit_lyrics = LyricsTextEdit(context_view_);
  ASSERT_NE(nullptr, textedit_lyrics);
  QTextCursor cursor(textedit_lyrics->document());
  cursor.setPosition(6, QTextCursor::KeepAnchor);
  textedit_lyrics->setTextCursor(cursor);

  song.set_lyrics(result.lyrics);
  song.set_lyrics_storage_type(Song::StorageType::Database);
  context_view_.SongChanged(song);
  EXPECT_EQ(fetched_text, LyricsText(context_view_));
  song.set_synced_lyrics(result.synced_lyrics);
  song.set_synced_lyrics_storage_type(Song::StorageType::Database);
  context_view_.SongChanged(song);
  EXPECT_EQ(fetched_text, LyricsText(context_view_));
  EXPECT_EQ(u"Synced"_s, textedit_lyrics->textCursor().selectedText());

  // The saved lyrics are removed, the fetched lyrics are not shown instead.
  song.set_synced_lyrics(QString());
  context_view_.SongChanged(song);
  EXPECT_EQ(u"Plain"_s, LyricsText(context_view_));

  // Edited lyrics are shown.
  song.set_lyrics(u"Edited"_s);
  context_view_.SongChanged(song);
  EXPECT_EQ(u"Edited"_s, LyricsText(context_view_));

}

// The user can edit the song before the fetched lyrics are saved, then the lyrics from the user are shown.
TEST_F(ContextViewTest, EditedLyricsAreShownInsteadOfFetchedLyrics) {

  LyricsFetcher *lyrics_fetcher = context_view_.findChild<LyricsFetcher*>();
  ASSERT_NE(nullptr, lyrics_fetcher);

  Song song = SongWithLyricsSearch(u"file:///first.flac"_s);
  context_view_.SongChanged(song);
  LyricsSearchResult result;
  result.provider = u"Provider"_s;
  result.lyrics = u"Plain"_s;
  result.synced_lyrics = u"[00:01.00]Synced"_s;
  Q_EMIT lyrics_fetcher->LyricsFetched(1, result);

  song.set_lyrics(u"Edited"_s);
  context_view_.SongChanged(song);
  EXPECT_EQ(u"Edited"_s, LyricsText(context_view_));

}

// Synchronized lyrics are searched for when the song only has plain lyrics, which are kept.
TEST_F(ContextViewTest, SyncedLyricsAreSearchedWhenSongHasLyrics) {

  LyricsFetcher *lyrics_fetcher = context_view_.findChild<LyricsFetcher*>();
  ASSERT_NE(nullptr, lyrics_fetcher);
  QSignalSpy save_spy(&context_view_, &ContextView::SaveLyrics);

  Song song = SongWithLyricsSearch(u"file:///first.flac"_s);
  song.set_source(Song::Source::Collection);
  song.set_id(1);
  song.set_lyrics(u"Tagged"_s);
  context_view_.SongChanged(song);
  EXPECT_EQ(u"Tagged"_s, LyricsText(context_view_));

  LyricsSearchResult result;
  result.provider = u"Provider"_s;
  result.lyrics = u"Plain"_s;
  result.synced_lyrics = u"[00:01.00]Synced"_s;
  Q_EMIT lyrics_fetcher->LyricsFetched(1, result);
  EXPECT_TRUE(LyricsText(context_view_).startsWith(u"Synced"_s));

  // Only the synchronized lyrics are saved.
  ASSERT_EQ(1, save_spy.count());
  EXPECT_EQ(QString(), save_spy.first().at(1).toString());
  EXPECT_EQ(result.synced_lyrics, save_spy.first().at(2).toString());

  // The lyrics and the selection are kept when nothing is found.
  song.set_url(QUrl(u"file:///second.flac"_s));
  context_view_.SongChanged(song);
  QTextEdit *textedit_lyrics = LyricsTextEdit(context_view_);
  ASSERT_NE(nullptr, textedit_lyrics);
  textedit_lyrics->selectAll();
  Q_EMIT lyrics_fetcher->LyricsFetched(2, LyricsSearchResult());
  EXPECT_EQ(u"Tagged"_s, LyricsText(context_view_));
  EXPECT_EQ(u"Tagged"_s, textedit_lyrics->textCursor().selectedText());

  // Songs with synchronized lyrics are not searched for.
  song.set_url(QUrl(u"file:///third.flac"_s));
  song.set_synced_lyrics(u"[00:01.00]Tagged synced"_s);
  context_view_.SongChanged(song);
  Q_EMIT lyrics_fetcher->LyricsFetched(3, result);
  EXPECT_EQ(u"Tagged synced"_s, LyricsText(context_view_));

}

// Only the providers which can have the missing lyrics are searched, and none when the song has synchronized lyrics.
TEST_F(ContextViewTest, SyncedLyricsAreOnlySearchedFromProvidersWithSyncedLyrics) {

  SharedPtr<LyricsProviders> lyrics_providers = make_shared<LyricsProviders>();
  FakeLyricsProvider *provider_plain = new FakeLyricsProvider(u"Plain"_s, false, &*lyrics_providers);
  FakeLyricsProvider *provider_synced = new FakeLyricsProvider(u"Synced"_s, true, &*lyrics_providers);
  lyrics_providers->AddProvider(provider_plain);
  lyrics_providers->AddProvider(provider_synced);

  ContextView context_view;
  context_view.Init(&collectionview_, &album_cover_choice_controller_, SharedPtr<Player>(), lyrics_providers);
  LyricsFetcher *lyrics_fetcher = context_view.findChild<LyricsFetcher*>();
  ASSERT_NE(nullptr, lyrics_fetcher);
  QSignalSpy fetched_spy(lyrics_fetcher, &LyricsFetcher::LyricsFetched);

  Song song = SongWithLyricsSearch(u"file:///first.flac"_s);
  song.set_lyrics(u"Tagged"_s);
  context_view.SongChanged(song);
  ASSERT_TRUE(QTest::qWaitFor([&fetched_spy]() { return fetched_spy.count() == 1; }));
  EXPECT_EQ(0, provider_plain->searches());
  EXPECT_EQ(1, provider_synced->searches());

  song.set_url(QUrl(u"file:///second.flac"_s));
  song.set_synced_lyrics(u"[00:01.00]Tagged synced"_s);
  context_view.SongChanged(song);
  EXPECT_FALSE(fetched_spy.wait(300));
  EXPECT_EQ(0, provider_plain->searches());
  EXPECT_EQ(1, provider_synced->searches());

  // Without any lyrics, all providers are searched.
  song.set_url(QUrl(u"file:///third.flac"_s));
  song.set_lyrics(QString());
  song.set_synced_lyrics(QString());
  context_view.SongChanged(song);
  ASSERT_TRUE(QTest::qWaitFor([&fetched_spy]() { return fetched_spy.count() == 2; }));
  EXPECT_EQ(1, provider_plain->searches());
  EXPECT_EQ(2, provider_synced->searches());

}

// Without showing synchronized lyrics, the plain lyrics of the song are enough.
TEST_F(ContextViewTest, SyncedLyricsAreNotSearchedWhenDisabled) {

  const auto restore_settings = qScopeGuard([]() { Settings().remove(QLatin1String(ContextSettings::kSettingsGroup)); });
  {
    Settings s;
    s.beginGroup(ContextSettings::kSettingsGroup);
    s.setValue(ContextSettings::kSyncedLyrics, false);
    s.endGroup();
  }
  context_view_.ReloadSettings();

  LyricsFetcher *lyrics_fetcher = context_view_.findChild<LyricsFetcher*>();
  ASSERT_NE(nullptr, lyrics_fetcher);
  QSignalSpy save_spy(&context_view_, &ContextView::SaveLyrics);

  Song song = SongWithLyricsSearch(u"file:///first.flac"_s);
  song.set_source(Song::Source::Collection);
  song.set_id(1);
  song.set_lyrics(u"Tagged"_s);
  context_view_.SongChanged(song);
  LyricsSearchResult result;
  result.provider = u"Provider"_s;
  result.synced_lyrics = u"[00:01.00]Synced"_s;
  Q_EMIT lyrics_fetcher->LyricsFetched(1, result);
  EXPECT_EQ(0, save_spy.count());
  EXPECT_EQ(u"Tagged"_s, LyricsText(context_view_));

}

// Regression test: when a song started while fading to the stopped cover, and its cover was not loaded yet, the stopped view was shown when the fade finished.
TEST_F(ContextViewTest, SongStartedWhileFadingToStoppedIsStillShown) {

  ASSERT_NE(nullptr, widget_stacked_);
  QWidget *widget_stop = widget_stacked_->widget(0);
  QWidget *widget_play = widget_stacked_->widget(1);

  const Song first_song = SongWithUrl(u"file:///first.flac"_s);
  context_view_.SongChanged(first_song);
  context_view_.AlbumCoverLoaded(first_song, Cover());
  ASSERT_EQ(widget_play, widget_stacked_->currentWidget());

  // Stopping fades to the stopped cover, and the next song starts before the fade finished.
  context_view_.Stopped();
  context_view_.SongChanged(SongWithUrl(u"file:///second.flac"_s));
  ASSERT_EQ(widget_play, widget_stacked_->currentWidget());

  // The fade takes a second.
  QTest::qWait(1500);
  EXPECT_EQ(widget_play, widget_stacked_->currentWidget());
  EXPECT_NE(widget_stop, widget_stacked_->currentWidget());

}

// The bitrate at the current position is shown while the song is playing, and the bitrate of the song until it's known.
TEST_F(ContextViewTest, VariableBitrateIsShownWhenKnown) {

  const QScopeGuard cleanup([]() {
    Settings s;
    s.beginGroup(ContextSettings::kSettingsGroup);
    s.remove(ContextSettings::kTechnicalData);
    s.endGroup();
  });
  {
    Settings s;
    s.beginGroup(ContextSettings::kSettingsGroup);
    s.setValue(ContextSettings::kTechnicalData, true);
    s.endGroup();
  }
  context_view_.ReloadSettings();

  Song song = SongWithUrl(u"file:///song.flac"_s);
  song.set_bitrate(900);
  context_view_.SongChanged(song);
  EXPECT_TRUE(HasLabelWithText(context_view_, u"900 kbps"_s));

  song.set_variable_bitrate(1100);
  context_view_.SongChanged(song);
  EXPECT_TRUE(HasLabelWithText(context_view_, u"1100 kbps"_s));
  EXPECT_FALSE(HasLabelWithText(context_view_, u"900 kbps"_s));

  context_view_.SongChanged(SongWithUrl(u"file:///second.flac"_s));
  EXPECT_FALSE(HasLabelWithText(context_view_, u"1100 kbps"_s));

}

// The stopped view is still shown when the fade to the stopped cover finishes without a song playing.
TEST_F(ContextViewTest, StoppedIsShownWhenFadeFinishes) {

  ASSERT_NE(nullptr, widget_stacked_);
  QWidget *widget_stop = widget_stacked_->widget(0);

  const Song song = SongWithUrl(u"file:///first.flac"_s);
  context_view_.SongChanged(song);
  context_view_.AlbumCoverLoaded(song, Cover());

  context_view_.Stopped();
  EXPECT_TRUE(QTest::qWaitFor([this, widget_stop]() { return widget_stacked_->currentWidget() == widget_stop; }, 5000));

}

// Returns the text of the lines marked as active in the synchronized lyrics.
QStringList ActiveLyricsLines(const QTextEdit *textedit) {

  QStringList lines;
  for (QTextBlock block = textedit->document()->begin(); block.isValid(); block = block.next()) {
    for (QTextBlock::iterator it = block.begin(); !it.atEnd(); ++it) {
      if (it.fragment().charFormat().fontWeight() == QFont::Bold) {
        lines << block.text();
        break;
      }
    }
  }

  return lines;

}

// Regression test: fetched synchronized lyrics for a CUE track are for the track, but after they were saved to the database, they were used as lyrics for the whole media file, so the last line was active.
TEST_F(ContextViewTest, SavedSyncedLyricsOfCueTrackAreForTheTrack) {

  context_view_.resize(400, 700);
  context_view_.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&context_view_));

  // The track starts 60 seconds into the media file, the position in the track is 0 without a player.
  Song song = SongWithUrl(u"file:///album.flac"_s);
  song.set_cue_path(u"/album.cue"_s);
  song.set_beginning_nanosec(60LL * kNsecPerSec);
  song.set_end_nanosec(120LL * kNsecPerSec);
  song.set_synced_lyrics(u"[00:00.00]First\n[00:30.00]Second\n[01:00.00]Third\n[01:30.00]Fourth"_s);

  song.set_synced_lyrics_storage_type(Song::StorageType::Database);
  context_view_.SongChanged(song);
  const QTextEdit *textedit_lyrics = LyricsTextEdit(context_view_);
  ASSERT_NE(nullptr, textedit_lyrics);
  EXPECT_TRUE(QTest::qWaitFor([textedit_lyrics]() { return !ActiveLyricsLines(textedit_lyrics).isEmpty(); }, 2000));
  EXPECT_EQ(QStringList() << u"First"_s, ActiveLyricsLines(textedit_lyrics));

  // Lyrics from the tags are for the whole media file.
  context_view_.Stopped();
  song.set_synced_lyrics_storage_type(Song::StorageType::Tag);
  context_view_.SongChanged(song);
  EXPECT_TRUE(QTest::qWaitFor([textedit_lyrics]() { return !ActiveLyricsLines(textedit_lyrics).isEmpty(); }, 2000));
  EXPECT_EQ(QStringList() << u"Third"_s, ActiveLyricsLines(textedit_lyrics));

}

}  // namespace

class ContextAlbumTest : public ::testing::Test {
 protected:
  static QPixmap CurrentPixmap(const ContextAlbum &album) { return album.pixmap_current_; }
  static QList<QPixmap> PreviousPixmaps(const ContextAlbum &album) {
    QList<QPixmap> pixmaps;
    for (const SharedPtr<ContextAlbum::PreviousCover> &previous_cover : album.previous_covers_) pixmaps << previous_cover->pixmap;
    return pixmaps;
  }
  static qsizetype PreviousCoverCount(const ContextAlbum &album) { return album.previous_covers_.size(); }
  // Stops fading in the current cover, so it doesn't repaint the album.
  static void StopFadingCurrentCover(ContextAlbum *album) { album->timeline_fade_->stop(); }
};

namespace {

// Records the number of previous covers drawn with each paint of the album.
class PaintRecorder : public QObject {
 public:
  explicit PaintRecorder(std::function<qsizetype()> previous_cover_count) : previous_cover_count_(std::move(previous_cover_count)) {}

  bool eventFilter(QObject *watched, QEvent *event) override {

    if (event->type() == QEvent::Paint) previous_cover_counts_ << previous_cover_count_();
    return QObject::eventFilter(watched, event);

  }

  QList<qsizetype> previous_cover_counts_;

 private:
  std::function<qsizetype()> previous_cover_count_;
};

}  // namespace

// Regression test: the previous cover was only repainted while fading out by the fade of the current cover, so when that fade was not running, the previous cover was still shown after it was faded out.
TEST_F(ContextAlbumTest, PreviousCoverIsRepaintedWhileFadingOut) {

  ContextAlbum album;
  album.setGeometry(100, 100, 200, 200);
  album.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&album));

  QImage red(400, 200, QImage::Format_RGB32);
  red.fill(Qt::red);
  // The strawberry fades out while the red cover fades in, the fades take a second.
  album.SetImage(red);
  ASSERT_EQ(1, PreviousCoverCount(album));
  StopFadingCurrentCover(&album);

  PaintRecorder paint_recorder([&album]() { return PreviousCoverCount(album); });
  album.installEventFilter(&paint_recorder);

  ASSERT_TRUE(QTest::qWaitFor([&album]() { return PreviousCoverCount(album) == 0; }, 5000));
  QTest::qWait(100);

  // The album was repainted while the previous cover faded out, and after it was removed.
  EXPECT_GT(paint_recorder.previous_cover_counts_.count(1), 1);
  ASSERT_FALSE(paint_recorder.previous_cover_counts_.isEmpty());
  EXPECT_EQ(0, paint_recorder.previous_cover_counts_.constLast());

}

#ifdef HAVE_QPA_QPLATFORMNATIVEINTERFACE

// Regression test: the covers were scaled for the device pixel ratio of the screen, and were not scaled again when the window was moved to a screen with another device pixel ratio, so they were blurry.
TEST_F(ContextAlbumTest, CoversScaledAgainOnScreenWithOtherDevicePixelRatio) {

  if (QGuiApplication::platformName() != "offscreen"_L1) GTEST_SKIP() << "Needs the offscreen platform to add screens.";
  if (!OffscreenMovesWindowsBetweenScreens()) GTEST_SKIP() << "Needs Qt 6.11.2 or later to move the window to another screen of the offscreen platform.";

  const QJsonObject original_configuration = OffscreenConfiguration();
  const QScopeGuard restore_configuration([original_configuration]() { SetOffscreenConfiguration(original_configuration); });

  QJsonObject two_screens = original_configuration;
  two_screens[u"screens"_s] = QJsonArray { OffscreenScreen(u"First"_s, 0), OffscreenScreen(u"Second"_s, 800, 2) };
  SetOffscreenConfiguration(two_screens);
  ASSERT_EQ(2, QGuiApplication::screens().count());

  ContextAlbum album;
  album.setGeometry(100, 100, 200, 200);
  album.show();
  ASSERT_TRUE(QTest::qWaitForWindowExposed(&album));
  ASSERT_EQ(u"First"_s, album.screen()->name());
  const qreal first_device_pixel_ratio = album.devicePixelRatioF();

  QImage red(400, 400, QImage::Format_RGB32);
  red.fill(Qt::red);
  QImage blue(400, 400, QImage::Format_RGB32);
  blue.fill(Qt::blue);
  album.SetImage(red);
  // The red cover fades out while the blue cover fades in, the fade takes a second.
  album.SetImage(blue);
  ASSERT_DOUBLE_EQ(first_device_pixel_ratio, CurrentPixmap(album).devicePixelRatio());
  ASSERT_FALSE(PreviousPixmaps(album).isEmpty());

  // The platform moves the window to the screen with a window system event.
  album.move(900, 100);
  ASSERT_TRUE(QTest::qWaitFor([&album]() { return album.screen()->name() == "Second"_L1; }));
  const qreal device_pixel_ratio = album.devicePixelRatioF();
  ASSERT_DOUBLE_EQ(first_device_pixel_ratio * 2, device_pixel_ratio);

  const int pixmap_size = qRound(200 * device_pixel_ratio);
  const QPixmap pixmap = CurrentPixmap(album);
  EXPECT_DOUBLE_EQ(device_pixel_ratio, pixmap.devicePixelRatio());
  EXPECT_EQ(QSize(pixmap_size, pixmap_size), pixmap.size());
  const QList<QPixmap> previous_pixmaps = PreviousPixmaps(album);
  for (const QPixmap &previous_pixmap : previous_pixmaps) {
    EXPECT_DOUBLE_EQ(device_pixel_ratio, previous_pixmap.devicePixelRatio());
    EXPECT_EQ(QSize(pixmap_size, pixmap_size), previous_pixmap.size());
  }

}

#endif  // HAVE_QPA_QPLATFORMNATIVEINTERFACE
