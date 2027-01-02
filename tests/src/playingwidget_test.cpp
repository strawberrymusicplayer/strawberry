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
#include <QUrl>
#include <QImage>
#include <QColor>
#include <QTimeLine>
#include <QAction>
#include <QTest>
#include <QScopeGuard>

#include "core/song.h"
#include "settings/settings.h"
#include "covermanager/albumcoverchoicecontroller.h"
#include "widgets/playingwidget.h"

using namespace Qt::Literals::StringLiterals;

// At file scope, since it's a friend of PlayingWidget.
class PlayingWidgetTest : public ::testing::Test {
 protected:
  void SetUp() override {

    playing_widget_.Init(&album_cover_choice_controller_);
    playing_widget_.set_ideal_height(60);
    playing_widget_.SetEnabled(true);

  }

  bool Shown() const { return playing_widget_.visible_ && playing_widget_.timeline_show_hide_->state() != QTimeLine::Running; }
  bool Hidden() const { return !playing_widget_.visible_ && playing_widget_.timeline_show_hide_->state() != QTimeLine::Running; }
  bool Fading() const { return playing_widget_.timeline_fade_->state() == QTimeLine::Running; }
  bool HasPreviousTrack() const { return !playing_widget_.pixmap_previous_track_.isNull(); }

  static void SetSmallMode(PlayingWidget *playing_widget) { playing_widget->SetMode(PlayingWidget::Mode::SmallSongDetails); }
  static void SetLargeMode(PlayingWidget *playing_widget) { playing_widget->SetMode(PlayingWidget::Mode::LargeSongDetails); }
  static bool FitCoverWidthEnabled(const PlayingWidget &playing_widget) { return playing_widget.fit_cover_width_action_->isEnabled(); }
  static bool LargeMode(const PlayingWidget &playing_widget) { return playing_widget.mode_ == PlayingWidget::Mode::LargeSongDetails; }

  // A new pixmap is created each time the cover is scaled.
  qint64 CoverKey() const { return playing_widget_.pixmap_cover_.cacheKey(); }
  int CoverWidth() const { return playing_widget_.pixmap_cover_.width(); }
  int DesiredHeight() const { return playing_widget_.desired_height_; }
  // The song which a dropped cover is saved for.
  const Song &CoverSong() const { return playing_widget_.song_; }
  void UpdateHeight() { playing_widget_.UpdateHeight(); }
  void UpdateDetailsText() { playing_widget_.UpdateDetailsText(); }

  AlbumCoverChoiceController album_cover_choice_controller_;
  PlayingWidget playing_widget_;
};

namespace {

Song SongWithUrl(const QString &url) {

  Song song(Song::Source::LocalFile);
  song.set_url(QUrl(url));
  song.set_title(url);
  song.set_valid(true);
  return song;

}

QImage Cover(const QColor &color) {

  QImage image(100, 100, QImage::Format_RGB32);
  image.fill(color);
  return image;

}

}  // namespace

// Regression test: when the widget was hidden while fading from the previous track, the fade stopped, so the previous track was shown faded over the current track when the widget was shown again.
TEST_F(PlayingWidgetTest, HiddenWhileFadingDoesntKeepPreviousTrack) {

  const Song first_song = SongWithUrl(u"file:///first.flac"_s);
  playing_widget_.SongChanged(first_song);
  playing_widget_.AlbumCoverLoaded(first_song, Cover(Qt::red));
  ASSERT_TRUE(QTest::qWaitFor([this]() { return Shown(); }, 5000));

  // The next track fades from the previous track.
  const Song second_song = SongWithUrl(u"file:///second.flac"_s);
  playing_widget_.SongChanged(second_song);
  playing_widget_.AlbumCoverLoaded(second_song, Cover(Qt::blue));
  ASSERT_TRUE(Fading());
  ASSERT_TRUE(HasPreviousTrack());

  // The widget is hidden before the fade finished.
  playing_widget_.SetEnabled(false);
  ASSERT_TRUE(QTest::qWaitFor([this]() { return Hidden(); }, 5000));
  ASSERT_TRUE(QTest::qWaitFor([this]() { return !Fading(); }, 5000));

  playing_widget_.SetEnabled(true);
  ASSERT_TRUE(QTest::qWaitFor([this]() { return Shown(); }, 5000));

  EXPECT_FALSE(HasPreviousTrack());

}

// The previous track is still faded out when the widget stays shown.
TEST_F(PlayingWidgetTest, FadeRemovesPreviousTrack) {

  const Song first_song = SongWithUrl(u"file:///first.flac"_s);
  playing_widget_.SongChanged(first_song);
  playing_widget_.AlbumCoverLoaded(first_song, Cover(Qt::red));
  ASSERT_TRUE(QTest::qWaitFor([this]() { return Shown(); }, 5000));

  const Song second_song = SongWithUrl(u"file:///second.flac"_s);
  playing_widget_.SongChanged(second_song);
  playing_widget_.AlbumCoverLoaded(second_song, Cover(Qt::blue));
  ASSERT_TRUE(HasPreviousTrack());

  EXPECT_TRUE(QTest::qWaitFor([this]() { return !Fading() && !HasPreviousTrack(); }, 5000));

}

// Regression test: "Fit cover to width" was enabled when the widget was created in small mode, where it has no effect.
TEST_F(PlayingWidgetTest, FitCoverWidthDisabledInSmallModeAtStart) {

  SetSmallMode(&playing_widget_);
  EXPECT_FALSE(FitCoverWidthEnabled(playing_widget_));

  // The mode is loaded from the settings when the widget is created, like when Strawberry is started again.
  {
    PlayingWidget playing_widget;
    EXPECT_FALSE(FitCoverWidthEnabled(playing_widget));
  }

  SetLargeMode(&playing_widget_);
  EXPECT_TRUE(FitCoverWidthEnabled(playing_widget_));

  {
    PlayingWidget playing_widget;
    EXPECT_TRUE(FitCoverWidthEnabled(playing_widget));
  }

}

// Regression test: a mode in the settings which isn't one of the modes was used, so the widget had no height, and its context menu to change the mode couldn't be reached.
TEST_F(PlayingWidgetTest, UnknownModeInSettingsUsesLargeMode) {

  const QScopeGuard remove_mode([]() {
    Settings s;
    s.beginGroup(u"PlayingWidget"_s);
    s.remove(u"mode"_s);
    s.endGroup();
  });

  {
    Settings s;
    s.beginGroup(u"PlayingWidget"_s);
    s.setValue(u"mode"_s, 2);
    s.endGroup();
  }

  PlayingWidget playing_widget;
  EXPECT_TRUE(LargeMode(playing_widget));

}

// Regression test: the cover was scaled again each time the height or the text was updated, also when the size was the same, so it was scaled twice on each resize and for each new cover.
TEST_F(PlayingWidgetTest, CoverNotScaledAgainForSameSize) {

  SetLargeMode(&playing_widget_);
  playing_widget_.resize(200, 300);
  const Song song = SongWithUrl(u"file:///song.flac"_s);
  playing_widget_.SongChanged(song);
  playing_widget_.AlbumCoverLoaded(song, Cover(Qt::red));
  const qint64 cover_key = CoverKey();
  ASSERT_NE(0, cover_key);

  UpdateHeight();
  UpdateDetailsText();
  EXPECT_EQ(cover_key, CoverKey());

}

// The cover is still scaled when the size changes.
TEST_F(PlayingWidgetTest, CoverScaledForNewSize) {

  SetLargeMode(&playing_widget_);
  playing_widget_.resize(200, 300);
  const Song song = SongWithUrl(u"file:///song.flac"_s);
  playing_widget_.SongChanged(song);
  playing_widget_.AlbumCoverLoaded(song, Cover(Qt::red));
  const qint64 cover_key = CoverKey();
  ASSERT_NE(0, cover_key);

  playing_widget_.resize(150, 300);
  UpdateHeight();
  EXPECT_NE(cover_key, CoverKey());
  EXPECT_EQ(150, DesiredHeight());
  EXPECT_EQ(static_cast<int>(150 * playing_widget_.devicePixelRatioF()), CoverWidth());

}

// The cover is scaled when a new cover is loaded with the same size.
TEST_F(PlayingWidgetTest, NewCoverScaled) {

  SetLargeMode(&playing_widget_);
  playing_widget_.resize(200, 300);
  const Song first_song = SongWithUrl(u"file:///first.flac"_s);
  playing_widget_.SongChanged(first_song);
  playing_widget_.AlbumCoverLoaded(first_song, Cover(Qt::red));
  const qint64 cover_key = CoverKey();
  ASSERT_NE(0, cover_key);

  const Song second_song = SongWithUrl(u"file:///second.flac"_s);
  playing_widget_.SongChanged(second_song);
  playing_widget_.AlbumCoverLoaded(second_song, Cover(Qt::blue));
  EXPECT_NE(cover_key, CoverKey());

}

// Regression test: a cover dropped on the widget was saved for the old disc after the disc number of the playing song was edited.
TEST_F(PlayingWidgetTest, EditedDiscUsedForDroppedCover) {

  Song song = SongWithUrl(u"file:///song.flac"_s);
  song.set_disc(1);
  playing_widget_.SongChanged(song);
  // The cover was loaded with newer art than the song in the playlist has.
  Song cover_song = song;
  cover_song.set_art_manual(QUrl(u"file:///cover.jpg"_s));
  playing_widget_.AlbumCoverLoaded(cover_song, Cover(Qt::red));

  song.set_disc(2);
  playing_widget_.SongMetadataChanged(song);
  EXPECT_EQ(2, CoverSong().disc());
  EXPECT_EQ(cover_song.art_manual(), CoverSong().art_manual());

  // Another song doesn't change it.
  Song other_song = SongWithUrl(u"file:///other.flac"_s);
  other_song.set_disc(3);
  playing_widget_.SongMetadataChanged(other_song);
  EXPECT_EQ(2, CoverSong().disc());

}
