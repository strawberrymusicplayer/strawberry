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

#include "core/song.h"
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
